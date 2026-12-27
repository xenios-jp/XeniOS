# The shaders of this directory that are only defines in front of a shared
# source. See xe_shader_variant in cmake/XeniaHelpers.cmake.

# Tessellation.
foreach(control_points 1 3)
  foreach(mode continuous discrete)
    xe_shader_variant(${mode}_triangle_${control_points}cp.hs NO_MSL
      DEFINE "XE_TESSELLATION_CONTROL_POINT_COUNT ${control_points}"
      SOURCE ${mode}_triangle.hlsli)
  endforeach()
endforeach()
foreach(control_points 1 4)
  foreach(mode continuous discrete)
    xe_shader_variant(${mode}_quad_${control_points}cp.hs NO_MSL
      DEFINE "XE_TESSELLATION_CONTROL_POINT_COUNT ${control_points}"
      SOURCE ${mode}_quad.hlsli)
  endforeach()
endforeach()

# Presentation.
foreach(gamma pwl table)
  xe_shader_variant(apply_gamma_${gamma}.cs SOURCE apply_gamma_${gamma}.xesli)
  xe_shader_variant(apply_gamma_${gamma}_fxaa_luma.cs
    DEFINE XE_APPLY_GAMMA_FXAA_LUMA
    SOURCE apply_gamma_${gamma}.xesli)
endforeach()
xe_shader_variant(fxaa.cs
  DEFINE "FXAA_QUALITY__PRESET 12" "FXAA_QUALITY__SUBPIX 0.75f"
         "FXAA_QUALITY__EDGE_THRESHOLD 0.166f"
         "FXAA_QUALITY__EDGE_THRESHOLD_MIN 0.0833f"
  SOURCE fxaa.hlsli)
xe_shader_variant(fxaa_extreme.cs
  DEFINE "FXAA_QUALITY__PRESET 39" "FXAA_QUALITY__SUBPIX 1.0f"
         "FXAA_QUALITY__EDGE_THRESHOLD 0.063f"
         "FXAA_QUALITY__EDGE_THRESHOLD_MIN 0.0312f"
  SOURCE fxaa.hlsli)

# Resolves from the EDRAM buffer.
xe_shader_variant(resolve_dxt3aas1111.cs NO_MSL SOURCE resolve_dxt3aas1111.xesli)
foreach(copy fast_32bpp_1x2xmsaa fast_32bpp_4xmsaa fast_64bpp_1x2xmsaa
             fast_64bpp_4xmsaa full_8bpp full_16bpp full_32bpp full_64bpp
             full_128bpp)
  xe_shader_variant(resolve_${copy}.cs NO_MSL SOURCE resolve_${copy}.xesli)
  xe_shader_variant(resolve_${copy}_scaled.cs NO_MSL
    DEFINE XE_RESOLVE_RESOLUTION_SCALED
    SOURCE resolve_${copy}.xesli)
endforeach()
foreach(bpp 32 64)
  xe_shader_variant(resolve_clear_${bpp}bpp.cs NO_MSL
    SOURCE resolve_clear_${bpp}bpp.xesli)
  xe_shader_variant(resolve_clear_${bpp}bpp_scaled.cs NO_MSL
    DEFINE XE_RESOLVE_RESOLUTION_SCALED
    SOURCE resolve_clear_${bpp}bpp.xesli)
endforeach()

# Resolves from render targets. "bits" copies without a conversion, "refresh"
# also writes the texture cache's image of the destination.
foreach(copy 8bpp 16bpp 32bpp 64bpp 128bpp bits_32bpp bits_64bpp)
  string(REGEX MATCH "[0-9]+" bpp ${copy})
  set(defines "XE_RESOLVE_FROM_RT_BPP ${bpp}")
  if(copy MATCHES bits)
    list(APPEND defines "XE_RESOLVE_FROM_RT_BITS 1")
  endif()
  xe_shader_variant(resolve_from_rt_${copy}.cs MSL_ONLY
    DEFINE ${defines} SOURCE resolve_from_rt_copy.slang)
  if(NOT bpp EQUAL 128)
    xe_shader_variant(resolve_from_rt_${copy}_refresh.cs MSL_ONLY
      DEFINE ${defines} "XE_RESOLVE_FROM_RT_REFRESH 1"
      SOURCE resolve_from_rt_copy.slang)
  endif()
endforeach()
xe_shader_variant(resolve_from_rt_edram.cs MSL_ONLY
  SOURCE resolve_from_rt_edram.slang)

# Texture loads that copy blocks as they are.
foreach(bpb 8 16 32 64 128)
  set(copy)
  if(bpb MATCHES "^(16|32|64)$")
    set(copy "XE_TEXTURE_LOAD_${bpb}BPB_TRANSFORM(blocks) (blocks)")
  endif()
  xe_shader_variant(texture_load_${bpb}bpb.cs
    DEFINE ${copy} SOURCE texture_load_${bpb}bpb.xesli)
  xe_shader_variant(texture_load_${bpb}bpb_scaled.cs NO_MSL
    DEFINE XE_TEXTURE_LOAD_RESOLUTION_SCALED ${copy}
    SOURCE texture_load_${bpb}bpb.xesli)
  if(NOT bpb EQUAL 128)
    xe_shader_variant(texture_load_${bpb}bpb.vs
      DEFINE XE_TEXTURE_LOAD_VERTEX ${copy}
      SOURCE texture_load_${bpb}bpb.xesli)
  endif()
