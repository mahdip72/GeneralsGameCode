#ifndef RTS_RENDERER_RENDERERDEVICE_H
#define RTS_RENDERER_RENDERERDEVICE_H

#include <stddef.h>
#include <limits.h>
#include "Renderer/LegacyRenderState.h"

namespace rts
{
namespace render
{
enum RenderBackend
{
	RENDER_BACKEND_DX8,
	RENDER_BACKEND_D3D11
};

const char *RenderBackendName(RenderBackend backend);
bool ParseRenderBackend(const char *name, RenderBackend *backend);
RenderBackend DefaultRenderBackend();
bool IsRenderBackendSupported(RenderBackend backend);
void SetRequestedRenderBackend(RenderBackend backend);
RenderBackend RequestedRenderBackend();

class GpuHandle
{
public:
	GpuHandle() : m_index(UINT_MAX), m_generation(0) {}
	GpuHandle(unsigned int index, unsigned int generation) :
		m_index(index), m_generation(generation) {}

	bool isValid() const { return m_index != UINT_MAX && m_generation != 0; }
	unsigned int index() const { return m_index; }
	unsigned int generation() const { return m_generation; }

	bool operator==(const GpuHandle &other) const
	{
		return m_index == other.m_index && m_generation == other.m_generation;
	}
	bool operator!=(const GpuHandle &other) const { return !(*this == other); }

private:
	unsigned int m_index;
	unsigned int m_generation;
};

class GpuHandleAllocator
{
public:
	explicit GpuHandleAllocator(unsigned int capacity);
	~GpuHandleAllocator();

	GpuHandle allocate();
	bool release(GpuHandle handle);
	bool isLive(GpuHandle handle) const;
	unsigned int capacity() const;
	unsigned int liveCount() const;

private:
	GpuHandleAllocator(const GpuHandleAllocator &);
	GpuHandleAllocator &operator=(const GpuHandleAllocator &);

	struct Impl;
	Impl *m_impl;
};

enum RenderUsage
{
	RENDER_USAGE_IMMUTABLE,
	RENDER_USAGE_DYNAMIC,
	RENDER_USAGE_DEFAULT
};

enum BufferBinding
{
	RENDER_BUFFER_VERTEX = 1,
	RENDER_BUFFER_INDEX = 2,
	RENDER_BUFFER_CONSTANT = 4
};

enum RenderFormat
{
	RENDER_FORMAT_UNKNOWN,
	RENDER_FORMAT_R8G8B8A8_UNORM,
	RENDER_FORMAT_B8G8R8A8_UNORM,
	RENDER_FORMAT_D24_UNORM_S8_UINT,
	RENDER_FORMAT_R16_UINT,
	RENDER_FORMAT_R32_UINT,
	// Signed two-channel normalized data used by the legacy V8U8 sea bump map.
	// Keep this distinct from the packed color formats: the shader relies on
	// hardware signed-normalized sampling rather than unsigned byte decoding.
	RENDER_FORMAT_R8G8_SNORM
};

enum TextureBinding
{
	RENDER_TEXTURE_SHADER_RESOURCE = 1,
	RENDER_TEXTURE_RENDER_TARGET = 2,
	RENDER_TEXTURE_DEPTH_STENCIL = 4
};

enum RenderTextureDimension
{
	RENDER_TEXTURE_2D,
	RENDER_TEXTURE_CUBE
};

struct RenderDeviceParameters
{
	RenderDeviceParameters();

	RenderBackend backend;
	void *window;
	unsigned int width;
	unsigned int height;
	unsigned int adapterIndex;
	bool enableDebugLayer;
	bool enableVsync;
	bool allowSoftwareFallback;
	unsigned int multisampleCount;
};

struct BufferDescriptor
{
	BufferDescriptor();

	size_t byteCount;
	unsigned int stride;
	unsigned int binding;
	RenderUsage usage;
};

enum RenderBufferUpdateMode
{
	RENDER_BUFFER_UPDATE_PRESERVE,
	RENDER_BUFFER_UPDATE_DISCARD,
	RENDER_BUFFER_UPDATE_NO_OVERWRITE
};

struct TextureSubresourceData
{
	TextureSubresourceData();

