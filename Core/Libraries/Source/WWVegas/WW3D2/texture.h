/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

/***********************************************************************************************
 ***              C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S               ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : WW3D                                                         *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/ww3d2/texture.h                              $*
 *                                                                                             *
 *                  $Org Author:: Jani_p                                                      $*
 *                                                                                             *
 *                       Author : Kenny Mitchell                                               *
 *                                                                                             *
 *                     $Modtime:: 08/05/02 1:27p                                              $*
 *                                                                                             *
 *                    $Revision:: 46                                                          $*
 *                                                                                             *
 * 05/16/02 KM Base texture class to abstract major texture types, e.g. 3d, z, cube, etc.
 * 06/27/02 KM Texture class abstraction																			*
 * 08/05/02 KM Texture class redesign (revisited)
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#pragma once

#include "WWLib/always.h"
#include "WWLib/chunkio.h"
#include "surfaceclass.h"
#include "ww3dformat.h"
#include "WWLib/wwstring.h"
#include "WWMath/vector3.h"
#include "texturefilter.h"

class TextureLoader;
class LoaderThreadClass;
class TextureLoadTaskClass;
class TextureClass;
class CubeTextureClass;
class VolumeTextureClass;
#if defined(_WIN64)
struct NativeTextureStorage;
namespace rts { namespace render {
	class NativeGameRenderOwnerScope;
	class ThreadedRenderOwnerView;
	struct NativeW3DTextureHandle;
	struct NativeW3DSurfaceHandle;
	struct NativeW3DGpuContentLease;
	struct NativeW3DTextureContentStamp;
	struct TextureDescriptor;
	struct TextureSubresourceData;
} }
#endif

class TextureBaseClass : public RefCountClass
{
	friend class TextureLoader;
	friend class LoaderThreadClass;

public:

	enum PoolType
	{
		POOL_DEFAULT=0,
		POOL_MANAGED,
		POOL_SYSTEMMEM
	};

	enum TexAssetType
	{
		TEX_REGULAR,
		TEX_CUBEMAP,
		TEX_VOLUME
	};

	// base constructor for derived classes
	TextureBaseClass
	(
		unsigned width,
		unsigned height,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED,
		bool rendertarget=false,
		bool reducible=true
	);

	virtual ~TextureBaseClass() override;

	virtual TexAssetType Get_Asset_Type() const=0;

	// Names
	void	Set_Texture_Name(const char * name);
	void	Set_Full_Path(const char * path)			{ FullPath = path; }
	const StringClass& Get_Texture_Name() const		{ return Name; }
	const StringClass& Get_Full_Path() const			{ if (FullPath.Is_Empty ()) return Name; return FullPath; }

	unsigned Get_ID() const { return texture_id; }	// Each textrure has a unique id

	// The number of Mip levels in the texture
	unsigned int Get_Mip_Level_Count() const
	{
		return MipLevelCount;
	}

	// Note! Width and Height may be zero and may change if texture uses mipmaps
	int Get_Width() const
	{
		return Width;
	}
	int Get_Height() const
	{
		return Height;
	}

	// Time, after which the texture is invalidated if not used. Set to zero to indicate infinite.
	// Time is in milliseconds.
	void Set_Inactivation_Time(unsigned time) { InactivationTime=time; }
	int Get_Inactivation_Time() const { return InactivationTime; }

	// Texture priority affects texture management and caching.
	unsigned int Get_Priority();
	unsigned int Set_Priority(unsigned int priority);	// Returns previous priority

	// Debug utility functions for returning the texture memory usage
	virtual unsigned Get_Texture_Memory_Usage() const=0;

	bool Is_Initialized() const { return Initialized; }
	bool Is_Lightmap() const { return IsLightmap; }
	bool Is_Procedural() const { return IsProcedural; }
	bool Is_Reducible() const { return IsReducible; } //can texture be reduced in resolution for LOD purposes?

	static int _Get_Total_Locked_Surface_Size();
	static int _Get_Total_Texture_Size();
	static int _Get_Total_Lightmap_Texture_Size();
	static int _Get_Total_Procedural_Texture_Size();
	static int _Get_Total_Locked_Surface_Count();
	static int _Get_Total_Texture_Count();
	static int _Get_Total_Lightmap_Texture_Count();
	static int _Get_Total_Procedural_Texture_Count();

	virtual void Init()=0;

	// This utility function processes the texture reduction (used during rendering)
	void Invalidate();

	// Opaque texture-handle accessors. Native rendering uses the typed
	// acquisition/publication methods below; this slot is retained so
	// migrated callers can preserve access-time bookkeeping without exposing
	// a graphics API object through the product header.
	void *Peek_Texture_Handle() const;
	void Set_Texture_Handle(void *texture_handle);

	PoolType Get_Pool() const { return Pool; }

	bool Is_Missing_Texture();

	// Support for self managed textures
	bool Is_Dirty() { WWASSERT(Pool==POOL_DEFAULT); return Dirty; };
	void Set_Dirty() { WWASSERT(Pool==POOL_DEFAULT); Dirty=true; }
	void Clean() { Dirty=false; };

	void Set_HSV_Shift(const Vector3 &hsv_shift);
	const Vector3& Get_HSV_Shift() { return HSVShift; }

	bool Is_Compression_Allowed() const { return IsCompressionAllowed; }

	unsigned Get_Reduction() const;

	// Background texture loader will call this when texture has been loaded
	virtual void Apply_New_Surface(void *texture_handle, bool initialized,
		bool disable_auto_invalidation = false)=0;	// If the parameter is true, the texture will be flagged as initialised

	MipCountType MipLevelCount;

	// Inactivate textures that haven't been used in a while. Pass zero to use textures'
	// own inactive times (default). In urgent need to free up texture memory, try
	// calling with relatively small (just few seconds) time override to free up everything
	// but the currently used textures.
	static void Invalidate_Old_Unused_Textures(unsigned inactive_time_override);

	// Apply this texture's settings into the active renderer
	virtual void Apply(unsigned int stage)=0;

	// Apply a null texture's settings into the active renderer
	static void Apply_Null(unsigned int stage);

	virtual TextureClass* As_TextureClass() { return nullptr; }
	virtual CubeTextureClass* As_CubeTextureClass() { return nullptr; }
	virtual VolumeTextureClass* As_VolumeTextureClass() { return nullptr; }

#if defined(_WIN64)
	// Product-facing x64 texture publication. These methods expose only typed
	// generation-safe handles; the retained CPU view supports SurfaceClass
	// read/modify paths without retaining a native COM resource.
	void Set_Native_Texture_LOD(int lod);
	void Set_Default_Native_Texture_LOD(int lod);
	unsigned int Get_Effective_Native_Texture_LOD() const;
	bool Apply_Native_Texture(const rts::render::TextureDescriptor &descriptor,
		const rts::render::TextureSubresourceData *subresources,
		unsigned int subresource_count, WW3DFormat source_format,
		bool initialized, bool disable_auto_invalidation = false,
		bool missing_texture = false);
	bool Apply_Native_Missing_Texture();
	bool Acquire_Native_Texture(rts::render::NativeW3DTextureHandle *handle,
		rts::render::NativeW3DGpuContentLease *gpu_lease = 0) const;
	bool Acquire_Native_Texture_Pinned(rts::render::NativeGameRenderOwnerScope &scope,
		rts::render::NativeW3DTextureHandle *handle) const;
	bool Acquire_Native_Surface(unsigned int mip_level,
		unsigned int array_slice, bool for_output,
		rts::render::NativeW3DSurfaceHandle *surface,
		rts::render::NativeW3DGpuContentLease *gpu_lease = 0) const;
	bool Publish_Native_Output(rts::render::NativeW3DSurfaceHandle surface,
		rts::render::NativeW3DGpuContentLease *gpu_lease = 0) const;
	bool Copy_Native_Active_Color_Target();
	bool Publish_Native_BGRA8(const void *data, size_t row_pitch,
		size_t slice_pitch);
	bool Generate_Native_Mip_Levels();
	bool Refresh_Native_CPU_Content() const;
	// Use only with a fresh, validated CPU image. Does not pump completions.
	bool Has_Stable_Native_CPU_Content() const;
	bool Get_Native_Subresource_Data(unsigned int mip_level,
		unsigned int array_slice, const unsigned char **data,
		size_t *row_pitch, size_t *slice_pitch) const;
	bool Get_Native_Subresource_Content_Stamp(unsigned int mip_level,
		unsigned int array_slice,
		rts::render::NativeW3DTextureContentStamp *stamp) const;
	bool Update_Native_Subresource_Data(unsigned int mip_level,
		unsigned int array_slice, const unsigned char *data,
		size_t row_pitch, size_t slice_pitch);
	size_t Get_Native_Texture_Byte_Count() const;
private:
	bool Acquire_Native_Texture_Under_Pin(rts::render::NativeW3DTextureHandle *handle,
		rts::render::NativeW3DGpuContentLease *gpu_lease) const;
#endif

protected:

	void Load_Locked_Surface();
	// Release the opaque compatibility handle in one place. Native resource
	// ownership is handled by Release_Native_Texture().
	void Release_Texture_Handle();
#if defined(_WIN64)
	void Release_Native_Texture();
#endif
	void Poke_Texture_Handle(void *texture_handle) { TextureHandle = texture_handle; }

	bool Initialized;

	// For debug purposes the texture sets this true if it is a lightmap texture
	bool IsLightmap;
	bool IsCompressionAllowed;
	bool IsProcedural;
	bool IsReducible;
#if defined(_WIN64)
	unsigned int RequestedNativeTextureLOD;
	bool HasExplicitNativeTextureLOD;
#endif


	unsigned InactivationTime;	// In milliseconds
	unsigned ExtendedInactivationTime;	// This is set by the engine, if needed
	unsigned LastInactivationSyncTime;
	mutable unsigned LastAccessed;

	// If this is non-zero, the texture will have a hue shift done at the next init (this
	// value should only be changed by Set_HSV_Shift() function, which also invalidates the
	// texture).
	Vector3 HSVShift;

	int Width;
	int Height;

private:

	// Opaque compatibility texture handle. Native paths use NativeTexture.
	void *TextureHandle;
#if defined(_WIN64)
	NativeTextureStorage *NativeTexture;
#endif

	// Name
	StringClass Name;
	StringClass	FullPath;

	// Unique id
	unsigned texture_id;

	// Support for self-managed textures

	PoolType Pool;
	bool Dirty;

	friend class TextureLoadTaskClass;
	friend class CubeTextureLoadTaskClass;
	friend class VolumeTextureLoadTaskClass;
	TextureLoadTaskClass* TextureLoadTask;
	TextureLoadTaskClass* ThumbnailLoadTask;

};


/*************************************************************************
**                             TextureClass
**
** This is our regular texture class. For legacy reasons it contains some
** information beyond the native texture itself, such as texture addressing
** modes.
**
*************************************************************************/
class TextureClass : public TextureBaseClass
{
	W3DMPO_CODE(TextureClass)

public:

