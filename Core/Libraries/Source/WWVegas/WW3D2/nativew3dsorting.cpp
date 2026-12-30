/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
**
** Deferred triangle sorting for the native render-owner seam.  The queue
** retains copied source bytes until every accepted draw group is acknowledged
** by the owner, so an owner failure can be retried without duplicating work.
*/

#include "Utility/CppMacros.h"
#include "Lib/NativePerformance.h"
#include "nativew3dsorting.h"
#include "NativePointKeys.h"

#include "Lib/SortingTriangleKernel.h"
#if defined(_M_X64) || defined(__x86_64__)
#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"
#include <bit>
#include <cstddef>
#include <emmintrin.h>
#include <xmmintrin.h>
#endif
#if defined(_WIN64) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "nativesorteddiagnostics.h"
#include "Renderer/SortedTriangleOrder.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "Renderer/DeferredSortedSprites.h"
#endif

namespace sorted_diag = rts::render::sorted_diagnostics;

#if defined(_WIN64)
#include <cstdio>
#include <process.h>
#endif
#include <algorithm>
#include <limits>
#include <math.h>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string.h>
#include <stdlib.h>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using namespace rts::render;

const unsigned int MAX_SORTING_INDEX_COUNT = 65535U;
const unsigned int MAX_SORTING_VERTEX_COUNT = 65535U;
const unsigned int MAX_SORTING_VERTEX_CAPACITY = 65536U;
const unsigned int MAX_SORTING_TRIANGLES_PER_CHUNK =
	MAX_SORTING_INDEX_COUNT / 3U;
const unsigned int MAX_SORTING_TRIANGLES_PER_KERNEL_CALL = 65535U;
const unsigned long long MAX_RETAINED_FLUSH_WORKSPACE_BYTES =
	24ULL * 1024ULL * 1024ULL;

// SortingQuads in pointgr.cpp supplies prefixes of this immutable pattern.
// Compare every selected byte, including the final triangle. Never rely on
// source pointer identity or assume a narrowed index view starts at zero.
struct QuadIndices
{
	static constexpr unsigned int MaxQuads = 512;
	static constexpr unsigned int VertexStride = 44;
	unsigned short values[MaxQuads * 6] = {};

	constexpr QuadIndices()
	{
		for (unsigned int q = 0; q < MaxQuads; ++q)
		{
			unsigned short *out = values + q * 6;
			const unsigned short base = static_cast<unsigned short>(q * 4);
			out[0] = out[5] = base;
			out[1] = base + 1;
			out[2] = out[3] = base + 2;
			out[4] = base + 3;
		}
	}
};
constexpr QuadIndices quadIndices;

struct SortedGeometry
{
	std::vector<unsigned char> vertices;
	std::vector<unsigned short> indices;
};

using SortedState = std::shared_ptr<const LegacyLogicalState>;

// A sprite interval typically has many more ordering nodes than distinct
// bindings. Keep the large packet layout, pins and fallback vectors off the
// array walked by the sort and packing loops. An owning node and all its
// continuations always retire together. Queue growth never moves the packet.
class SortedDetailsPool;
struct SortedDetails
{
	// Warm continuations have no details to recycle. Keep the return
	// address on the owning allocation, not on every ordering node.
	SortedDetailsPool *pool = nullptr;
	std::optional<SortedGeometry> storage;
	NativeDrawPacket packet;
	std::optional<NativeSortedPass> pass;
};

class SortedDetailsPool
{
	static constexpr size_t Capacity = 1024;
	static_assert(Capacity * sizeof(SortedDetails) <= 1024U * 1024U,
		"Bound idle packet and pin storage separately from geometry");
	std::unique_ptr<SortedDetails> idle[Capacity];
	size_t count = 0;

	struct Recycle
	{
		void operator()(SortedDetails *entry) const noexcept
		{
			std::unique_ptr<SortedDetails> owned(entry);
			SortedDetailsPool *pool = entry->pool;
			// Release can reenter Queue/Clear. Only publish a completely
			// empty slot afterwards, rechecking capacity after callbacks.
			entry->pass.reset();
			entry->storage.reset();
			if (pool && pool->count < Capacity)
				pool->idle[pool->count++] = std::move(owned);
		}
	};

public:
	using Owner = std::unique_ptr<SortedDetails, Recycle>;
	Owner Acquire()
	{
		if (count) return Owner(idle[--count].release());
		Owner fresh(new SortedDetails);
		fresh->pool = this;
		return fresh;
	}
};

bool SamePacketExceptCounts(const NativeDrawPacket &a, const NativeDrawPacket &b)
{
	// Counts are carried by each ordering node. Compare the entire layout,
	// including inactive elements, for exact packet replay.
	return a.vertexBuffer == b.vertexBuffer && a.indexBuffer == b.indexBuffer &&
		a.vertexStride == b.vertexStride && a.vertexOffset == b.vertexOffset &&
		a.indexOffset == b.indexOffset && a.indexFormat == b.indexFormat &&
		a.vertexFormat == b.vertexFormat && a.topology == b.topology &&
		a.texturePresenceMask == b.texturePresenceMask && a.startVertex == b.startVertex &&
		a.startIndex == b.startIndex && a.minimumVertexIndex == b.minimumVertexIndex &&
		a.baseVertex == b.baseVertex && a.indexed == b.indexed &&
		!memcmp(a.textures, b.textures, sizeof(a.textures)) &&
		a.vertexLayout.stride == b.vertexLayout.stride &&
		a.vertexLayout.elementCount == b.vertexLayout.elementCount &&
		a.vertexLayout.preTransformed == b.vertexLayout.preTransformed &&
		!memcmp(a.vertexLayout.elements, b.vertexLayout.elements, sizeof(a.vertexLayout.elements));
}

struct SortedSubmission
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	SortedSubmission() : details(new SortedDetails), packet(&details->packet),
		vertexCount(0), sphere(), hasSphere(false), awaitingBegin(false) {}
#endif
	SortedSubmission(SortedSubmission &&) = default;
	SortedSubmission &operator=(SortedSubmission &&) = default;

#ifdef _WIN64
	// All fallible work has already completed. The packet and texture
	// tickets belong to an earlier owning node in this same open interval.
	SortedSubmission(const SortedState &held, const NativeDrawPacket *header, unsigned int count,
		std::span<const unsigned char> vb, std::span<const unsigned short> ib) noexcept :
		vertices(vb), indices(ib), state(held), packet(header), vertexCount(count),
		sphere(), hasSphere(false), awaitingBegin(false) {}
#endif

	SortedSubmission(SortedDetailsPool &pool, SortedState sourceState,
		const NativeDrawPacket &sourcePacket, std::optional<SortedGeometry> &&geometry,
		std::span<const unsigned char> pageVertices, std::span<const unsigned short> pageIndices,
		const NativeSortedPass *borrowedPass, bool defaultPass,
		const NativeDrawPacket *sharedPacket) :
		vertices(pageVertices), indices(pageIndices), state(std::move(sourceState)),
		packet(sharedPacket), vertexCount(sourcePacket.vertexCount),
		sphere(), hasSphere(false), awaitingBegin(false)
	{
		if (!geometry && sharedPacket && SamePacketExceptCounts(*sharedPacket, sourcePacket))
			return;
		details = pool.Acquire();
		details->packet = sourcePacket;
		packet = &details->packet;
		if (geometry)
		{
			SortedGeometry &storage = details->storage.emplace(std::move(*geometry));
			vertices = storage.vertices;
			indices = storage.indices;
		}
		// A ticket copy can throw. Finish it inside vector emplacement so
		// failed admission never leaves a partially captured submission.
		if (borrowedPass != 0)
			details->pass.emplace(*borrowedPass);
		else if (defaultPass)
			details->pass.emplace();
	}

	NativeSortedPass *Pass() const noexcept
	{
		return details && details->pass ? &*details->pass : nullptr;
	}

	// Move only. The spans follow either the source's vector allocations or
	// fixed queue pages which remain live through every partial acknowledgement.
	SortedDetailsPool::Owner details;
	std::span<const unsigned char> vertices;
	std::span<const unsigned short> indices;
	SortedState state;
	const NativeDrawPacket *packet;
	unsigned int vertexCount;
	// Radius is consumed at capture. A streamed row can use that word
	// for the distance to its immutable pass owner. Never retain a vector
	// pointer or an absolute queue index across growth or prefix retirement.
	struct Center { float centerX, centerY, centerZ; } sphere;
	unsigned bindingDistance = 0;
	bool hasSphere;
	bool awaitingBegin;
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	// One-based quad offset. Only AppendWarmQuads sets this, after finding
	// the active LegacyBillboardSnapshot (identity world and view), with
	// canonical indices and no sphere. The arena uses either worker keys
	// or raw corner bits, fixed when the first packed allocation succeeds.
	unsigned short depthOffset = 0;
#endif
};

static_assert(std::is_nothrow_move_constructible<SortedSubmission>::value &&
	std::is_nothrow_move_assignable<SortedSubmission>::value,
	"Acknowledged interval erasure must not allocate or add resource references");
static_assert(sizeof(SortedSubmission) <= 128,
	"Keep the common ordering node within two cache lines");

#if defined(RTS_NATIVE_SORTING_TESTS)
bool g_nativeSortingDisableQuadPages = false;
unsigned int g_nativeSortingQuadCaptures = 0;
unsigned int g_nativeSortingQuadAllocations = 0;
unsigned int g_nativeSortingGeometryHits = 0;
size_t g_nativeSortingGeometryBytes = 0;
unsigned int g_nativeSortingStateHits = 0;
unsigned int g_nativeSortingBillboardHits = 0;
unsigned int g_nativeSortingStateAllocations = 0;
#endif

// The queue is producer-only. No owner, worker or weak reference can acquire
// these slots concurrently. Every source or its cohort anchor pins the snapshot,
// including waiting and partially acknowledged passes and reentrant Clear's
// discarded cohort. A pool slot alone is therefore safe to overwrite.
class SortedStateCache
{
	static constexpr size_t SlotCount = 64;
	static_assert(SlotCount * sizeof(LegacyLogicalState) <= 256U * 1024U,
		"Bound retained sorted state payloads");
	static_assert(std::is_trivially_copyable<LegacyLogicalState>::value,
		"Sorted states are value snapshots");
	std::shared_ptr<LegacyLogicalState> slots[SlotCount];
	size_t next = 0;
	SortedState recent[2];
	unsigned long long billboardIds[2] = {};
	// Beyond the two immediate hits, remember the slot where each shader
	// last obtained a snapshot. This owns no reference or source address.
	unsigned char byShader[SlotCount] = {};
	static size_t ShaderSlot(const LegacyLogicalState &state)
	{
		const unsigned int bits = state.pipeline.shaderBits;
		return (bits ^ (bits >> 11) ^ (bits >> 21)) % SlotCount;
	}

public:
	const SortedState *FindBillboard(unsigned long long billboardId) const noexcept
	{
		// Probe both immutable proofs before comparing any payload. In an
		// alternating pair with the same shader but different sampler state,
		// the second slot can hit without reading either large snapshot.
		if (billboardId)
		{
			for (size_t i = 0; i < 2; ++i)
				if (billboardIds[i] == billboardId)
				{
#if defined(RTS_NATIVE_SORTING_TESTS)
					++g_nativeSortingStateHits;
					++g_nativeSortingBillboardHits;
#endif
					return &recent[i];
				}
		}
		return nullptr;
	}

	SortedState Capture(const LegacyLogicalState &state, unsigned long long billboardId)
	{
		if (const SortedState *held = FindBillboard(billboardId)) return *held;
		// Particle systems often alternate two states across many textures.
		// Padding differences only miss this lookup. Run merging still checks
		// all texture handles and falls back to the full semantic comparison.
		for (size_t i = 0; i < 2; ++i)
		{
			const SortedState &candidate = recent[i];
			if (candidate && candidate->pipeline.shaderBits == state.pipeline.shaderBits &&
				!memcmp(candidate.get(), &state, sizeof(state)))
			{
#if defined(RTS_NATIVE_SORTING_TESTS)
				++g_nativeSortingStateHits;
#endif
				return candidate;
			}
		}

		const size_t key = ShaderSlot(state);
		const unsigned int saved = byShader[key];
		if (saved)
		{
			const auto &candidate = slots[saved - 1];
			if (candidate != recent[0] && candidate != recent[1] &&
				candidate->pipeline.shaderBits == state.pipeline.shaderBits &&
				!memcmp(candidate.get(), &state, sizeof(state)))
			{
#if defined(RTS_NATIVE_SORTING_TESTS)
				++g_nativeSortingStateHits;
#endif
				return candidate;
			}
		}
		// One bounded probe. A busy slot must neither stall admission nor
		// prolong the lifetime of an overflow allocation after retirement.
		std::shared_ptr<LegacyLogicalState> &slot = slots[next];
		const unsigned char slotId = static_cast<unsigned char>(next + 1);
		next = (next + 1) % SlotCount;
		if (slot && slot.use_count() == 1)
		{
			memcpy(slot.get(), &state, sizeof(state));
			byShader[key] = slotId;
			return slot;
		}
#if defined(RTS_NATIVE_SORTING_TESTS)
		++g_nativeSortingStateAllocations;
#endif
		auto snapshot = std::make_shared<LegacyLogicalState>(state);
		if (!slot)
		{
			slot = snapshot;
			byShader[key] = slotId;
		}
		return snapshot;
	}

	void Remember(const SortedState &state, unsigned long long billboardId) noexcept
	{
		if (recent[1] == state)
		{
			recent[0].swap(recent[1]);
			std::swap(billboardIds[0], billboardIds[1]);
		}
		else if (recent[0] != state)
		{
			recent[1] = std::move(recent[0]);
			billboardIds[1] = billboardIds[0];
			recent[0] = state;
			billboardIds[0] = 0;
		}
		// A byte-identical, unleased draw reuses the same pinned object.
		// Its absence of a token does not revoke the existing proof.
		if (billboardId) billboardIds[0] = billboardId;
	}

	void Reset() noexcept
	{
		recent[0].reset();
		recent[1].reset();
		billboardIds[0] = billboardIds[1] = 0;
		memset(byShader, 0, sizeof(byShader));
		next = 0;
	}
};

#if defined(RTS_NATIVE_SORTING_TESTS)
int g_nativeSortingPackMode = 0;
unsigned g_nativeSortingPackedCohorts = 0;
int g_nativeSortingDirectMode = 0;
unsigned g_nativeSortingCompactCohorts = 0;
int g_nativeSortingCompactMode = 0;
unsigned g_nativeSortingCompactBlocks = 0;
unsigned g_nativeSortingCornerTriangles = 0;
bool g_nativeSortingQuadSubmit = false;
bool g_nativeSortingStreakStream = false;
unsigned g_nativeSortingFoldedNodes = 0, g_nativeSortingExpandedNodes = 0;
int g_nativeSortingDeferMode = 0;
unsigned g_nativeSortingBindingAliases = 0;
bool g_nativeSortingInternStates = false;
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
bool UseStreakStream()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	return g_nativeSortingStreakStream;
#else
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_STREAK_STREAM"));
	return enabled;
#endif
}
#endif

bool UseSortedCompact()
{
#if defined(_M_X64) || defined(__x86_64__)
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingCompactMode >= 0) return g_nativeSortingCompactMode != 0;
#endif
	static const bool enabled = [] {
		const char *setting = rts::performance::Option("RTS_SORTED_COMPACT");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
#else
	return false;
#endif
}

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
bool UseQuadSubmit()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	return g_nativeSortingQuadSubmit;
#else
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_QUAD_SUBMIT"));
	return enabled;
#endif
}
#endif

bool UseSortedDirect()
{
#if defined(_M_X64) || defined(__x86_64__)
	if (UseSortedCompact()) return true;
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingDirectMode >= 0) return g_nativeSortingDirectMode != 0;
#endif
	static const bool enabled = [] {
		const char *setting = rts::performance::Option("RTS_SORTED_DIRECT");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
#else
	return false;
#endif
}

bool UseSortedPack()
{
	if (UseSortedDirect()) return true;
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingPackMode >= 0) return g_nativeSortingPackMode != 0;
#endif
	static const bool enabled = [] {
		const char *setting = rts::performance::Option("RTS_SORTED_PACK");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
}

struct PackStatistics
{
	unsigned long long cohorts = 0, direct = 0, triangles = 0, directTriangles = 0, directBytes = 0;
	unsigned long long compact = 0, compactTriangles = 0;
	unsigned long long fastCohorts = 0;
	unsigned long long deferAttempts = 0, deferred = 0, deferredTriangles = 0;
	unsigned long long declineInput = 0, declineBindings = 0, declineIndices = 0, declineSink = 0;
	unsigned long long coldScratch = 0, smallScratch = 0;
	unsigned long long internedBindings = 0, internedStates = 0;
	unsigned long long keyCaptures = 0, keyMisses = 0, keyTriangles = 0, layoutHits = 0;
	unsigned long long cornerTriangles = 0, foldedNodes = 0, expandedNodes = 0;
	~PackStatistics()
	{
#if defined(_WIN64) && !defined(RTS_NATIVE_SORTING_TESTS)
		if (!cohorts) return;
		const char *directory = getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!directory || !*directory) return;
		char path[1024];
		const int length = std::snprintf(path, sizeof(path), "%s\\sorted-pack-%d.csv",
			directory, _getpid());
		if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return;
		if (FILE *output = std::fopen(path, "wx"))
		{
			std::fprintf(output, "cohorts,direct,triangles,direct_triangles,direct_vertex_bytes,compact,compact_triangles,fast_cohorts,defer_attempts,deferred,deferred_triangles,"
				"decline_input,decline_bindings,decline_indices,decline_sink,interned_bindings,interned_states,"
				"point_key_groups,point_key_misses,point_key_triangles,point_layout_hits,corner_triangles,folded_nodes,expanded_nodes,"
				"decline_scratch_cold,decline_scratch_small\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", cohorts, direct, triangles,
				directTriangles, directBytes, compact, compactTriangles, fastCohorts,
				deferAttempts, deferred, deferredTriangles, declineInput, declineBindings,
				declineIndices, declineSink, internedBindings, internedStates,
				keyCaptures, keyMisses, keyTriangles, layoutHits, cornerTriangles, foldedNodes, expandedNodes,
				coldScratch, smallScratch);
			std::fclose(output);
		}
#endif
	}
};

#ifdef _WIN64
struct ParticleAdmissionStats
{
	unsigned long long prepared = 0, appended = 0, vertices = 0;
	unsigned long long streamProbes = 0, streamed = 0, borrowedStates = 0;
	unsigned long long streakProbes = 0, streaks = 0;
	~ParticleAdmissionStats()
	{
#if !defined(RTS_NATIVE_SORTING_TESTS)
		if (!prepared && !streakProbes) return;
		const char *directory = getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!directory || !*directory) return;
		char path[1024];
		if (streakProbes)
		{
			const int size = std::snprintf(path, sizeof(path), "%s\\particle-streak-stream-%d.csv",
				directory, _getpid());
			if (size > 0 && static_cast<size_t>(size) < sizeof(path))
				if (FILE *output = std::fopen(path, "wx"))
				{
					std::fprintf(output, "probes,borrowed_bindings\n%llu,%llu\n", streakProbes, streaks);
					std::fclose(output);
				}
		}
		if (!prepared) return;
		const int length = std::snprintf(path, sizeof(path), "%s\\particle-admission-%d.csv",
			directory, _getpid());
		if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return;
		if (FILE *output = std::fopen(path, "wx"))
		{
			std::fprintf(output, "prepared,appended,appended_vertices,stream_probes,streamed,borrowed_states\n"
				"%llu,%llu,%llu,%llu,%llu,%llu\n", prepared, appended, vertices,
				streamProbes, streamed, borrowedStates);
			std::fclose(output);
		}
#endif
	}
};
#endif

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
// The optional depth scratch page resets only at full arena retirement.
struct PointKeyPage
{
	static_assert(rts::point::VertexBytes == QuadIndices::VertexStride);
	static constexpr unsigned Capacity = 8192;
	rts::point::QuadKeys entries[Capacity];
	unsigned used = 0;

	unsigned short Capture(const void *live, void *captured, unsigned count, PackStatistics &stats) noexcept
	{
		auto *keys = count <= Capacity - used ? entries + used : nullptr;
		if (!rts::point::KeyScope::Capture(live, captured, count, keys))
		{
			++stats.keyMisses;
			return 0;
		}
		const auto offset = static_cast<unsigned short>(used + 1);
		used += count;
		++stats.keyCaptures;
		return offset;
	}
};
static_assert(sizeof(PointKeyPage) <= 100U * 1024U);

// The sorter already needs an independent copy. Harvest all four corner
// depths from those exact loads in ACBE order. This is a bit permutation,
// even for signalling NaNs. Only Flush may evaluate the triangle depths.
inline void CopyQuadCorners(const unsigned char *src, unsigned char *dst,
	unsigned char *corners, unsigned count) noexcept
{
	static_assert(4 * QuadIndices::VertexStride == 11 * sizeof(__m128));
	for (; count; --count, src += 176, dst += 176, corners += 16)
	{
		const auto copy = [&](unsigned offset) {
			__m128 lanes;
			memcpy(&lanes, src + offset, sizeof(lanes));
			memcpy(dst + offset, &lanes, sizeof(lanes));
			return lanes;
		};
		const __m128 a = copy(0);
		memcpy(dst + 16, src + 16, 32);
		const __m128 b = copy(48);
		memcpy(dst + 64, src + 64, 32);
		const __m128 c = copy(96);
		memcpy(dst + 112, src + 112, 16);
		const __m128 e = copy(128);
		memcpy(dst + 144, src + 144, 32);

		// Z at byte 8 of each 44-byte vertex is lane 2, 1, 0, 3 respectively.
		const __m128 ac = _mm_shuffle_ps(a, c, _MM_SHUFFLE(0, 0, 2, 2));
		const __m128 be = _mm_shuffle_ps(b, e, _MM_SHUFFLE(3, 3, 1, 1));
		const __m128 acbe = _mm_shuffle_ps(ac, be, _MM_SHUFFLE(2, 0, 2, 0));
		memcpy(corners, &acbe, sizeof(acbe));
	}
}
#endif

// Fixed geometry pages and empty geometry vectors share one retention budget.
// Fallback slots use queue positions, never pointers into the movable queue.
class GeometryCache
{
	static constexpr size_t MaxSlots = 4096;
	// A full sorted particle batch contains 512 quads of 44-byte vertices.
	static constexpr size_t MaxVertexBytes =
		QuadIndices::MaxQuads * 4U * QuadIndices::VertexStride;
	static constexpr size_t MaxIndexBytes = 64U * 1024U;
	static constexpr size_t MaxBytes = 4U * 1024U * 1024U;
	std::vector<SortedGeometry> slots;
	size_t bytes = 0;

	static constexpr size_t PageBytes = 128U * 1024U;
	static_assert(MaxVertexBytes <= PageBytes && MaxBytes % PageBytes == 0);
	std::unique_ptr<unsigned char[]> pages[MaxBytes / PageBytes];
	size_t cursor = 0;

