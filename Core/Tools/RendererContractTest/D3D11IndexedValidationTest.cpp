#include "Renderer/RendererDevice.h"
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <utility>
#include <vector>

#if defined(RTS_RENDERER_HAS_D3D11)
#include <windows.h>
#include "Lib/NativePerformanceWin.h"
#include "Renderer/ImmutableShadowGeometry.h"
#include "../../Libraries/Source/Renderer/ImmutableShadowPlan.h"
#include <memory>
#include "../../Libraries/Source/Renderer/IndexedDrawValidationCache.h"
#include "../../Libraries/Source/Renderer/D3D11PackedIndices.h"
#include "../../Libraries/Source/Renderer/D3D11RigidRangeProof.h"
#include "../../Libraries/Source/Renderer/MultiplyMatrices.h"
#include "../../Libraries/Source/Renderer/D3D11BatchTransforms.h"
#include "../../Libraries/Source/Renderer/TransformConstantArenaPolicy.h"

namespace
{
using namespace rts::render;

int Check(bool condition, const char *message)
{
	if (!condition) fprintf(stderr, "FAIL: %s\n", message);
	return condition ? 0 : 1;
}

int ShadowIndexWrites()
{
	// Vary both alignments independently. Guards stand in for adjacent
	// blocks and the palette that immediately follows the last index.
	alignas(16) unsigned short source[80], actual[80], expected[80];
	for (unsigned base : {0u, 1u, 32767u, 32768u, 65532u, 65535u})
		for (unsigned start = 1; start <= 8; ++start)
			for (unsigned out = 1; out <= 8; ++out)
				for (unsigned count = 1; count <= 64; ++count)
				{
					memset(actual, 0xcd, sizeof(actual));
					memset(expected, 0xcd, sizeof(expected));
					const unsigned vertices = base <= 49152 ? 16384 : 65536 - base;
					for (unsigned i = 0; i < count; ++i)
					{
						const unsigned local = i == count - 1 ? vertices - 1 : (i * 983u) % vertices;
						source[start + i] = static_cast<unsigned short>(local);
						expected[out + i] = static_cast<unsigned short>(local + base);
					}
					detail::WriteRebasedR16(actual + out, source + start, count, base);
					if (memcmp(actual, expected, sizeof(actual)))
						return Check(false, "shadow R16 rebase preserves order and writes only the requested words");
				}
	return 0;
}

int IndexExtrema()
{
	alignas(16) unsigned short words[80];
	for (unsigned start = 1; start <= 8; ++start)
		for (unsigned count = 1; count <= 64; ++count)
			for (unsigned lane = 0; lane < count; ++lane)
			{
				words[start - 1] = 0;
				words[start + count] = 65535;
				const unsigned center = start & 1 ? 1000 : 64000;
				for (unsigned i = 0; i < count; ++i)
					words[start + i] = static_cast<unsigned short>(center);
				for (unsigned probe : {0u, 3u, 32767u, 32768u, 65534u, 65535u})
				{
					words[start + lane] = static_cast<unsigned short>(probe);
					unsigned low, high;
					detail::ReadR16Extrema(reinterpret_cast<const unsigned char *>(words + start),
						count, low, high);
					if (low != (count == 1 || probe < center ? probe : center) ||
						high != (count == 1 || probe > center ? probe : center))
						return Check(false, "R16 extrema include every lane with unsigned ordering and exact bounds");
				}
			}
	return 0;
}

int RigidRangeValidation()
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	using Proof = detail::RigidRangeProof;
	const char *option = "RTS_RIGID_RANGE_REUSE";
	if (!SetEnvironmentVariableA(option, "1") || detail::RigidRangeReuseRequested())
		return Check(false, "a shared tool cannot request Zero Hour range reuse");
	rts::performance::SelectZeroHourDefaults();
	if (!detail::RigidRangeReuseRequested() ||
		!SetEnvironmentVariableA(option, "10") || detail::RigidRangeReuseRequested() ||
		!SetEnvironmentVariableA(option, "0") || detail::RigidRangeReuseRequested() ||
		!SetEnvironmentVariableA(option, nullptr) || detail::RigidRangeReuseRequested())
		return Check(false, "range reuse requires an explicit single 1 in the selected title");

	struct Restore
	{
		unsigned int controls = _mm_getcsr();
		~Restore() { _mm_setcsr(controls); }
	} restore;
	struct Slot
	{
		bool bufferContentValid = true, bufferVersionWrapped = false;
		RenderUsage usage = RENDER_USAGE_DEFAULT;
		size_t byteCount = 8;
		std::vector<unsigned char> bufferImage, immutableBufferRecoverySource;
	} vb, ib;
	vb.bufferImage.resize(vb.byteCount);
	ib.usage = RENDER_USAGE_IMMUTABLE;
	ib.immutableBufferRecoverySource.resize(ib.byteCount);
	_mm_setcsr(0x1f00U);
	const bool unmasked = Proof::canReuse(vb, ib);
	_mm_setcsr(0x1f80U);
	if (unmasked || !Proof::canReuse(vb, ib)) return Check(false, "only masked arithmetic spans an early lookup");
	for (auto *slot : { &vb, &ib })
	{
		const auto initial = *slot;
		slot->bufferContentValid = false;
		if (Proof::canReuse(vb, ib)) return Check(false, "unrestored bytes are not certified");
		slot->bufferContentValid = true;
		slot->bufferVersionWrapped = true;
		if (Proof::canReuse(vb, ib)) return Check(false, "version wrap permanently bypasses the entry");
		*slot = initial;
		++slot->byteCount;
		if (Proof::canReuse(vb, ib)) return Check(false, "a partial CPU mirror cannot certify the batch");
		*slot = initial;
		slot->usage = RENDER_USAGE_DYNAMIC;
		slot->bufferImage.resize(slot->byteCount);
		if (Proof::canReuse(vb, ib)) return Check(false, "dynamic allocations require live validation");
		*slot = initial;
	}

	GpuHandleAllocator handles(2);
	Proof::Binding key = { handles.allocate(), handles.allocate(), 7, 9, 32, 64, 2 };
	if (!handles.isLive(key.vb) || !handles.isLive(key.ib)) return Check(false, "live range buffers");
	RenderRigidRange draws[] = { {4,0,0,6,0,0}, {3,0,5,3,6,-1}, {3,0,1,3,9,0} };
	Proof proof;
	if (proof.matches(key, draws, 3)) return Check(false, "cold range entry");
	proof.publish(key, draws, 3, false);
	if (!proof.matches(key, draws, 3) || proof.certifies(key, draws, 3))
		return Check(false, "geometry packed under unmasked traps cannot certify a subsequent visit");
	proof.publish(key, draws, 3, true);
	if (!proof.certifies(key, draws, 3) || proof.certifies(key, draws, 2))
		return Check(false, "a prefix cannot borrow the complete sequence");
	const auto tail = draws[2];
	const auto changed = [&] {
		const bool rejected = !proof.matches(key, draws, 3);
		draws[2] = tail;
		return rejected;
	};
	// The first four edits alias the exact same geometry hash.
	draws[2].vertexCount = UINT_MAX;
	if (!changed()) return Check(false, "tail vertex count");
	++draws[2].startVertex;
	if (!changed()) return Check(false, "tail vertex start");
	++draws[2].minimumVertexIndex;
	if (!changed()) return Check(false, "tail vertex minimum");
	draws[2].indexCount = UINT_MAX;
	if (!changed()) return Check(false, "tail index count");
	++draws[2].startIndex;
	if (!changed()) return Check(false, "tail index start");
	draws[2].baseVertex = INT_MIN;
	if (!changed()) return Check(false, "tail base vertex");
	std::swap(draws[0], draws[1]);
	if (proof.matches(key, draws, 3)) return Check(false, "changed encounter order");
	std::swap(draws[0], draws[1]);
	for (auto member : { &Proof::Binding::vbVersion, &Proof::Binding::ibVersion, &Proof::Binding::stride,
		&Proof::Binding::vbOffset, &Proof::Binding::ibOffset })
	{
		auto next = key;
		++(next.*member);
		if (proof.matches(next, draws, 3)) return Check(false, "a changed address or upload invalidates all ranges");
	}
	for (auto member : { &Proof::Binding::vb, &Proof::Binding::ib })
	{
		const auto stale = key.*member;
		auto alias = key;
		alias.*member = GpuHandle(stale.index() ^ 1U, stale.generation());
		if (proof.certifies(alias, draws, 3)) return Check(false, "index differs even with the same generation");
		if (!handles.release(stale)) return Check(false, "release range buffer");
		key.*member = handles.allocate();
		if (handles.isLive(stale) || !(key.*member).isValid() || (key.*member).index() != stale.index() ||
			proof.matches(key, draws, 3)) return Check(false, "generation change in a recycled slot");
		proof.publish(key, draws, 3, true);
	}
	if (!proof.certifies(key, draws, 3)) return Check(false, "revalidated replacement bytes");
	proof.invalidate();
	if (proof.matches(key, draws, 3) || proof.certifies(key, draws, 3))
		return Check(false, "packed page discard retires its proofs");
	proof.publish(key, draws, 3, true);
	proof.publish(key, draws, RENDER_RIGID_INSTANCE_MAX + 1, true);
	if (proof.certifies(key, draws, 3)) return Check(false, "oversize publication cannot leave an old proof live");
	return 0;
#else
	return 77;
#endif
}

