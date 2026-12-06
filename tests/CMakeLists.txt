include(FetchContent)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
	googletest
	URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
)
FetchContent_MakeAvailable(googletest)

# Kept apart so SDK headers and their macros never meet GMX or gtest code
add_library(sdk_reference STATIC math/sdk_reference.cpp)
target_link_libraries(sdk_reference PUBLIC sdk_mathlib)
target_include_directories(sdk_reference PRIVATE ${PROJECT_SOURCE_DIR}/src)

add_executable(gmx_tests
	detour_tests.cpp
	patch_registry_tests.cpp
	signature_tests.cpp
	level/level_bounce_tests.cpp
	level/level_light_tests.cpp
	level/level_trace_tests.cpp
	lua/addon_fixes_tests.cpp
	mapbuild/gmxbsp_layout_tests.cpp
	mapbuild/gmxmap_tests.cpp
	math/agreement_tests.cpp
	math/convention_tests.cpp
	math/precision_tests.cpp
	mirror/mirror_tests.cpp
	partition/spatial_grid_tests.cpp
	vphysics/broadphase_tests.cpp
	vphysics/constraint_frames_tests.cpp
	vphysics/fast_impact_tests.cpp
	world/brush_faces_tests.cpp
	world/chunk_table_tests.cpp
	world/far_cells_tests.cpp
	world/generator_tests.cpp
	world/lamps_tests.cpp
	world/bsp_insert_mesh_tests.cpp
	world/chunk_compiler_tests.cpp
	world/model_lighting_tests.cpp
	world/pakfile_tests.cpp
	world/ray_scene_tests.cpp
	world/prop_files_tests.cpp
	world/relight_tests.cpp
	shaders/combo_spec_tests.cpp
	shaders/index_header_tests.cpp
	shaders/shader_cache_tests.cpp
	shaders/shader_compiler_tests.cpp
	world/triangle_mesh_tests.cpp
	world/world_tests.cpp
)

if(WIN32)
	target_sources(gmx_tests PRIVATE
		gpu/ray_tracer_tests.cpp
		mirror/divergence_monitor_tests.cpp
		platform/windows/module_tests.cpp
		platform/windows/module_watcher_tests.cpp
		platform/windows/rtti_tests.cpp
		platform/windows/watchpoint_tests.cpp
		client/client_binary_tests.cpp
		client/sun_tiles_tests.cpp
		engine/bsp_insert_shell_tests.cpp
		engine/partition_binary_tests.cpp
		lua/userdata_binary_tests.cpp
		lua/vector_library_tests.cpp
		server/server_binary_tests.cpp
		vphysics/vphysics_binary_tests.cpp
	)
endif()

# Tests that read the game's binaries skip themselves when they aren't there
set(GMX_GAME_BIN_DIR "${GMX_DEDICATED_DIR}/bin/win64" CACHE PATH "Game bin folder the binary tests read")
target_compile_definitions(gmx_tests PRIVATE GMX_GAME_BIN_DIR="${GMX_GAME_BIN_DIR}")
set(GMX_CLIENT_GAME_BIN_DIR "${GMX_CLIENT_DIR}/garrysmod/bin/win64" CACHE PATH "Client game bin folder the binary tests read")
target_compile_definitions(gmx_tests PRIVATE GMX_CLIENT_GAME_BIN_DIR="${GMX_CLIENT_GAME_BIN_DIR}")

target_include_directories(gmx_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gmx_tests PRIVATE gmx gmx_bsp sdk_reference GTest::gtest_main)
target_compile_definitions(gmx_tests PRIVATE GMX_SDK_STDSHADERS_DIR="${GMX_SDK_STDSHADERS_DIR}")
gmx_configure_target(gmx_tests)

# Something for the module watcher to see get loaded
add_library(gmx_test_module SHARED fixtures/test_module.cpp)
add_dependencies(gmx_tests gmx_test_module)
target_compile_definitions(gmx_tests PRIVATE GMX_TEST_MODULE_PATH="$<TARGET_FILE:gmx_test_module>")

add_custom_command(TARGET gmx_tests POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GMX_EMBREE_RUNTIME} $<TARGET_FILE_DIR:gmx_tests>
	VERBATIM)

include(GoogleTest)
gtest_discover_tests(gmx_tests)