endforeach()
# Straight into a tiled base image, through an integer view that keeps each bit
# pattern.
xe_shader_variant(texture_load_rgb10_direct.cs MSL_ONLY
  DEFINE "XE_TEXTURE_LOAD_IMAGE_TYPE uint"
         "XE_TEXTURE_LOAD_IMAGE_FORMAT \"r32ui\""
         "XE_TEXTURE_LOAD_32BPB_TRANSFORM(blocks) (blocks)"
  SOURCE texture_load_32bpb.xesli)
xe_shader_variant(texture_load_f16_direct.cs MSL_ONLY
  DEFINE "XE_TEXTURE_LOAD_IMAGE_TYPE uint2"
         "XE_TEXTURE_LOAD_IMAGE_FORMAT \"rg32ui\""
         "XE_TEXTURE_LOAD_64BPB_TRANSFORM(blocks) (blocks)"
  SOURCE texture_load_64bpb.xesli)

# Texture loads that convert. Columns: whether it exists scaled too, NO_MSL if
# Metal doesn't use it, name, shared source, define it takes the conversion from,
# conversion in pixel_formats.xesli.
foreach(row
    "no NO_MSL bgrg8_rgb8 32bpb_64bpb 32BPB_TO_64BPB XeBGRG8ToRGB8WithRGBBSwizzle"
    "no NO_MSL bgrg8_rgbg8 32bpb 32BPB_TRANSFORM XeBGRG8ToRGBG8"
    "no NO_MSL gbgr8_grgb8 32bpb 32BPB_TRANSFORM XeGBGR8ToGRGB8"
    "no NO_MSL gbgr8_rgb8 32bpb_64bpb 32BPB_TO_64BPB XeGBGR8ToRGB8WithRGBBSwizzle"
    "no dxt3aas1111_argb4 dxt3aas1111 DXT3A_AS_1_1_1_1_TO_16BPP XeDXT3AAs1111TwoBlocksRowToARGB4"
    "no NO_MSL dxt3aas1111_bgra4 dxt3aas1111 DXT3A_AS_1_1_1_1_TO_16BPP XeDXT3AAs1111TwoBlocksRowToBGRA4"
    "yes r10g11b11_rgba16 32bpb_64bpb 32BPB_TO_64BPB XeR10G11B11UNormToRGBA16"
    "yes r10g11b11_rgba16_snorm 32bpb_64bpb 32BPB_TO_64BPB XeR10G11B11SNormToRGBA16"
    "yes r11g11b10_rgba16 32bpb_64bpb 32BPB_TO_64BPB XeR11G11B10UNormToRGBA16"
    "yes r11g11b10_rgba16_snorm 32bpb_64bpb 32BPB_TO_64BPB XeR11G11B10SNormToRGBA16"
    "yes NO_MSL r16_snorm_float 16bpb 16BPB_TRANSFORM XeRG16SNormToRG16Float"
    "yes NO_MSL r16_unorm_float 16bpb 16BPB_TRANSFORM XeRG16UNormToRG16Float"
    "yes r4g4b4a4_a4r4g4b4 16bpb 16BPB_TRANSFORM XeR4G4B4A4ToA4R4G4B4"
    "yes NO_MSL r4g4b4a4_b4g4r4a4 16bpb 16BPB_TRANSFORM XeR4G4B4A4ToB4G4R4A4"
    "yes r5g5b5a1_b5g5r5a1 16bpb 16BPB_TRANSFORM XeR5G5B5A1ToB5G5R5A1"
    "yes r5g5b6_b5g6r5_swizzle_rbga 16bpb 16BPB_TRANSFORM XeR5G5B6ToB5G6R5WithRBGASwizzle"
    "yes r5g6b5_b5g6r5 16bpb 16BPB_TRANSFORM XeR5G6B5ToB5G6R5"
    "yes NO_MSL rg16_snorm_float 32bpb 32BPB_TRANSFORM XeRG16SNormToRG16Float"
    "yes NO_MSL rg16_unorm_float 32bpb 32BPB_TRANSFORM XeRG16UNormToRG16Float"
    "yes NO_MSL rgba16_snorm_float 64bpb 64BPB_TRANSFORM XeRG16SNormToRG16Float"
    "yes NO_MSL rgba16_unorm_float 64bpb 64BPB_TRANSFORM XeRG16UNormToRG16Float"
    "yes depth_float 32bpb 32BPB_TRANSFORM(blocks) (XeFloat20e4To32((blocks) >> 8u))"
    "yes depth_unorm 32bpb 32BPB_TRANSFORM(blocks) (float_bits_to_uint_xe(XeUNorm24To32((blocks) >> 8u)))")
  separate_arguments(row)
  list(POP_FRONT row scaled)
  set(no_msl)
  if(row MATCHES "^NO_MSL")
    list(POP_FRONT row no_msl)
  endif()
  list(POP_FRONT row name source define)
  list(JOIN row " " conversion)
  set(sources pixel_formats.xesli texture_load_${source}.xesli)
  xe_shader_variant(texture_load_${name}.cs ${no_msl}
    DEFINE "XE_TEXTURE_LOAD_${define} ${conversion}" SOURCE ${sources})
  if(scaled)
    xe_shader_variant(texture_load_${name}_scaled.cs NO_MSL
      DEFINE XE_TEXTURE_LOAD_RESOLUTION_SCALED
             "XE_TEXTURE_LOAD_${define} ${conversion}"
      SOURCE ${sources})
  endif()
endforeach()
