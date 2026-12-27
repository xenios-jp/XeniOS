# The shaders of this directory that are only defines in front of a shared
# source. See xe_shader_variant in cmake/XeniaHelpers.cmake.

foreach(output bilinear ffx_cas_resample ffx_cas_sharpen ffx_fsr_rcas)
  set(targets NO_MSL)
  if(output STREQUAL "bilinear")
    set(targets)
  endif()
  xe_shader_variant(guest_output_${output}.ps ${targets}
    SOURCE guest_output_${output}.xesli)
  xe_shader_variant(guest_output_${output}_dither.ps ${targets}
    DEFINE "XE_GUEST_OUTPUT_DITHER 1"
    SOURCE guest_output_${output}.xesli)
endforeach()
