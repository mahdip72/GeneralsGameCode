#ifndef RTS_WW3D2_NATIVEW3D2_H
#define RTS_WW3D2_NATIVEW3D2_H

#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderGameClientNative.h"
#include "Renderer/GameRigidDrawBatch.h"
#include "nativew3dsorting.h"
#include "nativew3dline.h"

#include <memory>
#include <vector>

// A narrow native WW3D entry point.  It owns the lifetime ordering between
// the facade and the resource registry; gameplay integration follows only as
// individual legacy classes are migrated to this target.  The aggregate is
// render-owner-thread affine: initialization, commands, and shutdown must run
// on the thread that owns its resource state. Destruction may arrive from a
// worker; owned backend teardown is then transferred to the owner queue.
class NativeW3D2 : public rts::render::IGameRenderClientNativeOwner,
	public rts::render::NativeSortedGeometrySink
{
public:
	NativeW3D2();
	~NativeW3D2();

	rts::render::RenderResult Initialize(void *window,
		const rts::render::NativeW3DRendererDescriptor &descriptor);
	// Product cutover seam: borrow the bridge-owned backend instead of creating
	// a second device.  The bridge retains backend ownership and publishes a
	// replacement context after successful recovery.
	rts::render::RenderResult AttachBackend(
		rts::render::IRenderDevice *device,
		rts::render::IRenderContext *context);
	rts::render::RenderResult ReplaceBackendContext(
		rts::render::IRenderContext *context);
	rts::render::RenderResult DrainResourceCleanup(
		unsigned int maxCommands, unsigned int *drained);
	rts::render::RenderResult PublishThreadedCompletion(
		rts::render::NativeW3DSubmissionSequence submissionSequence,
		bool resourceFailure);
	rts::render::RenderResult RecoverDevice();
	rts::render::RenderResult Shutdown();
	bool IsAttachedToBorrowedBackend() const;
	rts::render::NativeW3DRenderer &Renderer();
	rts::render::NativeW3DResources &Resources();

	// IGameRenderClientNativeOwner implementation.  These methods are the
	// sole native GameEngineDevice command boundary; callers submit logical
	// state and opaque handles without constructing a second backend.
	virtual bool IsInitialized() const;
	virtual bool IsOperational() const;
	virtual bool IsReadyForRendering() const { return IsOperational(); }
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// Include nativew3d2ready.h at the call site. Only for an exact NativeW3D2
	// held under a live command pin. Does not admit the command itself.
	inline bool IsReadyForPinnedRendering() const;
	// Synchronous facade entries. Keep the caller's pin and outer failure
	// notification. Each entry includes its own live readiness check.
	static bool TrySubmitPinnedState(rts::render::IGameRenderClientNativeOwner *owner,
		const rts::render::GameRenderCommand &command, rts::render::RenderResult &result);
	rts::render::RenderResult ReadPinnedBillboardView(rts::render::RenderMatrix4 &view,
		const rts::render::ThreadedRenderOwnerView **next = nullptr);
	// False means no command was started. A handled failure is final.
	bool TryApplyPinnedBillboardShader(unsigned bits, bool inverted, bool &published);
	rts::render::RenderResult BindPinnedTexture(unsigned int stage, rts::render::GameRenderHandle handle,
		bool effect = false, const rts::render::ThreadedRenderOwnerView **next = nullptr);
	rts::render::RenderResult SubmitPinnedBillboard(unsigned int triangles, unsigned int vertices,
		unsigned int stride, unsigned int format, const rts::render::GameSortedIndexedTrianglesUPData &data);
#endif
	// Resource cleanup/reacquire callbacks run on the owner between lifecycle
	// fences. They may rebuild logical shaders while frame/state admission stays
	// closed; the capability gate consumes this narrow predicate separately.
	virtual bool IsRebuildingResources() const;
#ifdef _WIN64
	virtual rts::render::RenderResult SetGameWorldMatrix(
		const rts::render::RenderMatrix4 &world) override;
	// Concrete sorted emitters only. Each method admits a separate command.
	rts::render::RenderResult SetGameViewMatrix(const rts::render::RenderMatrix4 &view);
	// Omit identical particle state only when neither a completion nor a rigid flush needs service.
	bool CanReuseParticlePublication() const { return ReadyForPinnedCommand(true) && m_rigidDrawBatch.Count() == 0; }
	rts::render::RenderResult BindGameSortedIndex(const unsigned short *indices,
		unsigned int indexCount);
	rts::render::RenderResult BindGameSortedVertex(const void *vertices,
		unsigned int vertexCount, unsigned int stride, unsigned int fvf);
	rts::render::RenderResult DrawGameSortedStreak(const rts::render::GameBoundingSphere &sphere,
		unsigned int triangles, unsigned int vertices);
	virtual rts::render::RenderResult SubmitGameMesh(unsigned int baseVertex,
		unsigned short startIndex, unsigned short triangles, unsigned short minVertex,
		unsigned short vertices) override;
	virtual rts::render::RenderResult ReadGameTransform(unsigned int slot,
		rts::render::RenderMatrix4 &matrix) override;
	virtual rts::render::RenderResult BindGameTexture(unsigned int stage,
		rts::render::GameRenderHandle handle) override;
	virtual rts::render::RenderResult DrawGameSortedIndexedUP(unsigned int triangles,
		unsigned int vertices, unsigned int stride, unsigned int format,
		const rts::render::GameSortedIndexedTrianglesUPData &data, bool snapshotView) override;
	virtual rts::render::RenderResult SetGameLightEnvironmentSnapshot(
		const rts::render::RenderFloat4 &ambient,
		const rts::render::LegacyLightState (&lights)[rts::render::LEGACY_LIGHT_COUNT]) override;
#endif
	virtual rts::render::RenderResult BeginGameRigidDrawScope(
		const void *geometry, const void *category);
	virtual void EndGameRigidDrawScope();
	virtual rts::render::RenderResult FlushGameRigidDraws();
	virtual void PublishGamePendingDraws();
	virtual rts::render::RenderResult GetGameRigidDrawMetrics(
		rts::render::GameRigidDrawMetrics *metrics) const;
	virtual rts::render::GameRenderTargetKind ActiveRenderTargetKind() const;
	virtual rts::render::RenderResult ExecuteGameRenderCommand(
		const rts::render::GameRenderCommand &command);
	// Valid owner-local viewport requests outside a frame update logical state
	// only; the next Begin applies it before clear/queued-pass activation.
	// In-frame requests update the cache only after command admission succeeds.
	// Admission does not acknowledge owner execution or repair a failed pass.
	virtual rts::render::RenderResult SetGameViewport(
		const rts::render::RenderViewport &viewport);
	virtual rts::render::RenderResult ApplyGameShaderBits(
		unsigned int shaderBits);
	virtual rts::render::RenderResult SetGameRenderState(
		unsigned int state, unsigned int value);
	virtual void SetGameRenderCamera(void *camera);
	virtual rts::render::RenderResult SetGameRenderCameraSnapshot(
		const rts::render::GameCameraSnapshot &snapshot);
	virtual rts::render::RenderResult CreateGameShaderFromAsset(
		const char *assetPath, bool vertexShader, const void *declarationWords,
		unsigned int declarationWordCount, unsigned int usage,
		unsigned int *handle);
	virtual bool DeleteGameShader(bool vertexShader, unsigned int handle);
	virtual void SetGameVertexShader(unsigned int shaderOrFormat);
	virtual void SetGamePixelShader(unsigned int shader);
	virtual void SetGameLegacyVertexProgram(
		rts::render::RenderLegacyVertexProgram program);
	virtual void SetGameLegacyPixelProgram(
		rts::render::RenderLegacyPixelProgram program);
	virtual rts::render::RenderResult SubmitGameTriangles(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet);
	virtual rts::render::RenderResult QueueGameSortedTriangles(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet,
		const void *vertexData, size_t vertexBytes, const void *indexData,
		size_t indexBytes, const rts::render::GameBoundingSphere *sphere);
	virtual rts::render::RenderResult FlushGameSortedTriangles();
	virtual rts::render::RenderResult FlushGameTextureDraws();
	virtual rts::render::RenderResult BeginGameDisplayIteration();
	virtual rts::render::RenderResult ResetGameRenderFrameResources(
		bool frameChanged);
	virtual bool SupportsPointSprites() const;
	virtual bool SupportsDot3() const;
	virtual bool SupportsZBias() const;
	virtual bool SupportsStencil() const;
	virtual bool SupportsNPatches() const;
	virtual bool IsGameTextureFormatSupported(
		rts::render::RenderFormat format) const;
	virtual rts::render::RenderResult SetGameFogState(
		const rts::render::LegacyFogConstants &fog);
	virtual rts::render::RenderResult SetGameLightState(unsigned int index,
		const rts::render::LegacyLightState &light);
	virtual bool IsDebugConsoleDisabled() const;
	virtual rts::render::RenderResult GetTextureFilterCapabilities(
		rts::render::GameTextureFilterCapabilities *capabilities) const;
	virtual unsigned int GetMaxTexturesPerPass() const;
	virtual rts::render::RenderResult InvalidateGameMeshRendererCache();
	virtual rts::render::RenderResult GetGameBackBufferInfo(
		rts::render::RenderBackBufferInfo *info) const;
	virtual rts::render::RenderResult GetGameRenderTargetInfo(
		rts::render::RenderBackBufferInfo *info) const;
	virtual rts::render::RenderResult GetGameActiveColorTargetInfo(
		rts::render::RenderBackBufferInfo *info,
		rts::render::GpuHandle *colorResource) const;
	virtual rts::render::RenderResult QueueGameBackBufferCapture(
		const rts::render::RenderCaptureRequestDescriptor &descriptor,
		rts::render::RenderCaptureHandle *handle);
	virtual unsigned int CancelGameBackBufferCaptures(
		void *consumer, rts::render::RenderResult reason);
	virtual void RequestGameBackBufferCapture();
	virtual bool ConsumeGameBackBufferCaptureSuccess();
	virtual void RecordGameFailure(rts::render::RenderResult result);
	// Explicit failure provenance for this implementation's call sites.
	void RecordGameFailure(rts::render::RenderResult result,
		const char *caller, unsigned int site);

	// NativeSortedGeometrySink implementation.  The sorter passes one
	// transient vertex/index image plus contiguous legacy state groups; this
	// method is the only place those CPU bytes become native resources.
	virtual rts::render::RenderResult SubmitNativeSortedBatch(
		const rts::render::NativeSortedDraw *draws,
		unsigned int drawCount, const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount);
	virtual rts::render::RenderResult SubmitNativeSortedPassBatch(
		const rts::render::NativeSortedPass &pass,
		const rts::render::NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount);

	// Target state is published by the existing bridge/native render-owner
	// lifecycle.  The hooks are intentionally neutral so the bridge can update
	// them without importing title types into this class.
	void SetActiveRenderTargetKind(
		rts::render::GameRenderTargetKind targetKind);
	void SetGameDebugConsoleDisabled(bool disabled);
	// The title ShaderClass owns the process-wide inversion bit.  The adapter
	// publishes that bit before applying a shader so the native pipeline keeps
	// the legacy winding convention without importing title headers here.
	virtual rts::render::RenderResult SetGameShaderCullInverted(
		bool inverted);
	virtual void SetGameCleanupHook(
		rts::render::GameRenderCleanupHook *hook);
	unsigned int DisplayIterationEpoch() const;

private:
	template<class Prepare, class Submit>
	rts::render::RenderResult ReplayCapturedSortedPass(const rts::render::NativeSortedPass &pass,
		Prepare prepare, Submit submit);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	rts::render::RenderResult TrySubmitNativeDeferredSprites(const rts::render::NativeSortedPass &pass,
		const rts::render::DeferredSortedSprites &sprites, bool &accepted) override;
#endif
	rts::render::RenderResult SubmitNativeSortedPassRuns(const rts::render::NativeSortedPass &pass,
		const rts::render::NativeSortedBatch &batch, const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes, unsigned int *submittedDrawCount) override;
	rts::render::RenderResult SubmitNativeSortedBatch(const rts::render::NativeSortedBatch &batch,
		const void *vertexData, size_t vertexBytes, const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount);

	friend class rts::render::NativeW3DRecoveryTestAccess;
	class NativeRigidDrawSink;
#ifdef _WIN64
	friend class rts::render::GameRigidMeshScope;
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
	friend class rts::render::GameMapperStream;
	// Only the synchronous point producer can consume a borrowed command
	// view. No general facade caller may substitute an old owner observation.
	friend struct PackedQuadCommand;
	bool CanWarmBillboards() const { return m_billboardLane.warm; }
	bool TryApplyWarmShader(unsigned bits, bool inverted, bool &published,
		const rts::render::ThreadedRenderOwnerView *previous);
	rts::render::RenderResult SubmitWarmBillboard(unsigned int triangles, unsigned int vertices,
		unsigned int stride, unsigned int format, const rts::render::GameSortedIndexedTrianglesUPData &data,
		const rts::render::ThreadedRenderOwnerView *previous);
	const rts::render::ThreadedRenderOwnerView *PreparePinnedView() const;
	bool ReadyFromView(const rts::render::ThreadedRenderOwnerView &view) const;
	enum class MapperEdit { Material, Matrix, Coordinate, Mode, State };
	template<MapperEdit Edit> rts::render::RenderResult ExecuteMapperEdit(
		const rts::render::ThreadedRenderOwnerView &view,
		const rts::render::GameRenderCommand &command, bool &clean);
	template<MapperEdit Edit> rts::render::RenderResult FinishPolledMapperEdit(
		const rts::render::GameRenderCommand &command, bool &clean);
	template<MapperEdit Edit> bool SubmitMapperEdit(const rts::render::ThreadedRenderOwnerView &view,
		const rts::render::GameRenderCommand &command, bool tread = false);
#endif
	// A miss leaves the command for normal dispatch, including completion service.
	bool TrySetPinnedRigidWorld(const rts::render::RenderMatrix4 &world);
	struct TypedMeshResult { rts::render::RenderResult result; bool written; };
	TypedMeshResult SubmitTypedMesh(unsigned int baseVertex, unsigned short startIndex,
		unsigned short triangles, unsigned short minVertex, unsigned short vertices);
#if defined(_M_X64) || defined(__x86_64__)
	bool TrySetMeshLane(const rts::render::MeshLightEnvironment *lights,
		const rts::render::RenderMatrix4 &world, bool &lightsApplied, bool continuing = false);
	template<bool Streaming, bool SkinIdentity = false, bool InPlace = false>
	bool TrySetMeshLaneValues(const rts::render::MeshLightEnvironment *lights,
		const float (&values)[16], bool &lightsApplied, bool continuing, rts::render::MeshWorldStream *stream);
	template<bool Streaming, bool InPlace = false>
	bool TryAppendLaneDraw(const void *geometry, const void *category,
		const rts::render::GameRigidDrawBatch::MeshTriangles &draw, const rts::render::MeshWorldStream *stream,
		bool sameBindings, const rts::render::ThreadedRenderOwnerView **nextView = nullptr);
#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
	bool WriteRigidPageSlot(const rts::render::MeshLightEnvironment *lights, const Matrix3D &world,
		bool &lightsApplied, const void *geometry, const void *category,
		const rts::render::GameRigidDrawBatch::MeshTriangles &draw, bool &appended,
		const rts::render::ThreadedRenderOwnerView *&view, unsigned int *page);
	bool TrySetSkinWorld(const rts::render::MeshLightEnvironment *lights, bool &lightsApplied,
		bool &flushed);
	bool TryPackLaneDraw(const void *geometry, const void *category,
		const rts::render::GameRigidDrawBatch::MeshTriangles &draw);
#endif
	bool TrySetAndAppendMeshLane(const rts::render::MeshLightEnvironment *lights, const Matrix3D &world,
		bool &lightsApplied, bool continuing, const void *geometry, const void *category,
		const rts::render::GameRigidDrawBatch::MeshTriangles &draw, bool &appended,
		const rts::render::ThreadedRenderOwnerView **categoryView = nullptr, unsigned int *page = nullptr);
	void CountPageWorlds(unsigned int count);
	void FinishRigidPage(unsigned int narrow, unsigned int colored);
#endif
	bool TryAppendPinnedRigidMesh(const void *geometry, const void *category,
		unsigned int baseVertex, unsigned short startIndex, unsigned short triangles,
		unsigned short minVertex, unsigned short vertices);
	// True consumes the draw, including failures handled by the normal handler.
	bool TrySubmitJoinedRigidMesh(const void *geometry, const void *category,
		unsigned int baseVertex, unsigned short startIndex, unsigned short triangles,
		unsigned short minVertex, unsigned short vertices, bool meshLane = false);
	rts::render::GameRigidDrawBatch::MeshBindings CurrentMeshBindings() const;
	bool AppendBoundRigidMesh(const rts::render::GameRenderCommand &command,
		uint64_t geometry, uint64_t category, rts::render::GameRigidDrawSink *rangeSink);
#endif
	friend rts::render::RenderResult rts::render::FlushNativeGameRigidDraws(
		NativeW3D2 &owner);
	rts::render::RenderResult FlushRigidOnOwner();
	NativeW3D2(const NativeW3D2 &);
	NativeW3D2 &operator=(const NativeW3D2 &);

	rts::render::NativeW3DRenderer m_renderer;
	rts::render::NativeW3DResourceHost m_resourceHost;
	rts::render::NativeW3DResources m_resources;
	rts::render::GameRigidDrawBatch m_rigidDrawBatch;
	bool m_rigidHintEnabled;
	uint64_t m_rigidGeometry;
	uint64_t m_rigidCategory;
	uint64_t m_rigidContextEpoch;
	// Valid only together with the same continuing GameRigidMeshScope pin.
	// Invalidate on command admission, service, flush or binding replacement.
	bool m_drawStreamBindings = false;
#ifdef _WIN64
	uint64_t m_pinnedRigidWorlds = 0, m_pinnedRigidAppends = 0;
	uint64_t m_joinedRigidDraws = 0;
	uint64_t m_laneVisits = 0, m_laneLights = 0, m_laneLightHits = 0, m_laneWorlds = 0;
#if defined(_M_X64) || defined(__x86_64__)
	uint64_t m_laneAppends = 0, m_laneContinuations = 0;
#if !defined(_M_ARM64EC)
	bool m_ownerStream = false;
	uint64_t m_streamMaterials = 0, m_streamCoordinates = 0, m_streamTransforms = 0;
	uint64_t m_streamStateEdits = 0;
	uint64_t m_mapperMaterials = 0, m_mapperStarts = 0, m_mapperComplete = 0;
	uint64_t m_mapperServices = 0, m_mapperPatchedMeshes = 0;
	uint64_t m_directMapWrites = 0, m_treadContinuations = 0;
	bool m_mapWrites = false;
	bool m_typedState = false;
	struct TypedStateCounts
	{
		uint64_t matrices = 0, stages = 0, filters = 0, mapperChecks = 0;
		uint64_t binds = 0, views = 0, draws = 0, services = 0;
	} m_typedCounts;
	bool m_measureMeshState = false;
	uint64_t m_meshFull = 0, m_meshPartial = 0, m_meshFallback = 0;
	uint64_t m_meshWritten = 0, m_meshWriterMiss = 0, m_meshWriterFailed = 0;
#endif
#endif
#endif
	bool m_borrowedBackend;
	// Title-owned resource publication is a separate availability gate from
	// backend initialization.  Reset/resize/recovery clear it before releasing
	// game resources and restore it only after every resource is reacquired.
	bool m_gameResourcesOperational;
	// The submitter is an aggregate-owned service.  Its address stays stable
	// across backend-context replacement, while publication is bounded by the
	// NativeW3D2 attach/shutdown lifecycle below.
	rts::render::NativeLine3DRenderContext m_line3DContext;
	rts::render::GameRenderTargetKind m_activeRenderTargetKind;
	// The neutral logical target survives between frames. The renderer binds
	// its defaults at BeginFrame, then reapplies this POD binding before clear.
	rts::render::RenderTargetBinding m_gameRenderTargetBinding;
	rts::render::RenderViewport m_gameViewport;
	bool m_gameViewportValid;
	rts::render::NativeW3DSubmissionSequence m_sortedPassIdentity;
	bool m_sortedFlushFailed;
	bool m_sortedBlockedByRigidFailure;
	bool m_restoreDefaultOnFrameClose;
	bool m_sortedReplayActive;
	bool m_sortedContextRestoreFailed;
	bool m_debugConsoleDisabled;
	rts::render::RenderFrameFailureLatch m_gameFailure;
	// Threaded completion is producer-owned state.  The completion sequence is
	// retained until the legacy boundary reports it, so a later Begin/Execute
	// call cannot mistake queue admission for execution success.
	rts::render::RenderFrameOutcome m_deferredFailure;
	rts::render::NativeW3DSubmissionSequence m_deferredFailureSequence;
	rts::render::NativeW3DSubmissionSequence m_recoveredFailureSequence;
	bool m_asyncResourceFailure;
	// Cleanup/reacquire hooks run on this owner thread between backend teardown
	// and publication. Resource recreation is admitted during that interval,
	// while frame/draw entry points continue to require IsOperational().
	bool m_rebuildingResources;
	// Reacquire callbacks are void and report individual factory failures through
	// the owner boundary. Keep that narrow result separate from the frame latch
	// so an unsuccessful rebuild cannot be mistaken for a clean recovery.
	bool m_reacquiringResources;
	rts::render::RenderFrameFailureLatch m_reacquireFailure;
	rts::render::RenderCaptureQueue m_gameCaptureQueue;
	rts::render::RenderCaptureRequest m_gameCaptureRequest;
	bool m_gameCaptureDescriptorQueued;
	bool m_gameCaptureCompleted;
	rts::render::RenderResult m_gameCaptureResult;
	unsigned int m_displayIterationEpoch;
	rts::render::NativeSortingRenderer m_nativeSortingRenderer;
	bool m_gameShaderCullInverted;
	rts::render::GameRenderCleanupHook *m_gameCleanupHook;
	bool m_gameCameraValid;
	rts::render::RenderMatrix4 m_gameCameraView;
	rts::render::RenderMatrix4 m_gameCameraProjection;
	rts::render::RenderViewport m_gameCameraViewport;
	float m_gameCameraNear;
	float m_gameCameraFar;
	// Synchronous command state mirrors the logical bindings made by the old
	// GameEngineDevice calls.  These are handles and POD layout values only; no
	// title object or backend pointer crosses the owner boundary.
	rts::render::GpuHandle m_gameVertexBuffer;
	rts::render::GpuHandle m_gameIndexBuffer;
	rts::render::GpuHandle m_gameTextures[
		rts::render::LEGACY_TEXTURE_STAGE_COUNT];
	unsigned int m_gameVertexStream;
	unsigned int m_gameVertexStride;
	unsigned int m_gameVertexOffset;
	unsigned int m_gameIndexOffset;
	int m_gameIndexBaseVertex;
	rts::render::RenderFormat m_gameIndexFormat;
	rts::render::RenderVertexFormat m_gameVertexFormat;
	rts::render::RenderVertexLayout m_gameVertexLayout;
	rts::render::RenderPrimitiveTopology m_gameTopology;
	bool m_gameVertexBound;
	bool m_gameIndexBound;
	// Immediate-mode and sorted draws reuse aggregate-owned dynamic uploads.
	// Full DISCARD updates stay ordered before their draws in the threaded FIFO.
	rts::render::GpuHandle m_primitiveUpVertexBuffer;
	rts::render::BufferDescriptor m_primitiveUpVertexDescriptor;
	rts::render::GpuHandle m_sortedVertexBuffer;
	rts::render::BufferDescriptor m_sortedVertexDescriptor;
	rts::render::GpuHandle m_sortedIndexBuffer;
	rts::render::BufferDescriptor m_sortedIndexDescriptor;
	// The draw borrows a stable image across owner and backend callbacks.
	// A reentrant bind writes a replacement only while a pin is outstanding.
	class SortedCommandBytes
	{
		using Bytes = std::vector<unsigned char>;
		std::shared_ptr<Bytes> image;
	public:
		void Assign(const void *source, size_t byteCount);
		void clear()
		{
			if (image.use_count() == 1) image->clear();
			else image.reset();
		}
		bool empty() const { return !image || image->empty(); }
		size_t size() const { return image ? image->size() : 0; }
		std::shared_ptr<const Bytes> Pin() const { return image; }
	};
	SortedCommandBytes m_gameSortedVertexBytes;
	SortedCommandBytes m_gameSortedIndexBytes;
	unsigned int m_gameSortedVertexMinimum;
	unsigned int m_gameSortedVertexCount;
	unsigned int m_gameSortedVertexSourceOffset;
	unsigned int m_gameSortedIndexStart;
	unsigned int m_gameSortedIndexCount;

	struct NativeShaderEntry
	{
		NativeShaderEntry();
		bool live;
		bool vertexShader;
		rts::render::RenderLegacyPixelProgram pixelProgram;
		rts::render::RenderLegacyVertexProgram vertexProgram;
		unsigned int generation;
	};
	std::vector<NativeShaderEntry> m_gameShaders;

	bool FindGameShaderAsset(const char *assetPath, bool vertexShader,
		rts::render::RenderLegacyPixelProgram *pixelProgram,
		rts::render::RenderLegacyVertexProgram *vertexProgram) const;
	bool DecodeGameShaderHandle(bool vertexShader, unsigned int handle,
		NativeShaderEntry **entry);
	bool DecodeGameShaderHandle(bool vertexShader, unsigned int handle,
		const NativeShaderEntry **entry) const;
	rts::render::RenderResult PollThreadedCompletions(
		rts::render::NativeW3DSubmissionSequence wanted = 0,
		rts::render::ThreadedRenderFrameCompletion *matched = 0);
	// A non-null device is borrowed only while this published owner is pinned.
	// Null retains the ordinary per-poll facade checks for unpinned callers.
	// The helper clears the caller's borrow before live failure probes or return.
	rts::render::RenderResult PollThreadedCompletionsFromDevice(
		rts::render::IRenderDevice *&device,
		rts::render::NativeW3DSubmissionSequence wanted,
		rts::render::ThreadedRenderFrameCompletion *matched);
	rts::render::RenderResult UploadTransientBuffer(
		const rts::render::BufferDescriptor &descriptor, const void *data,
		size_t dataBytes, rts::render::GpuHandle *buffer,
		rts::render::BufferDescriptor *allocatedDescriptor, bool reserveSprites = false);
	void RememberThreadedFailure(
		const rts::render::RenderFrameOutcome &outcome,
		rts::render::NativeW3DSubmissionSequence sequence);
	rts::render::RenderResult ServiceThreadedCompletions();
#ifdef _WIN64
	rts::render::RenderResult FlushRigidForCommand(bool &recheckResourceOwner);
	bool ReadyForPinnedCommand(bool recheckResourceOwner, bool requireRigid = false,
		const rts::render::ThreadedRenderOwnerView *checked = nullptr) const;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	inline bool StreamInitialized() const;
	inline bool StreamOperational() const;
#endif
	rts::render::RenderResult SetTypedGameMatrix(rts::render::LegacyTransformSlot slot,
		const rts::render::RenderMatrix4 &matrix);
#endif
	rts::render::RenderResult BindAdmittedSortedIndex(const rts::render::GameRenderCommand &command);
	rts::render::RenderResult BindAdmittedSortedVertex(const rts::render::GameRenderCommand &command);
	rts::render::RenderResult SubmitBoundCpuTriangles(const rts::render::GameRenderCommand &command,
		const rts::render::LegacyLogicalState &state, size_t vertexByteOffset,
		unsigned int relativeIndexStart, size_t indexCountSize);
	// Local to one typed command. No readiness proof crosses a callback.
	struct TypedCommandPin
	{
		bool eligible, pinned = false, direct = false;
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
		// Only the immediate, callback-free part of this command may use it.
		const rts::render::ThreadedRenderOwnerView *continued = nullptr;
#endif
	};
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
	rts::render::RenderResult AdmitEmptyBillboard(const rts::render::ThreadedRenderOwnerView &view,
		TypedCommandPin &command);
	template<bool FlushRigid, class Submit> rts::render::RenderResult DispatchPinned(
		bool eligible, Submit submit, bool fuseBind = false,
		const rts::render::ThreadedRenderOwnerView **next = nullptr,
		const rts::render::ThreadedRenderOwnerView *previous = nullptr);
#endif
#ifdef RTS_HAS_MAPPER_STREAM
	bool TryTrackStageCommand(const rts::render::GameRenderCommand &command);
#endif
	rts::render::RenderResult ReadAdmittedGameTransform(unsigned int slot, rts::render::RenderMatrix4 &matrix);
	rts::render::RenderResult BindAdmittedGameTexture(unsigned int stage, rts::render::GameRenderHandle handle,
		const TypedCommandPin *command = nullptr);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	struct BillboardLane
	{
		BillboardLane();
		bool enabled = false, measure = false;
		bool continuePoints = false, profilePoints = false;
		bool fusion = false;
		bool warm = false;
		unsigned long long warmViews = 0, warmShaders = 0, warmBinds = 0, warmDraws = 0;
		unsigned long long fusedShaders = 0, fusedBinds = 0;
		unsigned long long views = 0, draws = 0, pollsMissed = 0, barriers = 0, streams = 0;
		unsigned long long continued = 0, continuedStreams = 0;
		unsigned long long samples = 0, queueTicks = 0, clockTicks = 0;
		bool RecordDraw()
		{
			if (!measure) return false;
			++draws;
			return profilePoints && draws % 61U == 1;
		}
	} m_billboardLane;
	rts::render::RenderResult SamplePointQueue(unsigned int triangles, unsigned int vertices,
		const rts::render::GameSortedIndexedTrianglesUPData &data, const TypedCommandPin &command);
#endif
	template<bool FlushRigid, bool CapturePin = false>
	rts::render::RenderResult AdmitTypedGameCommand(TypedCommandPin *command = nullptr);
	rts::render::RenderResult ServiceTypedGameCommand();
	rts::render::RenderResult SetAdmittedGameMatrix(
		rts::render::LegacyTransformSlot slot, const rts::render::RenderMatrix4 &matrix);
	void FillBoundIndexedBindings(rts::render::NativeDrawPacket &packet,
		const rts::render::LegacyLogicalState &state) const;
	void FillBoundIndexedPacket(rts::render::NativeDrawPacket &packet,
		const rts::render::GameRenderCommand &command, unsigned int indexCount,
		const rts::render::LegacyLogicalState &state) const;
	rts::render::RenderResult CaptureBoundIndexedPacket(
		const rts::render::LegacyLogicalState &state, const rts::render::NativeDrawPacket &packet);
	rts::render::RenderResult SubmitAdmittedMesh(const rts::render::GameRenderCommand &command);
	rts::render::RenderResult QueueGameSortedIndexedUP(unsigned int triangles,
		unsigned int vertices, unsigned int stride, unsigned int format,
		const rts::render::GameSortedIndexedTrianglesUPData &data, bool snapshotView,
		const TypedCommandPin *billboard = nullptr);
	rts::render::RenderResult ExecuteAdmittedGameCommand(
		const rts::render::GameRenderCommand &command,
		rts::render::GpuHandle resource0, rts::render::RenderResult rigidResult);
	rts::render::RenderResult ExecuteGameDrawOrDeviceCommand(
		const rts::render::GameRenderCommand &command,
		rts::render::GpuHandle resource0, rts::render::RenderResult rigidResult);
	rts::render::RenderResult FenceThreadedRender();
	static rts::render::RenderResult FenceBufferPublications(void *owner);
	rts::render::RenderResult RecoverOwnedDevice();
	rts::render::RenderResult ReAcquireGameResources();
	rts::render::RenderResult CancelOpenThreadedFrame(
		rts::render::RenderResult reason);
	void ApplyDeferredDefaultAfterClose();
	bool CanRebuildResources() const;
	rts::render::RenderResult PrepareGameBackBufferCapture(
		rts::render::RenderBackBufferInfo *info,
		std::vector<unsigned char> *pixels, size_t *rowPitch,
		rts::render::RenderFormat *format);
	rts::render::RenderResult CompleteGameBackBufferCaptures(
		const rts::render::RenderBackBufferInfo &info, size_t rowPitch,
		rts::render::RenderFormat format, const std::vector<unsigned char> &pixels);
	static void CompleteGameCaptureFile(void *consumer,
		const rts::render::RenderCaptureHandle *handle, unsigned int width,
		unsigned int height, size_t rowPitch, rts::render::RenderFormat format,
		const void *pixels, size_t pixelBytes);
	static void CancelGameCaptureFile(void *consumer,
		const rts::render::RenderCaptureHandle *handle,
		rts::render::RenderResult reason);
	rts::render::RenderResult FinishGameRenderFrame(bool capture,
		bool present, bool texturePass = false);
	rts::render::RenderResult FinishGameTextureRenderFrame();
	rts::render::RenderResult RestoreSortedContext();
	rts::render::RenderResult AdvanceSortedPassIdentity();
	rts::render::RenderResult ValidateGameRenderTargetBinding(
		const rts::render::RenderTargetBinding &binding,
		rts::render::RenderBackBufferInfo *info) const;

	rts::render::RenderResult SubmitGamePacket(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet,
		rts::render::NativeW3DTextureBindingCache *textureBindingCache = 0,
		rts::render::NativeW3DSortedBatchBindingCache *sortedBatchBindingCache = 0,
		rts::render::ThreadedSortedDrawBatch *sortedDraws = 0,
		const rts::render::NativeW3DSortedUpload *sortedUpload = 0);
};

#endif