	// The upload order may differ from the order in which sorted triangles
	// first touch their sources. Keep the captured vertices contiguous and
	// grow the immutable, noncanonical R16 views down from the opposite end.
	// This allocation is charged against the same budget as pages and slots.
	static constexpr size_t ArenaBytes = 3U * 1024U * 1024U;
	static_assert(ArenaBytes >= MAX_SORTING_VERTEX_CAPACITY * QuadIndices::VertexStride +
		MAX_SORTING_INDEX_COUNT * sizeof(unsigned short));
	std::unique_ptr<unsigned char[]> arena;
	size_t vertexEnd = 0, indexBegin = ArenaBytes;
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	// The raw corner bits for a compact cohort (<16384 triangles) fit
	// between a full vertex upload and a full index upload. Either
	// geometry cursor may consume this scratch at any time.
	static constexpr size_t CornerCapacity = 8192;
	static constexpr size_t CornerBegin = MAX_SORTING_VERTEX_CAPACITY * QuadIndices::VertexStride;
	static constexpr size_t CornerEnd = CornerBegin + CornerCapacity * sizeof(__m128);
	static_assert(CornerEnd <= ArenaBytes - MAX_SORTING_INDEX_COUNT * sizeof(unsigned short));
	unsigned cornerCount = 0;
	bool cornerOverlap = false;
	// Reserve can write both vertices and indices before vector growth or
	// ticket capture fails. Invalidate before a write, even without Commit.
	void CheckCornerOverlap(size_t end, size_t begin) noexcept
	{
		if (end > CornerBegin || begin < CornerEnd) cornerOverlap = true;
	}
#endif

	template <typename T>
	void Take(std::vector<T> &slot, std::vector<T> &out, size_t needed)
	{
		if (needed > slot.capacity() * sizeof(T))
			return;
		bytes -= slot.capacity() * sizeof(T);
		out.swap(slot);
#if defined(RTS_NATIVE_SORTING_TESTS)
		++g_nativeSortingGeometryHits;
#endif
	}

	template <typename T>
	void Return(std::vector<T> &slot, std::vector<T> &in, size_t limit) noexcept
	{
		// A shifted retry tail may now occupy an already cached position.
		if (in.capacity() > limit / sizeof(T) ||
			in.capacity() <= slot.capacity())
			return;
		const size_t growth = (in.capacity() - slot.capacity()) * sizeof(T);
		if (growth > MaxBytes - bytes)
			return;
		in.clear();
		in.swap(slot);
		bytes += growth;
	}

public:
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	std::unique_ptr<PointKeyPage> pointKeys;
#endif
	struct PageRange
	{
		std::span<unsigned char> vertices;
		std::span<const unsigned short> indices;
		size_t end = 0;
		size_t arenaIndexBegin = 0; // Zero for the ordinary page allocator
	};

	std::span<const unsigned char> CapturedVertices() const
	{
		if (!vertexEnd) return {};
		return {arena.get(), vertexEnd};
	}

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	unsigned short CopyWarm(const PageRange &page, const void *vertices,
		unsigned count, PackStatistics &stats) noexcept
	{
		if (page.arenaIndexBegin)
		{
			if (pointKeys)
				return pointKeys->Capture(vertices, page.vertices.data(), count, stats);
			CheckCornerOverlap(page.end, page.arenaIndexBegin);
			if (!cornerOverlap && count <= CornerCapacity - cornerCount && UseSortedCompact())
			{
				const auto offset = static_cast<unsigned short>(cornerCount + 1);
				CopyQuadCorners(static_cast<const unsigned char *>(vertices), page.vertices.data(),
					arena.get() + CornerBegin + cornerCount * sizeof(__m128), count);
				cornerCount += count;
				return offset;
			}
		}
		memcpy(page.vertices.data(), vertices, page.vertices.size());
		return 0;
	}

	std::span<const unsigned char> CapturedCorners() const noexcept
	{
		// A later cohort can overwrite this scratch. Keep invalidation
		// sticky through partial retirements and retries.
		if (!cornerCount || cornerOverlap) return {};
		return {arena.get() + CornerBegin, cornerCount * sizeof(__m128)};
	}
#endif

#ifdef _WIN64
	// Match Reserve's exact allocation order for canonical quads. Refuse
	// page growth and spill so failed allocation and retry behavior stays
	// in the regular path. The caller owns neither cursor until Commit.
	PageRange WarmQuads(size_t vertexBytes, unsigned int indices) const noexcept
	{
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingDisableQuadPages) return {};
#endif
		if (UseSortedPack())
		{
			if (!arena || vertexBytes > indexBegin - vertexEnd) return {};
			return {{arena.get() + vertexEnd, vertexBytes}, {quadIndices.values, indices},
				vertexEnd + vertexBytes, indexBegin};
		}
		size_t start = cursor;
		if (vertexBytes > PageBytes - start % PageBytes)
			start += PageBytes - start % PageBytes;
		if (start >= MaxBytes || !pages[start / PageBytes]) return {};
		return {{pages[start / PageBytes].get() + start % PageBytes, vertexBytes},
			{quadIndices.values, indices}, start + vertexBytes};
	}
#endif

	// Called after ValidateSubmission checks both byte ranges and R16 shape.
	// Failed emplacement leaves cursor unchanged. A page allocation failure
	// or a long-lived retry tail simply takes the existing vector path.
	PageRange Reserve(const NativeDrawPacket &packet, size_t vertexBytes,
		const void *indexData, size_t indexBytes, bool allowIndexed, bool allowArena)
	{
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingDisableQuadPages)
			return {};
#endif
		const bool quads = packet.vertexStride == QuadIndices::VertexStride &&
			packet.minimumVertexIndex == 0 && packet.vertexCount <= QuadIndices::MaxQuads * 4 &&
			packet.vertexCount % 4 == 0 && packet.indexCount == packet.vertexCount / 4 * 6 &&
			!memcmp(indexData, quadIndices.values, indexBytes);
		if (allowArena && packet.vertexStride == QuadIndices::VertexStride &&
			packet.vertexFormat == RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 &&
			!packet.vertexLayout.preTransformed && vertexBytes <= indexBegin - vertexEnd &&
			(quads || indexBytes <= indexBegin - vertexEnd - vertexBytes))
		{
			if (!arena && ArenaBytes <= MaxBytes - bytes)
			{
				arena.reset(new (std::nothrow) unsigned char[ArenaBytes]);
				if (arena) bytes += ArenaBytes;
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
				if (arena && rts::point::UseKeys())
					pointKeys.reset(new (std::nothrow) PointKeyPage);
#endif
			}
			if (arena)
			{
				const size_t next = indexBegin - (quads ? 0 : indexBytes);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
				CheckCornerOverlap(vertexEnd + vertexBytes, next);
#endif
				const unsigned short *indices = quadIndices.values;
				if (!quads)
					indices = static_cast<const unsigned short *>(memcpy(arena.get() + next,
						indexData, indexBytes));
				return {{arena.get() + vertexEnd, vertexBytes},
					{indices, packet.indexCount}, vertexEnd + vertexBytes, next};
			}
		}
		// Streaks and other short sprite lists keep their actual R16 data
		// immediately after the vertices. Only canonical quads elide validation.
		if (!quads && (!allowIndexed || vertexBytes > MaxVertexBytes || indexBytes > MaxIndexBytes))
			return {};
		const size_t indexOffset = (vertexBytes + 1U) & ~size_t(1);
		// A list with an odd triangle count ends on a two-byte boundary.
		// Keep the next vertex range aligned for the kernel's float loads.
		const size_t used = (indexOffset + (quads ? 0 : indexBytes) + 3U) & ~size_t(3);
		if (used > PageBytes)
			return {};

		size_t start = cursor;
		if (used > PageBytes - start % PageBytes)
			start += PageBytes - start % PageBytes;
		if (start >= MaxBytes)
			return {};
		auto &page = pages[start / PageBytes];
		if (!page)
		{
			if (PageBytes > MaxBytes - bytes)
				return {};
			page.reset(new (std::nothrow) unsigned char[PageBytes]);
			if (!page)
				return {};
			bytes += PageBytes;
#if defined(RTS_NATIVE_SORTING_TESTS)
			++g_nativeSortingQuadAllocations;
			g_nativeSortingGeometryBytes = bytes;
#endif
		}
		unsigned char *first = page.get() + start % PageBytes;
		const unsigned short *indices = quadIndices.values;
		if (!quads)
		{
			static_assert(sizeof(unsigned short) == 2);
			indices = static_cast<const unsigned short *>(memcpy(first + indexOffset,
				indexData, indexBytes));
		}
		return { { first, vertexBytes }, { indices, packet.indexCount }, start + used };
	}

	void Commit(const PageRange &range) noexcept
	{
		if (range.arenaIndexBegin)
		{
			vertexEnd = range.end;
			indexBegin = range.arenaIndexBegin;
		}
		else
			cursor = range.end;
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (range.indices.data() == quadIndices.values)
			++g_nativeSortingQuadCaptures;
#endif
	}

	void Acquire(size_t index, size_t vertexBytes, size_t indexBytes,
		SortedGeometry &out)
	{
		if (index < MaxSlots && (vertexBytes <= MaxVertexBytes || indexBytes <= MaxIndexBytes))
		{
			if (index >= slots.size())
			{
				// Optional metadata grows only at admission. Allocation failure
				// simply leaves this capture on the uncached path.
				try { slots.resize(index + 1); }
				catch (const std::bad_alloc &) { return; }
			}
			Take(slots[index].vertices, out.vertices, vertexBytes);
			Take(slots[index].indices, out.indices, indexBytes);
		}
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingGeometryBytes = bytes;
#endif
	}

	void Retire(std::vector<SortedSubmission> &submissions, size_t start,
		size_t count) noexcept
	{
		// A waiting prefix or retry tail can reference any page. Reset only
		// when all sources are retired, before pass destruction may reenter.
		// A sink can still read arena bytes during Clear. Reentrant Queue
		// uses separate storage until the entire enclosing Flush has exited.
		if (start == 0 && count == submissions.size())
		{
			cursor = vertexEnd = 0;
			indexBegin = ArenaBytes;
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
			cornerCount = 0;
			cornerOverlap = false;
			if (pointKeys) pointKeys->used = 0;
#endif
		}
		const size_t end = std::min(slots.size(), start + count);
		for (size_t i = start; i < end; ++i)
		{
			auto &details = submissions[i].details;
			if (!details || !details->storage)
				continue;
			auto &storage = details->storage;
			Return(slots[i].vertices, storage->vertices, MaxVertexBytes);
			Return(slots[i].indices, storage->indices, MaxIndexBytes);
		}
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingGeometryBytes = bytes;
#endif
	}
};

// Queue may grow submissions while the sink is reading this pass. Move
// the pins onto the stack for the call and reacquire the slot by index on
// all exits, including exceptions. A reentrant Clear discards the cohort.
struct ActiveSortedPass
{
	ActiveSortedPass(std::vector<SortedSubmission> &queue, size_t first,
		ActiveSortedPass *&current) : submissions(queue), index(first),
		active(current), pass(std::move(*queue[first].Pass()))
	{
		active = this;
	}
	~ActiveSortedPass()
	{
		active = nullptr;
		if (discarded.empty())
			*submissions[index].Pass() = std::move(pass);
	}
	std::vector<SortedSubmission> &submissions;
	size_t index;
	ActiveSortedPass *&active;
	// A cleared batch still needs every source's texture pins until the
	// sink returns. Construct this vector before moving the first pass.
	std::vector<SortedSubmission> discarded;
	NativeSortedPass pass;
};

struct SortedNode
{
	size_t submissionIndex;
	float centerDepth;
	float zX, zY, zZ, zTranslation;
};

// Queue owns immutable index bytes through the last acknowledgement. Keep
// the first index offset, including any descriptor split, instead of moving
// three redundant indices through every sort swap. packet.indexCount is
// unsigned int, while the submission ordinal remains full size_t.
struct SortedTriangle
{
	size_t submissionIndex;
	unsigned int firstIndex;
	float depth;
};

static_assert(sizeof(SortedTriangle) <= 16, "Compact sort records");

using triangle_order::CompactTriangle;
using triangle_order::Sort;
using triangle_order::PartitionTriangles;

struct DrawRun
{
	DrawRun() : firstSubmissionIndex(0), lastSubmissionIndex(0), firstTriangle(0),
		vertexOffset(0), vertexCount(0), chunkIndexed(false) {}

	size_t firstSubmissionIndex;
	size_t lastSubmissionIndex;
	size_t firstTriangle;
	unsigned int vertexOffset;
	unsigned int vertexCount;
	bool chunkIndexed; // This run's indices address the complete packed chunk.
};

struct PackedSource
{
	// At most one new packet per triangle. A 16-bit slot fits beside the
	// binding flag without enlarging this per-submission record on x64.
	static constexpr unsigned short NoPacket = std::numeric_limits<unsigned short>::max();
	static_assert(MAX_SORTING_TRIANGLES_PER_CHUNK < NoPacket, "Chunk packet slots must fit");
	PackedSource() : vertexOffset(std::numeric_limits<size_t>::max()), vertexBase(0),
		packetSlot(NoPacket), sameBindings(false),
		comparedSubmission(std::numeric_limits<size_t>::max()) {}

	size_t vertexOffset;
	unsigned int vertexBase;
	unsigned short packetSlot;
	bool sameBindings;
	size_t comparedSubmission;
};

struct FlushWorkspace
{
	std::vector<rts::SortingTriangleDescriptor> preparationDescriptors;
	std::vector<size_t> preparationNodes;
	std::vector<rts::SortingTriangleOutput> prepared;
	std::vector<SortedNode> nodes;
	std::vector<size_t> positiveNodes;
	std::vector<size_t> nodeOrder;
	std::vector<SortedTriangle> triangles;
	std::vector<CompactTriangle> compact;
	std::vector<unsigned char> chunkVertices;
	std::vector<unsigned short> chunkIndices;
#if defined(RTS_NATIVE_SORTING_TESTS)
	// Model the former worst-case reserve only for the workspace budget test.
	std::vector<LegacyLogicalState> formerDrawStates;
#endif
	std::vector<NativeSortedDraw> draws;
	std::vector<NativeSortedRun> runs;
	std::vector<PackedSource> packedSources;
	std::vector<size_t> touchedSubmissionIndexes;

	void Clear()
	{
		preparationDescriptors.clear();
		preparationNodes.clear();
		prepared.clear();
		nodes.clear();
		positiveNodes.clear();
		nodeOrder.clear();
		compact.clear();
		triangles.clear();
		chunkVertices.clear();
		chunkIndices.clear();
		draws.clear();
		runs.clear();
		packedSources.clear();
		touchedSubmissionIndexes.clear();
	}

	unsigned long long RetainedCapacityBytes() const
	{
		return VectorCapacityBytes(preparationDescriptors) +
			VectorCapacityBytes(preparationNodes) +
			VectorCapacityBytes(prepared) + VectorCapacityBytes(nodes) +
			VectorCapacityBytes(positiveNodes) +
			VectorCapacityBytes(nodeOrder) + VectorCapacityBytes(triangles) +
			VectorCapacityBytes(compact) +
			VectorCapacityBytes(chunkVertices) +
			VectorCapacityBytes(chunkIndices) + VectorCapacityBytes(draws) +
			VectorCapacityBytes(runs) +
#if defined(RTS_NATIVE_SORTING_TESTS)
			VectorCapacityBytes(formerDrawStates) +
#endif
			VectorCapacityBytes(packedSources) +
			VectorCapacityBytes(touchedSubmissionIndexes);
	}

	void TrimToRetainedCapacityBudget()
	{
		unsigned long long retainedBytes = RetainedCapacityBytes();
		if (retainedBytes <= MAX_RETAINED_FLUSH_WORKSPACE_BYTES)
			return;
		retainedBytes -= VectorCapacityBytes(draws);
		std::vector<NativeSortedDraw>().swap(draws);
		retainedBytes -= VectorCapacityBytes(runs);
		std::vector<NativeSortedRun>().swap(runs);
#if defined(RTS_NATIVE_SORTING_TESTS)
		retainedBytes -= VectorCapacityBytes(formerDrawStates);
		std::vector<LegacyLogicalState>().swap(formerDrawStates);
#endif
		ReleaseCapacity(compact, retainedBytes);
		ReleaseCapacity(triangles, retainedBytes);
		ReleaseCapacity(prepared, retainedBytes);
		ReleaseCapacity(preparationDescriptors, retainedBytes);
		ReleaseCapacity(preparationNodes, retainedBytes);
		ReleaseCapacity(chunkVertices, retainedBytes);
		ReleaseCapacity(chunkIndices, retainedBytes);
		ReleaseCapacity(packedSources, retainedBytes);
		ReleaseCapacity(touchedSubmissionIndexes, retainedBytes);
		ReleaseCapacity(nodes, retainedBytes);
		ReleaseCapacity(positiveNodes, retainedBytes);
		ReleaseCapacity(nodeOrder, retainedBytes);
	}

private:
	template <typename T>
	static unsigned long long VectorCapacityBytes(const std::vector<T> &value)
	{
		return static_cast<unsigned long long>(value.capacity()) * sizeof(T);
	}

	template <typename T>
	static void ReleaseCapacity(std::vector<T> &value,
		unsigned long long &retainedBytes)
	{
		if (retainedBytes <= MAX_RETAINED_FLUSH_WORKSPACE_BYTES)
			return;
		const unsigned long long capacityBytes = VectorCapacityBytes(value);
		if (capacityBytes == 0)
			return;
		std::vector<T> empty;
		value.swap(empty);
		retainedBytes -= capacityBytes;
	}
};

struct FlushScope
{
	explicit FlushScope(bool &activeFlag) : active(activeFlag)
	{
		active = true;
	}
	~FlushScope()
	{
		active = false;
	}
	bool &active;
};

#if defined(RTS_NATIVE_SORTING_TESTS)
unsigned int g_nativeSortingLastFlushScratchAllocationCount = 0;
unsigned int g_nativeSortingLastFlushPreparedGrowthCount = 0;
unsigned long long g_nativeSortingLastFlushWorkspaceCapacityBytes = 0;
unsigned long long g_nativeSortingLastRetryOrderBytes = 0;
unsigned long long g_nativeSortingLastOffsetInitializations = 0;
unsigned long long g_nativeSortingLastOffsetResets = 0;
bool g_nativeSortingFormerPreparationReference = false;
unsigned int g_nativeSortingLastParallelBatches = 0;
unsigned int g_nativeSortingLastSerialDepthBatches = 0;
bool g_nativeSortingPrimeWorkspaceTrim = false;
unsigned long long g_nativeSortingPreTrimCapacityBytes = 0;
unsigned long long g_nativeSortingIndependentPreTrimCapacityBytes = 0;
unsigned long long g_nativeSortingPreTrimDescriptorBytes = 0;
unsigned long long g_nativeSortingPreTrimNodeMapBytes = 0;
unsigned long long g_nativeSortingPostTrimDescriptorBytes = 0;
unsigned long long g_nativeSortingPostTrimNodeMapBytes = 0;
bool g_nativeSortingFormerDrawReserveReference = false;
unsigned long long g_nativeSortingPreTrimDrawBytes = 0;
unsigned long long g_nativeSortingPostTrimDrawBytes = 0;

