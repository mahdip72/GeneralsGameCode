#ifndef RTS_RENDERER_GAMERIGIDDRAWBATCH_H
#define RTS_RENDERER_GAMERIGIDDRAWBATCH_H

#include "Renderer/RigidInstancingPolicy.h"
#include "Renderer/MeshProfile.h"
#include "Renderer/MeshWorldStream.h"
#include "Renderer/RenderGameClientNative.h"
#include <stddef.h>
#ifdef _WIN64
#include <memory>
#include <new>
#endif

namespace rts { namespace render {

// Synchronous adapter: no sink, owner, model, or caller pointer is retained.
class GameRigidDrawSink
{
public:
	virtual ~GameRigidDrawSink() {}
	virtual RenderResult Ordinary(const LegacyLogicalState &state,
		const NativeDrawPacket &packet) = 0;
	// UNSUPPORTED means clean rejection before any command admission.
	virtual RenderResult Instanced(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
		unsigned int count) = 0;
	virtual bool SupportsRigidRanges() const { return false; }
	// The packet and state describe draw zero. As with Instanced, only a
	// pre-admission UNSUPPORTED permits ordinary replay of the entire group.
	virtual RenderResult Ranges(const LegacyLogicalState &, const NativeDrawPacket &,
		const RenderMatrix4 *, const RenderRigidRange *, unsigned int)
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
#ifdef _WIN64
	virtual bool SupportsLitRigidRanges() const { return false; }
	virtual RenderResult LitRanges(const LegacyLogicalState &, const NativeDrawPacket &,
		const RenderMatrix4 *, const RenderRigidRange *, unsigned int,
		const RenderRigidLightRun *, unsigned int)
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
#endif
};

enum GameRigidCaptureResult
{
	GAME_RIGID_ORDINARY_REQUIRED,
	GAME_RIGID_PENDING_OWNED,
	GAME_RIGID_FAILED
};

// Original traversal order is the only order. The pending prefix owns a full
// ordinary snapshot and each world, including the inherited resolved lights.
class GameRigidDrawBatch
{
public:
	// Private publisher data, separate from the seven-field gameplay metrics.
	struct AdmissionDiagnostics
	{
		uint64_t rejected[7];
		uint64_t declarations[3]; // enabled stride32 / stride36 / other
		uint64_t accepted[2];
#ifdef _WIN64
		uint64_t laneWorlds = 0;
		uint64_t streamedWorlds = 0;
		uint64_t packedStarts = 0, packedPromotions = 0;
		uint64_t streamedDraws = 0, certifiedGroups = 0;
		uint64_t lightChains = 0;
#endif
		AdmissionDiagnostics()
		{
			for (unsigned int i = 0; i < 7; ++i) rejected[i] = 0;
			for (unsigned int declaration = 0; declaration < 3; ++declaration) declarations[declaration] = 0;
			accepted[0] = accepted[1] = 0;
		}
		static void Increment(uint64_t &value)
		{
			if (value != ~static_cast<uint64_t>(0)) ++value;
		}
		static void Add(uint64_t &value, unsigned int count)
		{
			const uint64_t limit = ~static_cast<uint64_t>(0);
			value = value > limit - count ? limit : value + count;
		}
	};
	const AdmissionDiagnostics &Diagnostics() const { return m_diagnostics; }

	// These counters remain dormant in a normal game. They classify an
	// ordered boundary without changing eligibility or reordering work.
	struct BoundaryStats
	{
		enum Reason { Barrier, Excluded, Capacity, Epoch, Category, Geometry,
			Packet, Pipeline, Material, AmbientOnly, DiffuseOnly, DirectionOnly,
			MultipleLights, Other, ReasonCount };
		uint64_t reasons[ReasonCount] = {};
		uint64_t singletons[ReasonCount] = {};
		uint64_t rangeBatches = 0, rangeDraws = 0, rangeFallbacks = 0;
		void Add(Reason reason, unsigned int count)
		{
			AdmissionDiagnostics::Increment(reasons[reason]);
			if (count == 1) AdmissionDiagnostics::Increment(singletons[reason]);
		}
	};
#ifdef _WIN64
	// "Other" is a partition of the old counter. The remaining observations
	// overlap. Each transition describes the completed group on the left.
	struct AdjacencyStats
	{
		enum Row { OtherIdentical, OtherTextureMask, OtherFog, OtherNonLighting,
			OtherEnabledMask, OtherPoint, OtherDisabled, OtherRemainingLight,
			EligiblePair, SameBindings, SameBaseProof, SameNonWorldProof, EqualNonWorld,
			Compatible, CompatibleBaseProof, CompatibleSameState, LightingChange,
			LightingSameRange, LightingMixedPrefix, LightingPoint, LightingMask,
			LightingType, LightingPosition, LightingAttenuation, LightingAmbient,
			LightingSpecular, LightingCone, LightingGlobalAmbient, LightingDiffuse,
			LightingDirection, LightingDisabled, LightingReturn,
			IndexGap, VertexGap, Contiguous, Actual, Projected, RowCount };
		struct Total
		{
			uint64_t groups = 0, singletons = 0, draws = 0;
			void Add(unsigned int count)
			{
				AdmissionDiagnostics::Increment(groups);
				if (count == 1) AdmissionDiagnostics::Increment(singletons);
				const uint64_t limit = ~static_cast<uint64_t>(0);
				draws = draws > limit - count ? limit : draws + count;
			}
		};
		Total totals[RowCount];
		unsigned int pending = 0;
		bool havePrevious = false;
		RenderFloat4 previousAmbient;
		LegacyLightState previous[LEGACY_LIGHT_COUNT];
		Total lit, litFallbacks, litFailures;
		uint64_t lightChanges = 0;

