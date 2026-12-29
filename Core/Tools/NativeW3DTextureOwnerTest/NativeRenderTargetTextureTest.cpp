#include "Utility/CppMacros.h"
#include "nativew3d2.h"
#include "texture.h"
#include "surfaceclass.h"
#include "render2dsentence.h"
#include "nativew3dtextureowner.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
using namespace rts::render;

int Check(bool condition, const char *message)
{
	if (condition)
	{
		return 0;
	}
	std::fprintf(stderr, "FAILED: %s\n", message);
	return 1;
}

class TextureTestContext : public IRenderContext
{
public:
	RenderResult beginFrame() override { return RENDER_RESULT_OK; }
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clear(const RenderFloat4 &, float, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float,
		unsigned int) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setRenderTargets(const RenderTargetBinding &binding) override
		{ return binding.useBackBufferColor || (binding.hasColor &&
			binding.color.resource.isValid()) ? RENDER_RESULT_OK : RENDER_RESULT_INVALID_ARGUMENT; }
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setViewport(float, float, float, float, float, float) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyState(const LegacyLogicalState &,
		LegacyVertexFormat, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &,
		const LegacyVertexLayout &, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setVertexBuffer(GpuHandle, unsigned int, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setTexture(unsigned int, GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult draw(unsigned int, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult drawIndexed(unsigned int, unsigned int, int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult endFrame() override { return RENDER_RESULT_OK; }
};

class TextureTestDevice : public IRenderDevice
{
public:
	struct TextureSlot
	{
		TextureSlot() : live(false), handle(), descriptor() {}
		bool live;
		GpuHandle handle;
		TextureDescriptor descriptor;
	};

	TextureTestDevice() : m_allocator(16), m_context(), m_operational(true),
		m_failCreation(false), m_failRefresh(false), m_refreshCount(0),
		m_recoveryCount(0), m_textures(16) {}

	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override { return m_operational; }
	RenderResult initialize(const RenderDeviceParameters &) override
		{ return RENDER_RESULT_INVALID_ARGUMENT; }
	void shutdown() override { m_operational = false; }
	IRenderContext *immediateContext() override { return &m_context; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t,
		GpuHandle *) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult createTexture(const TextureDescriptor &descriptor,
		const TextureSubresourceData *initialData,
		unsigned int initialDataCount, GpuHandle *texture) override
	{
		if (texture == nullptr)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*texture = GpuHandle();
		++m_creationAttempts;
		if (m_failCreation || (m_failWidth != 0 && descriptor.width == m_failWidth))
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		const bool sampledUpload = descriptor.usage == RENDER_USAGE_DEFAULT &&
			descriptor.binding == RENDER_TEXTURE_SHADER_RESOURCE;
		const bool renderTarget = descriptor.usage == RENDER_USAGE_DEFAULT &&
			(descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) != 0;
		if (!m_operational || descriptor.width == 0 || descriptor.height == 0 ||
			descriptor.mipCount != 1 || descriptor.arrayCount != 1 ||
			descriptor.dimension != RENDER_TEXTURE_2D ||
			(!sampledUpload && !renderTarget) ||
			(descriptor.binding & RENDER_TEXTURE_SHADER_RESOURCE) == 0 ||
			initialData == nullptr || initialDataCount != 1)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const GpuHandle created = m_allocator.allocate();
		if (!created.isValid() || created.index() >= m_textures.size())
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		TextureSlot &slot = m_textures[created.index()];
		slot.live = true;
		slot.handle = created;
		slot.descriptor = descriptor;
		*texture = created;
		return RENDER_RESULT_OK;
	}
	RenderResult refreshTexture(GpuHandle texture,
		const TextureDescriptor &descriptor, const TextureSubresourceData *,
		unsigned int) override
	{
		++m_refreshCount;
		if (m_failRefresh) return RENDER_RESULT_FAILED;
		TextureSlot *slot = Find(texture);
		if (slot == nullptr)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		slot->descriptor = descriptor;
		return RENDER_RESULT_OK;
	}
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	bool destroyResource(GpuHandle resource) override
	{
		TextureSlot *slot = Find(resource);
		if (slot == nullptr || !m_allocator.release(resource))
		{
			return false;
		}
		slot->live = false;
		return true;
	}
	RenderResult recoverDevice() override
	{
		if (!m_operational)
		{
			return RENDER_RESULT_DEVICE_REMOVED;
		}
		++m_recoveryCount;
		return RENDER_RESULT_OK;
	}
	RenderResult resize(unsigned int, unsigned int) override
		{ return RENDER_RESULT_OK; }
	RenderResult present() override { ++m_presentCount; return RENDER_RESULT_OK; }
	RenderResult getBackBufferInfo(RenderBackBufferInfo *) const override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult captureBackBuffer(void *, size_t, size_t,
		RenderFormat *) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult getDebugValidationErrorCount(unsigned int *count) const override
	{
		if (count == nullptr)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*count = 0;
		return RENDER_RESULT_OK;
	}
	RenderResult reportDebugLiveObjects() override
		{ return RENDER_RESULT_OK; }

	void FailWidth(unsigned int width) { m_failWidth = width; }
	unsigned int CreationAttempts() const { return m_creationAttempts; }
	unsigned int PresentCount() const { return m_presentCount; }
	void FailCreation(bool fail) { m_failCreation = fail; }
	void FailRefresh(bool fail) { m_failRefresh = fail; }
	unsigned int LiveCount() const { return m_allocator.liveCount(); }
	unsigned int RefreshCount() const { return m_refreshCount; }
	unsigned int RecoveryCount() const { return m_recoveryCount; }

private:
	TextureSlot *Find(GpuHandle handle)
	{
		if (!handle.isValid() || handle.index() >= m_textures.size())
		{
			return nullptr;
		}
		TextureSlot &slot = m_textures[handle.index()];
		return slot.live && slot.handle == handle ? &slot : nullptr;
	}

	GpuHandleAllocator m_allocator;
	TextureTestContext m_context;
	bool m_operational;
	unsigned int m_failWidth = 0;
	unsigned int m_creationAttempts = 0;
	unsigned int m_presentCount = 0;
	bool m_failCreation;
	bool m_failRefresh;
	unsigned int m_refreshCount;
	unsigned int m_recoveryCount;
	std::vector<TextureSlot> m_textures;
};
}

// Use real title renderers with empty geometry so the texture fixture needs
// neither a GDI font nor a live graphics context.
struct Render2DSentenceTestAccess
{
	static Render2DClass *Queue(Render2DSentenceClass &sentence, SurfaceClass *atlas)
	{
		Render2DSentenceClass::RendererDataStruct data;
		data.Surface = atlas;
		data.Renderer = new Render2DClass;
		sentence.Renderers.Add(data);
		Render2DSentenceClass::PendingSurfaceStruct pending;
		atlas->Add_Ref();
		pending.Surface = atlas;
		pending.Renderers.Add(data.Renderer);
		sentence.PendingSurfaces.Add(pending);
		return data.Renderer;
	}

	static bool RenderFrame(Render2DSentenceClass &sentence, NativeW3D2 &owner,
		rts::render::RenderResult expected)
	{
		using namespace rts::render;
		if (owner.BeginGameDisplayIteration() != RENDER_RESULT_OK ||
			owner.Renderer().BeginFrame() != RENDER_RESULT_OK)
			return false;
		sentence.Render();
		const RenderResult end = owner.Renderer().EndFrame(true);
		return end == expected && !owner.Renderer().IsFrameOpen() && owner.IsOperational();
	}

	static int Run(TextureTestDevice &device, NativeW3D2 &owner)
	{
		using namespace rts::render;
		int result = 0;
		Render2DSentenceClass sentence;
		SurfaceClass *first = new SurfaceClass(2, 1, WW3D_FORMAT_A4R4G4B4);
		SurfaceClass *middle = new SurfaceClass(1, 1, WW3D_FORMAT_A4R4G4B4);
		SurfaceClass *last = new SurfaceClass(2, 1, WW3D_FORMAT_A4R4G4B4);
		int pitch = 0;
		unsigned short *pixels = static_cast<unsigned short *>(first->Lock(&pitch));
		result |= Check(pixels != nullptr && pitch >= 4, "retry atlas exposes both glyphs");
		if (pixels != nullptr)
		{
			if (pitch >= 4) { pixels[0] = 0x8fff; pixels[1] = 0xffff; }
			first->Unlock();
		}
		Render2DClass *a = Queue(sentence, first);
		Render2DClass *b = Queue(sentence, middle);
		Render2DClass *c = Queue(sentence, last);
		const unsigned int start = device.CreationAttempts();
		const unsigned int presents = device.PresentCount();
		device.FailWidth(2);
		const bool ready = sentence.Build_Textures();
		TextureClass *published = b->Peek_Texture();
		result |= Check(!ready && !sentence.Are_Textures_Published() &&
			a->Peek_Texture() == nullptr && c->Peek_Texture() == nullptr &&
			published != nullptr && published->Is_Initialized() &&
			device.CreationAttempts() == start + 3 && device.LiveCount() == 1,
			"a partial atlas upload defers the entire sentence");
		result |= Check(RenderFrame(sentence, owner, RENDER_RESULT_FAILED) &&
			device.PresentCount() == presents,
			"an atlas failure fails the frame and prevents presentation");
		result |= Check(!sentence.Are_Textures_Published() &&
			first->Num_Refs() == 2 && middle->Num_Refs() == 1 && last->Num_Refs() == 2 &&
			device.CreationAttempts() == start + 5 && device.LiveCount() == 1,
			"repeated failures retain only the unpublished atlas references");
		device.FailWidth(0);
		result |= Check(RenderFrame(sentence, owner, RENDER_RESULT_OK) &&
			device.PresentCount() == presents + 1,
			"a successful atlas retry completes and presents the next frame");
		const unsigned char *bytes = nullptr;
		size_t rowPitch = 0, slicePitch = 0;
		result |= Check(sentence.Are_Textures_Published() && device.LiveCount() == 3 &&
			sentence.Renderers.Count() == 3 && sentence.Renderers[0].Renderer == a &&
			sentence.Renderers[1].Renderer == b && sentence.Renderers[2].Renderer == c &&
			b->Peek_Texture() == published && a->Peek_Texture() != nullptr &&
			a->Peek_Texture()->Get_Native_Subresource_Data(0, 0, &bytes, &rowPitch, &slicePitch) &&
			bytes != nullptr && rowPitch >= 8 && slicePitch >= 8 && bytes[3] == 136 && bytes[7] == 255,
			"an unchanged sentence recovers its glyph pixels and original renderer order");
		result |= Check(RenderFrame(sentence, owner, RENDER_RESULT_OK) &&
			device.PresentCount() == presents + 2 && device.CreationAttempts() == start + 7 &&
			first->Num_Refs() == 1 && last->Num_Refs() == 1,
			"healthy cached renders issue no new atlas uploads");
		if (published)
		{
			NativeW3DTextureHandle ordinary, pinned;
			NativeGameRenderOwnerScope scope;
			result |= Check(scope.Get() == &owner &&
				published->Acquire_Native_Texture(&ordinary) &&
				published->Acquire_Native_Texture_Pinned(scope, &pinned) &&
				pinned.isValid() && pinned.resource == ordinary.resource &&
				pinned.attachmentGeneration == ordinary.attachmentGeneration,
				"sampling under the caller pin resolves the current atlas generation");
			pinned.attachmentGeneration = ordinary.attachmentGeneration == 1 ? 2 : 1;
			result |= Check(!published->Acquire_Native_Texture_Pinned(scope, &pinned) &&
				!pinned.isValid() && published->Acquire_Native_Texture_Pinned(scope, &pinned) &&
				pinned.attachmentGeneration == ordinary.attachmentGeneration,
				"a caller pin cannot authorize a stale generation or block a fresh retry");
		}
		sentence.Reset();

		Queue(sentence, middle);
		Queue(sentence, first);
		device.FailWidth(2);
		result |= Check(RenderFrame(sentence, owner, RENDER_RESULT_FAILED) &&
			device.PresentCount() == presents + 2 &&
			!sentence.Are_Textures_Published() && device.LiveCount() == 1 &&
			first->Num_Refs() == 2, "reset fixture retains a failed pending atlas without presentation");
		sentence.Reset();
		device.FailWidth(0);
		result |= Check(RenderFrame(sentence, owner, RENDER_RESULT_OK) &&
			device.PresentCount() == presents + 3 && sentence.Are_Textures_Published() &&
			device.LiveCount() == 0 && device.CreationAttempts() == start + 9 &&
			first->Num_Refs() == 1 && middle->Num_Refs() == 1,
			"reset retires both atlases, cancels retries and permits the next frame");
		first->Release_Ref();
		middle->Release_Ref();
		last->Release_Ref();
		return result;
	}
};

int main()
{
	using namespace rts::render;
	int result = 0;
	TextureTestDevice device;
	{
		NativeW3D2 owner;
		const RenderResult attached = owner.AttachBackend(&device, device.immediateContext());
		result |= Check(attached == RENDER_RESULT_OK,
			"the sentence fixture attaches a native game render owner");
		if (attached == RENDER_RESULT_OK)
		{
			result |= Render2DSentenceTestAccess::Run(device, owner);
			const bool resourcesRetired = device.LiveCount() == 0;
			const RenderResult shutdown = owner.Shutdown();
			result |= Check(resourcesRetired && shutdown == RENDER_RESULT_OK,
				"the sentence fixture retires its atlases and native owner");
		}
	}
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(8);
	result |= Check(host.Attach(&device, device.immediateContext()) ==
		RENDER_RESULT_OK && resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
		"the title texture fixture binds one native owner-thread registry");
	{
		SurfaceClass *source = new SurfaceClass(2, 2, WW3D_FORMAT_A8R8G8B8);
		const unsigned char fog[16] = {
			0, 0, 0, 255, 64, 64, 64, 255,
			128, 128, 128, 255, 255, 255, 255, 255 };
		int sourcePitch = 0;
		unsigned char *sourceBytes = static_cast<unsigned char *>(source->Lock(&sourcePitch));
		result |= Check(sourceBytes != nullptr && sourcePitch >= 8,
			"CPU shroud source exposes its two-row image");
		if (sourceBytes != nullptr && sourcePitch >= 8)
		{
			std::memcpy(sourceBytes, fog, 8);
			std::memcpy(sourceBytes + sourcePitch, fog + 8, 8);
		}
		result |= Check(source->Unlock_Native_Surface(),
			"standalone CPU surface unlock succeeds without a GPU texture owner");
		for (unsigned int reset = 0; reset < 2; ++reset)
		{
			TextureClass *destination = new TextureClass(4, 4, WW3D_FORMAT_R5G6B5,
				MIP_LEVELS_1, TextureBaseClass::POOL_DEFAULT);
			SurfaceClass *surface = destination->Get_Surface_Level(0);
			result |= Check(surface != nullptr, "shroud destination owns a writable native surface");
			if (surface != nullptr)
			{
				int destinationPitch = 0;
				unsigned char *destinationBytes = static_cast<unsigned char *>(surface->Lock(&destinationPitch));
				const unsigned char border = static_cast<unsigned char>(17 + reset);
				if (destinationBytes != nullptr && destinationPitch >= 16)
					for (unsigned int y = 0; y < 4; ++y)
						for (unsigned int x = 0; x < 4; ++x)
						{
							unsigned char *pixel = destinationBytes + y * destinationPitch + x * 4;
							pixel[0] = pixel[1] = pixel[2] = border; pixel[3] = 255;
						}
				result |= Check(destinationBytes != nullptr && destinationPitch >= 16 &&
					surface->Unlock_Native_Surface() && surface->Copy_Native(1, 1, 0, 0, 2, 2, source),
					"CPU shroud data publishes into the bordered destination after creation or reset");
				const unsigned char *published = nullptr;
				size_t rowPitch = 0, slicePitch = 0;
				result |= Check(destination->Get_Native_Subresource_Data(0, 0, &published, &rowPitch, &slicePitch) &&
					published != nullptr && rowPitch >= 16 && slicePitch >= rowPitch * 4 &&
					published[0] == border && published[3 * rowPitch + 12] == border &&
					std::memcmp(published + rowPitch + 4, fog, 8) == 0 &&
					std::memcmp(published + 2 * rowPitch + 4, fog + 8, 8) == 0,
					"shroud publication preserves black, partial and visible cells plus the reset border");
				destinationBytes = static_cast<unsigned char *>(surface->Lock(&destinationPitch));
				if (destinationBytes != nullptr) destinationBytes[0] = 99;
				device.FailRefresh(true);
				result |= Check(destinationBytes != nullptr && !surface->Unlock_Native_Surface(),
					"attached surface unlock still reports a failed GPU publication");
				device.FailRefresh(false);
				result |= Check(surface->Publish_Native_Changes(),
					"failed attached publication can retry its retained bytes");
				surface->Release_Ref();
			}
			destination->Release_Ref();
		}
		source->Release_Ref();
	}
	{
		// Font atlases are CPU A4R4G4B4 surfaces, while native sampled texture
		// storage is BGRA8. Exercise the sentence upload constructor with transparent,
		// partially covered, and opaque white glyph pixels.
		SurfaceClass *atlas = new SurfaceClass(3, 1, WW3D_FORMAT_A4R4G4B4);
		int pitch = 0;
		unsigned short *pixels = static_cast<unsigned short *>(atlas->Lock(&pitch));
		result |= Check(pixels != nullptr && pitch >= 6, "font atlas exposes pitched A4R4G4B4 pixels");
		if (pixels != nullptr && pitch >= 6)
		{
			pixels[0] = 0x0fff;
			pixels[1] = 0x8fff;
			pixels[2] = 0xffff;
			atlas->Unlock();
			TextureClass *font = new TextureClass(atlas, MIP_LEVELS_1);
			const unsigned char *uploaded = nullptr;
			size_t rowPitch = 0, slicePitch = 0;
			result |= Check(font->Is_Initialized() &&
				font->Get_Native_Subresource_Data(0, 0, &uploaded, &rowPitch, &slicePitch) &&
				uploaded != nullptr && rowPitch >= 12 && slicePitch >= 12 &&
				uploaded[0] == 255 && uploaded[3] == 0 &&
				uploaded[4] == 255 && uploaded[7] == 136 &&
				uploaded[8] == 255 && uploaded[11] == 255,
				"sentence surface upload preserves transparent, antialiased, and opaque glyph alpha");
			SurfaceClass *fontSurface = font->Get_Surface_Level(0);
			int fontPitch = 0;
			unsigned char *fontPixels = fontSurface == nullptr ? nullptr :
				static_cast<unsigned char *>(fontSurface->Lock(&fontPitch));
			if (fontPixels != nullptr) fontPixels[0] = 0x7e;
			result |= Check(fontPixels != nullptr && fontPitch >= 12 &&
				fontSurface->Unlock_Native_Surface() &&
				font->Get_Native_Subresource_Data(0, 0, &uploaded, &rowPitch,
					&slicePitch) && uploaded[0] == 0x7e,
				"ordinary CPU font-surface edits still publish");
			if (fontSurface != nullptr) fontSurface->Release_Ref();
			font->Release_Ref();
		}
		atlas->Release_Ref();
	}
	{
		// A SurfaceClass keeps its original pixel geometry and format. Reusing the
		// same TextureClass for a compatible-pitch replacement must not let that
		// old view reinterpret the replacement's CPU bytes as its old format.
		TextureClass *replaced = new TextureClass(64, 32, WW3D_FORMAT_U8V8,
			MIP_LEVELS_1, TextureBaseClass::POOL_DEFAULT, false, false, false);
		TextureDescriptor oldDescriptor;
		oldDescriptor.width = 64;
		oldDescriptor.height = 32;
		oldDescriptor.mipCount = 1;
		oldDescriptor.arrayCount = 1;
		oldDescriptor.dimension = RENDER_TEXTURE_2D;
		oldDescriptor.format = RENDER_FORMAT_R8G8_SNORM;
		oldDescriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
		oldDescriptor.usage = RENDER_USAGE_DEFAULT;
		unsigned char oldPixels[64 * 32 * 2];
		std::memset(oldPixels, 0x18, sizeof(oldPixels));
		TextureSubresourceData oldSubresource;
		oldSubresource.data = oldPixels;
		oldSubresource.rowPitch = 64 * 2;
		oldSubresource.slicePitch = sizeof(oldPixels);
		const bool oldTexturePublished = replaced != nullptr &&
			replaced->Apply_Native_Texture(oldDescriptor, &oldSubresource, 1,
				WW3D_FORMAT_U8V8, true);
		SurfaceClass *oldView = oldTexturePublished ?
			replaced->Get_Surface_Level(0) : nullptr;
		SurfaceClass::SurfaceDescription oldDescription;
		if (oldView != nullptr) oldView->Get_Description(oldDescription);
		int oldPitch = -1;
		unsigned char *oldViewPixels = oldView == nullptr ? nullptr :
			static_cast<unsigned char *>(oldView->Lock(&oldPitch));
		const bool oldViewWasUsable = oldViewPixels != nullptr &&
			oldPitch == 64 * 2 && oldDescription.Width == 64 &&
			oldDescription.Height == 32 &&
			oldDescription.Format == WW3D_FORMAT_U8V8;
		if (oldViewPixels != nullptr) oldView->Unlock_Read_Only();

		TextureDescriptor newDescriptor = oldDescriptor;
		newDescriptor.width = 32;
		newDescriptor.height = 32;
		newDescriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM;
		unsigned char newPixels[32 * 32 * 4];
		std::memset(newPixels, 0x6d, sizeof(newPixels));
		TextureSubresourceData newSubresource;
		newSubresource.data = newPixels;
		newSubresource.rowPitch = 32 * 4;
		newSubresource.slicePitch = sizeof(newPixels);
		const bool replacementPublished = oldViewWasUsable &&
			replaced->Apply_Native_Texture(newDescriptor, &newSubresource, 1,
				WW3D_FORMAT_A8R8G8B8, true);
		int stalePitch = -1;
		unsigned char *stalePixels = oldView == nullptr ? nullptr :
			static_cast<unsigned char *>(oldView->Lock(&stalePitch));
		if (stalePixels != nullptr) oldView->Unlock_Read_Only();
		SurfaceClass *freshView = replacementPublished ?
			replaced->Get_Surface_Level(0) : nullptr;
		SurfaceClass::SurfaceDescription freshDescription;
		if (freshView != nullptr) freshView->Get_Description(freshDescription);
		int freshPitch = -1;
		unsigned char *freshPixels = freshView == nullptr ? nullptr :
			static_cast<unsigned char *>(freshView->Lock(&freshPitch));
		const bool freshViewMatchesReplacement = freshPixels != nullptr &&
			freshPitch == 32 * 4 && freshDescription.Width == 32 &&
			freshDescription.Height == 32 &&
			freshDescription.Format == WW3D_FORMAT_A8R8G8B8 &&
			freshPixels[0] == 0x6d;
		if (freshPixels != nullptr) freshView->Unlock_Read_Only();
		result |= Check(oldTexturePublished && oldViewWasUsable &&
			replacementPublished && stalePixels == nullptr && stalePitch == -1 &&
			freshViewMatchesReplacement,
			"a retained view rejects compatible-pitch texture replacement while a fresh view uses its new format and geometry");
		if (freshView != nullptr) freshView->Release_Ref();
		if (oldView != nullptr) oldView->Release_Ref();
		if (replaced != nullptr) replaced->Release_Ref();
	}

	TextureClass *target = new TextureClass(64, 32, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_1, TextureClass::POOL_DEFAULT, true);
	NativeW3DSurfaceHandle beforeRecovery;
	result |= Check(target != nullptr && target->Is_Initialized() &&
		target->Acquire_Native_Surface(0, 0, true, &beforeRecovery) &&
		beforeRecovery.isValid() && beforeRecovery.width == 64 &&
		beforeRecovery.height == 32 &&
		beforeRecovery.format == RENDER_FORMAT_B8G8R8A8_UNORM &&
		device.LiveCount() == 1,
		"a title TextureClass creates an initialized typed native color target");
	SurfaceClass *lockedView = target->Get_Surface_Level(0);
	SurfaceClass *retainedView = target->Get_Surface_Level(0);
	int lockedPitch = 0;
	unsigned char *lockedPixels = lockedView == nullptr ? nullptr :
		static_cast<unsigned char *>(lockedView->Lock(&lockedPitch));
	result |= Check(lockedView != nullptr && retainedView != nullptr &&
		lockedPixels != nullptr && lockedPitch >= 64 * 4,
		"texture-backed SurfaceClass views expose the CPU-authoritative target before output");
	if (lockedPixels != nullptr && lockedPitch >= 64 * 4)
	{
		lockedPixels[0] = 0x3c;
		lockedPixels[1] = 0x4d;
		lockedPixels[2] = 0x5e;
	}
	RenderTargetBinding outputBinding;
	outputBinding.useBackBufferColor = false;
	outputBinding.hasColor = true;
	outputBinding.color.resource = beforeRecovery.texture.resource;
	result |= Check(device.immediateContext()->beginFrame() == RENDER_RESULT_OK &&
		device.immediateContext()->setRenderTargets(outputBinding) == RENDER_RESULT_OK &&
		target->Publish_Native_Output(beforeRecovery) &&
		device.immediateContext()->endFrame() == RENDER_RESULT_OK,
		"accepted output binding publishes GPU authority into the texture cache");
	NativeW3DTextureHandle rendered;
	NativeW3DGpuContentLease renderedLease;
	const unsigned char *cpuPixels = nullptr;
	size_t cpuPitch = 0, cpuBytes = 0;
	result |= Check(target->Acquire_Native_Texture(&rendered, &renderedLease) &&
		renderedLease.isValid() &&
		!target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch, &cpuBytes),
		"GPU-authored target samples through a lease and hides stale creation pixels");
	const bool staleUnlockRejected = lockedView != nullptr &&
		!lockedView->Unlock_Native_Surface();
	NativeW3DTextureHandle afterRejectedUnlock;
	NativeW3DGpuContentLease afterRejectedLease;
	result |= Check(staleUnlockRejected &&
		!target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch,
			&cpuBytes) &&
		target->Acquire_Native_Texture(&afterRejectedUnlock,
			&afterRejectedLease) && afterRejectedLease.isValid(),
		"a pre-output partial CPU edit is rejected without reviving stale pixels over GPU authority");
	int rejectedPitch = -1;
	unsigned char *rejectedPixels = retainedView == nullptr ? nullptr :
		static_cast<unsigned char *>(retainedView->Lock(&rejectedPitch));
	if (rejectedPixels != nullptr) retainedView->Unlock_Read_Only();
	result |= Check(rejectedPixels == nullptr && rejectedPitch == -1,
		"a retained SurfaceClass view cannot lock its stale CPU shadow after GPU output");
	device.FailCreation(true);
	TextureClass *failedTarget = new TextureClass(32, 32,
		WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_1,
		TextureClass::POOL_DEFAULT, true);
	NativeW3DSurfaceHandle failedSurface;
	result |= Check(failedTarget != nullptr &&
		!failedTarget->Is_Initialized() &&
		!failedTarget->Acquire_Native_Surface(0, 0, true, &failedSurface) &&
		!failedSurface.isValid() && device.LiveCount() == 1,
		"backend allocation failure leaves no initialized texture or surface token");
	failedTarget->Release_Ref();
	device.FailCreation(false);

	const unsigned int priorEpoch = beforeRecovery.backendEpoch;
	result |= Check(device.recoverDevice() == RENDER_RESULT_OK &&
		host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
		device.RecoveryCount() == 1,
		"the native resource host publishes one owner-thread recovery epoch");
	NativeW3DTextureHandle invalidated;
	result |= Check(!target->Acquire_Native_Texture(&invalidated) &&
		!invalidated.isValid() &&
		!target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch, &cpuBytes),
		"recovery cannot silently replace GPU output with its initial CPU-zero image");
	NativeW3DSurfaceHandle afterRecovery = beforeRecovery;
	result |= Check(target->Is_Initialized() &&
		target->Acquire_Native_Surface(0, 0, true, &afterRecovery) &&
		afterRecovery.isValid() && afterRecovery.backendEpoch != priorEpoch &&
		afterRecovery.width == 64 && afterRecovery.height == 32,
		"TextureClass reacquires its typed output surface after device recovery");
	outputBinding.color.resource = afterRecovery.texture.resource;
	result |= Check(device.immediateContext()->beginFrame() == RENDER_RESULT_OK &&
		device.immediateContext()->setRenderTargets(outputBinding) == RENDER_RESULT_OK &&
		target->Publish_Native_Output(afterRecovery) &&
		device.immediateContext()->endFrame() == RENDER_RESULT_OK &&
		target->Acquire_Native_Texture(&invalidated),
		"explicit post-recovery output publication restores current GPU sampling");
	NativeW3DTextureHandle staleHandle = rendered;
	result |= Check(!target->Acquire_Native_Texture(&staleHandle, &renderedLease),
		"an explicitly requested pre-recovery GPU lease remains invalid");
	unsigned char freshPixels[64 * 32 * 4];
	std::memset(freshPixels, 0xa5, sizeof(freshPixels));
	result |= Check(target->Publish_Native_BGRA8(freshPixels, 64 * 4,
		sizeof(freshPixels)) &&
		target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch,
			&cpuBytes) && cpuPitch == 64 * 4 && cpuBytes == sizeof(freshPixels) &&
		cpuPixels[0] == 0xa5,
		"a fresh CPU-generated render-target image can restore CPU authority");
	int freshPitch = 0;
	unsigned char *freshViewPixels = retainedView == nullptr ? nullptr :
		static_cast<unsigned char *>(retainedView->Lock(&freshPitch));
	result |= Check(freshViewPixels != nullptr && freshPitch == 64 * 4 &&
		freshViewPixels[0] == 0xa5,
		"a retained render-target view rebases before locking a fresh CPU upload");
	if (retainedView != nullptr && freshViewPixels != nullptr)
		retainedView->Unlock_Read_Only();
	SurfaceClass *firstCpuView = target->Get_Surface_Level(0);
	SurfaceClass *staleCpuView = target->Get_Surface_Level(0);
	int firstCpuPitch = 0;
	int staleCpuPitch = 0;
	unsigned char *firstCpuPixels = firstCpuView == nullptr ? nullptr :
		static_cast<unsigned char *>(firstCpuView->Lock(&firstCpuPitch));
	unsigned char *staleCpuPixels = staleCpuView == nullptr ? nullptr :
		static_cast<unsigned char *>(staleCpuView->Lock(&staleCpuPitch));
	if (firstCpuPixels != nullptr) firstCpuPixels[0] = 0x3a;
	if (staleCpuPixels != nullptr) staleCpuPixels[4] = 0x4b;
	const bool firstCpuViewUnlockSucceeded = firstCpuPixels != nullptr &&
		firstCpuView->Unlock_Native_Surface();
	const bool firstCpuViewPublished = firstCpuPitch == 64 * 4 &&
		firstCpuViewUnlockSucceeded;
	const bool staleCallerBytesPreserved = staleCpuPixels != nullptr &&
		staleCpuPixels[4] == 0x4b;
	const bool staleCpuViewUnlockRejected = staleCpuPixels != nullptr &&
		!staleCpuView->Unlock_Native_Surface();
	const bool staleCpuViewRejected = staleCpuPitch == 64 * 4 &&
		staleCpuViewUnlockRejected && staleCallerBytesPreserved;
	const unsigned char *afterStaleCpuView = nullptr;
	size_t afterStaleCpuPitch = 0;
	size_t afterStaleCpuBytes = 0;
	const bool staleCpuViewPreservedNewerPixels =
		target->Get_Native_Subresource_Data(0, 0, &afterStaleCpuView,
			&afterStaleCpuPitch, &afterStaleCpuBytes) &&
		afterStaleCpuView != nullptr && afterStaleCpuPitch == 64 * 4 &&
		afterStaleCpuBytes == sizeof(freshPixels) &&
		afterStaleCpuView[0] == 0x3a && afterStaleCpuView[4] == 0xa5;
	result |= Check(firstCpuViewPublished && staleCpuViewRejected &&
		staleCpuViewPreservedNewerPixels,
		"a stale partial CPU view is rejected without overwriting a newer view's published pixels");
	if (firstCpuView != nullptr) firstCpuView->Release_Ref();
	if (staleCpuView != nullptr) staleCpuView->Release_Ref();
	NativeW3DTextureContentStamp beforeFailedWriteStamp;
	const bool hasBeforeFailedWriteStamp = target->
		Get_Native_Subresource_Content_Stamp(0, 0,
			&beforeFailedWriteStamp) && beforeFailedWriteStamp.isValid() &&
		beforeFailedWriteStamp.authority == NATIVE_W3D_CONTENT_CPU;
	SurfaceClass *failedWriteView = target->Get_Surface_Level(0);
	int failedWritePitch = 0;
	unsigned char *failedWritePixels = failedWriteView == nullptr ? nullptr :
		static_cast<unsigned char *>(failedWriteView->Lock(&failedWritePitch));
	if (failedWritePixels != nullptr && failedWritePitch == 64 * 4)
		failedWritePixels[12] = 0x6c;
	device.FailRefresh(true);
	const unsigned int refreshesBeforeSurfaceFailure = device.RefreshCount();
	const bool failedSurfacePublication = failedWritePixels != nullptr &&
		failedWritePitch == 64 * 4 &&
		!failedWriteView->Unlock_Native_Surface();
	const bool failedCallerBytesPreserved = failedWritePixels != nullptr &&
		failedWritePixels[12] == 0x6c;
	if (failedWriteView != nullptr) failedWriteView->Release_Ref();
	NativeW3DTextureContentStamp failedWriteStamp;
	const bool failedWriteStampAdvanced = hasBeforeFailedWriteStamp &&
		target->Get_Native_Subresource_Content_Stamp(0, 0, &failedWriteStamp) &&
		failedWriteStamp.isValid() &&
		failedWriteStamp.authority == NATIVE_W3D_CONTENT_INVALID &&
		failedWriteStamp.cpuShadowRevision ==
			beforeFailedWriteStamp.cpuShadowRevision + 1;
	device.FailRefresh(false);
	SurfaceClass *retriedWriteView = target->Get_Surface_Level(0);
	NativeW3DTextureContentStamp retriedWriteStamp;
	const bool retryRestoredCpuAuthority = retriedWriteView != nullptr &&
		target->Get_Native_Subresource_Content_Stamp(0, 0,
			&retriedWriteStamp) && retriedWriteStamp.isValid() &&
		retriedWriteStamp.authority == NATIVE_W3D_CONTENT_CPU &&
		retriedWriteStamp.cpuShadowRevision == failedWriteStamp.cpuShadowRevision;
	int retriedWritePitch = 0;
	unsigned char *retriedWritePixels = retriedWriteView == nullptr ? nullptr :
		static_cast<unsigned char *>(retriedWriteView->Lock(&retriedWritePitch));
	const bool retriedSurfaceBytes = retriedWritePixels != nullptr &&
		retriedWritePitch == 64 * 4 && retriedWritePixels[12] == 0x6c;
	if (retriedWriteView != nullptr && retriedWritePixels != nullptr)
		retriedWriteView->Unlock_Read_Only();
	result |= Check(failedSurfacePublication && failedCallerBytesPreserved &&
		failedWriteStampAdvanced &&
		retryRestoredCpuAuthority && retriedSurfaceBytes &&
		device.RefreshCount() == refreshesBeforeSurfaceFailure + 2,
		"a released failed SurfaceClass edit retries the exact retained image through a fresh view");
	if (retriedWriteView != nullptr) retriedWriteView->Release_Ref();