	const void *data;
	size_t rowPitch;
	size_t slicePitch;
};

struct TextureDescriptor
{
	TextureDescriptor();

	unsigned int width;
	unsigned int height;
	unsigned int mipCount;
	unsigned int arrayCount;
	RenderTextureDimension dimension;
	RenderFormat format;
	unsigned int binding;
	RenderUsage usage;
};

// A render-target binding is explicit about whether each attachment is the
// swap-chain target or a logical texture resource.  The old two-handle API
// could not represent a custom color target using the default depth buffer,
// which is a common DX8 render-to-texture pattern.
struct RenderTargetSubresource
{
	RenderTargetSubresource();

	GpuHandle resource;
	unsigned int mip;
	unsigned int arraySlice;
};

struct RenderTargetBinding
{
	RenderTargetBinding();

	bool useBackBufferColor;
	bool useBackBufferDepth;
	bool hasColor;
	bool hasDepth;
	RenderTargetSubresource color;
	RenderTargetSubresource depth;
};

enum RenderResult
{
	RENDER_RESULT_OK,
	RENDER_RESULT_INVALID_ARGUMENT,
	RENDER_RESULT_UNSUPPORTED,
	RENDER_RESULT_OUT_OF_MEMORY,
	RENDER_RESULT_DEVICE_REMOVED,
	RENDER_RESULT_FAILED
};

// The legacy display contract exposes immediate presentation (0) and up to
// three queued vertical blanks.  Keep this bound independent of the backend's
// wider DXGI Present range so every owner/producer adapter validates the same
// game-facing values.
enum { RENDER_SWAP_INTERVAL_MAX = 3 };
// Fixed owned batch bound shared by producer and backend.
enum { RENDER_RIGID_INSTANCE_MAX = 32 };

// Ordered rigid meshes share the vertex and index bindings, textures and
// all non-world state. Offsets and counts are elements in the original
// bindings, with the same interpretation as a single indexed packet.
struct RenderRigidRange
{
	unsigned int vertexCount, startVertex, minimumVertexIndex;
	unsigned int indexCount, startIndex;
	int baseVertex;
};

// An optional ordered list of lighting changes for a rigid range draw.
// Range zero always uses the shared state. Each change applies starting
// at 'first' and remains active until another change or the end of the draw.
struct RenderRigidLightRun
{
	unsigned int first;
	RenderFloat4 globalAmbient;
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
};

inline bool ValidRigidLightRuns(const RenderRigidLightRun *runs, unsigned int runCount, unsigned int count)
{
	if (!runs || !runCount || runCount >= count || count > RENDER_RIGID_INSTANCE_MAX)
		return false;

	unsigned int previous = 0;
	for (unsigned int i = 0; i < runCount; ++i)
	{
		if (runs[i].first <= previous || runs[i].first >= count)
			return false;
		previous = runs[i].first;
	}
	return true;
}

// Ordered XYZ stencil volumes sharing one vertex page and one R16 index
// page. Starts are absolute element offsets. Indices remain local to a volume.
enum { RENDER_SHADOW_VOLUME_MAX = 32 };
struct RenderShadowVolume
{
	RenderMatrix4 world;
	unsigned int vertexStart, vertexCount, indexStart, indexCount;
};

// Validates the complete neutral texture contract before caller-owned bytes are
// copied or a backend allocation is attempted.  A zero maximumUploadBytes
// disables the byte budget; uploadBytes is cleared on every failure.
RenderResult ValidateTextureUpload(const TextureDescriptor &descriptor,
	const TextureSubresourceData *data, unsigned int dataCount,
	bool dataRequired, size_t maximumUploadBytes, size_t *uploadBytes);

// Explicit deterministic failure points for focused backend ownership tests.
// Production callers never need to configure these; unsupported backends retain
// the default fail-closed implementation on IRenderDevice.
enum RenderResourceFaultPoint
{
	RENDER_RESOURCE_FAULT_NONE,
	RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION,
	RENDER_RESOURCE_FAULT_TEXTURE_VIEW,
	RENDER_RESOURCE_FAULT_TEXTURE_SHADOW,
	RENDER_RESOURCE_FAULT_TEXTURE_RECOVERY,
	RENDER_RESOURCE_FAULT_TEXTURE_DESTRUCTION,
	// Appended so existing fault-point values remain stable.  This is used by
	// sorted-batch tests to force a temporary vertex/index cleanup refusal.
	RENDER_RESOURCE_FAULT_BUFFER_DESTRUCTION,
	// A presentation-pass failure is injected after the optional postprocess
	// draw but before DXGI Present, allowing native tests to read the transformed
	// back buffer without depending on the flip queue.
	RENDER_RESOURCE_FAULT_PRESENTATION_PASS,
	// Fail the requested resize target rebuild, optionally including rollback.
	RENDER_RESOURCE_FAULT_RESIZE_TARGETS,
	RENDER_RESOURCE_FAULT_RESIZE_TARGETS_AND_ROLLBACK,
	// Surface removal at ResizeBuffers, then fail the fresh device's retry.
	RENDER_RESOURCE_FAULT_RESIZE_RECOVERY_RETRY_TARGETS,
	// Fail after a texture refresh has temporarily cleared its sampler stages.
	RENDER_RESOURCE_FAULT_TEXTURE_REFRESH_AFTER_UNBIND,
	// Surface removal while rebuilding resized targets, then fail recovery.
	RENDER_RESOURCE_FAULT_RESIZE_TARGETS_RECOVERY_FAILURE,
	// Surface removal after a real copy/region-copy/resolve was issued.
	RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE
};

struct RenderResourceStatistics
{
	RenderResourceStatistics();

