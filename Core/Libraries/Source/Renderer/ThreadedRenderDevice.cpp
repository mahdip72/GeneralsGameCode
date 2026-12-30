#include "Renderer/ThreadedRenderDevice.h"
#include "Renderer/DeferredSortedSprites.h"
#include "DeferredSpritePack.h"
#include "ThreadedDrawBytes.h"
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
#include <bit>
#include <optional>
#endif
#include "Lib/NativePerformance.h"
#if defined(_WIN64)
#include "Renderer/ImmutableShadowBatch.h"
#include "Renderer/NativeBufferUpload.h"
#endif
#include "Renderer/RigidInstancingPolicy.h"
#include "Lib/JobSystem.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "Lib/NativePerformanceWin.h"
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#endif
#endif
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/PresentCadence.h"
#ifdef RTS_HAS_PRESENT_CADENCE
#include "Renderer/OffscreenBenchmark.h"
#endif
#include "RenderPipelineStallTrace.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <climits>
#include <cstddef>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

namespace rts
{
namespace render
{
ThreadedRenderOptions::ThreadedRenderOptions() : serial(false), deferSprites(false), sortedCohorts(false), fastState(false), uploadStream(false),
	streamPages(false), drawPages(false),
	meshPackets(false), packetAppend(false), packetCopy(false), shadowPacket(false), shadowLayout(false), ownerView(false),
	maxFramesInFlight(3), maxPacketBytes(256 * 1024 * 1024 + 64 * 1024),
	maxPacketCommands(65536), resourceCapacity(65536)
{
	const char *setting = rts::performance::Option("RTS_SORTED_COHORT");
	sortedCohorts = setting && std::strcmp(setting, "1") == 0;
	setting = rts::performance::Option("RTS_QUEUE_FAST_STATE");
	fastState = setting && std::strcmp(setting, "1") == 0;
#if defined(_WIN64)
	setting = rts::performance::Option("RTS_UPLOAD_STREAM");
	uploadStream = setting && std::strcmp(setting, "1") == 0;
	setting = rts::performance::Option("RTS_MESH_PACKETS");
	meshPackets = setting && std::strcmp(setting, "1") == 0;
	setting = std::getenv("RTS_PACKET_APPEND");
	packetAppend = setting && std::strcmp(setting, "1") == 0;
	setting = std::getenv("RTS_PACKET_COPY");
	packetCopy = setting && std::strcmp(setting, "1") == 0;
#if defined(_M_X64) || defined(__x86_64__)
	deferSprites = rts::performance::IsOne(rts::performance::Option("RTS_SORTED_DEFER"));
	setting = rts::performance::Option("RTS_STREAM_PAGES");
	streamPages = setting && std::strcmp(setting, "1") == 0;
	setting = rts::performance::Option("RTS_DRAW_PAGES");
	drawPages = setting && std::strcmp(setting, "1") == 0;
	setting = rts::performance::Option("RTS_SHADOW_PACKET");
	shadowPacket = setting && std::strcmp(setting, "1") == 0;
	shadowLayout = rts::performance::IsOne(std::getenv("RTS_SHADOW_LAYOUT"));
	setting = rts::performance::Option("RTS_OWNER_VIEW");
	ownerView = setting && std::strcmp(setting, "1") == 0;
#endif
#endif
}
ThreadedRenderFrameCompletion::ThreadedRenderFrameCompletion() : sequence(0),
	result(RENDER_RESULT_OK), displayRejection(RENDER_RESULT_OK),
	resourceFailure(false), rejectedOutputOnly(false), presented(false), operational(false) {}
ThreadedRenderMetrics::ThreadedRenderMetrics() : submittedFrames(0),
	completedFrames(0), failedFrames(0), producerOverlapFrames(0),
	backpressureWaits(0), producerWaitNanoseconds(0), ownerExecutionNanoseconds(0),
	rejectedPackets(0), sortedCohorts(0), sortedCohortDraws(0),
	deferredSpriteUploads(0), deferredSpriteTriangles(0), deferredSpriteDraws(0),
	deferredSpritePackOrdinary(0), deferredSpritePackIdentical(0), deferredSpritePackBlend(0),
	deferredSpriteDirectRuns(0),
	spriteTargetCalls(0), spriteViewportCalls(0),
	pendingPackets(0), peakPendingPackets(0), peakPacketBytes(0),
	meshDraws(0), meshBindingHits(0), meshInputReuses(0), meshWorldPatches(0),
	meshLightPatches(0), meshBytesAvoided(0), directLayoutWrites(0), chunkedUploadBytes(0),
	directShadowBatches(0), shadowLayoutPatches(0), dynamicVertexBytes(0), pagedVertexBytes(0), pagedPreserveBytes(0),
	directRangeCommands(0), directRangeDraws(0), packetLaneWrites(0), packetLaneProbes(0) {}
namespace
{
void InitializeThreadedIndexedDrawDefaults(ThreadedIndexedDraw &draw)
{
	draw.vertexFormat = RENDER_VERTEX_POSITION3_COLOR;
	draw.useVertexFormat = false;
	draw.texturePresenceMask = 0;
	draw.vertexStride = 0;
	draw.vertexOffset = 0;
	draw.indexOffset = 0;
	draw.indexFormat = RENDER_FORMAT_R16_UINT;
	draw.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
	draw.bindIndexBuffer = true;
	draw.indexCount = 0;
	draw.startIndex = 0;
	draw.baseVertex = 0;
}
}

ThreadedIndexedDraw::ThreadedIndexedDraw()
{
	InitializeThreadedIndexedDrawDefaults(*this);
}

ThreadedIndexedDraw::ThreadedIndexedDraw(
	const LegacyLogicalState &initialState) : state(initialState)
{
	InitializeThreadedIndexedDrawDefaults(*this);
}

ThreadedIndexedInstancedDraw::ThreadedIndexedInstancedDraw() : instanceCount(0) {}
ThreadedIndexedInstancedDraw::ThreadedIndexedInstancedDraw(
	const LegacyLogicalState &initialState) : shared(initialState), instanceCount(0) {}

namespace
{
typedef detail::RenderPipelineStallTrace StallTrace;
typedef std::chrono::steady_clock Clock;
uint64_t Nanoseconds(Clock::duration duration)
{
	return static_cast<uint64_t>(std::chrono::duration_cast<
		std::chrono::nanoseconds>(duration).count());
}

void DispatchSentWindowMessages()
{
#ifdef _WIN32
	// DXGI may SendMessage to the window's producer while executing on the
	// render owner. Do not DispatchMessage/GetMessage here: posted game/input
	// events would re-enter the engine inside a render transaction. PeekMessage
	// services nonqueued sent messages even though no posted message is removed.
	MSG message;
	PeekMessageW(&message, 0, WM_NULL, WM_NULL, PM_NOREMOVE | PM_QS_SENDMESSAGE);
#endif
}

RenderResult FirstFailure(RenderResult first, RenderResult next)
{
	if (next == RENDER_RESULT_DEVICE_REMOVED) return next;
	return first == RENDER_RESULT_OK ? next : first;
}

bool HasValidInstancedRecordShape(const ThreadedIndexedInstancedDraw &draw)
{
	// Instanced records always carry a declaration and their own index binding.
	return draw.instanceCount >= 2 && draw.instanceCount <= RENDER_RIGID_INSTANCE_MAX &&
		draw.shared.bindIndexBuffer && !draw.shared.useVertexFormat;
}

bool IsKnownPrimitiveTopology(RenderPrimitiveTopology topology)
{
	switch (topology)
	{
	case RENDER_PRIMITIVE_TRIANGLE_LIST:
	case RENDER_PRIMITIVE_TRIANGLE_STRIP:
	case RENDER_PRIMITIVE_LINE_LIST:
	case RENDER_PRIMITIVE_LINE_STRIP:
		return true;
	default:
		return false;
	}
}

uint64_t PackHandle(GpuHandle handle)
{
	return (static_cast<uint64_t>(handle.index()) << 32) | handle.generation();
}

const char *ShortOperationName(const char *function)
{
	if (function == 0) return "unknown";
	const char *name = function;
	for (const char *cursor = function; *cursor != '\0'; ++cursor)
		if (cursor[0] == ':' && cursor[1] == ':') name = cursor + 2;
	return name;
}

void TraceProducerFailure(uint64_t sequence, RenderResult result,
	const char *operation, unsigned int sourceLine, bool recording, bool ended,
	uint64_t argument0, uint64_t argument1, uint64_t argument2,
	uint64_t argument3)
{
	// This runs only after a producer-side failure.  The normal Release path
	// performs no environment lookup, formatting, file open, or allocation.
	const char *path = std::getenv("RTS_RENDER_FAILURE_TRACE");
	if (path == 0 || path[0] == '\0') return;
	std::FILE *trace = std::fopen(path, "ab");
	if (trace != 0)
	{
		std::fprintf(trace,
			"renderer_failure source=producer frame=%llu op=%s line=%u result=%d recording=%u ended=%u arg0=%llu arg1=%llu arg2=%llu arg3=%llu\r\n",
			static_cast<unsigned long long>(sequence),
			ShortOperationName(operation), sourceLine,
			static_cast<int>(result), recording ? 1U : 0U, ended ? 1U : 0U,
			static_cast<unsigned long long>(argument0),
			static_cast<unsigned long long>(argument1),
			static_cast<unsigned long long>(argument2),
			static_cast<unsigned long long>(argument3));
		std::fclose(trace);
	}
}

template <typename Call> RenderResult BackendCall(Call call)
{
	try { return call(); }
	catch (const std::bad_alloc &) { return RENDER_RESULT_OUT_OF_MEMORY; }
	catch (...) { return RENDER_RESULT_FAILED; }
}

bool Multiply(size_t a, size_t b, size_t *value)
{
	if (a && b > (std::numeric_limits<size_t>::max)() / a) return false;
	*value = a * b;
	return true;
}

unsigned int PixelBytes(RenderFormat format)
{
	switch (format)
	{
	case RENDER_FORMAT_R8G8_SNORM: case RENDER_FORMAT_R16_UINT: return 2;
	case RENDER_FORMAT_R8G8B8A8_UNORM: case RENDER_FORMAT_B8G8R8A8_UNORM:
	case RENDER_FORMAT_D24_UNORM_S8_UINT: case RENDER_FORMAT_R32_UINT: return 4;
	default: return 0;
	}
}

bool SameTexture(const TextureDescriptor &a, const TextureDescriptor &b)
{
	return a.width == b.width && a.height == b.height && a.mipCount == b.mipCount &&
		a.arrayCount == b.arrayCount && a.dimension == b.dimension && a.format == b.format &&
		a.binding == b.binding && a.usage == b.usage;
}

enum Operation
{
	OP_BEGIN, OP_CREATE_BUFFER, OP_CREATE_TEXTURE, OP_REFRESH_TEXTURE,
	OP_DESTROY, OP_UPDATE_BUFFER, OP_CLEAR, OP_TARGETS, OP_VIEWPORT,
	OP_LEGACY_STATE, OP_LEGACY_LAYOUT, OP_VERTEX_BUFFER, OP_INDEX_BUFFER,
	OP_TEXTURE, OP_TOPOLOGY, OP_DRAW, OP_DRAW_INDEXED, OP_COPY_COLOR,
	OP_INDEXED_DRAW_RECORD, OP_DRAW_INDEXED_INSTANCED, OP_INDEXED_INSTANCED_DRAW_RECORD,
	OP_SHADOW_DRAW_RECORD, OP_RIGID_RANGE_DRAW_RECORD, OP_IMMUTABLE_SHADOW_BATCH,
	OP_SORTED_COHORT, OP_LIT_RIGID_RANGE_DRAW_RECORD, OP_DEFERRED_SPRITES
};
const char *OwnerOperationName(Operation operation)
{
	switch (operation)
	{
	case OP_BEGIN: return "begin";
	case OP_CREATE_BUFFER: return "create-buffer";
	case OP_CREATE_TEXTURE: return "create-texture";
	case OP_REFRESH_TEXTURE: return "refresh-texture";
	case OP_DESTROY: return "destroy";
	case OP_UPDATE_BUFFER: return "update-buffer";
	case OP_CLEAR: return "clear";
	case OP_TARGETS: return "targets";
	case OP_VIEWPORT: return "viewport";
	case OP_LEGACY_STATE: return "state";
	case OP_LEGACY_LAYOUT: return "layout";
	case OP_VERTEX_BUFFER: return "vertex-buffer";
	case OP_INDEX_BUFFER: return "index-buffer";
	case OP_TEXTURE: return "texture";
	case OP_TOPOLOGY: return "topology";
	case OP_DRAW: return "draw";
	case OP_DRAW_INDEXED: return "draw-indexed";
	case OP_COPY_COLOR: return "copy-color";
	case OP_INDEXED_DRAW_RECORD: return "indexed-record";
	case OP_DRAW_INDEXED_INSTANCED: return "draw-indexed-instanced";
	case OP_SHADOW_DRAW_RECORD: return "shadow-record";
	case OP_SORTED_COHORT: return "sorted-cohort";
	case OP_DEFERRED_SPRITES: return "deferred-sprites";
	case OP_IMMUTABLE_SHADOW_BATCH: return "immutable-shadow-batch";
	case OP_RIGID_RANGE_DRAW_RECORD: return "rigid-range-record";
	case OP_LIT_RIGID_RANGE_DRAW_RECORD: return "lit-rigid-range-record";
	case OP_INDEXED_INSTANCED_DRAW_RECORD: return "indexed-instanced-record";
	default: return "unknown";
	}
}
enum Control { CONTROL_NONE, CONTROL_FENCE, CONTROL_CAPTURE,
	CONTROL_RESIZE, CONTROL_RECOVER, CONTROL_DEBUG_COUNT, CONTROL_REPORT,
	CONTROL_ROLLBACK_RESOURCE, CONTROL_SET_SWAP_INTERVAL,
	CONTROL_GET_SWAP_INTERVAL, CONTROL_SET_GAMMA, CONTROL_GET_GAMMA,
	CONTROL_CONFIGURE_RESOURCE_FAULT, CONTROL_GET_RESOURCE_STATISTICS,
	CONTROL_RESOURCE_FENCE };

struct Command
{
	explicit Command(Operation value) : operation(value), handle(),
		payloadOffset(0), dataOffset(0), dataBytes(0), destinationOffset(0),
		signedValue(0)
	{
		std::memset(integers, 0, sizeof(integers));
		std::memset(floats, 0, sizeof(floats));
	}
	Operation operation;
	GpuHandle handle;
	size_t payloadOffset, dataOffset, dataBytes, destinationOffset;
	unsigned int integers[4];
	float floats[6];
	int signedValue;
};
struct TextureSpan { size_t offset, rowPitch, slicePitch; };
struct LayoutState { LegacyLogicalState state; LegacyVertexLayout layout; };
constexpr size_t ShadowLayoutPatchBytes = sizeof(RenderMatrix4) + sizeof(LegacyVertexLayout);
static_assert(ShadowLayoutPatchBytes < sizeof(LayoutState));

struct InitializedRange
{
	InitializedRange() : begin(0), end(0) {}
	InitializedRange(size_t requestedBegin, size_t requestedEnd) :
		begin(requestedBegin), end(requestedEnd) {}
	size_t begin, end;
};

struct InitializedRangeUpdate
{
	size_t first, last;
	InitializedRange range;
};

InitializedRangeUpdate PrepareInitializedRangeUpdate(
	std::vector<InitializedRange> &ranges, size_t offset, size_t bytes, bool discard)
{
	InitializedRangeUpdate update = { 0, ranges.size(),
		InitializedRange(offset, offset + bytes) };
	if (!discard)
	{
		// Contiguous streaming uploads usually extend the last initialized range.
		if (!ranges.empty() && ranges.back().begin <= offset && offset <= ranges.back().end)
		{
			update.first = ranges.size() - 1;
			update.range.begin = ranges.back().begin;
			update.range.end = (std::max)(update.range.end, ranges.back().end);
			return update;
		}
		while (update.first < ranges.size() && ranges[update.first].end < offset)
			++update.first;
		update.last = update.first;
		while (update.last < ranges.size() && ranges[update.last].begin <= update.range.end)
		{
			const InitializedRange &existing = ranges[update.last++];
			update.range.begin = (std::min)(update.range.begin, existing.begin);
			update.range.end = (std::max)(update.range.end, existing.end);
		}
	}
	// Reserve before issuing the backend upload. Merging or replacing a range
	// never needs more space, and a failed upload leaves no partial update.
	if (update.first == update.last && ranges.size() == ranges.capacity())
		ranges.reserve(ranges.size() + 1);
	return update;
}

void ApplyInitializedRangeUpdate(std::vector<InitializedRange> &ranges,
	const InitializedRangeUpdate &update)
{
	if (update.first == update.last)
	{
		ranges.insert(ranges.begin() + update.first, update.range);
		return;
	}
	ranges[update.first] = update.range;
	ranges.erase(ranges.begin() + update.first + 1, ranges.begin() + update.last);
}

bool IsInitializedRange(const std::vector<InitializedRange> &ranges,
	size_t offset, size_t bytes)
{
	if (!bytes || offset > size_t(-1) - bytes) return false;
	const size_t end = offset + bytes;
	for (size_t index = 0; index < ranges.size(); ++index)
	{
		if (ranges[index].begin <= offset && ranges[index].end >= end)
			return true;
		if (ranges[index].begin > offset) break;
	}
	return false;
}

// Each operand comes from a 32-bit draw field. On a 64-bit owner,
// UINT_MAX * UINT_MAX + UINT_MAX fits without dividing by the stride.
// IsInitializedRange still checks the sum of the two byte spans.
inline bool InitializedDrawRange(const std::vector<InitializedRange> &ranges,
	unsigned int offset, unsigned int stride, unsigned int first, unsigned int count)
{
	if (!stride || !count) return false;
	if constexpr (sizeof(size_t) < 2 * sizeof(unsigned int))
	{
		if (first > (size_t(-1) - offset) / stride || count > size_t(-1) / stride)
			return false;
	}
	return IsInitializedRange(ranges, offset + static_cast<size_t>(first) * stride,
		static_cast<size_t>(count) * stride);
}

struct Reply
{
	Reply() : done(false), result(RENDER_RESULT_OK), format(RENDER_FORMAT_UNKNOWN),
		rowPitch(0), count(0), width(0), height(0), interval(0),
		gamma(1.0f), brightness(0.0f), contrast(1.0f), calibrate(false),
		useLimit(true), recovered(false), faultPoint(RENDER_RESOURCE_FAULT_NONE),
		faultFailOnInvocation(0), faultResult(RENDER_RESULT_FAILED),
		statistics(), handle() {}
	bool done;
	RenderResult result;
	RenderFormat format;
	size_t rowPitch;
	unsigned int count, width, height, interval;
	float gamma, brightness, contrast;
	bool calibrate, useLimit, recovered;
	RenderResourceFaultPoint faultPoint;
	unsigned int faultFailOnInvocation;
	RenderResult faultResult;
	RenderResourceStatistics statistics;
	GpuHandle handle;
	std::vector<unsigned char> pixels;
};

// Only live elements follow the common draw. Counts in the command delimit
// the worlds, ranges and optional lighting changes without unused slots.
static_assert(std::is_trivially_copyable<RenderRigidLightRun>::value &&
	std::is_trivially_copyable<RenderRigidRange>::value &&
	std::is_trivially_copyable<RenderMatrix4>::value, "Range payloads own value snapshots");
bool IsRigidRangeRecord(Operation op)
{
	return op == OP_RIGID_RANGE_DRAW_RECORD || op == OP_LIT_RIGID_RANGE_DRAW_RECORD;
}
// Producer-only view. Capture both extents before any packet reservation
// can pump messages. Only the pointed-to values enter the packet.
struct RigidRangeSource
{
	const RenderMatrix4 *worlds;
	const RenderRigidRange *ranges;
	const RenderRigidLightRun *runs;
	unsigned int count, runCount;
};
// A facade loan lasts only through synchronous packet admission. The packet
// stores the active worlds at their ordinary offsets, never this pointer.
struct InstancedSource
{
	const RenderMatrix4 *worlds;
	unsigned int count;
};
constexpr unsigned int InstancedLoanTag = 0x80000000u;
const size_t RigidRangeStride = sizeof(RenderMatrix4) + sizeof(RenderRigidRange);
size_t RigidRangeBytes(unsigned int count, unsigned int runCount)
{
	return sizeof(ThreadedIndexedDraw) + count * RigidRangeStride + runCount * sizeof(RenderRigidLightRun);
}

bool ValidRigidRanges(const ThreadedIndexedDraw &draw, const RenderMatrix4 *worlds,
	const RenderRigidRange *ranges, unsigned int count, size_t vertexBytes, size_t indexBytes,
	const std::vector<InitializedRange> *vertices = nullptr,
	const std::vector<InitializedRange> *indices = nullptr)
{
	if (count < 2 || count > RENDER_RIGID_INSTANCE_MAX ||
		!draw.bindIndexBuffer || draw.useVertexFormat || !draw.vertexStride ||
		draw.indexFormat != RENDER_FORMAT_R16_UINT || draw.indexOffset % 2 ||
		draw.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		draw.vertexOffset > vertexBytes || draw.indexOffset > indexBytes ||
		draw.indexCount != ranges[0].indexCount || draw.startIndex != ranges[0].startIndex ||
		draw.baseVertex != ranges[0].baseVertex ||
		std::memcmp(&draw.state.constants.world, worlds, sizeof(RenderMatrix4)) != 0)
		return false;

	const size_t vertexCapacity = (vertexBytes - draw.vertexOffset) / draw.vertexStride;
	const size_t indexCapacity = (indexBytes - draw.indexOffset) / 2;
	for (unsigned int i = 0; i < count; ++i)
	{
		const RenderRigidRange &range = ranges[i];
		// Indexed addressing uses the signed base and minimum raw R16
		// index. Check capacities before computing any byte products.
		const int64_t first = static_cast<int64_t>(range.baseVertex) + range.minimumVertexIndex;
		if (!range.vertexCount || range.minimumVertexIndex >= 65536U ||
			range.vertexCount > 65536U - range.minimumVertexIndex ||
			first < 0 || static_cast<uint64_t>(first) > vertexCapacity ||
			range.vertexCount > vertexCapacity - static_cast<size_t>(first) ||
			!range.indexCount || range.indexCount % 3 || range.startIndex > indexCapacity ||
			range.indexCount > indexCapacity - range.startIndex)
			return false;
		if (vertices && !IsInitializedRange(*vertices,
			draw.vertexOffset + static_cast<size_t>(first) * draw.vertexStride,
			static_cast<size_t>(range.vertexCount) * draw.vertexStride))
			return false;
		if (indices && !IsInitializedRange(*indices,
			draw.indexOffset + static_cast<size_t>(range.startIndex) * 2,
			static_cast<size_t>(range.indexCount) * 2))
			return false;
	}
	return true;
}

// Every original state has a complete draw immediately after its start.
// Later records can reference its exact layout and buffer bindings within
// this packet. Per-draw offsets, indices and textures are independent.
static_assert(std::is_standard_layout<ThreadedIndexedDraw>::value &&
	std::is_standard_layout<ThreadedIndexedInstancedDraw>::value &&
	std::is_standard_layout<ThreadedShadowDraw>::value &&
	std::is_trivially_copyable<ThreadedShadowDraw>::value &&
	offsetof(ThreadedShadowDraw, shared) == 0 &&
	offsetof(ThreadedIndexedDraw, state) == 0 &&
	offsetof(ThreadedIndexedDraw, layout) == sizeof(LegacyLogicalState) &&
	offsetof(ThreadedIndexedInstancedDraw, shared) == 0 &&
	offsetof(ThreadedIndexedInstancedDraw, worlds) >= sizeof(ThreadedIndexedDraw) &&
	offsetof(ThreadedIndexedInstancedDraw, instanceCount) ==
		offsetof(ThreadedIndexedInstancedDraw, worlds) + sizeof(RenderMatrix4) * RENDER_RIGID_INSTANCE_MAX,
	"Draw state and active worlds must occupy their ordinary offsets");
const size_t NoDrawState = (std::numeric_limits<size_t>::max)();
const size_t DrawInputEnd = offsetof(ThreadedIndexedDraw, vertexOffset);
const unsigned int CommonTextureStages = 3;
const GpuHandle EmptyTextureTail[LEGACY_TEXTURE_STAGE_COUNT - CommonTextureStages] = {};
const size_t CompactSortedEnd = offsetof(ThreadedIndexedDraw, textures) +
	CommonTextureStages * sizeof(GpuHandle);
static_assert(CompactSortedEnd + sizeof(EmptyTextureTail) == sizeof(ThreadedIndexedDraw) &&
	DrawInputEnd > sizeof(LegacyLogicalState) + sizeof(LegacyVertexLayout),
	"Sorted packets require a contiguous input prefix and trailing texture array");

// One immutable packet slice: common input declaration, state array,
// texture sets, then ordered ranges. Only the producer sees source addresses.
// The owner decodes into aligned, reusable storage independent of its two
// scalar state slots. All offsets survive packet arena relocation.
enum { MaxSortedRuns = 64, CohortBindIndex = 1, CohortSetTopology = 2, CohortCompactPosition = 4 };
const size_t CohortInputBytes = DrawInputEnd - sizeof(LegacyLogicalState);
struct CohortTextureSet
{
	GpuHandle handles[LEGACY_TEXTURE_STAGE_COUNT];
	unsigned int mask, aliases;
};
struct CohortRange
{
	unsigned int state, textures, vertexOffset, startIndex, indexCount;
};
static_assert(std::is_trivially_copyable<CohortRange>::value &&
	std::is_trivially_copyable<CohortTextureSet>::value, "Cohort records must own values");
struct OwnerSortedCohort
{
	ThreadedIndexedDraw draws[MaxSortedRuns];
	CohortTextureSet textures[MaxSortedRuns];
	uint64_t commandsAttempted = 0, drawsAttempted = 0;
};
size_t CohortBytes(unsigned int states, unsigned int textures, unsigned int draws)
{
	return CohortInputBytes + states * sizeof(LegacyLogicalState) +
		textures * sizeof(CohortTextureSet) + draws * sizeof(CohortRange);
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
struct DeferredBinding
{
	GpuHandle handles[LEGACY_TEXTURE_STAGE_COUNT];
	unsigned mask, state, group;
};
static_assert(std::is_trivially_copyable_v<DeferredBinding> &&
	std::is_trivially_copyable_v<DeferredSortedSprites::Source>);

size_t DeferredGeometryBytes(size_t triangles, size_t sources)
{
	return triangles * (sizeof(triangle_order::CompactTriangle) + 3 * sizeof(unsigned short)) +
		sources * sizeof(DeferredSortedSprites::Source);
}

size_t DeferredDrawBytes(size_t states, size_t bindings)
{
	return CohortInputBytes + states * sizeof(LegacyLogicalState) + bindings * sizeof(DeferredBinding);
}

// One bounded working set, reused only by the owner. The sorted bindings
// and rebased R16 prefix belong to the immediately adjacent command.
struct OwnerDeferredSprites
{
	using Batch = DeferredSortedSprites;
	triangle_order::CompactTriangle triangles[Batch::MaxTriangles];
	Batch::Source sources[Batch::MaxSources];
	unsigned short original[Batch::MaxTriangles * 3], indices[Batch::MaxTriangles * 3];
	unsigned short order[Batch::MaxTriangles];
	ThreadedIndexedDraw draws[Batch::MaxStates];
	DeferredBinding bindings[Batch::MaxBindings];
	size_t drawOffset = NoDrawState;
	GpuHandle index;
	unsigned count = 0;
	uint64_t uploads = 0, trianglesAttempted = 0, drawsAttempted = 0;
	uint64_t targetCalls = 0, viewportCalls = 0;
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	detail::SpritePackCounters packCounters;
	unsigned long long directRuns = 0, directBytes = 0;
	size_t vertexCount = 0;
#endif
};
static_assert(sizeof(OwnerDeferredSprites) <= 1024U * 1024U);
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
bool UseSpritePack()
{
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_SPRITE_PACK"));
	return enabled;
}
#endif
#endif

const size_t DrawWorldOffset = offsetof(LegacyLogicalState, constants) +
	offsetof(LegacyFixedFunctionConstants, world);
const size_t DrawWorldEnd = DrawWorldOffset + sizeof(RenderMatrix4);
const size_t DrawLightingOffset = offsetof(LegacyLogicalState, constants) +
	offsetof(LegacyFixedFunctionConstants, material);
const size_t DrawLightingBytes = offsetof(LegacyFixedFunctionConstants, clipPlanes) -
	offsetof(LegacyFixedFunctionConstants, material);
static_assert(DrawWorldEnd <= DrawLightingOffset && DrawLightingBytes >= 64 &&
	DrawLightingOffset + DrawLightingBytes <= sizeof(LegacyLogicalState),
	"Expected independent inline world and lighting blocks");
static_assert(std::is_same<decltype(LegacyFixedFunctionConstants::world), RenderMatrix4>::value &&
	DrawWorldEnd <= sizeof(LegacyLogicalState), "Expected an inline draw transform");

using packet_detail::SameDrawBytes;

// Only private indexed state references carry this bit. Physical payload
// positions and the input declaration following a state are always ordinary
// arena offsets. The tag travels with both MRU and sorted source references.
struct FactoredMesh
{
#if defined(_WIN64)
	static constexpr size_t Tag = (NoDrawState >> 1) + 1;
#else
	static constexpr size_t Tag = 0;
#endif
	static constexpr size_t UV = offsetof(LegacyLogicalState, constants) +
		offsetof(LegacyFixedFunctionConstants, textureTransforms);
	static constexpr size_t UVBytes = 2 * sizeof(RenderMatrix4);
	static constexpr size_t Tail = DrawLightingOffset + DrawLightingBytes;
	static constexpr size_t Saved = sizeof(LegacyLogicalState) - sizeof(size_t) -
		sizeof(RenderMatrix4) - UVBytes - DrawLightingBytes;
	static_assert(DrawWorldOffset >= sizeof(size_t) && UV >= DrawWorldEnd + 64 &&
		DrawLightingOffset >= UV + UVBytes + 64 && sizeof(LegacyLogicalState) >= Tail + 64);

	// The two most frequently edited texture matrices are inline. All six
	// others, view/projection, shader constants, masks and padding must match.
	static bool sameBase(const unsigned char *a, const unsigned char *b)
	{
		return SameDrawBytes<DrawWorldOffset>(a, b) &&
			SameDrawBytes<UV - DrawWorldEnd>(a + DrawWorldEnd, b + DrawWorldEnd) &&
			SameDrawBytes<DrawLightingOffset - UV - UVBytes>(a + UV + UVBytes, b + UV + UVBytes) &&
			SameDrawBytes<sizeof(LegacyLogicalState) - Tail>(a + Tail, b + Tail);
	}
	static void copyEdits(unsigned char *to, const unsigned char *from)
	{
		std::memcpy(to + DrawWorldOffset, from + DrawWorldOffset, sizeof(RenderMatrix4));
		std::memcpy(to + UV, from + UV, UVBytes);
		std::memcpy(to + DrawLightingOffset, from + DrawLightingOffset, DrawLightingBytes);
	}
	static size_t anchor(const unsigned char *state)
	{
		size_t offset;
		std::memcpy(&offset, state, sizeof(offset));
		return offset;
	}
};

// Test both ends of the pipeline and the material/light block before
// walking all eight texture stages and the shader constants. These spans
// still cover every byte except the separately checked world matrix.
inline bool SamePacketState(const unsigned char *a, const unsigned char *b)
{
	constexpr size_t block = 64;
	constexpr size_t pipelineTail = DrawWorldOffset - block;
	constexpr size_t lightingEnd = DrawLightingOffset + DrawLightingBytes;
	static_assert(DrawWorldOffset >= 3 * block && DrawLightingOffset >= DrawWorldEnd + block &&
		sizeof(LegacyLogicalState) >= lightingEnd + block, "Expected disjoint packet state spans");
	return SameDrawBytes<block>(a, b) &&
		SameDrawBytes<block>(a + pipelineTail, b + pipelineTail) &&
		SameDrawBytes<DrawLightingBytes>(a + DrawLightingOffset, b + DrawLightingOffset) &&
		SameDrawBytes<pipelineTail - block>(a + block, b + block) &&
		SameDrawBytes<DrawLightingOffset - DrawWorldEnd>(a + DrawWorldEnd, b + DrawWorldEnd) &&
		SameDrawBytes<sizeof(LegacyLogicalState) - lightingEnd>(a + lightingEnd, b + lightingEnd);
}

// One append-only arena per packet. Only reservePayload grows it, before
// any bytes of the next command are written. Offsets survive growth.
class PacketBytes
{
public:
	size_t size() const { return used; }
	size_t capacity() const { return allocated; }
	unsigned char *data() { return storage.get(); }
	const unsigned char *data() const { return storage.get(); }
	void clear() { used = 0; }
	void reserve(size_t required)
	{
		assert(required > allocated);
		std::unique_ptr<unsigned char[]> next(new unsigned char[required]);
		if (used) std::memcpy(next.get(), data(), used);
		storage.swap(next);
		allocated = required;
	}
	// The producer fills every byte the command can read. Retained uploads
	// charge the original extent but use only its pointer-sized prefix.
	size_t claim(size_t count)
	{
		assert(count <= allocated - used);
		const size_t offset = used;
		used += count;
		return offset;
	}
private:
	std::unique_ptr<unsigned char[]> storage;
	size_t used = 0, allocated = 0;
};

// A successful ordinary draw proves its complete declaration and handles at
// exactly one FIFO position. The next command invalidates that proof unless
// it is itself another validated draw. A split starts with an empty proof.
struct MeshInputs
{
	size_t afterCommand = 0;
	size_t inputOffset = 0;
	size_t maxVertexOffset = 0, indexCapacity = 0;
	uint64_t draws = 0, hits = 0, reuses = 0, worlds = 0, lights = 0, avoided = 0;
	uint64_t laneWrites = 0, laneProbes = 0;
	uint64_t packetBase = 0;
	bool fromScratch = false;
};

#if defined(_WIN64)
// Optional packet-local ownership for sealed blocks. One-based bucket links
// index a dense release list, never the relocatable command or byte arenas.
struct ShadowPacketPins
{
	enum : unsigned { Bits = 11, Capacity = 1u << Bits };
	const ImmutableShadowGeometry *owned[Capacity];
	uint16_t next[Capacity], head[Capacity] = {};
	unsigned used = 0;
	uint64_t attempted = 0, saved = 0;

	bool retain(const ImmutableShadowDraw *draws, unsigned count)
	{
		attempted += count;
		// Reserve for all misses before taking the first reference. Overflow
		// keeps the entire batch on the ordinary command-linked release path.
		if (!count || count > ImmutableShadowGeometry::MaxDraws || count > Capacity - used)
			return false;
		const unsigned before = used;
		for (unsigned i = 0; i < count; ++i)
		{
			const auto *geometry = draws[i].geometry;
			const unsigned key = static_cast<unsigned>(reinterpret_cast<size_t>(geometry) >> 4);
			auto &bucket = head[(key * 0x9e3779b9u) >> (32 - Bits)];
			unsigned link = bucket;
			while (link && owned[link - 1] != geometry) link = next[link - 1];
			if (link) continue;
			// Publish only after pinning. RetireAndPack cannot reuse this
			// address while the packet owns its reference.
			geometry->AddRef();
			owned[used] = geometry;
			next[used] = bucket;
			bucket = static_cast<uint16_t>(++used);
		}
		saved += count - (used - before);
		return true;
	}

	void release()
	{
		if (used)
		{
			std::memset(head, 0, sizeof(head));
			while (used) owned[--used]->Release();
		}
		attempted = saved = 0;
	}
};
#endif

struct Packet
{
	Packet() : traceId(0) { reset(); }
#if defined(_WIN64)
	// One-based command links survive vector and byte arena growth. Walk only
	// retained batches, including commands skipped after an earlier failure.
	size_t lastUpload = 0;
	size_t retainedCapacity = 0;
	static size_t uploadLimit(size_t maxBytes)
	{
		return (std::min)(maxBytes, size_t(16 * 1024 * 1024));
	}
	NativeBufferUpload *uploadFor(const Command &command) const
	{
		NativeBufferUpload *upload;
		std::memcpy(&upload, bytes.data() + command.payloadOffset, sizeof(upload));
		return upload;
	}
	void releaseUploads()
	{
		while (lastUpload)
		{
			const Command &command = commands[lastUpload - 1];
			lastUpload = command.dataOffset;
			uploadFor(command)->Release();
		}
		retainedCapacity = 0;
	}
	std::unique_ptr<ShadowPacketPins> shadowPins;
	size_t lastImmutableBatch = 0;
	void retainImmutableBatch(const ImmutableShadowDraw *draws, unsigned int count)
	{
		if (shadowPins && shadowPins->retain(draws, count)) return;
		for (unsigned int i = 0; i < count; ++i) draws[i].geometry->AddRef();
		commands.back().dataOffset = lastImmutableBatch;
		lastImmutableBatch = commands.size();
	}
	void releaseImmutableBatches()
	{
		while (lastImmutableBatch)
		{
			const Command &command = commands[lastImmutableBatch - 1];
			lastImmutableBatch = command.dataOffset;
			const unsigned char *payload = bytes.data() + command.payloadOffset;
			for (unsigned int i = 0; i < command.integers[0]; ++i)
			{
				const ImmutableShadowGeometry *geometry;
				std::memcpy(&geometry, payload + i * sizeof(ImmutableShadowDraw) +
					offsetof(ImmutableShadowDraw, geometry), sizeof(geometry));
				geometry->Release();
			}
		}
		if (shadowPins) shadowPins->release();
	}
	~Packet() { releaseUploads(); releaseImmutableBatches(); }
#endif
	void reset()
	{
#if defined(_WIN64)
		releaseUploads();
		releaseImmutableBatches();
#endif
		commands.clear(); bytes.clear(); sequence = 0; closeFrame = false;
		finalFrame = false; present = false; failure = closingFailure = RENDER_RESULT_OK;
		displayRejection = RENDER_RESULT_OK;
		control = CONTROL_NONE; reply.reset();
		recentDrawState[0] = recentDrawState[1] = NoDrawState;
		recentShadowIdentity = recentBaseIdentity = 0;
		recentLighting = 0;
		mesh = {};
		directLayoutWrites = chunkedUploadBytes = directShadowBatches = 0;
		shadowLayoutAnchor = NoDrawState;
		shadowLayoutPatches = 0;
		dynamicVertexBytes = pagedVertexBytes = pagedPreserveBytes = 0;
		directRangeCommands = directRangeDraws = 0;
	}
	MeshInputs mesh;
	uint64_t directLayoutWrites, chunkedUploadBytes, directShadowBatches;
	size_t shadowLayoutAnchor;
	uint64_t shadowLayoutPatches;
	uint64_t dynamicVertexBytes, pagedVertexBytes, pagedPreserveBytes;
	uint64_t directRangeCommands, directRangeDraws;
	// Caller proved both arenas have room without growth or publication.
	void appendLayout(const LegacyLogicalState &state, const LegacyVertexLayout &layout, unsigned int mask,
		bool shadowLayout = false)
	{
		static_assert(std::is_trivially_copyable<LayoutState>::value &&
			offsetof(LayoutState, layout) == sizeof(state) &&
			sizeof(LayoutState) == sizeof(state) + sizeof(layout), "Expected contiguous layout values");
		const size_t offset = bytes.claim(sizeof(LayoutState));
		unsigned char *out = bytes.data() + offset;
		commands.emplace_back(OP_LEGACY_LAYOUT);
		Command &command = commands.back();
		command.integers[0] = mask;
		command.payloadOffset = offset;
		++directLayoutWrites;

		// Keep the full charge for identical splits and failure boundaries.
		// Only validated shadow pairs set dataBytes. A patch references the
		// last full shadow in this packet, never another patch or caller memory.
		if (shadowLayout)
		{
			if (shadowLayoutAnchor != NoDrawState && SamePacketState(bytes.data() + shadowLayoutAnchor,
				reinterpret_cast<const unsigned char *>(&state)))
			{
				command.dataOffset = shadowLayoutAnchor;
				command.dataBytes = ShadowLayoutPatchBytes;
				std::memcpy(out, &state.constants.world, sizeof(RenderMatrix4));
				std::memcpy(out + sizeof(RenderMatrix4), &layout, sizeof(layout));
				++shadowLayoutPatches;
				return;
			}
			shadowLayoutAnchor = offset;
			command.dataBytes = sizeof(LayoutState);
		}
		std::memcpy(out, &state, sizeof(state));
		std::memcpy(out + sizeof(state), &layout, sizeof(layout));
	}
	// Producer only. Offsets survive vector growth and are cleared on recycling.
	// Two entries cover alternating sorted runs without hashing every draw.
	size_t recentDrawState[2];
	// Proofs are for slot zero only. A lighting patch never mutates the
	// original state and is invisible to the sorted batch's offset cache.
	uint64_t recentShadowIdentity, recentBaseIdentity;
	size_t recentLighting;
	void rememberDrawState(size_t offset)
	{
		if (offset != recentDrawState[0])
		{
			recentDrawState[1] = recentDrawState[0];
			recentDrawState[0] = offset;
		}
	}
	size_t findDrawState(const LegacyLogicalState &state, bool allowWorld,
		bool &writeWorld, uint64_t shadowIdentity, uint64_t baseIdentity,
		size_t &lighting, bool packetAppend, uint64_t packetBase, bool factor)
	{
		const unsigned char *source = reinterpret_cast<const unsigned char *>(&state);
		for (size_t offset : recentDrawState)
		{
			if (offset == NoDrawState) break;
			const unsigned char *candidate = bytes.data() + (offset & ~FactoredMesh::Tag);
			// A moving object often changes only its world matrix. Compare all
			// remaining bytes, including the pipeline and the trailing mask.
			// Padding differences only lose an opportunity to share.
			const bool differentWorld = !SameDrawBytes<sizeof(RenderMatrix4)>(
				candidate + DrawWorldOffset, source + DrawWorldOffset);
			if (differentWorld && !allowWorld) continue;
			// Preserve the original world check and first matching slot. An
			// override never replaces the world stored at the shared offset.
			if (baseIdentity && baseIdentity == recentBaseIdentity &&
				offset == recentDrawState[0])
			{
				// ThreadedDrawWriter only lends scratch after verifying
				// room for an entire uncompressed draw in this packet.
				writeWorld = differentWorld;
				if (shadowIdentity == recentShadowIdentity)
					lighting = recentLighting;
				else if (!SameDrawBytes<DrawLightingBytes>(candidate + DrawLightingOffset,
					source + DrawLightingOffset))
					lighting = NoDrawState; // Append the new block before this record.
				return offset;
			}
			if (packetBase && packetBase == mesh.packetBase && offset == recentDrawState[0] &&
				mesh.afterCommand && mesh.afterCommand == commands.size())
			{
				// The previous immutable state matches the leased snapshot
				// outside its refreshed ranges. A changed light or presence
				// still rejects this slot. Only shadow proofs may patch lights.
				++mesh.laneProbes;
				constexpr size_t mask = offsetof(LegacyLogicalState, texturePresenceMask);
				constexpr size_t lightEnd = DrawLightingOffset + DrawLightingBytes;
				static_assert(lightEnd <= mask, "Expected the mask after the patched ranges");
				const unsigned char *base = offset & FactoredMesh::Tag ?
					bytes.data() + FactoredMesh::anchor(candidate) : candidate;
				assert(!std::memcmp(base, source, DrawWorldOffset) &&
					!std::memcmp(base + DrawWorldEnd, source + DrawWorldEnd, FactoredMesh::UV - DrawWorldEnd) &&
					!std::memcmp(candidate + FactoredMesh::UV, source + FactoredMesh::UV, FactoredMesh::UVBytes) &&
					!std::memcmp(base + FactoredMesh::UV + FactoredMesh::UVBytes,
						source + FactoredMesh::UV + FactoredMesh::UVBytes,
						DrawLightingOffset - FactoredMesh::UV - FactoredMesh::UVBytes) &&
					!std::memcmp(base + lightEnd, source + lightEnd, mask - lightEnd));
				if (std::memcmp(base + mask, source + mask, sizeof(state) - mask) ||
					!SameDrawBytes<DrawLightingBytes>(candidate + DrawLightingOffset,
						source + DrawLightingOffset)) continue;
				writeWorld = differentWorld;
				return offset;
			}
			if (factor)
			{
				// Most misses differ in UV or lighting. Reject both slots
				// before reading the larger invariant spans on those draws.
				if (!SameDrawBytes<FactoredMesh::UVBytes>(candidate + FactoredMesh::UV, source + FactoredMesh::UV) ||
					!SameDrawBytes<DrawLightingBytes>(candidate + DrawLightingOffset, source + DrawLightingOffset))
					continue;
				const unsigned char *base = offset & FactoredMesh::Tag ?
					bytes.data() + FactoredMesh::anchor(candidate) : candidate;
				if (!FactoredMesh::sameBase(base, source)) continue;
				writeWorld = differentWorld;
				return offset;
			}
			if (packetAppend ? SamePacketState(candidate, source) :
				SameDrawBytes<DrawWorldOffset>(candidate, source) &&
				SameDrawBytes<sizeof(state) - DrawWorldEnd>(
					candidate + DrawWorldEnd, source + DrawWorldEnd))
			{
				writeWorld = differentWorld;
				return offset;
			}
		}
		return NoDrawState;
	}
	std::vector<Command> commands;
	PacketBytes bytes;
	uint64_t sequence;
	uint64_t traceId;
#ifdef RTS_HAS_PRESENT_CADENCE
	// Set on every final visible packet when the device opted in.
	cadence::Token cadenceToken{};
#endif
	bool closeFrame, finalFrame, present;
	RenderResult failure, closingFailure, displayRejection;
	Control control;
	std::shared_ptr<Reply> reply;
};

#if defined(_WIN64)
// Producer-only diagnostics. No borrowed pointer survives an observation. Only
// offsets into this producer's current packet survive growth, never publication.
struct PacketProfile
{
	struct Totals
	{
		unsigned long long calls = 0, charged = 0, written = 0, expansion = 0;
		void add(size_t bytes, size_t copied, size_t expand = 0)
		{
			++calls;
			charged += bytes;
			written += copied;
			expansion += expand;
		}
		void report(std::FILE *file, const char *kind, const char *op) const
		{
			std::fprintf(file, "%s,%s,%llu,%llu,%llu,%llu\n",
				kind, op, calls, charged, written, expansion);
		}
	};
	enum Path { Append, Retained, Chunked, Direct, Full, Shared, Factored, Paths };
	Totals payload[Paths][OP_DEFERRED_SPRITES + 1], total, packets, growth;
	Totals shadowPinsAttempted, shadowPinsSaved;
	void record(Path path, Operation op, size_t bytes, size_t written)
	{
		payload[path][op].add(bytes, written);
		total.add(bytes, written);
	}
	void direct(Operation op, size_t bytes) { record(Direct, op, bytes, bytes); }

	// Simulate one immutable full anchor per stream. A hit never replaces the
	// anchor, so expanding a patch would not depend on decoding older patches.
	// Compare every byte including inactive fields, padding and signed zero.
	struct Stream
	{
		size_t anchor = NoDrawState;
		uint64_t base = 0;
		Totals full, continuedFull, adjacentBase, first, pipelineMiss, constantsMiss, eligible, proven, identical;
		Totals world, lighting, mask, uv, declaration;
		void observe(const Packet &packet, size_t offset, uint64_t tag, bool layout, bool continued = false)
		{
			constexpr size_t size = sizeof(LegacyLogicalState);
			constexpr size_t transforms = offsetof(LegacyLogicalState, constants) +
				offsetof(LegacyFixedFunctionConstants, textureTransforms);
			constexpr size_t tail = DrawLightingOffset + DrawLightingBytes;
			constexpr size_t presence = offsetof(LegacyLogicalState, texturePresenceMask);
			static_assert(DrawWorldEnd <= transforms && tail <= presence &&
				transforms + LEGACY_TEXTURE_STAGE_COUNT * sizeof(RenderMatrix4) == DrawLightingOffset);
			full.add(size, size);
			if (continued) continuedFull.add(size, size);
			// The previous lane proof may name a different full state from
			// our simulated anchor. Count both opportunities independently.
			if (tag && tag == packet.mesh.packetBase && packet.mesh.afterCommand &&
				packet.mesh.afterCommand == packet.commands.size())
				adjacentBase.add(size, size);
			auto replace = [&](Totals &reason) {
				reason.add(size, size);
				anchor = offset;
				base = tag;
			};
			if (anchor == NoDrawState) return replace(first);
			const unsigned char *a = packet.bytes.data() + anchor;
			const unsigned char *b = packet.bytes.data() + offset;
			auto differs = [&](size_t start, size_t bytes) {
				return std::memcmp(a + start, b + start, bytes) != 0;
			};
			if (layout && !differs(size, sizeof(LegacyVertexLayout)))
				declaration.add(sizeof(LegacyVertexLayout), 0, sizeof(LegacyVertexLayout));
			if (differs(0, DrawWorldOffset)) return replace(pipelineMiss);
			if (differs(DrawWorldEnd, transforms - DrawWorldEnd) || differs(tail, presence - tail))
				return replace(constantsMiss);
			const bool w = differs(DrawWorldOffset, sizeof(RenderMatrix4));
			const bool l = differs(DrawLightingOffset, DrawLightingBytes);
			const bool m = differs(presence, size - presence);
			size_t matrices = 0;
			for (size_t stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				matrices += differs(transforms + stage * sizeof(RenderMatrix4), sizeof(RenderMatrix4));
			// Lower bound for copying just changed blocks. Expansion measures the
			// omitted bytes an owner would need to fill at the original offsets.
			const size_t patch = (matrices + w) * sizeof(RenderMatrix4) +
				l * DrawLightingBytes + m * (size - presence);
			eligible.add(size, patch, size - patch);
			if (tag && tag == base && !matrices) proven.add(size, patch, size - patch);
			if (!patch) identical.add(size, 0, size);
			if (w) world.add(size, patch, size - patch);
			if (l) lighting.add(size, patch, size - patch);
			if (m) mask.add(size, patch, size - patch);
			if (matrices) uv.add(size, patch, size - patch);
		}
		void report(std::FILE *file, const char *name) const
		{
			full.report(file, name, "full");
			continuedFull.report(file, name, "continued-full");
			adjacentBase.report(file, name, "adjacent-base");
			first.report(file, name, "first-in-packet");
			pipelineMiss.report(file, name, "pipeline-miss");
			constantsMiss.report(file, name, "constants-miss");
			eligible.report(file, name, "eligible");
			// These subsets overlap. The layout declaration is independent of
			// state eligibility and of the command's separate presence mask.
			proven.report(file, name, "same-packet-base");
			identical.report(file, name, "identical");
			world.report(file, name, "changed-world");
			lighting.report(file, name, "changed-lighting");
			mask.report(file, name, "changed-mask");
			uv.report(file, name, "changed-uv");
			declaration.report(file, name, "same-declaration");
		}
	} mesh, layout;
	Totals provenConstants, provenPipeline, instanceWriter, instanceDeclines, instanceMinimum, instanceMaximum;

	void report(std::FILE *file) const
	{
		std::fprintf(file, "kind,operation,calls,charged_bytes,written_bytes,expansion_bytes\n");
		packets.report(file, "summary", "packets");
		growth.report(file, "summary", "arena-recopy");
		total.report(file, "summary", "payload");
		if (shadowPinsAttempted.calls)
		{
			shadowPinsAttempted.report(file, "shadow-pins", "attempted");
			shadowPinsSaved.report(file, "shadow-pins", "saved");
		}
		const char *names[] = {"append", "retained", "chunked", "direct", "indexed-full", "indexed-shared",
			"indexed-factored"};
		for (unsigned path = 0; path < Paths; ++path)
			for (unsigned op = 0; op <= OP_DEFERRED_SPRITES; ++op)
				if (payload[path][op].calls)
					payload[path][op].report(file, names[path], OwnerOperationName(static_cast<Operation>(op)));
		mesh.report(file, "mesh-state");
		layout.report(file, "layout-state");
		if (provenConstants.calls)
		{
			provenConstants.report(file, "mesh-proof", "constants");
			provenPipeline.report(file, "mesh-proof", "pipeline");
		}
		if (instanceWriter.calls) instanceWriter.report(file, "instance-writer", "accepted");
		if (instanceDeclines.calls) instanceDeclines.report(file, "instance-writer", "declined");
		if (instanceMinimum.calls) instanceMinimum.report(file, "instance-writer", "two-worlds");
		if (instanceMaximum.calls) instanceMaximum.report(file, "instance-writer", "maximum-worlds");
	}
};
#endif

struct ProducerResource
{
	ProducerResource() : generation(0), texture(false) {}
	// The allocator owns slot lifetime. Publish the exact generation here
	// only after the producer has admitted the resource and its descriptor.
	// This occupies existing padding before BufferDescriptor on x64.
	unsigned int generation;
	bool texture;
	BufferDescriptor buffer;
	TextureDescriptor descriptor;
};
struct OwnerResource
{
	OwnerResource() : generation(0), backend(), texture(false), contentValid(false),
		recoverySourceValid(false), gpuAuthoritative(false), byteCount(0), writtenSequence(0) {}
	unsigned int generation;
	GpuHandle backend;
	bool texture;
	bool contentValid;
	// A successful CPU buffer create/update leaves a durable source that the
	// native backend can use to recreate the buffer.  This is independent of
	// whether the current native resource contents are still valid.
	bool recoverySourceValid;
	bool gpuAuthoritative;
	size_t byteCount;
	uint64_t writtenSequence;
	std::vector<InitializedRange> initializedBytes;
};

#ifdef RTS_HAS_PRESENT_CADENCE
cadence::Mode PresentMode()
{
	const auto mode = cadence::Selected();
	return mode != cadence::Off && IsOffscreenBenchmarkRequested() ? cadence::Off : mode;
}

// A private auto-reset timer avoids rounding the request up to a Windows
// scheduling quantum. Unsupported high-resolution timers are observe-only.
class PresentTimer
{
	HANDLE timer = nullptr;
	std::shared_ptr<cadence::Retirement> wake;
	bool failed = false; // owner only
public:
	explicit PresentTimer(bool trial)
	{
		if (!trial) return;
		const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
		using CreateTimer = HANDLE (WINAPI *)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
		const auto create = kernel ? reinterpret_cast<CreateTimer>(GetProcAddress(kernel, "CreateWaitableTimerExW")) : nullptr;
		constexpr DWORD highResolution = 0x2; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
		if (create) timer = create(nullptr, nullptr, highResolution, TIMER_MODIFY_STATE | SYNCHRONIZE);
		if (timer) {
			try { wake = std::make_shared<cadence::Retirement>(); }
			catch (...) { close(); }
			if (wake && !wake->event) close();
		}
	}
	~PresentTimer() { close(); }
	void close()
	{
		if (timer) CloseHandle(timer);
		timer = nullptr;
		wake.reset();
	}
	const std::shared_ptr<cadence::Retirement> &retirement() const { return wake; }
	void interrupt()
	{
		if (wake) wake->interrupt(wake->armed.load());
	}
	cadence::WaitResult hold(std::unique_lock<std::mutex> &lock, uint64_t token,
		cadence::HoldBudget budget, uint64_t deadline, uint64_t frequency)
	{
		if (!timer || !wake || failed) return cadence::NoTimer;
		if (!wake->arm(token)) return cadence::Expired;
		// Demand can now signal the event, even during the timer syscall.
		lock.unlock();
		LARGE_INTEGER due;
		due.QuadPart = -static_cast<LONGLONG>(budget.timer * 10000000 / frequency);
		if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
			wake->armed.store(0);
			failed = true;
			return cadence::NoTimer;
		}
		if (wake->armed.load() != token || cadence::Tick().load() != token) {
			wake->armed.store(0);
			CancelWaitableTimer(timer);
			return cadence::Interrupted;
		}
		// Detect preemption even when the timer targets an early wake.
		LARGE_INTEGER now;
		if (!QueryPerformanceCounter(&now) || now.QuadPart <= 0 ||
			!cadence::BudgetStillFits(static_cast<uint64_t>(now.QuadPart), deadline, budget.required)) {
			wake->armed.store(0);
			CancelWaitableTimer(timer);
			return cadence::Expired;
		}
		const HANDLE events[] = {wake->event, timer};
		const DWORD status = WaitForMultipleObjects(2, events, FALSE, 2);
		wake->armed.store(0);
		if (status == WAIT_OBJECT_0 + 1) return cadence::Held;
		CancelWaitableTimer(timer);
		if (status == WAIT_TIMEOUT) return cadence::TimedOut;
		if (status != WAIT_OBJECT_0) {
			failed = true;
			return cadence::NoTimer;
		}
		return cadence::Interrupted;
	}
};
#endif

} // namespace

class ThreadedRenderDevice final : public IRenderDevice, public IRenderContext
{
public:
	ThreadedRenderDevice(ThreadedRenderBackendFactory factory, void *factoryContext,
		const ThreadedRenderOptions &options) : m_factory(factory),
		m_factoryContext(factoryContext), m_options(options),
		m_producer(std::this_thread::get_id()), m_waiting(false), m_initialized(false),
		m_started(false), m_stopping(false), m_operational(false), m_supportsRigidInstancing(false),
		m_supportsRigidRanges(false), m_supportsLitRigidRanges(false),
		m_supportsShadowBatch(false), m_supportsImmutableShadowBatch(false),
		m_ownerExecuting(false),
		m_initialResult(RENDER_RESULT_FAILED), m_infoResult(RENDER_RESULT_FAILED),
		m_textureFilterCapabilitiesResult(RENDER_RESULT_FAILED),
		m_current(0), m_queueRead(0), m_queueCount(0), m_pending(0),
		m_tracePacketId(0), m_sortedPacketId(0),
		m_completionRead(0), m_completionCount(0), m_reservedCompletions(0),
		m_completionReadyCount(0),
		m_completedSequence(0), m_completedResult(RENDER_RESULT_OK),
		m_cachedTopology(RENDER_PRIMITIVE_TRIANGLE_LIST),
		m_cachedTopologyKnown(false),
		m_recording(false), m_ended(false), m_nextSequence(1), m_sequence(0),
		m_lastSequence(0), m_producerFailure(RENDER_RESULT_OK),
		m_failureStreakObserved(false),
		m_backend(0), m_context(0), m_ownerFrameOpen(false), m_ownerFrameActive(false), m_ownerDeviceRemoved(false),
		m_ownerResourceFailure(false), m_outsideResourceFailure(false), m_ownerSequence(0),
		m_ownerFailureTraceAttempted(false),
		m_ownerVertexBuffer(), m_ownerIndexBuffer(), m_ownerVertexStride(0),
		m_ownerVertexOffset(0), m_ownerIndexSize(0), m_ownerIndexOffset(0),
		m_ownerFrameResult(RENDER_RESULT_OK), m_outsideFailure(RENDER_RESULT_OK),
		m_drainFailure(RENDER_RESULT_OK), m_pendingResourceFailure(RENDER_RESULT_OK)
	{
		m_trace.setSerial(options.serial);
#if defined(_WIN64)
		char enabled[2], directory[MAX_PATH];
		m_meshFactor = options.meshPackets && options.maxPacketBytes < FactoredMesh::Tag &&
			GetEnvironmentVariableA("RTS_MESH_FACTOR", enabled, sizeof(enabled)) == 1 && enabled[0] == '1';
		if (GetEnvironmentVariableA("RTS_PACKET_PROFILE", enabled, sizeof(enabled)) == 1 && enabled[0] == '1')
		{
			const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
			if (length && length < sizeof(directory))
				m_packetProfile.reset(new (std::nothrow) PacketProfile);
		}
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		m_packetLane = options.fastState && options.meshPackets && rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(rts::performance::Option("RTS_PACKET_LANE"));
		m_meshProof = m_meshFactor && m_packetLane &&
			GetEnvironmentVariableA("RTS_MESH_PROOF", enabled, sizeof(enabled)) == 1 && enabled[0] == '1';
#endif
		// Optional, fixed owner scratch. Allocation failure keeps the normal
		// draw stream available without touching the frame failure latch.
		if (options.sortedCohorts) m_ownerSorted.reset(new (std::nothrow) OwnerSortedCohort);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (options.deferSprites && !options.serial)
			m_ownerDeferred.reset(new (std::nothrow) OwnerDeferredSprites);
#endif
		m_handles.reset(new GpuHandleAllocator(options.resourceCapacity));
		if (m_handles->capacity() != options.resourceCapacity) throw std::bad_alloc();
		m_producerResources.resize(options.resourceCapacity);
		m_ownerResources.resize(options.resourceCapacity);
		m_packets.reserve(options.maxFramesInFlight);
		m_free.reserve(options.maxFramesInFlight);
		m_queue.resize(options.maxFramesInFlight);
		for (unsigned int i = 0; i < options.maxFramesInFlight; ++i)
		{
			m_packets.emplace_back(new Packet);
			m_free.push_back(m_packets.back().get());
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		// Unlike default-on native options, this experiment needs an explicit 1.
		if (rts::performance::UseNativeDefaults() &&
			GetEnvironmentVariableA("RTS_SHADOW_PACKET_PINS", enabled, sizeof(enabled)) == 1 && enabled[0] == '1')
		{
			for (auto &packet : m_packets)
				packet->shadowPins.reset(new (std::nothrow) ShadowPacketPins);
		}
#endif
		invalidateProducerTextureCache();
	}
	~ThreadedRenderDevice() override { shutdown(); }
	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override
	{
		return m_operational.load(std::memory_order_acquire);
	}
	bool supportsRigidRanges() const override
	{ return m_supportsRigidRanges.load(std::memory_order_acquire); }
	bool supportsLitRigidRanges() const override
	{ return m_supportsLitRigidRanges.load(std::memory_order_acquire); }
	bool supportsShadowBatch() const override
	{ return m_supportsShadowBatch.load(std::memory_order_acquire); }
	bool supportsImmutableShadowBatch() const override
	{ return m_supportsImmutableShadowBatch.load(std::memory_order_acquire); }
	bool supportsRigidInstancing() const override
	{ return m_supportsRigidInstancing.load(std::memory_order_acquire); }
	RenderResult initialize(const RenderDeviceParameters &parameters) override;
	void shutdown() override;
	IRenderContext *immediateContext() override { return producer() && m_initialized ? this : 0; }
	void PublishPendingDraws() override;
	ThreadedRenderDevice *threadedDevice() override { return this; }
	const ThreadedRenderDevice *threadedDevice() const override { return this; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t, GpuHandle *) override;
	RenderResult createTexture(const TextureDescriptor &, const TextureSubresourceData *,
		unsigned int, GpuHandle *) override;
	RenderResult updateBufferResource(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override;
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int) override;
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override;
	bool destroyResource(GpuHandle) override;
	RenderResult recoverDevice() override { return lifecycle(CONTROL_RECOVER, 0, 0); }
	RenderResult resize(unsigned int w, unsigned int h) override
	{
		bool recovered = false;
		return resizeWithRecovery(w, h, &recovered);
	}
	RenderResult resizeWithRecovery(unsigned int w, unsigned int h,
		bool *recovered) override;
	RenderResult present() override { return submitFrame(true); }
	RenderResult setSwapInterval(unsigned int interval) override;
	RenderResult getSwapInterval(unsigned int *interval) const override;
	RenderResult setGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit = true) override;
	RenderResult getGamma(float *gamma, float *brightness, float *contrast,
		bool *calibrate, bool *useLimit) const override;
	RenderResult configureResourceFaultInjection(
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result) override;
	RenderResult getDebugResourceStatistics(
		RenderResourceStatistics *statistics) const override;
	RenderResult getBackBufferInfo(RenderBackBufferInfo *info) const override
	{
		if (!info) return RENDER_RESULT_INVALID_ARGUMENT;
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_infoResult == RENDER_RESULT_OK) *info = m_info;
		return m_infoResult;
	}
	RenderResult getTextureFilterCapabilities(
		RenderTextureFilterCapabilities *capabilities) const override
	{
		if (!capabilities) return RENDER_RESULT_INVALID_ARGUMENT;
		*capabilities = RenderTextureFilterCapabilities();
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_textureFilterCapabilitiesResult == RENDER_RESULT_OK)
			*capabilities = m_textureFilterCapabilities;
		return m_textureFilterCapabilitiesResult;
	}
	RenderResult captureBackBuffer(void *, size_t, size_t, RenderFormat *) override;
	RenderResult getDebugValidationErrorCount(unsigned int *) const override;
	RenderResult reportDebugLiveObjects() override { return lifecycle(CONTROL_REPORT, 0, 0); }
	RenderResult beginFrame() override;
	RenderResult endFrame() override;
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t, RenderBufferUpdateMode) override;
	RenderResult clear(const RenderFloat4 &c, float d, unsigned int s) override
	{ return clearTargets(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL, c, d, s); }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float, unsigned int) override;
	RenderResult setRenderTargets(const RenderTargetBinding &) override;
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override;
	RenderResult setViewport(float, float, float, float, float, float) override;
	RenderResult setLegacyState(const LegacyLogicalState &, LegacyVertexFormat, unsigned int) override;
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &, const LegacyVertexLayout &, unsigned int) override;
	RenderResult setVertexBuffer(GpuHandle, unsigned int, unsigned int) override;
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned int) override;
	RenderResult setTexture(unsigned int, GpuHandle) override;
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override;
	RenderResult draw(unsigned int, unsigned int) override;
	RenderResult drawIndexed(unsigned int, unsigned int, int) override;
