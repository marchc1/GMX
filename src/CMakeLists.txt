if(GMX_RELEASE)
	set(GMX_RELEASE_NUMBER ${GMX_RELEASE})
	set(GMX_VERSION_TEXT ${GMX_RELEASE})
else()
	set(GMX_RELEASE_NUMBER 0)
	set(GMX_VERSION_TEXT dev)
endif()
configure_file(gmx/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/gmx/version.h @ONLY)

add_library(gmx STATIC
	gmx/activation.cpp
	gmx/boot.cpp
	gmx/engine/partition_binary.cpp
	gmx/engine/double_queries.cpp
	gmx/engine/handshake_patch.cpp
	gmx/engine/level_switch_patch.cpp
	gmx/engine/map_bounds.cpp
	gmx/engine/map_files_patch.cpp
	gmx/engine/origin_encoding_patch.cpp
	gmx/engine/partition_patch.cpp
	gmx/engine/pvs_patch.cpp
	gmx/engine/trace_patch.cpp
	gmx/fatal.cpp
	gmx/log.cpp
	gmx/level/level.cpp
	gmx/level/level_trace.cpp
	gmx/level/surface_patches.cpp
	gmx/lua/lua_api.cpp
	gmx/lua/anchored_functions.cpp
	gmx/lua/addon_fixes.cpp
	gmx/lua/chunk_loader.cpp
	gmx/lua/coordinate_enums_patch.cpp
	gmx/lua/gmx_table.cpp
	gmx/lua/lua_calls_patch.cpp
	gmx/lua/matrix_library.cpp
	gmx/lua/menu_status_patch.cpp
	gmx/lua/update_patch.cpp
	gmx/lua/net_vectors.cpp
	gmx/lua/networked_vectors_patch.cpp
	gmx/lua/precision_tracer.cpp
	gmx/lua/userdata.cpp
	gmx/lua/userdata_patch.cpp
	gmx/lua/vector_library.cpp
	gmx/hooking/detour.cpp
	gmx/math/transform.cpp
	gmx/memory/signature.cpp
	gmx/mirror/divergence_monitor.cpp
	gmx/mirror/divergence_report.cpp
	gmx/mirror/shadow_table.cpp
	gmx/partition/spatial_grid.cpp
	gmx/patches.cpp
	gmx/update/self_update.cpp
	gmx/patching/patch_registry.cpp
	gmx/client/game_files.cpp
	gmx/patching/site.cpp
	gmx/patching/target.cpp
	gmx/server/constraint_sources_patch.cpp
	gmx/server/coord_limit_patch.cpp
	gmx/server/server_scopes_patch.cpp
	gmx/server/datadesc.cpp
	gmx/server/entities.cpp
	gmx/server/entities_patch.cpp
	gmx/server/entity_frame.cpp
	gmx/server/frame_arguments.cpp
	gmx/server/lua_doubles_patch.cpp
	gmx/server/lua_entity_functions.cpp
	gmx/server/lua_frame_functions.cpp
	gmx/server/lua_matrix_functions.cpp
	gmx/server/lua_stored_vectors.cpp
	gmx/server/lua_query_functions.cpp
	gmx/server/lua_wrapping.cpp
	gmx/server/movement_patch.cpp
	gmx/server/player_physics_patch.cpp
	gmx/server/collision_property_patch.cpp
	gmx/server/server_binary.cpp
	gmx/server/simulation_patch.cpp
	gmx/server/stored_positions.cpp
	gmx/server/transmit_patch.cpp
	gmx/server/explosions_patch.cpp
	gmx/server/weapons_patch.cpp
	gmx/vphysics/broadphase_patch.cpp
	gmx/vphysics/client_world.cpp
	gmx/vphysics/constraint_frames.cpp
	gmx/vphysics/constraint_patch.cpp
	gmx/vphysics/contact_point_patch.cpp
	gmx/vphysics/creation_patch.cpp
	gmx/vphysics/fast_impact.cpp
	gmx/vphysics/hull_patch.cpp
	gmx/vphysics/impact_patch.cpp
	gmx/vphysics/level_physics.cpp
	gmx/vphysics/physics_object_double.cpp
	gmx/vphysics/constraint_solver_patch.cpp
	gmx/vphysics/mindist_patch.cpp
	gmx/vphysics/polysoup_patch.cpp
	gmx/vphysics/position_patch.cpp
	gmx/vphysics/pulley_points.cpp
	gmx/vphysics/shadow_patch.cpp
	gmx/vphysics/sleep_patch.cpp
	gmx/vphysics/static_objects.cpp
	gmx/vphysics/vehicle_patch.cpp
	gmx/vphysics/vphysics_binary.cpp
	gmx/vphysics/vphysics_patch.cpp
	gmx/world/boxes.cpp
	gmx/world/brush_faces.cpp
	gmx/world/displacement_grid.cpp
	gmx/world/flat_ground.cpp
	gmx/world/mesh_trace.cpp
	gmx/world/noise_ground.cpp
	gmx/world/grid_ground.cpp
	gmx/world/heightmap_ground.cpp
	gmx/world/sea.cpp
	gmx/world/features.cpp
	gmx/world/paths.cpp
	gmx/world/footprints.cpp
	gmx/world/generator_registry.cpp
	gmx/world/keyvalue_text.cpp
	gmx/world/model_lighting.cpp
	gmx/world/pakfile.cpp
	gmx/world/scatter.cpp
	gmx/world/studio_model.cpp
	gmx/world/triangle_mesh.cpp
	gmx/world/vmt.cpp
	gmx/world/vtf.cpp
)