// An independent inventory makes omission of either new vector from product
// RetainedCapacityBytes observable, rather than trusting that same helper twice.
unsigned long long TestWorkspaceCapacityInventory(const FlushWorkspace &workspace)
{
	return static_cast<unsigned long long>(workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor) +
		static_cast<unsigned long long>(workspace.preparationNodes.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.prepared.capacity()) * sizeof(rts::SortingTriangleOutput) +
		static_cast<unsigned long long>(workspace.nodes.capacity()) * sizeof(SortedNode) +
		static_cast<unsigned long long>(workspace.positiveNodes.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.nodeOrder.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.triangles.capacity()) * sizeof(SortedTriangle) +
		static_cast<unsigned long long>(workspace.compact.capacity()) * sizeof(CompactTriangle) +
		static_cast<unsigned long long>(workspace.chunkVertices.capacity()) * sizeof(unsigned char) +
		static_cast<unsigned long long>(workspace.chunkIndices.capacity()) * sizeof(unsigned short) +
		static_cast<unsigned long long>(workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
		static_cast<unsigned long long>(workspace.runs.capacity()) * sizeof(NativeSortedRun) +
		static_cast<unsigned long long>(workspace.formerDrawStates.capacity()) * sizeof(LegacyLogicalState) +
		static_cast<unsigned long long>(workspace.packedSources.capacity()) * sizeof(PackedSource) +
		static_cast<unsigned long long>(workspace.touchedSubmissionIndexes.capacity()) * sizeof(size_t);
}

#endif

class FlushWorkspaceScope
{
public:
	FlushWorkspaceScope(FlushWorkspace &workspace, std::vector<SortedTriangle> &retryOrder,
		const size_t &acknowledged)
		: workspace(workspace), retryOrder(retryOrder), acknowledged(acknowledged)
	{
		this->workspace.Clear();
		if (!retryOrder.empty())
			workspace.triangles.swap(retryOrder);
	}

	~FlushWorkspaceScope()
	{
		// Only a partially emitted cohort owns a live permutation between calls.
		// Transfer its allocation before trimming scratch, including on exceptions.
		// After a full acknowledgement with an error, only retirement is pending.
		// A partial compact submission must resume through the ordinary
		// packer at the original permutation. Capacity was reserved before
		// any sink call, so this exception path cannot allocate.
		if (acknowledged && acknowledged < workspace.compact.size())
			for (const CompactTriangle &t : workspace.compact)
				workspace.triangles.push_back({t.submissionIndex, t.firstIndex, t.depth});
		if (acknowledged != 0 && acknowledged < workspace.triangles.size())
			retryOrder.swap(workspace.triangles);
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastRetryOrderBytes = static_cast<unsigned long long>(
			retryOrder.capacity()) * sizeof(SortedTriangle);
		g_nativeSortingPreTrimCapacityBytes = workspace.RetainedCapacityBytes();
		g_nativeSortingPreTrimDrawBytes = static_cast<unsigned long long>(
			workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
			static_cast<unsigned long long>(workspace.runs.capacity()) * sizeof(NativeSortedRun) +
			static_cast<unsigned long long>(workspace.formerDrawStates.capacity()) * sizeof(LegacyLogicalState);
		g_nativeSortingIndependentPreTrimCapacityBytes = TestWorkspaceCapacityInventory(workspace);
		g_nativeSortingPreTrimDescriptorBytes = static_cast<unsigned long long>(
			workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor);
		g_nativeSortingPreTrimNodeMapBytes = static_cast<unsigned long long>(
			workspace.preparationNodes.capacity()) * sizeof(size_t);
#endif
		workspace.Clear();
		workspace.TrimToRetainedCapacityBudget();
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastFlushWorkspaceCapacityBytes =
			workspace.RetainedCapacityBytes();
		g_nativeSortingPostTrimDrawBytes = static_cast<unsigned long long>(
			workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
			static_cast<unsigned long long>(workspace.runs.capacity()) * sizeof(NativeSortedRun) +
			static_cast<unsigned long long>(workspace.formerDrawStates.capacity()) * sizeof(LegacyLogicalState);
		g_nativeSortingPostTrimDescriptorBytes = static_cast<unsigned long long>(
			workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor);
		g_nativeSortingPostTrimNodeMapBytes = static_cast<unsigned long long>(
			workspace.preparationNodes.capacity()) * sizeof(size_t);
#endif
	}

private:
	FlushWorkspace &workspace;
	std::vector<SortedTriangle> &retryOrder;
	const size_t &acknowledged;
};

bool IsFiniteFloat(float value)
{
	return _finite(value) != 0;
}

bool IsByteCountValid(unsigned int count, unsigned int stride,
	size_t *required)
{
	if (required == 0 || stride == 0)
		return false;
	if (static_cast<size_t>(count) >
		std::numeric_limits<size_t>::max() / stride)
		return false;
	*required = static_cast<size_t>(count) * stride;
	return true;
}

bool ReadFloat(const std::vector<unsigned char> &bytes, size_t offset,
	float *value)
{
	if (value == 0 || offset > bytes.size() || bytes.size() - offset <
		sizeof(float))
		return false;
	memcpy(value, &bytes[offset], sizeof(*value));
	return true;
}

void MultiplySortingMatrices(const RenderMatrix4 &left,
	const RenderMatrix4 &right, float *result)
{
	for (unsigned int row = 0; row < 4; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
		{
			result[row * 4 + column] =
				left.values[row * 4 + 0] * right.values[0 * 4 + column] +
				left.values[row * 4 + 1] * right.values[1 * 4 + column] +
				left.values[row * 4 + 2] * right.values[2 * 4 + column] +
				left.values[row * 4 + 3] * right.values[3 * 4 + column];
		}
	}
}

bool IsFiniteMatrix(const float *matrix)
{
	for (unsigned int index = 0; index < 16; ++index)
	{
		if (!IsFiniteFloat(matrix[index]))
			return false;
	}
	return true;
}

float TransformDepth(const float *matrix, float x, float y, float z)
{
	return x * matrix[0 * 4 + 2] + y * matrix[1 * 4 + 2] +
		z * matrix[2 * 4 + 2] + matrix[3 * 4 + 2];
}

bool ValidateSubmission(const NativeDrawPacket &packet,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, const GameBoundingSphere *sphere,
	size_t *requiredVertexBytes, size_t *requiredIndexBytes)
{
	if (!IsByteCountValid(packet.vertexCount, packet.vertexStride,
		requiredVertexBytes) ||
		!IsByteCountValid(packet.indexCount,
			static_cast<unsigned int>(sizeof(unsigned short)),
			requiredIndexBytes))
		return false;
	if (packet.vertexStride < sizeof(float) * 3 || packet.vertexCount == 0 ||
		packet.indexCount == 0 || (packet.indexCount % 3) != 0 ||
		packet.vertexCount > MAX_SORTING_VERTEX_COUNT ||
		packet.minimumVertexIndex > MAX_SORTING_VERTEX_COUNT ||
		packet.vertexCount > 65536U - packet.minimumVertexIndex ||
		!packet.indexed || packet.indexFormat != RENDER_FORMAT_R16_UINT ||
		packet.vertexLayout.stride != packet.vertexStride ||
		packet.vertexLayout.elementCount > RenderVertexLayout::MAX_ELEMENT_COUNT ||
		packet.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		vertexData == 0 || indexData == 0 || vertexBytes < *requiredVertexBytes ||
		indexBytes < *requiredIndexBytes)
		return false;
	if (sphere != 0 && (!IsFiniteFloat(sphere->centerX) ||
		!IsFiniteFloat(sphere->centerY) || !IsFiniteFloat(sphere->centerZ) ||
		!IsFiniteFloat(sphere->radius) || sphere->radius < 0.0f))
		return false;
	return true;
}

#if defined(RTS_NATIVE_SORTING_TESTS)
struct FormerRetirementSubmission : SortedSubmission
{
	size_t insertionOrder = 0;
	std::vector<unsigned char> submittedTriangles;
};

bool HasPendingTriangles(const FormerRetirementSubmission &submission)
{
	for (size_t index = 0; index < submission.submittedTriangles.size(); ++index)
	{
		if (!submission.submittedTriangles[index])
			return true;
	}
	return false;
}

// Retained for the existing retirement-helper assertions. Product retirement
// now removes only a whole completed cohort so tie-sort input stays intact.
struct CompletedSubmissionPredicate
{
	bool operator()(const FormerRetirementSubmission &submission) const
	{
		return !HasPendingTriangles(submission);
	}
};

void RetireCompletedSubmissions(std::vector<FormerRetirementSubmission> &submissions)
{
	// remove_if preserves the relative order of pending submissions and moves
	// survivors only once; erasing the tail releases completed submissions.
	const std::vector<FormerRetirementSubmission>::iterator pendingEnd =
		std::remove_if(submissions.begin(), submissions.end(),
			CompletedSubmissionPredicate());
	submissions.erase(pendingEnd, submissions.end());
}
#endif

struct SortedNodeDepthDescending
{
	explicit SortedNodeDepthDescending(
		const std::vector<SortedNode> &sourceNodes) : nodes(&sourceNodes) {}

	bool operator()(size_t leftIndex, size_t rightIndex) const
	{
		return (*nodes)[leftIndex].centerDepth >
			(*nodes)[rightIndex].centerDepth;
	}

	const std::vector<SortedNode> *nodes;
};

bool ValidateSourceIndices(const SortedSubmission &submission)
{
	// Reserve proved a byte-exact prefix whose largest index is
	// vertexCount - 1 and whose minimum is zero. Its source cannot mutate.
	if (submission.indices.data() == quadIndices.values)
		return true;
	const unsigned int minimum = submission.packet->minimumVertexIndex;
	const unsigned int vertexCount = submission.vertexCount;
	for (size_t index = 0; index < submission.indices.size(); ++index)
	{
		const unsigned int value = submission.indices[index];
		if (value < minimum || value >= minimum + vertexCount)
			return false;
	}
	return true;
}

#if defined(RTS_NATIVE_SORTING_TESTS)
// Independent oracle: former per-submission preparation from parent
// 0d0138f82c7d567eca57f86c1625f168e042e211. Do not route this through
// aggregate batching, its descriptors/node map, or pointer-derived identity.
RenderResult AppendFormerPreparedTriangles(const SortedSubmission &submission,
	size_t submissionIndex, const float *matrix,
	rts::SortingTriangleScratchLease &scratch,
	std::vector<rts::SortingTriangleOutput> &prepared,
	std::vector<SortedTriangle> &triangles)
{
	if (!ValidateSourceIndices(submission))
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "former-source-indices", submissionIndex, submission.indices.size(), submission.packet->minimumVertexIndex, submission.vertexCount);

	const unsigned int triangleCount =
		static_cast<unsigned int>(submission.indices.size()) / 3U;
	const unsigned int minimum = submission.packet->minimumVertexIndex;
	const unsigned int stride = submission.packet->vertexStride;
	const bool commonZ = matrix[0 * 4 + 2] == 0.0f &&
		matrix[1 * 4 + 2] == 0.0f && matrix[3 * 4 + 2] == 0.0f &&
		matrix[2 * 4 + 2] == 1.0f;

	rts::SortingTriangleOptions options;
	options.parallel = true;
	for (unsigned int batchStart = 0; batchStart < triangleCount; )
	{
		rts::frame_timing::Scope descriptorTiming(rts::frame_timing::RendererSortingDescriptorScratch);
		const unsigned int batchCount = std::min(
			MAX_SORTING_TRIANGLES_PER_KERNEL_CALL, triangleCount - batchStart);
		if (batchCount == 0)
			break;
		if (!scratch.prepare(1, batchCount, options.maximumScratchBytes))
			return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");

		rts::SortingTriangleDescriptor descriptor;
		descriptor.vertices = submission.vertices.data();
		descriptor.vertexStrideBytes = stride;
		descriptor.indices = submission.indices.data() +
			static_cast<size_t>(batchStart) * 3;
		descriptor.minVertexIndex = static_cast<unsigned short>(minimum);
		descriptor.vertexCount = static_cast<unsigned short>(
			submission.vertexCount);
		descriptor.polygonCount = static_cast<unsigned short>(batchCount);
		descriptor.vertexOffset = 0;
		descriptor.outputOffset = 0;
		descriptor.nodeIndex = 0;
		descriptor.zX = matrix[0 * 4 + 2];
		descriptor.zY = matrix[1 * 4 + 2];
		descriptor.zZ = matrix[2 * 4 + 2];
		descriptor.zTranslation = matrix[3 * 4 + 2];
		descriptor.commonZ = commonZ ? 1U : 0U;

		if (prepared.size() < batchCount)
		{
			const bool growsCapacity = prepared.capacity() < batchCount;
			prepared.resize(batchCount);
			if (growsCapacity)
				++g_nativeSortingLastFlushPreparedGrowthCount;
		}
		descriptorTiming.finish();
		rts::frame_timing::Scope kernelTiming(rts::frame_timing::RendererSortingKernel);
		rts::producer_cpu::Scope cpu_kernelTiming(rts::producer_cpu::SortingKernel);
		rts::SortingTriangleMetrics metrics;
		rts::SortingTriangleResult result = rts::PrepareSortingTriangles(
			&descriptor, 1, batchCount, prepared.data(), scratch.outputs(),
			options, &metrics);
		if (result == rts::SORTING_TRIANGLE_SERIAL_FALLBACK)
		{
			// The parallel call has fenced all accepted jobs before returning.
			// Reuse the same owner-thread scratch storage for the reference loop.
			options.parallel = false;
			result = rts::PrepareSortingTriangles(&descriptor, 1, batchCount,
				prepared.data(), scratch.outputs(), options, &metrics);
			options.parallel = true;
		}
		kernelTiming.finish();
		cpu_kernelTiming.finish();
		if (!rts::SortingTriangleCompleted(result))
			return sorted_diag::NoteFailure(result == rts::SORTING_TRIANGLE_INVALID_INPUT ?
				RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_FAILED, __FUNCTION__, __LINE__,
				"former-kernel-result", static_cast<uint64_t>(result), 1, batchCount,
				metrics.submittedJobs, metrics.completedJobs, metrics.workerThreadsUsed);
		rts::frame_timing::Scope expansionTiming(rts::frame_timing::RendererSortingOutputExpansion);

		for (unsigned int local = 0; local < batchCount; ++local)
		{
			const unsigned int sourceTriangle = batchStart + local;
			if (!IsFiniteFloat(prepared[local].z))
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "former-output-depth", submissionIndex, sourceTriangle, batchCount);
			SortedTriangle triangle;
			triangle.submissionIndex = submissionIndex;
			triangle.firstIndex = sourceTriangle * 3U;
			triangle.depth = prepared[local].z;
			triangles.push_back(triangle);
		}
		batchStart += batchCount;
	}
	return RENDER_RESULT_OK;
}
#endif

#if defined(RTS_NATIVE_SORTING_TESTS)
int g_nativeSortingStreamMode = -1;
unsigned g_nativeSortingStreamBatches = 0, g_nativeSortingStreamFallbacks = 0;
unsigned g_nativeSortingAlternateMatrixHits = 0;
#endif

bool UseSortedStream()
{
#if defined(_M_X64) || defined(__x86_64__)
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingStreamMode >= 0) return g_nativeSortingStreamMode != 0;
#endif
	static const bool enabled = [] {
		const char *setting = rts::performance::Option("RTS_SORTED_STREAM");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
#else
	return false;
#endif
}

#if defined(_M_X64) || defined(__x86_64__)
float CapturedDepth(const unsigned char *vertex)
{
	float z;
	memcpy(&z, vertex + 2 * sizeof(float), sizeof(z));
	return z;
}

bool FiniteDepth(float depth)
{
	static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == sizeof(unsigned));
	unsigned bits;
	memcpy(&bits, &depth, sizeof(bits));
	return (bits & 0x7f800000U) != 0x7f800000U;
}

// The compact probe validates and sizes the entire output before the first
// record. No growth checks or pointers into a resizable queue during emission.
struct CompactWriter
{
	CompactTriangle *next;
	CompactTriangle *end;
	void push_back(CompactTriangle value) { *next++ = value; }
};

// One or two quads, in index order (abc, cea). Distinct corner Zs are legal.
// Keep both additions and the divide in single precision in each lane.
template<unsigned Quads>
inline bool WriteQuadDepths(__m128 ac, __m128 be, unsigned source, unsigned offset,
	CompactWriter &out)
{
	static_assert(Quads == 1 || Quads == 2);
	const __m128 ca = _mm_shuffle_ps(ac, ac, _MM_SHUFFLE(2, 3, 0, 1));
	const __m128 z = _mm_div_ps(_mm_add_ps(_mm_add_ps(ac, be), ca), _mm_set1_ps(3.0f));
	const __m128i exponent = _mm_set1_epi32(0x7f800000);
	const __m128i bits = _mm_and_si128(_mm_castps_si128(z), exponent);
	if (_mm_movemask_epi8(_mm_cmpeq_epi32(bits, exponent))) return false;

	// The canonical index view has at most 512 quads and the single
	// descriptor batch has at most 4096 sources. Both tags fit exactly.
	static_assert(std::endian::native == std::endian::little &&
		offsetof(CompactTriangle, submissionIndex) == 4 && offsetof(CompactTriangle, firstIndex) == 6);
	static_assert(QuadIndices::MaxQuads * 6 <= 32767 && rts::SORTING_TRIANGLE_MAX_DESCRIPTORS <= 32767);
	const __m128i tags = _mm_add_epi32(_mm_set1_epi32(static_cast<int>((offset << 16) | source)),
		_mm_setr_epi32(0, 3 << 16, 6 << 16, 9 << 16));
	const __m128i lo = _mm_unpacklo_epi32(_mm_castps_si128(z), tags);
	memcpy(out.next, &lo, sizeof(lo));
	if constexpr (Quads == 2)
	{
		const __m128i hi = _mm_unpackhi_epi32(_mm_castps_si128(z), tags);
		memcpy(out.next + 2, &hi, sizeof(hi));
#if defined(RTS_NATIVE_SORTING_TESTS)
		++g_nativeSortingCompactBlocks;
#endif
	}
	out.next += Quads * 2;
	return true;
}

inline bool WriteQuadPair(const unsigned char *v, unsigned source, unsigned offset,
	CompactWriter &out)
{
	constexpr unsigned stride = QuadIndices::VertexStride;
	const __m128 ac = _mm_setr_ps(CapturedDepth(v), CapturedDepth(v + 2 * stride),
		CapturedDepth(v + 4 * stride), CapturedDepth(v + 6 * stride));
	const __m128 be = _mm_setr_ps(CapturedDepth(v + stride), CapturedDepth(v + 3 * stride),
		CapturedDepth(v + 5 * stride), CapturedDepth(v + 7 * stride));
	return WriteQuadDepths<2>(ac, be, source, offset, out);
}

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
inline bool WriteCapturedCorners(const unsigned char *corners, unsigned quads,
	unsigned source, CompactWriter &out)
{
	unsigned q = 0;
	for (; q + 2 <= quads; q += 2, corners += 32)
	{
		__m128 first, second;
		memcpy(&first, corners, sizeof(first));
		memcpy(&second, corners + sizeof(first), sizeof(second));
		if (!WriteQuadDepths<2>(_mm_movelh_ps(first, second), _mm_movehl_ps(second, first),
			source, q * 6, out)) return false;
	}
	if (q == quads) return true;
	// Duplicate the last quad within the register. No speculative read of
	// another emitter, and no new exceptions from unused lanes.
	__m128 last;
	memcpy(&last, corners, sizeof(last));
	return WriteQuadDepths<1>(_mm_movelh_ps(last, last), _mm_movehl_ps(last, last),
		source, q * 6, out);
}
#endif

// Serial camera-space batches already own validated source ranges. Emit the
// final records without materializing two SortingTriangleOutput arrays. Keep
// the kernel's exact addition order for both triangles, even on canonical
// quads. Capturing a quad index prefix proves nothing about its four Zs.
template<class Output>
bool StreamSource(const SortedSubmission &source, const SortedNode &node, unsigned first,
	unsigned count, bool commonZ, Output &out)
{
	if constexpr (std::is_same_v<Output, CompactWriter>)
		if (count > static_cast<size_t>(out.end - out.next)) return false;
	const size_t index = node.submissionIndex;
	const unsigned short *indices = source.indices.data() + first;
	if (commonZ && indices == quadIndices.values && !(count % 2))
	{
		const unsigned char *v = source.vertices.data();
		constexpr unsigned stride = QuadIndices::VertexStride;
		unsigned i = 0;
		if constexpr (std::is_same_v<Output, CompactWriter>)
			for (; i + 4 <= count; i += 4, v += 8 * stride)
				if (!WriteQuadPair(v, static_cast<unsigned>(index), i * 3, out)) return false;
		for (; i < count; i += 2, v += 4 * stride)
		{
			const float a = CapturedDepth(v), b = CapturedDepth(v + stride);
			const float c = CapturedDepth(v + 2 * stride), e = CapturedDepth(v + 3 * stride);
			const float left = (a + b + c) / 3.0f;
			const float right = (c + e + a) / 3.0f;
			if (!FiniteDepth(left) || !FiniteDepth(right)) return false;
			out.push_back({index, i * 3, left});
			out.push_back({index, i * 3 + 3, right});
		}
		return true;
	}

	// Other emitters can share this descriptor batch. ValidateSourceIndices
	// checked every R16 entry before this loop, including narrowed views.
	const size_t stride = source.packet->vertexStride;
	const unsigned minimum = source.packet->minimumVertexIndex;
	for (unsigned i = 0; i < count; ++i)
	{
		const unsigned short *tri = indices + 3 * i;
		const auto *a = source.vertices.data() + (tri[0] - minimum) * stride;
		const auto *b = source.vertices.data() + (tri[1] - minimum) * stride;
		const auto *c = source.vertices.data() + (tri[2] - minimum) * stride;
		float depth;
		if (commonZ)
			depth = (CapturedDepth(a) + CapturedDepth(b) + CapturedDepth(c)) / 3.0f;
		else
		{
			float x[3], y[3], z[3];
			memcpy(x, a, sizeof(x));
			memcpy(y, b, sizeof(y));
			memcpy(z, c, sizeof(z));
			depth = (node.zX * (x[0] + y[0] + z[0]) +
				node.zY * (x[1] + y[1] + z[1]) +
				node.zZ * (x[2] + y[2] + z[2])) / 3.0f + node.zTranslation;
		}
		if (!FiniteDepth(depth)) return false;
		out.push_back({index, first + 3 * i, depth});
	}
	return true;
}

bool StreamPreparedTriangles(const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, unsigned count)
{
	auto &out = workspace.triangles;
	if (out.empty()) out.reserve(count);
	for (const auto &d : workspace.preparationDescriptors)
	{
		const SortedNode &node = workspace.nodes[workspace.preparationNodes[d.nodeIndex]];
		const SortedSubmission &source = submissions[node.submissionIndex];
		const unsigned first = static_cast<unsigned>(d.indices - source.indices.data());
		if (!StreamSource(source, node, first, d.polygonCount, d.commonZ != 0, out))
			return false;
	}
	return true;
}
#endif

