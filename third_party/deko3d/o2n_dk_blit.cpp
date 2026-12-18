// Ounce2NX: deko3d 0.5.0's 2D engine blits with a block-linear image's true
// width. ImageInfo::fromImageView rounds that width up to the image's tile
// (16 texels for RGBA8), and Blit2DEngine hands it to the engine as the
// surface width, where the bilinear filter clamps: a filtered scaled blit
// from an image whose width is not a multiple of its tile mixed the padding
// past its right edge into the last column. The width rounds to the same
// tiles in the engine, so the layout does not change. Linked with
// -Wl,--wrap on the function's symbol (app/Makefile); dk_image.o calls it.
#include "dk_image.h"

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

// BC5 and RGBA32_UINT both store 16 bytes per block. For a single 2D mip,
// retain the image address, tile geometry, and pitch in blocks and expose
// one integer pixel per BC5 block to the render and copy engines.
extern "C" bool o2n_dk_bc5_block_view(DkImage* dst, const DkImage* src)
{
	const auto& in = *reinterpret_cast<const Image*>(src);
	if (in.m_format != DkImageFormat_RG_BC5_Unorm || in.m_type != DkImageType_2D ||
	    in.m_hasLayers || in.m_numSamplesLog2 || in.m_mipLevels != 1 ||
	    in.m_blockW != 4 || in.m_blockH != 4 || in.m_bytesPerBlock != 16 ||
	    in.m_stride || in.m_tileW || in.m_tileD || in.m_memKind != 0xfe)
		return false;
	auto& out = *reinterpret_cast<Image*>(dst);
	out = in;
	out.m_format = DkImageFormat_RGBA32_Uint;
	out.m_dimensions[0] = (in.m_dimensions[0] + 3) / 4;
	out.m_dimensions[1] = (in.m_dimensions[1] + 3) / 4;
	out.m_blockW = out.m_blockH = 1;
	out.m_flags |= DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
	return true;
}