	unsigned int liveHandles;
	unsigned int bufferCount;
	unsigned int textureCount;
	unsigned int nativeResourceCount;
	unsigned int shaderResourceViewCount;
	unsigned int renderTargetViewCount;
	unsigned int depthStencilViewCount;
	size_t recoveryShadowBytes;
};

struct RenderBackBufferInfo
{
	RenderBackBufferInfo() : width(0), height(0),
		format(RENDER_FORMAT_UNKNOWN), multisampleCount(1) {}

	unsigned int width;
	unsigned int height;
	RenderFormat format;
	unsigned int multisampleCount;
};

// Texture filtering is queried from the live backend rather than inferred
// from a logical texture format or a legacy capability bitfield.  The base
// contract is deliberately non-pure so test devices and older adapters remain
// source-compatible; its conservative answer prevents callers from enabling
// filtering that the backend has not positively advertised.
struct RenderTextureFilterCapabilities
{
	RenderTextureFilterCapabilities() : supportsPoint(false),
		supportsLinear(false), supportsAnisotropic(false), maxAnisotropy(1) {}

	bool supportsPoint;
	bool supportsLinear;
	bool supportsAnisotropic;
	unsigned int maxAnisotropy;
};

enum RenderCaptureKind
{
	RENDER_CAPTURE_COMPRESSED_SCREENSHOT,
	RENDER_CAPTURE_WW3D_SCREENSHOT,
	RENDER_CAPTURE_MOVIE,
	RENDER_CAPTURE_PROFILER,
	RENDER_CAPTURE_VISUAL_SMOKE
};

struct RenderCaptureHandle
{
	RenderCaptureHandle() : kind(RENDER_CAPTURE_COMPRESSED_SCREENSHOT),
		requestId(0), generation(0) {}

	RenderCaptureKind kind;
	unsigned int requestId;
	unsigned int generation;
};

typedef void (*RenderCaptureCompletedCallback)(void *consumer,
	const RenderCaptureHandle *handle, unsigned int width,
	unsigned int height, size_t rowPitch, RenderFormat format,
	const void *pixels, size_t pixelBytes);
typedef void (*RenderCaptureCancelledCallback)(void *consumer,
	const RenderCaptureHandle *handle, RenderResult reason);

struct RenderCaptureRequestDescriptor
{
	RenderCaptureRequestDescriptor();