	SurfaceClass *pendingBeforeGpuView = target->Get_Surface_Level(0);
	int pendingBeforeGpuPitch = 0;
	unsigned char *pendingBeforeGpuPixels = pendingBeforeGpuView == nullptr ? nullptr :
		static_cast<unsigned char *>(pendingBeforeGpuView->Lock(
			&pendingBeforeGpuPitch));
	if (pendingBeforeGpuPixels != nullptr && pendingBeforeGpuPitch == 64 * 4)
		pendingBeforeGpuPixels[16] = 0x74;
	device.FailRefresh(true);
	const unsigned int refreshesBeforePendingGpuWrite = device.RefreshCount();
	const bool failedPendingGpuWrite = pendingBeforeGpuPixels != nullptr &&
		pendingBeforeGpuPitch == 64 * 4 &&
		!pendingBeforeGpuView->Unlock_Native_Surface();
	if (pendingBeforeGpuView != nullptr) pendingBeforeGpuView->Release_Ref();
	device.FailRefresh(false);
	NativeW3DTextureContentStamp pendingBeforeGpuStamp;
	const bool pendingBeforeGpuStampValid = failedPendingGpuWrite &&
		target->Get_Native_Subresource_Content_Stamp(0, 0,
			&pendingBeforeGpuStamp) && pendingBeforeGpuStamp.isValid() &&
		pendingBeforeGpuStamp.authority == NATIVE_W3D_CONTENT_INVALID;

