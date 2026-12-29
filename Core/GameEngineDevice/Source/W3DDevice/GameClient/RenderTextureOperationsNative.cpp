/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
*/

#include "W3DDevice/GameClient/RenderTextureOperations.h"
#include <WW3D2/texture.h>
#include "W3DDevice/GameClient/RenderTreeTextureAtlas.h"
#include "Renderer/RenderGameClientNative.h"
#include <WW3D2/texturemipgenerator.h>
#include <cstring>

bool RenderTreeTextureAtlas::begin(unsigned width)
{
	complete = false;
	count = edge = 0;
	if (width < TileWidth || width > 2048 || (width & (width - 1))) return false;
	unsigned bytes = 0;
	for (unsigned w = width; w; w >>= 1) {
		offset[count++] = bytes;
		bytes += 4 * w * w;
	}
	try {
		pixels.assign(bytes, 0);
	} catch (...) {
		return false;
	}
	edge = width;
	return true;
}

bool RenderTreeTextureAtlas::place(unsigned x, unsigned y,
	const unsigned char *const (&source)[TileLevels])
{
	if (!edge || complete || (x | y) % TileWidth ||
		x > edge - TileWidth || y > edge - TileWidth) return false;
	for (unsigned i = 0; i < TileLevels; ++i)
		if (!source[i]) return false;

	// The loader already box-filtered each aligned 64x64 square. A vertical
	// flip commutes with that integer average, including alpha. Down to one
	// pixel per tile, no box samples another square or an unoccupied cell.
	for (unsigned i = 0; i < TileLevels; ++i) {
		const unsigned size = TileWidth >> i;
		const unsigned width = edge >> i;
		const unsigned origin = offset[i] + 4 * ((y >> i) * width + (x >> i));
		for (unsigned row = 0; row < size; ++row)
			std::memcpy(pixels.data() + origin + row * width * 4,
				source[i] + (size - 1 - row) * size * 4, size * 4);
	}
	return true;
}

bool RenderTreeTextureAtlas::finish()
{
	if (!edge || complete) return false;
	for (unsigned i = TileLevels; i < count; ++i) {
		const unsigned w = edge >> (i - 1);
		if (!Generate_Texture_Mip_Level_Box(pixels.data() + offset[i - 1], w * 4, w, w,
			pixels.data() + offset[i], w * 2, WW3D_FORMAT_A8R8G8B8)) return false;
	}
	complete = true;
	return true;
}

bool RenderTreeTextureAtlas::publish(TextureClass *destination) const
{
	using namespace rts::render;
	if (!complete || !destination || destination->Is_Initialized() ||
		!destination->Is_Procedural() || destination->Get_Texture_Format() != WW3D_FORMAT_A8R8G8B8 ||
		destination->Get_Width() != static_cast<int>(edge) ||
		destination->Get_Height() != static_cast<int>(edge)) return false;
	TextureDescriptor descriptor;
	descriptor.width = descriptor.height = edge;
	descriptor.mipCount = count;
	descriptor.arrayCount = 1;
	descriptor.dimension = RENDER_TEXTURE_2D;
	descriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	TextureSubresourceData levels[MaxLevels];
	for (unsigned i = 0; i < count; ++i) {
		levels[i].data = pixels.data() + offset[i];
		levels[i].rowPitch = (edge >> i) * 4;
		levels[i].slicePitch = levels[i].rowPitch * (edge >> i);
	}
	// Preserve the old surface refresh barrier. Never publish a partial
	// atlas or retry with another uploader following a failed draw.
	NativeGameRenderOwnerScope guard;
	auto *owner = guard.Get();
	if (!owner || owner->FlushGameTextureDraws() != RENDER_RESULT_OK) return false;
	return destination->Apply_Native_Texture(descriptor, levels, count,
		WW3D_FORMAT_A8R8G8B8, true, true);
}

bool Generate_Render_Texture_Mip_Levels(TextureClass *texture)
{
	return texture != nullptr && texture->Generate_Native_Mip_Levels();
}

void Set_Render_Texture_LOD(TextureClass *texture, int lod)
{
	if (texture != nullptr) texture->Set_Native_Texture_LOD(lod);
}

void Set_Render_Texture_Default_LOD(TextureClass *texture, int lod)
{
	if (texture != nullptr) texture->Set_Default_Native_Texture_LOD(lod);
}

void Apply_Render_Texture_LOD_Policy(TextureClass *texture,
	int requested_lod, bool has_explicit_selection, int default_lod)
{
	if (texture == nullptr) return;
	if (has_explicit_selection)
		Set_Render_Texture_LOD(texture, requested_lod);
	else
		Set_Render_Texture_Default_LOD(texture, default_lod);
}

void Bind_Render_Texture_Alias(TextureClass *destination, TextureClass *source)
{
	(void)destination;
	(void)source;
}