	RenderCaptureKind kind;
	void *consumer;
	RenderCaptureCompletedCallback completed;
	RenderCaptureCancelledCallback cancelled;
};

// Owner-thread capture requests are bounded and generation-tagged. The
// renderer supplies one readback to completeVisible(), allowing multiple
// consumers to share the same visible back-buffer copy.
class RenderCaptureQueue
{
public:
	explicit RenderCaptureQueue(unsigned int capacity = 8);
	~RenderCaptureQueue();

	RenderResult enqueue(const RenderCaptureRequestDescriptor &descriptor,
		RenderCaptureHandle *handle);
	RenderResult completeVisible(unsigned int width, unsigned int height,
		size_t rowPitch, RenderFormat format, const void *pixels,
		size_t pixelBytes);
	unsigned int cancelStale(RenderResult reason);
	unsigned int cancelConsumer(void *consumer, RenderResult reason);
	unsigned int cancelCurrent(RenderResult reason);
	void shutdown(RenderResult reason);
	void reset();
	// Bind the queue to the render-owner thread before first use. All mutable
	// queue operations reject calls from other threads.
	bool bindOwnerThread();
	void advanceGeneration();
	unsigned int generation() const;
	unsigned int pendingCount() const;

private:
	RenderCaptureQueue(const RenderCaptureQueue &);
	RenderCaptureQueue &operator=(const RenderCaptureQueue &);

	struct Impl;
	Impl *m_impl;
};

// Tracks the first command-submission failure in one owner-thread frame. The
// owner is responsible for calling reset() only after a successful beginFrame.
class RenderFrameFailureLatch
{
public:
	RenderFrameFailureLatch();

	bool record(RenderResult result);
	void reset();
	bool hasFailure() const;
	bool hasDeviceRemoval() const;
	RenderResult result() const;
	RenderResult commandResult() const;

private:
	bool m_failed;
	bool m_deviceRemoved;
	RenderResult m_result;
	RenderResult m_commandResult;
};

// Separates owner-thread command failures from frame teardown and presentation
// state. Backends must not present a frame after a command failure; callers use
// presentationResult()/wasPresented() to distinguish a deliberately dropped
// frame from a presentation or device-lifecycle failure.
class RenderFrameOutcome
{
public:
	RenderFrameOutcome();

	bool recordCommandFailure(RenderResult result);
	void recordEndFrame(RenderResult result);
	void recordCapture(RenderResult result);
	void recordPresentation(RenderResult result);
	void recordRecovery(RenderResult result);
	void markFrameEnded();
	// Queue admission is not backend execution or visible presentation.
	void markSubmitted();
	void markPresented();
	void setOperational(bool operational);

	bool hasCommandFailure() const;
	bool hasLifecycleFailure() const;
	bool hasDeviceRemoval() const;
	bool wasSubmitted() const;
	bool wasPresented() const;
	bool frameEnded() const;
	bool isOperational() const;
	RenderResult commandResult() const;
	RenderResult endFrameResult() const;
	RenderResult captureResult() const;
	RenderResult presentationResult() const;
	RenderResult recoveryResult() const;
	RenderResult result() const;

private:
	RenderFrameFailureLatch m_commandFailure;
	RenderResult m_endFrameResult;
	RenderResult m_captureResult;
	RenderResult m_presentationResult;
	RenderResult m_recoveryResult;
	bool m_deviceRemoved;
	bool m_frameEnded;
	bool m_submitted;
	bool m_presented;
	bool m_operational;
};

// Keeps a diagnostic capture request alive across non-visible frames and
// transient capture failures, while bounding retries deterministically.
class RenderCaptureRequest
{
public:
	enum { MAX_FAILURES = 3 };

	RenderCaptureRequest();