		void Add(Row row, unsigned int count) { totals[row].Add(count); }
		// Metrics can be read before the next barrier. Count the projected
		// tail of completed groups without breaking the run at the read.
		Total Read(Row row) const
		{
			Total t = totals[row];
			if (row == Projected && pending) t.Add(pending);
			return t;
		}

		// Count an ideal stream of ordered range records with independent
		// lighting. Assume backend support, never probe it for diagnostics.
		void Finish(unsigned int count, bool compatible)
		{
			Add(Actual, count);
			pending += count;
			if (pending >= RENDER_RIGID_INSTANCE_MAX)
			{
				Add(Projected, RENDER_RIGID_INSTANCE_MAX);
				pending -= RENDER_RIGID_INSTANCE_MAX;
			}
			if (!compatible) EndRun();
		}
		void EndRun()
		{
			if (pending) Add(Projected, pending);
			pending = 0;
			havePrevious = false;
		}
	};
	void MeasureBoundaries(bool enable)
	{
		if (!enable) m_measureBoundaries.reset();
		else if (!m_measureBoundaries)
			m_measureBoundaries.reset(new (std::nothrow) AdjacencyStats);
	}
	const AdjacencyStats *Adjacency() const { return m_measureBoundaries.get(); }
#else
	void MeasureBoundaries(bool enable) { m_measureBoundaries = enable; }
#endif
	const BoundaryStats &Boundaries() const { return m_boundaries; }

	GameRigidDrawBatch() : m_count(0), m_epoch(0), m_geometry(0),
		m_category(0),
#ifdef _WIN64
		m_identity(0),
#endif
		m_failure(RENDER_RESULT_OK), m_emitting(false) {}

	unsigned int Count() const { return m_count; }
	RenderResult Failure() const { return m_failure; }
	bool Emitting() const { return m_emitting; }
	const GameRigidDrawMetrics &Metrics() const { return m_metrics; }

#ifdef _WIN64
	using MeshBindings = NativeMeshBindings;

	// A hit has exactly the effect of Capture on a matching eligible packet.
	// A miss leaves the prefix for regular dispatch. A throwing or reentrant
	// capability probe latches the same failure as Capture.
	bool TryAppendMesh(const GameRenderCommand &draw, const MeshBindings &bindings,
		uint64_t epoch, uint64_t geometry, uint64_t category, GameRigidDrawSink *rangeSink = nullptr)
	{
		if (draw.type != GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES)
			return false;
		return TryAppendMeshTriangles({draw.value4, draw.value0, draw.value1, draw.value2, draw.value3},
			bindings, epoch, geometry, category, rangeSink);
	}

	// A pinned mesh already has the five numeric arguments. The ordinary
	// command decoder and this compact entry share all validation and stores.
	struct MeshTriangles
	{
		unsigned int baseVertex, startIndex, triangles, minVertex, vertices;
	};
	bool TryAppendMeshTriangles(const MeshTriangles &draw, const MeshBindings &bindings,
		uint64_t epoch, uint64_t geometry, uint64_t category, GameRigidDrawSink *rangeSink = nullptr,
		bool meshLane = false, const MeshWorldStream *stream = nullptr)
	{
		if (!m_count || m_count == RENDER_RIGID_INSTANCE_MAX || !m_identity ||
			m_failure != RENDER_RESULT_OK || m_emitting ||
			epoch != m_epoch || !geometry || category != m_category ||
			draw.triangles > UINT_MAX / 3U || draw.baseVertex > static_cast<unsigned int>(INT_MAX))
			return false;

		// Match the ordinary handler's two uses of value2 and the incoming
		// base vertex. Capture already proved the common declaration, pipeline
		// and indexed triangle-list topology of the first packet.
		const RenderRigidRange range = { draw.vertices, draw.minVertex, draw.minVertex,
			draw.triangles * 3U, draw.startIndex, static_cast<int>(draw.baseVertex) };
		const bool sameDraw = geometry == m_geometry && rigid_instancing_detail::EqualRange(m_packet, range);
		// A mixed prefix already passed the capability and binding checks.
		// Only promotion needs a live sink. Emit checks support again.
		if (!sameDraw && (!rigid_instancing_detail::ValidRangeFields(range) ||
			(!m_mixed && (!rangeSink || !rigid_instancing_detail::RangeShape(m_packet)))))
			return false;
		if (bindings.vertexBuffer != m_packet.vertexBuffer || bindings.indexBuffer != m_packet.indexBuffer ||
			bindings.vertexStride != m_packet.vertexStride || bindings.vertexOffset != m_packet.vertexOffset ||
			bindings.indexOffset != m_packet.indexOffset || bindings.indexFormat != m_packet.indexFormat ||
			bindings.vertexFormat != m_packet.vertexFormat)
			return false;
		for (unsigned int i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i)
			if (bindings.textures[i] != m_packet.textures[i]) return false;
		// Include unused elements. A byte mismatch can be padding, so retain
		// the policy's field comparison on that uncommon path.
		if (memcmp(&bindings.vertexLayout, &m_packet.vertexLayout, sizeof(RenderVertexLayout)) != 0 &&
			!rigid_instancing_detail::Equal(bindings.vertexLayout, m_packet.vertexLayout))
			return false;

		// No promotion or callback is possible without a sink. The last
		// admitted non-world identity also certifies the current light run.
		// Read the live world, which can change independently of that proof.
		if (meshLane && !rangeSink && (!m_runCount || m_ownedProof.base))
		{
			const auto append = [&](const RenderMatrix4 &world) {
				AdmissionDiagnostics::Increment(m_diagnostics.laneWorlds);
				AdmissionDiagnostics::Increment(m_diagnostics.declarations[m_packet.vertexStride == 32 ? 0 : 1]);
				if (m_mixed) m_ranges[m_count] = range;
				AppendWorld(world);
				return true;
			};
			const uint64_t base = m_runCount ? m_ownedProof.base : 0;
#if defined(_M_X64) || defined(__x86_64__)
			if (stream && stream->normalOrZero)
			{
				// The native writer just checked all 16 lanes before publishing.
				// A miss on the determinant proof still needs the full inverse.
				if (const auto *world = stream->LiveWorld(m_identity, base, m_packet.texturePresenceMask))
				{
					float normal[12];
					if (!rigid_instancing_detail::BoundedNonsingularWorld<true>(world->values) &&
						!RigidInstancingWorldValid(*world, normal)) return false;
					AdmissionDiagnostics::Increment(m_diagnostics.streamedWorlds);
					return append(*world);
				}
			}
			else
#else
			(void)stream;
#endif
			{
				RenderMatrix4 world;
				if (LegacyShadowSnapshot::CopyCleanWorld(m_identity, base, m_packet.texturePresenceMask, world))
					return RigidInstancingWorldValid(world) && append(world);
			}
		}

		LegacyShadowSnapshot snapshot;
		const LegacyLogicalState *state = snapshot.TryAcquire();
		if (!state) return false;
		const auto proof = LegacyShadowSnapshot::Proof(*state);
		if ((!m_runCount && proof.nonWorld != m_identity) ||
			state->texturePresenceMask != m_packet.texturePresenceMask ||
			!RigidInstancingWorldValid(state->constants.world))
			return false;

		// First lighting promotion stays in Capture. An already promoted
		// prefix needs no sink, command admission, or capability call here.
		if (m_runCount)
		{
			if (!proof.base || proof.base != m_ownedProof.base ||
				!AcceptLighting(*state, proof.nonWorld == m_identity, nullptr)) return false;
			m_identity = proof.nonWorld;
		}
		if (!sameDraw && !m_mixed && !PromoteToRanges(*rangeSink)) return false;
		AdmissionDiagnostics::Increment(m_diagnostics.declarations[m_packet.vertexStride == 32 ? 0 : 1]);
		if (m_mixed) m_ranges[m_count] = range;
		AppendWorld(state->constants.world);
		return true;
	}
#endif