#if defined(_WIN64)
	RenderResult drawImmutableShadowBatch(const ImmutableShadowDraw *, unsigned int) override;
#endif
	RenderResult drawIndexedInstanced(unsigned int, unsigned int, int,
		const RenderMatrix4 *, unsigned int) override;
	RenderResult submitFrame(bool, RenderResult closingFailure = RENDER_RESULT_OK,
		FrameOutputPolicy policy = FrameOutputPolicy::TexturePass);
	RenderResult cancelFrame(RenderResult);
	RenderResult drain();
	RenderResult fenceResourceMutation();
	RenderResult rollbackResource(GpuHandle);
	bool completionQueueEmpty() const
	{
		// Same empty observation as poll(), without constructing a completion.
		return producer() && !m_completionReadyCount.load(std::memory_order_seq_cst);
	}
	bool poll(ThreadedRenderFrameCompletion *);
	uint64_t lastSequence() const { return producer() ? m_lastSequence : 0; }
	uint64_t currentSequence() const
	{
		return producer() && m_recording ? m_sequence : 0;
	}
	bool metrics(ThreadedRenderMetrics *) const;
	RenderResult indexedDraw(const ThreadedIndexedDraw &);
	RenderResult indexedInstancedDraw(const ThreadedIndexedInstancedDraw &);
	RenderResult rigidRangeDraw(const ThreadedRigidRangeDraw &, Operation,
		const RenderRigidLightRun *, unsigned int);
	RenderResult shadowDraw(const ThreadedShadowDraw &);

