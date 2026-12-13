// The fast copy (resolve_fast_64bpp_1x2xmsaa.xesli) of tiles render targets own, read
// from the render targets instead of the EDRAM buffer (resolve_from_rt.slang).
// XE_MSL_ONLY
#include "resolve_from_rt.slang"
// resolve_from_rt.slang has declared the destination.
#undef byte_buffer_align16_wo_declare_xe
#define byte_buffer_align16_wo_declare_xe(name, glsl_set, glsl_binding, hlsl_t, hlsl_t_space, msl_index)
#include "resolve_fast_64bpp_1x2xmsaa.xesli"