	GameRigidCaptureResult Capture(GameRigidDrawSink &sink,
		const NativeDrawPacket &packet, const LegacyLogicalState &state,
		uint64_t epoch, uint64_t geometry, uint64_t category,
		bool enabled)
	{
		if (m_emitting)
		{
			m_failure = RENDER_RESULT_FAILED;
			return GAME_RIGID_FAILED;
		}
		if (m_failure != RENDER_RESULT_OK) return GAME_RIGID_FAILED;
		if (enabled) AdmissionDiagnostics::Increment(m_diagnostics.declarations[
			packet.vertexStride == 32 ? 0 : packet.vertexStride == 36 ? 1 : 2]);
		const bool eligible = enabled && geometry != 0 && category != 0 &&
			RigidInstancingDrawEligible(packet, state);
#ifdef _WIN64
		// Only a live lease can certify unchanged non-world state. Never
		// retain its address or accept a caller-provided identity.
		const uint64_t identity = eligible ? LegacyShadowSnapshot::NonWorldIdentity(state) : 0;
		const bool sameState = identity != 0 && identity == m_identity;
#else
		const uint64_t identity = 0;
		const bool sameState = false;
#endif
		if (!eligible || (m_count != 0 &&
			!CanAppend(sink, packet, state, epoch, geometry, category, sameState)))
		{
			if (m_measureBoundaries && m_count)
				MeasureBoundary(packet, state, epoch, geometry, category, eligible);
			if (Emit(sink) != RENDER_RESULT_OK) return GAME_RIGID_FAILED;
		}
		if (!eligible)
		{
			if (enabled)
			{
				++m_metrics.rejectedDraws;
				RecordRejection(packet, state, geometry, category);
			}
			return GAME_RIGID_ORDINARY_REQUIRED;
		}
		StoreEligible(packet, state, epoch, geometry, category, identity);
		return GAME_RIGID_PENDING_OWNED;
	}

private:
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	friend class ::NativeW3D2;
	// After a successful streamed draw, the same uninterrupted page can
	// use the next *uncommitted* slot as its conversion buffer. Never lend
	// even an empty slot during Emit, which can still read the old prefix.
	RenderMatrix4 *PageSlot(uint64_t epoch, uint64_t category)
	{
		if (!m_count || m_count >= RENDER_RIGID_INSTANCE_MAX || m_emitting ||
			m_failure != RENDER_RESULT_OK || !m_identity || (m_runCount && !m_ownedProof.base) ||
			epoch != m_epoch || category != m_category) return nullptr;
		return m_worlds + m_count;
	}

	void AccountPage(unsigned int narrow, unsigned int colored)
	{
		const unsigned int count = narrow + colored;
		AdmissionDiagnostics::Add(m_diagnostics.streamedDraws, count);
		AdmissionDiagnostics::Add(m_diagnostics.streamedWorlds, count);
		AdmissionDiagnostics::Add(m_diagnostics.laneWorlds, count);
		AdmissionDiagnostics::Add(m_diagnostics.declarations[0], narrow);
		AdmissionDiagnostics::Add(m_diagnostics.declarations[1], colored);
		AdmissionDiagnostics::Add(m_diagnostics.accepted[0], narrow);
		AdmissionDiagnostics::Add(m_diagnostics.accepted[1], colored);
	}