// The descriptor and triangle ceilings bound each synchronous preparation call,
// independent of cohort size. Source bytes and transforms stay owner-owned and
// immutable until the kernel has fenced; output and scratch are separate arenas.
RenderResult AppendPreparedTriangleBatches(
	const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, rts::SortingTriangleScratchLease &scratch)
{
	std::vector<rts::SortingTriangleDescriptor> &descriptors =
		workspace.preparationDescriptors;
	std::vector<size_t> &preparationNodes = workspace.preparationNodes;
	std::vector<rts::SortingTriangleOutput> &prepared = workspace.prepared;
	rts::SortingTriangleOptions options;
	options.parallel = true;
	unsigned int descriptorLimit = rts::SORTING_TRIANGLE_MAX_DESCRIPTORS;
	size_t order = 0;
	unsigned int sourceStart = 0;
	while (order < workspace.nodeOrder.size())
	{
		rts::frame_timing::Scope descriptorTiming(rts::frame_timing::RendererSortingDescriptorScratch);
		descriptors.clear();
		preparationNodes.clear();
		unsigned int batchCount = 0;
		unsigned int commonDepthCount = 0;
		while (order < workspace.nodeOrder.size() &&
			descriptors.size() < descriptorLimit &&
			batchCount < MAX_SORTING_TRIANGLES_PER_KERNEL_CALL)
		{
			const size_t nodeIndex = workspace.nodeOrder[order];
			const SortedNode &node = workspace.nodes[nodeIndex];
			const SortedSubmission &submission = submissions[node.submissionIndex];
			if (sourceStart == 0 && !ValidateSourceIndices(submission))
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "source-indices", node.submissionIndex, submission.indices.size(), submission.packet->minimumVertexIndex, submission.vertexCount, submission.vertices.size(), sourceStart);
			const unsigned int triangleCount = static_cast<unsigned int>(submission.indices.size()) / 3U;
			const unsigned int count = std::min(triangleCount - sourceStart,
				MAX_SORTING_TRIANGLES_PER_KERNEL_CALL - batchCount);
			rts::SortingTriangleDescriptor descriptor;
			descriptor.vertices = submission.vertices.data();
			descriptor.vertexStrideBytes = submission.packet->vertexStride;
			descriptor.indices = submission.indices.data() +
				static_cast<size_t>(sourceStart) * 3;
			descriptor.minVertexIndex = static_cast<unsigned short>(
				submission.packet->minimumVertexIndex);
			descriptor.vertexCount = static_cast<unsigned short>(
				submission.vertexCount);
			descriptor.polygonCount = static_cast<unsigned short>(count);
			descriptor.vertexOffset = 0;
			descriptor.outputOffset = batchCount;
			// The kernel's output identity is ushort, so use the bounded batch
			// ordinal rather than the potentially unbounded cohort node index.
			descriptor.nodeIndex = static_cast<unsigned int>(descriptors.size());
			descriptor.zX = node.zX;
			descriptor.zY = node.zY;
			descriptor.zZ = node.zZ;
			descriptor.zTranslation = node.zTranslation;
			descriptor.commonZ = descriptor.zX == 0.0f && descriptor.zY == 0.0f &&
				descriptor.zTranslation == 0.0f && descriptor.zZ == 1.0f ? 1U : 0U;
			if (descriptor.commonZ)
				commonDepthCount += count;
			descriptors.push_back(descriptor);
			preparationNodes.push_back(nodeIndex);
			batchCount += count;
			sourceStart += count;
			if (sourceStart == triangleCount)
			{
				++order;
				sourceStart = 0;
			}
		}
		const unsigned int descriptorCount = static_cast<unsigned int>(descriptors.size());
		// Preserve the parallel threshold and its cancellation/fence policy.
		options.parallel = batchCount >= 16384U || commonDepthCount * 2U < batchCount;
#if defined(_M_X64) || defined(__x86_64__)
		if (!options.parallel && batchCount >= 128 && UseSortedStream())
		{
			const unsigned saved = _mm_getcsr();
			if ((saved & _MM_MASK_MASK) == _MM_MASK_MASK)
			{
				descriptorTiming.finish();
				rts::frame_timing::Scope timing(rts::frame_timing::RendererSortingKernel);
				rts::producer_cpu::Scope cpu(rts::producer_cpu::SortingKernel);
				const size_t start = workspace.triangles.size();
				if (StreamPreparedTriangles(submissions, workspace, batchCount))
				{
#if defined(RTS_NATIVE_SORTING_TESTS)
					++g_nativeSortingStreamBatches;
					++g_nativeSortingLastSerialDepthBatches;
#endif
					continue;
				}
				// Reproduce the ordinary failure and diagnostic snapshot, including
				// the original descriptor offsets and batch-local output indices.
				workspace.triangles.resize(start);
				_mm_setcsr(saved);
#if defined(RTS_NATIVE_SORTING_TESTS)
				++g_nativeSortingStreamFallbacks;
#endif
			}
		}
#endif
		if (!scratch.prepare(descriptorCount, batchCount, options.maximumScratchBytes))
			return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
		if (prepared.size() < batchCount)
		{
			const bool growsCapacity = prepared.capacity() < batchCount;
			prepared.resize(batchCount);
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (growsCapacity)
				++g_nativeSortingLastFlushPreparedGrowthCount;
#endif
		}
		rts::SortingTriangleMetrics metrics;
		descriptorTiming.finish();
		rts::frame_timing::Scope kernelTiming(rts::frame_timing::RendererSortingKernel);
		rts::producer_cpu::Scope cpu_kernelTiming(rts::producer_cpu::SortingKernel);
		rts::SortingTriangleResult result = rts::PrepareSortingTriangles(
			descriptors.data(), descriptorCount, batchCount, prepared.data(),
			scratch.outputs(), options, &metrics);
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (result == rts::SORTING_TRIANGLE_PARALLEL)
			++g_nativeSortingLastParallelBatches;
		if (!options.parallel && result == rts::SORTING_TRIANGLE_SERIAL)
			++g_nativeSortingLastSerialDepthBatches;
#endif
		if (result == rts::SORTING_TRIANGLE_SERIAL_FALLBACK)
		{
			// All accepted worker jobs have drained before this result. Keep
			// descriptors/source/output alive and rerun the identical serial kernel.
			const bool parallel = options.parallel;
			options.parallel = false;
			result = rts::PrepareSortingTriangles(descriptors.data(), descriptorCount,
				batchCount, prepared.data(), scratch.outputs(), options, &metrics);
			options.parallel = parallel;
		}
		kernelTiming.finish();
		cpu_kernelTiming.finish();
		if (!rts::SortingTriangleCompleted(result))
			return sorted_diag::NoteFailure(result == rts::SORTING_TRIANGLE_INVALID_INPUT ?
				RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_FAILED, __FUNCTION__, __LINE__,
				"kernel-result", static_cast<uint64_t>(result), descriptorCount, batchCount,
				metrics.submittedJobs, metrics.completedJobs, metrics.workerThreadsUsed);
		rts::frame_timing::Scope expansionTiming(rts::frame_timing::RendererSortingOutputExpansion);
		for (unsigned int descriptorIndex = 0; descriptorIndex < descriptorCount;
			++descriptorIndex)
		{
			const rts::SortingTriangleDescriptor &descriptor = descriptors[descriptorIndex];
			const size_t submissionIndex = workspace.nodes[
				preparationNodes[descriptorIndex]].submissionIndex;
			const SortedSubmission &submission = submissions[submissionIndex];
			const unsigned int firstIndex = static_cast<unsigned int>(
				descriptor.indices - submission.indices.data());
			for (unsigned int local = 0; local < descriptor.polygonCount; ++local)
			{
				const rts::SortingTriangleOutput &output = prepared[descriptor.outputOffset + local];
				if (!IsFiniteFloat(output.z))
				{
					const unsigned int firstTriangle = firstIndex / 3U;
					// Latch exactly the existing origin first. Disabled/already-latched
					// traces perform no additional geometry reads or depth arithmetic.
					sorted_diag::Origin *origin = sorted_diag::ActiveOrigin();
					const bool alreadyPresent = origin != 0 && origin->present;
					const RenderResult failure = sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "output-depth", submissionIndex, descriptorIndex, local, descriptor.outputOffset, descriptor.polygonCount, firstTriangle);
					if (!alreadyPresent && origin != 0 && origin->present)
					{
						sorted_diag::DepthSnapshot &depth = origin->depth;
						memset(&depth, 0, sizeof(depth));
						depth.present = true;
						depth.stride = descriptor.vertexStrideBytes;
						depth.minimum = descriptor.minVertexIndex;
						depth.vertexCount = descriptor.vertexCount;
						depth.vertexFormat = static_cast<unsigned int>(submission.packet->vertexFormat);
						depth.vertexHandleIndex = submission.packet->vertexBuffer.index();
						depth.vertexHandleGeneration = submission.packet->vertexBuffer.generation();
						depth.indexHandleIndex = submission.packet->indexBuffer.index();
						depth.indexHandleGeneration = submission.packet->indexBuffer.generation();
						depth.shaderBits = submission.state->pipeline.shaderBits;
						depth.layoutCount = submission.packet->vertexLayout.elementCount;
						depth.preTransformed = submission.packet->vertexLayout.preTransformed ? 1U : 0U;
						for (unsigned int element = 0; element < depth.layoutCount &&
							element < RenderVertexLayout::MAX_ELEMENT_COUNT; ++element)
						{
							const RenderVertexElement &value = submission.packet->vertexLayout.elements[element];
							depth.layoutSemantic[element] = static_cast<unsigned int>(value.semantic);
							depth.layoutIndex[element] = value.semanticIndex;
							depth.layoutFormat[element] = static_cast<unsigned int>(value.format);
							depth.layoutOffset[element] = value.byteOffset;
						}
						depth.commonZ = descriptor.commonZ;
						memcpy(&depth.zBits[0], &descriptor.zX, sizeof(float));
						memcpy(&depth.zBits[1], &descriptor.zY, sizeof(float));
						memcpy(&depth.zBits[2], &descriptor.zZ, sizeof(float));
						memcpy(&depth.zBits[3], &descriptor.zTranslation, sizeof(float));
						depth.kernelResult = static_cast<unsigned int>(result);
						depth.batchCount = batchCount;
						depth.descriptorCount = descriptorCount;
						depth.submittedJobs = metrics.submittedJobs;
						depth.completedJobs = metrics.completedJobs;
						depth.workerThreadsUsed = metrics.workerThreadsUsed;
						depth.scratchOutputCount = scratch.outputCount();
						depth.scratchCapacityBytes = scratch.capacityBytes();
						depth.outputAddress = reinterpret_cast<size_t>(prepared.data());
						depth.outputCount = prepared.size();
						depth.scratchAddress = reinterpret_cast<size_t>(scratch.outputs());
						depth.descriptorAddress = reinterpret_cast<size_t>(descriptors.data());
						depth.outputSlot = static_cast<size_t>(descriptor.outputOffset) + local;
						if (depth.outputSlot < prepared.size() && depth.outputSlot < batchCount)
						{
							depth.bounds |= 16U;
							depth.outputIndices[0] = output.tri.i;
							depth.outputIndices[1] = output.tri.j;
							depth.outputIndices[2] = output.tri.k;
							depth.outputNode = output.idx;
							memcpy(&depth.outputZ, &output.z, sizeof(float));
						}
						const size_t triangle = static_cast<size_t>(firstTriangle) + local;
						if (triangle <= static_cast<size_t>(-1) / 3)
							sorted_diag::ReadDepthSource(depth, submission.vertices.data(),
								submission.vertices.size(), submission.indices.data(),
								submission.indices.size(), triangle * 3);
					}
					return failure;
				}
				SortedTriangle triangle;
				triangle.submissionIndex = submissionIndex;
				triangle.firstIndex = firstIndex + local * 3U;
				triangle.depth = output.z;
				workspace.triangles.push_back(triangle);
			}
		}
	}
	return RENDER_RESULT_OK;
}

#if defined(RTS_NATIVE_SORTING_TESTS)
int g_nativeSortingCohortMode = -1;
unsigned int g_nativeSortingPartitionJobs = 0;
#endif

bool UseSortWorker()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingCohortMode >= 0) return g_nativeSortingCohortMode != 0;
#endif
	// The worker join is independently measurable. A busy worker pool must
	// not turn a queue encoding optimization into an unbounded frame wait.
	static const bool enabled = [] {
		const char *setting = getenv("RTS_SORTED_WORKER");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
}

bool UseSortedCohort()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingCohortMode >= 0) return g_nativeSortingCohortMode != 0;
#endif
	static const bool enabled = [] {
		const char *setting = rts::performance::Option("RTS_SORTED_COHORT");
		return setting && !strcmp(setting, "1");
	}();
	return enabled;
}

#if defined(_M_X64) || defined(__x86_64__)
// Only the sort records cross the job boundary. No pass pins, staging
// pages, callback targets or mutable renderer fields are borrowed.
struct PartitionResult
{
	bool finished = false;
	unsigned exceptions = 0;
};

class SortPartitionJob final : public rts::Job
{
public:
	// Like SortingTriangleJob, allocation and destruction can occur on
	// different threads. Stay outside the game's object pools.
	static void *operator new(size_t size, const std::nothrow_t &) noexcept { return malloc(size); }
	static void operator delete(void *ptr) noexcept { free(ptr); }
	static void operator delete(void *ptr, const std::nothrow_t &) noexcept { free(ptr); }

	SortPartitionJob(SortedTriangle *begin, SortedTriangle *end,
		unsigned mode, PartitionResult &result)
		: m_begin(begin), m_end(end), m_mode(mode), m_result(result) {}

	void execute(rts::JobContext &context) override
	{
		if (context.isCancellationRequested()) return;
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingCohortMode == 2) { context.fail(); return; }
#endif
		// Even comparisons of finite depths can depend on denormal handling.
		const unsigned saved = _mm_getcsr();
		_mm_setcsr(m_mode);
		Sort(m_begin, m_end);
		m_result.exceptions = _mm_getcsr() & _MM_EXCEPT_MASK;
		_mm_setcsr(saved);
		m_result.finished = true;
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingCohortMode == 3) context.fail();
#endif
	}

private:
	SortedTriangle *m_begin, *m_end;
	unsigned m_mode;
	PartitionResult &m_result;
};
#endif

void SortCohort(SortedTriangle *begin, SortedTriangle *end, bool enabled)
{
#if defined(_M_X64) || defined(__x86_64__)
	if (enabled && end - begin >= 4096 && UseSortWorker() && rts::UseParallelPipelines() &&
		(_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
	{
		rts::JobSystem &jobs = rts::JobSystem::instance();
		if (!jobs.isWorkerThread() && jobs.isRunning() && jobs.workerCount() > 1)
		{
			SortedTriangle *pivot = PartitionTriangles(begin, end);
			// The producer handles the larger child directly. Dispatch only
			// when enough work remains on both sides to cover the handoff.
			SortedTriangle *local = begin, *localEnd = pivot;
			SortedTriangle *remote = pivot + 1, *remoteEnd = end;
			if (localEnd - local < remoteEnd - remote)
			{
				std::swap(local, remote);
				std::swap(localEnd, remoteEnd);
			}
			if (remoteEnd - remote >= 1024)
			{
				rts::producer_cpu::Scope dispatch(rts::producer_cpu::SortDispatch);
				rts::JobGroup group = jobs.createGroup();
				PartitionResult result;
				auto *job = group.isValid() ? new (std::nothrow) SortPartitionJob(
					remote, remoteEnd, _mm_getcsr() & ~_MM_EXCEPT_MASK, result) : nullptr;
				if (job)
				{
					const auto handle = jobs.trySubmit(job, rts::JOB_PRIORITY_FRAME_CRITICAL, group);
					if (handle.isValid())
					{
						dispatch.finish();
						Sort(local, localEnd);
						rts::producer_cpu::Scope join(rts::producer_cpu::SortJoin);
						// Keep the workspace private until this child has stopped.
						// A helping wait can execute unrelated callbacks into Flush.
						// The handle also fences teardown if the timed wait throws.
						try
						{
							while (!handle.isComplete() && !jobs.waitWithoutOwnerHelp(group, 2)) {}
						}
						catch (...)
						{
							while (!handle.isComplete()) _mm_pause();
						}
						join.finish();
						// A cancellation may race a completed job. Re-sorting
						// a finished child would permute equal depths again.
						if (!result.finished) Sort(remote, remoteEnd);
						else if (result.exceptions) _mm_setcsr(_mm_getcsr() | result.exceptions);
#if defined(RTS_NATIVE_SORTING_TESTS)
						++g_nativeSortingPartitionJobs;
#endif
						return;
					}
					delete job;
				}
			}
			// The pivot has already moved. Never restart the whole range.
			Sort(remote, remoteEnd);
			Sort(local, localEnd);
			return;
		}
	}
#else
	(void)enabled;
#endif
	Sort(begin, end);
}

bool SameChunkGeometry(const NativeDrawPacket &left,
	const NativeDrawPacket &right)
{
	const RenderVertexLayout &a = left.vertexLayout;
	const RenderVertexLayout &b = right.vertexLayout;
	if (left.vertexStride != right.vertexStride ||
		left.vertexFormat != right.vertexFormat ||
		left.topology != right.topology ||
		left.indexFormat != right.indexFormat ||
		a.stride != b.stride || a.elementCount != b.elementCount ||
		a.preTransformed != b.preTransformed)
		return false;
	for (unsigned int index = 0; index < a.elementCount; ++index)
	{
		if (a.elements[index].semantic != b.elements[index].semantic ||
			a.elements[index].semanticIndex != b.elements[index].semanticIndex ||
			a.elements[index].format != b.elements[index].format ||
			a.elements[index].byteOffset != b.elements[index].byteOffset)
			return false;
	}
	return true;
}

bool SameFloatBits(const float &left, const float &right)
{
	return memcmp(&left, &right, sizeof(left)) == 0;
}

bool SameRenderFloat4(const RenderFloat4 &left, const RenderFloat4 &right)
{
	return SameFloatBits(left.x, right.x) &&
		SameFloatBits(left.y, right.y) &&
		SameFloatBits(left.z, right.z) &&
		SameFloatBits(left.w, right.w);
}

bool SameRenderMatrix4(const RenderMatrix4 &left, const RenderMatrix4 &right)
{
	return memcmp(left.values, right.values, sizeof(left.values)) == 0;
}

bool SameLegacyBlendState(const LegacyBlendState &left,
	const LegacyBlendState &right)
{
	return left.blendEnable == right.blendEnable &&
		left.sourceColor == right.sourceColor &&
		left.destinationColor == right.destinationColor &&
		left.colorOperation == right.colorOperation &&
		left.sourceAlpha == right.sourceAlpha &&
		left.destinationAlpha == right.destinationAlpha &&
		left.alphaOperation == right.alphaOperation &&
		left.colorWriteMask == right.colorWriteMask;
}

bool SameLegacyDepthStencilState(const LegacyDepthStencilState &left,
	const LegacyDepthStencilState &right)
{
	return left.depthEnable == right.depthEnable &&
		left.depthWrite == right.depthWrite &&
		left.depthFunction == right.depthFunction &&
		left.stencilEnable == right.stencilEnable &&
		left.stencilReadMask == right.stencilReadMask &&
		left.stencilWriteMask == right.stencilWriteMask &&
		left.stencilReference == right.stencilReference &&
		left.stencilFunction == right.stencilFunction &&
		left.stencilFail == right.stencilFail &&
		left.stencilDepthFail == right.stencilDepthFail &&
		left.stencilPass == right.stencilPass;
}

bool SameLegacyRasterizerState(const LegacyRasterizerState &left,
	const LegacyRasterizerState &right)
{
	return left.fillMode == right.fillMode &&
		left.cullMode == right.cullMode &&
		left.frontCounterClockwise == right.frontCounterClockwise &&
		left.scissorEnable == right.scissorEnable &&
		left.depthBias == right.depthBias &&
		SameFloatBits(left.slopeScaledDepthBias, right.slopeScaledDepthBias);
}

bool SameLegacySamplerState(const LegacySamplerState &left,
	const LegacySamplerState &right)
{
	return left.addressU == right.addressU &&
		left.addressV == right.addressV &&
		left.addressW == right.addressW &&
		left.minification == right.minification &&
		left.magnification == right.magnification &&
		left.mipmapping == right.mipmapping &&
		left.maximumAnisotropy == right.maximumAnisotropy &&
		left.maximumMipLevel == right.maximumMipLevel &&
		SameFloatBits(left.mipLodBias, right.mipLodBias) &&
		SameRenderFloat4(left.borderColor, right.borderColor);
}

bool SameLegacyTextureStageState(const LegacyTextureStageState &left,
	const LegacyTextureStageState &right)
{
	return left.colorOperation == right.colorOperation &&
		left.colorArgument0 == right.colorArgument0 &&
		left.colorArgument1 == right.colorArgument1 &&
		left.colorArgument2 == right.colorArgument2 &&
		left.alphaOperation == right.alphaOperation &&
		left.alphaArgument0 == right.alphaArgument0 &&
		left.alphaArgument1 == right.alphaArgument1 &&
		left.alphaArgument2 == right.alphaArgument2 &&
		left.colorArgument0Complement == right.colorArgument0Complement &&
		left.colorArgument0AlphaReplicate == right.colorArgument0AlphaReplicate &&
		left.colorArgument1Complement == right.colorArgument1Complement &&
		left.colorArgument1AlphaReplicate == right.colorArgument1AlphaReplicate &&
		left.colorArgument2Complement == right.colorArgument2Complement &&
		left.colorArgument2AlphaReplicate == right.colorArgument2AlphaReplicate &&
		left.alphaArgument0Complement == right.alphaArgument0Complement &&
		left.alphaArgument0AlphaReplicate == right.alphaArgument0AlphaReplicate &&
		left.alphaArgument1Complement == right.alphaArgument1Complement &&
		left.alphaArgument1AlphaReplicate == right.alphaArgument1AlphaReplicate &&
		left.alphaArgument2Complement == right.alphaArgument2Complement &&
		left.alphaArgument2AlphaReplicate == right.alphaArgument2AlphaReplicate &&
		left.resultArgument == right.resultArgument &&
		left.textureCoordinateIndex == right.textureCoordinateIndex &&
		left.cameraSpacePosition == right.cameraSpacePosition &&
		left.cameraSpaceNormal == right.cameraSpaceNormal &&
		left.cameraSpaceReflectionVector == right.cameraSpaceReflectionVector &&
		left.textureTransformEnable == right.textureTransformEnable &&
		left.projectedCoordinates == right.projectedCoordinates &&
		left.textureTransformCount == right.textureTransformCount &&
		SameFloatBits(left.bumpEnvironmentMatrix00,
			right.bumpEnvironmentMatrix00) &&
		SameFloatBits(left.bumpEnvironmentMatrix01,
			right.bumpEnvironmentMatrix01) &&
		SameFloatBits(left.bumpEnvironmentMatrix10,
			right.bumpEnvironmentMatrix10) &&
		SameFloatBits(left.bumpEnvironmentMatrix11,
			right.bumpEnvironmentMatrix11) &&
		SameFloatBits(left.bumpEnvironmentLuminanceScale,
			right.bumpEnvironmentLuminanceScale) &&
		SameFloatBits(left.bumpEnvironmentLuminanceOffset,
			right.bumpEnvironmentLuminanceOffset) &&
		SameLegacySamplerState(left.sampler, right.sampler);
}

bool SameLegacyPipelineState(const LegacyPipelineState &left,
	const LegacyPipelineState &right)
{
	if (left.shaderBits != right.shaderBits ||
		left.pixelProgram != right.pixelProgram ||
		left.vertexProgram != right.vertexProgram ||
		!SameLegacyBlendState(left.blend, right.blend) ||
		!SameLegacyDepthStencilState(left.depthStencil, right.depthStencil) ||
		!SameLegacyRasterizerState(left.rasterizer, right.rasterizer) ||
		left.fogMode != right.fogMode ||
		left.rangeFogEnable != right.rangeFogEnable ||
		left.secondaryGradientEnable != right.secondaryGradientEnable ||
		left.nPatchEnable != right.nPatchEnable ||
		left.lightingEnable != right.lightingEnable ||
		left.normalizeNormals != right.normalizeNormals ||
		left.alphaTestEnable != right.alphaTestEnable ||
		left.alphaFunction != right.alphaFunction ||
		left.alphaReference != right.alphaReference ||
		left.textureFactor != right.textureFactor ||
		left.clipPlaneEnableMask != right.clipPlaneEnableMask ||
		left.ambientMaterialSource != right.ambientMaterialSource ||
		left.diffuseMaterialSource != right.diffuseMaterialSource ||
		left.emissiveMaterialSource != right.emissiveMaterialSource ||
		left.specularMaterialSource != right.specularMaterialSource)
		return false;
	// A byte match proves equality, including the exact bits of every float.
	// A mismatch may be padding, so retain the full field comparison below.
	static_assert(std::is_trivially_copyable<LegacyTextureStageState>::value,
		"Texture stages are value snapshots");
	if (memcmp(left.textureStages, right.textureStages, sizeof(left.textureStages)) == 0)
		return true;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (!SameLegacyTextureStageState(left.textureStages[stage],
			right.textureStages[stage]))
			return false;
	}
	return true;
}

bool SameLegacyMaterialState(const LegacyMaterialState &left,
	const LegacyMaterialState &right)
{
	return SameRenderFloat4(left.diffuse, right.diffuse) &&
		SameRenderFloat4(left.ambient, right.ambient) &&
		SameRenderFloat4(left.specular, right.specular) &&
		SameRenderFloat4(left.emissive, right.emissive) &&
		SameFloatBits(left.specularPower, right.specularPower);
}

bool SameLegacyLightState(const LegacyLightState &left,
	const LegacyLightState &right)
{
	return left.enabled == right.enabled && left.type == right.type &&
		SameRenderFloat4(left.diffuse, right.diffuse) &&
		SameRenderFloat4(left.specular, right.specular) &&
		SameRenderFloat4(left.ambient, right.ambient) &&
		SameRenderFloat4(left.position, right.position) &&
		SameRenderFloat4(left.direction, right.direction) &&
		SameFloatBits(left.range, right.range) &&
		SameFloatBits(left.falloff, right.falloff) &&
		SameFloatBits(left.attenuation0, right.attenuation0) &&
		SameFloatBits(left.attenuation1, right.attenuation1) &&
		SameFloatBits(left.attenuation2, right.attenuation2) &&
		SameFloatBits(left.theta, right.theta) &&
		SameFloatBits(left.phi, right.phi);
}

bool SameLegacyFogConstants(const LegacyFogConstants &left,
	const LegacyFogConstants &right)
{
	return left.enabled == right.enabled &&
		SameRenderFloat4(left.color, right.color) &&
		SameFloatBits(left.start, right.start) &&
		SameFloatBits(left.end, right.end) &&
		SameFloatBits(left.density, right.density);
}

bool SameLegacyFixedFunctionConstants(
	const LegacyFixedFunctionConstants &left,
	const LegacyFixedFunctionConstants &right)
{
	if (!SameRenderMatrix4(left.world, right.world) ||
		!SameRenderMatrix4(left.view, right.view) ||
		!SameRenderMatrix4(left.projection, right.projection) ||
		!SameLegacyMaterialState(left.material, right.material) ||
		!SameLegacyFogConstants(left.fog, right.fog) ||
		!SameRenderFloat4(left.globalAmbient, right.globalAmbient))
		return false;
	// Compare only dense float arrays. Preserve signed zero and NaN payloads
	// without incorporating structure padding into binding equality.
	static_assert(sizeof(RenderMatrix4) == 16 * sizeof(float), "Dense matrix required");
	static_assert(sizeof(RenderFloat4) == 4 * sizeof(float), "Dense float4 required");
	if (memcmp(left.textureTransforms, right.textureTransforms,
		sizeof(left.textureTransforms)) != 0)
		return false;
	for (unsigned int light = 0; light < LEGACY_LIGHT_COUNT; ++light)
	{
		if (!SameLegacyLightState(left.lights[light], right.lights[light]))
			return false;
	}
	return memcmp(left.clipPlanes, right.clipPlanes, sizeof(left.clipPlanes)) == 0 &&
		memcmp(left.vertexShaderConstants, right.vertexShaderConstants,
			sizeof(left.vertexShaderConstants)) == 0 &&
		memcmp(left.pixelShaderConstants, right.pixelShaderConstants,
			sizeof(left.pixelShaderConstants)) == 0;
}

bool SameLegacyLogicalState(const LegacyLogicalState &left,
	const LegacyLogicalState &right)
{
	return left.texturePresenceMask == right.texturePresenceMask &&
		SameLegacyPipelineState(left.pipeline, right.pipeline) &&
		SameLegacyFixedFunctionConstants(left.constants, right.constants);
}

bool SameSortedDrawBindings(const SortedSubmission &left,
	const SortedSubmission &right)
{
	if (left.packet == right.packet && left.state == right.state)
		return true;
	if (left.packet->texturePresenceMask != right.packet->texturePresenceMask)
		return false;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (left.packet->textures[stage] != right.packet->textures[stage])
			return false;
	}
	// Both sources passed SameChunkGeometry against the same chunk packet.
	return left.state == right.state || SameLegacyLogicalState(*left.state, *right.state);
}