int BatchTransforms()
{
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
	using Palette = detail::ShadowPaletteProducts;
	using Normal = detail::RigidNormalRows;
	struct Restore
	{
		unsigned int controls = _mm_getcsr();
		~Restore() { _mm_setcsr(controls); }
	} restore;
	RenderMatrix4 view, projection;
	_mm_setcsr(0x1f00U);
	const bool traps = detail::DrawColumnsMasked() || Palette::Eligible(6, view, projection);
	_mm_setcsr(0x1f80U);
	if (traps || Palette::Eligible(5, view, projection) || !Palette::Eligible(6, view, projection))
		return Check(false, "draw columns require masked exceptions and a camera amortized over six draws");
	const unsigned int nanBits = 0x7fc12345U;
	memcpy(&view.values[15], &nanBits, sizeof(nanBits));
	if (Palette::Eligible(10, view, projection) || Palette::Eligible(10, projection, view))
		return Check(false, "nonfinite camera components retain the original row calculation");

	const unsigned int special[] = { 0, 0x80000000U, 1, 0x80000001U, 0x00800000U, 0x3f800000U,
		0xbf800000U, 0x3f800001U, 0x7f7fffffU, 0x47800000U, 0x47800001U };
	unsigned random = 0x5d3a38beU;
	for (unsigned mode = 0; mode < 16; ++mode)
	{
		const unsigned controls = 0x1f80U | ((mode & 3U) << 13) |
			((mode & 4U) << 4) | ((mode & 8U) << 12);
		for (unsigned trial = 0; trial < 256; ++trial)
		{
			auto next = [&] {
				random = random * 1664525U + 1013904223U;
				const unsigned bits = trial < 32 ? special[(random >> 20) % 11] :
					(random & 0x807fffffU) | ((112U + ((random >> 22) & 31U)) << 23);
				float value;
				memcpy(&value, &bits, sizeof(bits));
				return value;
			};
			for (auto &v : view.values) v = next();
			for (auto &v : projection.values) v = next();
			const unsigned count = 6 + trial % 27;
			ImmutableShadowDraw draws[32] = {};
			for (unsigned i = 0; i < count; ++i)
				for (auto &v : draws[i].transform) v = next();
			const RenderMatrix4 last = ImmutableShadowWorld(draws[count - 1]);
			struct alignas(16) Output { unsigned before; float values[33][16]; } actual;
			memset(&actual, 0xcd, sizeof(actual));
			float expected[33][16];
			memset(expected, 0xcd, sizeof(expected));
			_mm_setcsr(controls);
			for (unsigned i = 0; i < count; ++i)
			{
				const RenderMatrix4 world = ImmutableShadowWorld(draws[i]);
				float wv[16];
				detail::MultiplyMatrices(world.values, view.values, wv);
				detail::MultiplyMatrices(wv, projection.values, expected[i]);
			}
			const unsigned flags = _mm_getcsr();
			_mm_setcsr(controls);
			const Palette palette(view, projection);
			const bool success = palette.writeBatch(draws, count, last, actual.values);
			const unsigned after = _mm_getcsr();
			if (!success || after != flags || actual.before != 0xcdcdcdcdU ||
				memcmp(expected, actual.values, sizeof(expected)))
			{
				fprintf(stderr, "shadow mode=%u trial=%u count=%u admitted=%d before=%x csr=%x/%x\n",
					mode, trial, count, int(success), actual.before, flags, after);
				for (unsigned i = 0; i < 33; ++i) {
					for (unsigned j = 0; j < 16; ++j) {
						unsigned a, b;
						memcpy(&a, &expected[i][j], sizeof(a));
						memcpy(&b, &actual.values[i][j], sizeof(b));
						if (a != b)
							fprintf(stderr, "draw=%u component=%u expected=%08x actual=%08x\n", i, j, a, b);
					}
				}
				return Check(false, "shadow palette differs from the two ordered products, flags or bounds");
			}
			RenderMatrix4 mismatch = last;
			const unsigned int negativeZero = 0x80000000U;
			memcpy(&mismatch.values[3], &negativeZero, sizeof(negativeZero));
			if (palette.writeBatch(draws, count, mismatch, actual.values))
				return Check(false, "last-world comparison includes the implicit affine column");

			RenderMatrix4 world = last;
			if (trial < 5)
			{
				world.setIdentity();
				const float edge[] = { 0.f, 1.e-6f, 1.000001e-6f, -2.f, 65537.f };
				world.values[0] = edge[trial];
			}
			if (trial == 5) memcpy(&world.values[14], &nanBits, sizeof(nanBits));
			if (trial == 6) memcpy(&world.values[6], &nanBits, sizeof(nanBits));
			struct alignas(16) Rows { unsigned before; float values[12]; unsigned after; } rows;
			rows.before = rows.after = 0xa5a5a5a5U;
			float normal[12];
			_mm_setcsr(controls);
			const bool valid = BuildLegacyInverseTransposeNormalMatrix(world, normal);
			const unsigned normalFlags = _mm_getcsr();
			_mm_setcsr(controls);
			const bool packed = Normal::build(world, rows.values);
			const unsigned observed = _mm_getcsr();
			if (packed != valid || observed != normalFlags ||
				memcmp(normal, rows.values, sizeof(normal)) || rows.before != 0xa5a5a5a5U ||
				rows.after != 0xa5a5a5a5U)
			{
				fprintf(stderr, "normal mode=%u trial=%u valid=%d/%d csr=%x/%x\n",
					mode, trial, int(valid), int(packed), normalFlags, observed);
				return Check(false, "inverse transpose bytes, singular result, flags and padding match");
			}
			const bool accepted = RigidInstancingWorldValid(world, normal);
			if (Normal::validWorld(world, rows.values) != accepted ||
				(accepted && memcmp(normal, rows.values, sizeof(normal))))
				return Check(false, "translated and exceptional worlds keep ordinary rigid admission");
		}
	}
	// This CPU-only mode exits immediately. It cannot change a live device.
	if (_putenv_s("RTS_DRAW_COLUMNS", "1") || detail::DrawColumnsRequested() ||
		_putenv_s("RTS_ZH_OPTIMIZATIONS", "")) return Check(false, "tools ignore draw columns");
	rts::performance::SelectZeroHourDefaults();
	if (!detail::DrawColumnsRequested() || _putenv_s("RTS_DRAW_COLUMNS", "10") ||
		detail::DrawColumnsRequested() || _putenv_s("RTS_DRAW_COLUMNS", "") || detail::DrawColumnsRequested())
		return Check(false, "draw columns require exact native title opt-in");
#endif
	return 0;
}

int TransformProducts()
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	const unsigned saved = _mm_getcsr();
	unsigned random = 0x359a819dU;
	const unsigned special[] = {
		0, 0x80000000U, 1, 0x80000001U, 0x00800000U,
		0x3f800000U, 0xbf800000U, 0x3f800001U, 0x7f7fffffU
	};
	int failures = 0;
	for (unsigned mode = 0; mode < 8 && !failures; ++mode)
	{
		const unsigned controls = 0x1f80U | ((mode & 3U) << 13) | ((mode & 4U) ? 0x8040U : 0U);
		for (unsigned trial = 0; trial < 2048; ++trial)
		{
			// Uneven offsets also exercise 4-byte aligned but unaligned SIMD loads.
			alignas(16) float a[17], b[18], expected[16], actual[20];
			for (unsigned j = 0; j < 32; ++j)
			{
				random = random * 1664525U + 1013904223U;
				unsigned bits = (random & 0x807fffffU) | ((94U + ((random >> 22) & 63U)) << 23);
				if (trial < 128) bits = special[(random >> 20) % 9];
				if (trial == 0) bits = j < 16 ? 0x80000000U : 0x3f800000U;
				memcpy(j < 16 ? a + j + 1 : b + j - 16 + 2, &bits, sizeof(bits));
			}
			actual[2] = actual[19] = -17.0f;
			_mm_setcsr(controls);
			detail::MultiplyMatricesScalar(a + 1, b + 2, expected);
			const unsigned flags = _mm_getcsr();
			_mm_setcsr(controls);
			detail::MultiplyMatrices(a + 1, b + 2, actual + 3);
			const unsigned after = _mm_getcsr();
			if (memcmp(expected, actual + 3, sizeof(expected)) != 0 ||
				actual[2] != -17.0f || actual[19] != -17.0f || after != flags)
			{
				fprintf(stderr, "matrix mode=%u trial=%u scalar csr=%x packed csr=%x\n", mode, trial, flags, after);
				++failures;
				break;
			}
		}
	}
	_mm_setcsr(saved);
	return failures;
#else
	return 0;
#endif
}

struct Fixture
{
	Fixture() : device(CreateD3D11RenderDevice()), context(0) {}
	~Fixture() { delete device; }

	bool Initialize()
	{
		RenderDeviceParameters parameters;
		parameters.backend = RENDER_BACKEND_D3D11;
		parameters.width = parameters.height = 64;
		parameters.enableVsync = false;
		if (device == 0 || device->initialize(parameters) != RENDER_RESULT_OK)
			return false;
		context = device->immediateContext();
		return context != 0;
	}

	bool Buffer(unsigned int binding, const void *data, size_t size,
		GpuHandle *handle, RenderUsage usage = RENDER_USAGE_DYNAMIC)
	{
		BufferDescriptor descriptor;
		descriptor.byteCount = size;
		descriptor.stride = binding == RENDER_BUFFER_VERTEX ? 16 : 2;
		descriptor.binding = binding;
		descriptor.usage = usage;
		return device->createBuffer(descriptor, data, data ? size : 0,
			handle) == RENDER_RESULT_OK;
	}

	bool Begin(GpuHandle vb, GpuHandle ib, RenderFormat format,
		unsigned int vertexOffset = 0, unsigned int indexOffset = 0)
	{
		LegacyLogicalState state;
		state.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		return context->beginFrame() == RENDER_RESULT_OK &&
			context->setLegacyState(state, RENDER_VERTEX_POSITION3_COLOR, 0) ==
				RENDER_RESULT_OK &&
			context->setVertexBuffer(vb, 16, vertexOffset) == RENDER_RESULT_OK &&
			context->setIndexBuffer(ib, format, indexOffset) == RENDER_RESULT_OK &&
			context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
				RENDER_RESULT_OK;
	}