private:
	friend bool CanStartThreadedBufferUpload(IRenderDevice *, size_t, bool *);
	friend RenderResult SubmitThreadedBufferUpload(IRenderDevice *, GpuHandle,
		const void *, size_t, size_t, RenderBufferUpdateMode, NativeBufferUpload *);
	friend class ThreadedSortedDrawBatch;
	friend class ThreadedDeferredSprites;
	friend class ThreadedDrawWriter;
#if defined(_WIN64)
	friend class ThreadedRenderOwnerView;
#endif
	template<bool Continued = false, bool LoanedInstances = false>
	RenderResult indexedDrawRecord(const ThreadedIndexedDraw &, Operation, const void *, size_t,
		const LegacyLogicalState &, ThreadedSortedDrawBatch * = 0);
	RenderResult rigidRangeRecord(const ThreadedIndexedDraw &, const LegacyLogicalState &,
		Operation, const RigidRangeSource &, bool validated);
	bool matchesMeshRange(const ThreadedIndexedDraw &draw) const;
	RenderResult indexedTextureChanges(const ThreadedIndexedDraw &draw,
		bool &emptyTextureTail, unsigned int &stages, unsigned int &textureChanges);
	bool producer() const { return std::this_thread::get_id() == m_producer && !m_waiting; }
	bool usable() const { return producer() && m_initialized; }
	RenderResult fail(RenderResult result, const char *operation,
		unsigned int sourceLine, uint64_t argument0 = 0,
		uint64_t argument1 = 0, uint64_t argument2 = 0,
		uint64_t argument3 = 0)
	{
		// Synchronous producer validation/capacity failures outside a frame are
		// returned to the caller directly.  Only failures while a frame is being
		// recorded belong in that frame's packet; accepted asynchronous resource
		// commands still report owner-side failures from execute().
		if (producer()) invalidateProducerTopologyCache();
		if (producer() && m_recording)
		{
			const bool firstFailure = m_producerFailure == RENDER_RESULT_OK;
			m_producerFailure = FirstFailure(m_producerFailure, result);
			if (firstFailure && !m_failureStreakObserved)
			{
				m_failureStreakObserved = true;
				TraceProducerFailure(m_sequence, result, operation, sourceLine,
					m_recording, m_ended, argument0, argument1, argument2,
					argument3);
			}
		}
		return result;
	}
	bool aliasesTarget(GpuHandle texture) const
	{
		return texture.isValid() &&
			((m_targets.hasColor && !m_targets.useBackBufferColor && m_targets.color.resource == texture) ||
			 (m_targets.hasDepth && !m_targets.useBackBufferDepth && m_targets.depth.resource == texture));
	}
	bool valid(GpuHandle h, bool texture, bool nullable = false) const
	{
		if (!h.isValid()) return nullable;
		if (!m_options.fastState)
			return m_handles->isLive(h) && m_producerResources[h.index()].texture == texture;
		if (h.index() >= m_producerResources.size()) return false;
		const ProducerResource &slot = m_producerResources[h.index()];
		assert((slot.generation == h.generation()) == m_handles->isLive(h));
		return slot.generation == h.generation() && slot.texture == texture;
	}
	bool releaseProducerHandle(GpuHandle handle)
	{
		if (!m_handles->release(handle)) return false;
		m_producerResources[handle.index()].generation = 0;
		return true;
	}
	template <typename Predicate> void wait(std::unique_lock<std::mutex> &lock, Predicate ready)
	{
		const Clock::time_point start = Clock::now();
		m_waiting = true;
		while (!ready())
		{
			lock.unlock();
			DispatchSentWindowMessages();
			lock.lock();
			if (!ready()) m_changed.wait_for(lock, std::chrono::milliseconds(1));
		}
		m_waiting = false;
		m_metrics.producerWaitNanoseconds += Nanoseconds(Clock::now() - start);
	}
	bool acquire();
	void takeFreePacket(); // Requires m_mutex and a free packet.
	bool reservePayload(size_t bytes, size_t commands = 1);
	size_t copyPayload(const void *data, size_t bytes);
	RenderResult append(Command command, const void *payload = 0, size_t bytes = 0,
		bool requireFrame = true, NativeBufferUpload *upload = 0);
	void invalidateProducerTextureCache()
	{
		m_cachedEmptyTextureTail = false;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
			m_cachedTextureKnown[stage] = false;
	}
	void invalidateProducerTopologyCache() { m_cachedTopologyKnown = false; }
	RenderResult textureCommand(Operation, GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int);
	RenderResult bufferUpdateCommand(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode, bool requireFrame, NativeBufferUpload *upload = 0);
	void enqueueCurrentPacket(); // Requires m_mutex and a current packet.
	RenderResult flush(Control, const std::shared_ptr<Reply> &, bool finalFrame, bool visible);
	RenderResult sync(Control, const std::shared_ptr<Reply> &);
	RenderResult lifecycle(Control, unsigned int, unsigned int);
	void run(RenderDeviceParameters);
	void execute(Packet &);
	RenderResult executeSortedCohort(const Packet &, const Command &);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	bool prepareDeferredIndices(const Packet &, const Command &);
	RenderResult executeDeferredSprites(const Packet &, const Command &);
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	bool canContinueSprites(const ThreadedIndexedDraw &, const OwnerDeferredSprites &);
	RenderResult continueSpriteDraw(const Packet &, const Command &, const ThreadedIndexedDraw &,
		const DeferredBinding &, detail::DeferredSpritePack *);
#endif
#endif
	template<bool Packed = false>
	RenderResult executeIndexedRecord(const Packet &, const Command &, const ThreadedIndexedDraw &,
		const ThreadedIndexedInstancedDraw *instances, detail::DeferredSpritePack *pack = nullptr,
		unsigned slot = 0);
	template<Operation Binding>
	RenderResult bindOwnerResource(GpuHandle resource, GpuHandle handle, unsigned int value,
		unsigned int offset = 0);
	RenderResult issueOwnerIndexed(const Packet &, size_t payloadOffset, unsigned int indexCount,
		unsigned int startIndex, int baseVertex, bool instanced,
		const ThreadedIndexedInstancedDraw *decodedInstances = nullptr);
	RenderResult executeCommand(const Packet &, const Command &);
	void traceOwnerFailure(const Packet &, RenderResult, const char *,
		Operation, const Command *);
	GpuHandle resolve(GpuHandle handle) const;
	OwnerResource *ownerResource(GpuHandle handle);
	void writeTarget(GpuHandle handle, bool establishesContents);
	template <typename T> T read(const Packet &packet, size_t offset) const
	{
		static_assert(std::is_trivially_copyable<T>::value, "Packet payload must be a value type");
		T value;
		std::memcpy(&value, packet.bytes.data() + offset, sizeof(value));
		return value;
	}
	void publishMetadata(RenderResult, bool refreshInfo = false);
	void clearDrawCapabilities()
	{
		m_retryResizeCapabilities = false;
		m_supportsRigidInstancing.store(false, std::memory_order_release);
		m_supportsRigidRanges.store(false, std::memory_order_release);
		m_supportsLitRigidRanges.store(false, std::memory_order_release);
		m_ownerRigidLights.reset();
		m_supportsShadowBatch.store(false, std::memory_order_release);
		m_supportsImmutableShadowBatch.store(false, std::memory_order_release);
	}
	RenderResult refreshDrawCapabilities();

	ThreadedRenderBackendFactory m_factory;
	void *m_factoryContext;
	ThreadedRenderOptions m_options;
#if defined(_WIN64)
	std::unique_ptr<PacketProfile> m_packetProfile;
#endif
	bool m_packetLane = false;
	bool m_meshFactor = false;
	size_t m_meshAnchor = NoDrawState;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	bool m_meshProof = false;
	uint64_t m_anchorConstants = 0, m_anchorBase = 0;
#endif
	std::thread::id m_producer;
	bool m_waiting, m_initialized, m_started, m_stopping;
	std::atomic<bool> m_operational, m_supportsRigidInstancing, m_supportsRigidRanges;
	std::atomic<bool> m_supportsLitRigidRanges, m_supportsShadowBatch;
	std::atomic<bool> m_supportsImmutableShadowBatch;
	bool m_ownerExecuting;
	RenderResult m_initialResult, m_infoResult,
		m_textureFilterCapabilitiesResult;
	RenderBackBufferInfo m_info;
	RenderTextureFilterCapabilities m_textureFilterCapabilities;
	mutable std::mutex m_mutex;
	std::condition_variable m_changed;
#ifdef RTS_HAS_PRESENT_CADENCE
	const cadence::Mode m_cadence = PresentMode();
	PresentTimer m_presentTimer{cadence::CanHold(m_cadence) && !m_options.serial};
	static cadence::WaitResult waitForPresent(void *device, uint64_t token, uint64_t deadline,
		uint64_t frequency, cadence::Mode requested);
#endif
	StallTrace m_trace;
	std::thread m_thread;
	std::vector<std::unique_ptr<Packet> > m_packets;
	std::vector<Packet *> m_free, m_queue;
	Packet *m_current;
	size_t m_queueRead, m_queueCount, m_pending;
	uint64_t m_tracePacketId, m_sortedPacketId;
	enum { COMPLETION_CAPACITY = 64 };
	ThreadedRenderFrameCompletion m_completions[COMPLETION_CAPACITY];
	size_t m_completionRead, m_completionCount, m_reservedCompletions;
	// Readiness only: payload, admission and all count mutations still require
	// m_mutex. Serialize mirror stores with publication/pop to avoid lost records.
	std::atomic<unsigned int> m_completionReadyCount;
	uint64_t m_completedSequence;
	RenderResult m_completedResult;
	std::unique_ptr<OwnerSortedCohort> m_ownerSorted;
#if defined(_WIN64)
	// Producer only. These are subcounts of the sorter's sink declines.
	unsigned long long m_deferStateLimit = 0, m_deferByteLimit = 0, m_deferCommandLimit = 0;
	unsigned long long m_deferReserveFailure = 0, m_deferInvalidTexture = 0;
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	std::unique_ptr<OwnerDeferredSprites> m_ownerDeferred;
#endif
	ThreadedRenderMetrics m_metrics;
	std::unique_ptr<GpuHandleAllocator> m_handles;
	std::vector<ProducerResource> m_producerResources;
	std::vector<OwnerResource> m_ownerResources;
	RenderTargetBinding m_targets;
	// Producer-only mirrors of ordered texture/topology command streams. A frame
	// or operation that can alter owner state makes the corresponding value unknown.
	GpuHandle m_cachedTextures[LEGACY_TEXTURE_STAGE_COUNT];
	bool m_cachedTextureKnown[LEGACY_TEXTURE_STAGE_COUNT];
	// True only after a complete record established default null handles
	// for every stage beyond the common sorted texture slots.
	bool m_cachedEmptyTextureTail;
	RenderPrimitiveTopology m_cachedTopology;
	bool m_cachedTopologyKnown;
	bool m_recording, m_ended;
	uint64_t m_nextSequence, m_sequence, m_lastSequence;
	RenderResult m_producerFailure;
	bool m_failureStreakObserved;
	ThreadedIndexedDraw m_drawScratch; // Producer-only layout and bindings.
#if defined(_WIN64)
	ThreadedIndexedDraw m_rangeScratch; // Separate from the scalar shadow identity proof.
#endif
	// Everything below this line belongs exclusively to the render owner.
	IRenderDevice *m_backend;
	IRenderContext *m_context;
	bool m_ownerFrameOpen, m_ownerFrameActive, m_ownerDeviceRemoved;
	bool m_retryResizeCapabilities = false;
	bool m_ownerResourceFailure, m_outsideResourceFailure;
	uint64_t m_ownerSequence;
	bool m_ownerFailureTraceAttempted;
	GpuHandle m_ownerColorTarget, m_ownerDepthTarget;
	GpuHandle m_ownerVertexBuffer, m_ownerIndexBuffer;
	unsigned int m_ownerVertexStride, m_ownerVertexOffset;
	unsigned int m_ownerIndexSize, m_ownerIndexOffset;
	// Only the FIFO consumer decodes packet bytes. Two live, aligned
	// objects retain the packet's two most recently used state prefixes.
	ThreadedIndexedInstancedDraw m_ownerDraws[2];
	// Range commands reuse the aligned world scratch. No range storage is
	// added to ordinary instanced records or their packet payloads.
	RenderRigidRange m_ownerRigidRanges[RENDER_RIGID_INSTANCE_MAX];
	std::unique_ptr<RenderRigidLightRun[]> m_ownerRigidLights;
	// Shadow suffixes are consumed synchronously after the binding commands.
	// Keep their matrix storage off the command dispatcher stack.
	RenderShadowVolume m_ownerShadowVolumes[RENDER_SHADOW_VOLUME_MAX];
#if defined(_WIN64)
	ImmutableShadowDraw m_ownerImmutableShadows[ImmutableShadowGeometry::MaxDraws];
	LayoutState m_ownerShadowLayout;
	size_t m_ownerShadowAnchor = NoDrawState;
#endif
	size_t m_ownerDrawStateOffsets[2];
	bool m_ownerWorldOverridden[2];
	size_t m_ownerLightingOffsets[2];
	bool m_ownerHasOriginalInputs[2];
	unsigned int m_ownerDrawMostRecent;
	RenderFrameOutcome m_ownerOutcome;
	RenderResult m_ownerFrameResult, m_outsideFailure, m_drainFailure;
	RenderResult m_pendingResourceFailure;
};

#if defined(_WIN64)
void ThreadedRenderOwnerView::Bind(IRenderDevice *device, IRenderContext *context)
{
	*this = {};
#if (defined(_M_X64) || defined(__x86_64__)) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	// The concrete queue is final. A proxy may forward threadedDevice()
	// while retaining independent callbacks, so never use that as proof.
	auto *queue = dynamic_cast<ThreadedRenderDevice *>(device);
	if (!queue || queue != context || !queue->producer()) return;
	drawPages = queue->m_options.drawPages;
#if !defined(_M_ARM64EC)
	// A present but empty override must not inherit a previous lookup's "not found".
	SetLastError(ERROR_SUCCESS);
	instanceWriter = rts::performance::Enabled("RTS_INSTANCE_WRITER");
#endif
	if (!queue->m_options.ownerView) return;
	// The queue's producer and the state's bound owner cannot change.
	// Reentrant wait dispatch is mutable and must be tested at every poll.
	waiting = &queue->m_waiting;
	completions = &queue->m_completionReadyCount;
	operational = &queue->m_operational;
	rigid = &queue->m_supportsRigidInstancing;
#else
	(void)device;
	(void)context;
#endif
}
#endif

RenderResult ThreadedRenderDevice::initialize(const RenderDeviceParameters &parameters)
{
	if (!producer() || m_initialized || m_thread.joinable() || m_stopping) return RENDER_RESULT_INVALID_ARGUMENT;
	if (parameters.backend != RENDER_BACKEND_D3D11) return RENDER_RESULT_UNSUPPORTED;
	try { m_thread = std::thread(&ThreadedRenderDevice::run, this, parameters); }
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
	std::unique_lock<std::mutex> lock(m_mutex);
	wait(lock, [this] { return m_started; });
	m_initialized = m_initialResult == RENDER_RESULT_OK;
	return m_initialResult;
}

bool ThreadedRenderDevice::acquire()
{
	if (m_current) return true;
	std::unique_lock<std::mutex> lock(m_mutex);
	if (m_free.empty())
	{
		++m_metrics.backpressureWaits;
		m_trace.record(StallTrace::Producer, StallTrace::AcquireWaitBegin,
			m_recording ? m_sequence : 0, 0, static_cast<unsigned int>(m_queueCount),
			static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending));
		wait(lock, [this] { return !m_free.empty(); });
		m_trace.record(StallTrace::Producer, StallTrace::AcquireWaitEnd,
			m_recording ? m_sequence : 0, 0, static_cast<unsigned int>(m_queueCount),
			static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending));
	}
	takeFreePacket();
	return true;
}

void ThreadedRenderDevice::takeFreePacket()
{
	m_current = m_free.back();
	m_free.pop_back();
#ifdef RTS_HAS_PRESENT_CADENCE
	if (cadence::CanHold(m_cadence)) m_presentTimer.interrupt();
#endif
	m_sortedPacketId = 0; // A recycled packet address does not imply the same bytes.
	m_meshAnchor = NoDrawState;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	m_anchorConstants = m_anchorBase = 0;
#endif
#if defined(_WIN64)
	if (m_packetProfile)
		m_packetProfile->mesh.anchor = m_packetProfile->layout.anchor = NoDrawState;
#endif
	m_current->sequence = m_recording ? m_sequence : 0;
	if (m_trace.enabled()) m_current->traceId = ++m_tracePacketId;
}

bool ThreadedRenderDevice::reservePayload(size_t bytes, size_t commands)
{
	acquire();
	if (bytes > m_options.maxPacketBytes || commands > m_options.maxPacketCommands)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_metrics.rejectedPackets;
		return false;
	}
	if (bytes > m_options.maxPacketBytes - m_current->bytes.size() ||
		commands > m_options.maxPacketCommands - m_current->commands.size())
	{
		// Upload-heavy map loads can exceed one packet without exceeding the
		// bounded pool. Split only at command boundaries; the owner's logical
		// frame and failure latch survive these FIFO immutable segments.
		flush(CONTROL_NONE, std::shared_ptr<Reply>(), false, false);
		acquire();
	}
	try
	{
		const size_t dataRequired = m_current->bytes.size() + bytes;
		if (dataRequired > m_current->bytes.capacity())
		{
			m_current->bytes.reserve((std::min)(m_options.maxPacketBytes,
				(std::max)(dataRequired, (std::max)(size_t(4096), m_current->bytes.capacity() * 2))));
#if defined(_WIN64)
			if (m_packetProfile) m_packetProfile->growth.add(0, m_current->bytes.size());
#endif
		}
		const size_t commandRequired = m_current->commands.size() + commands;
		if (commandRequired > m_current->commands.capacity())
			m_current->commands.reserve((std::min)(size_t(m_options.maxPacketCommands),
				(std::max)(commandRequired, (std::max)(size_t(64), m_current->commands.capacity() * 2))));
		return true;
	}
	catch (...) { return false; }
}

size_t ThreadedRenderDevice::copyPayload(const void *data, size_t bytes)
{
	const size_t offset = m_current->bytes.claim(bytes);
	if (bytes) std::memcpy(m_current->bytes.data() + offset, data, bytes);
	return offset;
}

RenderResult ThreadedRenderDevice::append(Command command, const void *payload,
	size_t bytes, bool requireFrame, NativeBufferUpload *upload)
{
	rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
	if (!usable() || (requireFrame && (!m_recording || m_ended)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(command.operation), bytes,
			requireFrame ? 1U : 0U, m_sequence);
	if (!reservePayload(bytes)) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, static_cast<uint64_t>(command.operation), bytes,
		m_options.maxPacketBytes, m_current == 0 ? 0U : m_current->bytes.size());
#if defined(_WIN64)
	// Charge the original bytes so automatic packet splits and callbacks stay
	// at exactly the same commands. Only the pointer is read in this span.
	// Also cap backing storage pinned by a packet, including unused tails.
	const size_t limit = Packet::uploadLimit(m_options.maxPacketBytes);
	// Look through a few interleaved index and vertex updates. Every link
	// pins its page until packet retirement, so equality here proves that
	// this same allocation has already been charged. Misses charge again.
	size_t pinBytes = upload ? upload->Capacity() : 0;
	if (upload)
	{
		size_t link = m_current->lastUpload;
		for (unsigned left = m_options.streamPages ? 4U : 1U; link && left; --left)
		{
			const Command &previous = m_current->commands[link - 1];
			if (m_current->uploadFor(previous) == upload)
			{
				pinBytes = 0;
				break;
			}
			link = previous.dataOffset;
		}
	}
	if (upload && bytes >= sizeof(upload) &&
		pinBytes <= limit - m_current->retainedCapacity &&
		upload->Capture(command.destinationOffset, payload, bytes))
	{
		command.payloadOffset = m_current->bytes.claim(bytes);
		std::memcpy(m_current->bytes.data() + command.payloadOffset, &upload, sizeof(upload));
		command.integers[1] = 1;
		command.dataOffset = m_current->lastUpload;
		m_current->lastUpload = m_current->commands.size() + 1;
		m_current->retainedCapacity += pinBytes;
	}
	else
#endif
	if (m_options.packetCopy && command.operation == OP_UPDATE_BUFFER &&
		bytes >= 8192 && bytes < 1536 * 1024)
	{
		// The profiled x64 CRT switches to REP MOVSB for this interval.
		// Try smaller cached copies without requiring a particular ISA.
		// One reservation, one immutable span and one update on the owner.
		command.payloadOffset = m_current->bytes.claim(bytes);
		unsigned char *out = m_current->bytes.data() + command.payloadOffset;
		const unsigned char *source = static_cast<const unsigned char *>(payload);
		for (size_t offset = 0; offset < bytes; )
		{
			const size_t count = (std::min)(bytes - offset, size_t(4096));
			std::memcpy(out + offset, source + offset, count);
			offset += count;
		}
		m_current->chunkedUploadBytes += bytes;
	}
	else
		command.payloadOffset = copyPayload(payload, bytes);
	m_current->commands.push_back(command);
#if defined(_WIN64)
	if (m_packetProfile)
	{
		const bool update = command.operation == OP_UPDATE_BUFFER;
		const bool retained = update && command.integers[1];
		const bool chunked = update && m_options.packetCopy && bytes >= 8192 && bytes < 1536 * 1024;
		m_packetProfile->record(retained ? PacketProfile::Retained :
			chunked ? PacketProfile::Chunked : PacketProfile::Append,
			command.operation, bytes, retained ? sizeof(upload) : bytes);
		if (command.operation == OP_LEGACY_LAYOUT)
			m_packetProfile->layout.observe(*m_current, command.payloadOffset, 0, true);
	}
#endif
	// The whitelist preserves producer texture knowledge (OP_TEXTURE updates its
	// stage) and primitive topology. Other state, resource, and lifecycle effects
	// fail closed.
	switch (command.operation)
	{
	case OP_TEXTURE:
	case OP_UPDATE_BUFFER:
	case OP_CLEAR:
	case OP_VIEWPORT:
	case OP_LEGACY_STATE:
	case OP_LEGACY_LAYOUT:
	case OP_VERTEX_BUFFER:
	case OP_INDEX_BUFFER:
	case OP_TOPOLOGY:
	case OP_DRAW:
	case OP_DRAW_INDEXED:
	case OP_INDEXED_DRAW_RECORD:
	case OP_DRAW_INDEXED_INSTANCED:
	case OP_INDEXED_INSTANCED_DRAW_RECORD:
	case OP_IMMUTABLE_SHADOW_BATCH:
	case OP_SHADOW_DRAW_RECORD:
	case OP_RIGID_RANGE_DRAW_RECORD:
	case OP_LIT_RIGID_RANGE_DRAW_RECORD:
		break;
	default:
		invalidateProducerTextureCache();
		invalidateProducerTopologyCache();
		break;
	}
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::beginFrame()
{
	if (!usable() || m_recording) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, m_recording ? 1U : 0U,
		m_sequence, m_lastSequence);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_completionCount + m_reservedCompletions == COMPLETION_CAPACITY)
		{
			++m_metrics.rejectedPackets;
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		if (m_ownerExecuting) ++m_metrics.producerOverlapFrames;
		++m_reservedCompletions;
#ifdef RTS_HAS_PRESENT_CADENCE
		if (cadence::CanHold(m_cadence)) m_presentTimer.interrupt();
#endif
	}
	m_recording = true;
	m_ended = false;
	invalidateProducerTopologyCache();
	m_targets = RenderTargetBinding();
	m_sequence = m_nextSequence++;
	acquire();
	m_current->sequence = m_sequence;
	const RenderResult result = append(Command(OP_BEGIN));
	if (result != RENDER_RESULT_OK)
	{
		m_recording = false;
		// OP_BEGIN temporarily marks the producer as recording.  If its append
		// fails, no frame was accepted, so do not carry that abandoned attempt's
		// synchronous failure into a later beginFrame retry.
		m_producerFailure = RENDER_RESULT_OK;
		std::lock_guard<std::mutex> lock(m_mutex);
		--m_reservedCompletions;
	}
	return result;
}

RenderResult ThreadedRenderDevice::endFrame()
{
	if (!usable() || !m_recording || m_ended)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			usable() ? 1U : 0U, m_recording ? 1U : 0U, m_ended ? 1U : 0U,
			m_sequence);
	m_ended = true;
	invalidateProducerTopologyCache();
	acquire();
	m_current->closeFrame = true;
	if (m_producerFailure == RENDER_RESULT_OK)
		m_failureStreakObserved = false;
	return m_producerFailure;
}

void ThreadedRenderDevice::PublishPendingDraws()
{
	if (!usable() || m_options.serial || !m_recording || m_ended ||
		!m_current || m_current->commands.empty())
		return;

	std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock() || m_free.empty()) return;

	// Seal the recorded prefix and reserve its replacement under the same
	// lock so the producer can continue recording without waiting for a slot.
	m_current->failure = m_producerFailure;
	enqueueCurrentPacket();
	takeFreePacket();
}

void ThreadedRenderDevice::enqueueCurrentPacket()
{
	const Packet &packet = *m_current;
#if defined(_WIN64)
	if (m_packetProfile)
	{
		m_packetProfile->packets.add(packet.bytes.size(), 0);
		if (packet.shadowPins)
		{
			m_packetProfile->shadowPinsAttempted.calls += packet.shadowPins->attempted;
			m_packetProfile->shadowPinsSaved.calls += packet.shadowPins->saved;
		}
	}
#endif
	m_metrics.directLayoutWrites += packet.directLayoutWrites;
	m_metrics.directShadowBatches += packet.directShadowBatches;
	m_metrics.shadowLayoutPatches += packet.shadowLayoutPatches;
	m_metrics.chunkedUploadBytes += packet.chunkedUploadBytes;
	m_metrics.dynamicVertexBytes += packet.dynamicVertexBytes;
	m_metrics.pagedVertexBytes += packet.pagedVertexBytes;
	m_metrics.pagedPreserveBytes += packet.pagedPreserveBytes;
	m_metrics.directRangeCommands += packet.directRangeCommands;
	m_metrics.directRangeDraws += packet.directRangeDraws;
	if (packet.mesh.draws)
	{
		m_metrics.meshDraws += packet.mesh.draws;
		m_metrics.meshBindingHits += packet.mesh.hits;
		m_metrics.meshInputReuses += packet.mesh.reuses;
		m_metrics.meshWorldPatches += packet.mesh.worlds;
		m_metrics.meshLightPatches += packet.mesh.lights;
		m_metrics.meshBytesAvoided += packet.mesh.avoided;
		m_metrics.packetLaneWrites += packet.mesh.laneWrites;
		m_metrics.packetLaneProbes += packet.mesh.laneProbes;
	}
	m_metrics.peakPacketBytes = (std::max)(m_metrics.peakPacketBytes,
		packet.bytes.size() + packet.commands.size() * sizeof(Command));
	m_queue[(m_queueRead + m_queueCount) % m_queue.size()] = m_current;
	++m_queueCount;
	++m_pending;
	m_metrics.pendingPackets = static_cast<unsigned int>(m_pending);
	m_metrics.peakPendingPackets = (std::max)(m_metrics.peakPendingPackets,
		m_metrics.pendingPackets);
	if (packet.finalFrame)
	{
		++m_metrics.submittedFrames;
		m_lastSequence = m_sequence;
		m_recording = false;
		m_ended = false;
		m_producerFailure = RENDER_RESULT_OK;
	}
	m_current = 0;
	m_trace.record(StallTrace::Producer, StallTrace::Publish, packet.sequence,
		m_trace.enabled() ? packet.traceId : 0, static_cast<unsigned int>(m_queueCount),
		static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending),
		static_cast<unsigned int>(packet.control));
	m_changed.notify_all();
}

RenderResult ThreadedRenderDevice::flush(Control control,
	const std::shared_ptr<Reply> &reply, bool finalFrame, bool visible)
{
	if (control != CONTROL_NONE || finalFrame || visible)
	{
		invalidateProducerTextureCache();
		invalidateProducerTopologyCache();
	}
	acquire();
	m_current->control = control;
	m_current->reply = reply;
	m_current->finalFrame = finalFrame;
	m_current->present = visible;
#ifdef RTS_HAS_PRESENT_CADENCE
	if (finalFrame && visible && m_cadence != cadence::Off)
		m_current->cadenceToken = m_options.serial ? cadence::Token{0, cadence::Serial} :
			cadence::ProducerFrame::Submission(m_presentTimer.retirement());
#endif
	m_current->failure = m_producerFailure;
	m_current->sequence = m_recording ? m_sequence : 0;
	std::unique_lock<std::mutex> lock(m_mutex);
	const Packet &packet = *m_current;
	enqueueCurrentPacket();
	if (reply)
	{
		const uint64_t tracePacket = m_trace.enabled() ? packet.traceId : 0;
		const uint64_t traceSequence = packet.sequence;
		m_trace.record(StallTrace::Producer, StallTrace::ReplyWaitBegin, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending), static_cast<unsigned int>(control));
		wait(lock, [&reply] { return reply->done; });
		m_trace.record(StallTrace::Producer, StallTrace::ReplyWaitEnd, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending), static_cast<unsigned int>(control));
		return reply->result;
	}
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::submitFrame(bool visible, RenderResult closingFailure,
	FrameOutputPolicy policy)
{
	if (!usable() || !m_recording || !m_ended) return RENDER_RESULT_INVALID_ARGUMENT;
	if (closingFailure != RENDER_RESULT_OK)
	{
		acquire();
		// Direct facade callers can render into a texture without going
		// through the explicit texture-pass API. The producer binding also
		// survives a drain that has already executed the command prefix.
		if (policy == FrameOutputPolicy::TexturePass ||
			(policy == FrameOutputPolicy::InspectBinding && (m_targets.hasColor || m_targets.hasDepth)) ||
			closingFailure == RENDER_RESULT_DEVICE_REMOVED)
			m_current->closingFailure = closingFailure;
		else
			m_current->displayRejection = closingFailure;
	}
	const uint64_t sequence = m_sequence;
	flush(CONTROL_NONE, std::shared_ptr<Reply>(), true, visible);
	if (!m_options.serial) return RENDER_RESULT_OK;
	// Serial reference/cancellation has no heap-allocated reply. In particular,
	// shutdown cannot lose an accepted frame when allocation is exhausted.
	std::unique_lock<std::mutex> lock(m_mutex);
	m_trace.record(StallTrace::Producer, StallTrace::SerialWaitBegin, sequence, 0,
		static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
		static_cast<unsigned int>(m_pending));
	wait(lock, [this, sequence] { return m_completedSequence >= sequence; });
	m_trace.record(StallTrace::Producer, StallTrace::SerialWaitEnd, sequence, 0,
		static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
		static_cast<unsigned int>(m_pending));
	return m_completedResult;
}

RenderResult ThreadedRenderDevice::cancelFrame(RenderResult reason)
{
	if (!usable() || !m_recording || reason == RENDER_RESULT_OK)
		return RENDER_RESULT_INVALID_ARGUMENT;
	fail(reason, __FUNCTION__, __LINE__, static_cast<uint64_t>(reason),
		m_sequence, m_ended ? 1U : 0U);
	if (!m_ended) endFrame();
	return submitFrame(false);
}

RenderResult ThreadedRenderDevice::sync(Control control, const std::shared_ptr<Reply> &reply)
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	return flush(control, reply, false, false);
}

RenderResult ThreadedRenderDevice::drain()
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try { return sync(CONTROL_FENCE, std::make_shared<Reply>()); }
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, m_sequence); }
}

RenderResult ThreadedRenderDevice::fenceResourceMutation()
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try { return sync(CONTROL_RESOURCE_FENCE, std::make_shared<Reply>()); }
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, m_sequence); }
}

RenderResult ThreadedRenderDevice::rollbackResource(GpuHandle handle)
{
	if (!usable() || !m_handles->isLive(handle))
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->handle = handle;
		const RenderResult result = sync(CONTROL_ROLLBACK_RESOURCE, reply);
		if (result != RENDER_RESULT_OK)
			return result;
		if (!releaseProducerHandle(handle)) return RENDER_RESULT_FAILED;
		m_producerResources[handle.index()] = ProducerResource();
		return RENDER_RESULT_OK;
	}
	catch (...)
	{
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			PackHandle(handle));
	}
}

RenderResult ThreadedRenderDevice::lifecycle(Control control, unsigned int width, unsigned int height)
{
	if (!usable() || m_recording) return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->width = width; reply->height = height;
		return sync(control, reply);
	}
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, static_cast<uint64_t>(control), width, height); }
}

RenderResult ThreadedRenderDevice::resizeWithRecovery(unsigned int width,
	unsigned int height, bool *recovered)
{
	if (recovered == 0 || !usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	*recovered = false;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->width = width;
		reply->height = height;
		const RenderResult result = sync(CONTROL_RESIZE, reply);
		*recovered = reply->recovered;
		return result;
	}
	catch (...)
	{
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			width, height);
	}
}