// Many different emitters can use exactly the same immutable state,
// texture handles and declaration. Their normalized packets differ only in
// the four per-run fields overwritten by Resolve. A chunk-local index keeps
// the sink's hot packet set small even for thousands of interleaved sources.
struct ChunkPackets
{
	static constexpr size_t Capacity = 128;
	unsigned short slots[Capacity] = {}; // 1-based. Collisions only cost a miss.
	const NativeDrawPacket *templates[Capacity] = {};

	unsigned short Resolve(std::vector<NativeSortedDraw> &draws,
		const SortedSubmission &submission)
	{
		const NativeDrawPacket &packet = *submission.packet;
		const unsigned int bits = submission.state->pipeline.shaderBits;
		const unsigned int key = (bits ^ (bits >> 11) ^ packet.textures[0].index()) % Capacity;
		unsigned short &slot = slots[key];
		if (slot)
		{
			const NativeSortedDraw &candidate = draws[slot - 1];
			// SameChunkGeometry already proved stride, vertex/index formats,
			// topology and active layout. Preserve even inactive declaration
			// entries for compatibility sinks that inspect the packet.
			if (&candidate.state == submission.state.get())
			{
				if (templates[key] == &packet ||
					(candidate.packet.texturePresenceMask == packet.texturePresenceMask &&
					 !memcmp(candidate.packet.textures, packet.textures, sizeof(packet.textures)) &&
					 !memcmp(candidate.packet.vertexLayout.elements, packet.vertexLayout.elements,
						sizeof(packet.vertexLayout.elements))))
					return static_cast<unsigned short>(slot - 1);
			}
		}
		draws.emplace_back(*submission.state, packet);
		NativeDrawPacket &normalized = draws.back().packet;
		normalized.vertexBuffer = GpuHandle();
		normalized.indexBuffer = GpuHandle();
		normalized.indexOffset = 0;
		normalized.startVertex = 0;
		normalized.vertexCount = submission.vertexCount;
		normalized.indexCount = static_cast<unsigned int>(submission.indices.size());
		normalized.minimumVertexIndex = 0;
		normalized.baseVertex = 0;
		normalized.indexed = true;
		templates[key] = &packet;
		slot = static_cast<unsigned short>(draws.size());
		return static_cast<unsigned short>(slot - 1);
	}
};

void AppendPackedDraw(FlushWorkspace &workspace,
	const std::vector<SortedSubmission> &submissions, size_t cohortStart,
	const DrawRun &run, size_t endTriangle, ChunkPackets &packets)
{
	PackedSource &source = workspace.packedSources[run.firstSubmissionIndex - cohortStart];
	if (source.packetSlot == PackedSource::NoPacket)
		source.packetSlot = packets.Resolve(workspace.draws, submissions[run.firstSubmissionIndex]);
	workspace.runs.push_back({source.packetSlot, run.vertexOffset, run.vertexCount,
		static_cast<unsigned int>(run.firstTriangle * 3),
		static_cast<unsigned int>((endTriangle - run.firstTriangle) * 3)});
}

// This path is valid only when the old packer would produce exactly one
// chunk. For fixed-function sprites there is no vertex-ID input. Rebase every
// corner to the captured vertex array, bind its start once, and retain the
// same run boundaries, first-source bindings and index/acknowledgement order.
template<bool CacheLayouts = false, class CheckSource>
std::span<const unsigned char> ValidatePackedSources(
	std::span<const unsigned char> captured, const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, CheckSource checkSource, PackStatistics *stats = nullptr)
{
	const size_t sourceCount = workspace.packedSources.size();
	if (captured.empty() || !sourceCount) return {};
	size_t bytes = 0;
	unsigned vertices = 0;
	const NativeDrawPacket *first = submissions[0].packet;
	// The same pinned packet often backs many warm emitter calls. Only
	// reuse a geometry proof within this callback-free immutable traversal.
	const NativeDrawPacket *verified[128] = {};
	unsigned hits = 0;
	const auto matches = [&](const NativeDrawPacket *packet) {
		if (packet == first) return true;
		if constexpr (CacheLayouts)
		{
			auto &slot = verified[(reinterpret_cast<size_t>(packet) >> 6) & 127U];
			if (slot == packet) { ++hits; return true; }
			if (!SameChunkGeometry(*packet, *first)) return false;
			slot = packet;
			return true;
		}
		return SameChunkGeometry(*packet, *first);
	};
	for (size_t i = 0; i < sourceCount; ++i)
	{
		const SortedSubmission &s = submissions[i];
		if (s.vertices.size() > captured.size() - bytes ||
			s.vertices.data() != captured.data() + bytes ||
			s.vertexCount > MAX_SORTING_VERTEX_CAPACITY - vertices)
			return {};
		// This dense pass always starts at zero. A borrowed row's owner
		// already passed exactly these state and layout checks here.
		if (s.bindingDistance && s.bindingDistance <= i)
			++hits;
		else if (s.state->pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			s.state->pipeline.nPatchEnable || !matches(s.packet))
			return {};
		if (!checkSource(i, s)) return {};
		// The fallback still sees an unassigned vertexOffset in every slot.
		workspace.packedSources[i].vertexBase = vertices;
		vertices += s.vertexCount;
		bytes += s.vertices.size();
	}

	if constexpr (CacheLayouts)
	{
		stats->layoutHits += hits;
#if defined(RTS_NATIVE_SORTING_TESTS) && defined(RTS_HAS_NATIVE_POINT_KEYS)
		rts::point::testLayouts += hits;
#endif
	}
	return captured.first(bytes);
}

#if defined(_M_X64) || defined(__x86_64__)
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
// A declined compact preparation still takes the ordinary descriptor path.
// Both arrays were reserved for every source before folding. Expand backwards
// so no yet-unread node can be overwritten and keep the original stable splice.
void ExpandQuadNodes(FlushWorkspace &workspace, const std::vector<SortedSubmission> &submissions,
	size_t sourceCount, size_t splice)
{
	auto &nodes = workspace.nodes;
	auto &spheres = workspace.positiveNodes;
	auto &order = workspace.nodeOrder;
	for (auto &ordinal : spheres) ordinal = nodes[ordinal].submissionIndex;
	size_t remaining = nodes.size();
	nodes.resize(sourceCount);
	for (size_t i = sourceCount; i-- > 0; )
	{
		if (remaining && nodes[remaining - 1].submissionIndex == i)
			nodes[i] = nodes[--remaining];
		else
			nodes[i] = {i, 0.f, 0.f, 0.f, 1.f, 0.f};
	}
	order.clear();
	order.insert(order.end(), spheres.begin(), spheres.begin() + splice);
	for (size_t i = 0; i < sourceCount; ++i)
		if (!submissions[i].hasSphere) order.push_back(i);
	order.insert(order.end(), spheres.begin() + splice, spheres.end());
}
#endif

// Enter only for one whole, serial descriptor batch and one packed upload.
// The ordinary preparation still owns parallelism, diagnostic origins and
// any rejected source. No callback or acknowledgement occurs during probing.
std::span<const unsigned char> PrepareCompactSprites(
	const GeometryCache &geometry, const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, size_t sourceCount, bool cohortEnabled, [[maybe_unused]] PackStatistics &stats)
{
	const auto captured = geometry.CapturedVertices();
	const unsigned saved = _mm_getcsr();
	if ((saved & _MM_MASK_MASK) != _MM_MASK_MASK || captured.empty() ||
		sourceCount > rts::SORTING_TRIANGLE_MAX_DESCRIPTORS)
		return {};

	const auto commonZ = [](const SortedNode &n) {
		return n.zX == 0.0f && n.zY == 0.0f && n.zTranslation == 0.0f && n.zZ == 1.0f;
	};
	// Validate every original source in queue order. One ordering node can
	// cover several consecutive quads, but each binding and base is distinct.
	rts::frame_timing::Scope descriptorTiming(rts::frame_timing::RendererSortingDescriptorScratch);
	size_t count = 0, common = 0;
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	const bool folded = sourceCount != workspace.nodes.size();
	size_t nextNode = 0;
#endif
	workspace.packedSources.resize(sourceCount);
	const auto validate = [&](size_t index, const SortedSubmission &source) {
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		if (folded)
		{
			if (source.depthOffset)
			{
				if (!index || !submissions[index - 1].depthOffset) ++nextNode;
				// Warm admission already proved the exact canonical prefix.
				const unsigned n = source.vertexCount / 2;
				count += n;
				common += n;
				return count < 16384;
			}
			index = nextNode++;
		}
#endif
		const size_t n = source.indices.size() / 3;
		count += n;
		if (count >= 16384 || !ValidateSourceIndices(source)) return false;
		if (commonZ(workspace.nodes[index])) common += n;
		return true;
	};
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	const auto corners = geometry.CapturedCorners();
#endif
	const auto vertices =
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		(geometry.pointKeys || !corners.empty()) ?
			ValidatePackedSources<true>(captured, submissions, workspace, validate, &stats) :
#endif
		ValidatePackedSources(captured, submissions, workspace, validate);
	if (vertices.empty() || count < 128 || 2 * common < count ||
		(cohortEnabled && count >= 4096 && UseSortWorker()))
	{
		_mm_setcsr(saved);
		return {};
	}

	// Reserve both arrays before any command can be admitted. The wider
	// array stays empty unless a failure needs a persistent retry order.
	workspace.triangles.reserve(count);
	try { workspace.compact.reserve(count); }
	catch (const std::bad_alloc &) { _mm_setcsr(saved); return {}; }
	descriptorTiming.finish();
	rts::frame_timing::Scope timing(rts::frame_timing::RendererSortingKernel);
	rts::producer_cpu::Scope cpu(rts::producer_cpu::SortingKernel);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	// BuildKeys proves only precision can be raised. If it is not already
	// sticky, keep the ordinary kernel so even the final status bits match.
	const auto *page = (saved & _MM_EXCEPT_INEXACT) ? geometry.pointKeys.get() : nullptr;
	unsigned reused = 0, streamed = 0;
#endif
	const auto emit = [&](auto &out) {
		for (size_t ordinal : workspace.nodeOrder)
		{
			const auto &node = workspace.nodes[ordinal];
			const auto &s = submissions[node.submissionIndex];
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
			if constexpr (std::is_same_v<decltype(out), CompactWriter &>)
			{
				if (folded && s.depthOffset)
				{
					// The next node in *storage* order ends this run. Source tags
					// remain queue-relative even after sphere insertion and sorting.
					const size_t end = ordinal + 1 < workspace.nodes.size() ?
						workspace.nodes[ordinal + 1].submissionIndex : sourceCount;
					for (size_t index = node.submissionIndex; index < end; ++index)
					{
						const auto &part = submissions[index];
						const unsigned first = part.depthOffset - 1U;
						const unsigned quads = part.vertexCount / 4U;
						if (first >= corners.size() / sizeof(__m128) ||
							quads > corners.size() / sizeof(__m128) - first ||
							quads * 2U > static_cast<size_t>(out.end - out.next) ||
							!WriteCapturedCorners(corners.data() + first * sizeof(__m128), quads,
								static_cast<unsigned>(index), out)) return false;
						streamed += quads * 2U;
					}
					continue;
				}
			}
#endif
			const auto n = static_cast<unsigned>(s.indices.size() / 3);
			const bool identity = commonZ(node);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
			if (s.depthOffset && identity && n && s.indices.data() == quadIndices.values && !(n % 2))
			{
				const unsigned first = s.depthOffset - 1U;
				if constexpr (std::is_same_v<decltype(out), CompactWriter &>)
				{
					if (n > static_cast<size_t>(out.end - out.next)) return false;
					if (first + n / 2 <= corners.size() / sizeof(__m128))
					{
						if (!WriteCapturedCorners(corners.data() + first * sizeof(__m128), n / 2,
							static_cast<unsigned>(node.submissionIndex), out)) return false;
						streamed += n;
						continue;
					}
				}
				const auto *keys = page && first + n / 2 <= page->used ? page->entries + first : nullptr;
				if (keys && keys->controls == (saved & ~_MM_EXCEPT_MASK))
				{
					// Only the two depths are precomputed. Issue source
					// and corner tags here, after the sphere splice and
					// any prior retirement have fixed their final order.
					for (unsigned q = 0; q < n / 2; ++q)
					{
						out.push_back({node.submissionIndex, q * 6, keys[q].left});
						out.push_back({node.submissionIndex, q * 6 + 3, keys[q].right});
					}
					reused += n;
					continue;
				}
			}
#endif
			if (!StreamSource(s, node, 0, n, identity, out)) return false;
		}
		return true;
	};
	// nodeOrder visits every validated source once. Each iteration emits
	// exactly its validated count or fails before the sort can see a prefix.
	const bool fast = UseSortedCompact();
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	if (folded && !fast) { _mm_setcsr(saved); return {}; }
#endif
	bool complete;
	if (fast)
	{
		workspace.compact.resize(count);
		CompactWriter writer{workspace.compact.data(), workspace.compact.data() + count};
		complete = emit(writer) && writer.next == writer.end;
	}
	else complete = emit(workspace.compact);
	if (!complete)
	{
		workspace.compact.clear();
		_mm_setcsr(saved);
		return {};
	}
#if defined(RTS_NATIVE_SORTING_TESTS)
	++g_nativeSortingCompactCohorts;
	++g_nativeSortingLastSerialDepthBatches;
#endif
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	stats.keyTriangles += reused;
	stats.cornerTriangles += streamed;
#if defined(RTS_NATIVE_SORTING_TESTS)
	g_nativeSortingCornerTriangles += streamed;
	rts::point::testReused += reused;
#endif
#endif
	return vertices;
}
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
bool UseDeferredSprites()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	if (g_nativeSortingDeferMode >= 0) return g_nativeSortingDeferMode != 0;
#endif
	// Keep producer admission and ThreadedRenderOptions::deferSprites in sync.
	static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_SORTED_DEFER"));
	return enabled;
}

bool UseDeferredStateInterning()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	return g_nativeSortingInternStates;
#elif defined(_M_ARM64EC)
	return false;
#else
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_SORT_INTERNS"));
	return enabled;
#endif
}

// All representatives belong to this same pinned cohort. Keep the table
// local to one probe, including when its sink clears or reenters the queue.
// Beyond the owner limit, leave the original pointer for the sink to judge.
struct DeferredStateTable
{
	const LegacyLogicalState *states[DeferredSortedSprites::MaxStates];
	unsigned count = 0;

	const LegacyLogicalState *Resolve(const LegacyLogicalState *state, PackStatistics &stats)
	{
		for (unsigned i = 0; i < count; ++i)
		{
			const auto *candidate = states[i];
			if (candidate == state) return state;
			if (candidate->pipeline.shaderBits == state->pipeline.shaderBits &&
				!memcmp(candidate, state, sizeof(*state)))
			{
				++stats.internedStates;
				return candidate;
			}
		}
		if (count < DeferredSortedSprites::MaxStates) states[count++] = state;
		return state;
	}
};

template<bool Intern>
RenderResult TryDeferCompact(NativeSortedGeometrySink &sink, ActiveSortedPass &active,
	std::span<const unsigned char> captured, FlushWorkspace &workspace, bool &accepted,
	PackStatistics &stats)
{
	using Batch = DeferredSortedSprites;
	static_assert(Batch::Stride == QuadIndices::VertexStride);
	const size_t count = workspace.packedSources.size();
	const size_t triangles = workspace.compact.size();
	const unsigned controls = _mm_getcsr();
	if (!count || count > Batch::MaxSources || !triangles || triangles > Batch::MaxTriangles ||
		(controls & _MM_MASK_MASK) != _MM_MASK_MASK)
	{
		++stats.declineInput;
		return RENDER_RESULT_OK;
	}

	// Bounded producer scratch. A hash collision only costs a comparison.
	// Different immutable snapshots can compare equivalent yet have different
	// padding. Keep their exact bytes and identify run boundaries separately.
	Batch::Source sources[Batch::MaxSources];
	Batch::Binding bindings[Batch::MaxBindings];
	DeferredStateTable states;
	unsigned short heads[256] = {}, links[Batch::MaxBindings], originals[Batch::MaxBindings];
	unsigned bindingCount = 0;
	size_t written = 0;
	auto &indices = workspace.chunkIndices;
	indices.resize(triangles * 3);
	const auto resolveBinding = [&](size_t i, const SortedSubmission &source) -> unsigned {
		// The owner was resolved in this same pass. Its binding is final,
		// even when it was itself interned against a different packet.
		if (source.bindingDistance && source.bindingDistance <= i)
		{
#if defined(RTS_NATIVE_SORTING_TESTS)
			++g_nativeSortingBindingAliases;
#endif
			return sources[i - source.bindingDistance].binding;
		}
		const auto &packet = *source.packet;
		const auto bits = source.state->pipeline.shaderBits;
		const auto hash = (bits ^ (bits >> 11) ^ packet.textures[0].index()) & 255U;
		unsigned binding = bindingCount, group = bindingCount;
		for (unsigned link = heads[hash]; link; link = links[link - 1])
		{
			const unsigned candidate = link - 1;
			const auto &original = active.submissions[originals[candidate]];
			if (!SameSortedDrawBindings(original, source)) continue;
			group = bindings[candidate].group;
			if (original.state == source.state)
			{
				binding = candidate;
				break;
			}
			if constexpr (Intern)
			{
				// SameSortedDrawBindings already checked every texture
				// generation and mask. Only a byte match can reuse the image.
				const auto *image = bindings[candidate].state;
				if (image == source.state.get() || !memcmp(image, source.state.get(), sizeof(*image)))
				{
					++stats.internedBindings;
					binding = candidate;
					break;
				}
			}
		}
		if (binding == bindingCount)
		{
			if (bindingCount == Batch::MaxBindings) return bindingCount;
			const auto *state = source.state.get();
			if constexpr (Intern) state = states.Resolve(state, stats);
			bindings[binding] = {state, packet.textures, packet.texturePresenceMask, group};
			originals[binding] = static_cast<unsigned short>(i);
			links[binding] = heads[hash];
			heads[hash] = static_cast<unsigned short>(++bindingCount);
		}
		return binding;
	};
	for (size_t i = 0; i < count; ++i)
	{
		const auto &source = active.submissions[i];
		const unsigned binding = resolveBinding(i, source);
		if (binding == Batch::MaxBindings)
		{
			++stats.declineBindings;
			return RENDER_RESULT_OK;
		}
		const unsigned bias = workspace.packedSources[i].vertexBase - source.packet->minimumVertexIndex;
		if (source.indices.size() > indices.size() - written)
		{
			++stats.declineIndices;
			return RENDER_RESULT_OK;
		}
		sources[i] = {static_cast<unsigned short>(written), static_cast<unsigned short>(source.indices.size()),
			static_cast<unsigned short>(bias), static_cast<unsigned short>(binding)};
		memcpy(indices.data() + written, source.indices.data(), source.indices.size_bytes());
		written += source.indices.size();
	}
	if (written != indices.size())
	{
		++stats.declineIndices;
		return RENDER_RESULT_OK;
	}
	const Batch batch{*active.submissions[0].packet, captured, workspace.compact, {sources, count},
		indices, {bindings, bindingCount}, controls};
	// A late exception is still an acknowledgement when the sink has
	// already committed its packet. Let Flush retire that exact prefix.
	try
	{
		const auto result = sink.TrySubmitNativeDeferredSprites(active.pass, batch, accepted);
		if (!accepted && result == RENDER_RESULT_OK) ++stats.declineSink;
		return result;
	}
	catch (const std::bad_alloc &) { return RENDER_RESULT_OUT_OF_MEMORY; }
	catch (...) { return RENDER_RESULT_FAILED; }
}
#endif