	// The previous draw under this same pin already matched every binding.
	// No intervening command, callback or prefix change may pass that proof
	// here. Still check the range and the current non-world and light state.
	// Match the native writer's specialization so a streamed append needs
	// neither the ordinary scratch matrix nor its second classification.
	template<bool Streaming, bool InPlace = false>
	bool TryStreamLane(const MeshTriangles &draw, uint64_t epoch, uint64_t geometry, uint64_t category,
		const MeshWorldStream *stream)
	{
		static_assert(!InPlace || Streaming);
		// PageSlot proved the same prefix before the local light and world
		// commands. The actual geometry, range and live shadow are per draw.
		if constexpr (!InPlace)
			if (!PageSlot(epoch, category)) return false;
		if (!geometry || draw.baseVertex > static_cast<unsigned int>(INT_MAX) || draw.triangles > UINT_MAX / 3U)
			return false;
		const RenderRigidRange range = {draw.vertices, draw.minVertex, draw.minVertex,
			draw.triangles * 3U, draw.startIndex, static_cast<int>(draw.baseVertex)};
		if (m_mixed)
		{
			if (!rigid_instancing_detail::ValidRangeFields(range)) return false;
		}
		else if (m_geometry != geometry || !rigid_instancing_detail::EqualRange(m_packet, range))
			return false;

		const auto append = [&](const RenderMatrix4 &world) {
			// Record only the sufficient numeric proof, never the scalar
			// inverse fallback. Include the sticky flags in the comparison:
			// clearing one must restore the ordinary producer evaluation.
			static_assert(RENDER_RIGID_INSTANCE_MAX <= 32, "one bit per immutable world");
			const unsigned int controls = _mm_getcsr();
			if ((controls & _MM_MASK_MASK) == _MM_MASK_MASK)
			{
				if (m_worldControls != controls) m_certifiedWorlds = 0;
				m_worldControls = controls;
				m_certifiedWorlds |= 1U << m_count;
			}
			if (m_mixed) m_ranges[m_count] = range;
			if constexpr (InPlace)
			{
				// The page publishes its private diagnostics together. Gameplay
				// metrics and the actual prefix advance here, in encounter order.
				++m_count;
				++m_metrics.capturedDraws;
			}
			else
			{
				AdmissionDiagnostics::Increment(m_diagnostics.streamedDraws);
				AdmissionDiagnostics::Increment(m_diagnostics.laneWorlds);
				AdmissionDiagnostics::Increment(m_diagnostics.declarations[m_packet.vertexStride == 32 ? 0 : 1]);
				AppendWorld(world);
			}
			return true;
		};
		const uint64_t base = m_runCount ? m_ownedProof.base : 0;
		if constexpr (Streaming)
		{
			if (!stream->normalOrZero) return false;
			// The clean light check observed this same non-world state under
			// the current pin. Still use the newly published world and test
			// its determinant after the draw's independent readiness poll.
			const bool chained = stream->lightWorld && stream->lightIdentity == m_identity &&
				(!base || stream->lightBase == base) && stream->lightMask == m_packet.texturePresenceMask;
			const auto *world = chained ? stream->lightWorld :
				stream->LiveWorld(m_identity, base, m_packet.texturePresenceMask);
			if (!world) return false;
			// In-place publication copied this exact slot into the live world.
			// Only the draw's queue poll and local checks intervened.
			if constexpr (InPlace) world = &m_worlds[m_count];
			if (!rigid_instancing_detail::BoundedNonsingularWorld<true>(world->values)) return false;
			if (chained) AdmissionDiagnostics::Increment(m_diagnostics.lightChains);
			if constexpr (!InPlace) AdmissionDiagnostics::Increment(m_diagnostics.streamedWorlds);
			return append(*world);
		}
		else
		{
			RenderMatrix4 world;
			return LegacyShadowSnapshot::CopyCleanWorld(m_identity, base, m_packet.texturePresenceMask, world) &&
				rigid_instancing_detail::BoundedNonsingularWorld(world.values) && append(world);
		}
	}

	// Only the private native sink can present the exact array during Emit.
	// The producer owns these copies until the queue accepts its own payload.
	unsigned int CertifiedWorlds(const RenderMatrix4 *worlds, unsigned int count)
	{
		if (!m_emitting || m_failure != RENDER_RESULT_OK || !m_certifiedWorlds ||
			worlds != m_worlds || count != m_emittingCount || _mm_getcsr() != m_worldControls)
			return 0;
		AdmissionDiagnostics::Increment(m_diagnostics.certifiedGroups);
		return m_certifiedWorlds;
	}

	// Only the aggregate's exact queue and stack sink can enter here.
	// This is the non-emitting subset of Capture. A range capability read
	// is safe on that queue, but the first light storage allocation must
	// still run under normal hint and failure scopes.
	bool TryPackLane(GameRigidDrawSink &sink, const NativeDrawPacket &packet,
		const LegacyLogicalState &state, uint64_t epoch, uint64_t geometry, uint64_t category)
	{
		if (m_emitting || m_failure != RENDER_RESULT_OK || !geometry || !category ||
			!RigidInstancingDrawEligible(packet, state)) return false;
		const uint64_t identity = LegacyShadowSnapshot::NonWorldIdentity(state);
		if (!identity) return false;
		if (m_count)
		{
			const bool sameState = identity == m_identity;
			// A different identity may be a lighting change. Without
			// existing storage, even an otherwise valid draw goes back.
			if ((!sameState && !m_lightRuns) ||
				!CanAppend(sink, packet, state, epoch, geometry, category, sameState))
				return false;
			AdmissionDiagnostics::Increment(m_diagnostics.packedPromotions);
		}
		else AdmissionDiagnostics::Increment(m_diagnostics.packedStarts);
		AdmissionDiagnostics::Increment(m_diagnostics.declarations[packet.vertexStride == 32 ? 0 : 1]);
		StoreEligible(packet, state, epoch, geometry, category, identity);
		return true;
	}
#endif

