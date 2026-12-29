// Ounce2NX: deko3d 0.5.0's 2D engine blits with a block-linear image's true
// width. ImageInfo::fromImageView rounds that width up to the image's tile
// (16 texels for RGBA8), and Blit2DEngine hands it to the engine as the
// surface width, where the bilinear filter clamps: a filtered scaled blit
// from an image whose width is not a multiple of its tile mixed the padding
// past its right edge into the last column. The width rounds to the same
// tiles in the engine, so the layout does not change. Linked with
// -Wl,--wrap on the function's symbol (app/Makefile); dk_image.o calls it.
#include "dk_image.h"
#include "cmdbuf_writer.h"

using namespace dk::detail;

#define O2N_BLIT2D _ZN2dk6detail12Blit2DEngineEPNS0_6CmdBufERKNS0_9ImageInfoES5_RKNS0_10BlitParamsEiijj
#define O2N_CAT(a, b) a##b
#define O2N_NAME(a, b) O2N_CAT(a, b)

extern "C" void O2N_NAME(__real_, O2N_BLIT2D)(DkCmdBuf obj, ImageInfo const& src,
                                               ImageInfo const& dst, BlitParams const& params,
                                               int32_t dudx, int32_t dvdy, uint32_t flags,
                                               uint32_t factor);

extern "C" void O2N_NAME(__wrap_, O2N_BLIT2D)(DkCmdBuf obj, ImageInfo const& src,
                                               ImageInfo const& dst, BlitParams const& params,
                                               int32_t dudx, int32_t dvdy, uint32_t flags,
                                               uint32_t factor)
{
	ImageInfo s = src, d = dst;
	if (!s.m_isLinear)
		s.m_horizontal = s.m_widthMs;
	if (!d.m_isLinear)
		d.m_horizontal = d.m_widthMs;
	O2N_NAME(__real_, O2N_BLIT2D)(obj, s, d, params, dudx, dvdy, flags, factor);
}

// BC4/RGBA16_UINT use 8 bytes per block, BC5/RGBA32_UINT use 16. For a 2D chain,
// retain the image address, tile geometry, and pitch in blocks and expose
// one integer pixel per compressed block to the render and copy engines.
extern "C" bool o2n_dk_bc_block_view(DkImage* dst, const DkImage* src, unsigned levels,
                                     unsigned width, unsigned height)
{
	const auto& in = *reinterpret_cast<const Image*>(src);
	const bool bc4 = in.m_format == DkImageFormat_R_BC4_Unorm;
	if ((!bc4 && in.m_format != DkImageFormat_RG_BC5_Unorm) || in.m_type != DkImageType_2D ||
	    in.m_hasLayers || in.m_numSamplesLog2 || in.m_mipLevels != levels ||
	    in.m_dimensions[0] != width || in.m_dimensions[1] != height ||
	    in.m_blockW != 4 || in.m_blockH != 4 || in.m_bytesPerBlock != (bc4 ? 8 : 16) ||
	    in.m_stride || in.m_tileW || in.m_tileD || in.m_memKind != 0xfe)
		return false;
	auto& out = *reinterpret_cast<Image*>(dst);
	out = in;
	out.m_format = bc4 ? DkImageFormat_RGBA16_Uint : DkImageFormat_RGBA32_Uint;
	out.m_dimensions[0] = (in.m_dimensions[0] + 3) / 4;
	out.m_dimensions[1] = (in.m_dimensions[1] + 3) / 4;
	out.m_blockW = out.m_blockH = 1;
	out.m_flags |= DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
	return true;
}