template<class Triangle>
void PackCapturedSprites(const std::vector<Triangle> &triangles,
	std::span<const unsigned char> captured, const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, DrawRun &run, ChunkPackets &packets)
{
	run.vertexOffset = 0;
	run.vertexCount = static_cast<unsigned>(captured.size() / QuadIndices::VertexStride);
	size_t local = 0;
	do
	{
		const size_t index = triangles[local].submissionIndex;
		const SortedSubmission &s = submissions[index];
		PackedSource &source = workspace.packedSources[index];
		if (local)
		{
			if (source.comparedSubmission != run.firstSubmissionIndex)
			{
				source.sameBindings = run.firstSubmissionIndex == index ||
					SameSortedDrawBindings(submissions[run.firstSubmissionIndex], s);
				source.comparedSubmission = run.firstSubmissionIndex;
			}
			if (!source.sameBindings)
			{
				AppendPackedDraw(workspace, submissions, 0, run, local, packets);
				run.firstSubmissionIndex = index;
				run.firstTriangle = local;
			}
		}
		else run.firstSubmissionIndex = index;

		// Every input R16 value was validated before sorting. The complete
		// captured view fits 65536 vertices, including narrowed index ranges.
		const int add = static_cast<int>(source.vertexBase) -
			static_cast<int>(s.packet->minimumVertexIndex);
		do
		{
			const unsigned short *in = s.indices.data() + triangles[local].firstIndex;
			unsigned short *out = workspace.chunkIndices.data() + local * 3;
			out[0] = static_cast<unsigned short>(add + in[0]);
			out[1] = static_cast<unsigned short>(add + in[1]);
			out[2] = static_cast<unsigned short>(add + in[2]);
			++local;
		} while (local < triangles.size() && triangles[local].submissionIndex == index);
	} while (local < triangles.size());
#if defined(RTS_NATIVE_SORTING_TESTS)
	++g_nativeSortingPackedCohorts;
#endif
}

RenderResult SubmitChunk(NativeSortedGeometrySink &sink,
	std::vector<NativeSortedDraw> &sources, const std::vector<NativeSortedRun> &draws,
	size_t triangleCount,
	size_t chunkOffset, const NativeSortedPass &pass,
	size_t cohortStart, size_t cohortSize,
	size_t &acknowledgedCohortStart, size_t &acknowledgedCohortSize,
	size_t &acknowledgedTriangleCount,
	std::span<const unsigned char> vertices,
	const std::vector<unsigned short> &indices)
{
	// A layout split can end the chunk early. Only publish its written prefix.
	const size_t indexCount = triangleCount * 3;
	if (draws.empty() || draws.size() > triangleCount || sources.empty() ||
		sources.size() > draws.size() || vertices.empty() ||
		indices.size() < indexCount ||
		draws.back().startIndex + draws.back().indexCount != indexCount)
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-preflight", draws.size(), triangleCount, vertices.size(), indices.size() * sizeof(unsigned short), chunkOffset, cohortSize);
	unsigned int submittedDrawCount = 0;
	rts::frame_timing::Scope sinkTiming(rts::frame_timing::RendererSortingSink);
	rts::producer_cpu::Scope cpu_sinkTiming(rts::producer_cpu::SortingSink);
	const NativeSortedBatch batch(sources.data(), static_cast<unsigned int>(sources.size()),
		draws.data(), static_cast<unsigned int>(draws.size()));
	const RenderResult result = sink.SubmitNativeSortedPassRuns(pass, batch,
		vertices.data(), vertices.size(), indices.data(),
		indexCount * sizeof(unsigned short), &submittedDrawCount);
	sinkTiming.finish();
	cpu_sinkTiming.finish();
	if (submittedDrawCount > draws.size())
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "over-acknowledgement", draws.size(), submittedDrawCount, chunkOffset, cohortSize);
	// Each run is contiguous, so its endpoint acknowledges every preceding
	// triangle in this chunk and the already acknowledged prefix of the cohort.
	if (submittedDrawCount != 0)
	{
		const NativeSortedRun &last = draws[submittedDrawCount - 1];
		acknowledgedTriangleCount = chunkOffset + (last.startIndex + last.indexCount) / 3U;
		// Seal the original sortable cohort before admitting a retry tail.
		if (acknowledgedCohortSize == 0)
		{
			acknowledgedCohortStart = cohortStart;
			acknowledgedCohortSize = cohortSize;
		}
	}
	if (result != RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "sink-return", draws.size(), submittedDrawCount, vertices.size(), indexCount * sizeof(unsigned short), chunkOffset, cohortSize);
	return submittedDrawCount == draws.size() ? RENDER_RESULT_OK :
		sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "incomplete-acknowledgement", draws.size(), submittedDrawCount, chunkOffset, cohortSize);
}

} // namespace

static bool SameSortedTarget(const rts::render::RenderTargetBinding &a,
	const rts::render::RenderTargetBinding &b)
{
	return a.useBackBufferColor == b.useBackBufferColor &&
		a.useBackBufferDepth == b.useBackBufferDepth &&
		a.hasColor == b.hasColor && a.hasDepth == b.hasDepth &&
		a.color.resource == b.color.resource && a.color.mip == b.color.mip &&
		a.color.arraySlice == b.color.arraySlice &&
		a.depth.resource == b.depth.resource && a.depth.mip == b.depth.mip &&
		a.depth.arraySlice == b.depth.arraySlice;
}

static bool SameCapturedPass(const rts::render::NativeSortedPass &a,
	rts::render::NativeW3DSubmissionSequence identity, const rts::render::RenderTargetBinding &target,
	const rts::render::RenderViewport &viewport)
{
	return a.identity == identity && SameSortedTarget(a.target, target) &&
		a.viewport.x == viewport.x && a.viewport.y == viewport.y &&
		a.viewport.width == viewport.width && a.viewport.height == viewport.height &&
		a.viewport.minimumDepth == viewport.minimumDepth &&
		a.viewport.maximumDepth == viewport.maximumDepth;
}

static bool SameSortedPass(const rts::render::NativeSortedPass &a,
	const rts::render::NativeSortedPass &b)
{
	if (!a.captured || !b.captured)
		return a.captured == b.captured;
	return SameCapturedPass(a, b.identity, b.target, b.viewport);
}

namespace rts
{
namespace render
{

RenderResult NativeSortedGeometrySink::SubmitNativeSortedPassRuns(const NativeSortedPass &pass,
	const NativeSortedBatch &batch, const void *vertexData, size_t vertexBytes,
	const void *indexData, size_t indexBytes, unsigned int *submittedDrawCount)
{
	if (submittedDrawCount) *submittedDrawCount = 0;
	if (!submittedDrawCount || !batch.HasStorage())
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!batch.runs)
		return SubmitNativeSortedPassBatch(pass, batch.sources, batch.drawCount,
			vertexData, vertexBytes, indexData, indexBytes, submittedDrawCount);
	std::vector<NativeSortedDraw> expanded;
	expanded.reserve(batch.drawCount);
	for (unsigned int i = 0; i < batch.drawCount; ++i)
	{
		const NativeSortedDraw *draw = batch.Resolve(i);
		if (!draw) return RENDER_RESULT_INVALID_ARGUMENT;
		expanded.push_back(*draw);
	}
	return SubmitNativeSortedPassBatch(pass, expanded.data(), batch.drawCount,
		vertexData, vertexBytes, indexData, indexBytes, submittedDrawCount);
}

struct NativeSortingRenderer::Impl
{
	SortedDetailsPool detailsPool; // outlives the queue, including destructor callbacks
	std::vector<SortedSubmission> submissions;
	GeometryCache geometryCache;
	PackStatistics packStatistics;
	SortedStateCache stateCache;
	// Indices, never pointers into the growable submissions array. A flush
	// (even a failed one) seals the interval before a sink can append work.
	static constexpr size_t BindingSlots = 64;
	size_t spritePins[BindingSlots] = {};
#ifdef _WIN64
	NativeDrawPacket particlePacket;
	ParticleAdmissionStats particleStats;
	bool particleHeader[BindingSlots] = {}; // valid only when spritePins[slot] is nonzero

	template<bool Streaming>
	bool AppendWarmQuads(size_t saved, const LegacyLogicalState &state,
		const void *vertexData, size_t vertexBytes, unsigned vertexCount, unsigned indexCount)
	{
		const auto id = LegacyBillboardSnapshot::Identity(state);
		const SortedState *held = stateCache.FindBillboard(id);
		if (!held) return false;
		const auto page = geometryCache.WarmQuads(vertexBytes, indexCount);
		if (page.vertices.empty()) return false;

		// No callbacks, allocations or throwing copies from here to publication.
		// Keep one independent source for every emitter, including equal depths.
		const auto &anchor = submissions[saved - 1];
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		const auto offset = geometryCache.CopyWarm(page, vertexData, vertexCount / 4, packStatistics);
#else
		memcpy(page.vertices.data(), vertexData, vertexBytes);
#endif
		if (Streaming && anchor.state == *held)
		{
			// spritePins indexes only owning pass nodes. An appended node
			// borrows its packet until this entire cohort retires, including
			// a partial acknowledgement or reentrant Clear. Its matching
			// state has precisely that lifetime too. Never cache this alias.
			const SortedState borrowed(SortedState{}, held->get());
			submissions.emplace_back(borrowed, anchor.packet, vertexCount, page.vertices, page.indices);
			// Both the exact packet and state point at this anchor's values.
			// A relative distance stays valid when an earlier cohort retires.
			const size_t distance = submissions.size() - saved;
			if (distance <= rts::SORTING_TRIANGLE_MAX_DESCRIPTORS)
				submissions.back().bindingDistance = static_cast<unsigned>(distance);
			++particleStats.borrowedStates;
		}
		else
			submissions.emplace_back(*held, anchor.packet, vertexCount, page.vertices, page.indices);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		submissions.back().depthOffset = offset;
#endif
		geometryCache.Commit(page);
		if constexpr (Streaming) stateCache.Remember(*held, id);
		else stateCache.Remember(submissions.back().state, id);
		++particleStats.appended;
		particleStats.vertices += vertexCount;
		return true;
	}

	// Called after MatchesRetainedTextures, with an unchanged queue revision.
	// Never hold a vector reference across that probe. Every miss falls back
	// at QueueInternal, without reprobing the backend or reacquiring the pins.
	bool TryAppendParticle(size_t saved, const LegacyLogicalState &state,
		const void *vertexData, size_t vertexBytes, const void *indexData, size_t indexBytes)
	{
		const NativeDrawPacket &packet = particlePacket;
		const NativeDrawPacket *header = submissions[saved - 1].packet;
		// The fixed declaration was proved on seeding or on first use of
		// a generic anchor. Even a disabled stage can have distinct invalid
		// handle bits: keep the full image.
		if (submissions.size() == submissions.capacity() ||
			!packet.vertexCount || packet.vertexCount > 4U * QuadIndices::MaxQuads ||
			packet.vertexCount % 4U || packet.indexCount != packet.vertexCount / 4U * 6U ||
			header->texturePresenceMask != packet.texturePresenceMask ||
			memcmp(header->textures, packet.textures, sizeof(packet.textures)) ||
			!vertexData || vertexBytes != packet.vertexCount * QuadIndices::VertexStride ||
			!indexData || indexBytes != packet.indexCount * sizeof(unsigned short) ||
			memcmp(indexData, quadIndices.values, indexBytes))
			return false;
		return AppendWarmQuads<false>(saved, state, vertexData, vertexBytes,
			packet.vertexCount, packet.indexCount);
	}
#endif
	size_t spriteStart = 0; // one-based, as are the entries in spritePins
	unsigned long long spriteRevision = 0;
	void SealSprites()
	{
		spriteStart = 0;
		++spriteRevision;
	}
	FlushWorkspace workspace;
	std::vector<SortedTriangle> retryOrder;
	size_t acknowledgedCohortStart;
	size_t acknowledgedCohortSize;
	size_t acknowledgedTriangleCount;
	bool flushing;
	ActiveSortedPass *activePass = nullptr;
	bool retiringCohort = false;

	// Dropping a final pin can synchronously invoke backend destruction and
	// reenter this sorter. Publish an empty queue first. Reuse the allocation
	// on the common path without ever destroying a pin inside the live vector.
	void DiscardAll()
	{
		std::vector<SortedSubmission> detached;
		detached.swap(submissions);
		detached.clear();
		if (submissions.empty() && submissions.capacity() < detached.capacity())
			submissions.swap(detached);
	}

	bool RetireAcknowledged(size_t first, size_t count)
	{
		retiringCohort = true;
		if (count == submissions.size())
			DiscardAll();
		else
		{
			// A waiting prefix or a tail must stay visible to callbacks. Move
			// each pass out by index so even a growing Queue cannot invalidate
			// the object being destroyed. Clear consumes this entire interval
			// and may be followed by new admissions at the very same indices.
			for (size_t i = first; i < first + count && retiringCohort; ++i)
			{
				if (auto *pass = submissions[i].Pass())
				{
					auto pins = std::move(*pass);
				}
			}
			if (retiringCohort)
				submissions.erase(submissions.begin() + first, submissions.begin() + first + count);
		}
		const bool completed = retiringCohort;
		retiringCohort = false;
		return completed;
	}

	Impl() : submissions(), workspace(),
		acknowledgedCohortStart(0), acknowledgedCohortSize(0),
		acknowledgedTriangleCount(0), flushing(false) {}
};

NativeSortingRenderer::NativeSortingRenderer() : m_impl(new Impl())
{
}

NativeSortingRenderer::~NativeSortingRenderer()
{
	// A backend destroy callback must not see a partially destroyed queue.
	Impl *impl = m_impl;
	m_impl = 0;
	delete impl;
}

RenderResult NativeSortingRenderer::Queue(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, const NativeSortedPass *pass,
	bool awaitMatchingBegin)
{
	if (m_impl)
		m_impl->SealSprites();
	return QueueInternal(state, packet, vertexData, vertexBytes, indexData, indexBytes,
		boundingSphere, pass, awaitMatchingBegin, 0);
}

RenderResult NativeSortingRenderer::Queue(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, NativeSortedPass &&pass,
	bool awaitMatchingBegin)
{
	if (m_impl)
		m_impl->SealSprites();
	return QueueInternal(state, packet, vertexData, vertexBytes, indexData, indexBytes,
		boundingSphere, &pass, awaitMatchingBegin, &pass);
}

#ifdef _WIN64
unsigned long long NativeSortingRenderer::ParticleAppends() const
{
	return m_impl ? m_impl->particleStats.appended : 0;
}

unsigned long long NativeSortingRenderer::ParticleStreams() const
{
	return m_impl ? m_impl->particleStats.streamed : 0;
}

void NativeSortingRenderer::NoteDeferredScratchMiss(bool cold)
{
	// Disjoint subsets of decline_sink. Ignore direct probes outside Flush.
	if (!m_impl || !m_impl->flushing) return;
	auto &stats = m_impl->packStatistics;
	if (cold) ++stats.coldScratch;
	else ++stats.smallScratch;
}

bool NativeSortingRenderer::CanPrepareParticlePacket(unsigned int vertices,
	const void *indices, size_t bytes) const
{
	return m_impl && !m_impl->flushing && vertices &&
		vertices <= 4U * QuadIndices::MaxQuads && vertices % 4U == 0 && indices &&
		bytes == (vertices / 4U) * 6U * sizeof(unsigned short) &&
		!memcmp(indices, quadIndices.values, bytes);
}

const NativeDrawPacket &NativeSortingRenderer::PrepareParticlePacket(
	const NativeDrawPacket &declaration, const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT],
	unsigned int mask, unsigned int vertices)
{
	NativeDrawPacket &packet = m_impl->particlePacket;
	if (!packet.indexed)
	{
		// SortedSpriteDeclaration has exactly one accepted FVF and stride.
		packet = declaration;
		packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
		packet.indexFormat = RENDER_FORMAT_R16_UINT;
		packet.indexed = true;
	}
	memcpy(packet.textures, textures, sizeof(packet.textures));
	packet.texturePresenceMask = mask;
	packet.vertexCount = vertices;
	packet.indexCount = vertices / 4U * 6U;
	++m_impl->particleStats.prepared;
	return packet;
}

#if defined(_M_X64) || defined(__x86_64__)
template<class CheckPins>
static bool ContinueSpriteStream(NativeSortingRenderer::Impl &queue, NativeW3DSubmissionSequence identity,
	const RenderTargetBinding &target, const RenderViewport &viewport, const LegacyLogicalState &state,
	const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT], unsigned int vertices,
	const void *vertexData, CheckPins checkPins)
{
	++queue.particleStats.streamProbes;
	const size_t slot = textures[0].index() % NativeSortingRenderer::Impl::BindingSlots;
	const size_t saved = queue.spritePins[slot];
	if (!queue.spriteStart || !saved || !queue.particleHeader[slot] ||
		queue.submissions.size() == queue.submissions.capacity()) return false;
	const auto &anchor = queue.submissions[saved - 1];
	const auto &pass = *anchor.Pass();
	// particleHeader certifies the full fixed declaration, including
	// inactive elements. Even disabled handles must match byte for byte.
	if (anchor.packet->texturePresenceMask != state.texturePresenceMask ||
		memcmp(anchor.packet->textures, textures, sizeof(textures)) ||
		!SameCapturedPass(pass, identity, target, viewport) || !checkPins(pass))
		return false;
	if (!queue.AppendWarmQuads<true>(saved, state, vertexData,
		vertices * QuadIndices::VertexStride, vertices, vertices / 4U * 6U)) return false;
	// A callback in an outer, ordinary admission must observe this mutation.
	++queue.spriteRevision;
	++queue.particleStats.prepared;
	++queue.particleStats.streamed;
	return true;
}

bool NativeSortingRenderer::TryStreamParticle(const NativeW3DRenderer &renderer,
	const NativeW3DResources &resources, NativeW3DSubmissionSequence identity,
	const RenderTargetBinding &target, const RenderViewport &viewport, const LegacyLogicalState &state,
	const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT], unsigned int vertices, const void *vertexData,
	const ThreadedRenderOwnerView *continued)
{
	return ContinueSpriteStream(*m_impl, identity, target, viewport, state, textures,
		vertices, vertexData, [&](const NativeSortedPass &pass) {
			return resources.MatchesStreamedSprite(renderer, textures, pass.textures, continued);
		});
}

#if defined(RTS_NATIVE_SORTING_TESTS)
void NativeSortingRenderer::TestSeedSpriteStream()
{
	// The CPU fixture supplies the captured pass and a simulated pin result.
	m_impl->submissions.reserve(128);
	const size_t slot = m_impl->submissions.back().packet->textures[0].index() % Impl::BindingSlots;
	m_impl->spriteStart = m_impl->spritePins[slot] = m_impl->submissions.size();
	m_impl->particleHeader[slot] = true;
}

bool NativeSortingRenderer::TestSpriteStream(const NativeSortedPass &pass,
	const LegacyLogicalState &state, const NativeDrawPacket &packet, const void *vertices,
	const void *indices, bool validPins)
{
	return CanPrepareParticlePacket(packet.vertexCount, indices, packet.indexCount * sizeof(unsigned short)) &&
		ContinueSpriteStream(*m_impl, pass.identity, pass.target, pass.viewport, state, packet.textures,
			packet.vertexCount, vertices, [=](const NativeSortedPass &) { return validPins; });
}

unsigned long long NativeSortingRenderer::TestBorrowedStates() const
{
	return m_impl->particleStats.borrowedStates;
}
#endif
#endif
#endif

RenderResult NativeSortingRenderer::QueueBackBufferSprites(NativeW3DResources &resources,
	NativeW3DSubmissionSequence identity, RenderTargetBinding target,
	RenderViewport viewport, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData, size_t vertexBytes,
	const void *indexData, size_t indexBytes, const GameBoundingSphere *boundingSphere)
{
	if (!m_impl || !resources.IsOwnerThread() ||
		!target.useBackBufferColor || !target.useBackBufferDepth)
		return RENDER_RESULT_INVALID_ARGUMENT;
	// Pass identity, target and viewport are entry values. The backend probe
	// may change all three before a miss takes the independent retention path.
	const size_t slot = packet.textures[0].index() % Impl::BindingSlots;
	const unsigned long long revision = ++m_impl->spriteRevision;
	if (m_impl->spriteStart != 0)
	{
		const size_t saved = m_impl->spritePins[slot];
		if (saved != 0)
		{
			const NativeSortedPass &pins = *m_impl->submissions[saved - 1].Pass();
			// The live backend probe can reenter this queue and even replace
			// the same indices. Only borrow the source if it survived intact.
			if (SameCapturedPass(pins, identity, target, viewport) &&
				resources.MatchesRetainedTextures(packet.textures, pins.textures) &&
				revision == m_impl->spriteRevision)
			{
#ifdef _WIN64
				if (&packet == &m_impl->particlePacket && !boundingSphere && !m_impl->flushing)
				{
					// The first emitter for a texture may have established the
					// run via the ordinary path. Prove its fixed declaration once.
					bool &known = m_impl->particleHeader[slot];
					if (!known)
						known = SamePacketExceptCounts(*m_impl->submissions[saved - 1].packet, packet);
					if (known && m_impl->TryAppendParticle(saved, state, vertexData, vertexBytes,
						indexData, indexBytes))
						return RENDER_RESULT_OK;
				}
#endif
				return QueueInternal(state, packet, vertexData, vertexBytes, indexData,
					indexBytes, boundingSphere, nullptr, false, nullptr, saved);
			}
		}
	}

	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = identity;
	pass.target = target;
	pass.viewport = viewport;
	// Keep every sampled or disabled-but-bound stage alive. A missed lookup
	// takes the ordinary owner validation and retention path before admission.
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (packet.textures[stage].isValid())
		{
			const RenderResult retained = resources.RetainTexture(packet.textures[stage],
				&pass.textures[stage]);
			if (retained != RENDER_RESULT_OK)
				return retained;
		}
	}
	const RenderResult result = QueueInternal(state, packet, vertexData, vertexBytes,
		indexData, indexBytes, boundingSphere, &pass, false, &pass);
	if (result == RENDER_RESULT_OK && !m_impl->flushing)
	{
		const size_t count = m_impl->submissions.size();
		const NativeSortedPass &added = *m_impl->submissions.back().Pass();
		if (m_impl->spriteStart == 0 ||
			!SameSortedPass(*m_impl->submissions[m_impl->spriteStart - 1].Pass(), added))
		{
			memset(m_impl->spritePins, 0, sizeof(m_impl->spritePins));
			m_impl->spriteStart = count;
		}
		m_impl->spritePins[slot] = count;
#ifdef _WIN64
		m_impl->particleHeader[slot] = &packet == &m_impl->particlePacket;
#endif
	}
	return result;
}

