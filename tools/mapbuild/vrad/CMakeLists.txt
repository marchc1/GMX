# The ray tracer is float SIMD code and only vrad uses it
add_library(mb_raytrace STATIC raytrace/raytrace.cpp raytrace/trace2.cpp raytrace/trace3.cpp)
mb_sdk2013(mb_raytrace)
target_include_directories(mb_raytrace PRIVATE ${MB}/common)

add_library(vrad_dll SHARED
	disp_vrad.cpp frame_bsp.cpp frames.cpp gmod_float.cpp gmx_stats.cpp imagepacker.cpp trace_world.cpp incremental.cpp leaf_ambient_lighting.cpp lightmap.cpp macro_texture.cpp
	radial.cpp samplehash.cpp trace.cpp vismat.cpp vrad.cpp vrad_dispcoll.cpp vraddetailprops.cpp
	vraddisps.cpp vraddll.cpp vradstaticprops.cpp
	${MB_COMMON_SOURCES}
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

# -embree: Intel Embree 4 as a second ray tracer. Intel's prebuilt Windows release: building Embree from source with
# MSVC takes the best part of an hour (its curve intersectors build whatever geometry is switched off)
option(GMX_MAPTOOLS_EMBREE "Build vrad's -embree ray tracer (Embree 4)" ON)
if(GMX_MAPTOOLS_EMBREE)
	include(FetchContent)
	FetchContent_Declare(
		embree_release
		URL https://github.com/RenderKit/embree/releases/download/v4.4.1/embree-4.4.1.x64.windows.zip
		URL_HASH SHA256=5aa1fa3161a720f9c610b06c652b80f421cb2b1fe8221fdf92b74157336fdf8f
	)
	FetchContent_MakeAvailable(embree_release)
	add_library(mb_embree SHARED IMPORTED)
	set_target_properties(mb_embree PROPERTIES
		IMPORTED_LOCATION ${embree_release_SOURCE_DIR}/bin/embree4.dll
		IMPORTED_IMPLIB ${embree_release_SOURCE_DIR}/lib/embree4.lib
		INTERFACE_INCLUDE_DIRECTORIES ${embree_release_SOURCE_DIR}/include
	)
	target_sources(vrad_dll PRIVATE trace_embree.cpp)
	target_compile_definitions(vrad_dll PRIVATE VRAD_EMBREE)
	target_link_libraries(vrad_dll PRIVATE mb_embree)
	# embree4.dll needs TBB beside it
	add_custom_command(TARGET vrad_dll POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
			${embree_release_SOURCE_DIR}/bin/embree4.dll
			${embree_release_SOURCE_DIR}/bin/tbb12.dll
			${embree_release_SOURCE_DIR}/bin/tbbmalloc.dll
			$<TARGET_FILE_DIR:vrad_dll>
		VERBATIM
	)
endif()