	void StoreEligible(const NativeDrawPacket &packet, const LegacyLogicalState &state,
		uint64_t epoch, uint64_t geometry, uint64_t category, uint64_t identity)
	{
		if (m_count == 0)
		{
			m_packet = packet;
#ifdef _WIN64
			StoreFirstState(state);
#else
			m_state = state;
#endif
			m_epoch = epoch;
			m_geometry = geometry;
			m_category = category;
		}
#ifdef _WIN64
		m_identity = identity;
#else
		(void)identity;
#endif
		if (m_mixed) m_ranges[m_count] = rigid_instancing_detail::RangeOf(packet);
		AppendWorld(state.constants.world);
	}

public:
#ifdef _WIN64
	// Exactly the successful empty path through Flush and Emit. Emission
	// recursion, latched failures and real draws retain the full barrier.
	bool TryFlushEmptyPrefix()
	{
		if (m_count || m_emitting || m_failure != RENDER_RESULT_OK) return false;
		ClearPrefix();
		return true;
	}
#endif

	RenderResult Flush(GameRigidDrawSink &sink)
	{
		if (m_measureBoundaries && m_count && !m_emitting && m_failure == RENDER_RESULT_OK)
		{
			m_boundaries.Add(BoundaryStats::Barrier, m_count);
#ifdef _WIN64
			m_measureBoundaries->Finish(m_count, false);
#endif
		}
		return Emit(sink);
	}

private:
	void MeasureBoundary(const NativeDrawPacket &packet, const LegacyLogicalState &state,
		uint64_t epoch, uint64_t geometry, uint64_t category, bool eligible)
	{
		const auto record = [&](const LegacyLogicalState &previous) {
			const auto reason = BoundaryReason(previous, packet, state, epoch, geometry, category, eligible);
			m_boundaries.Add(reason, m_count);
#ifdef _WIN64
			const bool compatible = eligible && MeasureTransition(previous, reason, packet, state, epoch, category);
			m_measureBoundaries->Finish(m_count, compatible);
#endif
		};
#ifdef _WIN64
		if (m_runCount)
		{
			LegacyLogicalState last = m_state;
			ApplyLighting(last, m_lightRuns[m_runCount - 1]);
			record(last);
			return;
		}
#endif
		record(m_state);
	}

#ifdef _WIN64
	bool MeasureTransition(const LegacyLogicalState &previous, BoundaryStats::Reason reason, const NativeDrawPacket &packet,
		const LegacyLogicalState &state, uint64_t epoch, uint64_t category) const
	{
		using namespace rigid_instancing_detail;
		using Row = AdjacencyStats::Row;
		auto &stats = *m_measureBoundaries;
		const auto record = [&](Row row) { stats.Add(row, m_count); };
		const auto proof = LegacyShadowSnapshot::Proof(state);
		const bool sameBase = proof.base && proof.base == m_ownedProof.base;
		const bool bindings = EqualBindings(m_packet, packet);
		const bool sameState = RigidInstancingSharedStateEqual(previous, state);
		record(Row::EligiblePair);
		if (bindings) record(Row::SameBindings);
		if (sameBase) record(Row::SameBaseProof);
		if (proof.nonWorld && proof.nonWorld == (m_runCount ? m_identity : m_ownedProof.nonWorld))
			record(Row::SameNonWorldProof);
		if (sameState) record(Row::EqualNonWorld);
		if (!bindings || epoch != m_epoch || category != m_category) return false;

		// Independent of the proof and old reason precedence. Replacing only
		// lighting must leave every other shared field exactly equal.
		const auto &a = previous.constants, &b = state.constants;
		LegacyFixedFunctionConstants relaxed = a;
		relaxed.globalAmbient = b.globalAmbient;
		bool mask = false, point = false, active = false, disabled = false;
		bool type = false, position = false, attenuation = false;
		bool ambient = false, specular = false, cone = false, diffuse = false, direction = false;
		bool returns = stats.havePrevious && Equal(stats.previousAmbient, b.globalAmbient);
		for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		{
			const auto &x = a.lights[i], &y = b.lights[i];
			relaxed.lights[i] = y;
			returns = returns && Equal(stats.previous[i], y);
			if (Equal(x, y)) continue;
			active |= x.enabled || y.enabled;
			disabled |= !x.enabled && !y.enabled;
			mask |= x.enabled != y.enabled;
			point |= (x.enabled && x.type == RENDER_LIGHT_POINT) || (y.enabled && y.type == RENDER_LIGHT_POINT);
			type |= x.type != y.type;
			position |= !Equal(x.position, y.position);
			attenuation |= !Equal(x.range, y.range) || !Equal(x.attenuation0, y.attenuation0) ||
				!Equal(x.attenuation1, y.attenuation1) || !Equal(x.attenuation2, y.attenuation2);
			ambient |= !Equal(x.ambient, y.ambient);
			specular |= !Equal(x.specular, y.specular);
			diffuse |= !Equal(x.diffuse, y.diffuse);
			direction |= !Equal(x.direction, y.direction);
			cone |= !Equal(x.falloff, y.falloff) || !Equal(x.theta, y.theta) || !Equal(x.phi, y.phi);
		}
		const bool sameMask = m_state.texturePresenceMask == state.texturePresenceMask;
		const bool shared = sameMask && Equal(m_state.pipeline, state.pipeline) && Equal(relaxed, b);
		if (reason == BoundaryStats::Other)
		{
			if (sameState) record(Row::OtherIdentical);
			else if (!sameMask) record(Row::OtherTextureMask);
			else if (!Equal(a.fog, b.fog)) record(Row::OtherFog);
			else if (!shared) record(Row::OtherNonLighting);
			else if (mask) record(Row::OtherEnabledMask);
			else if (point) record(Row::OtherPoint);
			else if (!active && disabled) record(Row::OtherDisabled);
			else record(Row::OtherRemainingLight);
		}
		if (!shared || !RangeShape(m_packet) || !RangeShape(packet)) return false;
		record(Row::Compatible);
		if (sameBase) record(Row::CompatibleBaseProof);
		if (sameState) record(Row::CompatibleSameState);
		else
		{
			record(Row::LightingChange);
			// Measure adjacency against the LAST draw, even in a mixed run.
			// A gap in the declared spans says nothing about initialized bytes.
			const auto last = m_mixed ? m_ranges[m_count - 1] : RangeOf(m_packet);
			const int64_t end = static_cast<int64_t>(last.minimumVertexIndex) + last.baseVertex + last.vertexCount;
			const int64_t start = static_cast<int64_t>(packet.minimumVertexIndex) + packet.baseVertex;
			const unsigned int indexEnd = last.startIndex + last.indexCount;
			if (EqualRange(packet, last)) record(Row::LightingSameRange);
			if (m_mixed) record(Row::LightingMixedPrefix);
			if (start > end) record(Row::VertexGap);
			if (packet.startIndex > indexEnd) record(Row::IndexGap);
			if (start == end && packet.startIndex == indexEnd) record(Row::Contiguous);
			if (point) record(Row::LightingPoint);
			if (mask) record(Row::LightingMask);
			if (type) record(Row::LightingType);
			if (position) record(Row::LightingPosition);
			if (attenuation) record(Row::LightingAttenuation);
			if (ambient) record(Row::LightingAmbient);
			if (specular) record(Row::LightingSpecular);
			if (cone) record(Row::LightingCone);
			if (!Equal(a.globalAmbient, b.globalAmbient)) record(Row::LightingGlobalAmbient);
			if (diffuse) record(Row::LightingDiffuse);
			if (direction) record(Row::LightingDirection);
			if (disabled) record(Row::LightingDisabled);
			if (returns) record(Row::LightingReturn);
		}
		stats.previousAmbient = a.globalAmbient;
		memcpy(stats.previous, a.lights, sizeof(stats.previous));
		stats.havePrevious = true;
		return true;
	}

