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
target_link_libraries(vrad_dll PRIVATE mb_raytrace mb_vtf mb_bitmap mb_zstd)

# GMX lighting on the GPU, with the Vulkan SDK's headers and dxc. Without them vrad lights on the CPU only
set(GMX_VULKAN_SDK "" CACHE PATH "The Vulkan SDK, for lighting GMX maps on the GPU. Empty for VULKAN_SDK")
if(NOT GMX_VULKAN_SDK)
	set(GMX_VULKAN_SDK "$ENV{VULKAN_SDK}")
endif()
if(GMX_VULKAN_SDK)
	find_path(GMX_VULKAN_INCLUDE vulkan/vulkan.h PATHS ${GMX_VULKAN_SDK}/Include NO_DEFAULT_PATH)
	find_program(GMX_DXC dxc PATHS ${GMX_VULKAN_SDK}/Bin NO_DEFAULT_PATH)
endif()
if(GMX_VULKAN_INCLUDE AND GMX_DXC)
	set(spirv_headers)
	foreach(shader gather direct ambient)
		string(SUBSTRING ${shader} 0 1 first)
		string(SUBSTRING ${shader} 1 -1 rest)
		string(TOUPPER ${first} first)
		set(spirv ${CMAKE_CURRENT_BINARY_DIR}/gpu/${shader}.spv)
		set(spirv_header ${CMAKE_CURRENT_BINARY_DIR}/gpu/${shader}_spv.h)
		add_custom_command(
			OUTPUT ${spirv_header}
			COMMAND ${GMX_DXC} -spirv -T cs_6_0 -E main -O3 -Fo ${spirv} ${CMAKE_CURRENT_SOURCE_DIR}/gpu/${shader}.hlsl
			COMMAND ${CMAKE_COMMAND} -DINPUT=${spirv} -DOUTPUT=${spirv_header} -DNAME=${first}${rest}Spv -P ${CMAKE_CURRENT_SOURCE_DIR}/gpu/embed_spirv.cmake
			DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/gpu/${shader}.hlsl ${CMAKE_CURRENT_SOURCE_DIR}/gpu/trace.hlsli ${CMAKE_CURRENT_SOURCE_DIR}/gpu/landing.hlsli ${CMAKE_CURRENT_SOURCE_DIR}/gpu/embed_spirv.cmake
			VERBATIM
		)
		list(APPEND spirv_headers ${spirv_header})
	endforeach()
	add_library(vrad_gpu STATIC gpu/gmx_gpu.cpp ${spirv_headers})
	mb_configure(vrad_gpu)
	target_include_directories(vrad_gpu PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/gpu ${GMX_VULKAN_INCLUDE})
	target_link_libraries(vrad_dll PRIVATE vrad_gpu)
	target_compile_definitions(vrad_dll PRIVATE GMX_VRAD_GPU)
else()
	message(STATUS "No Vulkan SDK: vrad lights GMX maps on the CPU only")
endif()