RenderResult ThreadedRenderDevice::setSwapInterval(unsigned int interval)
{
	if (!usable() || m_recording || interval > RENDER_SWAP_INTERVAL_MAX)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->interval = interval;
		return sync(CONTROL_SET_SWAP_INTERVAL, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getSwapInterval(unsigned int *interval) const
{
	if (!interval || !usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result = const_cast<ThreadedRenderDevice *>(this)->sync(
			CONTROL_GET_SWAP_INTERVAL, reply);
		if (result == RENDER_RESULT_OK)
			*interval = reply->interval;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::setGamma(float gamma, float brightness,
	float contrast, bool calibrate, bool useLimit)
{
	if (!usable() || m_recording || gamma != gamma || brightness != brightness ||
		contrast != contrast)
		return RENDER_RESULT_INVALID_ARGUMENT;
	// Preserve the legacy Set_Gamma contract at the producer boundary so both
	// direct and threaded devices publish identical effective parameters.
	gamma = gamma < 0.6f ? 0.6f : (gamma > 6.0f ? 6.0f : gamma);
	brightness = brightness < -0.5f ? -0.5f :
		(brightness > 0.5f ? 0.5f : brightness);
	contrast = contrast < 0.5f ? 0.5f :
		(contrast > 2.0f ? 2.0f : contrast);
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->gamma = gamma;
		reply->brightness = brightness;
		reply->contrast = contrast;
		reply->calibrate = calibrate;
		reply->useLimit = useLimit;
		return sync(CONTROL_SET_GAMMA, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getGamma(float *gamma, float *brightness,
	float *contrast, bool *calibrate, bool *useLimit) const
{
	if (!gamma || !brightness || !contrast || !calibrate || !useLimit ||
		!usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result =
			const_cast<ThreadedRenderDevice *>(this)->sync(
				CONTROL_GET_GAMMA, reply);
		if (result == RENDER_RESULT_OK)
		{
			*gamma = reply->gamma;
			*brightness = reply->brightness;
			*contrast = reply->contrast;
			*calibrate = reply->calibrate;
			*useLimit = reply->useLimit;
		}
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::configureResourceFaultInjection(
	RenderResourceFaultPoint point, unsigned int failOnInvocation,
	RenderResult result)
{
	if (!usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (point != RENDER_RESOURCE_FAULT_NONE &&
		(point < RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION ||
		 point > RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE ||
		 failOnInvocation == 0 ||
		 (result != RENDER_RESULT_OUT_OF_MEMORY &&
		  result != RENDER_RESULT_DEVICE_REMOVED &&
		  result != RENDER_RESULT_FAILED)))
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->faultPoint = point;
		reply->faultFailOnInvocation = failOnInvocation;
		reply->faultResult = result;
		return sync(CONTROL_CONFIGURE_RESOURCE_FAULT, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getDebugResourceStatistics(
	RenderResourceStatistics *statistics) const
{
	if (!statistics || !usable())
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result =
			const_cast<ThreadedRenderDevice *>(this)->sync(
				CONTROL_GET_RESOURCE_STATISTICS, reply);
		if (result == RENDER_RESULT_OK)
			*statistics = reply->statistics;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

void ThreadedRenderDevice::shutdown()
{
	// Destruction is a producer-owned operation. An off-producer caller is an
	// ownership violation; never detach a live thread retaining this object.
	if (std::this_thread::get_id() != m_producer || m_waiting) std::terminate();
	if (!m_thread.joinable()) return;
	if (m_initialized)
	{
		if (m_recording) cancelFrame(RENDER_RESULT_FAILED);
		else if (m_current && !m_current->commands.empty())
			flush(CONTROL_NONE, std::shared_ptr<Reply>(), false, false);
	}
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		m_stopping = true;
#ifdef RTS_HAS_PRESENT_CADENCE
		if (cadence::CanHold(m_cadence)) m_presentTimer.interrupt();
#endif
		m_changed.notify_all();
		wait(lock, [this] { return !m_started; });
	}
	m_thread.join();
#ifdef RTS_HAS_PRESENT_CADENCE
	m_presentTimer.close();
#endif
	m_trace.exportAfterJoin(m_thread);
#if defined(_WIN64)
	if (m_packetProfile || (m_options.meshPackets && m_metrics.meshDraws) || m_options.packetAppend || m_options.packetCopy ||
		m_options.shadowPacket || m_options.uploadStream || m_options.drawPages || m_options.deferSprites)
	{
		char directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
		auto openReport = [&](const char *label) -> std::FILE * {
			if (!length || length >= sizeof(directory)) return nullptr;
			char path[MAX_PATH];
			const int bytes = std::snprintf(path, sizeof(path), "%s\\%s-%lu-%llu.csv",
				directory, label, GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
			return bytes > 0 && bytes < static_cast<int>(sizeof(path)) ? std::fopen(path, "wx") : nullptr;
		};
		if (m_packetProfile)
		{
			if (std::FILE *file = openReport("packet-profile"))
			{
				m_packetProfile->report(file);
				std::fclose(file);
			}
		}
		if (m_options.meshPackets && m_metrics.meshDraws)
		{
			if (std::FILE *file = openReport("mesh-packets"))
			{
				std::fprintf(file, "draws,binding_hits,input_reuses,world_patches,light_patches,bytes_avoided\n"
					"%llu,%llu,%llu,%llu,%llu,%llu\n", m_metrics.meshDraws, m_metrics.meshBindingHits,
					m_metrics.meshInputReuses, m_metrics.meshWorldPatches, m_metrics.meshLightPatches,
					m_metrics.meshBytesAvoided);
				std::fclose(file);
			}
			if (m_packetLane)
			{
				if (std::FILE *file = openReport("packet-lane"))
				{
					std::fprintf(file, "resident_writes,shortened_probes\n%llu,%llu\n",
						m_metrics.packetLaneWrites, m_metrics.packetLaneProbes);
					std::fclose(file);
				}
			}
		}
		if (m_options.deferSprites)
		{
			if (std::FILE *file = openReport("sorted-defer"))
			{
				unsigned long long ordinary = 0, identical = 0, blend = 0;
				unsigned long long directRuns = 0, directBytes = 0;
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
				if (m_ownerDeferred)
				{
					ordinary = m_ownerDeferred->packCounters.ordinary;
					identical = m_ownerDeferred->packCounters.identical;
					blend = m_ownerDeferred->packCounters.blend;
					directRuns = m_ownerDeferred->directRuns;
					directBytes = m_ownerDeferred->directBytes;
				}
#endif
				std::fprintf(file, "uploads,triangles,draws,decline_states,decline_bytes,"
					"decline_commands,decline_reserve,decline_texture,pack_ordinary,pack_identical,pack_blend,"
					"direct_runs,geometry_copy_bytes_avoided\n"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					m_metrics.deferredSpriteUploads, m_metrics.deferredSpriteTriangles,
					m_metrics.deferredSpriteDraws, m_deferStateLimit, m_deferByteLimit,
					m_deferCommandLimit, m_deferReserveFailure, m_deferInvalidTexture,
					ordinary, identical, blend, directRuns, directBytes);
				std::fclose(file);
			}
		}
		if (m_options.shadowPacket)
		{
			if (std::FILE *file = openReport("shadow-packets"))
			{
				std::fprintf(file, "direct_batches,layout_patches,layout_bytes_avoided\n%llu,%llu,%llu\n",
					m_metrics.directShadowBatches, m_metrics.shadowLayoutPatches,
					m_metrics.shadowLayoutPatches * (sizeof(LayoutState) - ShadowLayoutPatchBytes));
				std::fclose(file);
			}
		}
		if (m_options.drawPages)
		{
			if (std::FILE *file = openReport("draw-pages"))
			{
				std::fprintf(file, "range_commands,range_draws\n%llu,%llu\n",
					m_metrics.directRangeCommands, m_metrics.directRangeDraws);
				std::fclose(file);
			}
		}
		if (m_options.uploadStream && m_metrics.dynamicVertexBytes)
		{
			if (std::FILE *file = openReport("stream-pages"))
			{
				std::fprintf(file, "stream_pages,dynamic_vertex_bytes,paged_vertex_bytes,paged_preserve_bytes\n"
					"%d,%llu,%llu,%llu\n", m_options.streamPages, m_metrics.dynamicVertexBytes,
					m_metrics.pagedVertexBytes, m_metrics.pagedPreserveBytes);
				std::fclose(file);
			}
		}
		if (m_options.packetAppend || m_options.packetCopy)
		{
			if (std::FILE *file = openReport("packet-append"))
			{
				std::fprintf(file, "packet_append,packet_copy,direct_layout_writes,chunked_upload_bytes\n"
					"%d,%d,%llu,%llu\n", m_options.packetAppend, m_options.packetCopy,
					m_metrics.directLayoutWrites, m_metrics.chunkedUploadBytes);
				std::fclose(file);
			}
		}
	}
#endif
	m_initialized = false;
	clearDrawCapabilities();
}

bool ThreadedRenderDevice::poll(ThreadedRenderFrameCompletion *completion)
{
	if (!producer() || !completion) return false;
	// An empty poll may linearize before a concurrent owner's publication.
	// Nonempty readiness never permits reading completion payload without the lock.
	if (!m_completionReadyCount.load(std::memory_order_seq_cst)) return false;
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!m_completionCount) return false;
	*completion = m_completions[m_completionRead];
	m_completionRead = (m_completionRead + 1) % COMPLETION_CAPACITY;
	--m_completionCount;
	m_completionReadyCount.store(static_cast<unsigned int>(m_completionCount),
		std::memory_order_seq_cst);
	return true;
}

bool ThreadedRenderDevice::metrics(ThreadedRenderMetrics *metrics) const
{
	if (!metrics) return false;
	std::lock_guard<std::mutex> lock(m_mutex);
	*metrics = m_metrics;
	return true;
}

RenderResult ThreadedRenderDevice::createBuffer(const BufferDescriptor &descriptor,
	const void *data, size_t bytes, GpuHandle *handle)
{
	if (!usable() || !handle) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, handle ? 1U : 0U,
		descriptor.byteCount, static_cast<uint64_t>(descriptor.binding));
	*handle = GpuHandle();
	if (!descriptor.byteCount || descriptor.byteCount > UINT_MAX || !descriptor.binding ||
		(!data && bytes) || (data && bytes != descriptor.byteCount) ||
		(!data && descriptor.usage == RENDER_USAGE_IMMUTABLE) ||
		((descriptor.binding & RENDER_BUFFER_CONSTANT) && descriptor.byteCount % 16))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			descriptor.byteCount, static_cast<uint64_t>(descriptor.binding),
			bytes, static_cast<uint64_t>(descriptor.usage));
	if (bytes > m_options.maxPacketBytes || sizeof(descriptor) > m_options.maxPacketBytes - bytes ||
		!reservePayload(sizeof(descriptor) + bytes))
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			descriptor.byteCount, bytes, m_options.maxPacketBytes,
			static_cast<uint64_t>(descriptor.binding));
	GpuHandle logical = m_handles->allocate();
	if (!logical.isValid()) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, m_handles->capacity(),
		static_cast<uint64_t>(descriptor.binding));
	Command command(OP_CREATE_BUFFER);
	command.handle = logical;
	command.payloadOffset = copyPayload(&descriptor, sizeof(descriptor));
	command.dataOffset = copyPayload(data, bytes);
	command.dataBytes = bytes;
	m_current->commands.push_back(command);
#if defined(_WIN64)
	if (m_packetProfile) m_packetProfile->direct(OP_CREATE_BUFFER, sizeof(descriptor) + bytes);
#endif
	m_producerResources[logical.index()].texture = false;
	m_producerResources[logical.index()].buffer = descriptor;
	m_producerResources[logical.index()].generation = logical.generation();
	*handle = logical;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::textureCommand(Operation operation, GpuHandle handle,
	const TextureDescriptor &descriptor, const TextureSubresourceData *data, unsigned int count)
{
	const unsigned int bpp = PixelBytes(descriptor.format);
	if (!usable() || !descriptor.width || !descriptor.height || !descriptor.mipCount ||
		descriptor.mipCount > 32 ||
		!descriptor.arrayCount || !bpp || !descriptor.binding ||
		descriptor.mipCount > UINT_MAX / descriptor.arrayCount ||
		(descriptor.dimension != RENDER_TEXTURE_2D && descriptor.dimension != RENDER_TEXTURE_CUBE) ||
		(descriptor.dimension == RENDER_TEXTURE_2D && descriptor.arrayCount != 1) ||
		(descriptor.dimension == RENDER_TEXTURE_CUBE && (descriptor.width != descriptor.height ||
			descriptor.arrayCount != 6 || (descriptor.binding & (RENDER_TEXTURE_RENDER_TARGET | RENDER_TEXTURE_DEPTH_STENCIL)))) ||
		(!data && count) || (data && count != descriptor.mipCount * descriptor.arrayCount) ||
		(!data && (descriptor.usage == RENDER_USAGE_IMMUTABLE || operation == OP_REFRESH_TEXTURE)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(operation), count,
			(static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height,
			static_cast<uint64_t>(descriptor.format));
	size_t spanBytes = 0;
	if (!Multiply(count, sizeof(TextureSpan), &spanBytes) ||
		spanBytes > m_options.maxPacketBytes - (std::min)(sizeof(descriptor), m_options.maxPacketBytes))
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(operation), count, spanBytes,
			m_options.maxPacketBytes);
	size_t total = sizeof(descriptor) + spanBytes;
	for (unsigned int i = 0; i < count; ++i)
	{
		const unsigned int mip = i % descriptor.mipCount;
		const size_t width = (std::max)(1u, mip < 32 ? descriptor.width >> mip : 0u);
		const size_t height = (std::max)(1u, mip < 32 ? descriptor.height >> mip : 0u);
		size_t rowBytes = 0, minimum = 0;
		if (!data[i].data || !data[i].rowPitch || data[i].rowPitch > UINT_MAX ||
			data[i].slicePitch > UINT_MAX || !Multiply(width, bpp, &rowBytes) ||
			data[i].rowPitch < rowBytes || !Multiply(height, data[i].rowPitch, &minimum) ||
			(data[i].slicePitch && data[i].slicePitch < minimum))
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
				i, data[i].rowPitch, data[i].slicePitch,
				(static_cast<uint64_t>(width) << 32) | height);
		const size_t bytes = (std::max)(minimum, data[i].slicePitch);
		if (total > m_options.maxPacketBytes || bytes > m_options.maxPacketBytes - total)
			return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
				i, bytes, total, m_options.maxPacketBytes);
		total += bytes;
	}
	if (!reservePayload(total)) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, static_cast<uint64_t>(operation), total,
		m_options.maxPacketBytes, count);
	Command command(operation);
	command.handle = handle;
	command.payloadOffset = copyPayload(&descriptor, sizeof(descriptor));
	command.dataOffset = m_current->bytes.claim(spanBytes);
	command.integers[0] = count;
	for (unsigned int i = 0; i < count; ++i)
	{
		const unsigned int mip = i % descriptor.mipCount;
		const size_t height = (std::max)(1u, mip < 32 ? descriptor.height >> mip : 0u);
		TextureSpan span;
		span.rowPitch = data[i].rowPitch;
		span.slicePitch = data[i].slicePitch;
		span.offset = copyPayload(data[i].data, (std::max)(span.slicePitch, span.rowPitch * height));
		std::memcpy(m_current->bytes.data() + command.dataOffset + i * sizeof(span), &span, sizeof(span));
	}
	m_current->commands.push_back(command);
#if defined(_WIN64)
	if (m_packetProfile) m_packetProfile->direct(operation, total);
#endif
	invalidateProducerTextureCache();
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::createTexture(const TextureDescriptor &descriptor,
	const TextureSubresourceData *data, unsigned int count, GpuHandle *handle)
{
	if (!usable() || !handle) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, handle ? 1U : 0U,
		count, (static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height);
	*handle = GpuHandle();
	GpuHandle logical = m_handles->allocate();
	if (!logical.isValid()) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, m_handles->capacity(), count,
		(static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height,
		static_cast<uint64_t>(descriptor.format));
	const RenderResult result = textureCommand(OP_CREATE_TEXTURE, logical, descriptor, data, count);
	if (result != RENDER_RESULT_OK) { releaseProducerHandle(logical); return result; }
	m_producerResources[logical.index()].texture = true;
	m_producerResources[logical.index()].descriptor = descriptor;
	m_producerResources[logical.index()].generation = logical.generation();
	*handle = logical;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::refreshTexture(GpuHandle handle, const TextureDescriptor &descriptor,
	const TextureSubresourceData *data, unsigned int count)
{
	if (!usable() || !valid(handle, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), usable() ? 1U : 0U,
		m_targets.hasColor ? PackHandle(m_targets.color.resource) : 0U,
		m_targets.hasDepth ? PackHandle(m_targets.depth.resource) : 0U);
	const TextureDescriptor &existing = m_producerResources[handle.index()].descriptor;
	// This capability result must be synchronous: the bridge uses it to choose
	// recreation. It is not a failed frame, unlike a failed accepted upload.
	if (!SameTexture(existing, descriptor) || existing.usage == RENDER_USAGE_IMMUTABLE)
		return RENDER_RESULT_UNSUPPORTED;
	if ((m_targets.hasColor && !m_targets.useBackBufferColor && m_targets.color.resource == handle) ||
		(m_targets.hasDepth && !m_targets.useBackBufferDepth && m_targets.depth.resource == handle))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), m_targets.hasColor ? PackHandle(m_targets.color.resource) : 0U,
			m_targets.hasDepth ? PackHandle(m_targets.depth.resource) : 0U,
			m_sequence);
	return textureCommand(OP_REFRESH_TEXTURE, handle, descriptor, data, count);
}

bool ThreadedRenderDevice::destroyResource(GpuHandle handle)
{
	if (!usable() || !m_handles->isLive(handle)) return false;
	Command command(OP_DESTROY); command.handle = handle;
	if (append(command, 0, 0, false) != RENDER_RESULT_OK) return false;
	if ((m_targets.hasColor && m_targets.color.resource == handle) ||
		(m_targets.hasDepth && m_targets.depth.resource == handle)) m_targets = RenderTargetBinding();
	return releaseProducerHandle(handle);
}

RenderResult ThreadedRenderDevice::updateBuffer(GpuHandle handle, const void *data,
	size_t bytes, size_t offset, RenderBufferUpdateMode mode)
{
	return bufferUpdateCommand(handle, data, bytes, offset, mode, true);
}

RenderResult ThreadedRenderDevice::updateBufferResource(GpuHandle handle,
	const void *data, size_t bytes, size_t offset,
	RenderBufferUpdateMode mode)
{
	return bufferUpdateCommand(handle, data, bytes, offset, mode, false);
}

RenderResult ThreadedRenderDevice::bufferUpdateCommand(GpuHandle handle,
	const void *data, size_t bytes, size_t offset,
	RenderBufferUpdateMode mode, bool requireFrame, NativeBufferUpload *upload)
{
	if (!usable() || !valid(handle, false) || !data || !bytes ||
		offset > m_producerResources[handle.index()].buffer.byteCount ||
		bytes > m_producerResources[handle.index()].buffer.byteCount - offset)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), bytes, offset, static_cast<uint64_t>(mode));
	const BufferDescriptor &descriptor = m_producerResources[handle.index()].buffer;
	if (descriptor.usage == RENDER_USAGE_IMMUTABLE) return RENDER_RESULT_UNSUPPORTED;
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE && mode != RENDER_BUFFER_UPDATE_DISCARD &&
		mode != RENDER_BUFFER_UPDATE_NO_OVERWRITE)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(mode), PackHandle(handle), bytes, offset);
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE && (descriptor.usage != RENDER_USAGE_DYNAMIC ||
		(descriptor.binding != RENDER_BUFFER_VERTEX && descriptor.binding != RENDER_BUFFER_INDEX) ||
		(mode == RENDER_BUFFER_UPDATE_DISCARD && offset)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), static_cast<uint64_t>(mode), offset,
			static_cast<uint64_t>(descriptor.binding));
	Command command(OP_UPDATE_BUFFER); command.handle = handle;
	command.dataBytes = bytes; command.destinationOffset = offset; command.integers[0] = mode;
	const bool vertex = descriptor.usage == RENDER_USAGE_DYNAMIC && descriptor.binding == RENDER_BUFFER_VERTEX;
	if (!m_options.uploadStream || !m_recording || m_ended ||
		descriptor.usage != RENDER_USAGE_DYNAMIC ||
		(mode == RENDER_BUFFER_UPDATE_PRESERVE && (!m_options.streamPages || !vertex)))
		upload = 0;
	const RenderResult result = append(command, data, bytes, requireFrame, upload);
	if (result == RENDER_RESULT_OK && vertex && m_options.uploadStream)
	{
		m_current->dynamicVertexBytes += bytes;
		if (m_current->commands.back().integers[1])
		{
			m_current->pagedVertexBytes += bytes;
			if (mode == RENDER_BUFFER_UPDATE_PRESERVE) m_current->pagedPreserveBytes += bytes;
		}
	}
	return result;
}

RenderResult ThreadedRenderDevice::copyActiveColorTargetToTexture(GpuHandle handle)
{
	if (!usable() || !valid(handle, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), usable() ? 1U : 0U,
		m_sequence);
	Command command(OP_COPY_COLOR); command.handle = handle;
	return append(command);
}

RenderResult ThreadedRenderDevice::clearTargets(unsigned int flags, const RenderFloat4 &color,
	float depth, unsigned int stencil)
{
	Command command(OP_CLEAR); command.integers[0] = flags; command.integers[1] = stencil;
	command.floats[0] = color.x; command.floats[1] = color.y;
	command.floats[2] = color.z; command.floats[3] = color.w; command.floats[4] = depth;
	return append(command);
}

RenderResult ThreadedRenderDevice::setRenderTargets(const RenderTargetBinding &binding)
{
	if (!usable() || (binding.hasColor && !binding.useBackBufferColor && !valid(binding.color.resource, true)) ||
		(binding.hasDepth && !binding.useBackBufferDepth && !valid(binding.depth.resource, true)) ||
		(binding.hasColor && binding.useBackBufferColor) || (binding.hasDepth && binding.useBackBufferDepth))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			binding.hasColor ? PackHandle(binding.color.resource) : 0U,
			binding.hasDepth ? PackHandle(binding.depth.resource) : 0U,
			(static_cast<uint64_t>(binding.hasColor) << 3) |
			(static_cast<uint64_t>(binding.hasDepth) << 2) |
			(static_cast<uint64_t>(binding.useBackBufferColor) << 1) |
			static_cast<uint64_t>(binding.useBackBufferDepth), m_sequence);
	if ((binding.hasColor && (binding.color.mip || binding.color.arraySlice)) ||
		(binding.hasDepth && (binding.depth.mip || binding.depth.arraySlice))) return RENDER_RESULT_UNSUPPORTED;
	const RenderResult result = append(Command(OP_TARGETS), &binding, sizeof(binding));
	if (result == RENDER_RESULT_OK) m_targets = binding;
	return result;
}

RenderResult ThreadedRenderDevice::setRenderTargets(GpuHandle color, GpuHandle depth)
{
	RenderTargetBinding binding;
	if (!color.isValid() && !depth.isValid()) return setRenderTargets(binding);
	binding.useBackBufferColor = false; binding.useBackBufferDepth = false;
	binding.hasColor = color.isValid(); binding.hasDepth = depth.isValid();
	binding.color.resource = color; binding.depth.resource = depth;
	return setRenderTargets(binding);
}

RenderResult ThreadedRenderDevice::setViewport(float x, float y, float w, float h, float lo, float hi)
{
	Command command(OP_VIEWPORT);
	command.floats[0] = x; command.floats[1] = y; command.floats[2] = w;
	command.floats[3] = h; command.floats[4] = lo; command.floats[5] = hi;
	return append(command);
}

RenderResult ThreadedRenderDevice::setLegacyState(const LegacyLogicalState &state,
	LegacyVertexFormat format, unsigned int mask)
{
	Command command(OP_LEGACY_STATE); command.integers[0] = format; command.integers[1] = mask;
	return append(command, &state, sizeof(state));
}

RenderResult ThreadedRenderDevice::setLegacyStateForLayout(const LegacyLogicalState &state,
	const LegacyVertexLayout &layout, unsigned int mask)
{
	if (layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			layout.elementCount, LegacyVertexLayout::MAX_ELEMENT_COUNT, mask,
			m_sequence);
	// A split can dispatch sent messages. In that case snapshot the two
	// references before append as usual. Only write directly to existing
	// storage if neither growth nor publication is possible.
	if (m_options.packetAppend && usable() && m_recording && !m_ended && m_current &&
		m_current->commands.size() < m_options.maxPacketCommands &&
		m_current->commands.size() < m_current->commands.capacity() &&
		sizeof(LayoutState) <= m_options.maxPacketBytes - m_current->bytes.size() &&
		sizeof(LayoutState) <= m_current->bytes.capacity() - m_current->bytes.size())
	{
		rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
		m_current->appendLayout(state, layout, mask);
#if defined(_WIN64)
		if (m_packetProfile)
		{
			m_packetProfile->direct(OP_LEGACY_LAYOUT, sizeof(LayoutState));
			m_packetProfile->layout.observe(*m_current, m_current->commands.back().payloadOffset, 0, true);
		}
#endif
		return RENDER_RESULT_OK;
	}
	LayoutState payload = { state, layout };
	Command command(OP_LEGACY_LAYOUT); command.integers[0] = mask;
	return append(command, &payload, sizeof(payload));
}

RenderResult ThreadedRenderDevice::setVertexBuffer(GpuHandle handle, unsigned int stride, unsigned int offset)
{
	if (!usable() || !valid(handle, false, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), stride, offset,
		usable() ? 1U : 0U);
	Command command(OP_VERTEX_BUFFER); command.handle = handle;
	command.integers[0] = stride; command.integers[1] = offset; return append(command);
}
RenderResult ThreadedRenderDevice::setIndexBuffer(GpuHandle handle, RenderFormat format, unsigned int offset)
{
	if (!usable() || !valid(handle, false, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), static_cast<uint64_t>(format),
		offset, usable() ? 1U : 0U);
	Command command(OP_INDEX_BUFFER); command.handle = handle;
	command.integers[0] = format; command.integers[1] = offset; return append(command);
}
RenderResult ThreadedRenderDevice::setTexture(unsigned int stage, GpuHandle handle)
{
	if (!usable() || !valid(handle, true, true) || stage >= LEGACY_TEXTURE_STAGE_COUNT)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			stage, PackHandle(handle), LEGACY_TEXTURE_STAGE_COUNT,
			usable() ? 1U : 0U);
	// Preserve the frame-state and handle checks even for a duplicate. A target
	// alias must still reach the owner so its exact rejection is not hidden.
	const bool targetAlias = aliasesTarget(handle);
	if (m_recording && !m_ended && !targetAlias &&
		m_producerFailure == RENDER_RESULT_OK &&
		m_cachedTextureKnown[stage] && m_cachedTextures[stage] == handle)
		return RENDER_RESULT_OK;
	Command command(OP_TEXTURE); command.handle = handle; command.integers[0] = stage;
	const RenderResult result = append(command);
	if (result == RENDER_RESULT_OK && !targetAlias)
	{
		m_cachedTextures[stage] = handle;
		m_cachedTextureKnown[stage] = true;
		if (stage >= CommonTextureStages) m_cachedEmptyTextureTail = false;
	}
	return result;
}
RenderResult ThreadedRenderDevice::setPrimitiveTopology(RenderPrimitiveTopology topology)
{
	if (!usable() || !m_recording || m_ended)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(topology), m_recording ? 1U : 0U,
			m_ended ? 1U : 0U, m_sequence);
	const bool knownTopology = IsKnownPrimitiveTopology(topology);
	if (knownTopology && m_producerFailure == RENDER_RESULT_OK &&
		m_cachedTopologyKnown && m_cachedTopology == topology)
		return RENDER_RESULT_OK;

	Command command(OP_TOPOLOGY);
	command.integers[0] = topology;
	const RenderResult result = append(command);
	if (result == RENDER_RESULT_OK && knownTopology)
	{
		m_cachedTopology = topology;
		m_cachedTopologyKnown = true;
	}
	else if (!knownTopology || result != RENDER_RESULT_OK)
		invalidateProducerTopologyCache();
	return result;
}
RenderResult ThreadedRenderDevice::draw(unsigned int count, unsigned int first)
{
	Command command(OP_DRAW); command.integers[0] = count; command.integers[1] = first; return append(command);
}
RenderResult ThreadedRenderDevice::drawIndexed(unsigned int count, unsigned int first, int base)
{
	Command command(OP_DRAW_INDEXED); command.integers[0] = count; command.integers[1] = first;
	command.signedValue = base; return append(command);
}

RenderResult ThreadedRenderDevice::drawIndexedInstanced(unsigned int count,
	unsigned int first, int base, const RenderMatrix4 *worlds, unsigned int instanceCount)
{
	if (!usable() || !m_recording || m_ended || !worlds || instanceCount < 2 ||
		instanceCount > RENDER_RIGID_INSTANCE_MAX || !count)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!supportsRigidInstancing()) return RENDER_RESULT_UNSUPPORTED;
	ThreadedIndexedInstancedDraw owned;
	owned.instanceCount = instanceCount;
	for (unsigned int i = 0; i < instanceCount; ++i) owned.worlds[i] = worlds[i];
	Command command(OP_DRAW_INDEXED_INSTANCED);
	command.integers[0] = count; command.integers[1] = first; command.signedValue = base;
	return append(command, &owned, sizeof(owned));
}

RenderResult ThreadedRenderDevice::indexedInstancedDraw(const ThreadedIndexedInstancedDraw &draw)
{
	if (!usable() || !m_recording || m_ended || !HasValidInstancedRecordShape(draw))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!supportsRigidInstancing()) return RENDER_RESULT_UNSUPPORTED;
	return indexedDrawRecord(draw.shared, OP_INDEXED_INSTANCED_DRAW_RECORD, &draw, sizeof(draw), draw.shared.state);
}

RenderResult ThreadedRenderDevice::rigidRangeDraw(const ThreadedRigidRangeDraw &draw,
	Operation op, const RenderRigidLightRun *runs, unsigned int runCount)
{
	const RigidRangeSource source = {draw.worlds, draw.ranges, runs, draw.count, runCount};
	return rigidRangeRecord(draw.shared, draw.shared.state, op, source, false);
}

RenderResult ThreadedRenderDevice::rigidRangeRecord(const ThreadedIndexedDraw &shared,
	const LegacyLogicalState &state, Operation op, const RigidRangeSource &source, bool validated)
{
	const bool lit = op == OP_LIT_RIGID_RANGE_DRAW_RECORD;
	if (!usable() || !m_recording || m_ended ||
		(lit && !validated && !ValidRigidLightRuns(source.runs, source.runCount, source.count)) ||
		!valid(shared.vertexBuffer, false) || !valid(shared.indexBuffer, false) ||
		!ValidRigidRanges(shared, source.worlds, source.ranges, source.count,
			m_producerResources[shared.vertexBuffer.index()].buffer.byteCount,
			m_producerResources[shared.indexBuffer.index()].buffer.byteCount))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	// Only the private resident writer borrows the facade's world and
	// lighting validation. Direct queue clients must prove their own tail.
	if (!validated)
	{
		for (unsigned int i = 0; i < source.count; ++i)
			if (!RigidInstancingWorldValid(source.worlds[i]))
				return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	}
	if (!(lit ? supportsLitRigidRanges() : supportsRigidRanges())) return RENDER_RESULT_UNSUPPORTED;
	return indexedDrawRecord(shared, op, &source, RigidRangeBytes(source.count, source.runCount), state);
}

#if defined(_WIN64)
RenderResult ThreadedRenderDevice::drawImmutableShadowBatch(
	const ImmutableShadowDraw *draws, unsigned int count)
{
	static_assert(std::is_standard_layout<ImmutableShadowDraw>::value &&
		std::is_trivially_copyable<ImmutableShadowDraw>::value, "packet-owned shadow descriptors");
	if (!usable() || !m_recording || m_ended || !ValidImmutableShadowBatch(draws, count))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, count);
	if (!supportsImmutableShadowBatch()) return RENDER_RESULT_UNSUPPORTED;

	// append may publish the previous packet. Only link the new command
	// once it is fully admitted, before any subsequent publication.
	Command command(OP_IMMUTABLE_SHADOW_BATCH);
	command.integers[0] = count;
	const RenderResult result = append(command, draws, count * sizeof(*draws));
	if (result != RENDER_RESULT_OK) return result;
	m_current->retainImmutableBatch(draws, count);
	return RENDER_RESULT_OK;
}

RenderResult ThreadedDrawWriter::TryAppendValidatedShadow(IRenderDevice *source, IRenderContext *context,
	const LegacyLogicalState &state, const LegacyVertexLayout &layout,
	const GpuHandle *textures, const ImmutableShadowDraw *draws, unsigned int count) const
{
	// Only the actual queue/context pair can bypass the individual calls.
	// On a miss, normal dispatch retains every callback and failure boundary.
	if (!device || device != source || device != context || !device->m_options.shadowPacket ||
		!device->usable() || !device->m_recording || device->m_ended ||
		device->m_producerFailure != RENDER_RESULT_OK || !device->m_current ||
		!device->m_cachedTopologyKnown || device->m_cachedTopology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT ||
		!draws || !count || count > ImmutableShadowGeometry::MaxDraws)
		return RENDER_RESULT_UNSUPPORTED;

	Packet &packet = *device->m_current;
	const size_t drawBytes = count * sizeof(*draws);
	const size_t bytes = sizeof(LayoutState) + drawBytes;
	if (packet.commands.capacity() - packet.commands.size() < 2 ||
		device->m_options.maxPacketCommands - packet.commands.size() < 2 ||
		packet.bytes.capacity() - packet.bytes.size() < bytes ||
		device->m_options.maxPacketBytes - packet.bytes.size() < bytes)
		return RENDER_RESULT_UNSUPPORTED;

	// A texture setter is redundant only after checking handle generation,
	// target hazards and the exact known binding, including empty slots.
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const GpuHandle texture = textures[stage];
		if (!device->m_cachedTextureKnown[stage] || device->m_cachedTextures[stage] != texture ||
			!device->valid(texture, true, true) || device->aliasesTarget(texture))
			return RENDER_RESULT_UNSUPPORTED;
	}

	// No split, growth or callback since ValidImmutableShadowBatch. Keep
	// the original command ordinals, payload charges and owner error sites.
	rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
	packet.appendLayout(state, layout, state.texturePresenceMask, device->m_options.shadowLayout);
	if (device->m_packetProfile)
	{
		const Command &snapshot = packet.commands.back();
		const bool patched = snapshot.dataBytes == ShadowLayoutPatchBytes;
		device->m_packetProfile->record(PacketProfile::Direct, OP_LEGACY_LAYOUT, sizeof(LayoutState),
			patched ? ShadowLayoutPatchBytes : sizeof(LayoutState));
		if (!patched)
			device->m_packetProfile->layout.observe(packet, snapshot.payloadOffset, 0, true);
	}
	// The owner can revoke this capability asynchronously. Observe it at
	// the draw boundary as usual. The layout is already committed, so the
	// facade's terminal failure rule applies and replay is forbidden.
	if (!device->supportsImmutableShadowBatch()) return RENDER_RESULT_FAILED;
	packet.commands.emplace_back(OP_IMMUTABLE_SHADOW_BATCH);
	Command &command = packet.commands.back();
	command.integers[0] = count;
	command.payloadOffset = device->copyPayload(draws, drawBytes);
	packet.retainImmutableBatch(draws, count);
	if (device->m_packetProfile) device->m_packetProfile->direct(OP_IMMUTABLE_SHADOW_BATCH, drawBytes);
	++packet.directShadowBatches;
	return RENDER_RESULT_OK;
}
#endif

