# libFuzzer targets for what GMX reads from what it's handed: maps, the textures, materials, models and detail.vbsp in
# them, the handshake's packets, positions a server sends, the updater's files and releases, and the files gmxc's
# ground generators read. Each takes a corpus folder: fuzz_gmxmap.exe corpus -max_len=1000000
# fuzz_positions fuzzes against the GMX map GMX_FUZZ_MAP names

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

add_library(gmx_fuzz_ground STATIC
	${GMX_SOURCE}/gmx/world/boxes.cpp
	${GMX_SOURCE}/gmx/world/features.cpp
	${GMX_SOURCE}/gmx/world/flat_ground.cpp
	${GMX_SOURCE}/gmx/world/generator_registry.cpp
	${GMX_SOURCE}/gmx/world/grid_ground.cpp
	${GMX_SOURCE}/gmx/world/heightmap_ground.cpp
	${GMX_SOURCE}/gmx/world/noise_ground.cpp
	${GMX_SOURCE}/gmx/world/triangle_mesh.cpp
)
target_link_libraries(gmx_fuzz_ground PUBLIC gmx_fuzz_readers)
gmx_configure_target(gmx_fuzz_ground)

function(gmx_fuzz_target name source)
	add_executable(${name} ${source})
	target_link_libraries(${name} PRIVATE gmx_fuzz_readers ${ARGN})
	target_compile_options(${name} PRIVATE /fsanitize=fuzzer)
	gmx_configure_target(${name})
endfunction()

gmx_fuzz_target(fuzz_gmxmap gmxmap_fuzz.cpp)
gmx_fuzz_target(fuzz_gmxbsp gmxbsp_fuzz.cpp)
gmx_fuzz_target(fuzz_pakfile pakfile_fuzz.cpp)
gmx_fuzz_target(fuzz_vtf vtf_fuzz.cpp)
gmx_fuzz_target(fuzz_vmt vmt_fuzz.cpp)
gmx_fuzz_target(fuzz_studio_model studio_model_fuzz.cpp)
gmx_fuzz_target(fuzz_keyvalue_tree keyvalue_tree_fuzz.cpp)
gmx_fuzz_target(fuzz_handshake handshake_fuzz.cpp)
gmx_fuzz_target(fuzz_positions positions_fuzz.cpp)
gmx_fuzz_target(fuzz_update update_fuzz.cpp gmx_update)
gmx_fuzz_target(fuzz_ground ground_fuzz.cpp gmx_fuzz_ground)

add_custom_target(gmx_fuzz DEPENDS fuzz_gmxmap fuzz_gmxbsp fuzz_pakfile fuzz_vtf fuzz_vmt fuzz_studio_model fuzz_keyvalue_tree
	fuzz_handshake fuzz_positions fuzz_update fuzz_ground)