# The game client is Windows only: its half of GMX and the platform layer it needs
if(WIN32)
	target_sources(gmx PRIVATE
		gmx/client/bone_setup_patch.cpp
		gmx/client/client_binary.cpp
		gmx/client/client_frame_patch.cpp
		gmx/client/client_lua_patch.cpp
		gmx/client/vgui_status.cpp
		gmx/client/detail_objects.cpp
		gmx/client/effect_data.cpp
		gmx/client/far_entities.cpp
		gmx/client/far_plane_patch.cpp
		gmx/client/frame_profile.cpp
		gmx/client/frame_step_shift.cpp
		gmx/client/level_renderer.cpp
		gmx/client/model_lighting_patch.cpp
		gmx/client/render_space.cpp
		gmx/client/world_effects_patch.cpp
		gmx/client/world_objects.cpp
		gmx/client/world_overlays.cpp
		gmx/client/showpos_patch.cpp
		gmx/engine/client_view_patch.cpp
		gmx/client/render_thread.cpp
		gmx/client/sea_water.cpp
		gmx/client/static_props.cpp
	)
	target_sources(gmx PRIVATE
		gmx/platform/windows/code_address.cpp
		gmx/platform/windows/module.cpp
		gmx/platform/windows/module_watcher.cpp
		gmx/platform/windows/pe_image.cpp
		gmx/platform/windows/process.cpp
		gmx/platform/windows/background_window.cpp
		gmx/platform/windows/d3d9_device_patch.cpp
		gmx/platform/windows/rtti.cpp
		gmx/platform/windows/sockets.cpp
		gmx/platform/windows/watchpoints.cpp
	)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	target_sources(gmx PRIVATE
		gmx/platform/linux/background_window.cpp
		gmx/platform/linux/code_address.cpp
		gmx/platform/linux/elf_image.cpp
		gmx/platform/linux/module.cpp
		gmx/platform/linux/module_watcher.cpp
		gmx/platform/linux/process.cpp
		gmx/platform/linux/rtti.cpp
		gmx/platform/linux/sockets.cpp
		gmx/platform/linux/watchpoints.cpp
	)
endif()

target_include_directories(gmx PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_BINARY_DIR}/generated
)
# gmx.pdb is the client gmx.dll's
set_target_properties(gmx PROPERTIES COMPILE_PDB_NAME gmx_static)

# The GMX BSP library the map tools use, so the game reads maps the way the tools write them
set(GMX_MAPBUILD_COMMON ${PROJECT_SOURCE_DIR}/tools/mapbuild/common)
add_library(gmx_bsp STATIC
	${GMX_MAPBUILD_COMMON}/gmxbsplib.cpp
	${GMX_MAPBUILD_COMMON}/gmxmaplib.cpp
	${GMX_MAPBUILD_COMMON}/lzma/C/LzmaDec.c
	gmxbsp/lzma.cpp
	${GMX_ZSTD_SOURCES}
)
target_include_directories(gmx_bsp PUBLIC ${GMX_MAPBUILD_COMMON})
target_include_directories(gmx_bsp PRIVATE ${GMX_ZSTD_DIR})
target_compile_definitions(gmx_bsp PRIVATE ZSTD_DISABLE_ASM)
target_include_directories(gmx_bsp PRIVATE ${GMX_MAPBUILD_COMMON}/lzma/C)
target_compile_definitions(gmx_bsp PRIVATE _7ZIP_ST _CRT_SECURE_NO_WARNINGS)
if(MSVC)
	target_compile_options(gmx_bsp PRIVATE /W3 /utf-8)