RenderResult ThreadedRenderDevice::shadowDraw(const ThreadedShadowDraw &draw)
{
	if (!usable() || !m_recording || m_ended || draw.count < 2 ||
		draw.count > RENDER_SHADOW_VOLUME_MAX || !draw.shared.bindIndexBuffer ||
		draw.shared.useVertexFormat || draw.shared.vertexStride != 3U * sizeof(float) ||
		draw.shared.indexFormat != RENDER_FORMAT_R16_UINT ||
		draw.shared.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		draw.shared.vertexOffset || draw.shared.indexOffset)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!supportsShadowBatch()) return RENDER_RESULT_UNSUPPORTED;
	return indexedDrawRecord(draw.shared, OP_SHADOW_DRAW_RECORD, &draw, sizeof(draw), draw.shared.state);
}

RenderResult ThreadedRenderDevice::indexedDraw(const ThreadedIndexedDraw &draw)
{
	return indexedDrawRecord(draw, OP_INDEXED_DRAW_RECORD, &draw, sizeof(draw), draw.state);
}

ThreadedDrawWriter::ThreadedDrawWriter(ThreadedRenderDevice *queue)
	: device(queue)
{
}

ThreadedIndexedDraw *ThreadedDrawWriter::Prepare()
{
	canRetain = false;
	if (!device || !device->usable()) return 0;
	Packet *packet = device->m_current;
	// Reserving a new packet can pump window messages. Require room for
	// the entire uncompressed record without waiting or growing a vector
	// before borrowing an ordinary draw's mutable state.
	if (!packet || packet->commands.size() >= packet->commands.capacity() ||
		packet->commands.size() >= device->m_options.maxPacketCommands ||
		sizeof(ThreadedIndexedDraw) > packet->bytes.capacity() - packet->bytes.size() ||
		sizeof(ThreadedIndexedDraw) > device->m_options.maxPacketBytes - packet->bytes.size())
		return 0;
	if (device->m_packetLane)
	{
		// Consume the previous writer's proof *before* lending mutable
		// scratch. An abandoned preparation cannot leave a reusable prefix.
		MeshInputs &mesh = packet->mesh;
		canRetain = mesh.fromScratch && mesh.afterCommand && mesh.afterCommand == packet->commands.size();
		mesh.fromScratch = false;
	}
	return &device->m_drawScratch;
}

RenderResult ThreadedDrawWriter::Submit(const LegacyLogicalState &state, bool retained) const
{
	const ThreadedIndexedDraw &draw = device->m_drawScratch;
	if (retained && canRetain && device->matchesMeshRange(draw))
	{
		assert(draw.bindIndexBuffer && SameDrawBytes<CohortInputBytes>(
			device->m_current->bytes.data() + device->m_current->mesh.inputOffset,
			reinterpret_cast<const unsigned char *>(&draw) + sizeof(state)));
		return device->indexedDrawRecord<true>(draw, OP_INDEXED_DRAW_RECORD, &draw, sizeof(draw), state);
	}
	return device->indexedDrawRecord(draw, OP_INDEXED_DRAW_RECORD, &draw, sizeof(draw), state);
}

#if defined(_WIN64)
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
ThreadedIndexedDraw *ThreadedDrawWriter::PrepareInstances(IRenderDevice *source, IRenderContext *context,
	unsigned int count) const
{
	if (!device) return nullptr;
	const auto decline = [&]() -> ThreadedIndexedDraw * {
		if (device->m_packetProfile) device->m_packetProfile->instanceDeclines.add(0, 0);
		return nullptr;
	};
	if (device != source || device != context || !device->usable() ||
		!device->m_recording || device->m_ended || count < 2 ||
		count > RENDER_RIGID_INSTANCE_MAX) return decline();
	const Packet *packet = device->m_current;
	// Charge the full legacy record, even though only active worlds are
	// written. Never grow, split or service messages while inputs are lent.
	const size_t bytes = sizeof(ThreadedIndexedInstancedDraw);
	if (!packet || packet->commands.size() >= packet->commands.capacity() ||
		packet->commands.size() >= device->m_options.maxPacketCommands ||
		bytes > packet->bytes.capacity() - packet->bytes.size() ||
		bytes > device->m_options.maxPacketBytes - packet->bytes.size()) return decline();
	return &device->m_rangeScratch;
}

RenderResult ThreadedDrawWriter::SubmitInstances(const LegacyLogicalState &state,
	const RenderMatrix4 *worlds, unsigned int count) const
{
	const ThreadedIndexedDraw &shared = device->m_rangeScratch;
	if (!device->usable() || !device->m_recording || device->m_ended || !worlds ||
		count < 2 || count > RENDER_RIGID_INSTANCE_MAX ||
		!shared.bindIndexBuffer || shared.useVertexFormat)
		return device->fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!device->supportsRigidInstancing()) return RENDER_RESULT_UNSUPPORTED;
	const InstancedSource source = {worlds, count};
	return device->indexedDrawRecord<false, true>(shared, OP_INDEXED_INSTANCED_DRAW_RECORD, &source,
		sizeof(ThreadedIndexedInstancedDraw), state);
}
#endif

ThreadedIndexedDraw *ThreadedDrawWriter::PrepareRanges(IRenderDevice *source, IRenderContext *context,
	unsigned int count, unsigned int runCount) const
{
	if (!device || device != source || device != context || !device->m_options.drawPages ||
		!device->usable() || !device->m_recording || device->m_ended ||
		count < 2 || count > RENDER_RIGID_INSTANCE_MAX || runCount >= count) return nullptr;
	const Packet *packet = device->m_current;
	const size_t bytes = RigidRangeBytes(count, runCount);
	// Even an unshared record must fit, with no growth, packet split or
	// window message dispatch while reading the facade's caller-owned spans.
	if (!packet || packet->commands.size() >= packet->commands.capacity() ||
		packet->commands.size() >= device->m_options.maxPacketCommands ||
		bytes > packet->bytes.capacity() - packet->bytes.size() ||
		bytes > device->m_options.maxPacketBytes - packet->bytes.size()) return nullptr;
	return &device->m_rangeScratch;
}

RenderResult ThreadedDrawWriter::SubmitRanges(const LegacyLogicalState &state,
	const RenderMatrix4 *worlds, const RenderRigidRange *ranges, unsigned int count,
	const RenderRigidLightRun *runs, unsigned int runCount) const
{
	ThreadedIndexedDraw &shared = device->m_rangeScratch;
	// ValidRigidRanges reads the first matrix. The complete state is read
	// directly from its validated source on a packet state miss.
	shared.state.constants.world = state.constants.world;
	const RigidRangeSource source = {worlds, ranges, runs, count, runCount};
	const Operation op = runs ? OP_LIT_RIGID_RANGE_DRAW_RECORD : OP_RIGID_RANGE_DRAW_RECORD;
	const RenderResult result = device->rigidRangeRecord(shared, state, op, source, true);
	if (result == RENDER_RESULT_OK)
	{
		++device->m_current->directRangeCommands;
		device->m_current->directRangeDraws += count;
	}
	return result;
}
#endif

RenderResult ThreadedSortedDrawBatch::Submit(ThreadedRenderDevice *queue, const LegacyLogicalState &state)
{
	return queue->indexedDrawRecord(scratch, OP_INDEXED_DRAW_RECORD,
		&scratch, sizeof(scratch), state, this);
}

inline RenderResult ThreadedRenderDevice::indexedTextureChanges(const ThreadedIndexedDraw &draw,
	bool &emptyTextureTail, unsigned int &stages, unsigned int &textureChanges)
{
	// Only skip stages proven to be exact default null handles in both
	// the admitted record and this draw. A clear mask by itself cannot
	// establish that, and nullable noncanonical handles must still compare
	// individually. All valid handles always go through live/alias checks.
	static_assert(LEGACY_TEXTURE_STAGE_COUNT > CommonTextureStages &&
		std::is_trivially_copyable<GpuHandle>::value, "Expected a value handle array");
	emptyTextureTail = !(draw.texturePresenceMask >> CommonTextureStages) &&
		std::memcmp(draw.textures + CommonTextureStages, EmptyTextureTail, sizeof(EmptyTextureTail)) == 0;
	stages = emptyTextureTail && m_cachedEmptyTextureTail &&
		m_producerFailure == RENDER_RESULT_OK ? CommonTextureStages : LEGACY_TEXTURE_STAGE_COUNT;
	textureChanges = 0;
	for (unsigned int stage = 0; stage < stages; ++stage)
	{
		const GpuHandle texture = draw.textures[stage];
		if (!valid(texture, true, true) ||
			texture.isValid() != ((draw.texturePresenceMask & (1U << stage)) != 0))
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, stage);
		if (aliasesTarget(texture) || m_producerFailure != RENDER_RESULT_OK ||
			!m_cachedTextureKnown[stage] || m_cachedTextures[stage] != texture)
			textureChanges |= 1U << stage;
	}
	return RENDER_RESULT_OK;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
bool ThreadedDeferredSprites::Prepare(IRenderDevice *device, IRenderContext *context)
{
	// A forwarding device or context can pump callbacks or reject a
	// component independently. Require the exact concrete producer pair.
	auto *queue = device->threadedDevice();
	if (!queue || queue != device || queue != context || !queue->usable() ||
		!queue->m_ownerDeferred || !queue->m_recording ||
		queue->m_ended || !queue->m_current || queue->m_producerFailure != RENDER_RESULT_OK ||
		!queue->isOperational() || !queue->m_targets.useBackBufferColor ||
		!queue->m_targets.useBackBufferDepth || queue->m_targets.hasColor || queue->m_targets.hasDepth ||
		!queue->valid(input.vertexBuffer, false) || !queue->valid(input.indexBuffer, false) ||
		(sprites.mxcsr & _MM_MASK_MASK) != _MM_MASK_MASK || sprites.mxcsr > 0xffffU)
		return false;

	const auto &vb = queue->m_producerResources[input.vertexBuffer.index()].buffer;
	const auto &ib = queue->m_producerResources[input.indexBuffer.index()].buffer;
	if (vb.binding != RENDER_BUFFER_VERTEX || vb.usage != RENDER_USAGE_DYNAMIC ||
		vb.stride != input.vertexStride || vb.byteCount < sprites.vertices.size_bytes() ||
		ib.binding != RENDER_BUFFER_INDEX || ib.usage != RENDER_USAGE_DYNAMIC ||
		ib.stride != sizeof(unsigned short) || ib.byteCount < sprites.indices.size_bytes())
		return false;

	size_t end = 0;
	for (const auto &source : sprites.sources)
	{
		if (source.indexBase != end || !source.indexCount || source.indexCount % 3 ||
			source.binding >= sprites.bindings.size()) return false;
		end += source.indexCount;
	}
	if (end != sprites.indices.size()) return false;

	for (size_t i = 0; i < sprites.bindings.size(); ++i)
	{
		const auto &binding = sprites.bindings[i];
		for (unsigned stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			const auto texture = binding.textures[stage];
			if (!queue->valid(texture, true, true) || queue->aliasesTarget(texture))
			{
				++queue->m_deferInvalidTexture;
				return false;
			}
		}
		unsigned slot = 0;
		while (slot < stateCount && states[slot] != binding.state) ++slot;
		if (slot == stateCount)
		{
			if (slot == DeferredSortedSprites::MaxStates)
			{
				++queue->m_deferStateLimit;
				return false;
			}
			states[stateCount++] = binding.state;
		}
		stateSlots[i] = slot;
	}

	// Decline instead of publishing a partial packet or waiting for a slot.
	// Reserve may grow the current arena, but cannot change packet identity.
	const Packet &packet = *queue->m_current;
	payloadBytes = DeferredGeometryBytes(sprites.triangles.size(), sprites.sources.size()) +
		DeferredDrawBytes(stateCount, sprites.bindings.size());
	// Include the captured target + viewport and the matching restore.
	// A probe that would split here must leave the original pass untouched.
	const size_t total = sprites.vertices.size_bytes() + payloadBytes + 2 * sizeof(RenderTargetBinding);
	constexpr size_t commands = 7;
	if (total > queue->m_options.maxPacketBytes - packet.bytes.size())
	{
		++queue->m_deferByteLimit;
		return false;
	}
	if (commands > queue->m_options.maxPacketCommands - packet.commands.size())
	{
		++queue->m_deferCommandLimit;
		return false;
	}
	if (queue->reservePayload(total, commands)) return true;
	++queue->m_deferReserveFailure;
	return false;
}

RenderResult ThreadedDeferredSprites::Submit(IRenderDevice *device, GpuHandle index, size_t bytes)
{
	auto *queue = device->threadedDevice();
	if (!queue || queue != device || !queue->usable() || !queue->m_current ||
		!queue->m_recording || queue->m_ended || !queue->m_ownerDeferred || !stateCount || index != input.indexBuffer ||
		bytes != sprites.indices.size_bytes()) return RENDER_RESULT_INVALID_ARGUMENT;
	Packet &packet = *queue->m_current;
	if (payloadBytes > packet.bytes.capacity() - packet.bytes.size() ||
		2 > packet.commands.capacity() - packet.commands.size())
		return RENDER_RESULT_OUT_OF_MEMORY;

	// The mandatory update owns the immutable sorting inputs. Only its
	// adjacent draw is conditional on the frame still being successful.
	// All storage is reserved and no operation below can publish or wait.
	rts::frame_timing::Scope timing(rts::frame_timing::RendererCommandEnqueue);
	Command update(OP_UPDATE_BUFFER);
	update.handle = index;
	update.dataBytes = bytes;
	update.integers[0] = RENDER_BUFFER_UPDATE_DISCARD;
	update.integers[2] = static_cast<unsigned>(sprites.triangles.size());
	update.integers[3] = static_cast<unsigned>(sprites.sources.size());
	update.signedValue = static_cast<int>(sprites.mxcsr);
	update.dataOffset = sprites.vertices.size_bytes() / input.vertexStride;
	update.payloadOffset = queue->copyPayload(sprites.triangles.data(), sprites.triangles.size_bytes());
	queue->copyPayload(sprites.sources.data(), sprites.sources.size_bytes());
	queue->copyPayload(sprites.indices.data(), bytes);

	Command draw(OP_DEFERRED_SPRITES);
	draw.integers[0] = stateCount;
	draw.integers[1] = static_cast<unsigned>(sprites.bindings.size());
	draw.integers[2] = update.integers[2];
	draw.payloadOffset = queue->copyPayload(
		reinterpret_cast<const unsigned char *>(&input) + sizeof(input.state), CohortInputBytes);
	for (unsigned i = 0; i < stateCount; ++i)
		queue->copyPayload(states[i], sizeof(LegacyLogicalState));
	for (size_t i = 0; i < sprites.bindings.size(); ++i)
	{
		const auto &binding = sprites.bindings[i];
		DeferredBinding owned;
		std::memcpy(owned.handles, binding.textures, sizeof(owned.handles));
		owned.mask = binding.mask;
		owned.state = stateSlots[i];
		owned.group = binding.group;
		queue->copyPayload(&owned, sizeof(owned));
	}
	draw.dataBytes = packet.bytes.size() - draw.payloadOffset;
	assert(packet.bytes.size() - update.payloadOffset == payloadBytes);
	packet.commands.push_back(update);
	packet.commands.push_back(draw);
	if (queue->m_packetProfile)
	{
		queue->m_packetProfile->direct(OP_UPDATE_BUFFER, draw.payloadOffset - update.payloadOffset);
		queue->m_packetProfile->direct(OP_DEFERRED_SPRITES, draw.dataBytes);
	}

	// Only the owner knows the final texture set. End all producer proofs,
	// including scalar shared-state and sorted packet offset reuse.
	queue->invalidateProducerTextureCache();
	queue->invalidateProducerTopologyCache();
	packet.recentDrawState[0] = packet.recentDrawState[1] = NoDrawState;
	packet.recentShadowIdentity = packet.recentBaseIdentity = packet.recentLighting = 0;
	queue->m_sortedPacketId = 0;
	return RENDER_RESULT_OK;
}
#endif

bool ThreadedSortedDrawBatch::TrySubmitCohort(ThreadedRenderDevice *queue,
	const Run *runs, unsigned int count, bool compactPositionColor)
{
	// The caller already verified live R16 buffers and the facade verified
	// all initialized byte ranges. Preserve ordinary split/wait boundaries:
	// decline before mutation if even the full scalar records could split.
	Packet &packet = *queue->m_current;
	if (count < 4 || count > MaxSortedRuns ||
		packet.commands.size() == packet.commands.capacity() ||
		count > queue->m_options.maxPacketCommands - packet.commands.size() ||
		count > (queue->m_options.maxPacketBytes - packet.bytes.size()) / sizeof(scratch) ||
		!scratch.vertexStride || scratch.layout.stride != scratch.vertexStride ||
		scratch.layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT ||
		scratch.topology != RENDER_PRIMITIVE_TRIANGLE_LIST || scratch.baseVertex ||
		(compactPositionColor &&
			(scratch.vertexFormat != RENDER_VERTEX_POSITION3_COLOR || scratch.vertexStride != 16)))
		return false;
	const auto &vertex = queue->m_producerResources[scratch.vertexBuffer.index()].buffer;
	const auto &index = queue->m_producerResources[scratch.indexBuffer.index()].buffer;
	if (!(vertex.binding & RENDER_BUFFER_VERTEX) || !(index.binding & RENDER_BUFFER_INDEX))
		return false;

	// State and texture identity are independent (several sprites can share
	// a state while selecting different textures). Neither table escapes the
	// synchronous borrow. Invalid input falls back to exact prefix admission.
	const LegacyLogicalState *states[MaxSortedRuns];
	const Run *sets[MaxSortedRuns];
	unsigned int aliases[MaxSortedRuns];
	CohortRange ranges[MaxSortedRuns];
	unsigned int stateCount = 0, setCount = 0;
	for (unsigned int i = 0; i < count; ++i)
	{
		const Run &run = runs[i];
		if (!run.indexCount || run.startIndex > index.byteCount / 2 ||
			run.indexCount > index.byteCount / 2 - run.startIndex ||
			run.vertexOffset > vertex.byteCount || scratch.vertexStride > vertex.byteCount - run.vertexOffset)
			return false;
		unsigned int state = 0, set = 0;
		while (state < stateCount && states[state] != run.state) ++state;
		if (state == stateCount) states[stateCount++] = run.state;
		while (set < setCount && sets[set]->textures != run.textures) ++set;
		if (set == setCount)
		{
			if (run.texturePresenceMask >> LEGACY_TEXTURE_STAGE_COUNT) return false;
			unsigned int mask = 0;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
			{
				const GpuHandle texture = run.textures[stage];
				if (!queue->valid(texture, true, true) ||
					texture.isValid() != ((run.texturePresenceMask & (1U << stage)) != 0))
					return false;
				if (queue->aliasesTarget(texture)) mask |= 1U << stage;
			}
			aliases[set] = mask;
			sets[setCount++] = &run;
		}
		else if (sets[set]->texturePresenceMask != run.texturePresenceMask) return false;
		ranges[i] = {state, set, run.vertexOffset, run.startIndex, run.indexCount};
	}
	const size_t bytes = CohortBytes(stateCount, setCount, count);
	if (bytes > packet.bytes.capacity() - packet.bytes.size() ||
		bytes > queue->m_options.maxPacketBytes - packet.bytes.size() || !queue->isOperational())
		return false;

	// The first draw inherits global binding history. All subsequent changes
	// are internal to this command, including repeated render-target aliases.
	unsigned int changes = aliases[0];
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		if (!queue->m_cachedTextureKnown[stage] || queue->m_cachedTextures[stage] != runs[0].textures[stage])
			changes |= 1U << stage;
	const bool topology = !queue->m_cachedTopologyKnown || queue->m_cachedTopology != scratch.topology;
	rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
	const size_t offset = queue->copyPayload(
		reinterpret_cast<const unsigned char *>(&scratch) + sizeof(scratch.state), CohortInputBytes);
	for (unsigned int i = 0; i < stateCount; ++i)
		queue->copyPayload(states[i], sizeof(LegacyLogicalState));
	for (unsigned int i = 0; i < setCount; ++i)
	{
		CohortTextureSet set;
		std::memcpy(set.handles, sets[i]->textures, sizeof(set.handles));
		set.mask = sets[i]->texturePresenceMask;
		set.aliases = aliases[i];
		queue->copyPayload(&set, sizeof(set));
	}
	queue->copyPayload(ranges, count * sizeof(CohortRange));
	assert(packet.bytes.size() - offset == bytes);
#if defined(_WIN64)
	if (queue->m_packetProfile) queue->m_packetProfile->direct(OP_SORTED_COHORT, bytes);
#endif
	packet.commands.emplace_back(OP_SORTED_COHORT);
	Command &command = packet.commands.back();
	command.payloadOffset = offset;
	command.dataBytes = bytes;
	command.integers[0] = count;
	command.integers[1] = stateCount;
	command.integers[2] = setCount;
	command.integers[3] = (scratch.bindIndexBuffer ? CohortBindIndex : 0) |
		(topology ? CohortSetTopology : 0) | (compactPositionColor ? CohortCompactPosition : 0);
	command.signedValue = static_cast<int>(changes);

	// The cohort has no ordinary indexed-record offsets. End the producer
	// proof chain and publish only the actual final bindings.
	packet.recentDrawState[0] = packet.recentDrawState[1] = NoDrawState;
	packet.recentShadowIdentity = packet.recentBaseIdentity = packet.recentLighting = 0;
	packetId = 0;
	sourceCount = next = 0;
	const auto &last = runs[count - 1];
	std::memcpy(queue->m_cachedTextures, last.textures, sizeof(queue->m_cachedTextures));
	std::fill_n(queue->m_cachedTextureKnown, LEGACY_TEXTURE_STAGE_COUNT, true);
	queue->m_cachedEmptyTextureTail = !(last.texturePresenceMask >> CommonTextureStages) &&
		std::memcmp(last.textures + CommonTextureStages, EmptyTextureTail, sizeof(EmptyTextureTail)) == 0;
	queue->m_cachedTopologyKnown = true;
	queue->m_cachedTopology = scratch.topology;
	return true;
}

RenderResult ThreadedSortedDrawBatch::SubmitRuns(ThreadedRenderDevice *queue,
	const Run *runs, unsigned int count, bool compactPositionColor, unsigned int &accepted)
{
	accepted = 0;
	if (!queue->usable() || !queue->m_recording || queue->m_ended ||
		queue->m_producerFailure != RENDER_RESULT_OK || !queue->m_current ||
		scratch.indexFormat != RENDER_FORMAT_R16_UINT || scratch.indexOffset ||
		!queue->valid(scratch.vertexBuffer, false) || !queue->valid(scratch.indexBuffer, false))
		return RENDER_RESULT_OK;

	if (queue->m_ownerSorted && TrySubmitCohort(queue, runs, count, compactPositionColor))
	{
		accepted = count;
		return RENDER_RESULT_OK;
	}

	// The first draw and each new state use the ordinary encoder. Only a
	// complete original or a verified shared input prefix grants a local hit.
	// Every other input is common, so a proof is specific to the stored
	// texture mask (also determines useVertexFormat) and to this invocation.
	Packet &packet = *queue->m_current;
	const size_t indexCapacity = queue->m_producerResources[scratch.indexBuffer.index()].buffer.byteCount / 2;
	const size_t vertexBytes = queue->m_producerResources[scratch.vertexBuffer.index()].buffer.byteCount;
	const size_t commandLimit = (std::min)(packet.commands.capacity(),
		static_cast<size_t>(queue->m_options.maxPacketCommands));
	unsigned int provenMasks[SourceCapacity];
	std::fill_n(provenMasks, SourceCapacity, ~0U); // Outside the validated stage mask.
	for (; accepted < count; ++accepted)
	{
		const Run &run = runs[accepted];
		if (packet.commands.size() >= commandLimit || !queue->isOperational() ||
			!run.indexCount || run.startIndex > indexCapacity ||
			run.indexCount > indexCapacity - run.startIndex ||
			run.vertexOffset > vertexBytes || scratch.vertexStride > vertexBytes - run.vertexOffset)
			break;

		unsigned int slot = 0;
		while (slot < sourceCount && sources[slot] != run.state) ++slot;
		const bool hit = slot < sourceCount && provenMasks[slot] == run.texturePresenceMask;
		// A hit always fits in the uncompressed suffix. Keep the regular
		// encoder's split threshold, even if the final compact record is
		// shorter. Never grow the packet or wait while borrowing run views.
		const size_t room = hit ? sizeof(scratch) - sizeof(scratch.state) : sizeof(scratch);
		if (room > queue->m_options.maxPacketBytes - packet.bytes.size() ||
			room > packet.bytes.capacity() - packet.bytes.size())
			break;

		scratch.texturePresenceMask = run.texturePresenceMask;
		scratch.useVertexFormat = compactPositionColor && !run.texturePresenceMask;
		scratch.vertexOffset = run.vertexOffset;
		scratch.startIndex = run.startIndex;
		scratch.indexCount = run.indexCount;
		std::memcpy(scratch.textures, run.textures, sizeof(scratch.textures));
		if (!hit)
		{
			const RenderResult result = Submit(queue, *run.state);
			if (result != RENDER_RESULT_OK) return result;
			// Submit can reset or evict a source on a miss. Find its actual
			// slot after admission, clearing any previous occupant's proof.
			const Command &record = packet.commands.back();
			for (unsigned int i = 0; i < sourceCount; ++i)
			{
				if (sources[i] != run.state) continue;
				provenMasks[i] = record.payloadOffset == (record.dataOffset & ~FactoredMesh::Tag) || record.integers[2] ?
					run.texturePresenceMask : ~0U;
				break;
			}
			scratch.bindIndexBuffer = false;
			continue;
		}

		// No intervening state command, mutation or callback. The initial
		// draw established the topology, all texture slots, and index binding.
		// Re-evaluate every live texture and target alias, even on state hits.
		bool compact;
		unsigned int stages, changes;
		const RenderResult checked = queue->indexedTextureChanges(scratch, compact, stages, changes);
		if (checked != RENDER_RESULT_OK) return checked;
		rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
		const size_t bytes = (compact ? CompactSortedEnd : sizeof(scratch)) - DrawInputEnd;
		const size_t offset = queue->copyPayload(
			reinterpret_cast<const unsigned char *>(&scratch) + DrawInputEnd, bytes);
#if defined(_WIN64)
		if (queue->m_packetProfile)
			queue->m_packetProfile->record(PacketProfile::Shared, OP_INDEXED_DRAW_RECORD, bytes, bytes);
#endif
		packet.commands.emplace_back(OP_INDEXED_DRAW_RECORD);
		Command &record = packet.commands.back();
		record.dataOffset = offsets[slot];
		record.payloadOffset = offset;
		record.integers[0] = changes;
		record.integers[2] = 1; // Includes the original input declaration.
		record.integers[3] = compact;
		packet.rememberDrawState(record.dataOffset);
		// Submit cleared world/lighting proof metadata on the first draw.
		queue->m_cachedEmptyTextureTail = compact;
		std::memcpy(queue->m_cachedTextures, scratch.textures, stages * sizeof(GpuHandle));
	}
	return RENDER_RESULT_OK;
}

inline bool ThreadedRenderDevice::matchesMeshRange(const ThreadedIndexedDraw &draw) const
{
	// No intervening resource command, target change, sorted run, publication
	// or failure may borrow the previous validation. A rollback fences and
	// retires the packet. Offscreen aliases always use ordinary admission.
	if (!m_current || !m_current->mesh.afterCommand ||
		m_current->mesh.afterCommand != m_current->commands.size() ||
		m_current->commands.size() >= m_options.maxPacketCommands ||
		sizeof(draw) > m_options.maxPacketBytes - m_current->bytes.size() ||
		m_producerFailure != RENDER_RESULT_OK || !m_cachedTopologyKnown ||
		m_cachedTopology != draw.topology ||
		(m_targets.hasColor && !m_targets.useBackBufferColor) ||
		(m_targets.hasDepth && !m_targets.useBackBufferDepth))
		return false;

	// The immutable declaration includes VB/IB generations, stride, format,
	// index offset, presence mask and topology. Check the independent range
	// on every draw, including count and subtraction before unsigned wrap.
	const MeshInputs &mesh = m_current->mesh;
	return draw.indexCount && draw.vertexOffset <= mesh.maxVertexOffset &&
		draw.startIndex <= mesh.indexCapacity && draw.indexCount <= mesh.indexCapacity - draw.startIndex &&
		SameDrawBytes<sizeof(draw.textures)>(reinterpret_cast<const unsigned char *>(draw.textures),
			reinterpret_cast<const unsigned char *>(m_cachedTextures));
}