	NativeW3DSurfaceHandle retryOutput;
	RenderTargetBinding retryOutputBinding;
	retryOutputBinding.useBackBufferColor = false;
	retryOutputBinding.hasColor = true;
	const bool gpuOutputPublished =
		target->Acquire_Native_Surface(0, 0, true, &retryOutput) &&
		retryOutput.isValid();
	if (gpuOutputPublished)
	{
		retryOutputBinding.color.resource = retryOutput.texture.resource;
	}
	const bool outputBecameAuthoritative = gpuOutputPublished &&
		device.immediateContext()->beginFrame() == RENDER_RESULT_OK &&
		device.immediateContext()->setRenderTargets(retryOutputBinding) ==
			RENDER_RESULT_OK &&
		target->Publish_Native_Output(retryOutput) &&
		device.immediateContext()->endFrame() == RENDER_RESULT_OK;
	NativeW3DTextureContentStamp gpuOutputStamp;
	const bool outputAdvancedAuthority = outputBecameAuthoritative &&
		target->Get_Native_Subresource_Content_Stamp(0, 0, &gpuOutputStamp) &&
		gpuOutputStamp.isValid() &&
		gpuOutputStamp.authority == NATIVE_W3D_CONTENT_GPU_RENDER_TARGET &&
		pendingBeforeGpuStampValid &&
		gpuOutputStamp != pendingBeforeGpuStamp;
	TextureClass *unrelated = new TextureClass(4, 4, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_1, TextureClass::POOL_DEFAULT);
	unsigned char unrelatedUpload[4 * 4 * 4];
	std::memset(unrelatedUpload, 0xb4, sizeof(unrelatedUpload));
	device.FailRefresh(true);
	const unsigned int refreshesBeforeGpuInvalidation = device.RefreshCount();
	const bool unrelatedGpuInvalidationFailure = unrelated != nullptr &&
		!unrelated->Publish_Native_BGRA8(unrelatedUpload, 4 * 4,
			sizeof(unrelatedUpload));
	device.FailRefresh(false);
	NativeW3DTextureContentStamp afterGpuInvalidationStamp;
	const bool gpuOutputWasInvalidated = unrelatedGpuInvalidationFailure &&
		target->Get_Native_Subresource_Content_Stamp(0, 0,
			&afterGpuInvalidationStamp) && afterGpuInvalidationStamp.isValid() &&
		afterGpuInvalidationStamp.authority == NATIVE_W3D_CONTENT_INVALID &&
		afterGpuInvalidationStamp.authorityEpoch != gpuOutputStamp.authorityEpoch &&
		afterGpuInvalidationStamp != gpuOutputStamp;
	const unsigned int refreshesAfterGpuInvalidation = device.RefreshCount();
	NativeW3DTextureHandle gpuInvalidatedHandle;
	NativeW3DGpuContentLease gpuInvalidatedLease;
	SurfaceClass *gpuInvalidatedSurface = target->Get_Surface_Level(0);
	const bool gpuAuthoredShadowDenied =
		!target->Acquire_Native_Texture(&gpuInvalidatedHandle,
			&gpuInvalidatedLease) && !gpuInvalidatedHandle.isValid() &&
		!target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch,
			&cpuBytes) && gpuInvalidatedSurface == nullptr &&
		device.RefreshCount() == refreshesAfterGpuInvalidation;
	result |= Check(pendingBeforeGpuStampValid && outputAdvancedAuthority &&
		unrelatedGpuInvalidationFailure && gpuOutputWasInvalidated &&
		refreshesBeforeGpuInvalidation ==
			refreshesBeforePendingGpuWrite + 1 &&
		refreshesBeforeGpuInvalidation + 1 == refreshesAfterGpuInvalidation &&
		gpuAuthoredShadowDenied,
		"a newer GPU write and unrelated failed refresh cannot revive the released stale CPU edit");
	if (gpuInvalidatedSurface != nullptr) gpuInvalidatedSurface->Release_Ref();

	unsigned char cpuAfterOutput[64 * 32 * 4];
	std::memset(cpuAfterOutput, 0x91, sizeof(cpuAfterOutput));
	const bool freshCpuUpload = outputBecameAuthoritative &&
		target->Publish_Native_BGRA8(cpuAfterOutput, 64 * 4,
			sizeof(cpuAfterOutput));
	unsigned char pendingAfterOutput[64 * 32 * 4];
	std::memset(pendingAfterOutput, 0x2a, sizeof(pendingAfterOutput));
	device.FailRefresh(true);
	const unsigned int refreshesBeforeInvalidation = device.RefreshCount();
	const bool targetCpuFailureRecorded = freshCpuUpload &&
		!target->Publish_Native_BGRA8(pendingAfterOutput, 64 * 4,
			sizeof(pendingAfterOutput));
	NativeW3DTextureContentStamp pendingAfterOutputFailureStamp;
	const bool pendingFailureStampValid = targetCpuFailureRecorded &&
		target->Get_Native_Subresource_Content_Stamp(0, 0,
			&pendingAfterOutputFailureStamp) &&
		pendingAfterOutputFailureStamp.isValid() &&
		pendingAfterOutputFailureStamp.authority == NATIVE_W3D_CONTENT_INVALID;
	const bool unrelatedCpuFailureRecorded = unrelated != nullptr &&
		!unrelated->Publish_Native_BGRA8(unrelatedUpload, 4 * 4,
			sizeof(unrelatedUpload));
	device.FailRefresh(false);
	const unsigned int refreshesAfterInvalidation = device.RefreshCount();
	NativeW3DTextureContentStamp invalidatedPendingStamp;
	const bool laterInvalidationChangedStamp = pendingFailureStampValid &&
		target->Get_Native_Subresource_Content_Stamp(0, 0,
			&invalidatedPendingStamp) && invalidatedPendingStamp.isValid() &&
		invalidatedPendingStamp.authority == NATIVE_W3D_CONTENT_INVALID &&
		invalidatedPendingStamp.authorityEpoch !=
			pendingAfterOutputFailureStamp.authorityEpoch &&
		invalidatedPendingStamp != pendingAfterOutputFailureStamp;
	NativeW3DTextureHandle deniedHandle;
	NativeW3DGpuContentLease deniedLease;
	SurfaceClass *deniedSurface = target->Get_Surface_Level(0);
	const bool staleCpuShadowDenied =
		!target->Acquire_Native_Texture(&deniedHandle, &deniedLease) &&
		!deniedHandle.isValid() &&
		!target->Get_Native_Subresource_Data(0, 0, &cpuPixels, &cpuPitch,
			&cpuBytes) && deniedSurface == nullptr &&
		!target->Acquire_Native_Texture(&deniedHandle, &deniedLease) &&
		device.RefreshCount() == refreshesAfterInvalidation;
	result |= Check(targetCpuFailureRecorded && pendingFailureStampValid &&
		unrelatedCpuFailureRecorded && laterInvalidationChangedStamp &&
		refreshesBeforeInvalidation + 2 == refreshesAfterInvalidation &&
		staleCpuShadowDenied,
		"a later global authority invalidation cannot reauthorize a failed CPU image after GPU output");
	if (deniedSurface != nullptr) deniedSurface->Release_Ref();
	if (unrelated != nullptr) unrelated->Release_Ref();
	if (lockedView != nullptr) lockedView->Release_Ref();
	if (retainedView != nullptr) retainedView->Release_Ref();

	target->Release_Ref();
	result |= Check(device.LiveCount() == 0 &&
		UnbindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK &&
		host.Detach() == RENDER_RESULT_OK,
		"title texture teardown retires native ownership before host shutdown");
	device.shutdown();
	return result;
}