RenderResult NativeSortingRenderer::QueueInternal(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, const NativeSortedPass *pass,
	bool awaitMatchingBegin, NativeSortedPass *ownedPass, size_t sharedSource)
{
	size_t requiredVertexBytes = 0;
	size_t requiredIndexBytes = 0;
	if (m_impl == 0 || (awaitMatchingBegin && (pass == 0 || !pass->captured)) ||
		!ValidateSubmission(packet, vertexData, vertexBytes,
		indexData, indexBytes, boundingSphere, &requiredVertexBytes,
		&requiredIndexBytes))
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "queue-preflight", packet.vertexCount, packet.indexCount, vertexBytes, indexBytes, packet.vertexStride);

	try
	{
		std::optional<SortedGeometry> geometry;
		const auto page = m_impl->geometryCache.Reserve(packet, requiredVertexBytes,
			indexData, requiredIndexBytes, sharedSource != 0,
			!m_impl->flushing && UseSortedPack());
		if (!page.vertices.empty())
			memcpy(page.vertices.data(), vertexData, requiredVertexBytes);
		else
		{
			geometry.emplace();
			m_impl->geometryCache.Acquire(m_impl->submissions.size(),
				requiredVertexBytes, requiredIndexBytes, *geometry);
			const unsigned char *first = static_cast<const unsigned char *>(vertexData);
			geometry->vertices.assign(first, first + requiredVertexBytes);
			// The source index view need not be aligned for unsigned short.
			geometry->indices.resize(packet.indexCount);
			memcpy(geometry->indices.data(), indexData, requiredIndexBytes);
		}
		// The queue still owns its own immutable copy. The producer token is
		// valid only for the exact leased value during synchronous admission.
		unsigned long long billboardId = 0;
#ifdef _WIN64
		billboardId = LegacyBillboardSnapshot::Identity(state);
#endif
		const NativeDrawPacket *sharedPacket = sharedSource ?
			m_impl->submissions[sharedSource - 1].packet : nullptr;
		const SortedState *held = nullptr;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		// A shared source has passed the live texture probe and revision check.
		// Keep the normal R16 image, sphere and source ordinal. Only borrow an
		// identical binding from its owning pass in this still-open cohort.
		if (sharedSource && boundingSphere && billboardId && page.arenaIndexBegin &&
			m_impl->submissions.size() < m_impl->submissions.capacity() && UseStreakStream())
		{
			++m_impl->particleStats.streakProbes;
			held = m_impl->stateCache.FindBillboard(billboardId);
		}
		if (held && *held == m_impl->submissions[sharedSource - 1].state &&
			SamePacketExceptCounts(*sharedPacket, packet))
		{
			const SortedState borrowed(SortedState{}, held->get());
			m_impl->submissions.emplace_back(borrowed, sharedPacket, packet.vertexCount,
				page.vertices, page.indices);
			const size_t distance = m_impl->submissions.size() - sharedSource;
			if (distance <= rts::SORTING_TRIANGLE_MAX_DESCRIPTORS)
				m_impl->submissions.back().bindingDistance = static_cast<unsigned>(distance);
			++m_impl->particleStats.streaks;
		}
		else
#endif
			m_impl->submissions.emplace_back(m_impl->detailsPool,
				held ? *held : m_impl->stateCache.Capture(state, billboardId), packet, std::move(geometry),
				page.vertices, page.indices, ownedPass == 0 ? pass : nullptr,
				!pass && !sharedPacket, sharedPacket);
		if (!page.vertices.empty())
			m_impl->geometryCache.Commit(page);
		SortedSubmission &submission = m_impl->submissions.back();
		submission.awaitingBegin = awaitMatchingBegin;
		if (boundingSphere != 0)
		{
			submission.sphere = {boundingSphere->centerX, boundingSphere->centerY, boundingSphere->centerZ};
			// A zero-radius sphere is the legacy unsorted-node representation.
			submission.hasSphere = boundingSphere->radius > 0.0f;
		}
		// Transfer resource tickets only after all fallible capture allocations.
		if (ownedPass != 0)
			submission.details->pass.emplace(std::move(*ownedPass));
		// Only an owning reference may enter the recent-state cache.
		m_impl->stateCache.Remember(held ? *held : submission.state, billboardId);
	}
	catch (const std::bad_alloc &)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
	}
	catch (...)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	}
	return RENDER_RESULT_OK;
}

void NativeSortingRenderer::ActivateMatchingPass(const RenderTargetBinding &target,
	NativeW3DSubmissionSequence identity)
{
	if (m_impl == 0 || m_impl->flushing)
		return;
	for (size_t index = 0; index < m_impl->submissions.size(); ++index)
	{
		SortedSubmission &submission = m_impl->submissions[index];
		if (submission.awaitingBegin && SameSortedTarget(submission.Pass()->target, target))
		{
			submission.Pass()->identity = identity;
			submission.awaitingBegin = false;
		}
	}
}

RenderResult NativeSortingRenderer::Flush(NativeSortedGeometrySink &sink,
	bool firstCohortOnly)
{
	if (m_impl)
		m_impl->SealSprites();
	rts::frame_timing::Scope sortingTiming(rts::frame_timing::RendererSorting);
	rts::producer_cpu::Scope cpu_sortingTiming(rts::producer_cpu::Sorting);
#if defined(RTS_NATIVE_SORTING_TESTS)
	g_nativeSortingLastFlushScratchAllocationCount = 0;
	g_nativeSortingLastFlushPreparedGrowthCount = 0;
	g_nativeSortingLastOffsetInitializations = 0;
	g_nativeSortingLastOffsetResets = 0;
	g_nativeSortingLastParallelBatches = 0;
	g_nativeSortingLastSerialDepthBatches = 0;
#endif
	if (m_impl == 0 || m_impl->submissions.empty())
		return RENDER_RESULT_OK;
	if (m_impl->flushing)
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	const bool cohortEnabled = UseSortedCohort();
	const bool streamEnabled = UseSortedStream();
	const bool gatherConsecutive = cohortEnabled || streamEnabled;
	FlushScope flushScope(m_impl->flushing);
	FlushWorkspaceScope workspaceScope(m_impl->workspace, m_impl->retryOrder,
		m_impl->acknowledgedTriangleCount);

nextCohort:
	const bool retryingAcknowledgedCohort =
		m_impl->acknowledgedCohortSize != 0;
	size_t cohortStart = m_impl->acknowledgedCohortStart;
	size_t cohortSize = m_impl->acknowledgedCohortSize;
	if (!retryingAcknowledgedCohort)
	{
		cohortStart = 0;
		while (cohortStart < m_impl->submissions.size() &&
			m_impl->submissions[cohortStart].awaitingBegin)
			++cohortStart;
		if (cohortStart == m_impl->submissions.size())
			return RENDER_RESULT_OK;
		cohortSize = 1;
		while (cohortStart + cohortSize < m_impl->submissions.size() &&
			!m_impl->submissions[cohortStart + cohortSize].awaitingBegin &&
			(!m_impl->submissions[cohortStart + cohortSize].Pass() || SameSortedPass(
			*m_impl->submissions[cohortStart].Pass(),
			*m_impl->submissions[cohortStart + cohortSize].Pass())))
			++cohortSize;
	}
	try
	{
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingPrimeWorkspaceTrim)
		{
			g_nativeSortingPrimeWorkspaceTrim = false;
			// Capacity only: leave queued geometry and vector sizes untouched.
			// This bounded byte arena alone exceeds the retained budget, so the
			// actual release sequence must visit both new metadata vectors before
			// it can release chunkVertices and reach the budget. Consume the flag
			// inside the existing exception boundary, with the scope already alive.
			m_impl->workspace.chunkVertices.reserve(static_cast<size_t>(
				MAX_RETAINED_FLUSH_WORKSPACE_BYTES) + 1);
			m_impl->workspace.preparationDescriptors.reserve(rts::SORTING_TRIANGLE_MAX_DESCRIPTORS);
			m_impl->workspace.preparationNodes.reserve(rts::SORTING_TRIANGLE_MAX_DESCRIPTORS);
		}
#endif
		std::vector<SortedTriangle> &triangles = m_impl->workspace.triangles;
		auto &compact = m_impl->workspace.compact;
		std::span<const unsigned char> compactVertices;
		// A prefix count identifies the remaining triangles only in the original
		// order. Recomputing depth under different FP controls can reorder them.
		if (!retryingAcknowledgedCohort)
		{
			// SortingTriangleScratchLease is synchronously fenced by each kernel
			// call, so one workspace safely serves every sorted node and Flush.
			rts::SortingTriangleScratchLease scratch;
			rts::frame_timing::Scope nodeTiming(rts::frame_timing::RendererSortingNodeOrder);
			std::vector<SortedNode> &nodes = m_impl->workspace.nodes;
			std::vector<size_t> &positiveNodes = m_impl->workspace.positiveNodes;
			std::vector<size_t> &nodeOrder = m_impl->workspace.nodeOrder;
			nodes.reserve(cohortSize);
			nodeOrder.reserve(cohortSize);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
			bool foldQuads = UseQuadSubmit() && !cohortStart && UseSortedCompact() &&
				cohortSize <= rts::SORTING_TRIANGLE_MAX_DESCRIPTORS &&
				!m_impl->geometryCache.CapturedCorners().empty() &&
				!m_impl->geometryCache.pointKeys && (_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK;
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (g_nativeSortingFormerPreparationReference) foldQuads = false;
#endif
#endif
			// Emitters frequently alternate two immutable snapshots. Keep the
			// validated products only while those states are pinned in this loop.
			const LegacyLogicalState *owners[2] = {};
			float products[2][16];
			unsigned slot = 0;
			float *worldView = products[slot];
			for (size_t index = cohortStart; index < cohortStart + cohortSize; ++index)
			{
				const SortedSubmission &submission = m_impl->submissions[index];
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
				if (foldQuads && submission.depthOffset)
				{
					// These are immutable AppendWarmQuads captures. Identity times
					// identity is exact in every rounding mode. No positive sphere
					// can split this contiguous unsorted interval during the splice.
					nodeOrder.push_back(nodes.size());
					nodes.push_back({index, 0.f, 0.f, 0.f, 1.f, 0.f});
					while (index + 1 < cohortSize && m_impl->submissions[index + 1].depthOffset) ++index;
					continue;
				}
#endif
				SortedNode node;
				node.submissionIndex = index;
				if (submission.state.get() != owners[slot])
				{
					if (streamEnabled) slot ^= 1U;
					worldView = products[slot];
					if (submission.state.get() != owners[slot])
					{
						MultiplySortingMatrices(submission.state->constants.world,
							submission.state->constants.view, worldView);
						if (!IsFiniteMatrix(worldView))
							return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "node-world-view", index, cohortStart, cohortSize, m_impl->submissions.size());
						owners[slot] = submission.state.get();
					}
#if defined(RTS_NATIVE_SORTING_TESTS)
					else ++g_nativeSortingAlternateMatrixHits;
#endif
				}
				node.zX = worldView[2];
				node.zY = worldView[6];
				node.zZ = worldView[10];
				node.zTranslation = worldView[14];
				node.centerDepth = submission.hasSphere ? TransformDepth(
					worldView,
					submission.sphere.centerX, submission.sphere.centerY,
					submission.sphere.centerZ) : 0.0f;
				if (!IsFiniteFloat(node.centerDepth))
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "node-center-depth", index, cohortStart, cohortSize, m_impl->submissions.size());
				nodes.push_back(node);
				if (submission.hasSphere)
					positiveNodes.push_back(nodes.size() - 1);
				else
					nodeOrder.push_back(nodes.size() - 1);
			}

			// Preserve submission order for equal depths, matching the old insertion
			// rule while avoiding repeated vector shifts for every sphere node.
			std::stable_sort(positiveNodes.begin(), positiveNodes.end(),
				SortedNodeDepthDescending(nodes));

			// Match the legacy splice: all unsorted nodes are inserted before the
			// first sorted node whose transformed center is at or behind zero.
			size_t splice = positiveNodes.size();
			for (size_t index = 0; index < positiveNodes.size(); ++index)
			{
				if (nodes[positiveNodes[index]].centerDepth <= 0.0f)
				{
					splice = index;
					break;
				}
			}
			// Queue position already breaks ties. Build the unsorted run in
			// its final buffer and bracket it with the two sorted ranges.
			if (splice)
				nodeOrder.insert(nodeOrder.begin(), positiveNodes.begin(), positiveNodes.begin() + splice);
			if (splice < positiveNodes.size())
				nodeOrder.insert(nodeOrder.end(), positiveNodes.begin() + splice, positiveNodes.end());

			nodeTiming.finish();
			RenderResult prepareResult;
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (g_nativeSortingFormerPreparationReference)
			{
				// This reference dispatch is the former per-node loop. It never
				// enters AppendPreparedTriangleBatches or its new identity mapping.
				prepareResult = RENDER_RESULT_OK;
				for (size_t order = 0; order < nodeOrder.size(); ++order)
				{
					const SortedNode &node = nodes[nodeOrder[order]];
					const size_t submissionIndex = node.submissionIndex;
					const SortedSubmission &submission = m_impl->submissions[submissionIndex];
					MultiplySortingMatrices(submission.state->constants.world,
						submission.state->constants.view, worldView);
					prepareResult = AppendFormerPreparedTriangles(submission, submissionIndex,
						worldView, scratch, m_impl->workspace.prepared, triangles);
					if (prepareResult != RENDER_RESULT_OK)
						break;
				}
			}
			else
#endif
			{
#if defined(_M_X64) || defined(__x86_64__)
				if (!cohortStart && UseSortedDirect())
					compactVertices = PrepareCompactSprites(m_impl->geometryCache,
						m_impl->submissions, m_impl->workspace, cohortSize, cohortEnabled, m_impl->packStatistics);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
				if (nodes.size() != cohortSize)
				{
					const auto omitted = static_cast<unsigned>(cohortSize - nodes.size());
					m_impl->packStatistics.foldedNodes += omitted;
#if defined(RTS_NATIVE_SORTING_TESTS)
					g_nativeSortingFoldedNodes += omitted;
#endif
					if (compactVertices.empty())
					{
						ExpandQuadNodes(m_impl->workspace, m_impl->submissions, cohortSize, splice);
						m_impl->packStatistics.expandedNodes += omitted;
#if defined(RTS_NATIVE_SORTING_TESTS)
						g_nativeSortingExpandedNodes += omitted;
#endif
					}
				}
#endif
#endif
				prepareResult = compactVertices.empty() ? AppendPreparedTriangleBatches(
					m_impl->submissions, m_impl->workspace, scratch) : RENDER_RESULT_OK;
			}
#if defined(RTS_NATIVE_SORTING_TESTS)
			g_nativeSortingLastFlushScratchAllocationCount = scratch.allocationCount();
#endif
			if (prepareResult != RENDER_RESULT_OK)
				return sorted_diag::NoteFailure(prepareResult, __FUNCTION__, __LINE__, "preparation-return");
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			if (compact.size() >= 512 && UseSortedCompact() && UseDeferredSprites() &&
				m_impl->submissions[0].Pass()->captured)
			{
				const auto &target = m_impl->submissions[0].Pass()->target;
				if (target.useBackBufferColor && target.useBackBufferDepth && !target.hasColor && !target.hasDepth)
				{
					rts::frame_timing::Scope timing(rts::frame_timing::RendererSortingSink);
					rts::producer_cpu::Scope cpu(rts::producer_cpu::SortingSink);
					auto &stats = m_impl->packStatistics;
					++stats.deferAttempts;
					ActiveSortedPass active(m_impl->submissions, 0, m_impl->activePass);
					bool accepted = false;
					const RenderResult result = UseDeferredStateInterning() ?
						TryDeferCompact<true>(sink, active, compactVertices, m_impl->workspace, accepted, stats) :
						TryDeferCompact<false>(sink, active, compactVertices, m_impl->workspace, accepted, stats);
					if (!active.discarded.empty()) return result;
					if (accepted)
					{
						// A restoration error after admission owes retirement only.
						// Never retain or retry the unsorted input permutation.
						m_impl->acknowledgedCohortStart = 0;
						m_impl->acknowledgedCohortSize = cohortSize;
						m_impl->acknowledgedTriangleCount = compact.size();
						++stats.cohorts;
						++stats.direct;
						++stats.compact;
						++stats.fastCohorts;
						++stats.deferred;
						stats.triangles += compact.size();
						stats.directTriangles += compact.size();
						stats.directBytes += compactVertices.size();
						stats.compactTriangles += compact.size();
						stats.deferredTriangles += compact.size();
					}
					if (result != RENDER_RESULT_OK)
						return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "deferred-sink");
				}
			}
#endif
			rts::frame_timing::Scope triangleTiming(rts::frame_timing::RendererSortingTriangleSort);
			rts::producer_cpu::Scope sortCpu(rts::producer_cpu::TriangleOrder);
			if (!compact.empty() && !m_impl->acknowledgedTriangleCount)
			{
				if (UseSortedCompact()) Sort<true>(compact.data(), compact.data() + compact.size());
				else Sort(compact.data(), compact.data() + compact.size());
			}
			else if (!triangles.empty())
				SortCohort(triangles.data(), triangles.data() + triangles.size(), cohortEnabled);

			triangleTiming.finish();
		}
		rts::frame_timing::Scope packingSetupTiming(rts::frame_timing::RendererSortingGeometryPack);
		rts::producer_cpu::Scope cpu_packingSetupTiming(rts::producer_cpu::SortingGeometryPack);
		std::vector<PackedSource> &packedSources = m_impl->workspace.packedSources;
		std::vector<size_t> &touchedSubmissionIndexes =
			m_impl->workspace.touchedSubmissionIndexes;
		packedSources.resize(cohortSize);
	#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastOffsetInitializations += cohortSize;
	#endif
		packingSetupTiming.finish();
		cpu_packingSetupTiming.finish();
		const size_t triangleCount = compact.empty() ? triangles.size() : compact.size();
		for (size_t chunkOffset = m_impl->acknowledgedTriangleCount;
			chunkOffset < triangleCount; )
		{
			rts::frame_timing::Scope packingTiming(rts::frame_timing::RendererSortingGeometryPack);
			rts::producer_cpu::Scope cpu_packingTiming(rts::producer_cpu::SortingGeometryPack);
			std::vector<unsigned char> &chunkVertices =
				m_impl->workspace.chunkVertices;
			std::vector<unsigned short> &chunkIndices =
				m_impl->workspace.chunkIndices;
			std::vector<NativeSortedDraw> &draws = m_impl->workspace.draws;
			chunkVertices.clear();
			draws.clear();
			m_impl->workspace.runs.clear();
			// A coalesced draw may span several submissions, so chunk ownership
			// cannot be recovered from DrawRun alone. Reset each packed source once.
			for (size_t touched = 0;
				touched < touchedSubmissionIndexes.size(); ++touched)
			{
				PackedSource &previous = packedSources[touchedSubmissionIndexes[touched]];
				previous.vertexOffset = std::numeric_limits<size_t>::max();
			#if defined(RTS_NATIVE_SORTING_TESTS)
				++g_nativeSortingLastOffsetResets;
			#endif
			}
			touchedSubmissionIndexes.clear();
			// Only the current run can change. Finalize each earlier packet as
			// soon as its successor starts, without a second pass over all runs.
			DrawRun run;
			ChunkPackets packets;
			const NativeDrawPacket *chunkPacket = 0;
			unsigned int chunkVertexCount = 0;
			const size_t maximumChunkEnd = std::min(triangleCount,
				chunkOffset + static_cast<size_t>(
					MAX_SORTING_TRIANGLES_PER_CHUNK));
			const size_t maximumIndexCount = (maximumChunkEnd - chunkOffset) * 3;
			if (chunkIndices.size() < maximumIndexCount)
				chunkIndices.resize(maximumIndexCount);
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (g_nativeSortingFormerDrawReserveReference)
			{
				draws.reserve(maximumChunkEnd - chunkOffset);
				m_impl->workspace.formerDrawStates.reserve(maximumChunkEnd - chunkOffset);
			}
#endif

			std::span<const unsigned char> captured = compactVertices;
			if (!chunkOffset && !retryingAcknowledgedCohort && UseSortedPack())
			{
				auto &stats = m_impl->packStatistics;
				++stats.cohorts;
				stats.triangles += triangleCount;
				if (!compact.empty())
				{
					PackCapturedSprites(compact, captured, m_impl->submissions,
						m_impl->workspace, run, packets);
					++stats.compact;
					stats.compactTriangles += triangleCount;
					if (UseSortedCompact()) ++stats.fastCohorts;
				}
				else if (!cohortStart && triangleCount >= 128 &&
					triangleCount <= MAX_SORTING_TRIANGLES_PER_CHUNK)
				{
					captured = ValidatePackedSources(m_impl->geometryCache.CapturedVertices(),
						m_impl->submissions, m_impl->workspace,
						[](size_t, const SortedSubmission &) { return true; });
					if (!captured.empty())
						PackCapturedSprites(triangles, captured, m_impl->submissions,
							m_impl->workspace, run, packets);
				}
				if (!captured.empty())
				{
					++stats.direct;
					stats.directTriangles += triangleCount;
					stats.directBytes += captured.size();
				}
			}
			size_t local = captured.empty() ? 0 : triangleCount;
			for (; chunkOffset + local < maximumChunkEnd; ++local)
			{
				const SortedTriangle &record = triangles[chunkOffset + local];
				const size_t submissionIndex = record.submissionIndex;
				if (submissionIndex < cohortStart || submissionIndex - cohortStart >= packedSources.size())
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "cohort-identity", submissionIndex, cohortStart, packedSources.size(), chunkOffset, local);
				const SortedSubmission &submission = m_impl->submissions[submissionIndex];
				const size_t relativeIndex = submissionIndex - cohortStart;
				PackedSource &source = packedSources[relativeIndex];
				if (source.vertexOffset == std::numeric_limits<size_t>::max())
				{
					if (chunkPacket != 0 && chunkPacket != submission.packet &&
						!SameChunkGeometry(*chunkPacket, *submission.packet))
						break;
					if (chunkPacket == 0)
						chunkPacket = submission.packet;

					const size_t stride = submission.packet->vertexStride;
					if (stride == 0 || chunkVertices.size() % stride != 0)
						return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-stride", stride, chunkVertices.size(), submissionIndex, chunkOffset, local);
					if (submission.vertexCount >
						MAX_SORTING_VERTEX_CAPACITY - chunkVertexCount)
					{
						if (local == 0)
							return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "first-source-capacity", submission.vertexCount, chunkVertexCount, MAX_SORTING_VERTEX_CAPACITY, submissionIndex, chunkOffset);
						break;
					}
					source.vertexOffset = chunkVertices.size();
					source.packetSlot = PackedSource::NoPacket;
					source.vertexBase = chunkVertexCount;
					chunkVertices.insert(chunkVertices.end(),
						submission.vertices.begin(), submission.vertices.end());
					chunkVertexCount += submission.vertexCount;
					touchedSubmissionIndexes.push_back(relativeIndex);
				}

				const size_t vertexOffset = source.vertexOffset;
				const unsigned int vertexBase = source.vertexBase;
				// ValidateSourceIndices checked the complete captured range before
				// sorting. The kernel uses this exact subtraction and vertexOffset 0.
				const unsigned short *indices = submission.indices.data() + record.firstIndex;
				const unsigned int minimum = submission.packet->minimumVertexIndex;
				const rts::SortingTriangleIndices triangle = {
					static_cast<unsigned short>(indices[0] - minimum),
					static_cast<unsigned short>(indices[1] - minimum),
					static_cast<unsigned short>(indices[2] - minimum) };
				if (vertexBase + triangle.i > MAX_SORTING_INDEX_COUNT ||
					vertexBase + triangle.j > MAX_SORTING_INDEX_COUNT ||
					vertexBase + triangle.k > MAX_SORTING_INDEX_COUNT)
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-index-bounds", vertexBase, triangle.i, triangle.j, triangle.k, submissionIndex, chunkOffset);
				if (vertexOffset > std::numeric_limits<unsigned int>::max())
					return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");

				// Every preceding triangle started or extended the last run.
				const bool sameSourceRun = local != 0 && run.lastSubmissionIndex == submissionIndex;
				bool sameBindingsRun = false;
				if (local != 0 && !sameSourceRun)
				{
					// A run keeps the binding state of its first source. Cache the
					// last reference run tested for this source across interleaved
					// triangles and chunks.
					const size_t firstSubmission = run.firstSubmissionIndex;
					if (source.comparedSubmission != firstSubmission)
					{
						source.sameBindings = firstSubmission == submissionIndex ||
							SameSortedDrawBindings(m_impl->submissions[firstSubmission], submission);
						source.comparedSubmission = firstSubmission;
					}
					sameBindingsRun = source.sameBindings;
				}
				if (sameSourceRun || sameBindingsRun)
				{
					if (sameBindingsRun && !run.chunkIndexed)
					{
						// Until the first cross-source merge, every packed index
						// in this run is relative to the same vertex base.
						const PackedSource &firstSource =
							packedSources[run.firstSubmissionIndex - cohortStart];
						const size_t firstIndex = run.firstTriangle * 3;
						const size_t endIndex = local * 3;
						for (size_t index = firstIndex; index < endIndex; ++index)
							chunkIndices[index] = static_cast<unsigned short>(
								firstSource.vertexBase + chunkIndices[index]);

						run.vertexOffset = 0;
						run.vertexCount += firstSource.vertexBase;
						run.chunkIndexed = true;
					}

					if (run.chunkIndexed)
					{
						const size_t vertexEnd = vertexBase +
							submission.vertexCount;
						if (vertexEnd > MAX_SORTING_VERTEX_CAPACITY ||
							vertexEnd > std::numeric_limits<unsigned int>::max())
							return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "merged-vertex-capacity", vertexEnd, MAX_SORTING_VERTEX_CAPACITY, submissionIndex, chunkOffset, local);
						run.vertexCount = std::max(
							run.vertexCount,
							static_cast<unsigned int>(vertexEnd));
					}
					run.lastSubmissionIndex = submissionIndex;
				}
				else
				{
					if (local != 0)
						AppendPackedDraw(m_impl->workspace, m_impl->submissions, cohortStart, run, local, packets);
					run.firstSubmissionIndex = run.lastSubmissionIndex = submissionIndex;
					run.firstTriangle = local;
					run.vertexOffset = static_cast<unsigned int>(vertexOffset);
					run.vertexCount = submission.vertexCount;
					run.chunkIndexed = false;
				}
				// A single-source run binds its own byte offset. After its first
				// merge all following indices address the full packed chunk.
				const unsigned int base = run.chunkIndexed ? vertexBase : 0;
				unsigned short *out = chunkIndices.data() + local * 3;
				out[0] = static_cast<unsigned short>(base + triangle.i);
				out[1] = static_cast<unsigned short>(base + triangle.j);
				out[2] = static_cast<unsigned short>(base + triangle.k);

				// Consecutive triangles of one submission cannot change the
				// merged run, layout, vertex base or packet. Source indices
				// were proved once against vertexCount, and the entire source
				// already fits this chunk's R16 vertex range. Keep the sorted
				// permutation, even within a quad or an equal-depth group.
				if (gatherConsecutive)
				{
					const unsigned short *input = submission.indices.data();
					const size_t available = maximumChunkEnd - chunkOffset;
					while (local + 1 < available)
					{
						const SortedTriangle &next = triangles[chunkOffset + local + 1];
						if (next.submissionIndex != submissionIndex) break;
						const unsigned short *values = input + next.firstIndex;
						out += 3;
						out[0] = static_cast<unsigned short>(base + (values[0] - minimum));
						out[1] = static_cast<unsigned short>(base + (values[1] - minimum));
						out[2] = static_cast<unsigned short>(base + (values[2] - minimum));
						++local;
					}
				}
			}

			if (local == 0)
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "empty-chunk-progress", chunkOffset, triangles.size(), maximumChunkEnd, chunkVertices.size(), 0);
			AppendPackedDraw(m_impl->workspace, m_impl->submissions, cohortStart, run, local, packets);
			packingTiming.finish();
			cpu_packingTiming.finish();
			ActiveSortedPass activePass(m_impl->submissions, cohortStart,
				m_impl->activePass);
			const RenderResult result = SubmitChunk(sink, draws, m_impl->workspace.runs, local, chunkOffset,
				activePass.pass, cohortStart, cohortSize,
				m_impl->acknowledgedCohortStart, m_impl->acknowledgedCohortSize,
				m_impl->acknowledgedTriangleCount, captured.empty() ?
					std::span<const unsigned char>(chunkVertices) : captured, chunkIndices);
			if (!activePass.discarded.empty())
			{
				// Acknowledgements from a discarded batch cannot apply to
				// submissions queued after the sink called Clear.
				m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
				m_impl->acknowledgedTriangleCount = 0;
				return result;
			}
			if (result != RENDER_RESULT_OK)
				return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "chunk-return");
			chunkOffset += local;
		}
	}
	catch (const std::bad_alloc &)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
	}
	catch (...)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	}

	// Reaching this point means every chunk was fully acknowledged. Failures
	// return above with their unacknowledged triangles retained for retry, so
	// scanning every acknowledgement byte again here is unnecessary.
	m_impl->stateCache.Reset();
	m_impl->geometryCache.Retire(m_impl->submissions, cohortStart, cohortSize);
	m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
	m_impl->acknowledgedTriangleCount = 0;
	if (!m_impl->RetireAcknowledged(cohortStart, cohortSize))
		return RENDER_RESULT_OK; // Reentrant Clear owns the replacement queue.
	if (!m_impl->submissions.empty())
	{
		// Rare retry-only tail: preserve admission, but never interleave new
		// work with a prefix already emitted from the acknowledged cohort.
		m_impl->workspace.Clear();
		if (firstCohortOnly)
			return RENDER_RESULT_OK;
		goto nextCohort;
	}
	return RENDER_RESULT_OK;
}