	void request();
	void clear();
	bool isRequested() const;
	bool shouldAttempt(bool visibleFrame) const;
	void recordSuccess();
	void recordFailure();
	unsigned int failureCount() const;

private:
	bool m_requested;
	unsigned int m_failureCount;
};

enum RenderVertexFormat
{
	RENDER_VERTEX_POSITION3_COLOR = 1,
	RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1 = 2
};

// Temporary source-compatible spellings for the legacy backend.  Remove them
// after that adapter consumes the neutral descriptor types directly.
typedef RenderVertexFormat LegacyVertexFormat;

enum RenderVertexSemantic
{
	RENDER_VERTEX_SEMANTIC_POSITION,
	RENDER_VERTEX_SEMANTIC_NORMAL,
	RENDER_VERTEX_SEMANTIC_DIFFUSE,
	RENDER_VERTEX_SEMANTIC_SPECULAR,
	RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE,
	// Weighted legacy FVFs carry one or more floating-point blend-weight
	// fields followed, for LASTBETA forms, by a four-byte blend-index field.
	// Keep these neutral semantics distinct from texture/material channels so
	// the native backend can construct an exact input declaration.
	RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT,
	RENDER_VERTEX_SEMANTIC_BLEND_INDEX,
	// Plural spellings are useful to callers describing a stream and retain a
	// single canonical enum value for the backend switch statements.
	RENDER_VERTEX_SEMANTIC_BLEND_WEIGHTS =
		RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT,
	RENDER_VERTEX_SEMANTIC_BLEND_INDICES =
		RENDER_VERTEX_SEMANTIC_BLEND_INDEX
};

typedef RenderVertexSemantic LegacyVertexSemantic;

enum RenderVertexDataFormat
{
	RENDER_VERTEX_DATA_FLOAT1,
	RENDER_VERTEX_DATA_FLOAT2,
	RENDER_VERTEX_DATA_FLOAT3,
	RENDER_VERTEX_DATA_FLOAT4,
	RENDER_VERTEX_DATA_COLOR_BGRA8,
	// Raw four-byte integer fields are used by LASTBETA_UBYTE4.  Packed color is
	// kept as a separate neutral format because its byte ordering/normalization
	// contract differs from an ordinary packed diffuse colour.
	RENDER_VERTEX_DATA_UBYTE4,
	RENDER_VERTEX_DATA_PACKED_COLOR,
	RENDER_VERTEX_DATA_COLOR_PACKED = RENDER_VERTEX_DATA_PACKED_COLOR
};

// Compatibility spelling for the existing backend adapter.  The native API
// above remains the source of truth and carries no API-specific FVF value.
typedef RenderVertexDataFormat LegacyVertexDataFormat;

struct LegacyVertexElement
{
	LegacyVertexElement();

	LegacyVertexSemantic semantic;
	unsigned int semanticIndex;
	LegacyVertexDataFormat format;
	unsigned int byteOffset;
};

struct LegacyVertexLayout
{
	// XYZB5 plus normal/diffuse/specular and eight texture coordinates needs
	// fourteen declarations. Leave room for future neutral stream fields.
	enum { MAX_ELEMENT_COUNT = 16 };

	LegacyVertexLayout();

	unsigned int stride;
	unsigned int elementCount;
	// Legacy XYZRHW/POSITIONT data is already in viewport space and must not be
	// transformed by the world/view/projection matrices.
	bool preTransformed;
	LegacyVertexElement elements[MAX_ELEMENT_COUNT];
};

// Backend-neutral description of one vertex stream.  Keep this independent of
// LegacyVertexLayout so native consumers can be compiled without the legacy
// FVF adapter.
struct RenderVertexElement
{
	RenderVertexElement() : semantic(RENDER_VERTEX_SEMANTIC_POSITION),
		semanticIndex(0), format(RENDER_VERTEX_DATA_FLOAT3), byteOffset(0) {}

	RenderVertexSemantic semantic;
	unsigned int semanticIndex;
	RenderVertexDataFormat format;
	unsigned int byteOffset;
};

struct RenderVertexLayout
{
	enum { MAX_ELEMENT_COUNT = 16 };

