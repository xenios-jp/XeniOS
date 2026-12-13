// The rgb10f-to-rgba16 four-sample average of a 1x render target's pixels
// direct resolve, also refreshing the destination's texture-cache image (see
// resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct.cs.slang).
// XE_MSL_ONLY
#define XE_RESOLVE_DIRECT_REFRESH 1
#include "resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct.cs.slang"