	void StoreFirstState(const LegacyLogicalState &state)
	{
		// The previous first state stays private and immutable through Emit.
		// Matching base serials certify every byte except world and the
		// contiguous material-through-ambient block, even across a split.
		const auto proof = LegacyShadowSnapshot::Proof(state);
		if (proof.base && proof.base == m_ownedProof.base)
		{
			m_state.constants.world = state.constants.world;
			if (proof.nonWorld != m_ownedProof.nonWorld)
			{
				const size_t first = offsetof(LegacyFixedFunctionConstants, material);
				const size_t end = offsetof(LegacyFixedFunctionConstants, clipPlanes);
				memcpy(reinterpret_cast<unsigned char *>(&m_state.constants) + first,
					reinterpret_cast<const unsigned char *>(&state.constants) + first, end - first);
			}
		}
		else
			memcpy(&m_state, &state, sizeof(m_state));
		m_ownedProof = proof;
	}
#endif

	bool CanAppend(GameRigidDrawSink &sink, const NativeDrawPacket &packet,
		const LegacyLogicalState &state, uint64_t epoch, uint64_t geometry,
		uint64_t category, bool sameState)
	{
		using namespace rigid_instancing_detail;
		if (m_count == RENDER_RIGID_INSTANCE_MAX || m_epoch != epoch ||
			m_category != category || !EqualBindings(m_packet, packet))
			return false;
		const bool sameDraw = m_geometry == geometry && EqualRange(m_packet, packet);
		if (!sameDraw && (!RangeShape(packet) || (!m_mixed && !RangeShape(m_packet))))
			return false;
#ifdef _WIN64
		if (m_runCount || !sameState)
		{
			// Never compare a lit prefix to draw zero alone. Its last
			// lighting change defines the current state. Only a live,
			// matching nonzero base permits a lighting change.
			const auto proof = LegacyShadowSnapshot::Proof(state);
			if (proof.base && proof.base == m_ownedProof.base)
			{
				if (!AcceptLighting(state, sameState, &sink)) return false;
			}
			else if (m_runCount || !RigidInstancingSharedStateEqual(m_state, state)) return false;
		}
#else
		if (!sameState && !RigidInstancingSharedStateEqual(m_state, state)) return false;
#endif
		return sameDraw || m_mixed || PromoteToRanges(sink);
	}

#ifdef _WIN64
	// The caller has checked capacity, bindings and any changed range. A nonzero
	// base certifies the immutable draw except world, material, lights,
	// fog and global ambient. Check material and fog independently.
	bool AcceptLighting(const LegacyLogicalState &state, bool sameState, GameRigidDrawSink *promotion)
	{
		using rigid_instancing_detail::Equal;
		if (sameState) return true;
		const auto &c = state.constants;
		if (!Equal(c.material, m_state.constants.material) || !Equal(c.fog, m_state.constants.fog))
			return false;
		const auto *last = m_runCount ? &m_lightRuns[m_runCount - 1] : nullptr;
		const auto *lights = last ? last->lights : m_state.constants.lights;
		bool same = Equal(c.globalAmbient, last ? last->globalAmbient : m_state.constants.globalAmbient);
		for (unsigned int i = 0; same && i < LEGACY_LIGHT_COUNT; ++i)
			same = Equal(c.lights[i], lights[i]);
		if (same) return true;
		// Even identical geometry needs valid R16 ranges for lit submission.
		if (!last && (!promotion || state.texturePresenceMask != m_packet.texturePresenceMask ||
			!rigid_instancing_detail::RangeShape(m_packet) || !PromoteToRanges(*promotion, true)))
			return false;

		// At most one change per draw after the first. Keep the shared
		// snapshot unmodified for replay and for its original base proof.
		auto &run = m_lightRuns[m_runCount++];
		run.first = m_count;
		run.globalAmbient = c.globalAmbient;
		memcpy(run.lights, c.lights, sizeof(run.lights));
		return true;
	}

	static void ApplyLighting(LegacyLogicalState &state, const RenderRigidLightRun &run)
	{
		state.constants.globalAmbient = run.globalAmbient;
		memcpy(state.constants.lights, run.lights, sizeof(run.lights));
	}
#endif