	RenderVertexLayout() : stride(0), elementCount(0), preTransformed(false) {}

	unsigned int stride;
	unsigned int elementCount;
	// Pre-transformed positions are already in viewport space.
	bool preTransformed;
	RenderVertexElement elements[MAX_ELEMENT_COUNT];
};

enum RenderPrimitiveTopology
{
	RENDER_PRIMITIVE_TRIANGLE_LIST,
	RENDER_PRIMITIVE_TRIANGLE_STRIP,
	RENDER_PRIMITIVE_LINE_LIST,
	RENDER_PRIMITIVE_LINE_STRIP
};

// Coordinates and dimensions are pixels; depth remains in the neutral [0, 1]
// renderer range.  The descriptor deliberately uses floats so conversion from
// integer legacy viewports preserves the existing backend call exactly.
struct RenderViewport
{
	RenderViewport() : x(0.0f), y(0.0f), width(0.0f), height(0.0f),
		minimumDepth(0.0f), maximumDepth(1.0f) {}
	RenderViewport(float xValue, float yValue, float widthValue,
		float heightValue, float minimumDepthValue, float maximumDepthValue) :
		x(xValue), y(yValue), width(widthValue), height(heightValue),
		minimumDepth(minimumDepthValue), maximumDepth(maximumDepthValue) {}

