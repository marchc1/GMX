# libFuzzer targets for what GMX reads from files it's handed: maps, and the textures, materials and models in them.
# Each takes a corpus folder: fuzz_gmxmap.exe corpus -max_len=1000000

set(GMX_SOURCE ${PROJECT_SOURCE_DIR}/src)
add_library(gmx_fuzz_readers STATIC
	${GMX_SOURCE}/gmx/level/level.cpp
	${GMX_SOURCE}/gmx/level/level_trace.cpp
	${GMX_SOURCE}/gmx/partition/spatial_grid.cpp
	${GMX_SOURCE}/gmx/world/keyvalue_text.cpp
	${GMX_SOURCE}/gmx/world/pakfile.cpp
	${GMX_SOURCE}/gmx/world/studio_model.cpp
	${GMX_SOURCE}/gmx/world/vmt.cpp
	${GMX_SOURCE}/gmx/world/vtf.cpp
)
target_include_directories(gmx_fuzz_readers PUBLIC ${GMX_SOURCE})
target_link_libraries(gmx_fuzz_readers PUBLIC gmx_bsp)
gmx_configure_target(gmx_fuzz_readers)

function(gmx_fuzz_target name)
	add_executable(${name} ${ARGN})
	target_link_libraries(${name} PRIVATE gmx_fuzz_readers)
	target_compile_options(${name} PRIVATE /fsanitize=fuzzer)
	gmx_configure_target(${name})
endfunction()

gmx_fuzz_target(fuzz_gmxmap gmxmap_fuzz.cpp)
gmx_fuzz_target(fuzz_gmxbsp gmxbsp_fuzz.cpp)
gmx_fuzz_target(fuzz_pakfile pakfile_fuzz.cpp)
gmx_fuzz_target(fuzz_vtf vtf_fuzz.cpp)
gmx_fuzz_target(fuzz_vmt vmt_fuzz.cpp)
gmx_fuzz_target(fuzz_studio_model studio_model_fuzz.cpp)

add_custom_target(gmx_fuzz DEPENDS fuzz_gmxmap fuzz_gmxbsp fuzz_pakfile fuzz_vtf fuzz_vmt fuzz_studio_model)