	bool PromoteToRanges(GameRigidDrawSink &sink, bool lit = false)
	{
		// No capability query or range stores on the homogeneous path. Guard
		// the optional sink call just as we guard the eventual submission.
		bool supported = false;
		m_emitting = true;
		try
		{
#ifdef _WIN64
			if (lit)
			{
				supported = sink.SupportsLitRigidRanges();
				// Allocate once after a positive probe, never per frame.
				// Allocation failure leaves the old group intact for Emit.
				if (supported && !m_triedLightStorage && m_count && m_failure == RENDER_RESULT_OK)
				{
					m_triedLightStorage = true;
					m_lightRuns.reset(new (std::nothrow) RenderRigidLightRun[RENDER_RIGID_INSTANCE_MAX - 1]);
				}
				supported = supported && m_lightRuns != nullptr;
			}
			else
#else
			(void)lit;
#endif
				supported = sink.SupportsRigidRanges();
		}
		catch (...) { m_failure = RENDER_RESULT_FAILED; }
		m_emitting = false;
		if (m_failure != RENDER_RESULT_OK || !m_count)
		{
			ClearPrefix();
			if (m_failure == RENDER_RESULT_OK) m_failure = RENDER_RESULT_FAILED;
			return false;
		}
		if (!supported) return false;
		if (m_mixed) return true; // Preserve any previous range changes.

		// Every prior world used exactly the first range. Materialize that
		// prefix only once, retaining the original packet and its draw proof.
		const RenderRigidRange first = rigid_instancing_detail::RangeOf(m_packet);
		for (unsigned int i = 0; i < m_count; ++i) m_ranges[i] = first;
		m_mixed = true;
		return true;
	}

	BoundaryStats::Reason BoundaryReason(const LegacyLogicalState &previous,
		const NativeDrawPacket &packet, const LegacyLogicalState &state,
		uint64_t epoch, uint64_t geometry, uint64_t category, bool eligible) const
	{
		using rigid_instancing_detail::Equal;
		if (!eligible) return BoundaryStats::Excluded;
		if (m_count == RENDER_RIGID_INSTANCE_MAX) return BoundaryStats::Capacity;
		if (m_epoch != epoch) return BoundaryStats::Epoch;
		if (m_category != category) return BoundaryStats::Category;
		if (m_geometry != geometry) return BoundaryStats::Geometry;
		if (!RigidInstancingPacketEqual(m_packet, packet)) return BoundaryStats::Packet;
		if (!Equal(m_state.pipeline, state.pipeline)) return BoundaryStats::Pipeline;
		const LegacyFixedFunctionConstants &a = previous.constants, &b = state.constants;
		if (!Equal(a.material, b.material)) return BoundaryStats::Material;
		bool ambient = !Equal(a.globalAmbient, b.globalAmbient), diffuse = false, direction = false;
		LegacyFixedFunctionConstants relaxed = a;
		relaxed.globalAmbient = b.globalAmbient;
		for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		{
			diffuse |= !Equal(a.lights[i].diffuse, b.lights[i].diffuse);
			direction |= !Equal(a.lights[i].direction, b.lights[i].direction);
			relaxed.lights[i].diffuse = b.lights[i].diffuse;
			relaxed.lights[i].direction = b.lights[i].direction;
		}
		if (m_state.texturePresenceMask != state.texturePresenceMask || !Equal(relaxed, b))
			return BoundaryStats::Other;
		if (ambient && !diffuse && !direction) return BoundaryStats::AmbientOnly;
		if (diffuse && !ambient && !direction) return BoundaryStats::DiffuseOnly;
		if (direction && !ambient && !diffuse) return BoundaryStats::DirectionOnly;
		return BoundaryStats::MultipleLights;
	}

	void ClearPrefix()
	{
		m_mixed = false;
		m_count = 0;
#ifdef _WIN64
		m_runCount = 0;
#endif
	}