	// Create texture with desired height, width and format.
	TextureClass
	(
		unsigned width,
		unsigned height,
		WW3DFormat format,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED,
		bool rendertarget=false,
		bool allow_reduction=true
#if defined(_WIN64)
		, bool initialize_native_resource=true
#endif
	);

#if defined(_WIN64)
	// Build a texture directly from a validated native upload. This avoids
	// allocating an empty resource that is immediately retired by the first
	// prepared publication.
	static TextureClass *Create_Native_From_Prepared(
		const rts::render::TextureDescriptor &descriptor,
		const rts::render::TextureSubresourceData *subresources,
		unsigned int subresource_count, WW3DFormat source_format);
#endif

	// Create texture from a file. If format is specified the texture is converted to that format.
	// Note that the format must be supported by the current device and that a texture can't exist
	// in the system with the same name in multiple formats.
	TextureClass
	(
		const char *name,
		const char *full_path=nullptr,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		WW3DFormat texture_format=WW3D_FORMAT_UNKNOWN,
		bool allow_compression=true,
		bool allow_reduction=true
	);

	// Create texture from a surface.
	TextureClass
	(
		SurfaceClass *surface,
		MipCountType mip_level_count=MIP_LEVELS_ALL
	);

	TextureClass(void *texture_handle);