	float x;
	float y;
	float width;
	float height;
	float minimumDepth;
	float maximumDepth;
};

enum RenderClearFlags
{
	RENDER_CLEAR_COLOR = 1,
	RENDER_CLEAR_DEPTH = 2,
	RENDER_CLEAR_STENCIL = 4
};

struct ImmutableShadowDraw;

class IRenderContext
{
public:
	virtual ~IRenderContext() {}
	virtual RenderResult beginFrame() = 0;
	virtual RenderResult updateBuffer(GpuHandle buffer, const void *data,
		size_t byteCount, size_t destinationOffset,
		RenderBufferUpdateMode mode = RENDER_BUFFER_UPDATE_PRESERVE) = 0;
	virtual RenderResult clear(const RenderFloat4 &color, float depth,
		unsigned int stencil) = 0;
	virtual RenderResult clearTargets(unsigned int clearFlags,
		const RenderFloat4 &color, float depth, unsigned int stencil) = 0;
	virtual RenderResult setRenderTargets(
		const RenderTargetBinding &binding) = 0;
	virtual RenderResult setRenderTargets(GpuHandle colorTarget,
		GpuHandle depthTarget) = 0;
	virtual RenderResult setViewport(float x, float y, float width,
		float height, float minimumDepth, float maximumDepth) = 0;
	virtual RenderResult setLegacyState(const LegacyLogicalState &state,
		LegacyVertexFormat vertexFormat, unsigned int texturePresenceMask) = 0;
	virtual RenderResult setLegacyStateForLayout(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout,
		unsigned int texturePresenceMask) = 0;
	// Optional atomic instanced state lane. Logical state remains caller-owned
	// and unchanged. Backends without a separate physical domain use ordinary state.
	virtual RenderResult setLegacyStateForInstancedDraw(const LegacyLogicalState &state,
		const LegacyVertexLayout &vertexLayout, unsigned int texturePresenceMask)
	{
		return setLegacyStateForLayout(state, vertexLayout, texturePresenceMask);
	}
	virtual RenderResult setVertexBuffer(GpuHandle buffer, unsigned int stride,
		unsigned int offset) = 0;
	virtual RenderResult setIndexBuffer(GpuHandle buffer, RenderFormat format,
		unsigned int offset) = 0;
	virtual RenderResult setTexture(unsigned int stage, GpuHandle texture) = 0;
	virtual RenderResult setPrimitiveTopology(RenderPrimitiveTopology topology) = 0;
	virtual RenderResult draw(unsigned int vertexCount,
		unsigned int startVertex) = 0;
	virtual RenderResult drawIndexed(unsigned int indexCount,
		unsigned int startIndex, int baseVertex) = 0;
	// Optional lane. Worlds must be consumed/copied before returning.
	// The default accepts no work.
	virtual RenderResult drawIndexedInstanced(unsigned int indexCount,
		unsigned int startIndex, int baseVertex, const RenderMatrix4 *worlds,
		unsigned int instanceCount)
	{
		(void)indexCount; (void)startIndex; (void)baseVertex;
		(void)worlds; (void)instanceCount;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// The first range and world define the shared draw. A backend must
	// preserve primitive order, including when vertex ranges overlap.
	virtual RenderResult drawRigidRanges(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count)
	{
		(void)worlds; (void)ranges; (void)count;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// As for drawRigidRanges, keep the ordinary state of the first range.
	// Only the listed lighting constants may change within the draw.
	virtual RenderResult drawLitRigidRanges(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count,
		const RenderRigidLightRun *runs, unsigned int runCount)
	{
		(void)worlds; (void)ranges; (void)count; (void)runs; (void)runCount;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// The ordinary bindings and logical state of the final draw are active.
	// Consume the complete ordered batch synchronously or retain owned copies.
	virtual RenderResult drawShadowBatch(const RenderShadowVolume *draws, unsigned int count)
	{
		(void)draws; (void)count;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// Ordered immutable XYZ/R16 geometry with a per-volume transform. The
	// caller owns the descriptors through return. A queued consumer copies
	// the descriptors and retains the geometry. Preserve ordinary IA bindings.
	virtual RenderResult drawImmutableShadowBatch(const ImmutableShadowDraw *draws, unsigned int count)
	{
		(void)draws; (void)count;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult endFrame() = 0;
};

class ThreadedRenderDevice;

class IRenderDevice
{
public:
	virtual ~IRenderDevice() {}
	virtual RenderBackend backend() const = 0;
	virtual bool isOperational() const = 0;
	// Cached capability query, no queued commands.
	virtual bool supportsRigidRanges() const { return false; }
	virtual bool supportsLitRigidRanges() const { return false; }
	virtual bool supportsRigidInstancing() const { return false; }
	virtual bool supportsShadowBatch() const { return false; }
	virtual bool supportsImmutableShadowBatch() const { return false; }
	virtual RenderResult initialize(const RenderDeviceParameters &parameters) = 0;
	virtual void shutdown() = 0;
	virtual IRenderContext *immediateContext() = 0;
	// Offer recorded commands to the render owner in FIFO order without waiting
	// for packet capacity or owner completion. Frame boundaries and error
	// reporting are handled by the existing submission and synchronization calls.
	virtual void PublishPendingDraws() {}
	// Type-safe access for frequent completion polls and packet submissions.
	// The final wrapper is defined only in its implementation file.
	virtual ThreadedRenderDevice *threadedDevice() { return 0; }
	virtual const ThreadedRenderDevice *threadedDevice() const { return 0; }
	// Raw handles may outlive a device and be passed to a rebound resource host.
	// Implementations must never reissue an (index, generation) pair in this
	// process, including after slot reuse or across device instances. Use
	// GpuHandleAllocator to obtain this identity and fail closed on exhaustion.
	virtual RenderResult createBuffer(const BufferDescriptor &descriptor,
		const void *initialData, size_t initialDataBytes, GpuHandle *buffer) = 0;
	virtual RenderResult createTexture(const TextureDescriptor &descriptor,
		const TextureSubresourceData *initialData,
		unsigned int initialDataCount, GpuHandle *texture) = 0;
	// Owner-thread resource publication is legal independently of frame state.
	// Backends that do not specialize this seam retain their existing immediate-
	// context behavior; native and threaded backends override it so transient
	// asset-loader bytes can be published before BeginFrame and freed on return.
	virtual RenderResult updateBufferResource(GpuHandle buffer,
		const void *data, size_t byteCount, size_t destinationOffset,
		RenderBufferUpdateMode mode = RENDER_BUFFER_UPDATE_PRESERVE)
	{
		IRenderContext *context = immediateContext();
		return context == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
			context->updateBuffer(buffer, data, byteCount, destinationOffset,
				mode);
	}
	// Refreshes every texture subresource in place when the existing resource
	// has compatible shape, format, binding, and update capability.  A
	// RENDER_RESULT_UNSUPPORTED result means callers may recreate the resource;
	// stale handles and active output hazards remain invalid arguments.
	virtual RenderResult refreshTexture(GpuHandle texture,
		const TextureDescriptor &descriptor,
		const TextureSubresourceData *data,
		unsigned int dataCount) = 0;
	// Copies the currently bound color target into a compatible texture while a
	// frame is open.  This is an owner-thread GPU copy: it never reads through
	// the legacy device or exposes native backend resources to game code.
	virtual RenderResult copyActiveColorTargetToTexture(GpuHandle texture) = 0;
	virtual bool destroyResource(GpuHandle resource) = 0;
	virtual RenderResult recoverDevice() = 0;
	// A zero dimension represents a minimized window.  Keep the last valid
	// swap-chain targets and treat this notification as a successful no-op;
	// callers can submit the next non-zero size when the window is restored.
	virtual RenderResult resize(unsigned int width, unsigned int height) = 0;
	// A resize can recover a removed native device while still returning OK.
	// Callers that retain content authority must distinguish that transition
	// from an ordinary swap-chain resize.
	virtual RenderResult resizeWithRecovery(unsigned int width,
		unsigned int height, bool *recovered)
	{
		if (recovered == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		*recovered = false;
		return resize(width, height);
	}
	virtual RenderResult present() = 0;
	// Optional presentation controls are deliberately non-pure so legacy and
	// test-only devices remain source-compatible.  Native D3D11 overrides these
	// with owner-thread implementations; unsupported devices fail closed.
	virtual RenderResult setSwapInterval(unsigned int interval)
	{
		return interval > RENDER_SWAP_INTERVAL_MAX ?
			RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult getSwapInterval(unsigned int *interval) const
	{
		if (interval == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		*interval = 0;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// Gamma remains a renderer-local presentation transform.  The second bool
	// preserves the legacy curve's use-limit switch; calibrate is retained as
	// metadata for parity with the old ramp API and never changes desktop state.
	virtual RenderResult setGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit = true)
	{
		(void)gamma; (void)brightness; (void)contrast;
		(void)calibrate; (void)useLimit;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult getGamma(float *gamma, float *brightness,
		float *contrast, bool *calibrate, bool *useLimit) const
	{
		if (gamma == 0 || brightness == 0 || contrast == 0 ||
			calibrate == 0 || useLimit == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		*gamma = 1.0f; *brightness = 0.0f; *contrast = 1.0f;
		*calibrate = false; *useLimit = true;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult getBackBufferInfo(RenderBackBufferInfo *info) const = 0;
	virtual RenderResult getTextureFilterCapabilities(
		RenderTextureFilterCapabilities *capabilities) const
	{
		if (capabilities != 0)
			*capabilities = RenderTextureFilterCapabilities();
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult captureBackBuffer(void *destination,
		size_t destinationBytes, size_t destinationRowPitch,
		RenderFormat *format) = 0;
	virtual RenderResult getDebugValidationErrorCount(unsigned int *count) const = 0;
	virtual RenderResult configureResourceFaultInjection(
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result);
	virtual RenderResult getDebugResourceStatistics(
		RenderResourceStatistics *statistics) const;
	virtual RenderResult getDebugTextureBinding(GpuHandle texture,
		unsigned int stage, bool *bound) const
	{
		(void)texture;
		(void)stage;
		if (bound != 0) *bound = false;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// Requests the D3D11 debug-layer live-object report while the device is
	// still alive. The report is emitted through the normal graphics-debug
	// output channel; retail devices without the optional SDK layer return
	// RENDER_RESULT_UNSUPPORTED and remain fully operational.
	virtual RenderResult reportDebugLiveObjects() = 0;
};

IRenderDevice *CreateD3D11RenderDevice();
}
}

#endif