	RenderResult Emit(GameRigidDrawSink &sink)
	{
		if (m_emitting) return RENDER_RESULT_OK;
		if (m_failure != RENDER_RESULT_OK) return m_failure;
		const unsigned int count = m_count;
		const bool mixed = m_mixed;
#ifdef _WIN64
		const unsigned int runCount = m_runCount;
#endif
		ClearPrefix(); // Never replay after admission, failure, or recursive entry.
		if (count == 0) return RENDER_RESULT_OK;
#ifdef RTS_HAS_MESH_PROFILE
		mesh_profile::Scope emissionTiming(mesh_profile::Emission);
#endif
		m_emitting = true;
#ifdef _WIN64
		m_emittingCount = count;
#endif
		RenderResult result = RENDER_RESULT_UNSUPPORTED;
		try
		{
			if (count > 1)
			{
#ifdef _WIN64
				if (runCount)
				{
					if (sink.SupportsLitRigidRanges() && m_failure == RENDER_RESULT_OK)
						result = sink.LitRanges(m_state, m_packet, m_worlds, m_ranges, count,
							m_lightRuns.get(), runCount);
				}
				else
#endif
				if (!mixed)
					result = sink.Instanced(m_state, m_packet, m_worlds, count);
				else if (sink.SupportsRigidRanges() && m_failure == RENDER_RESULT_OK)
					result = sink.Ranges(m_state, m_packet, m_worlds, m_ranges, count);
				if (result == RENDER_RESULT_OK)
				{
					++m_metrics.instancedBatches;
					m_metrics.instancedInstances += count;
#ifdef _WIN64
					if (runCount && m_measureBoundaries && m_failure == RENDER_RESULT_OK)
					{
						auto &stats = *m_measureBoundaries;
						stats.lit.Add(count);
						const uint64_t limit = ~static_cast<uint64_t>(0);
						stats.lightChanges = stats.lightChanges > limit - runCount ?
							limit : stats.lightChanges + runCount;
					}
#endif
					if (mixed && m_measureBoundaries)
					{
						AdmissionDiagnostics::Increment(m_boundaries.rangeBatches);
						const uint64_t limit = ~static_cast<uint64_t>(0);
						m_boundaries.rangeDraws = m_boundaries.rangeDraws > limit - count ?
							limit : m_boundaries.rangeDraws + count;
					}
				}
				else if (result == RENDER_RESULT_UNSUPPORTED && m_failure == RENDER_RESULT_OK)
				{
					++m_metrics.unsupportedFallbacks;
#ifdef _WIN64
					if (runCount && m_measureBoundaries) m_measureBoundaries->litFallbacks.Add(count);
#endif
					if (mixed && m_measureBoundaries)
						AdmissionDiagnostics::Increment(m_boundaries.rangeFallbacks);
				}
			}
			else ++m_metrics.singletonOrdinary;
			if (m_failure != RENDER_RESULT_OK) result = m_failure;
			if (result == RENDER_RESULT_UNSUPPORTED)
			{
				// The owned snapshot already contains the first world. Reentry
				// cannot replace it while m_emitting is set.
#ifdef _WIN64
				unsigned int active = 0;
#endif
				for (unsigned int i = 0; i < count; ++i)
				{
					if (i == 0)
					{
#ifdef _WIN64
						LegacyShadowSnapshot::RigidEmission emission(m_state, m_ownedProof);
#endif
						result = sink.Ordinary(m_state, m_packet);
					}
					else
					{
						LegacyLogicalState state = m_state;
						state.constants.world = m_worlds[i];
#ifdef _WIN64
						if (active < runCount && m_lightRuns[active].first == i) ++active;
						if (active) ApplyLighting(state, m_lightRuns[active - 1]);
#endif
						if (mixed)
						{
							NativeDrawPacket packet = m_packet;
							rigid_instancing_detail::ApplyRange(packet, m_ranges[i]);
							result = sink.Ordinary(state, packet);
						}
						else result = sink.Ordinary(state, m_packet);
					}
					if (count > 1) ++m_metrics.ordinaryFallbackDraws;
					if (m_failure != RENDER_RESULT_OK) result = m_failure;
					if (result != RENDER_RESULT_OK) break;
				}
			}
		}
		catch (...) { result = RENDER_RESULT_FAILED; }
		m_emitting = false;
#ifdef _WIN64
		m_certifiedWorlds = m_emittingCount = 0;
		if (runCount && m_measureBoundaries && result != RENDER_RESULT_OK)
			m_measureBoundaries->litFailures.Add(count);
#endif
		if (result != RENDER_RESULT_OK) m_failure = result;
		return result;
	}

public:
	// Device/frame failure has already cancelled admission. Do not manufacture
	// ordinary output against a lost target or a replacement resource table.
	void Abandon()
	{
		ClearPrefix();
#ifdef _WIN64
		m_certifiedWorlds = m_emittingCount = 0;
		if (m_measureBoundaries) m_measureBoundaries->EndRun();
#endif
		m_failure = m_emitting ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
	}

private:
	void AppendWorld(const RenderMatrix4 &world)
	{
#ifdef _WIN64
		if (!m_count) m_certifiedWorlds = 0;
#endif
		m_worlds[m_count++] = world;
		++m_metrics.capturedDraws;
		AdmissionDiagnostics::Increment(m_diagnostics.accepted[
			m_packet.vertexStride == 32 ? 0 : 1]);
	}

	void RecordRejection(const NativeDrawPacket &packet,
		const LegacyLogicalState &state, uint64_t geometry, uint64_t category)
	{
		unsigned int reason = 6; // world is the last eligibility gate
		if (geometry == 0 || category == 0) reason = 0;
		else if (!packet.indexed || packet.indexCount == 0 || packet.vertexCount == 0) reason = 1;
		else if ((packet.vertexStride != 32 && packet.vertexStride != 36) ||
			packet.vertexStride != packet.vertexLayout.stride ||
			packet.vertexFormat != RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 ||
			!IsRigidInstancingLayout(packet.vertexLayout)) reason = 2;
		else if (packet.topology != RENDER_PRIMITIVE_TRIANGLE_LIST) reason = 3;
		else if (state.pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			state.pipeline.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION) reason = 4;
		else if (state.pipeline.blend.blendEnable || state.pipeline.alphaTestEnable ||
			state.pipeline.nPatchEnable) reason = 5;
		AdmissionDiagnostics::Increment(m_diagnostics.rejected[reason]);
	}
	GameRigidDrawBatch(const GameRigidDrawBatch &);
	GameRigidDrawBatch &operator=(const GameRigidDrawBatch &);
	NativeDrawPacket m_packet;
	LegacyLogicalState m_state;
	RenderMatrix4 m_worlds[RENDER_RIGID_INSTANCE_MAX];
	RenderRigidRange m_ranges[RENDER_RIGID_INSTANCE_MAX];
	bool m_mixed = false;
#ifdef _WIN64
	bool m_triedLightStorage = false; // An allocation miss keeps the ordinary path for this owner.
#endif
	unsigned int m_count;
	uint64_t m_epoch;
	uint64_t m_geometry;
	uint64_t m_category;
#ifdef _WIN64
	uint64_t m_identity;
	LegacyShadowSnapshot::DrawProof m_ownedProof{};
	std::unique_ptr<RenderRigidLightRun[]> m_lightRuns;
	unsigned int m_runCount = 0;
	unsigned int m_certifiedWorlds = 0, m_worldControls = 0, m_emittingCount = 0;
#endif
	RenderResult m_failure;
	bool m_emitting;
	GameRigidDrawMetrics m_metrics;
	AdmissionDiagnostics m_diagnostics;
#ifdef _WIN64
	std::unique_ptr<AdjacencyStats> m_measureBoundaries;
	static_assert(sizeof(m_measureBoundaries) == sizeof(uint64_t), "one diagnostics switch");
#else
	bool m_measureBoundaries = false;
#endif
	BoundaryStats m_boundaries;
};

} }
#endif