// Maxwell 3D SetShaderLocalMemory and SetShaderLocalMemorySize, as in
// deko3d 0.5.0 queue initialization. Compute retains its own work buffer.
extern "C" void o2n_dk_gfx_scratch(DkCmdBuf cb, DkGpuAddr addr, uint64_t bytes)
{
    CmdBufWriter<> writer{cb};
    writer.reserve(5);
    writer << maxwell::MakeIncreasingCmd(maxwell::Subchannel3D, 0x1e4,
                                          Iova(addr), Iova(bytes));
}
// Ounce2NX: an unscaled copy between two images with the 2D engine that moves
// each texel block's bytes as they are, as NVN's CopyTextureToTexture does.
// Both sides get the format that deko3d and NVN use for integer texels or
// compressed blocks of the same size, so nothing is converted. The rectangles
// count blocks of a compressed image and texels, not samples, of a
// multisampled one. flags: the mirrored axes (DkBlitFlag_Flip*). False, with
// nothing written, for a block size the 2D engine has no format for or two
// different ones, and for slices of 3D images.
extern "C" bool o2nCmdBufCopyImage2D(DkCmdBuf obj, DkImageView const* srcView,
                                     DkImageRect const* srcRect, DkImageView const* dstView,
                                     DkImageRect const* dstRect, uint32_t flags)
{
	ImageInfo src, dst;
	src.fromImageView(srcView, ImageInfo::TransferCopy);
	dst.fromImageView(dstView, ImageInfo::TransferCopy);
	if (src.m_bytesPerBlock != dst.m_bytesPerBlock || src.m_depth > 1 || dst.m_depth > 1)
		return false;
	switch (src.m_bytesPerBlock)
	{
		case 1:  src.m_format = maxwell::ColorSurfaceFormat_R8Unorm; break;
		case 2:  src.m_format = maxwell::ColorSurfaceFormat_RG8Unorm; break;
		case 4:  src.m_format = maxwell::ColorSurfaceFormat_BGRA8Unorm; break;
		case 8:  src.m_format = maxwell::ColorSurfaceFormat_RG32Float; break;
		case 16: src.m_format = maxwell::ColorSurfaceFormat_RGBA32Float; break;
		default: return false;
	}
	dst.m_format = src.m_format;

	const DkImage *si = srcView->pImage, *di = dstView->pImage;
	uint32_t width = dstRect->width * di->m_samplesX, height = dstRect->height * di->m_samplesY;
	uint32_t srcX = srcRect->x * si->m_samplesX, srcY = srcRect->y * si->m_samplesY;
	int32_t stepX = 1, stepY = 1;
	if (flags & DkBlitFlag_FlipX)
	{
		srcX += width;
		stepX = -1;
	}
	if (flags & DkBlitFlag_FlipY)
	{
		srcY += height;
		stepY = -1;
	}
	// The source starts at the centre of its first texel.
	BlitParams params;
	params.srcX = (srcX << SrcFractBits) + (uint32_t)(stepX * (1 << (SrcFractBits - 1)));
	params.srcY = (srcY << SrcFractBits) + (uint32_t)(stepY * (1 << (SrcFractBits - 1)));
	params.dstX = dstRect->x * di->m_samplesX;
	params.dstY = dstRect->y * di->m_samplesY;
	params.width = width;
	params.height = height;

	uint32_t n = dstRect->depth ? dstRect->depth : 1;
	int64_t srcStride = src.m_layerStride;
	src.m_iova += (DkGpuAddr)srcRect->z * src.m_layerStride;
	dst.m_iova += (DkGpuAddr)dstRect->z * dst.m_layerStride;
	if (flags & DkBlitFlag_FlipZ)
	{
		src.m_iova += (DkGpuAddr)(n - 1) * src.m_layerStride;
		srcStride = -srcStride;
	}
	uint32_t blitFlags = Blit2D_SetupEngine | Blit2D_OriginCorner;
	for (uint32_t i = 0; i < n; i ++)
	{
		Blit2DEngine(obj, src, dst, params, stepX * (1 << DiffFractBits), stepY * (1 << DiffFractBits), blitFlags, 0);
		src.m_iova += srcStride;
		dst.m_iova += dst.m_layerStride;
		blitFlags &= ~Blit2D_SetupEngine;
	}
	return true;
}