template<bool Continued, bool LoanedInstances>
RenderResult ThreadedRenderDevice::indexedDrawRecord(const ThreadedIndexedDraw &draw,
	Operation operation, const void *payload, size_t payloadBytes,
	const LegacyLogicalState &state, ThreadedSortedDrawBatch *batch)
{
	if (!usable() || !m_recording || m_ended)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	static_assert(!Continued || !LoanedInstances, "A scalar continuation cannot lend instances");
	const auto *instances = LoanedInstances ? static_cast<const InstancedSource *>(payload) : nullptr;
	if constexpr (LoanedInstances)
	{
		if (operation != OP_INDEXED_INSTANCED_DRAW_RECORD || !instances || !instances->worlds ||
			instances->count < 2 || instances->count > RENDER_RIGID_INSTANCE_MAX ||
			payloadBytes != sizeof(ThreadedIndexedInstancedDraw) || batch)
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	}
	// A continuation has already passed the same live range, binding,
	// target and packet checks. Specialize the common encoder so it can
	// omit all batch, growth, validation and cache update work on this path.
	if constexpr (Continued)
	{
		assert(m_packetLane && &draw == &m_drawScratch && draw.bindIndexBuffer);
		operation = OP_INDEXED_DRAW_RECORD;
		payload = &draw;
		payloadBytes = sizeof(draw);
		batch = nullptr;
	}
	const bool mesh = Continued || (m_options.meshPackets && !batch && operation == OP_INDEXED_DRAW_RECORD &&
		draw.bindIndexBuffer);
	const bool matched = Continued || (mesh && matchesMeshRange(draw) &&
		SameDrawBytes<CohortInputBytes>(m_current->bytes.data() + m_current->mesh.inputOffset,
			reinterpret_cast<const unsigned char *>(&draw) + sizeof(draw.state)));
	size_t maxVertexOffset = 0, indexCapacity = 0;
	bool emptyTextureTail = m_cachedEmptyTextureTail;
	unsigned int stages = 0, textureChanges = 0;
	if (!matched)
	{
		if (!valid(draw.vertexBuffer, false) || !valid(draw.indexBuffer, false) ||
			!draw.vertexStride || !draw.indexCount ||
			draw.layout.stride != draw.vertexStride ||
			(draw.useVertexFormat &&
				(draw.vertexFormat != RENDER_VERTEX_POSITION3_COLOR ||
				 draw.vertexStride != 16 || draw.texturePresenceMask != 0)) ||
			draw.layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT ||
			(draw.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) ||
			!IsKnownPrimitiveTopology(draw.topology))
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		const unsigned int indexSize = draw.indexFormat == RENDER_FORMAT_R16_UINT ? 2U :
			(draw.indexFormat == RENDER_FORMAT_R32_UINT ? 4U : 0U);
		const size_t indexBytes = m_producerResources[draw.indexBuffer.index()].buffer.byteCount;
		const size_t vertexBytes = m_producerResources[draw.vertexBuffer.index()].buffer.byteCount;
		if (!(m_producerResources[draw.vertexBuffer.index()].buffer.binding & RENDER_BUFFER_VERTEX) ||
			!(m_producerResources[draw.indexBuffer.index()].buffer.binding & RENDER_BUFFER_INDEX) ||
			!indexSize || draw.indexOffset % indexSize || draw.indexOffset > indexBytes ||
			draw.vertexStride > vertexBytes)
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		maxVertexOffset = vertexBytes - draw.vertexStride;
		indexCapacity = (indexBytes - draw.indexOffset) / indexSize;
		if (draw.startIndex > indexCapacity || draw.indexCount > indexCapacity - draw.startIndex ||
			draw.vertexOffset > maxVertexOffset)
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		const RenderResult checked = indexedTextureChanges(draw, emptyTextureTail, stages, textureChanges);
		if (checked != RENDER_RESULT_OK) return checked;
	}
	const bool topologyChanged = !Continued && (m_producerFailure != RENDER_RESULT_OK ||
		!m_cachedTopologyKnown || m_cachedTopology != draw.topology);
	{
		rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
		// A shared prefix must stay in this packet. If even the suffix would
		// split the packet, reserve a complete, independently usable record.
		const size_t tailBytes = payloadBytes - sizeof(state);
#ifdef _WIN64
		const LegacyShadowSnapshot::DrawProof proof = (Continued || &draw == &m_drawScratch) ?
			LegacyShadowSnapshot::Proof(state) : LegacyShadowSnapshot::DrawProof{};
		const uint64_t shadowIdentity = proof.nonWorld, baseIdentity = proof.base;
#else
		const uint64_t shadowIdentity = 0, baseIdentity = 0;
#endif
		uint64_t packetBase = 0;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (!baseIdentity && (Continued || (m_packetLane && mesh && &draw == &m_drawScratch)))
			packetBase = LegacyMeshSnapshot::PacketBase(state);
#endif
		size_t shared = NoDrawState;
		size_t lighting = 0; // Zero selects the original packet lighting.
		bool writeWorld = false;
		bool knownSortedSource = false;
		if (Continued || (m_current && m_current->commands.size() < m_options.maxPacketCommands &&
			tailBytes <= m_options.maxPacketBytes - m_current->bytes.size()))
		{
			// Only the synchronous sorted sink supplies immutable source identities.
			// A split or early publish always changes the producer packet ID.
			if (batch && m_sortedPacketId && batch->packetId == m_sortedPacketId)
			{
				// A sorted hit always refers to a complete original in
				// this packet, never to a world or lighting patch. Eviction
				// from the owner's two decoded slots only requires a reload.
				for (unsigned int i = 0; i < batch->sourceCount; ++i)
					if (batch->sources[i] == &state)
					{
						shared = batch->offsets[i];
						knownSortedSource = true;
						break;
					}
			}
			// Sorted source identities must always name a complete original
			// state. An override belongs to this command alone, never the MRU.
			if (shared == NoDrawState)
			{
				const bool allowWorld = Continued || (!batch && sizeof(RenderMatrix4) <=
					m_options.maxPacketBytes - m_current->bytes.size() - tailBytes);
				shared = m_current->findDrawState(state, allowWorld, writeWorld,
					shadowIdentity, baseIdentity, lighting, m_options.packetAppend, packetBase, m_meshFactor);
			}
		}
		// State identity alone says nothing about the vertex declaration,
		// topology or buffer generations. Compare the entire stored prefix.
		const size_t sharedOffset = shared & ~FactoredMesh::Tag;
		const bool reuseInputs = (mesh || batch) && shared != NoDrawState &&
			((matched && m_current->mesh.inputOffset == sharedOffset + sizeof(state)) ||
			 SameDrawBytes<CohortInputBytes>(
				m_current->bytes.data() + sharedOffset + sizeof(state),
				reinterpret_cast<const unsigned char *>(&draw) + sizeof(state)));
		const bool meshReuse = mesh && reuseInputs;
		const bool compact = reuseInputs && emptyTextureTail;
		const size_t skip = shared == NoDrawState ? 0 : (reuseInputs ? DrawInputEnd : sizeof(state));
		const size_t worldBytes = writeWorld ? sizeof(RenderMatrix4) : 0;
		const size_t end = compact ? CompactSortedEnd : payloadBytes;
		// The compact command reads only the leading patch and range bytes.
		// Keep the former logical charge so packet splits, waits, growth and
		// subsequent borrowed-state admissions occur at the same commands.
		const size_t recordBytes = meshReuse ? tailBytes + worldBytes : end - skip + worldBytes;
		const size_t lightingBytes = lighting == NoDrawState ? DrawLightingBytes : 0;
		// The native writer borrowed this scratch only after proving room
		// for a complete record. Nothing can grow, publish, or wait between
		// Prepare and here. A world/lighting patch replaces a larger prefix.
		const bool prepared = LoanedInstances || Continued || (m_options.fastState && &draw == &m_drawScratch);
		[[maybe_unused]] const size_t preparedBytes = LoanedInstances ? sizeof(ThreadedIndexedInstancedDraw) : sizeof(m_drawScratch);
		static_assert(DrawLightingBytes + sizeof(RenderMatrix4) <= sizeof(LegacyLogicalState),
			"Prepared native writes must fit an uncompressed record");
		assert(!prepared || (m_current && (LoanedInstances || payload == &m_drawScratch) &&
			recordBytes + lightingBytes <= preparedBytes &&
			m_current->commands.size() < m_current->commands.capacity() &&
			m_current->commands.size() < m_options.maxPacketCommands &&
			recordBytes + lightingBytes <= m_current->bytes.capacity() - m_current->bytes.size() &&
			recordBytes + lightingBytes <= m_options.maxPacketBytes - m_current->bytes.size()));
		if (!prepared && !reservePayload(recordBytes + lightingBytes))
			return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
				static_cast<uint64_t>(operation), payloadBytes, m_options.maxPacketBytes,
				m_current == 0 ? 0U : m_current->bytes.size());
		if (lightingBytes)
		{
			lighting = m_current->bytes.claim(lightingBytes);
			std::memcpy(m_current->bytes.data() + lighting,
				reinterpret_cast<const unsigned char *>(&state) + DrawLightingOffset,
				lightingBytes);
		}
		// dataOffset points to the state, payloadOffset to this record's bytes.
		const size_t offset = m_current->bytes.claim(recordBytes);
		unsigned char *destination = m_current->bytes.data() + offset;
		if (writeWorld)
			std::memcpy(destination, &state.constants.world, sizeof(RenderMatrix4));
		// Ranged records never use the compact sorted/mesh input flag.
		unsigned int rangeCount = 0, compactOrRuns = compact;
		bool factored = false;
		if (m_meshFactor && mesh && !skip)
		{
			// Reservation may have split or grown the packet. Use only the
			// current arena and never promote a partial state to an anchor.
			const auto *source = reinterpret_cast<const unsigned char *>(&state);
			const auto *anchor = m_meshAnchor == NoDrawState ? nullptr : m_current->bytes.data() + m_meshAnchor;
			bool same;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
			// Only a pinned writer with a full slot lends a snapshot. No
			// callbacks, packet publication or waits can intervene. The
			// serials name bytes, not addresses or the current live tracker.
			const uint64_t constants = m_meshProof && packetBase ? LegacyMeshSnapshot::FactoredConstants(state) : 0;
			if (constants && anchor && constants == m_anchorConstants)
			{
				constexpr size_t mask = offsetof(LegacyLogicalState, texturePresenceMask);
				static_assert(DrawWorldOffset == sizeof(LegacyPipelineState));
				const bool pipeline = packetBase == m_anchorBase;
				same = (pipeline || SameDrawBytes<DrawWorldOffset>(anchor, source)) &&
					!std::memcmp(anchor + mask, source + mask, sizeof(state) - mask);
				assert(same == FactoredMesh::sameBase(anchor, source));
				if (m_packetProfile)
				{
					++m_packetProfile->provenConstants.calls;
					if (pipeline) ++m_packetProfile->provenPipeline.calls;
				}
			}
			else
#endif
				same = anchor && FactoredMesh::sameBase(anchor, source);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
			// A complete byte match can re-establish authority after a
			// conservative invalidation. Any new anchor replaces both tags.
			if (m_meshProof && (!same || constants))
			{
				m_anchorConstants = constants;
				m_anchorBase = packetBase;
			}
#endif
			if (same)
			{
				std::memcpy(destination, &m_meshAnchor, sizeof(m_meshAnchor));
				FactoredMesh::copyEdits(destination, source);
				factored = true;
			}
			else
			{
				std::memcpy(destination, source, sizeof(state));
				m_meshAnchor = offset;
			}
			std::memcpy(destination + sizeof(state),
				static_cast<const unsigned char *>(payload) + sizeof(state), tailBytes);
		}
		else if (IsRigidRangeRecord(operation))
		{
			const auto &source = *static_cast<const RigidRangeSource *>(payload);
			rangeCount = source.count;
			compactOrRuns = source.runCount;
			unsigned char *out = destination + worldBytes;
			if (!skip && &state != &draw.state)
			{
				std::memcpy(out, &state, sizeof(state));
				std::memcpy(out + sizeof(state), reinterpret_cast<const unsigned char *>(&draw) +
					sizeof(state), sizeof(draw) - sizeof(state));
			}
			else
				std::memcpy(out, reinterpret_cast<const unsigned char *>(&draw) + skip,
					sizeof(draw) - skip);
			out += sizeof(draw) - skip;
			std::memcpy(out, source.worlds, rangeCount * sizeof(RenderMatrix4));
			std::memcpy(out + rangeCount * sizeof(RenderMatrix4), source.ranges,
				rangeCount * sizeof(RenderRigidRange));
			if (source.runCount)
				std::memcpy(out + rangeCount * RigidRangeStride, source.runs,
					source.runCount * sizeof(RenderRigidLightRun));
		}
		else if constexpr (LoanedInstances)
		{
			// Keep the same logical slot and state-sharing offsets as the
			// complete record, but never copy inactive matrices or padding.
			unsigned char *out = destination + worldBytes;
			if (!skip && &state != &draw.state)
			{
				std::memcpy(out, &state, sizeof(state));
				std::memcpy(out + sizeof(state), reinterpret_cast<const unsigned char *>(&draw) +
					sizeof(state), sizeof(draw) - sizeof(state));
			}
			else
				std::memcpy(out, reinterpret_cast<const unsigned char *>(&draw) + skip,
					sizeof(draw) - skip);
			std::memcpy(out + offsetof(ThreadedIndexedInstancedDraw, worlds) - skip,
				instances->worlds, instances->count * sizeof(RenderMatrix4));
		}
		else if (!skip && &state != &draw.state)
		{
			// The scratch prefix is unused. Copy the referenced state directly
			// into owned packet storage exactly once on a miss.
			std::memcpy(destination, &state, sizeof(state));
			std::memcpy(destination + sizeof(state),
				static_cast<const unsigned char *>(payload) + sizeof(state), tailBytes);
		}
		else
			std::memcpy(destination + worldBytes,
				static_cast<const unsigned char *>(payload) + skip, end - skip);
#if defined(_WIN64)
		if (m_packetProfile)
		{
			size_t copied = end - skip + worldBytes + lightingBytes - (factored ? FactoredMesh::Saved : 0);
			if constexpr (LoanedInstances)
			{
				copied = sizeof(draw) - skip + instances->count * sizeof(RenderMatrix4) + worldBytes + lightingBytes;
				m_packetProfile->instanceWriter.add(recordBytes + lightingBytes, copied);
				if (instances->count == 2) m_packetProfile->instanceMinimum.add(recordBytes + lightingBytes, copied);
				if (instances->count == RENDER_RIGID_INSTANCE_MAX)
					m_packetProfile->instanceMaximum.add(recordBytes + lightingBytes, copied);
			}
			m_packetProfile->record(skip ? PacketProfile::Shared :
				factored ? PacketProfile::Factored : PacketProfile::Full, operation,
				recordBytes + lightingBytes, copied);
			// The eligibility simulation compares complete byte images only.
			if (!m_meshFactor && mesh && !skip) m_packetProfile->mesh.observe(*m_current, offset, packetBase, false, Continued);
		}
#endif
		// reservePayload has already acquired space for this command. Build it
		// directly in its final slot, retaining all ordinary Command defaults.
		m_current->commands.emplace_back(operation);
		Command &command = m_current->commands.back();
		command.integers[0] = textureChanges;
		command.integers[1] = topologyChanged;
		command.integers[2] = reuseInputs;
		if constexpr (LoanedInstances)
		{
			command.integers[3] = InstancedLoanTag;
			command.signedValue = static_cast<int>(instances->count);
		}
		else
		{
			command.integers[3] = compactOrRuns;
			command.signedValue = static_cast<int>(rangeCount);
		}
		command.dataBytes = worldBytes;
		command.destinationOffset = lighting;
		command.payloadOffset = offset;
		command.dataOffset = shared == NoDrawState ? (factored ? offset | FactoredMesh::Tag : offset) : shared;
		m_current->rememberDrawState(command.dataOffset);
		// Publish the proof only after this command owns its packet bytes.
		// Every other indexed draw clears it, even on an unchanged offset.
		m_current->recentShadowIdentity = shadowIdentity;
		m_current->recentBaseIdentity = baseIdentity;
		m_current->recentLighting = lighting;
		if (mesh)
		{
			MeshInputs &inputs = m_current->mesh;
			if (Continued || m_packetLane)
			{
				inputs.packetBase = packetBase;
				inputs.fromScratch = Continued || &draw == &m_drawScratch;
				if (Continued) ++inputs.laneWrites;
			}
			++inputs.draws;
			if (matched) ++inputs.hits;
			else
			{
				inputs.maxVertexOffset = maxVertexOffset;
				inputs.indexCapacity = indexCapacity;
			}
			if (meshReuse)
			{
				++inputs.reuses;
				inputs.worlds += writeWorld;
				inputs.lights += lighting != 0;
				inputs.avoided += tailBytes - (end - skip);
			}
			// A shared state need not share its declaration. Retain the offset
			// of the actual bytes validated here, never a scratch address.
			inputs.inputOffset = meshReuse ? sharedOffset + sizeof(state) :
				offset + worldBytes + sizeof(state) - skip;
			// A draw occupying slot zero may have pumped window messages
			// during packet acquisition after its initial validation. Do not
			// lend that validation to another draw, even on a recycled address.
			inputs.afterCommand = m_current->commands.size() > 1 ? m_current->commands.size() : 0;
		}
		if (batch && !knownSortedSource)
		{
			if (!m_sortedPacketId)
			{
				// Tag only packets containing sorted records. A replacement
				// device can occupy the very same address as its predecessor.
				static std::atomic<uint64_t> nextId{1};
				m_sortedPacketId = nextId.fetch_add(1, std::memory_order_relaxed);
			}
			if (batch->packetId != m_sortedPacketId)
			{
				batch->packetId = m_sortedPacketId;
				batch->sourceCount = batch->next = 0;
			}
			const unsigned int slot = batch->next;
			batch->sources[slot] = &state;
			batch->offsets[slot] = command.dataOffset;
			batch->next = (slot + 1) % ThreadedSortedDrawBatch::SourceCapacity;
			if (batch->sourceCount < ThreadedSortedDrawBatch::SourceCapacity)
				++batch->sourceCount;
		}
	}
	if constexpr (Continued) return RENDER_RESULT_OK;
	m_cachedEmptyTextureTail = emptyTextureTail;
	for (unsigned int stage = 0; stage < stages; ++stage)
	{
		m_cachedTextures[stage] = draw.textures[stage];
		m_cachedTextureKnown[stage] = true;
	}
	m_cachedTopology = draw.topology;
	m_cachedTopologyKnown = true;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::captureBackBuffer(void *destination, size_t bytes,
	size_t rowPitch, RenderFormat *format)
{
	if (!usable() || (m_recording && !m_ended) || !destination || !format)
		return RENDER_RESULT_INVALID_ARGUMENT;
	RenderBackBufferInfo info;
	RenderResult result = getBackBufferInfo(&info);
	if (result != RENDER_RESULT_OK) return result;
	size_t required = 0, rowBytes = 0;
	if (!Multiply(info.width, 4, &rowBytes) || rowPitch < rowBytes ||
		!Multiply(info.height, rowPitch, &required) || bytes < required)
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (required > m_options.maxPacketBytes) return RENDER_RESULT_OUT_OF_MEMORY;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->pixels.resize(required); reply->rowPitch = rowPitch;
		result = sync(CONTROL_CAPTURE, reply);
		if (result == RENDER_RESULT_OK)
		{
			// The owner never retains or writes through a caller output pointer.
			std::memcpy(destination, reply->pixels.data(), required);
			*format = reply->format;
		}
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getDebugValidationErrorCount(unsigned int *count) const
{
	if (!count || !usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result = const_cast<ThreadedRenderDevice *>(this)->sync(CONTROL_DEBUG_COUNT, reply);
		if (result == RENDER_RESULT_OK) *count = reply->count;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

GpuHandle ThreadedRenderDevice::resolve(GpuHandle handle) const
{
	if (!handle.isValid() || handle.index() >= m_ownerResources.size()) return GpuHandle();
	const OwnerResource &slot = m_ownerResources[handle.index()];
	return slot.generation == handle.generation() ? slot.backend : GpuHandle();
}

OwnerResource *ThreadedRenderDevice::ownerResource(GpuHandle handle)
{
	if (!handle.isValid() || handle.index() >= m_ownerResources.size()) return 0;
	OwnerResource &slot = m_ownerResources[handle.index()];
	return slot.generation == handle.generation() ? &slot : 0;
}

void ThreadedRenderDevice::writeTarget(GpuHandle handle, bool establishesContents)
{
	OwnerResource *slot = ownerResource(handle);
	if (!slot) return;
	slot->gpuAuthoritative = true;
	if (establishesContents) slot->contentValid = true;
	slot->writtenSequence = m_ownerSequence;
}

void ThreadedRenderDevice::traceOwnerFailure(const Packet &packet,
	RenderResult result, const char *stage, Operation parent, const Command *leaf)
{
	// Owner-only, one attempt per device session. Called only on a cold failure;
	// successful rendering does not inspect configuration, clocks or files.
	if (m_ownerFailureTraceAttempted) return;
	m_ownerFailureTraceAttempted = true;
	const char *path = std::getenv("RTS_RENDER_FAILURE_TRACE");
	if (path == 0 || path[0] == '\0') return;
	char output[4096], pending[4096], record[2048];
	const int outputLength = std::snprintf(output, sizeof(output), "%s.owner", path);
	const int pendingLength = std::snprintf(pending, sizeof(pending), "%s.owner.pending", path);
	if (outputLength < 0 || static_cast<size_t>(outputLength) >= sizeof(output) ||
		pendingLength < 0 || static_cast<size_t>(pendingLength) >= sizeof(pending)) return;
	unsigned long long qpc = 0;
#ifdef _WIN32
	LARGE_INTEGER timestamp;
	if (QueryPerformanceCounter(&timestamp)) qpc = static_cast<unsigned long long>(timestamp.QuadPart);
#endif
	const int length = std::snprintf(record, sizeof(record),
		"renderer_failure source=owner diagnostic=cold-optin-not-performance qpc=%llu packet=%llu frame=%llu parent=%s stage=%s result=%d prior=%d active=%u open=%u prior_resource_failure=%u handle_valid=%u handle_index=%u handle_generation=%u arg0=%u arg1=%u arg2=%u arg3=%u signed=%d bytes=%llu offset=%llu\nexport_status=complete\n",
		qpc, static_cast<unsigned long long>(packet.sequence),
		static_cast<unsigned long long>(m_ownerSequence), OwnerOperationName(parent), stage,
		static_cast<int>(result), static_cast<int>(m_ownerFrameActive ? m_ownerFrameResult : m_outsideFailure),
		m_ownerFrameActive ? 1U : 0U, m_ownerFrameOpen ? 1U : 0U,
		(m_ownerFrameActive ? m_ownerResourceFailure : m_outsideResourceFailure) ? 1U : 0U,
		leaf != 0 && leaf->handle.isValid() ? 1U : 0U,
		leaf == 0 ? 0U : leaf->handle.index(), leaf == 0 ? 0U : leaf->handle.generation(),
		leaf == 0 ? 0U : leaf->integers[0], leaf == 0 ? 0U : leaf->integers[1],
		leaf == 0 ? 0U : leaf->integers[2], leaf == 0 ? 0U : leaf->integers[3],
		leaf == 0 ? 0 : leaf->signedValue,
		static_cast<unsigned long long>(leaf == 0 ? 0 : leaf->dataBytes),
		static_cast<unsigned long long>(leaf == 0 ? 0 : leaf->destinationOffset));
	if (length < 0 || static_cast<size_t>(length) >= sizeof(record)) return;
	std::FILE *file = std::fopen(pending, "wb");
	if (file == 0) return;
	bool complete = std::fwrite(record, 1, static_cast<size_t>(length), file) == static_cast<size_t>(length);
	if (std::fflush(file) != 0) complete = false;
	if (std::fclose(file) != 0) complete = false;
	// A pending file is never evidence of a complete export, even if its footer
	// reached disk before a flush/close error. The sidecar has one owner writer.
	if (!complete) return;
#ifdef _WIN32
	// A scanner may have opened the just-closed pending file without
	// FILE_SHARE_DELETE. Only this optional first-failure trace may wait.
	for (unsigned int retry = 0; ; ++retry)
	{
		if (MoveFileExA(pending, output, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			break;
		const DWORD error = GetLastError();
		if (error != ERROR_SHARING_VIOLATION || retry == 10)
		{
			std::fprintf(stderr, "Renderer failure trace publish failed (Win32 error %lu)\n", error);
			break;
		}
		Sleep(10);
	}
#else
	(void)std::rename(pending, output);
#endif
}

// Scalar commands and indexed records use the same binding checks. Resolve
// each generation immediately before the bind and commit only on success.
template<Operation Binding>
RenderResult ThreadedRenderDevice::bindOwnerResource(GpuHandle resource, GpuHandle handle,
	unsigned int value, unsigned int offset)
{
	static_assert(Binding == OP_VERTEX_BUFFER || Binding == OP_INDEX_BUFFER || Binding == OP_TEXTURE,
		"Expected a buffer or texture binding");
	if (!m_context) return RENDER_RESULT_FAILED;
	if (resource.isValid() && !handle.isValid()) return RENDER_RESULT_INVALID_ARGUMENT;
	if constexpr (Binding == OP_TEXTURE)
	{
		if (resource.isValid() && !m_ownerResources[resource.index()].contentValid)
			return RENDER_RESULT_FAILED;
		return m_context->setTexture(value, handle);
	}
	else
	{
		if (resource.isValid() && m_ownerResources[resource.index()].initializedBytes.empty())
			return RENDER_RESULT_FAILED;
		if constexpr (Binding == OP_VERTEX_BUFFER)
		{
			const RenderResult result = m_context->setVertexBuffer(handle, value, offset);
			if (result == RENDER_RESULT_OK)
			{
				m_ownerVertexBuffer = resource;
				m_ownerVertexStride = value;
				m_ownerVertexOffset = offset;
			}
			return result;
		}
		else
		{
			const unsigned int indexSize = value == RENDER_FORMAT_R16_UINT ? 2U :
				(value == RENDER_FORMAT_R32_UINT ? 4U : 0U);
			if (resource.isValid() && !indexSize) return RENDER_RESULT_FAILED;
			const RenderResult result = m_context->setIndexBuffer(handle, static_cast<RenderFormat>(value), offset);
			if (result == RENDER_RESULT_OK)
			{
				m_ownerIndexBuffer = resource;
				m_ownerIndexSize = indexSize;
				m_ownerIndexOffset = offset;
			}
			return result;
		}
	}
}

// Standalone instancing carries a packet payload. An expanded record already
// has an aligned, decoded instance array. Validate ranges before either draw.
RenderResult ThreadedRenderDevice::issueOwnerIndexed(const Packet &packet, size_t payloadOffset,
	unsigned int indexCount, unsigned int startIndex, int baseVertex, bool instanced,
	const ThreadedIndexedInstancedDraw *decodedInstances)
{
	if (!m_context) return RENDER_RESULT_FAILED;
	OwnerResource *indices = ownerResource(m_ownerIndexBuffer);
	OwnerResource *vertices = ownerResource(m_ownerVertexBuffer);
	if ((m_ownerVertexBuffer.isValid() &&
		(!vertices || vertices->initializedBytes.empty())) ||
		(m_ownerIndexBuffer.isValid() &&
		(!indices || !InitializedDrawRange(indices->initializedBytes,
			m_ownerIndexOffset, m_ownerIndexSize, startIndex, indexCount))))
	{
		m_ownerResourceFailure = true;
		return RENDER_RESULT_FAILED;
	}
	// Exact indexed vertex bytes are validated by NativeW3DResources before
	// enqueue; the owner has no CPU index payload and therefore cannot derive
	// min/max indices without duplicating a byte shadow.
	if (instanced)
	{
		// Expanded records were bounds-checked and decoded above. Only
		// standalone calls store a guaranteed contiguous full record here.
		if (!decodedInstances)
		{
			if (payloadOffset > packet.bytes.size() ||
				sizeof(ThreadedIndexedInstancedDraw) > packet.bytes.size() - payloadOffset)
				return RENDER_RESULT_INVALID_ARGUMENT;
			std::memcpy(&m_ownerDraws[0], packet.bytes.data() + payloadOffset, sizeof(m_ownerDraws[0]));
			m_ownerDrawStateOffsets[0] = m_ownerDrawStateOffsets[1] = NoDrawState;
			decodedInstances = &m_ownerDraws[0];
		}
		const ThreadedIndexedInstancedDraw &owned = *decodedInstances;
		if (owned.instanceCount < 2 || owned.instanceCount > RENDER_RIGID_INSTANCE_MAX)
			return RENDER_RESULT_INVALID_ARGUMENT;
		writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
		return m_context->drawIndexedInstanced(indexCount, startIndex, baseVertex,
			owned.worlds, owned.instanceCount);
	}
	writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
	return m_context->drawIndexed(indexCount, startIndex, baseVertex);
}

// Shared owner transaction for scalar and cohort draws. Rigid ranges and
// shadows bind through the same checks and retain their special draw calls.
template<bool Packed>
RenderResult ThreadedRenderDevice::executeIndexedRecord(const Packet &packet,
	const Command &command, const ThreadedIndexedDraw &draw,
	const ThreadedIndexedInstancedDraw *instances, detail::DeferredSpritePack *pack, unsigned slot)
{
	(void)pack; (void)slot;
	const bool instanced = instances != nullptr;
	const bool ranged = IsRigidRangeRecord(command.operation);
	const unsigned int *u = command.integers;
	RenderResult result = BackendCall([&] {
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
		if constexpr (Packed) return pack->Publish(draw, slot);
#endif
		if (instanced || ranged)
			return m_context->setLegacyStateForInstancedDraw(draw.state, draw.layout, draw.texturePresenceMask);
		return draw.useVertexFormat ?
			m_context->setLegacyState(draw.state, draw.vertexFormat, draw.texturePresenceMask) :
			m_context->setLegacyStateForLayout(draw.state, draw.layout, draw.texturePresenceMask);
	});
	if (result != RENDER_RESULT_OK)
	{
		traceOwnerFailure(packet, result, draw.useVertexFormat ? "state" : "layout", command.operation, &command);
		return result;
	}
	// Dispatch directly to the same owner handlers as standalone commands.
	// Only a failure needs a materialized leaf for the diagnostic trace.
	auto failed = [&](Operation operation, GpuHandle handle, unsigned int a, unsigned int b = 0) {
		if (handle.isValid()) m_ownerResourceFailure = true;
		Command leaf(operation);
		leaf.handle = handle;
		leaf.integers[0] = a;
		leaf.integers[1] = b;
		if (operation == OP_DRAW_INDEXED || operation == OP_DRAW_INDEXED_INSTANCED)
		{
			leaf.payloadOffset = command.payloadOffset;
			leaf.signedValue = draw.baseVertex;
		}
		traceOwnerFailure(packet, result, OwnerOperationName(operation), command.operation, &leaf);
		return result;
	};
	result = BackendCall([&] {
		return bindOwnerResource<OP_VERTEX_BUFFER>(draw.vertexBuffer, resolve(draw.vertexBuffer),
			draw.vertexStride, draw.vertexOffset);
	});
	if (result != RENDER_RESULT_OK)
		return failed(OP_VERTEX_BUFFER, draw.vertexBuffer, draw.vertexStride, draw.vertexOffset);

	unsigned int changes = u[0] & ((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U);
	for (unsigned int stage = 0; changes; ++stage, changes >>= 1)
	{
		if (!(changes & 1U)) continue;
		const GpuHandle texture = draw.textures[stage];
		result = BackendCall([&] {
			return bindOwnerResource<OP_TEXTURE>(texture, resolve(texture), stage);
		});
		if (result != RENDER_RESULT_OK) return failed(OP_TEXTURE, texture, stage);
	}
	if (u[1])
	{
		result = BackendCall([&] {
			return m_context ? m_context->setPrimitiveTopology(draw.topology) : RENDER_RESULT_FAILED;
		});
		if (result != RENDER_RESULT_OK) return failed(OP_TOPOLOGY, GpuHandle(), draw.topology);
	}
	if (draw.bindIndexBuffer)
	{
		result = BackendCall([&] {
			return bindOwnerResource<OP_INDEX_BUFFER>(draw.indexBuffer, resolve(draw.indexBuffer),
				draw.indexFormat, draw.indexOffset);
		});
		if (result != RENDER_RESULT_OK)
			return failed(OP_INDEX_BUFFER, draw.indexBuffer, draw.indexFormat, draw.indexOffset);
	}
	else if (m_ownerIndexBuffer != draw.indexBuffer ||
		m_ownerIndexOffset != draw.indexOffset ||
		m_ownerIndexSize != (draw.indexFormat == RENDER_FORMAT_R16_UINT ? 2U : 4U))
	{
		m_ownerResourceFailure = true;
		Command index(OP_INDEX_BUFFER); index.handle = draw.indexBuffer;
		index.integers[0] = draw.indexFormat; index.integers[1] = draw.indexOffset;
		traceOwnerFailure(packet, RENDER_RESULT_INVALID_ARGUMENT, "index-reuse-validation", command.operation, &index);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (ranged || command.operation == OP_SHADOW_DRAW_RECORD) return RENDER_RESULT_OK;
	result = BackendCall([&] {
		return issueOwnerIndexed(packet, command.payloadOffset, draw.indexCount, draw.startIndex,
			draw.baseVertex, instanced, instances);
	});
	if (result != RENDER_RESULT_OK)
		return failed(instanced ? OP_DRAW_INDEXED_INSTANCED : OP_DRAW_INDEXED, GpuHandle(),
			draw.indexCount, draw.startIndex);
	return result;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
bool ThreadedRenderDevice::prepareDeferredIndices(const Packet &packet, const Command &command)
{
	using Batch = DeferredSortedSprites;
	const unsigned count = command.integers[2], sources = command.integers[3];
	const unsigned controls = static_cast<unsigned>(command.signedValue);
	const size_t vertices = command.dataOffset;
	if (!m_ownerDeferred || !m_ownerFrameActive || packet.sequence != m_ownerSequence ||
		!count || count > Batch::MaxTriangles || !sources || sources > Batch::MaxSources ||
		!vertices || vertices > 65536U || controls > 0xffffU || (controls & _MM_MASK_MASK) != _MM_MASK_MASK ||
		command.integers[0] != RENDER_BUFFER_UPDATE_DISCARD || command.integers[1] ||
		command.destinationOffset || command.dataBytes != count * 3 * sizeof(unsigned short) ||
		command.payloadOffset > packet.bytes.size() ||
		DeferredGeometryBytes(count, sources) > packet.bytes.size() - command.payloadOffset)
		return false;

	auto &owner = *m_ownerDeferred;
	owner.drawOffset = NoDrawState;
	++owner.uploads;
	owner.trianglesAttempted += count;
	const unsigned char *data = packet.bytes.data() + command.payloadOffset;
	std::memcpy(owner.triangles, data, count * sizeof(*owner.triangles));
	data += count * sizeof(*owner.triangles);
	const size_t sourceBytes = sources * sizeof(*owner.sources);
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	const bool direct = UseSpritePack();
	if (!direct)
#endif
	{
		std::memcpy(owner.sources, data, sourceBytes);
		std::memcpy(owner.original, data + sourceBytes, command.dataBytes);
	}

	// The producer has already validated finite depths and established
	// sphere-spliced order. Use its exact DAZ/FTZ/rounding controls only
	// during the pure comparison kernel. No D3D call sees those controls.
	const unsigned saved = _mm_getcsr();
	_mm_setcsr(controls);
	triangle_order::Sort<true>(owner.triangles, owner.triangles + count);
	_mm_setcsr(saved);

#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	if (direct)
	{
		if (!detail::DecodeSpriteIndices({owner.triangles, count}, {data, sourceBytes},
			{data + sourceBytes, command.dataBytes}, vertices, owner.order, owner.indices)) return false;
		owner.vertexCount = vertices;
		owner.directBytes += sourceBytes + command.dataBytes;
	}
	else
#endif
	{
		for (unsigned i = 0; i < count; ++i)
		{
			const auto &triangle = owner.triangles[i];
			if (triangle.submissionIndex >= sources) return false;
			const auto &source = owner.sources[triangle.submissionIndex];
			if (triangle.firstIndex + 3U > source.indexCount ||
				static_cast<unsigned>(source.indexBase) + source.indexCount > count * 3U) return false;
			owner.order[i] = source.binding;
			const auto *in = owner.original + source.indexBase + triangle.firstIndex;
			auto *out = owner.indices + 3 * i;
			out[0] = static_cast<unsigned short>(source.bias + in[0]);
			out[1] = static_cast<unsigned short>(source.bias + in[1]);
			out[2] = static_cast<unsigned short>(source.bias + in[2]);
			if (out[0] >= vertices || out[1] >= vertices || out[2] >= vertices) return false;
		}
	}
	owner.drawOffset = command.payloadOffset + DeferredGeometryBytes(count, sources);
	owner.index = command.handle;
	owner.count = count;
	return true;
}

#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
bool ThreadedRenderDevice::canContinueSprites(const ThreadedIndexedDraw &draw,
	const OwnerDeferredSprites &owner)
{
	// The first run just bound and drew this exact pair on the concrete
	// immediate context. The whole command shares one input declaration.
	// Prove the union of the draw ranges while the owner has exclusive
	// access to both allocations. A miss retains ordinary per-run checks.
	if (m_ownerVertexBuffer != draw.vertexBuffer || m_ownerVertexOffset || draw.vertexOffset ||
		m_ownerVertexStride != draw.vertexStride || draw.vertexStride != DeferredSortedSprites::Stride ||
		m_ownerIndexBuffer != draw.indexBuffer || m_ownerIndexOffset || draw.indexOffset ||
		m_ownerIndexSize != 2 || draw.indexFormat != RENDER_FORMAT_R16_UINT ||
		draw.baseVertex || draw.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		m_ownerColorTarget.isValid() || m_ownerDepthTarget.isValid())
		return false;
	const auto *vertices = ownerResource(draw.vertexBuffer);
	const auto *indices = ownerResource(draw.indexBuffer);
	return vertices && !vertices->texture && vertices->backend.isValid() &&
		indices && !indices->texture && indices->backend.isValid() &&
		IsInitializedRange(vertices->initializedBytes, 0, owner.vertexCount * draw.vertexStride) &&
		IsInitializedRange(indices->initializedBytes, 0, owner.count * 3U * sizeof(unsigned short));
}

RenderResult ThreadedRenderDevice::continueSpriteDraw(const Packet &packet, const Command &record,
	const ThreadedIndexedDraw &draw, const DeferredBinding &binding, detail::DeferredSpritePack *pack)
{
	// No resource update, geometry mutation, callback or other command
	// can interleave here. State publication and textures can still fail.
	RenderResult result = BackendCall([&] {
		return pack ? pack->Publish(draw, binding.state) :
			m_context->setLegacyStateForLayout(draw.state, draw.layout, draw.texturePresenceMask);
	});
	if (result != RENDER_RESULT_OK)
	{
		traceOwnerFailure(packet, result, "layout", record.operation, &record);
		return result;
	}
	for (unsigned changes = record.integers[0]; changes; changes &= changes - 1)
	{
		const unsigned stage = std::countr_zero(changes);
		const auto handle = binding.handles[stage];
		result = BackendCall([&] {
			return bindOwnerResource<OP_TEXTURE>(handle, resolve(handle), stage);
		});
		if (result != RENDER_RESULT_OK)
		{
			if (handle.isValid()) m_ownerResourceFailure = true;
			Command texture(OP_TEXTURE);
			texture.handle = handle;
			texture.integers[0] = stage;
			traceOwnerFailure(packet, result, OwnerOperationName(texture.operation), record.operation, &texture);
			return result;
		}
	}
	writeTarget(m_ownerColorTarget, false);
	writeTarget(m_ownerDepthTarget, false);
	// Native index-image validation and constant refresh still run for
	// every draw, in precisely the same order as executeIndexedRecord.
	result = BackendCall([&] { return m_context->drawIndexed(draw.indexCount, draw.startIndex, draw.baseVertex); });
	if (result != RENDER_RESULT_OK)
	{
		Command indexed(OP_DRAW_INDEXED);
		indexed.payloadOffset = record.payloadOffset;
		indexed.integers[0] = draw.indexCount;
		indexed.integers[1] = draw.startIndex;
		indexed.signedValue = draw.baseVertex;
		traceOwnerFailure(packet, result, OwnerOperationName(indexed.operation), record.operation, &indexed);
	}
	return result;
}
#endif

RenderResult ThreadedRenderDevice::executeDeferredSprites(const Packet &packet, const Command &command)
{
	using Batch = DeferredSortedSprites;
	const unsigned states = command.integers[0], bindings = command.integers[1];
	if (!m_ownerDeferred || !m_ownerFrameActive || !m_ownerFrameOpen || packet.sequence != m_ownerSequence ||
		m_ownerDeferred->drawOffset != command.payloadOffset || m_ownerDeferred->count != command.integers[2] ||
		!states || states > Batch::MaxStates || !bindings || bindings > Batch::MaxBindings ||
		command.payloadOffset > packet.bytes.size() || command.dataBytes != DeferredDrawBytes(states, bindings) ||
		command.dataBytes > packet.bytes.size() - command.payloadOffset)
		return RENDER_RESULT_INVALID_ARGUMENT;

	auto &owner = *m_ownerDeferred;
	owner.drawOffset = NoDrawState;
	const auto *input = packet.bytes.data() + command.payloadOffset;
	const auto *source = input + CohortInputBytes;
	for (unsigned i = 0; i < states; ++i)
	{
		auto &draw = owner.draws[i];
		std::memcpy(&draw.state, source, sizeof(draw.state));
		source += sizeof(draw.state);
		std::memcpy(reinterpret_cast<unsigned char *>(&draw) + sizeof(draw.state), input, CohortInputBytes);
		if (draw.indexBuffer != owner.index) return RENDER_RESULT_INVALID_ARGUMENT;
		draw.vertexOffset = 0;
		draw.baseVertex = 0;
	}
	std::memcpy(owner.bindings, source, bindings * sizeof(DeferredBinding));

#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	// The common layout and the copied logical images above are immutable
	// until this loop exits. Texture masks, handles and draw ranges are not.
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_SORT_PACK"));
	std::optional<detail::DeferredSpritePack> pack;
	detail::SpriteTextureTails tails;
	bool direct = false, eligible = false;
	if ((enabled || UseSpritePack()) && !owner.draws[0].useVertexFormat)
	{
		const bool concrete = pack.emplace().Attach(m_backend, m_context);
		eligible = concrete && UseSpritePack();
		if (!concrete || !enabled) pack.reset();
		else pack->counters = &owner.packCounters;
	}
#endif

	// Match PackCapturedSprites: merge adjacent equivalent bindings and
	// keep the first source's exact state, including signed zeros.
	const DeferredBinding *previous = nullptr;
	Command record(OP_DEFERRED_SPRITES);
	record.payloadOffset = command.payloadOffset;
	for (unsigned begin = 0; begin < owner.count; )
	{
		if (owner.order[begin] >= bindings) return RENDER_RESULT_INVALID_ARGUMENT;
		const auto &binding = owner.bindings[owner.order[begin]];
		if (binding.state >= states || binding.group >= bindings) return RENDER_RESULT_INVALID_ARGUMENT;
		unsigned end = begin + 1;
		while (end < owner.count && owner.order[end] < bindings &&
			owner.bindings[owner.order[end]].group == binding.group) ++end;
		auto &draw = owner.draws[binding.state];
		draw.texturePresenceMask = binding.mask;
		draw.startIndex = begin * 3;
		draw.indexCount = (end - begin) * 3;
		draw.bindIndexBuffer = !begin;
		record.integers[1] = !begin;
		++owner.drawsAttempted;
		RenderResult result;
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
		if (direct)
		{
			record.integers[0] = tails.Changes(owner.bindings,
				static_cast<unsigned>(previous - owner.bindings), owner.order[begin]);
			++owner.directRuns;
			result = continueSpriteDraw(packet, record, draw, binding, pack ? &*pack : nullptr);
		}
		else
#endif
		{
			std::memcpy(draw.textures, binding.handles, sizeof(draw.textures));
			unsigned changes = 0;
			for (unsigned stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				if (!previous || previous->handles[stage] != binding.handles[stage]) changes |= 1U << stage;
			record.integers[0] = changes;
			result =
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
				pack ? executeIndexedRecord<true>(packet, record, draw, nullptr, &*pack, binding.state) :
#endif
				executeIndexedRecord(packet, record, draw, nullptr);
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
			if (!begin && eligible && result == RENDER_RESULT_OK && canContinueSprites(draw, owner))
			{
				tails.Prepare(owner.bindings, bindings);
				direct = true;
			}
#endif
		}
		if (result != RENDER_RESULT_OK) return result;
		previous = &binding;
		begin = end;
	}
	return RENDER_RESULT_OK;
}
#endif

RenderResult ThreadedRenderDevice::executeSortedCohort(const Packet &packet, const Command &command)
{
	const unsigned int count = command.integers[0], states = command.integers[1];
	const unsigned int sets = command.integers[2], flags = command.integers[3];
	if (!m_ownerSorted || !m_ownerFrameActive || !m_ownerFrameOpen || packet.sequence != m_ownerSequence ||
		count < 4 || count > MaxSortedRuns || !states || states > count || !sets || sets > count ||
		command.payloadOffset > packet.bytes.size() ||
		command.dataBytes != CohortBytes(states, sets, count) ||
		command.dataBytes > packet.bytes.size() - command.payloadOffset)
		return RENDER_RESULT_INVALID_ARGUMENT;

	OwnerSortedCohort &cohort = *m_ownerSorted;
	++cohort.commandsAttempted;
	const unsigned char *input = packet.bytes.data() + command.payloadOffset;
	const unsigned char *source = input + CohortInputBytes;
	for (unsigned int i = 0; i < states; ++i)
	{
		ThreadedIndexedDraw &draw = cohort.draws[i];
		std::memcpy(&draw.state, source, sizeof(draw.state));
		source += sizeof(draw.state);
		std::memcpy(reinterpret_cast<unsigned char *>(&draw) + sizeof(draw.state), input, CohortInputBytes);
		draw.baseVertex = 0;
	}
	std::memcpy(cohort.textures, source, sets * sizeof(CohortTextureSet));
	size_t offset = command.payloadOffset + command.dataBytes - count * sizeof(CohortRange);

	const CohortTextureSet *previous = nullptr;
	Command record(OP_SORTED_COHORT);
	for (unsigned int i = 0; i < count; ++i, offset += sizeof(CohortRange))
	{
		const CohortRange range = read<CohortRange>(packet, offset);
		if (range.state >= states || range.textures >= sets || !range.indexCount)
			return RENDER_RESULT_INVALID_ARGUMENT;
		const CohortTextureSet &set = cohort.textures[range.textures];
		ThreadedIndexedDraw &draw = cohort.draws[range.state];
		draw.texturePresenceMask = set.mask;
		draw.useVertexFormat = (flags & CohortCompactPosition) && !set.mask;
		draw.vertexOffset = range.vertexOffset;
		draw.indexCount = range.indexCount;
		draw.startIndex = range.startIndex;
		draw.bindIndexBuffer = !i && (flags & CohortBindIndex);
		std::memcpy(draw.textures, set.handles, sizeof(draw.textures));

		unsigned int changes = set.aliases;
		if (!previous) changes = static_cast<unsigned int>(command.signedValue);
		else if (previous != &set)
		{
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				if (previous->handles[stage] != set.handles[stage]) changes |= 1U << stage;
		}
		previous = &set;
		record.payloadOffset = offset;
		record.integers[0] = changes;
		record.integers[1] = !i && (flags & CohortSetTopology);
		++cohort.drawsAttempted;
		const RenderResult result = executeIndexedRecord(packet, record, draw, nullptr);
		if (result != RENDER_RESULT_OK) return result;
	}
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::executeCommand(const Packet &packet, const Command &command)
{
	const GpuHandle handle = resolve(command.handle);
	const unsigned int *u = command.integers;
	const float *f = command.floats;
	if (!m_context && command.operation != OP_BEGIN)
		return RENDER_RESULT_FAILED;
	if (command.handle.isValid() && !handle.isValid() &&
		command.operation != OP_CREATE_BUFFER && command.operation != OP_CREATE_TEXTURE &&
		command.operation != OP_DESTROY) return RENDER_RESULT_INVALID_ARGUMENT;
	switch (command.operation)
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	case OP_DEFERRED_SPRITES:
		return executeDeferredSprites(packet, command);
#endif
	case OP_SORTED_COHORT:
		return executeSortedCohort(packet, command);
	case OP_INDEXED_DRAW_RECORD:
	case OP_INDEXED_INSTANCED_DRAW_RECORD:
	case OP_SHADOW_DRAW_RECORD:
	case OP_RIGID_RANGE_DRAW_RECORD:
	case OP_LIT_RIGID_RANGE_DRAW_RECORD:
	{
		const bool ranged = IsRigidRangeRecord(command.operation);
		const bool lit = command.operation == OP_LIT_RIGID_RANGE_DRAW_RECORD;
		if (ranged && (command.signedValue < 2 || command.signedValue > RENDER_RIGID_INSTANCE_MAX ||
			!m_ownerFrameActive || !m_ownerFrameOpen || packet.sequence != m_ownerSequence))
			return RENDER_RESULT_INVALID_ARGUMENT;
		const unsigned int rangeCount = static_cast<unsigned int>(command.signedValue);
		const unsigned int runCount = lit ? u[3] : 0;
		if (lit && (!runCount || runCount >= rangeCount))
			return RENDER_RESULT_INVALID_ARGUMENT;
		const bool instanced = command.operation == OP_INDEXED_INSTANCED_DRAW_RECORD;
		const bool loanedInstances = instanced && u[3] == InstancedLoanTag;
#if !defined(_WIN64) || (!defined(_M_X64) && !defined(__x86_64__)) || defined(_M_ARM64EC)
		if (loanedInstances) return RENDER_RESULT_INVALID_ARGUMENT;
#endif
		if (instanced && ((u[3] && !loanedInstances) ||
			(loanedInstances && (command.signedValue < 2 || command.signedValue > RENDER_RIGID_INSTANCE_MAX)) ||
			(!loanedInstances && command.signedValue)))
			return RENDER_RESULT_INVALID_ARGUMENT;
		static_assert(std::is_trivially_copyable<ThreadedIndexedInstancedDraw>::value &&
			std::is_trivially_copyable<ThreadedIndexedDraw>::value, "Draw packets own value snapshots");
		const bool shadow = command.operation == OP_SHADOW_DRAW_RECORD;
		const bool compact = !lit && !loanedInstances && u[3] != 0;
		const size_t prefixBytes = compact ? CompactSortedEnd :
			(instanced && !loanedInstances ? sizeof(ThreadedIndexedInstancedDraw) : sizeof(ThreadedIndexedDraw));
		const size_t recordBytes = ranged ? RigidRangeBytes(rangeCount, runCount) :
			(shadow ? sizeof(ThreadedShadowDraw) :
				loanedInstances ? sizeof(ThreadedIndexedInstancedDraw) : prefixBytes);
		const bool factored = (command.dataOffset & FactoredMesh::Tag) != 0;
		const size_t stateOffset = command.dataOffset & ~FactoredMesh::Tag;
		const bool shared = stateOffset != command.payloadOffset;
		const bool reuseInputs = u[2] != 0;
		const size_t skip = shared ? (reuseInputs ? DrawInputEnd : sizeof(LegacyLogicalState)) : 0;
		const size_t worldBytes = command.dataBytes;
		const size_t lighting = command.destinationOffset;
		// Native scalar draws may patch world and lighting independently
		// while borrowing the original input bytes. Sorted draws never patch.
		const bool meshPatch = m_options.meshPackets && command.operation == OP_INDEXED_DRAW_RECORD;
		if ((factored && (!m_meshFactor || (!shared && !meshPatch))) ||
			(compact && !reuseInputs) ||
			(lighting && (!shared || instanced || shadow || ranged || (reuseInputs && !meshPatch) ||
				lighting > command.payloadOffset || lighting < stateOffset ||
				lighting - stateOffset < skip ||
				DrawLightingBytes > command.payloadOffset - lighting)) ||
			(reuseInputs && (!shared || (worldBytes && !meshPatch) || instanced || shadow || ranged)) ||
			(worldBytes && (!shared || worldBytes != sizeof(RenderMatrix4))) ||
			command.payloadOffset > packet.bytes.size() ||
			recordBytes - skip + worldBytes > packet.bytes.size() - command.payloadOffset ||
			stateOffset > command.payloadOffset || skip > command.payloadOffset - stateOffset)
			return RENDER_RESULT_INVALID_ARGUMENT;
		// Decode into live, aligned storage. Retain both packet-local state
		// prefixes so alternating records need not copy the same bytes again.
		// Intermediate commands may change backend state, so every record still
		// executes its state setter and all of its other ordered components.
		unsigned int slot = m_ownerDrawMostRecent;
		if (m_ownerDrawStateOffsets[slot] != command.dataOffset) slot ^= 1U;
		ThreadedIndexedInstancedDraw &ownerDraw = m_ownerDraws[slot];
		const unsigned char *original = packet.bytes.data() + stateOffset;
		const bool reload = m_ownerDrawStateOffsets[slot] != command.dataOffset;
		if (factored && (!shared || reload))
		{
			// The preceding bounds checks prove a complete logical state span.
			// Expand only in owner scratch, including after sorted cache eviction.
			// The packet itself stays immutable until retirement.
			const size_t base = FactoredMesh::anchor(original);
			if (base > stateOffset || sizeof(LegacyLogicalState) > stateOffset - base)
				return RENDER_RESULT_INVALID_ARGUMENT;
			auto *state = reinterpret_cast<unsigned char *>(&ownerDraw.shared.state);
			std::memcpy(state, packet.bytes.data() + base, sizeof(LegacyLogicalState));
			FactoredMesh::copyEdits(state, original);
		}
		if (shared)
		{
			if (reload)
			{
				const size_t begin = factored ? sizeof(LegacyLogicalState) : 0;
				std::memcpy(reinterpret_cast<unsigned char *>(&ownerDraw.shared) + begin,
					original + begin, skip - begin);
				m_ownerLightingOffsets[slot] = 0;
			}
			else
			{
				if (!worldBytes && m_ownerWorldOverridden[slot])
					std::memcpy(&ownerDraw.shared.state.constants.world,
						original + DrawWorldOffset, sizeof(RenderMatrix4));
				if (reuseInputs && !m_ownerHasOriginalInputs[slot])
					std::memcpy(reinterpret_cast<unsigned char *>(&ownerDraw.shared) + sizeof(LegacyLogicalState),
						original + sizeof(LegacyLogicalState), DrawInputEnd - sizeof(LegacyLogicalState));
			}
			if (lighting != m_ownerLightingOffsets[slot])
			{
				const unsigned char *source = lighting ? packet.bytes.data() + lighting :
					original + DrawLightingOffset;
				std::memcpy(reinterpret_cast<unsigned char *>(&ownerDraw.shared.state) +
					DrawLightingOffset, source, DrawLightingBytes);
			}
			if (worldBytes)
				std::memcpy(&ownerDraw.shared.state.constants.world,
					packet.bytes.data() + command.payloadOffset, worldBytes);
		}
		m_ownerWorldOverridden[slot] = worldBytes != 0;
		m_ownerLightingOffsets[slot] = lighting;
		m_ownerHasOriginalInputs[slot] = !shared || reuseInputs;
		void *destination = instanced && !loanedInstances ?
			static_cast<void *>(&ownerDraw) : static_cast<void *>(&ownerDraw.shared);
		const size_t expanded = factored && !shared ? sizeof(LegacyLogicalState) : 0;
		std::memcpy(static_cast<unsigned char *>(destination) + skip + expanded,
			packet.bytes.data() + command.payloadOffset + worldBytes + expanded, prefixBytes - skip - expanded);
		if (compact)
			std::memcpy(ownerDraw.shared.textures + CommonTextureStages,
				EmptyTextureTail, sizeof(EmptyTextureTail));
		if (loanedInstances)
		{
			// The full logical slot was checked above. Only the active prefix
			// of its world array is initialized and may be read by the owner.
			const auto count = static_cast<unsigned int>(command.signedValue);
			const unsigned char *worlds = packet.bytes.data() + command.payloadOffset + worldBytes +
				offsetof(ThreadedIndexedInstancedDraw, worlds) - skip;
			std::memcpy(ownerDraw.worlds, worlds, count * sizeof(RenderMatrix4));
			ownerDraw.instanceCount = count;
		}
		m_ownerDrawStateOffsets[slot] = command.dataOffset;
		m_ownerDrawMostRecent = slot;
		if (instanced && !HasValidInstancedRecordShape(ownerDraw))
			return RENDER_RESULT_INVALID_ARGUMENT;
		const ThreadedIndexedDraw &draw = ownerDraw.shared;
		if (ranged)
		{
			if (!(lit ? supportsLitRigidRanges() : supportsRigidRanges())) return RENDER_RESULT_UNSUPPORTED;
			const unsigned char *suffix = packet.bytes.data() + command.payloadOffset +
				worldBytes + (sizeof(ThreadedIndexedDraw) - skip);
			std::memcpy(ownerDraw.worlds, suffix, rangeCount * sizeof(RenderMatrix4));
			std::memcpy(m_ownerRigidRanges, suffix + rangeCount * sizeof(RenderMatrix4),
				rangeCount * sizeof(RenderRigidRange));
			if (lit)
			{
				std::memcpy(m_ownerRigidLights.get(), suffix + rangeCount * RigidRangeStride,
					runCount * sizeof(RenderRigidLightRun));
				if (!ValidRigidLightRuns(m_ownerRigidLights.get(), runCount, rangeCount))
					return RENDER_RESULT_INVALID_ARGUMENT;
			}

			// Preflight the *entire* batch before changing any backend state.
			// A DISCARD can leave just the first range initialized.
			const OwnerResource *vertices = ownerResource(draw.vertexBuffer);
			const OwnerResource *indices = ownerResource(draw.indexBuffer);
			if (!vertices || !indices || vertices->texture || indices->texture ||
				!vertices->backend.isValid() || !indices->backend.isValid() ||
				!ValidRigidRanges(draw, ownerDraw.worlds, m_ownerRigidRanges, rangeCount,
					vertices->byteCount, indices->byteCount,
					&vertices->initializedBytes, &indices->initializedBytes))
			{
				m_ownerResourceFailure = true;
				return RENDER_RESULT_FAILED;
			}
		}
		const RenderResult result = executeIndexedRecord(packet, command, draw, instanced ? &ownerDraw : 0);
		if (result != RENDER_RESULT_OK) return result;
		if (ranged)
		{
			writeTarget(m_ownerColorTarget, false);
			writeTarget(m_ownerDepthTarget, false);
			if (lit)
				return m_context->drawLitRigidRanges(ownerDraw.worlds, m_ownerRigidRanges, rangeCount,
					m_ownerRigidLights.get(), runCount);
			return m_context->drawRigidRanges(ownerDraw.worlds, m_ownerRigidRanges, rangeCount);
		}
		if (shadow)
		{
			// The state prefix can be shared or world-overridden. Read only the
			// independent, possibly unaligned suffix of this record.
			const unsigned char *suffix = packet.bytes.data() + command.payloadOffset +
				worldBytes + sizeof(ThreadedIndexedDraw) - skip;
			unsigned int count;
			std::memcpy(&count, suffix + (offsetof(ThreadedShadowDraw, count) -
				sizeof(ThreadedIndexedDraw)), sizeof(count));
			if (count < 2 || count > RENDER_SHADOW_VOLUME_MAX) return RENDER_RESULT_INVALID_ARGUMENT;
			RenderShadowVolume *const volumes = m_ownerShadowVolumes;
			std::memcpy(volumes, suffix + (offsetof(ThreadedShadowDraw, volumes) -
				sizeof(ThreadedIndexedDraw)), count * sizeof(volumes[0]));
			OwnerResource *indices = ownerResource(m_ownerIndexBuffer);
			OwnerResource *vertices = ownerResource(m_ownerVertexBuffer);
			for (unsigned int i = 0; i < count; ++i)
			{
				const RenderShadowVolume &v = volumes[i];
				if (!vertices || !indices || !v.vertexCount || !v.indexCount ||
					v.vertexStart >= 16384U || v.vertexCount > 16384U - v.vertexStart ||
					v.indexStart >= 49152U || v.indexCount > 49152U - v.indexStart ||
					!IsInitializedRange(vertices->initializedBytes, v.vertexStart * 12U, v.vertexCount * 12U) ||
					!IsInitializedRange(indices->initializedBytes, v.indexStart * 2U, v.indexCount * 2U))
				{
					m_ownerResourceFailure = true;
					return RENDER_RESULT_FAILED;
				}
			}
			writeTarget(m_ownerColorTarget, false);
			writeTarget(m_ownerDepthTarget, false);
			return m_context->drawShadowBatch(volumes, count);
		}
		return result;
	}
	case OP_BEGIN:
		m_ownerFrameResult = m_outsideFailure; m_outsideFailure = RENDER_RESULT_OK;
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, packet.failure);
		if (m_ownerDeviceRemoved) m_ownerFrameResult = RENDER_RESULT_DEVICE_REMOVED;
		m_ownerOutcome = RenderFrameOutcome();
		m_ownerOutcome.recordCommandFailure(m_ownerFrameResult);
		m_ownerFrameActive = true;
		m_ownerResourceFailure = m_outsideResourceFailure; m_outsideResourceFailure = false;
		m_ownerSequence = packet.sequence;
		m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
		m_ownerVertexBuffer = m_ownerIndexBuffer = GpuHandle();
		m_ownerVertexStride = m_ownerVertexOffset = 0;
		m_ownerIndexSize = m_ownerIndexOffset = 0;
		{
			const RenderResult result = m_ownerDeviceRemoved ? RENDER_RESULT_DEVICE_REMOVED :
				(m_context ? m_context->beginFrame() : RENDER_RESULT_FAILED);
			m_ownerFrameOpen = result == RENDER_RESULT_OK;
			return result;
		}
	case OP_CREATE_BUFFER:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		if (slot.backend.isValid()) return RENDER_RESULT_FAILED;
		slot.generation = command.handle.generation(); slot.backend = GpuHandle();
		slot.texture = false; slot.contentValid = false;
		slot.recoverySourceValid = false; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
		slot.initializedBytes.clear();
		const BufferDescriptor descriptor = read<BufferDescriptor>(packet, command.payloadOffset);
		slot.byteCount = descriptor.byteCount;
		const RenderResult result = m_backend->createBuffer(descriptor,
			command.dataBytes ? packet.bytes.data() + command.dataOffset : 0,
			command.dataBytes, &slot.backend);
		if (result == RENDER_RESULT_OK && slot.backend.isValid() &&
			command.dataBytes == descriptor.byteCount)
		{
			slot.initializedBytes.emplace_back(0, descriptor.byteCount);
		}
		slot.contentValid = result == RENDER_RESULT_OK && slot.backend.isValid() &&
			IsInitializedRange(slot.initializedBytes, 0, slot.byteCount);
		// Only immutable buffers have an explicit recreatable creation source.
		// Mutable buffers retain no persistent byte shadow and must republish.
		slot.recoverySourceValid = descriptor.usage == RENDER_USAGE_IMMUTABLE &&
			slot.contentValid;
		return result == RENDER_RESULT_OK && !slot.backend.isValid() ? RENDER_RESULT_FAILED : result;
	}
	case OP_CREATE_TEXTURE: case OP_REFRESH_TEXTURE:
	{
		// Texture2D/cube descriptors admit at most 32 mips x 6 faces. No per-
		// upload owner allocation (and hence no game allocator lock) is needed.
		TextureSubresourceData data[32 * 6];
		for (unsigned int i = 0; i < u[0]; ++i)
		{
			const TextureSpan span = read<TextureSpan>(packet, command.dataOffset + i * sizeof(TextureSpan));
			data[i].data = packet.bytes.data() + span.offset;
			data[i].rowPitch = span.rowPitch; data[i].slicePitch = span.slicePitch;
		}
		const TextureDescriptor descriptor = read<TextureDescriptor>(packet, command.payloadOffset);
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		slot.initializedBytes.clear();
		if (command.operation == OP_REFRESH_TEXTURE)
		{
			slot.contentValid = false;
			const RenderResult result = m_backend->refreshTexture(handle, descriptor, data, u[0]);
			if (result == RENDER_RESULT_OK)
			{
				slot.contentValid = true; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
			}
			return result;
		}
		if (slot.backend.isValid()) return RENDER_RESULT_FAILED;
		slot.generation = command.handle.generation(); slot.backend = GpuHandle();
		slot.texture = true; slot.contentValid = false;
		slot.recoverySourceValid = false; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
		const RenderResult result = m_backend->createTexture(descriptor, u[0] ? data : 0, u[0], &slot.backend);
		slot.contentValid = result == RENDER_RESULT_OK && slot.backend.isValid();
		return result == RENDER_RESULT_OK && !slot.contentValid ? RENDER_RESULT_FAILED : result;
	}
	case OP_DESTROY:
		if (handle.isValid() && !m_backend->destroyResource(handle)) return RENDER_RESULT_FAILED;
		if (command.handle == m_ownerColorTarget || command.handle == m_ownerDepthTarget)
			m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
		if (m_ownerResources[command.handle.index()].generation == command.handle.generation())
		{
			m_ownerResources[command.handle.index()] = OwnerResource();
		}
		if (command.handle == m_ownerVertexBuffer)
		{
			m_ownerVertexBuffer = GpuHandle();
			m_ownerVertexStride = m_ownerVertexOffset = 0;
		}
		if (command.handle == m_ownerIndexBuffer)
		{
			m_ownerIndexBuffer = GpuHandle();
			m_ownerIndexSize = m_ownerIndexOffset = 0;
		}
		return RENDER_RESULT_OK;
	case OP_UPDATE_BUFFER:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		const RenderBufferUpdateMode mode = static_cast<RenderBufferUpdateMode>(u[0]);
		InitializedRangeUpdate update;
		try
		{
			update = PrepareInitializedRangeUpdate(slot.initializedBytes,
				command.destinationOffset, command.dataBytes,
				mode == RENDER_BUFFER_UPDATE_DISCARD);
		}
		catch (...)
		{
			slot.initializedBytes.clear();
			slot.contentValid = false;
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		const void *source;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (u[2])
		{
			// Resource updates remain mandatory after begin/draw failures
			// and cancellation. Draw suppression belongs to the next command.
			if (!prepareDeferredIndices(packet, command))
			{
				slot.initializedBytes.clear();
				slot.contentValid = false;
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			source = m_ownerDeferred->indices;
		}
		else
#endif
#if defined(_WIN64)
		if (u[1])
			source = packet.uploadFor(command)->Data() + command.destinationOffset;
		else
#endif
			source = packet.bytes.data() + command.payloadOffset;
		const RenderResult result = m_backend->updateBufferResource(handle, source,
			command.dataBytes, command.destinationOffset, mode);
		if (result == RENDER_RESULT_OK)
		{
			ApplyInitializedRangeUpdate(slot.initializedBytes, update);
			slot.contentValid = IsInitializedRange(slot.initializedBytes, 0,
				slot.byteCount);
			slot.writtenSequence = m_ownerFrameActive ? m_ownerSequence : 0;
		}
		else
		{
			slot.initializedBytes.clear();
			slot.contentValid = false;
		}
		return result;
	}
	case OP_CLEAR:
	{
		if (u[0] & RENDER_CLEAR_COLOR) writeTarget(m_ownerColorTarget, false);
		if (u[0] & (RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL)) writeTarget(m_ownerDepthTarget, false);
		const RenderResult result = m_context->clearTargets(u[0], RenderFloat4(f[0], f[1], f[2], f[3]), f[4], u[1]);
		if (u[0] & RENDER_CLEAR_COLOR) writeTarget(m_ownerColorTarget, result == RENDER_RESULT_OK);
		if (u[0] & (RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL))
			writeTarget(m_ownerDepthTarget, result == RENDER_RESULT_OK && (u[0] & RENDER_CLEAR_DEPTH));
		return result;
	}
	case OP_TARGETS:
	{
		RenderTargetBinding binding = read<RenderTargetBinding>(packet, command.payloadOffset);
		const GpuHandle color = binding.hasColor ? binding.color.resource : GpuHandle();
		const GpuHandle depth = binding.hasDepth ? binding.depth.resource : GpuHandle();
		if (binding.hasColor && !binding.useBackBufferColor)
		{
			binding.color.resource = resolve(binding.color.resource);
			if (!binding.color.resource.isValid()) return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.hasDepth && !binding.useBackBufferDepth)
		{
			binding.depth.resource = resolve(binding.depth.resource);
			if (!binding.depth.resource.isValid()) return RENDER_RESULT_INVALID_ARGUMENT;
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (m_ownerDeferred) ++m_ownerDeferred->targetCalls;
#endif
		const RenderResult result = m_context->setRenderTargets(binding);
		if (result == RENDER_RESULT_OK)
		{
			m_ownerColorTarget = color; m_ownerDepthTarget = depth;
			// The native backend discards CPU recovery shadows as soon as a
			// texture is bound for output, even if no draw follows that binding.
			if (OwnerResource *slot = ownerResource(color)) slot->gpuAuthoritative = true;
			if (OwnerResource *slot = ownerResource(depth)) slot->gpuAuthoritative = true;
		}
		return result;
	}
	case OP_VIEWPORT:
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (m_ownerDeferred) ++m_ownerDeferred->viewportCalls;
#endif
		return m_context->setViewport(f[0], f[1], f[2], f[3], f[4], f[5]);
	case OP_LEGACY_STATE: return m_context->setLegacyState(read<LegacyLogicalState>(packet, command.payloadOffset),
		static_cast<LegacyVertexFormat>(u[0]), u[1]);
	case OP_LEGACY_LAYOUT:
	{
#if defined(_WIN64)
		if (command.dataBytes)
		{
			if (!m_options.shadowPacket || !m_options.shadowLayout ||
				!m_ownerFrameActive || !m_ownerFrameOpen || packet.sequence != m_ownerSequence ||
				command.payloadOffset > packet.bytes.size() ||
				sizeof(LayoutState) > packet.bytes.size() - command.payloadOffset)
				return RENDER_RESULT_INVALID_ARGUMENT;
			const unsigned char *payload = packet.bytes.data() + command.payloadOffset;
			// Only these commands use this scratch. Interleaved ordinary layouts
			// cannot replace it. Every patch overwrites both variable fields.
			if (command.dataBytes == sizeof(LayoutState))
			{
				std::memcpy(&m_ownerShadowLayout, payload, sizeof(LayoutState));
				m_ownerShadowAnchor = command.payloadOffset;
			}
			else
			{
				if (command.dataBytes != ShadowLayoutPatchBytes || command.dataOffset != m_ownerShadowAnchor ||
					command.dataOffset > command.payloadOffset ||
					sizeof(LayoutState) > command.payloadOffset - command.dataOffset)
					return RENDER_RESULT_INVALID_ARGUMENT;
				std::memcpy(&m_ownerShadowLayout.state.constants.world, payload, sizeof(RenderMatrix4));
				std::memcpy(&m_ownerShadowLayout.layout, payload + sizeof(RenderMatrix4), sizeof(LegacyVertexLayout));
			}
			if (m_ownerShadowLayout.layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT ||
				m_ownerShadowLayout.state.texturePresenceMask != u[0])
				return RENDER_RESULT_INVALID_ARGUMENT;
			return m_context->setLegacyStateForLayout(m_ownerShadowLayout.state, m_ownerShadowLayout.layout, u[0]);
		}
#endif
		const LayoutState state = read<LayoutState>(packet, command.payloadOffset);
		return m_context->setLegacyStateForLayout(state.state, state.layout, u[0]);
	}
	case OP_VERTEX_BUFFER:
		return bindOwnerResource<OP_VERTEX_BUFFER>(command.handle, handle, u[0], u[1]);
	case OP_INDEX_BUFFER:
		return bindOwnerResource<OP_INDEX_BUFFER>(command.handle, handle, u[0], u[1]);
	case OP_TEXTURE:
		return bindOwnerResource<OP_TEXTURE>(command.handle, handle, u[0]);
	case OP_TOPOLOGY: return m_context->setPrimitiveTopology(static_cast<RenderPrimitiveTopology>(u[0]));
	case OP_DRAW:
	{
		OwnerResource *vertex = ownerResource(m_ownerVertexBuffer);
		if (m_ownerVertexBuffer.isValid() &&
			(!vertex || !InitializedDrawRange(vertex->initializedBytes,
				m_ownerVertexOffset, m_ownerVertexStride, u[1], u[0])))
		{
			m_ownerResourceFailure = true;
			return RENDER_RESULT_FAILED;
		}
		writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
		return m_context->draw(u[0], u[1]);
	}
#if defined(_WIN64)
	case OP_IMMUTABLE_SHADOW_BATCH:
	{
		const unsigned int count = u[0];
		if (!count || count > ImmutableShadowGeometry::MaxDraws ||
			command.payloadOffset > packet.bytes.size() ||
			count * sizeof(ImmutableShadowDraw) > packet.bytes.size() - command.payloadOffset)
			return RENDER_RESULT_INVALID_ARGUMENT;
		std::memcpy(m_ownerImmutableShadows, packet.bytes.data() + command.payloadOffset,
			count * sizeof(ImmutableShadowDraw));
		return m_context->drawImmutableShadowBatch(m_ownerImmutableShadows, count);
	}
#endif
	case OP_DRAW_INDEXED:
	case OP_DRAW_INDEXED_INSTANCED:
		return issueOwnerIndexed(packet, command.payloadOffset, u[0], u[1], command.signedValue,
			command.operation == OP_DRAW_INDEXED_INSTANCED);
	case OP_COPY_COLOR:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		slot.contentValid = false; slot.recoverySourceValid = false;
		slot.gpuAuthoritative = true; slot.writtenSequence = m_ownerSequence;
		const OwnerResource *source = ownerResource(m_ownerColorTarget);
		if (source && !source->contentValid) return RENDER_RESULT_FAILED;
		const RenderResult result = m_backend->copyActiveColorTargetToTexture(handle);
		if (result == RENDER_RESULT_OK) slot.contentValid = true;
		return result;
	}
	}
	return RENDER_RESULT_UNSUPPORTED;
}

RenderResult ThreadedRenderDevice::refreshDrawCapabilities()
{
	// Only the backend owner calls this, after initialization or replacement.
	// Clear first so an exception cannot retain the old device's capability.
	clearDrawCapabilities();
	bool supported = false, ranges = false, shadows = false, immutable = false;
	const RenderResult result = BackendCall([&] {
		supported = m_backend->supportsRigidInstancing();
		ranges = m_backend->supportsRigidRanges();
		// Optional aligned decode storage belongs to this backend generation.
		// If it cannot be allocated the producer can still use ordinary draws.
		if (m_backend->supportsLitRigidRanges())
			m_ownerRigidLights.reset(new (std::nothrow) RenderRigidLightRun[RENDER_RIGID_INSTANCE_MAX - 1]);
		shadows = m_backend->supportsShadowBatch();
#if defined(_WIN64)
		immutable = m_backend->supportsImmutableShadowBatch();
#endif
		return RENDER_RESULT_OK;
	});
	if (result == RENDER_RESULT_OK)
	{
		m_supportsRigidInstancing.store(supported, std::memory_order_release);
		m_supportsRigidRanges.store(ranges, std::memory_order_release);
		m_supportsLitRigidRanges.store(m_ownerRigidLights != nullptr, std::memory_order_release);
		m_supportsShadowBatch.store(shadows, std::memory_order_release);
		m_supportsImmutableShadowBatch.store(immutable, std::memory_order_release);
	}
	return result;
}

void ThreadedRenderDevice::publishMetadata(RenderResult result, bool refreshInfo)
{
	RenderBackBufferInfo info;
	RenderTextureFilterCapabilities textureFilterCapabilities;
	bool operational = false;
	if (result == RENDER_RESULT_DEVICE_REMOVED)
	{
		m_ownerDeviceRemoved = true;
		clearDrawCapabilities();
	}
	try { operational = m_backend && m_backend->isOperational() && !m_ownerDeviceRemoved; }
	catch (...) {}
	const RenderResult infoResult = operational && refreshInfo ?
		BackendCall([&] { return m_backend->getBackBufferInfo(&info); }) : RENDER_RESULT_FAILED;
	if (infoResult == RENDER_RESULT_DEVICE_REMOVED) { m_ownerDeviceRemoved = true; operational = false; }
	const RenderResult textureFilterCapabilitiesResult = operational && refreshInfo ?
		BackendCall([&] { return m_backend->getTextureFilterCapabilities(
			&textureFilterCapabilities); }) : RENDER_RESULT_FAILED;
	if (textureFilterCapabilitiesResult == RENDER_RESULT_DEVICE_REMOVED)
	{
		m_ownerDeviceRemoved = true;
		operational = false;
	}
	if (m_ownerDeviceRemoved)
		clearDrawCapabilities();
	std::lock_guard<std::mutex> lock(m_mutex);
	m_operational.store(operational, std::memory_order_release);
	if (refreshInfo || !operational)
	{
		m_infoResult = infoResult;
		if (infoResult == RENDER_RESULT_OK) m_info = info;
		m_textureFilterCapabilitiesResult = textureFilterCapabilitiesResult;
		if (textureFilterCapabilitiesResult == RENDER_RESULT_OK)
			m_textureFilterCapabilities = textureFilterCapabilities;
	}
}

#ifdef RTS_HAS_PRESENT_CADENCE
// A wait is optional owner idle time. Never queue behind a producer lock,
// hold it during DXGI, pump messages here or wait for a tick to start.
cadence::WaitResult ThreadedRenderDevice::waitForPresent(void *device, uint64_t token,
	uint64_t deadline, uint64_t frequency, cadence::Mode requested)
{
	using namespace cadence;
	auto &owner = *static_cast<ThreadedRenderDevice *>(device);
	try
	{
		std::unique_lock<std::mutex> lock(owner.m_mutex, std::try_to_lock);
		const auto busy = [&] {
			return owner.m_stopping || owner.m_waiting || !owner.m_operational.load(std::memory_order_acquire) ||
				owner.m_queueCount || owner.m_pending != 1 || owner.m_completionCount || owner.m_reservedCompletions != 1 ||
				owner.m_free.size() + 1 != owner.m_packets.size();
		};
		if (!lock.owns_lock() || owner.m_options.serial || busy()) return Pressure;
		if (!token || Tick().load(std::memory_order_acquire) != token) return Expired;
		LARGE_INTEGER sample;
		if (frequency < 1000000 || frequency > 10000000000ull || !QueryPerformanceCounter(&sample) || sample.QuadPart <= 0)
			return Expired;
		const auto now = static_cast<uint64_t>(sample.QuadPart);
		if (deadline <= now || deadline - now > frequency / 500) return Expired;
		if (deadline - now < frequency / 1000) return Expired;
		if (!CanHold(requested) || owner.m_cadence != requested) return Diagnostic;
		const auto budget = PlanHold(requested, deadline - now, frequency);
		if (!budget.timer) return Expired;
		return owner.m_presentTimer.hold(lock, token, budget, deadline, frequency);
	}
	catch (...) { return Interrupted; }
}
#endif

void ThreadedRenderDevice::execute(Packet &packet)
{
#if defined(_WIN64)
	m_ownerShadowAnchor = NoDrawState;
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (m_ownerDeferred) m_ownerDeferred->drawOffset = NoDrawState;
#endif
	m_ownerDrawStateOffsets[0] = m_ownerDrawStateOffsets[1] = NoDrawState;
	m_ownerDrawMostRecent = 0;
	RenderResult packetResult = packet.failure;
	RenderResult resourceCommandResult = m_pendingResourceFailure;
	if (m_ownerFrameActive)
	{
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, packet.failure);
		m_ownerOutcome.recordCommandFailure(packet.failure);
	}
	for (const Command &command : packet.commands)
	{
		// Resource lifetime/update operations survive failed frames. State, draws,
		// and GPU copies do not: continuing them could publish corrupt pixels.
		const bool mandatory = command.operation <= OP_UPDATE_BUFFER;
		if (!mandatory && m_ownerFrameResult != RENDER_RESULT_OK)
		{
			if (command.operation == OP_COPY_COLOR)
			{
				resourceCommandResult = FirstFailure(resourceCommandResult,
					m_ownerFrameResult);
				OwnerResource *slot = ownerResource(command.handle);
				if (slot) { slot->contentValid = false; slot->writtenSequence = m_ownerSequence; }
				m_ownerResourceFailure = true;
			}
			continue;
		}
		RenderResult result = RENDER_RESULT_FAILED;
		try { result = executeCommand(packet, command); }
		catch (const std::bad_alloc &) { result = RENDER_RESULT_OUT_OF_MEMORY; }
		catch (...) { result = RENDER_RESULT_FAILED; }
		if (result != RENDER_RESULT_OK)
			traceOwnerFailure(packet, result, OwnerOperationName(command.operation), command.operation, &command);
		packetResult = FirstFailure(packetResult, result);
		if ((command.operation >= OP_CREATE_BUFFER &&
			command.operation <= OP_UPDATE_BUFFER) ||
			command.operation == OP_COPY_COLOR)
			resourceCommandResult = FirstFailure(resourceCommandResult, result);
		if (m_ownerFrameActive)
		{
			m_ownerFrameResult = FirstFailure(m_ownerFrameResult, result);
			m_ownerOutcome.recordCommandFailure(result);
		}
		else m_outsideFailure = FirstFailure(m_outsideFailure, result);
		if (result != RENDER_RESULT_OK && (command.handle.isValid() || command.operation == OP_TARGETS))
		{
			if (m_ownerFrameActive) m_ownerResourceFailure = true;
			else m_outsideResourceFailure = true;
		}
	}
	// A facade-only failure is ordered after the accepted commands, unlike
	// cancellation. Preserve backend failures and invalidate partial GPU
	// results even if an earlier packet already executed the whole pass.
	const bool rejectedOutputOnly = packet.closingFailure != RENDER_RESULT_OK &&
		m_ownerFrameResult == RENDER_RESULT_OK && !m_ownerResourceFailure &&
		m_ownerOutcome.result() == RENDER_RESULT_OK;
	if (packet.closingFailure != RENDER_RESULT_OK)
	{
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, packet.closingFailure);
		m_ownerOutcome.recordCommandFailure(packet.closingFailure);
	}
	if (packet.closeFrame && m_ownerFrameOpen)
	{
		const RenderResult result = BackendCall([&] { return m_context->endFrame(); });
		if (result != RENDER_RESULT_OK)
			traceOwnerFailure(packet, result, "end-frame", OP_BEGIN, 0);
		m_ownerFrameOpen = false;
		m_ownerOutcome.recordEndFrame(result);
		m_ownerOutcome.markFrameEnded();
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, result);
		packetResult = FirstFailure(packetResult, result);
	}
	// Neither capacity splits nor early handoffs end the batch observed by
	// a resource fence. Explicit controls and frame submission end it.
	m_pendingResourceFailure = packet.control == CONTROL_NONE && !packet.finalFrame ?
		resourceCommandResult : RENDER_RESULT_OK;
	RenderResult frameResult = m_ownerFrameActive ? m_ownerFrameResult : packetResult;
	if (packet.control != CONTROL_NONE)
	{
		RenderResult result = RENDER_RESULT_OK;
		switch (packet.control)
		{
		case CONTROL_CAPTURE:
			result = frameResult != RENDER_RESULT_OK ? frameResult : BackendCall([&] { return m_backend->captureBackBuffer(
				packet.reply->pixels.data(), packet.reply->pixels.size(), packet.reply->rowPitch, &packet.reply->format); });
			if (packet.sequence) m_ownerOutcome.recordCapture(result);
			if (result == RENDER_RESULT_DEVICE_REMOVED)
			{
				m_ownerDeviceRemoved = true;
				m_ownerFrameResult = frameResult = RENDER_RESULT_DEVICE_REMOVED;
			}
			break;
		case CONTROL_RESIZE:
			result = BackendCall([&] { return m_backend->resizeWithRecovery(
				packet.reply->width, packet.reply->height,
				&packet.reply->recovered); });
			if (result == RENDER_RESULT_OK && packet.reply->width && packet.reply->height)
			{
				m_ownerDeviceRemoved = false;
				if (packet.reply->recovered)
				{
					for (OwnerResource &slot : m_ownerResources)
					{
						if (!slot.texture)
						{
							slot.contentValid = slot.recoverySourceValid &&
								IsInitializedRange(slot.initializedBytes, 0,
									slot.byteCount);
							if (!slot.contentValid)
								slot.initializedBytes.clear();
						}
						else if (slot.gpuAuthoritative)
							slot.contentValid = false;
					}
				}
			}
			m_context = m_backend->immediateContext();
			// A failed swap-chain resize can leave the previous targets live.
			// Keep fast paths disabled until a real resize succeeds, then
			// requery once even if that retry kept the same device.
			if (result == RENDER_RESULT_OK && (packet.reply->recovered ||
				(m_retryResizeCapabilities && packet.reply->width && packet.reply->height)))
				result = m_context ? refreshDrawCapabilities() : RENDER_RESULT_FAILED;
			if (result != RENDER_RESULT_OK)
			{
				clearDrawCapabilities();
				m_retryResizeCapabilities = !packet.reply->recovered && m_context &&
					!m_ownerDeviceRemoved && result != RENDER_RESULT_DEVICE_REMOVED;
			}
			break;
		case CONTROL_RECOVER:
			result = BackendCall([&] { return m_backend->recoverDevice(); });
			m_context = m_backend->immediateContext();
			if (result == RENDER_RESULT_OK && !m_context) result = RENDER_RESULT_FAILED;
			if (result == RENDER_RESULT_OK) result = refreshDrawCapabilities();
			else clearDrawCapabilities();
			if (result == RENDER_RESULT_OK)
			{
				m_ownerDeviceRemoved = false;
				for (OwnerResource &slot : m_ownerResources)
				{
					if (!slot.texture)
					{
						slot.contentValid = slot.recoverySourceValid &&
							IsInitializedRange(slot.initializedBytes, 0,
								slot.byteCount);
						if (!slot.contentValid)
						{
							slot.initializedBytes.clear();
						}
					}
					else if (slot.gpuAuthoritative)
					{
						slot.contentValid = false;
					}
				}
				m_drainFailure = m_outsideFailure = m_ownerFrameResult = RENDER_RESULT_OK;
				m_outsideResourceFailure = false;
				m_ownerResourceFailure = false;
				frameResult = packetResult = RENDER_RESULT_OK;
			}
			break;
		case CONTROL_DEBUG_COUNT: result = BackendCall([&] { return m_backend->getDebugValidationErrorCount(&packet.reply->count); }); break;
		case CONTROL_REPORT: result = BackendCall([&] { return m_backend->reportDebugLiveObjects(); }); break;
		case CONTROL_SET_SWAP_INTERVAL:
			result = BackendCall([&] { return m_backend->setSwapInterval(packet.reply->interval); });
			break;
		case CONTROL_GET_SWAP_INTERVAL:
			result = BackendCall([&] { return m_backend->getSwapInterval(&packet.reply->interval); });
			break;
		case CONTROL_SET_GAMMA:
			result = BackendCall([&] { return m_backend->setGamma(
				packet.reply->gamma, packet.reply->brightness,
				packet.reply->contrast, packet.reply->calibrate,
				packet.reply->useLimit); });
			break;
		case CONTROL_GET_GAMMA:
			result = BackendCall([&] { return m_backend->getGamma(
				&packet.reply->gamma, &packet.reply->brightness,
				&packet.reply->contrast, &packet.reply->calibrate,
				&packet.reply->useLimit); });
			break;
		case CONTROL_CONFIGURE_RESOURCE_FAULT:
			result = BackendCall([&] { return m_backend->configureResourceFaultInjection(
				packet.reply->faultPoint, packet.reply->faultFailOnInvocation,
				packet.reply->faultResult); });
			break;
		case CONTROL_GET_RESOURCE_STATISTICS:
			result = BackendCall([&] { return m_backend->getDebugResourceStatistics(
				&packet.reply->statistics); });
			break;
		case CONTROL_ROLLBACK_RESOURCE:
		{
			const GpuHandle logical = packet.reply->handle;
			if (!logical.isValid() || logical.index() >= m_ownerResources.size())
			{
				result = RENDER_RESULT_INVALID_ARGUMENT;
				break;
			}
			OwnerResource &slot = m_ownerResources[logical.index()];
			if (slot.generation != logical.generation())
			{
				result = RENDER_RESULT_INVALID_ARGUMENT;
				break;
			}
			if (slot.backend.isValid() && !m_backend->destroyResource(slot.backend))
			{
				result = RENDER_RESULT_FAILED;
				break;
			}
			slot = OwnerResource();
			if (logical == m_ownerColorTarget || logical == m_ownerDepthTarget)
				m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
			if (logical == m_ownerVertexBuffer)
			{
				m_ownerVertexBuffer = GpuHandle();
				m_ownerVertexStride = m_ownerVertexOffset = 0;
			}
			if (logical == m_ownerIndexBuffer)
			{
				m_ownerIndexBuffer = GpuHandle();
				m_ownerIndexSize = m_ownerIndexOffset = 0;
			}
			result = RENDER_RESULT_OK;
			break;
		}
		case CONTROL_FENCE:
			// Resource-only packets have no frame-completion record. Keep their
			// failure observable across fences until Begin inherits it or recovery
			// repairs the device; otherwise a second lifecycle fence hides removal.
			result = FirstFailure(m_drainFailure, FirstFailure(frameResult, m_outsideFailure));
			m_drainFailure = RENDER_RESULT_OK;
			break;
		case CONTROL_RESOURCE_FENCE:
			// Report this batch's resource commands independently of the
			// aggregate frame and drain results.
			result = resourceCommandResult;
			break;
		default: break;
		}
		// Capture/debug failures are not failed rendering commands. Preserve the
		// established caller-owned retry policy, while publishing the sync error.
		packet.reply->result = result;
		if (packet.control == CONTROL_RESIZE || packet.control == CONTROL_RECOVER)
			frameResult = FirstFailure(frameResult, result);
	}
	bool presented = false;
	if (packet.finalFrame && packet.present && frameResult == RENDER_RESULT_OK)
	{
#ifdef RTS_HAS_PRESENT_CADENCE
		if (m_cadence != cadence::Off)
		{
			cadence::Owner scope(packet.cadenceToken, packet.sequence, this, &waitForPresent);
			frameResult = BackendCall([&] { return m_backend->present(); });
		}
		else
#endif
		frameResult = BackendCall([&] { return m_backend->present(); });
		if (frameResult != RENDER_RESULT_OK)
			traceOwnerFailure(packet, frameResult, "present", OP_BEGIN, 0);
		m_ownerOutcome.recordPresentation(frameResult);
		presented = frameResult == RENDER_RESULT_OK;
		if (presented) m_ownerOutcome.markPresented();
	}
	if (packet.finalFrame) frameResult = FirstFailure(frameResult, m_ownerOutcome.result());
	if (packet.finalFrame && frameResult != RENDER_RESULT_OK)
	{
		// Later CPU frames may already be queued with these handles. Invalidate
		// the failed producer's GPU results before executing any dependent frame,
		// independently of when the game owner polls completion/cache revisions.
		// A successful CPU upload is already fenced owner state and survives an
		// unrelated draw/end/present failure in the same frame.
		for (OwnerResource &slot : m_ownerResources)
		{
			if (slot.gpuAuthoritative &&
				slot.writtenSequence == packet.sequence)
			{
				slot.contentValid = false;
				slot.initializedBytes.clear();
				m_ownerResourceFailure = true;
			}
		}
	}
	if (packet.control != CONTROL_FENCE)
		m_drainFailure = FirstFailure(m_drainFailure, frameResult);
	publishMetadata(frameResult, packet.control == CONTROL_RESIZE || packet.control == CONTROL_RECOVER);
	std::lock_guard<std::mutex> lock(m_mutex);
	if (packet.finalFrame)
	{
		if (m_ownerSorted)
		{
			m_metrics.sortedCohorts = m_ownerSorted->commandsAttempted;
			m_metrics.sortedCohortDraws = m_ownerSorted->drawsAttempted;
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (m_ownerDeferred)
		{
			m_metrics.deferredSpriteUploads = m_ownerDeferred->uploads;
			m_metrics.deferredSpriteTriangles = m_ownerDeferred->trianglesAttempted;
			m_metrics.deferredSpriteDraws = m_ownerDeferred->drawsAttempted;
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
			m_metrics.deferredSpritePackOrdinary = m_ownerDeferred->packCounters.ordinary;
			m_metrics.deferredSpritePackIdentical = m_ownerDeferred->packCounters.identical;
			m_metrics.deferredSpritePackBlend = m_ownerDeferred->packCounters.blend;
			m_metrics.deferredSpriteDirectRuns = m_ownerDeferred->directRuns;
#endif
			m_metrics.spriteTargetCalls = m_ownerDeferred->targetCalls;
			m_metrics.spriteViewportCalls = m_ownerDeferred->viewportCalls;
		}
#endif
		m_ownerOutcome.markSubmitted();
		m_ownerOutcome.setOperational(m_operational.load(std::memory_order_acquire));
		ThreadedRenderFrameCompletion &completion = m_completions[
			(m_completionRead + m_completionCount) % COMPLETION_CAPACITY];
		completion.sequence = packet.sequence; completion.result = frameResult;
		completion.displayRejection = packet.displayRejection;
		completion.outcome = m_ownerOutcome;
		completion.resourceFailure = m_ownerResourceFailure;
		completion.presented = presented;
		completion.operational = m_operational.load(std::memory_order_acquire);
		completion.rejectedOutputOnly = rejectedOutputOnly && completion.operational &&
			!m_ownerOutcome.hasLifecycleFailure() && !m_ownerOutcome.hasDeviceRemoval();
		++m_completionCount; --m_reservedCompletions;
		m_completedSequence = packet.sequence; m_completedResult = frameResult;
		++m_metrics.completedFrames;
		if (frameResult != RENDER_RESULT_OK || packet.displayRejection != RENDER_RESULT_OK)
			++m_metrics.failedFrames;
		m_ownerFrameActive = false;
		// Publish readiness only after the complete record and authoritative state.
		m_completionReadyCount.store(static_cast<unsigned int>(m_completionCount),
			std::memory_order_seq_cst);
	}
	if (packet.reply)
	{
		if (packet.control == CONTROL_NONE) packet.reply->result = frameResult;
		packet.reply->done = true;
	}
}

void ThreadedRenderDevice::run(RenderDeviceParameters parameters)
{
	m_trace.bindOwner();
	RenderResult initial = RENDER_RESULT_FAILED;
#if defined(_WIN64)
	const bool registered = m_options.serial ?
		rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_RENDER) :
		rts::JobSystem::instance().registerParallelRenderThread();
#else
	const bool registered = rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_RENDER);
#endif
	try
	{
		m_backend = registered ? m_factory(m_factoryContext) : 0;
		initial = m_backend ? (m_backend->backend() == RENDER_BACKEND_D3D11 ?
			m_backend->initialize(parameters) : RENDER_RESULT_UNSUPPORTED) :
			(registered ? RENDER_RESULT_OUT_OF_MEMORY : RENDER_RESULT_FAILED);
		if (initial == RENDER_RESULT_OK)
		{
			m_context = m_backend->immediateContext();
			if (!m_context) initial = RENDER_RESULT_FAILED;
			else initial = refreshDrawCapabilities();
		}
		publishMetadata(initial, true);
	}
	catch (...) { initial = RENDER_RESULT_FAILED; }
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_initialResult = initial; m_started = true;
		if (initial != RENDER_RESULT_OK)
		{
			m_operational.store(false, std::memory_order_release);
			clearDrawCapabilities();
		}
		m_changed.notify_all();
	}
#if defined(_WIN64)
	rts::frame_timing::Capture ownerCapture(rts::frame_timing::Capture::RenderOwnerStream);
	ownerCapture.beginSession("render_owner");
	const bool ownerCaptureEnabled = ownerCapture.isEnabled();
	// Keep owner-side scopes off the game-thread capture even when owner
	// telemetry is disabled. One binding covers the loop, not each packet.
	rts::frame_timing::BindCapture ownerBinding(ownerCapture);
#endif
	for (;;)
	{
		Packet *packet = 0;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_trace.record(StallTrace::Owner, StallTrace::OwnerWaitBegin, 0, 0,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending));
			m_changed.wait(lock, [this] { return m_queueCount || m_stopping; });
			m_trace.record(StallTrace::Owner, StallTrace::OwnerWaitEnd, 0, 0,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending));
			if (!m_queueCount && m_stopping) break;
			packet = m_queue[m_queueRead];
			m_queueRead = (m_queueRead + 1) % m_queue.size(); --m_queueCount;
			m_ownerExecuting = true;
			m_trace.record(StallTrace::Owner, StallTrace::Dequeue, packet->sequence, packet->traceId,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending), static_cast<unsigned int>(packet->control));
		}
		const Clock::time_point start = Clock::now();
		m_trace.record(StallTrace::Owner, StallTrace::ExecuteBegin, packet->sequence, packet->traceId);
#if defined(_WIN64)
		if (ownerCaptureEnabled && packet->sequence != 0)
		{
			rts::frame_timing::ExecutionPacket timing(ownerCapture, packet->sequence);
			execute(*packet);
			m_trace.record(StallTrace::Owner, StallTrace::ExecuteEnd, packet->sequence, packet->traceId);
			m_trace.record(StallTrace::Owner, StallTrace::TelemetryBegin, packet->sequence, packet->traceId);
		}
		else
#endif
		{
			execute(*packet);
			m_trace.record(StallTrace::Owner, StallTrace::ExecuteEnd, packet->sequence, packet->traceId);
		}
#if defined(_WIN64)
		if (ownerCaptureEnabled && packet->sequence != 0)
			m_trace.record(StallTrace::Owner, StallTrace::TelemetryEnd, packet->sequence, packet->traceId);
#endif
#if defined(_WIN64)
		// The last block can free storage. Keep that work outside the pool lock.
		packet->releaseUploads();
		packet->releaseImmutableBatches();
#endif
		m_trace.record(StallTrace::Owner, StallTrace::PoolLockBegin, packet->sequence, packet->traceId);
		std::lock_guard<std::mutex> lock(m_mutex);
		m_trace.record(StallTrace::Owner, StallTrace::PoolLockEnd, packet->sequence, packet->traceId,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		m_metrics.ownerExecutionNanoseconds += Nanoseconds(Clock::now() - start);
		const uint64_t traceSequence = packet->sequence, tracePacket = packet->traceId;
		m_trace.record(StallTrace::Owner, StallTrace::ResetBegin, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		packet->reset();
		m_free.push_back(packet); --m_pending;
		m_ownerExecuting = false;
		m_metrics.pendingPackets = static_cast<unsigned int>(m_pending);
		m_trace.record(StallTrace::Owner, StallTrace::PoolReturn, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		m_changed.notify_all();
	}
#if defined(_WIN64)
	ownerCapture.endSession();
#endif
	if (m_backend)
	{
		if (m_ownerFrameOpen && m_context) m_context->endFrame();
		m_backend->shutdown();
		delete m_backend;
		m_backend = 0; m_context = 0;
	}
	if (registered) rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_RENDER);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_operational.store(false, std::memory_order_release); m_started = false;
	m_infoResult = RENDER_RESULT_FAILED;
	m_changed.notify_all();
}

static IRenderDevice *MakeD3D11(void *) { return CreateD3D11RenderDevice(); }

IRenderDevice *CreateThreadedRenderDevice(ThreadedRenderBackendFactory factory,
	void *context, const ThreadedRenderOptions &options)
{
	if (!factory || options.maxFramesInFlight < 2 || options.maxFramesInFlight > 3 ||
		!options.maxPacketBytes || !options.maxPacketCommands || !options.resourceCapacity)
		return 0;
	try { return new ThreadedRenderDevice(factory, context, options); }
	catch (...) { return 0; }
}
IRenderDevice *CreateThreadedD3D11RenderDevice(const ThreadedRenderOptions &options)
{ return CreateThreadedRenderDevice(MakeD3D11, 0, options); }
bool IsThreadedRenderDevice(const IRenderDevice *device)
{ return device && device->threadedDevice() != 0; }
bool CanStartThreadedBufferUpload(IRenderDevice *device, size_t capacity, bool *streamPages)
{
	if (streamPages) *streamPages = false;
#if defined(_WIN64)
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	if (!threaded || !threaded->m_options.uploadStream ||
		!threaded->currentSequence() || threaded->m_ended)
		return false;
	// A new page cannot share an earlier pin. Avoid allocating when
	// this packet is full. append() rechecks after any automatic split.
	const size_t pinned = threaded->m_current ? threaded->m_current->retainedCapacity : 0;
	if (streamPages) *streamPages = threaded->m_options.streamPages;
	return capacity <= Packet::uploadLimit(threaded->m_options.maxPacketBytes) - pinned;
#else
	(void)device;
	(void)capacity;
	return false;
#endif
}
RenderResult SubmitThreadedBufferUpload(IRenderDevice *device, GpuHandle handle,
	const void *bytes, size_t byteCount, size_t destinationOffset,
	RenderBufferUpdateMode mode, NativeBufferUpload *upload)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->bufferUpdateCommand(handle, bytes, byteCount,
		destinationOffset, mode, false, upload) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedIndexedDraw(IRenderDevice *device, const ThreadedIndexedDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->indexedDraw(draw) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedRigidRangeDraw(IRenderDevice *device, const ThreadedRigidRangeDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->rigidRangeDraw(draw, OP_RIGID_RANGE_DRAW_RECORD, nullptr, 0) :
		RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedLitRigidRangeDraw(IRenderDevice *device, const ThreadedRigidRangeDraw &draw,
	const RenderRigidLightRun *runs, unsigned int runCount)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->rigidRangeDraw(draw, OP_LIT_RIGID_RANGE_DRAW_RECORD, runs, runCount) :
		RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedShadowDraw(IRenderDevice *device, const ThreadedShadowDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->shadowDraw(draw) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedIndexedInstancedDraw(IRenderDevice *device,
	const ThreadedIndexedInstancedDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->indexedInstancedDraw(draw) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedRenderFrame(IRenderDevice *device, bool presentFrame)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->submitFrame(presentFrame) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitFailedThreadedRenderFrame(IRenderDevice *device, RenderResult failure,
	FrameOutputPolicy policy)
{
	if (failure == RENDER_RESULT_OK) return RENDER_RESULT_INVALID_ARGUMENT;
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->submitFrame(false, failure, policy) : RENDER_RESULT_UNSUPPORTED;
}
uint64_t LastThreadedRenderFrameSequence(const IRenderDevice *device)
{
	const ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->lastSequence() : 0;
}
uint64_t CurrentThreadedRenderFrameSequence(const IRenderDevice *device)
{
	const ThreadedRenderDevice *threaded =
		device ? device->threadedDevice() : 0;
	return threaded ? threaded->currentSequence() : 0;
}
bool ThreadedCompletionQueueEmpty(IRenderDevice *device)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded && threaded->completionQueueEmpty();
}
bool PollThreadedRenderCompletion(IRenderDevice *device, ThreadedRenderFrameCompletion *completion)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded && threaded->poll(completion);
}
RenderResult DrainThreadedRenderDevice(IRenderDevice *device)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->drain() : RENDER_RESULT_UNSUPPORTED;
}
RenderResult FenceThreadedRenderResourceMutation(IRenderDevice *device)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->fenceResourceMutation() :
		RENDER_RESULT_UNSUPPORTED;
}
RenderResult RollbackThreadedRenderResource(IRenderDevice *device,
	GpuHandle handle)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->rollbackResource(handle) :
		RENDER_RESULT_UNSUPPORTED;
}
bool GetThreadedRenderMetrics(const IRenderDevice *device, ThreadedRenderMetrics *metrics)
{
	const ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded && threaded->metrics(metrics);
}
RenderResult CancelThreadedRenderFrame(IRenderDevice *device, RenderResult reason)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->cancelFrame(reason) : RENDER_RESULT_UNSUPPORTED;
}
}
}