	IRenderDevice *device;
	IRenderContext *context;
};

struct WindowedFixture : Fixture
{
	WindowedFixture() : window(CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
		0, 0, 64, 64, 0, 0, GetModuleHandleW(0), 0)) {}
	~WindowedFixture()
	{
		// Release the swap chain before its hidden HWND. The base destructor
		// then sees a null device and leaves the window lifetime independent.
		delete device;
		device = 0;
		if (window) DestroyWindow(window);
	}
	bool Initialize()
	{
		RenderDeviceParameters parameters;
		parameters.backend = RENDER_BACKEND_D3D11;
		parameters.window = window;
		parameters.width = parameters.height = 64;
		parameters.enableVsync = false;
		if (!window || !device || device->initialize(parameters) != RENDER_RESULT_OK)
			return false;
		context = device->immediateContext();
		return context != 0;
	}
	HWND window;
};

int ShadowBatchParity(WindowedFixture &fixture)
{
	struct XYZ { float x, y, z; };
	struct ColorVertex { float x, y, z; unsigned int color; };
	const ColorVertex cover[] = {
		{ -1, -1, .1f, 0xffffffffU }, { -1, 3, .1f, 0xffffffffU },
		{ 3, -1, .1f, 0xffffffffU }
	};
	const unsigned int count = RENDER_SHADOW_VOLUME_MAX;
	RenderShadowVolume volumes[count];
	std::vector<XYZ> xyz(16384);
	std::vector<unsigned short> indices(49152);
	for (unsigned int i = 0; i < count; ++i)
	{
		// Reverse groups of four, retain ascending submeshes, and use two
		// independent page offsets. The first batch also reaches both tails.
		RenderShadowVolume &v = volumes[i];
		const unsigned int slot = (count - 4 - (i & ~3U)) + (i & 3U);
		v.vertexStart = 16384 - 3 - 16 * slot;
		v.indexStart = 49152 - 3 - 6 * i;
		v.vertexCount = v.indexCount = 3;
		xyz[v.vertexStart] = { -.09f, -.16f, .4f };
		xyz[v.vertexStart + 1] = { .01f * (i % 7), .12f + .01f * (i % 9), .4f };
		xyz[v.vertexStart + 2] = { .09f, -.16f, .4f };
		indices[v.indexStart] = 0;
		indices[v.indexStart + 1] = (i & 1U) ? 1 : 2;
		indices[v.indexStart + 2] = (i & 1U) ? 2 : 1;
		v.world.values[12] = -.875f + .25f * (i % 8);
		v.world.values[13] = -.75f + .5f * (i / 8);
	}
	// A zero-based triangle for the final stencil visualization.
	indices[1] = 1; indices[2] = 2;
	GpuHandle vb, ib, fill;
	BufferDescriptor desc;
	desc.byteCount = xyz.size() * sizeof(XYZ);
	desc.stride = sizeof(XYZ);
	desc.usage = RENDER_USAGE_DYNAMIC;
	desc.binding = RENDER_BUFFER_VERTEX;
	int result = Check(fixture.device->supportsShadowBatch() &&
		fixture.device->createBuffer(desc, xyz.data(), desc.byteCount, &vb) == RENDER_RESULT_OK &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices.data(), indices.size() * 2, &ib) &&
		fixture.Buffer(RENDER_BUFFER_VERTEX, cover, sizeof(cover), &fill),
		"shadow batch capability and dynamic XYZ/R16 pages");
	if (result) return result;
	LegacyVertexLayout layout;
	layout.stride = sizeof(XYZ);
	layout.elementCount = 1;
	LegacyLogicalState state;
	state.pipeline.rasterizer.cullMode = RENDER_CULL_BACK;
	state.pipeline.blend.colorWriteMask = 0;
	state.pipeline.depthStencil.depthWrite = false;
	state.pipeline.depthStencil.stencilEnable = true;
	state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_INCREMENT;
	state.constants.view.values[12] = .03125f;
	state.constants.projection.values[5] = .9375f;
	state.constants.world = volumes[count - 1].world;
	std::vector<unsigned char> pixels(64 * 64 * 4), reference;
	IRenderContext *context = fixture.context;
	const unsigned int repeats = 19; // Wrap the 256 KiB append stream.
	for (unsigned int image = 0; image < 2; ++image)
	{
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			context->clear(RenderFloat4(0, 0, 0, 1), 1, 0) == RENDER_RESULT_OK &&
			context->setVertexBuffer(vb, sizeof(XYZ), 0) == RENDER_RESULT_OK &&
			context->setIndexBuffer(ib, RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK &&
			context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK &&
			context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK,
			"bind stencil-only volume pass");
		if (result) return result;
		if (image)
		{
			result |= Check(context->drawShadowBatch(volumes, 1) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->drawShadowBatch(volumes, count + 1) == RENDER_RESULT_INVALID_ARGUMENT,
				"shadow count bounds");
			result |= Check(context->updateBuffer(vb, xyz.data(), sizeof(XYZ), 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
				context->drawShadowBatch(volumes, count) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->updateBuffer(vb, xyz.data(), desc.byteCount, 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK,
				"discarded vertex page tail is inaccessible until republished");
			result |= Check(context->updateBuffer(ib, indices.data(), 6, 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
				context->drawShadowBatch(volumes, count) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->updateBuffer(ib, indices.data(), indices.size() * 2, 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK,
				"discarded index page tail is inaccessible until republished");
			const RenderShadowVolume saved = volumes[1];
			volumes[1].vertexStart = volumes[0].vertexStart;
			result |= Check(context->drawShadowBatch(volumes, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"reject overlapping palette assignments");
			volumes[1] = saved;
			volumes[1].vertexCount = 2;
			result |= Check(context->drawShadowBatch(volumes, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"reject local index spanning another volume before submission");
			volumes[1] = saved;
			state.pipeline.alphaTestEnable = true;
			result |= Check(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK &&
				context->drawShadowBatch(volumes, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"reject active pixel discard");
			state.pipeline.alphaTestEnable = false;
			result |= Check(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK,
				"restore stencil pass after rejection");
		}
		for (unsigned int repeat = 0; repeat < repeats; ++repeat)
		{
			if (image)
				result |= Check(context->drawShadowBatch(volumes, count) == RENDER_RESULT_OK,
					"ordered shadow batch including stream wrap");
			else
			{
				for (const RenderShadowVolume &v : volumes)
				{
					state.constants.world = v.world;
					result |= Check(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK &&
						context->drawIndexed(3, v.indexStart, v.vertexStart) == RENDER_RESULT_OK,
						"reference ordinary shadow volume");
				}
			}
			if (result) return result;
		}
		// Rely on the final ordinary world, VS, layout, and index page without
		// rebinding. The extra increment removes this triangle from the mask.
		result |= Check(context->drawIndexed(3, volumes[count - 1].indexStart,
			volumes[count - 1].vertexStart) == RENDER_RESULT_OK, "restored ordinary shadow bindings");
		LegacyLogicalState reveal;
		reveal.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		reveal.pipeline.depthStencil.stencilEnable = true;
		reveal.pipeline.depthStencil.stencilFunction = RENDER_COMPARE_EQUAL;
		reveal.pipeline.depthStencil.stencilReference = repeats;
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		result |= Check(context->setLegacyState(reveal, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OK &&
			context->setVertexBuffer(fill, sizeof(ColorVertex), 0) == RENDER_RESULT_OK &&
			context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
			context->endFrame() == RENDER_RESULT_OK &&
			fixture.device->captureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) == RENDER_RESULT_OK,
			"capture stencil coverage");
		if (!image) reference = pixels;
		else result |= Check(pixels == reference, "batched and ordinary stencil pixels match");
	}
	unsigned int covered = 0;
	for (size_t i = 0; i < reference.size(); i += 4)
		if (reference[i] > 240) ++covered;
	return result | Check(covered > 100 && covered < 2048, "reference has visible stencil silhouettes");
}

#if defined(_M_X64) || defined(__x86_64__)
int ImmutableShadowParity(WindowedFixture &fixture, bool planned)
{
	// Ordinary indexed draws use nonzero offsets and R32. Temporary XYZ/R16
	// bindings must not leak into the immediate draw following a run.
	struct XYZ { float x, y, z; };
	struct ColorVertex { float x, y, z; unsigned int color; };
	const XYZ xyz[] = { {}, { -.09f, -.16f, .4f }, { 0, .16f, .4f }, { .09f, -.16f, .4f } };
	const unsigned int indices[] = { 0, 0, 1, 2 };
	const unsigned short local[] = { 0, 1, 2 };
	const ColorVertex cover[] = {
		{ -1, -1, .1f, 0xffffffffU }, { -1, 3, .1f, 0xffffffffU }, { 3, -1, .1f, 0xffffffffU }
	};
	GpuHandle vb, ib, fill;
	BufferDescriptor desc;
	desc.byteCount = sizeof(xyz);
	desc.stride = sizeof(XYZ);
	desc.usage = RENDER_USAGE_IMMUTABLE;
	desc.binding = RENDER_BUFFER_VERTEX;
	int result = Check(fixture.device->supportsImmutableShadowBatch() &&
		fixture.device->createBuffer(desc, xyz, desc.byteCount, &vb) == RENDER_RESULT_OK &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &ib, RENDER_USAGE_IMMUTABLE) &&
		fixture.Buffer(RENDER_BUFFER_VERTEX, cover, sizeof(cover), &fill, RENDER_USAGE_IMMUTABLE),
		"opt-in immutable shadow stream and reference bindings");
	if (result) return result;

	using Block = ImmutableShadowGeometry;
	const unsigned count = Block::MaxDraws;
	// Exactly fill both aggregate limits. Only the final triangle of the
	// padded block is nondegenerate and it references the very last vertex.
	const unsigned tail = Block::MaxVertices - 3 * (count - 1);
	std::vector<XYZ> padded(tail);
	std::vector<unsigned short> elements(Block::MaxIndices - 3 * (count - 1));
	for (unsigned i = 0; i < 3; ++i)
	{
		padded[tail - 3 + i] = xyz[i + 1];
		elements[elements.size() - 3 + i] = static_cast<unsigned short>(tail - 3 + i);
	}
	const Block *smallBlock = Block::Create(xyz + 1, 3, local, 3);
	const Block *large = Block::Create(padded.data(), tail, elements.data(), static_cast<unsigned>(elements.size()));
	struct ReleaseBlocks
	{
		const Block *a, *b;
		~ReleaseBlocks() { if (a) a->Release(); if (b) b->Release(); }
	} release = { smallBlock, large };
	if (!smallBlock || !large) return Check(false, "sealed immutable test geometry");
	ImmutableShadowDraw draws[count] = {}, reverse[count / 2] = {};
	RenderMatrix4 worlds[count];
	for (unsigned i = 0; i < count; ++i)
	{
		RenderMatrix4 &world = worlds[i];
		world.values[1] = .125f;
		world.values[4] = -.0625f;
		world.values[12] = -.875f + .25f * (i % 8);
		world.values[13] = -.75f + .5f * (i / 8);
		draws[i].geometry = i + 1 == count ? large : smallBlock;
		for (unsigned row = 0; row < 3; ++row)
			for (unsigned column = 0; column < 4; ++column)
				draws[i].transform[row * 4 + column] = world.values[column * 4 + row];
	}
	for (unsigned i = 0; i < count / 2; ++i) reverse[i] = draws[count - 1 - 2 * i];
	LegacyVertexLayout layout;
	layout.stride = sizeof(XYZ);
	layout.elementCount = 1;
	LegacyLogicalState state;
	state.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	state.pipeline.blend.colorWriteMask = 0;
	state.pipeline.depthStencil.depthWrite = false;
	state.pipeline.depthStencil.stencilEnable = true;
	state.constants.view.values[12] = .03125f;
	state.constants.projection.values[5] = .9375f;
	std::vector<unsigned char> pixels(64 * 64 * 4), reference;
	for (unsigned image = 0; image < 3; ++image)
	{
		if (image == 2)
		{
			if (fixture.device->recoverDevice() != RENDER_RESULT_OK || !fixture.device->supportsImmutableShadowBatch())
				return Check(false, "immutable stream recreated after recovery");
			fixture.context = fixture.device->immediateContext();
		}
		IRenderContext *context = fixture.context;
		const auto bindOrdinary = [&]() {
			return context->setVertexBuffer(vb, sizeof(XYZ), sizeof(XYZ)) == RENDER_RESULT_OK &&
				context->setIndexBuffer(ib, RENDER_FORMAT_R32_UINT, sizeof(unsigned int)) == RENDER_RESULT_OK;
		};
		const auto bindWorld = [&](unsigned i) {
			state.constants.world = worlds[i];
			return context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK;
		};
		state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_INCREMENT;
		result |= Check(context && context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_INVALID_ARGUMENT &&
			context->beginFrame() == RENDER_RESULT_OK &&
			context->clear(RenderFloat4(0, 0, 0, 1), 1, 0) == RENDER_RESULT_OK &&
			context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK &&
			(image == 2 || bindOrdinary()) && bindWorld(count - 1), "immutable stencil pass setup");
		if (result) return result;
		if (planned && image)
		{
			if (image == 1)
			{
				// Different ordered keys containing duplicates require full
				// uploads. Force DISCARD, then test the new ring generation.
				for (unsigned i = 0; i < 30; ++i)
				{
					const Block *temporary = Block::Create(xyz + 1, 3, local, 3);
					if (!temporary) return Check(false, "temporary shadow block");
					ImmutableShadowDraw warm[] = { draws[count - 1], draws[0], draws[1] };
					warm[1].geometry = warm[2].geometry = temporary;
					result |= Check(bindWorld(1) && context->drawImmutableShadowBatch(warm, 3) == RENDER_RESULT_OK,
						"recycled addresses and duplicate geometry survive ring wrap");
					temporary->Release();
				}
				result |= Check(context->clear(RenderFloat4(0, 0, 0, 1), 1, 0) == RENDER_RESULT_OK,
					"clear after ring wrap");
			}
			struct Owned
			{
				const Block *blocks[4] = {};
				~Owned() { for (const auto *block : blocks) if (block) block->Release(); }
			} owned;
			ImmutableShadowDraw pair[4];
			for (unsigned i = 0; i < 4; ++i)
			{
				XYZ triangle[] = {xyz[1], xyz[2], xyz[3]};
				triangle[1].x += .018f * i;
				triangle[2].y += .025f * i;
				owned.blocks[i] = Block::Create(triangle, 3, local, 3);
				if (!owned.blocks[i]) return Check(false, "distinct immutable shape");
				pair[i] = draws[i];
				pair[i].geometry = owned.blocks[i];
			}
			if (image == 1)
			{
				// Check hits independently of optional driver allocation.
				auto plan = std::make_unique<ImmutableShadowPlan>();
				ImmutableShadowPlan::Request request;
				for (unsigned i = 0; i < 2; ++i)
				{
					const unsigned start = 96*i;
					result |= Check(plan->Find(pair + 2*i, 2, 6, start, request) == ImmutableShadowPlan::Upload,
						"new blocks require a full upload");
					plan->Remember(request, pair + 2*i, start, start + 72, start + 84, true);
				}
				result |= Check(plan->Find(pair + 2, 2, 6, 192, request) == ImmutableShadowPlan::Complete &&
					request.xyz == 96 && request.indices == 168 && request.palette == 180,
					"ordered run retains every stream offset");
				const ImmutableShadowDraw mixed[] = {pair[3],pair[0],pair[2],pair[1]};
				result |= Check(plan->Find(mixed, 4, 12, 192, request) == ImmutableShadowPlan::Positions &&
					request.span == 14 && request.bases[0] == 11 && request.bases[1] == 0 &&
					request.bases[2] == 8 && request.bases[3] == 3, "rebase across two XYZ regions");
				const ImmutableShadowDraw duplicate[] = {pair[0],pair[0]};
				result |= Check(plan->Find(duplicate, 2, 6, 192, request) == ImmutableShadowPlan::Upload,
					"one range cannot hold two palette IDs");
				result |= Check(plan->Find(pair + 2, 2, 6, 192, request) == ImmutableShadowPlan::Complete,
					"unchanged second group available for relocation");
				const unsigned distant = 65536 * 12;
				plan->Remember(request, pair + 2, distant, distant + 72, distant + 84, true);
				result |= Check(plan->Find(mixed, 4, 12, distant + 96, request) == ImmutableShadowPlan::Upload &&
					plan->Find(pair + 2, 2, 6, 0, request) == ImmutableShadowPlan::Upload,
					"R16 span overflow and failed upload cursor force fresh packing");
				plan->Discard();
				result |= Check(plan->Find(mixed, 4, 12, 192, request) == ImmutableShadowPlan::Upload &&
					plan->Find(pair + 2, 2, 6, 192, request) == ImmutableShadowPlan::Upload,
					"discard retires exact groups and positions together");
			}

			// Two forward batches must cancel a single differently ordered
			// reverse batch. Repeat with changed worlds on the same geometry.
			for (unsigned base : {8u, 16u})
			{
				for (unsigned i = 0; i < 4; ++i)
					memcpy(pair[i].transform, draws[base + i].transform, sizeof(pair[i].transform));
				state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_INCREMENT;
				result |= Check(bindWorld(base + 1) && context->drawImmutableShadowBatch(pair, 2) == RENDER_RESULT_OK &&
					bindWorld(base + 3) && context->drawImmutableShadowBatch(pair + 2, 2) == RENDER_RESULT_OK,
					"ordered shadow runs use current matrices");
				state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_DECREMENT;
				const ImmutableShadowDraw mixed[] = {pair[3],pair[0],pair[2],pair[1]};
				result |= Check(bindWorld(base + 1) && context->drawImmutableShadowBatch(mixed, 4) == RENDER_RESULT_OK,
					"regrouped shadow run restores the stencil");
			}
			state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_INCREMENT;
			result |= Check(bindWorld(count - 1), "restore first-pass world after residency checks");
			if (result) return result;
		}
		if (image == 1)
		{
			result |= Check(context->drawImmutableShadowBatch(nullptr, count) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->drawImmutableShadowBatch(draws, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->drawImmutableShadowBatch(draws, count + 1) == RENDER_RESULT_INVALID_ARGUMENT &&
				context->drawImmutableShadowBatch(draws, count - 1) == RENDER_RESULT_INVALID_ARGUMENT,
				"immutable count bounds and final-world mismatch");
			draws[1].geometry = nullptr;
			result |= Check(context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"immutable run cannot have a missing interior block");
			draws[1].geometry = large;
			result |= Check(context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"immutable run must fit both aggregate bounds");
			draws[1].geometry = smallBlock;
			const unsigned notFinite = 0x7fc00000U;
			memcpy(&draws[1].transform[3], &notFinite, sizeof(notFinite));
			result |= Check(context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"immutable run rejects a non-finite interior transform");
			draws[1].transform[3] = worlds[1].values[12];
			state.pipeline.alphaTestEnable = true;
			result |= Check(bindWorld(count - 1) &&
				context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_INVALID_ARGUMENT,
				"immutable shadow shader cannot bypass pixel discard");
			state.pipeline.alphaTestEnable = false;
			result |= Check(bindWorld(count - 1), "restore valid immutable pipeline");
		}
		if (!image)
		{
			for (unsigned i = 0; i < count; ++i)
				result |= Check(bindWorld(i) && context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
					"ordinary first pass");
		}
		else
		{
			result |= Check(context->drawImmutableShadowBatch(draws, count) == RENDER_RESULT_OK &&
				(image != 2 || bindOrdinary()), "full immutable run with or without prior IA bindings");
		}
		result |= Check(context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
			"ordinary extra increment uses restored R32, VB, offsets, layout and world");
		state.pipeline.depthStencil.stencilPass = RENDER_STENCIL_DECREMENT;
		if (!image)
		{
			for (unsigned i = 0; i < count / 2; ++i)
				result |= Check(bindWorld(count - 1 - 2 * i) && context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
					"ordinary reverse pass");
		}
		else
		{
			result |= Check(bindWorld(count - 1) && context->drawImmutableShadowBatch(reverse, 1) == RENDER_RESULT_OK &&
				bindWorld(1) && context->drawImmutableShadowBatch(reverse + 1, count / 2 - 1) == RENDER_RESULT_OK,
				"reverse run with singleton, stream wrap and append");
		}
		LegacyLogicalState reveal;
		reveal.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		reveal.pipeline.depthStencil.stencilEnable = true;
		reveal.pipeline.depthStencil.stencilFunction = RENDER_COMPARE_EQUAL;
		reveal.pipeline.depthStencil.stencilReference = 1;
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		result |= Check(context->setLegacyState(reveal, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OK &&
			context->setVertexBuffer(fill, sizeof(ColorVertex), 0) == RENDER_RESULT_OK &&
			context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK && context->endFrame() == RENDER_RESULT_OK &&
			fixture.device->captureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) == RENDER_RESULT_OK,
			"capture immutable stencil coverage");
		if (!image) reference = pixels;
		else result |= Check(pixels == reference, "immutable runs match ordinary two-pass stencil pixels");
		if (result) return result;
	}
	unsigned covered = 0;
	for (size_t i = 0; i < reference.size(); i += 4) if (reference[i] > 240) ++covered;
	return Check(covered > 100 && covered < 2048 && smallBlock->ReferenceCount() == 1 && large->ReferenceCount() == 1,
		"visible reference and no retained geometry after direct submission");
}
#endif

int ConstantArenaParity(WindowedFixture &fixture)
{
	struct Vertex { float x, y, z; unsigned int color; };
	const Vertex triangle[3] = {
		{ -.75f, -.75f, .5f, 0xffffffffU },
		{ 0, .75f, .5f, 0xffffffffU },
		{ .75f, -.75f, .5f, 0xffffffffU }
	};
	const unsigned short indices[3] = { 0, 1, 2 };
	GpuHandle vb, ib;
	int result = Check(fixture.Buffer(RENDER_BUFFER_VERTEX, triangle, sizeof(triangle),
		&vb, RENDER_USAGE_IMMUTABLE) && fixture.Buffer(RENDER_BUFFER_INDEX,
		indices, sizeof(indices), &ib, RENDER_USAGE_IMMUTABLE),
		"constant arena immutable parity buffers create");
	if (result) return result;
	std::vector<unsigned char> reference(64 * 64 * 4), pixels(reference.size());
	for (unsigned int image = 0; image < 5; ++image)
	{
		if (image == 2)
			result |= Check(fixture.device->setGamma(1.1f, 0, 1, false, false) == RENDER_RESULT_OK &&
				fixture.device->present() == RENDER_RESULT_OK &&
				fixture.device->setGamma(1, 0, 1, false, false) == RENDER_RESULT_OK,
				"constant arena presentation b0 transition restores ordinary drawing");
		if (image == 3)
		{
			result |= Check(fixture.device->recoverDevice() == RENDER_RESULT_OK,
				"constant arena device recovery recreates constants and immutable buffers");
			fixture.context = fixture.device->immediateContext();
		}
		if (image == 4)
			result |= Check(fixture.device->resize(80, 80) == RENDER_RESULT_OK &&
				fixture.device->resize(64, 64) == RENDER_RESULT_OK,
				"constant arena resize revokes stale pipeline bindings");
		if (result || fixture.context == 0) return result | 1;
		printf("CONSTANT_ARENA_GPU image=%u admitted=%u reference=%s\n", image,
			detail::D3D11TransformConstantArenaEnabled(fixture.device) ? 1U : 0U,
			image == 0 ? "one-draw-per-DISCARD-frame" : "42-draw-two-page-frame");
		for (unsigned int draw = 0; draw < 42; ++draw)
		{
			// Reference uses the identical shader and constants but one DISCARD
			// per frame. The batch submits two pages with one mid-frame wrap.
			if (image == 0 || draw == 0)
			{
				result |= Check(fixture.context->beginFrame() == RENDER_RESULT_OK &&
					fixture.context->setVertexBuffer(vb, sizeof(Vertex), 0) == RENDER_RESULT_OK &&
					fixture.context->setIndexBuffer(ib, RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK &&
					fixture.context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK,
					"constant arena parity frame and buffer bindings begin");
				if (draw == 0)
					result |= Check(fixture.context->clear(RenderFloat4(0, 0, 0, 1), 1, 0) ==
						RENDER_RESULT_OK, "constant arena parity clears once per image");
			}
			LegacyLogicalState state;
			state.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
			state.pipeline.alphaTestEnable = (draw & 1) != 0;
			state.pipeline.alphaFunction = RENDER_COMPARE_ALWAYS;
			state.pipeline.fogMode = RENDER_FOG_LINEAR;
			state.constants.world.values[0] = state.constants.world.values[5] = .125f;
			state.constants.world.values[12] = -.75f + .25f * (draw % 6);
			state.constants.world.values[13] = -.75f + .25f * (draw / 6);
			state.constants.fog.enabled = true;
			state.constants.fog.start = -1; state.constants.fog.end = 0;
			state.constants.fog.color = (draw & 1) ? RenderFloat4(1, 0, 0, 1) :
				RenderFloat4(0, 1, 0, 1);
			result |= Check(fixture.context->setLegacyState(state, RENDER_VERTEX_POSITION3_COLOR, 0) ==
				RENDER_RESULT_OK && fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
				fixture.context->setLegacyState(state, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OK &&
				fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
				"constant arena changing VS/PS constants and shader variants retain equal-state binding");
			if (image == 0 || draw == 41)
				result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK,
					"constant arena parity frame ends");
			if (result) return result;
		}
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		result |= Check(fixture.device->captureBackBuffer(&pixels[0], pixels.size(), 64 * 4,
			&format) == RENDER_RESULT_OK && format == RENDER_FORMAT_B8G8R8A8_UNORM,
			"constant arena real backend image captures");
		if (image == 0) reference = pixels;
		else result |= Check(pixels == reference,
			"constant arena wrap/recovery/resize pixels equal isolated DISCARD reference");
	}
	bool red = false, green = false;
	for (size_t pixel = 0; pixel < reference.size(); pixel += 4)
	{
		red = red || (reference[pixel + 2] > 240 && reference[pixel + 1] < 16);
		green = green || (reference[pixel + 1] > 240 && reference[pixel + 2] < 16);
	}
	result |= Check(red && green, "constant arena parity contains distinct PS colors, not clear pixels");
	// Unsupported options exercise the unchanged fallback here; admitted=0
	// must never be reported as GPU arena coverage. Map/device-removal failure
	// injection is not supplied by this fixture.
	return result;
}

double Milliseconds(const LARGE_INTEGER &begin, const LARGE_INTEGER &end,
	const LARGE_INTEGER &frequency)
{
	return 1000.0 * static_cast<double>(end.QuadPart - begin.QuadPart) /
		static_cast<double>(frequency.QuadPart);
}

int Performance(Fixture &fixture)
{
	// Degenerate triangles and a headless device isolate owner-thread cost.
	// This is backend validation timing, not game/render acceptance.
	const unsigned int indexCount = 65535;
	const unsigned int rangeCount = 512;
	const unsigned int repeats = 32;
	std::vector<unsigned char> vertices(rangeCount * 2 * 16, 0);
	std::vector<unsigned short> indices(indexCount);
	for (unsigned int i = 0; i < indexCount; ++i)
		indices[i] = static_cast<unsigned short>((i % rangeCount) * 2);
	GpuHandle full, partial, fragmented, ib;
	int result = Check(fixture.Buffer(RENDER_BUFFER_VERTEX, &vertices[0],
		vertices.size(), &full) &&
		fixture.Buffer(RENDER_BUFFER_VERTEX, 0, vertices.size(), &partial) &&
		fixture.Buffer(RENDER_BUFFER_VERTEX, 0, vertices.size(), &fragmented) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, &indices[0],
			indices.size() * sizeof(indices[0]), &ib), "performance buffers create");
	if (result) return result;
	result |= Check(fixture.device->updateBufferResource(partial, &vertices[0],
		vertices.size() - 16, 0, RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK,
		"performance partial interval publishes");
	for (unsigned int range = 0; range < rangeCount; ++range)
		result |= Check(fixture.device->updateBufferResource(fragmented,
			&vertices[range * 2 * 16], 16, range * 2 * 16,
			range == 0 ? RENDER_BUFFER_UPDATE_DISCARD :
				RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK,
			"performance fragmented interval publishes");
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	GpuHandle buffers[3] = { full, partial, fragmented };
	const char *names[3] = { "full", "partial-contiguous", "fragmented" };
	for (unsigned int kind = 0; kind < 3; ++kind)
	{
		result |= Check(fixture.Begin(buffers[kind], ib, RENDER_FORMAT_R16_UINT),
			"performance draw setup");
		LARGE_INTEGER begin, first, end;
		QueryPerformanceCounter(&begin);
		result |= Check(fixture.context->drawIndexed(indexCount, 0, 0) ==
			RENDER_RESULT_OK, "performance first draw validates");
		QueryPerformanceCounter(&first);
		for (unsigned int draw = 0; draw < repeats; ++draw)
			result |= Check(fixture.context->drawIndexed(indexCount, 0, 0) ==
				RENDER_RESULT_OK, "performance repeated draw validates");
		QueryPerformanceCounter(&end);
		double invalidatedDrawMilliseconds = 0.0;
		for (unsigned int draw = 0; draw < repeats; ++draw)
		{
			// Upload timing is deliberately outside draw timing. Each accepted
			// write advances the content version, even for identical bytes.
			result |= Check(fixture.device->updateBufferResource(ib, &indices[0],
				indices.size() * sizeof(indices[0]), 0,
				RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK,
				"performance content-version mutation publishes");
			LARGE_INTEGER invalidatedBegin, invalidatedEnd;
			QueryPerformanceCounter(&invalidatedBegin);
			result |= Check(fixture.context->drawIndexed(indexCount, 0, 0) ==
				RENDER_RESULT_OK, "performance invalidated draw validates");
			QueryPerformanceCounter(&invalidatedEnd);
			invalidatedDrawMilliseconds += Milliseconds(invalidatedBegin,
				invalidatedEnd, frequency);
		}
		result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK,
			"performance frame ends");
		printf("INDEX_VALIDATION_PERF kind=%s indices=%u ranges=%u repeats=%u "
			"first_ms=%.6f repeat_total_ms=%.6f invalidated_total_ms=%.6f\n", names[kind], indexCount,
			kind == 2 ? rangeCount : 1, repeats,
			Milliseconds(begin, first, frequency), Milliseconds(first, end, frequency),
			invalidatedDrawMilliseconds);
	}
	return result;
}

int VertexUpdatePerformance(Fixture &fixture)
{
	const unsigned int counts[2] = { 6144, 65535 };
	const unsigned int repeats = 32;
	const unsigned int usedVertices = 4096;
	std::vector<unsigned char> vertices((usedVertices + 1) * 16, 0);
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	int result = 0;
	for (unsigned int profile = 0; profile < 2; ++profile)
	{
		std::vector<unsigned short> indices(counts[profile]);
		for (unsigned int index = 0; index < counts[profile]; ++index)
			indices[index] = static_cast<unsigned short>(index % usedVertices);
		GpuHandle vb, ib;
		result |= Check(fixture.Buffer(RENDER_BUFFER_VERTEX, &vertices[0],
			vertices.size(), &vb) && fixture.Buffer(RENDER_BUFFER_INDEX,
				&indices[0], indices.size() * sizeof(indices[0]), &ib),
			"vertex-update performance buffers create");
		if (result) return result;
		const char *modes[4] = { "vb-preserve", "vb-no-overwrite",
			"vb-full-discard", "ib-preserve-control" };
		for (unsigned int mode = 0; mode < 4; ++mode)
		{
			result |= Check(fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
				fixture.context->drawIndexed(counts[profile], 0, 0) == RENDER_RESULT_OK,
				"vertex-update performance warm draw");
			double uploadMilliseconds = 0.0, drawMilliseconds = 0.0;
			for (unsigned int draw = 0; draw < repeats; ++draw)
			{
				LARGE_INTEGER begin, uploaded, end;
				QueryPerformanceCounter(&begin);
				// NO_OVERWRITE touches only the extra, unreferenced vertex, so
				// it does not overwrite any queued GPU vertex reads.
				const bool indexUpdate = mode == 3;
				const size_t offset = mode == 1 ? usedVertices * 16 : 0;
				const void *bytes = indexUpdate ? static_cast<const void *>(&indices[0]) :
					static_cast<const void *>(&vertices[offset]);
				const size_t size = indexUpdate ? indices.size() * sizeof(indices[0]) :
					(mode == 1 ? 16 : vertices.size());
				const RenderBufferUpdateMode updateMode = mode == 1 ?
					RENDER_BUFFER_UPDATE_NO_OVERWRITE : (mode == 2 ?
						RENDER_BUFFER_UPDATE_DISCARD : RENDER_BUFFER_UPDATE_PRESERVE);
				result |= Check(fixture.device->updateBufferResource(indexUpdate ? ib : vb,
					bytes, size, offset, updateMode) == RENDER_RESULT_OK,
					"vertex-update performance upload succeeds");
				QueryPerformanceCounter(&uploaded);
				result |= Check(fixture.context->drawIndexed(counts[profile], 0, 0) ==
					RENDER_RESULT_OK, "vertex-update performance physical validation succeeds");
				QueryPerformanceCounter(&end);
				uploadMilliseconds += Milliseconds(begin, uploaded, frequency);
				drawMilliseconds += Milliseconds(uploaded, end, frequency);
			}
			result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK,
				"vertex-update performance frame ends");
			printf("INDEX_SUMMARY_PERF profile=%s mode=%s indices=%u repeats=%u "
				"upload_total_ms=%.6f draw_total_ms=%.6f\n",
				profile == 0 ? "terrain" : "skinning-style", modes[mode],
				counts[profile], repeats, uploadMilliseconds, drawMilliseconds);
		}
	}
	return result;
}

int ShortDynamicRanges(Fixture &fixture)
{
	// The live region starts between vertices and ends before the allocated
	// page does. The independent oracle checks each referenced byte interval.
	unsigned char vertices[16 * 12] = {};
	unsigned short indices[32] = {};
	for (unsigned int i = 0; i < 32; ++i)
		indices[i] = static_cast<unsigned short>(3 + i % 5);
	GpuHandle vb, ib;
	const unsigned int begin = 37, end = 129;
	int result = Check(fixture.Buffer(RENDER_BUFFER_VERTEX, 0, sizeof(vertices), &vb) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &ib) &&
		fixture.device->updateBufferResource(vb, vertices + begin, end - begin, begin,
			RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT, 0, 2), "short dynamic draw fixture");
	if (result) return result;
	const int bases[] = { INT_MIN, -65535, -5, -2, -1, 0, 1, 2, INT_MAX };
	for (unsigned int offset = 0; offset <= 16; offset += 8)
	{
		if (fixture.context->setVertexBuffer(vb, 16, offset) != RENDER_RESULT_OK)
			return Check(false, "short dynamic vertex offset");
		for (unsigned int count = 1; count <= 25; ++count)
			for (int base : bases)
			{
				bool valid = true;
				for (unsigned int i = 0; i < count; ++i)
				{
					// 2-byte binding offset plus startIndex 2.
					const long long vertex = static_cast<long long>(indices[3 + i]) + base;
					const long long address = static_cast<long long>(offset) + 16 * vertex;
					if (address < begin || address + 16 > end)
						valid = false;
				}
				const RenderResult expected = valid ? RENDER_RESULT_OK : RENDER_RESULT_INVALID_ARGUMENT;
				result |= Check(fixture.context->drawIndexed(count, 2, base) == expected,
					"short R16 matches signed per-address oracle across cutoff");
			}
	}
	result |= Check(fixture.context->setVertexBuffer(vb, 16, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, UINT_MAX, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(UINT_MAX, 2, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(24, 8, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"dynamic short draws cannot wrap or overrun the index page");
	const unsigned short high = 65535;
	result |= Check(fixture.context->updateBuffer(ib, &high, sizeof(high), 2 * 26,
			RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(1, 25, -65532) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(1, 25, INT_MAX) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(1, 25, INT_MIN) == RENDER_RESULT_INVALID_ARGUMENT,
		"current last index and extreme signed bases determine admission");
	result |= Check(fixture.context->updateBuffer(ib, indices, 2 * 26, 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->updateBuffer(ib, indices + 26, 2, 2 * 26,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_OK &&
		fixture.context->updateBuffer(vb, vertices, 127, 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->updateBuffer(vb, vertices + 127, 1, 127,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(24, 2, 0) == RENDER_RESULT_OK,
		"discarded dynamic index and vertex tails require exact republication");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->destroyResource(vb) && fixture.device->destroyResource(ib),
		"short dynamic range cleanup");
	return result;
}

int SummaryCacheContract()
{
	using namespace rts::render::detail;
	IndexRangeSummaryCache summaries;
	IndexRangeSummaryKey key;
	key.indexBuffer = GpuHandle(4, 7);
	key.indexVersion = 9;
	key.firstIndexByte = 2;
	key.indexSize = 2;
	key.indexCount = 3;
	unsigned int minimum = 0, maximum = 0;
	int result = Check(!summaries.find(key, &minimum, &maximum),
		"raw summary starts cold");
	summaries.store(key, 0, 6);
	IndexedDrawValidationKey proof;
	proof.vertexBuffer = GpuHandle(1, 2); proof.indexBuffer = key.indexBuffer;
	proof.vertexVersion = 3; proof.indexVersion = key.indexVersion;
	proof.vertexOffset = 0; proof.vertexStride = 16;
	proof.firstIndexByte = key.firstIndexByte; proof.indexSize = key.indexSize;
	proof.indexCount = key.indexCount; proof.baseVertex = 0;
	IndexedDrawValidationCache proofs;
	proofs.store(proof);
	for (unsigned int upload = 0; upload < 3; ++upload)
	{
		++proof.vertexVersion;
		result |= Check(!proofs.contains(proof) &&
			summaries.find(key, &minimum, &maximum) && minimum == 0 && maximum == 6,
			"VB content versions revoke physical proof but retain raw IB extrema");
	}
	for (unsigned int field = 0; field < 6; ++field)
	{
		IndexRangeSummaryKey changed = key;
		if (field == 0) changed.indexBuffer = GpuHandle(5, 7);
		if (field == 1) changed.indexBuffer = GpuHandle(4, 8);
		if (field == 2) ++changed.indexVersion;
		if (field == 3) changed.firstIndexByte += 2;
		if (field == 4) changed.indexSize = 4;
		if (field == 5) ++changed.indexCount;
		result |= Check(!summaries.find(changed, &minimum, &maximum),
			"every exact IB identity/version/byte-range/format field participates");
	}
	// An accepted failed write has already advanced the IB version. The old
	// summary must miss even when the surviving bytes happen to be identical.
	IndexRangeSummaryKey failedWrite = key;
	++failedWrite.indexVersion;
	result |= Check(!summaries.find(failedWrite, &minimum, &maximum),
		"pre-mutation version advancement excludes an old summary after failure");
	summaries.clear();
	result |= Check(!summaries.find(key, &minimum, &maximum),
		"lifecycle and version-wrap clear cannot retain raw extrema");
	IndexRangeSummaryKey first[256];
	bool occupied[256] = { false };
	bool collision = false;
	for (unsigned int count = 1; count <= 257; ++count)
	{
		IndexRangeSummaryKey candidate = key;
		candidate.indexCount = count;
		const unsigned int slot = candidate.hash() % IndexRangeSummaryCache::CAPACITY;
		if (occupied[slot])
		{
			summaries.store(first[slot], 0, 6);
			summaries.store(candidate, 2, 3);
			result |= Check(!summaries.find(first[slot], &minimum, &maximum) &&
				summaries.find(candidate, &minimum, &maximum) && minimum == 2 && maximum == 3,
				"direct-map collision replaces rather than authorizes a different range");
			collision = true;
			break;
		}
		occupied[slot] = true;
		first[slot] = candidate;
	}
	result |= Check(collision && IndexRangeSummaryCache::CAPACITY == 256,
		"summary storage stays fixed at 256 entries");
	return result;
}

int DiscardThenPreserveMatchesFullUpload(Fixture &fixture)
{
	struct Vertex { float x, y, z; unsigned int color; };
	const Vertex triangle[3] = {
		{ -0.75f, -0.75f, 0.5f, 0xff00ff00U },
		{ 0.0f, 0.75f, 0.5f, 0xff00ff00U },
		{ 0.75f, -0.75f, 0.5f, 0xff00ff00U }
	};
	Vertex stale[6];
	Vertex initial[3];
	memcpy(initial, triangle, sizeof(initial));
	initial[1].color = 0xff0000ffU;
	for (unsigned int index = 0; index < 6; ++index)
	{ stale[index] = triangle[index % 3]; stale[index].color = 0xffff0000U; }
	unsigned short indices[6] = { 0, 1, 2, 3, 4, 5 };
	GpuHandle vb, reference, ib;
	int result = Check(fixture.Buffer(RENDER_BUFFER_VERTEX, stale, sizeof(stale), &vb) &&
		fixture.Buffer(RENDER_BUFFER_VERTEX, triangle, sizeof(triangle), &reference) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &ib),
		"DISCARD parity real buffers create with stale prefix and tail");
	if (result) return result;
	// Full DISCARD first, then shorten the initialized prefix. The old tail
	// remains inaccessible even though the allocated buffer is still larger.
	result |= Check(fixture.device->updateBufferResource(vb, stale, sizeof(stale), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(vb, initial, sizeof(initial), 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 3, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"partial DISCARD revokes stale vertex-tail initialization");
	// A partial PRESERVE must republish the retained CPU prefix as well as the
	// changed bytes. It cannot accidentally revive the uninitialized tail.
	result |= Check(fixture.device->updateBufferResource(vb, &triangle[1], sizeof(Vertex),
		sizeof(Vertex), RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(vb, triangle, sizeof(Vertex), sizeof(Vertex),
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_INVALID_ARGUMENT,
		"PRESERVE follows DISCARD and nonzero DISCARD offset is rejected");
	std::vector<unsigned char> pixels[2];
	RenderBackBufferInfo info;
	result |= Check(fixture.device->getBackBufferInfo(&info) == RENDER_RESULT_OK &&
		info.width == 64 && info.height == 64 && info.format == RENDER_FORMAT_B8G8R8A8_UNORM,
		"DISCARD parity real 64x64 swap-chain backbuffer info");
	if (result) return result;
	GpuHandle buffers[2] = { reference, vb };
	for (unsigned int image = 0; image < 2; ++image)
	{
		pixels[image].resize(static_cast<size_t>(info.width) * info.height * 4);
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		result |= Check(fixture.Begin(buffers[image], ib, RENDER_FORMAT_R16_UINT) &&
			fixture.context->clear(RenderFloat4(0, 0, 0, 1), 1, 0) == RENDER_RESULT_OK &&
			fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
			fixture.context->endFrame() == RENDER_RESULT_OK &&
			fixture.device->captureBackBuffer(&pixels[image][0], pixels[image].size(), info.width * 4,
				&format) == RENDER_RESULT_OK && format == info.format,
			"real backend draws and captures reference or DISCARD/PRESERVE image");
	}
	result |= Check(pixels[0] == pixels[1], "DISCARD/PRESERVE GPU pixels equal full-upload reference");
	bool colored = false;
	for (size_t pixel = 0; pixel + 3 < pixels[0].size(); pixel += 4)
		colored = colored || pixels[0][pixel] != 0 || pixels[0][pixel + 1] != 0 || pixels[0][pixel + 2] != 0;
	result |= Check(colored, "reference parity compares a rendered triangle, not two clear images");
	result |= Check(fixture.device->updateBufferResource(ib, indices, 3 * sizeof(indices[0]), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 3, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->recoverDevice() == RENDER_RESULT_OK,
		"partial index DISCARD retains prefix and reset completes");
	result |= Check(fixture.context->beginFrame() == RENDER_RESULT_OK &&
		fixture.context->setVertexBuffer(vb, sizeof(Vertex), 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->setIndexBuffer(ib, RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"reset cannot restore mutable DISCARD mirror as initialized GPU contents");
	result |= Check(fixture.device->updateBufferResource(vb, triangle, sizeof(triangle), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(ib, indices, 3 * sizeof(indices[0]), 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 3, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"post-reset DISCARD republishes only current initialized prefixes");
	return result;
}

int VertexUpdatesRetainOnlyRawSummary(Fixture &fixture)
{
	unsigned char vertices[8 * 16] = { 0 };
	unsigned short indices[3] = { 0, 2, 6 };
	GpuHandle vb, ib;
	int result = Check(fixture.Buffer(RENDER_BUFFER_VERTEX, vertices, sizeof(vertices), &vb) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &ib) &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
		"VB-only mutation proof and raw extrema seed");
	if (result) return result;
	result |= Check(fixture.device->updateBufferResource(vb, vertices, sizeof(vertices), 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(vb, vertices + 7 * 16, 16, 7 * 16,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
		"VB PRESERVE and unreferenced NO_OVERWRITE retain initialized coverage");
	result |= Check(fixture.device->updateBufferResource(vb, vertices, 16, 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"cached raw extrema cannot bypass referenced holes after VB DISCARD");
	result |= Check(fixture.device->updateBufferResource(vb, vertices + 2 * 16, 16, 2 * 16,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(vb, vertices + 6 * 16, 16, 6 * 16,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK,
		"cached extrema with unused holes still require exact referenced-index validation");
	indices[1] = 1; // Same min/max, but the middle reference is now a hole.
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"same-extrema IB mutation cannot hide a new referenced hole");
	indices[1] = 2;
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->setVertexBuffer(vb, 32, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->setVertexBuffer(vb, 16, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, -1) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(3, 0, 2) == RENDER_RESULT_INVALID_ARGUMENT,
		"retained extrema always revalidate current stride and signed base bounds");
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices[0]), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_OK,
		"IB initialized-byte coverage is checked before any summary hit");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->destroyResource(ib), "summarized index buffer releases");
	GpuHandle replacement;
	indices[0] = 8;
	result |= Check(fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &replacement) &&
		replacement.index() == ib.index() && replacement.generation() != ib.generation() &&
		fixture.Begin(vb, replacement, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"new IB generation cannot reuse prior raw extrema");
	return result;
}
}
#endif

int main(int argc, char **argv)
{
#if defined(RTS_RENDERER_HAS_D3D11)
	const bool performance = argc == 2 && strcmp(argv[1], "--performance") == 0;
	using namespace rts::render;
	if (argc == 2 && strcmp(argv[1], "--transform-products") == 0)
		return TransformProducts() || BatchTransforms();
	if (argc == 2 && strcmp(argv[1], "--rigid-range-proof") == 0)
		return RigidRangeValidation();
	if (argc == 2 && strcmp(argv[1], "--shadow-defaults") == 0)
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (rts::performance::Enabled("RTS_VOLUME_PLAN"))
			return Check(false, "tools start without the shadow plan");
		rts::performance::SelectZeroHourDefaults();
		WindowedFixture immutable;
		if (!rts::performance::Enabled("RTS_VOLUME_PLAN") || !immutable.Initialize())
			return Check(false, "Zero Hour selects the shadow plan before device creation");
		return ImmutableShadowParity(immutable, true);
#else
		return 77;
#endif
	}
	if (argc == 2 && strcmp(argv[1], "--shadow-batch") == 0)
	{
		if (const int failure = ShadowIndexWrites()) return failure;
		{
			WindowedFixture shadowFixture;
			int result = Check(SetEnvironmentVariableA("RTS_SHADOW_IMMUTABLE_RUNS", "10") &&
				shadowFixture.Initialize() && !shadowFixture.device->supportsImmutableShadowBatch(),
				"ordinary shadow backend initializes without exact opt-in");
			if (result) return result;
			ImmutableShadowDraw unavailable = {};
			result |= Check(shadowFixture.context->beginFrame() == RENDER_RESULT_OK &&
				shadowFixture.context->drawImmutableShadowBatch(&unavailable, 1) == RENDER_RESULT_UNSUPPORTED &&
				shadowFixture.context->endFrame() == RENDER_RESULT_OK, "inactive immutable backend declines work");
			if (!result) result = ShadowBatchParity(shadowFixture);
			if (result) return result;
		}
#if defined(_M_X64) || defined(__x86_64__)
		for (bool planned : {false, true})
		{
			WindowedFixture immutable;
			if (!SetEnvironmentVariableA("RTS_SHADOW_IMMUTABLE_RUNS", "1") ||
				!SetEnvironmentVariableA("RTS_VOLUME_PLAN", planned ? "1" : "0") || !immutable.Initialize())
				return Check(false, "opt-in immutable shadow backend initializes");
			const int failure = ImmutableShadowParity(immutable, planned);
			if (failure) return failure;
		}
		return 0;
#else
		return 0;
#endif
	}
	if (argc == 2 && strcmp(argv[1], "--constant-arena") == 0)
	{
		WindowedFixture arenaFixture;
		const int result = Check(arenaFixture.Initialize(), "constant arena real backend initializes");
		return result ? result : ConstantArenaParity(arenaFixture);
	}
	Fixture fixture;
	int result = Check(fixture.Initialize(), "indexed validation real backend initializes");
	if (result) return result;
	if (performance) return Performance(fixture);
	if (argc == 2 && strcmp(argv[1], "--vertex-update-performance") == 0)
		return VertexUpdatePerformance(fixture);
	result |= IndexExtrema();
	result |= ShortDynamicRanges(fixture);
	if (result) return result;
	result |= SummaryCacheContract();
	{
		WindowedFixture pixelFixture;
		result |= Check(pixelFixture.Initialize(), "DISCARD parity windowed real backend initializes");
		if (result) return result;
		result |= DiscardThenPreserveMatchesFullUpload(pixelFixture);
	}
	result |= VertexUpdatesRetainOnlyRawSummary(fixture);
	unsigned char vertices[4 * 16] = { 0 };
	unsigned short indices[6] = { 4, 0, 1, 2, 3, 0 };
	unsigned int wide[6] = { 4, 1, 2, 3, 4, 0xffffffffU };
	GpuHandle vb, ib, wideIb;
	result |= Check(fixture.Buffer(RENDER_BUFFER_VERTEX, vertices, sizeof(vertices), &vb) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, indices, sizeof(indices), &ib) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, wide, sizeof(wide), &wideIb),
		"indexed validation full buffers create");
	if (result) return result;
	result |= Check(fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT), "R16 draw begins");
	result |= Check(fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"fully initialized R16 buffer rejects physical overrun");
	result |= Check(fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"R16 unchanged valid subrange repeats");
	result |= Check(fixture.context->setVertexBuffer(vb, 32, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"vertex stride change cannot reuse the smaller-stride proof");
	result |= Check(fixture.context->setVertexBuffer(vb, 16, 0) == RENDER_RESULT_OK,
		"R16 stride restores after rejection probe");
	result |= Check(fixture.context->drawIndexed(3, 1, -1) == RENDER_RESULT_INVALID_ARGUMENT,
		"fully initialized R16 buffer rejects negative addressed vertex");
	result |= Check(fixture.context->drawIndexed(1, 4, 1) == RENDER_RESULT_INVALID_ARGUMENT,
		"R16 signed base rejects upper overrun");
	result |= Check(fixture.context->setVertexBuffer(vb, 16, 16) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(1, 4, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"R16 vertex binding offset enters physical bounds");
	result |= Check(fixture.context->setVertexBuffer(vb, 16, 0) == RENDER_RESULT_OK &&
		fixture.context->setIndexBuffer(ib, RENDER_FORMAT_R16_UINT, 2) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(1, 3, 1) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(0, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"R16 binding offset and start index select exact bytes");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK, "R16 frame ends");
	result |= Check(fixture.Begin(vb, wideIb, RENDER_FORMAT_R32_UINT), "R32 draw begins");
	result |= Check(fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(3, 1, -1) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(1, 5, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(1, 5, 1) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->setIndexBuffer(wideIb, RENDER_FORMAT_R32_UINT, 4) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0x40000000u, -1) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(0x40000003u, 0, -1) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(3, 0, -1) == RENDER_RESULT_OK,
		"R32 full buffers validate overrun overflow signed base and byte offset");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK, "R32 frame ends");
	// One byte range interpreted as R16 and R32 must have different proofs.
	unsigned short reinterpreted[2] = { 2, 3 };
	GpuHandle formatIb;
	result |= Check(fixture.Buffer(RENDER_BUFFER_INDEX, reinterpreted,
		sizeof(reinterpreted), &formatIb) &&
		fixture.Begin(vb, formatIb, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->setIndexBuffer(formatIb, RENDER_FORMAT_R32_UINT, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"R16 proof cannot authorize the same bytes interpreted as R32");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK,
		"format reinterpretation frame ends");
	std::vector<unsigned short> cacheRanges(300, 0);
	cacheRanges.back() = 4;
	GpuHandle cacheIb;
	result |= Check(fixture.Buffer(RENDER_BUFFER_INDEX, &cacheRanges[0],
		cacheRanges.size() * sizeof(cacheRanges[0]), &cacheIb) &&
		fixture.Begin(vb, cacheIb, RENDER_FORMAT_R16_UINT), "cache churn begins");
	for (unsigned int range = 0; range < 299; ++range)
		result |= Check(fixture.context->drawIndexed(1, range, 0) == RENDER_RESULT_OK,
			"more than 256 draw subranges remain valid");
	result |= Check(fixture.context->drawIndexed(1, 299, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"bounded cache churn preserves exact range rejection and evicted proof");
	result |= Check(fixture.context->drawIndexed(1, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"churned valid proof validates again and frame ends");
	unsigned char unorderedVertices[8 * 16] = { 0 };
	unsigned short unorderedIndices[9] = { 0, 2, 6, 0, 4, 6, 2, 4, 6 };
	GpuHandle unorderedVb, unorderedIb;
	result |= Check(fixture.Buffer(RENDER_BUFFER_VERTEX, 0, sizeof(unorderedVertices),
		&unorderedVb) && fixture.Buffer(RENDER_BUFFER_INDEX, unorderedIndices,
			sizeof(unorderedIndices), &unorderedIb), "unordered range buffers create");
	const unsigned int publishOrder[4] = { 6, 2, 4, 0 };
	for (unsigned int range = 0; range < 4; ++range)
		result |= Check(fixture.device->updateBufferResource(unorderedVb,
			unorderedVertices, 16, publishOrder[range] * 16,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK,
			"out-of-order interval publishes");
	result |= Check(fixture.Begin(unorderedVb, unorderedIb, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(9, 0, 0) == RENDER_RESULT_OK,
		"binary interval lookup accepts out-of-order publications");
	unorderedIndices[1] = 3;
	result |= Check(fixture.device->updateBufferResource(unorderedIb, unorderedIndices,
		sizeof(unorderedIndices), 0, RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(9, 0, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.device->updateBufferResource(unorderedVb, unorderedVertices, 5 * 16, 16,
			RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(9, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"overlapping adjacent publication merges sorted intervals exactly");

	// Seed a successful proof, then mutate the index content without rebinding.
	result |= Check(fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"mutable proof seeds");
	indices[2] = 4;
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"index PRESERVE invalidates successful proof");
	indices[2] = 2;
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"index DISCARD restores a valid exact proof");
	result |= Check(fixture.device->updateBufferResource(vb, vertices, 16, 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"vertex DISCARD invalidates successful proof and referenced holes");
	result |= Check(fixture.device->updateBufferResource(vb, vertices + 2 * 16, 16, 2 * 16,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK,
		"second disjoint vertex interval publishes");
	indices[1] = indices[2] = 0; indices[3] = 2;
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"fragmented proof accepts repeated references across unused holes");
	indices[2] = 1;
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.device->updateBufferResource(vb, vertices + 16, 16, 16,
			RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"index NO_OVERWRITE invalidates and filling vertex hole permits draw");
	// A rejected upload does not alter bytes or make an invalid proof valid.
	result |= Check(fixture.device->updateBufferResource(ib, indices, sizeof(indices), 1,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_OK,
		"rejected update preserves validated content");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->recoverDevice() == RENDER_RESULT_OK,
		"proof-bearing buffers recover");
	result |= Check(fixture.device->updateBufferResource(vb, vertices, 16, 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.device->updateBufferResource(ib, indices, sizeof(indices), 0,
			RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK &&
		fixture.Begin(vb, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"recovery cannot reuse proof for unpublished vertex ranges");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->destroyResource(vb), "original vertex resource releases");
	GpuHandle replacement;
	result |= Check(fixture.Buffer(RENDER_BUFFER_VERTEX, vertices, 16, &replacement) &&
		replacement.index() == vb.index() && replacement.generation() != vb.generation() &&
		fixture.Begin(replacement, ib, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 1, 0) == RENDER_RESULT_INVALID_ARGUMENT,
		"new vertex generation cannot reuse old proof");
	result |= Check(fixture.context->endFrame() == RENDER_RESULT_OK,
		"replacement generation frame ends");
	GpuHandle immutableVb, immutableIb;
	unsigned short immutableIndices[3] = { 0, 1, 2 };
	result |= Check(fixture.Buffer(RENDER_BUFFER_VERTEX, vertices, sizeof(vertices),
		&immutableVb, RENDER_USAGE_IMMUTABLE) &&
		fixture.Buffer(RENDER_BUFFER_INDEX, immutableIndices, sizeof(immutableIndices),
			&immutableIb, RENDER_USAGE_IMMUTABLE) &&
		fixture.Begin(immutableVb, immutableIb, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->endFrame() == RENDER_RESULT_OK &&
		fixture.device->recoverDevice() == RENDER_RESULT_OK &&
		fixture.Begin(immutableVb, immutableIb, RENDER_FORMAT_R16_UINT) &&
		fixture.context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK &&
		fixture.context->drawIndexed(3, 0, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		fixture.context->endFrame() == RENDER_RESULT_OK,
		"immutable recovery rebuilds physical bounds proofs from retained index source");
	if (result == 0) printf("D3D11 indexed validation tests passed.\n");
	return result;
#else
	(void)argc; (void)argv;
	fprintf(stderr, "D3D11 backend is required for indexed validation tests.\n");
	return 1;
#endif
}