	// default constructors for derived classes (cube & vol)
	TextureClass
	(
		unsigned width,
		unsigned height,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED,
		bool rendertarget=false,
		WW3DFormat format=WW3D_FORMAT_UNKNOWN,
		bool allow_reduction=true
	)
	: TextureBaseClass(width,height,mip_level_count,pool,rendertarget,allow_reduction), TextureFormat(format), Filter(mip_level_count) { }

	virtual TexAssetType Get_Asset_Type() const override { return TEX_REGULAR; }

	virtual void Init() override;

	// Background texture loader will call this when texture has been loaded
	virtual void Apply_New_Surface(void *texture_handle, bool initialized,
		bool disable_auto_invalidation = false) override;	// If the parameter is true, the texture will be flagged as initialised

	// Get the surface of one of the mipmap levels (defaults to highest-resolution one)
	SurfaceClass *Get_Surface_Level(unsigned int level = 0);
	void *Get_Surface_Handle_Level(unsigned int level = 0);
	void Get_Level_Description( SurfaceClass::SurfaceDescription & desc, unsigned int level = 0 );

	TextureFilterClass& Get_Filter() { return Filter; }
#if defined(_WIN64)
	// A hint affects one Apply only, including when Apply reenters the
	// renderer. Handle acquisition and stage publication are never cached.
	class ScopedBillboardHint
	{
	public:
		explicit ScopedBillboardHint(const TextureClass *texture) : previous(repeatedBillboardTexture)
		{
			repeatedBillboardTexture = texture;
		}
		~ScopedBillboardHint() { repeatedBillboardTexture = previous; }
		ScopedBillboardHint(const ScopedBillboardHint &) = delete;
		ScopedBillboardHint &operator=(const ScopedBillboardHint &) = delete;
	private:
		const TextureClass *previous;
	};
private:
	static inline thread_local const TextureClass *repeatedBillboardTexture = nullptr;
public:
	void Bind_Repeated_Billboard();
	void Bind_Repeated_Billboard(rts::render::NativeGameRenderOwnerScope &scope,
		const rts::render::ThreadedRenderOwnerView **next = nullptr);
#endif

