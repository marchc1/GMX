# The ray tracer is float SIMD code and only vrad uses it
add_library(mb_raytrace STATIC raytrace/raytrace.cpp raytrace/trace2.cpp raytrace/trace3.cpp)
mb_sdk2013(mb_raytrace)
target_include_directories(mb_raytrace PRIVATE ${MB}/common)

add_library(vrad_dll SHARED
	disp_vrad.cpp frame_bsp.cpp frames.cpp gmod_float.cpp gmx_light.cpp imagepacker.cpp trace_world.cpp incremental.cpp leaf_ambient_lighting.cpp lightmap.cpp macro_texture.cpp
	radial.cpp samplehash.cpp trace.cpp vismat.cpp vrad.cpp vrad_dispcoll.cpp vraddetailprops.cpp
	vraddisps.cpp vraddll.cpp vradstaticprops.cpp
	${MB_COMMON_SOURCES}
	${MB}/common/gmxmaplib.cpp
	${MB}/common/map_shared.cpp
	${MB}/common/physdll.cpp
	${MB}/common/polylib.cpp
	${MB}/common/utilmatlib.cpp
	${MB}/common/public/bsptreedata.cpp
	${MB}/common/public/builddisp.cpp
	${MB}/common/public/chunkfile.cpp
	${MB}/common/public/disp_common.cpp
	${MB}/common/public/disp_powerinfo.cpp
	${MB}/common/public/dispcoll_common.cpp
	${MB}/common/public/map_utils.cpp
	${MB}/common/public/ScratchPadUtils.cpp
)
mb_tool(vrad_dll)
target_compile_definitions(vrad_dll PRIVATE VRAD DLLNAME=vrad_dll _USRDLL)
target_link_libraries(vrad_dll PRIVATE mb_raytrace mb_vtf mb_bitmap)