void NativeSortingRenderer::Clear()
{
	if (m_impl != 0)
	{
		m_impl->SealSprites();
		// During a sink callback the scope holds the order in workspace.
		// Resetting the prefix below prevents that discarded order escaping.
		if (!m_impl->retryOrder.empty())
			std::vector<SortedTriangle>().swap(m_impl->retryOrder);
		m_impl->stateCache.Reset();
		m_impl->geometryCache.Retire(m_impl->submissions, 0, m_impl->submissions.size());
		m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
		m_impl->acknowledgedTriangleCount = 0;
		m_impl->retiringCohort = false;
		if (m_impl->activePass != nullptr && m_impl->activePass->discarded.empty())
			m_impl->activePass->discarded.swap(m_impl->submissions);
		else
			m_impl->DiscardAll();
	}
}

bool NativeSortingRenderer::Empty() const
{
	return m_impl == 0 || m_impl->submissions.empty();
}

}
}

#if defined(RTS_NATIVE_SORTING_TESTS)
bool NativeSortingRendererTestCompactOrder(const float *depths, unsigned count)
{
	if (!count || count > MAX_SORTING_TRIANGLES_PER_CHUNK) return false;
	std::vector<SortedTriangle> expected;
	std::vector<CompactTriangle> actual;
	for (unsigned i = 0; i < count; ++i)
	{
		if (!IsFiniteFloat(depths[i])) return false;
		expected.push_back({i, 3 * i, depths[i]});
		actual.emplace_back(i, 3 * i, depths[i]);
	}
	auto fast = actual;
	Sort(expected.data(), expected.data() + count);
	Sort(actual.data(), actual.data() + count);
	Sort<true>(fast.data(), fast.data() + count);
	if (memcmp(fast.data(), actual.data(), count * sizeof(CompactTriangle))) return false;
	for (unsigned i = 0; i < count; ++i)
	{
		if (actual[i].submissionIndex != expected[i].submissionIndex ||
			actual[i].firstIndex != expected[i].firstIndex ||
			memcmp(&actual[i].depth, &expected[i].depth, sizeof(float)))
			return false;
	}
	return true;
}

void NativeSortingRendererTestSetStreakStream(bool enabled)
{
	g_nativeSortingStreakStream = enabled;
}

void NativeSortingRendererTestSetDefer(int mode)
{
	g_nativeSortingDeferMode = mode;
	g_nativeSortingBindingAliases = 0;
}
unsigned NativeSortingRendererTestBindingAliases() { return g_nativeSortingBindingAliases; }
void NativeSortingRendererTestSetIntern(bool enabled) { g_nativeSortingInternStates = enabled; }

void NativeSortingRendererTestSetCompact(int mode)
{
	g_nativeSortingCompactMode = mode;
	g_nativeSortingCompactBlocks = 0;
	g_nativeSortingCornerTriangles = 0;
}

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
unsigned NativeSortingRendererTestCornerTriangles() { return g_nativeSortingCornerTriangles; }

// Compare the actual writer to the original vertex gathers under the test
// thread's flush controls. Capture itself must leave all flags untouched.
bool NativeSortingRendererTestCornerDepths(const float *z, unsigned quads)
{
	if (!quads || quads > 4) return false;
	constexpr unsigned stride = QuadIndices::VertexStride;
	const unsigned n = 2 * quads;
	const unsigned bytes = quads * 4 * stride;
	unsigned char input[16 * stride + 2], output[sizeof(input)], corners[4 * 16 + 2];
	for (unsigned i = 0; i < sizeof(input); ++i) input[i] = static_cast<unsigned char>(13 * i);
	for (unsigned i = 0; i < 4 * quads; ++i)
		memcpy(input + 1 + stride * i + 2 * sizeof(float), z + i, sizeof(float));
	memset(output, 0xcc, sizeof(output));
	memset(corners, 0xdd, sizeof(corners));

	rts::render::NativeDrawPacket packet;
	packet.vertexStride = stride;
	const SortedSubmission source(SortedState{}, &packet, quads * 4, {input + 1, bytes},
		{quadIndices.values, quads * 6});
	SortedNode node = {};
	node.submissionIndex = rts::SORTING_TRIANGLE_MAX_DESCRIPTORS - 1;
	CompactTriangle actual[8], reference[8];
	CompactWriter writer{actual, actual + n}, ordinary{reference, reference + n};
	const unsigned saved = _mm_getcsr();
	CopyQuadCorners(input + 1, output + 1, corners + 1, quads);
	if (saved != _mm_getcsr() || memcmp(input + 1, output + 1, bytes) ||
		output[0] != 0xcc || output[bytes + 1] != 0xcc ||
		corners[0] != 0xdd || corners[quads * 16 + 1] != 0xdd) return false;
	const bool valid = WriteCapturedCorners(corners + 1, quads,
		static_cast<unsigned>(node.submissionIndex), writer);
	const unsigned status = _mm_getcsr();
	_mm_setcsr(saved);
	const bool expected = StreamSource(source, node, 0, n, true, ordinary);
	const bool same = valid == expected && (!expected || (status == _mm_getcsr() &&
		writer.next == writer.end && ordinary.next == ordinary.end &&
		!memcmp(actual, reference, n * sizeof(CompactTriangle))));
	_mm_setcsr(saved);
	return same;
}

bool NativeSortingRendererTestCornerOverlap(bool fromIndex)
{
	GeometryCache cache;
	PackStatistics stats;
	rts::render::NativeDrawPacket packet;
	packet.vertexFormat = rts::render::RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	packet.vertexStride = QuadIndices::VertexStride;
	packet.vertexCount = 4;
	packet.indexCount = 6;
	unsigned char vertices[4 * QuadIndices::VertexStride] = {};
	const auto first = cache.Reserve(packet, sizeof(vertices), quadIndices.values, 12, false, true);
	if (!first.arenaIndexBegin || !cache.CopyWarm(first, vertices, 1, stats)) return false;
	cache.Commit(first);
	if (cache.CapturedCorners().size() != sizeof(__m128)) return false;

	// A second cohort can provisionally cross either scratch boundary,
	// then fail before Commit. Neither the old offset nor a later capture
	// may read through that write until the arena has retired in full.
	packet.vertexCount = fromIndex ? 4U : MAX_SORTING_VERTEX_COUNT;
	packet.indexCount = fromIndex ? MAX_SORTING_INDEX_COUNT + 3U : 3U;
	std::vector<unsigned short> indices(packet.indexCount);
	const auto failed = cache.Reserve(packet, packet.vertexCount * packet.vertexStride,
		indices.data(), indices.size() * sizeof(unsigned short), false, true);
	if (!failed.arenaIndexBegin || !cache.CapturedCorners().empty()) return false;
	const auto next = cache.WarmQuads(sizeof(vertices), 6);
	if (next.vertices.empty() || cache.CopyWarm(next, vertices, 1, stats)) return false;
	std::vector<SortedSubmission> pending(2);
	cache.Retire(pending, 0, 1);
	if (!cache.CapturedCorners().empty()) return false;
	cache.Retire(pending, 0, pending.size());

	// A fresh arena can fill all 8192 offsets. Further submissions still
	// own their original bytes and leave every earlier capture valid.
	std::vector<unsigned char> block(512 * sizeof(vertices), 0x5a);
	for (unsigned i = 0; i < 16; ++i)
	{
		const auto fresh = cache.WarmQuads(block.size(), 512 * 6);
		if (fresh.vertices.empty() || cache.CopyWarm(fresh, block.data(), 512, stats) != 512 * i + 1)
			return false;
		cache.Commit(fresh);
	}
	const auto spill = cache.WarmQuads(sizeof(vertices), 6);
	return !spill.vertices.empty() && !cache.CopyWarm(spill, vertices, 1, stats) &&
		!memcmp(spill.vertices.data(), vertices, sizeof(vertices)) &&
		cache.CapturedCorners().size() == 8192 * sizeof(__m128);
}
#endif

unsigned NativeSortingRendererTestCompactBlocks() { return g_nativeSortingCompactBlocks; }

#if defined(_M_X64) || defined(__x86_64__)
bool NativeSortingRendererTestCompactPair(const float *z)
{
	constexpr unsigned stride = QuadIndices::VertexStride;
	unsigned char vertices[8 * stride] = {};
	for (unsigned i = 0; i < 8; ++i)
		memcpy(vertices + stride * i + 2 * sizeof(float), z + i, sizeof(float));
	CompactTriangle actual[4];
	CompactWriter writer{actual, actual + 4};
	constexpr unsigned source = rts::SORTING_TRIANGLE_MAX_DESCRIPTORS - 1;
	constexpr unsigned offset = 6 * (QuadIndices::MaxQuads - 2);
	const bool valid = WriteQuadPair(vertices, source, offset, writer);
	for (unsigned i = 0; i < 4; ++i)
	{
		const auto *p = quadIndices.values + i * 3;
		// Exercise the test thread's active rounding mode even under LTCG.
		const volatile float *scalar = z;
		const float expected = (scalar[p[0]] + scalar[p[1]] + scalar[p[2]]) / 3.0f;
		if (!FiniteDepth(expected)) return !valid && writer.next == actual;
		if (valid && (actual[i].submissionIndex != source || actual[i].firstIndex != offset + i * 3 ||
			memcmp(&actual[i].depth, &expected, sizeof(float)))) return false;
	}
	return valid && writer.next == actual + 4;
}
#endif

void NativeSortingRendererTestSetDirect(int mode)
{
	g_nativeSortingDirectMode = mode;
	g_nativeSortingCompactCohorts = 0;
}

unsigned NativeSortingRendererTestCompactCohorts() { return g_nativeSortingCompactCohorts; }

void NativeSortingRendererTestSetPack(int mode)
{
	g_nativeSortingPackMode = mode;
	g_nativeSortingPackedCohorts = 0;
}

unsigned NativeSortingRendererTestPackedCohorts() { return g_nativeSortingPackedCohorts; }

void NativeSortingRendererTestSetStream(int mode)
{
	g_nativeSortingStreamMode = mode;
	g_nativeSortingStreamBatches = g_nativeSortingStreamFallbacks = g_nativeSortingAlternateMatrixHits = 0;
}

unsigned NativeSortingRendererTestStreamBatches() { return g_nativeSortingStreamBatches; }
unsigned NativeSortingRendererTestAlternateMatrixHits() { return g_nativeSortingAlternateMatrixHits; }
unsigned NativeSortingRendererTestStreamFallbacks() { return g_nativeSortingStreamFallbacks; }

void NativeSortingRendererTestSetCohort(int mode)
{
	g_nativeSortingCohortMode = mode;
	g_nativeSortingPartitionJobs = 0;
}

unsigned int NativeSortingRendererTestPartitionJobs()
{
	return g_nativeSortingPartitionJobs;
}

void NativeSortingRendererTestResetStateCounts()
{
	g_nativeSortingStateHits = g_nativeSortingStateAllocations = g_nativeSortingBillboardHits = 0;
}

unsigned int NativeSortingRendererTestBillboardHits()
{
	return g_nativeSortingBillboardHits;
}

unsigned int NativeSortingRendererTestStateHits()
{
	return g_nativeSortingStateHits;
}

unsigned int NativeSortingRendererTestStateAllocations()
{
	return g_nativeSortingStateAllocations;
}

void NativeSortingRendererTestResetQuads(bool disable)
{
	g_nativeSortingDisableQuadPages = disable;
	g_nativeSortingQuadCaptures = g_nativeSortingQuadAllocations = 0;
}

void NativeSortingRendererTestSetQuadSubmit(bool enabled)
{
	g_nativeSortingQuadSubmit = enabled;
	g_nativeSortingFoldedNodes = g_nativeSortingExpandedNodes = 0;
}

unsigned int NativeSortingRendererTestFoldedNodes() { return g_nativeSortingFoldedNodes; }
unsigned int NativeSortingRendererTestExpandedNodes() { return g_nativeSortingExpandedNodes; }

unsigned int NativeSortingRendererTestQuadCaptures()
{
	return g_nativeSortingQuadCaptures;
}

unsigned int NativeSortingRendererTestQuadAllocations()
{
	return g_nativeSortingQuadAllocations;
}

void NativeSortingRendererTestResetGeometryHits()
{
	g_nativeSortingGeometryHits = 0;
}

unsigned int NativeSortingRendererTestGeometryHits()
{
	return g_nativeSortingGeometryHits;
}

unsigned long long NativeSortingRendererTestGeometryBytes()
{
	return g_nativeSortingGeometryBytes;
}

void NativeSortingRendererTestUseFormerDrawReserveReference(bool enabled)
{
	g_nativeSortingFormerDrawReserveReference = enabled;
}

unsigned long long NativeSortingRendererTestLastPreTrimDrawBytes()
{
	return g_nativeSortingPreTrimDrawBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimDrawBytes()
{
	return g_nativeSortingPostTrimDrawBytes;
}

void NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush()
{
	g_nativeSortingPrimeWorkspaceTrim = true;
}

unsigned long long NativeSortingRendererTestLastPreTrimCapacityBytes()
{
	return g_nativeSortingPreTrimCapacityBytes;
}

unsigned long long NativeSortingRendererTestLastIndependentPreTrimCapacityBytes()
{
	return g_nativeSortingIndependentPreTrimCapacityBytes;
}

unsigned long long NativeSortingRendererTestLastPreTrimDescriptorBytes()
{
	return g_nativeSortingPreTrimDescriptorBytes;
}

unsigned long long NativeSortingRendererTestLastPreTrimNodeMapBytes()
{
	return g_nativeSortingPreTrimNodeMapBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimDescriptorBytes()
{
	return g_nativeSortingPostTrimDescriptorBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimNodeMapBytes()
{
	return g_nativeSortingPostTrimNodeMapBytes;
}

void NativeSortingRendererTestUseFormerPreparationReference(bool enabled)
{
	g_nativeSortingFormerPreparationReference = enabled;
}

unsigned int NativeSortingRendererTestLastParallelBatches()
{
	return g_nativeSortingLastParallelBatches;
}

unsigned int NativeSortingRendererTestLastSerialDepthBatches()
{
	return g_nativeSortingLastSerialDepthBatches;
}

unsigned long long NativeSortingRendererTestLastOffsetInitializations()
{
	return g_nativeSortingLastOffsetInitializations;
}

unsigned long long NativeSortingRendererTestLastOffsetResets()
{
	return g_nativeSortingLastOffsetResets;
}

unsigned int NativeSortingRendererTestLastFlushScratchAllocationCount()
{
	return g_nativeSortingLastFlushScratchAllocationCount;
}

unsigned int NativeSortingRendererTestLastFlushPreparedGrowthCount()
{
	return g_nativeSortingLastFlushPreparedGrowthCount;
}

unsigned long long NativeSortingRendererTestLastRetryOrderBytes()
{
	return g_nativeSortingLastRetryOrderBytes;
}

unsigned long long NativeSortingRendererTestLastFlushWorkspaceCapacityBytes()
{
	return g_nativeSortingLastFlushWorkspaceCapacityBytes;
}

bool NativeSortingRendererTestRetireAllComplete()
{
	std::vector<FormerRetirementSubmission> submissions(3);
	for (size_t index = 0; index < submissions.size(); ++index)
		submissions[index].submittedTriangles.assign(3, 1);
	RetireCompletedSubmissions(submissions);
	return submissions.empty();
}

bool NativeSortingRendererTestRetireMixedPending()
{
	std::vector<FormerRetirementSubmission> submissions(5);
	for (size_t index = 0; index < submissions.size(); ++index)
	{
		submissions[index].insertionOrder = (index + 1) * 10;
		LegacyLogicalState state;
		state.pipeline.shaderBits = static_cast<unsigned int>((index + 1) * 100);
		submissions[index].state = std::make_shared<LegacyLogicalState>(state);
		SortedGeometry &storage = submissions[index].details->storage.emplace();
		storage.vertices.push_back(static_cast<unsigned char>(index + 1));
		storage.indices.push_back(static_cast<unsigned short>(index + 11));
		submissions[index].vertices = storage.vertices;
		submissions[index].indices = storage.indices;
	}
	submissions[0].submittedTriangles.assign(2, 1);
	submissions[1].submittedTriangles.push_back(1);
	submissions[1].submittedTriangles.push_back(0);
	submissions[2].submittedTriangles.assign(1, 1);
	submissions[3].submittedTriangles.push_back(0);
	submissions[3].submittedTriangles.push_back(1);
	submissions[4].submittedTriangles.assign(2, 1);

	RetireCompletedSubmissions(submissions);
	if (submissions.size() != 2)
		return false;
	return submissions[0].insertionOrder == 20 &&
		submissions[0].state->pipeline.shaderBits == 200 &&
		submissions[0].submittedTriangles.size() == 2 &&
		submissions[0].submittedTriangles[0] == 1 &&
		submissions[0].submittedTriangles[1] == 0 &&
		submissions[0].vertices.size() == 1 &&
		submissions[0].vertices[0] == 2 &&
		submissions[0].indices.size() == 1 &&
		submissions[0].indices[0] == 12 &&
		submissions[1].insertionOrder == 40 &&
		submissions[1].state->pipeline.shaderBits == 400 &&
		submissions[1].submittedTriangles.size() == 2 &&
		submissions[1].submittedTriangles[0] == 0 &&
		submissions[1].submittedTriangles[1] == 1 &&
		submissions[1].vertices.size() == 1 &&
		submissions[1].vertices[0] == 4 &&
		submissions[1].indices.size() == 1 &&
		submissions[1].indices[0] == 14;
}
#endif