	WW3DFormat Get_Texture_Format() const { return TextureFormat; }

	virtual void Apply(unsigned int stage) override;

	virtual unsigned Get_Texture_Memory_Usage() const override;

	virtual TextureClass* As_TextureClass() override { return this; }

protected:

	WW3DFormat				TextureFormat;

	// legacy
	TextureFilterClass	Filter;
};

class ZTextureClass : public TextureBaseClass
{
public:
	// Create a z texture with desired height, width and format
	ZTextureClass
	(
		unsigned width,
		unsigned height,
		WW3DZFormat zformat,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED
	);

	WW3DZFormat Get_Texture_Format() const { return DepthStencilTextureFormat; }

	virtual TexAssetType Get_Asset_Type() const override { return TEX_REGULAR; }

	virtual void Init() override {}

	// Background texture loader will call this when texture has been loaded
	virtual void Apply_New_Surface(void *texture_handle, bool initialized,
		bool disable_auto_invalidation = false) override;	// If the parameter is true, the texture will be flagged as initialised

	virtual void Apply(unsigned int stage) override;

	void *Get_Surface_Handle_Level(unsigned int level = 0);
	virtual unsigned Get_Texture_Memory_Usage() const override;

private:

	WW3DZFormat DepthStencilTextureFormat;
};

class CubeTextureClass : public TextureClass
{
public:
	// Create texture with desired height, width and format.
	CubeTextureClass
	(
		unsigned width,
		unsigned height,
		WW3DFormat format,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED,
		bool rendertarget=false,
		bool allow_reduction=true
	);

	// Create texture from a file. If format is specified the texture is converted to that format.
	// Note that the format must be supported by the current device and that a texture can't exist
	// in the system with the same name in multiple formats.
	CubeTextureClass
	(
		const char *name,
		const char *full_path=nullptr,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		WW3DFormat texture_format=WW3D_FORMAT_UNKNOWN,
		bool allow_compression=true,
		bool allow_reduction=true
	);

	// Create texture from a surface.
	CubeTextureClass
	(
		SurfaceClass *surface,
		MipCountType mip_level_count=MIP_LEVELS_ALL
	);

	CubeTextureClass(void *texture_handle);

	virtual void Apply_New_Surface(void *texture_handle, bool initialized,
		bool disable_auto_invalidation = false) override;	// If the parameter is true, the texture will be flagged as initialised

	virtual TexAssetType Get_Asset_Type() const override { return TEX_CUBEMAP; }

	virtual CubeTextureClass* As_CubeTextureClass() override { return this; }

};

class VolumeTextureClass : public TextureClass
{
public:
	// Create texture with desired height, width and format.
	VolumeTextureClass
	(
		unsigned width,
		unsigned height,
		unsigned depth,
		WW3DFormat format,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		PoolType pool=POOL_MANAGED,
		bool rendertarget=false,
		bool allow_reduction=true
	);

	// Create texture from a file. If format is specified the texture is converted to that format.
	// Note that the format must be supported by the current device and that a texture can't exist
	// in the system with the same name in multiple formats.
	VolumeTextureClass
	(
		const char *name,
		const char *full_path=nullptr,
		MipCountType mip_level_count=MIP_LEVELS_ALL,
		WW3DFormat texture_format=WW3D_FORMAT_UNKNOWN,
		bool allow_compression=true,
		bool allow_reduction=true
	);

	// Create texture from a surface.
	VolumeTextureClass
	(
		SurfaceClass *surface,
		MipCountType mip_level_count=MIP_LEVELS_ALL
	);

	VolumeTextureClass(void *texture_handle);

	virtual void Apply_New_Surface(void *texture_handle, bool initialized,
		bool disable_auto_invalidation = false) override;	// If the parameter is true, the texture will be flagged as initialised

	virtual TexAssetType Get_Asset_Type() const override { return TEX_VOLUME; }

	virtual VolumeTextureClass* As_VolumeTextureClass() override { return this; }

protected:

	int Depth;
};

// Utility functions for loading and saving texture descriptions from/to W3D files
TextureClass *Load_Texture(ChunkLoadClass & cload);
void Save_Texture(TextureClass * texture, ChunkSaveClass & csave);