endif()

# What GMX's install keeps beside the updater, shared by GMX and the updater
add_library(gmx_update_files STATIC update/update_files.cpp)
target_include_directories(gmx_update_files PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
gmx_configure_target(gmx_update_files)

# Putting a release in an install
add_library(gmx_update STATIC update/apply.cpp)
target_link_libraries(gmx_update PUBLIC gmx_update_files PRIVATE miniz)
gmx_configure_target(gmx_update)

# The installer and updater, one program
add_executable(gmx_updater
	updater/main.cpp
	updater/job.cpp
	updater/system_common.cpp
	updater/window.cpp
)
if(WIN32)
	target_sources(gmx_updater PRIVATE updater/system_windows.cpp)
	target_link_libraries(gmx_updater PRIVATE winhttp shell32 advapi32)
	# a window, with main as its entry
	set_target_properties(gmx_updater PROPERTIES WIN32_EXECUTABLE TRUE)
	target_link_options(gmx_updater PRIVATE /ENTRY:mainCRTStartup)
else()
	target_sources(gmx_updater PRIVATE updater/system_linux.cpp)
	target_link_libraries(gmx_updater PRIVATE dl)
	# runs on servers with an older libstdc++ than the build machine's
	target_link_options(gmx_updater PRIVATE -static-libstdc++ -static-libgcc)
endif()
target_include_directories(gmx_updater PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(gmx_updater PRIVATE gmx_update milsko)
gmx_configure_target(gmx_updater)

target_link_libraries(gmx PRIVATE minhook gmx_bsp gmx_update_files)
if(WIN32)
	target_link_libraries(gmx PRIVATE ws2_32)
else()
	target_link_libraries(gmx PRIVATE dl pthread)
endif()
gmx_configure_target(gmx)
if(GMX_AVX2)
	gmx_enable_avx2(gmx)
	target_compile_definitions(gmx PUBLIC GMX_REQUIRES_AVX2)
endif()

# One entry built twice: ghostinj.dll for the dedicated server (SWDS) and gmx.dll for the game client
function(gmx_add_host_dll target outputName)
	add_library(${target} SHARED)
	if(WIN32)
		target_sources(${target} PRIVATE ghostinj/windows/entry.cpp)
	else()
		target_sources(${target} PRIVATE ghostinj/linux/entry.cpp)
	endif()
	target_link_libraries(${target} PRIVATE gmx)
	# the import library gets the target's name, gmx.lib is the static library's
	set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME ${outputName} ARCHIVE_OUTPUT_NAME ${target})
	gmx_configure_target(${target})
endfunction()

gmx_add_host_dll(ghostinj ghostinj)
target_compile_definitions(ghostinj PRIVATE SWDS)
# dedicated_srv.so dlopens <cwd>/ghostinj64.dll, an ELF object under that name
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	set_target_properties(ghostinj PROPERTIES OUTPUT_NAME ghostinj64 SUFFIX ".dll")
endif()

if(WIN32)
	gmx_add_host_dll(gmx_client gmx)
endif()

# gmx_vgui.dll: the game client's part built against the Source SDK, as its own DLLs are, for VGUI2's own controls
if(WIN32)
	add_library(gmx_vgui SHARED
		vgui/main.cpp
		vgui/status.cpp
		vgui/sdk_globals.cpp
		${GMX_SOURCESDK_DIR}/public/tier0/memoverride.cpp
		${GMX_SOURCESDK_DIR}/public/vgui_controls/vgui_controls.cpp
	)
	target_include_directories(gmx_vgui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_link_libraries(gmx_vgui PRIVATE sdk_vgui_controls)
	target_link_options(gmx_vgui PRIVATE /NODEFAULTLIB:libc /NODEFAULTLIB:libcmtd /NODEFAULTLIB:libcpmtd)
	set_target_properties(gmx_vgui PROPERTIES PREFIX "" MSVC_RUNTIME_LIBRARY MultiThreaded CXX_STANDARD 17)
endif()

# The game client's launcher.dll: hands over to the stock one, loading gmx.dll first unless -nogmx
if(WIN32)
	add_library(gmx_launcher SHARED launcher/windows/launcher.cpp launcher/windows/launcher.def)
	set_target_properties(gmx_launcher PROPERTIES PREFIX "" OUTPUT_NAME launcher)
	gmx_configure_target(gmx_launcher)
endif()

# For driving GMX from outside the game
add_library(gmx_harness SHARED harness/gmx_harness.cpp)
target_link_libraries(gmx_harness PRIVATE gmx)
gmx_configure_target(gmx_harness)

# The client keeps GMX beside the stock launcher, renamed launcher_stock.dll by hand once
if(WIN32 AND GMX_CLIENT_DIR)
	add_custom_target(deploy-client
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gmx_launcher> ${GMX_CLIENT_DIR}/bin/win64/launcher.dll
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gmx_client> ${GMX_CLIENT_DIR}/bin/win64/gmx.dll
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_PDB_FILE:gmx_client> ${GMX_CLIENT_DIR}/bin/win64/gmx.pdb
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gmx_updater> ${GMX_CLIENT_DIR}/bin/win64/gmx_updater.exe
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gmx_vgui> ${GMX_CLIENT_DIR}/bin/win64/gmx_vgui.dll
		DEPENDS gmx_launcher gmx_client gmx_updater gmx_vgui
		VERBATIM
	)
endif()

# dedicated.dll does LoadLibraryA("ghostinj.dll") with -usegh, so it goes next to srcds (dedicated_srv.so:
# ghostinj64.dll)
if(WIN32)
	set(dedicatedSymbols COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_PDB_FILE:ghostinj> ${GMX_DEDICATED_DIR})
endif()
add_custom_target(deploy-dedicated
	COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ghostinj> ${GMX_DEDICATED_DIR}
	${dedicatedSymbols}
	COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gmx_updater> ${GMX_DEDICATED_DIR}
	DEPENDS ghostinj gmx_updater
	VERBATIM
)

# What a release ships, under packages/: each kind of install laid out from its root, with its manifest, zipped as the
# release's asset, and the updater on its own as the installer. win64-client goes in the game client's folder (its
# stock launcher.dll becomes launcher_stock.dll), the dedicated packages in the dedicated server's
if(GMX_RELEASE)
	set(packageRelease ${GMX_RELEASE})
else()
	set(packageRelease 0)
endif()
set(packages ${CMAKE_BINARY_DIR}/packages)
function(gmx_package_commands out kind updaterDir)
	set(${out}
		COMMAND ${CMAKE_COMMAND} -DPACKAGE_DIR=${packages}/${kind} -DKIND=${kind} -DRELEASE=${packageRelease} -DUPDATER_DIR=${updaterDir}
			-DZIP=${packages}/gmx-${kind}.zip -P ${PROJECT_SOURCE_DIR}/cmake/GmxPackage.cmake
		PARENT_SCOPE)
endfunction()
if(WIN32)
	gmx_package_commands(clientZip win64-client bin/win64)
	gmx_package_commands(dedicatedZip win64-dedicated "")
	add_custom_target(packages
		COMMAND ${CMAKE_COMMAND} -E rm -rf ${packages}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${packages}/win64-client/bin/win64 ${packages}/win64-dedicated
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_launcher> ${packages}/win64-client/bin/win64/launcher.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_client> ${packages}/win64-client/bin/win64/gmx.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_updater> ${packages}/win64-client/bin/win64/gmx_updater.exe
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_vgui> ${packages}/win64-client/bin/win64/gmx_vgui.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:ghostinj> ${packages}/win64-dedicated/ghostinj.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_updater> ${packages}/win64-dedicated/gmx_updater.exe
		${clientZip}
		${dedicatedZip}
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_updater> ${packages}/gmx-installer-win64.exe
		DEPENDS gmx_launcher gmx_client ghostinj gmx_updater gmx_vgui
		VERBATIM
	)
else()
	gmx_package_commands(dedicatedZip linux64-dedicated "")
	add_custom_target(packages
		COMMAND ${CMAKE_COMMAND} -E rm -rf ${packages}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${packages}/linux64-dedicated
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:ghostinj> ${packages}/linux64-dedicated/ghostinj64.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_updater> ${packages}/linux64-dedicated/gmx_updater
		${dedicatedZip}
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_updater> ${packages}/gmx-installer-linux64
		DEPENDS ghostinj gmx_updater
		VERBATIM
	)
endif()