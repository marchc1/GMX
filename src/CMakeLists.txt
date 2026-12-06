configure_file(gmx/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/gmx/version.h @ONLY)

add_library(gmx STATIC
	gmx/activation.cpp
	gmx/boot.cpp
	gmx/client/bone_setup_patch.cpp
	gmx/client/client_binary.cpp
	gmx/client/client_frame_patch.cpp
	gmx/client/client_lua_patch.cpp
	gmx/client/effect_data.cpp
	gmx/client/far_entities.cpp
	gmx/client/far_plane_patch.cpp
	gmx/client/frame_step_shift.cpp
	gmx/client/bsp_insert_renderer.cpp
	gmx/client/level_renderer.cpp
	gmx/client/model_lighting_patch.cpp
	gmx/client/render_space.cpp
	gmx/client/world_objects.cpp
	gmx/client/shader_dll_patch.cpp
	gmx/client/shadow_direction.cpp
	gmx/client/sun_tiles.cpp
	gmx/client/sun_shadow_pass.cpp
	gmx/client/sun_shadows.cpp
	gmx/client/world_shader.cpp
	gmx/shaders/combo_spec.cpp
	gmx/client/showpos_patch.cpp
	gmx/engine/partition_binary.cpp
	gmx/engine/chunk_streaming.cpp
	gmx/engine/client_view_patch.cpp
	gmx/engine/collision_binary.cpp
	gmx/engine/double_queries.cpp
	gmx/engine/handshake_patch.cpp
	gmx/engine/bsp_insert_collision.cpp
	gmx/engine/bsp_insert_shell.cpp
	gmx/engine/level_switch_patch.cpp
	gmx/engine/map_bounds.cpp
	gmx/engine/map_files_patch.cpp
	gmx/engine/origin_encoding_patch.cpp
	gmx/engine/partition_patch.cpp
	gmx/engine/sky_light_patch.cpp
	gmx/engine/pvs_patch.cpp
	gmx/engine/trace_patch.cpp
	gmx/fatal.cpp
	gmx/log.cpp
	gmx/level/level.cpp
	gmx/level/bounce_probes.cpp
	gmx/level/level_bounce.cpp
	gmx/level/level_light.cpp
	gmx/level/level_trace.cpp
	gmx/lua/lua_api.cpp
	gmx/lua/anchored_functions.cpp
	gmx/lua/addon_fixes.cpp
	gmx/lua/chunk_loader.cpp
	gmx/lua/coordinate_enums_patch.cpp
	gmx/lua/bsp_insert_library.cpp
	gmx/lua/sky_library.cpp
	gmx/lua/lua_calls_patch.cpp
	gmx/lua/matrix_library.cpp
	gmx/lua/menu_status_patch.cpp
	gmx/lua/net_vectors.cpp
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
	gmx/patching/patch_registry.cpp
	gmx/server/constraint_sources_patch.cpp
	gmx/server/coord_limit_patch.cpp
	gmx/server/datadesc.cpp
	gmx/server/entities.cpp
	gmx/server/entities_patch.cpp
	gmx/server/entity_frame.cpp
	gmx/server/frame_arguments.cpp
	gmx/server/collider_chunks.cpp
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
	gmx/vphysics/constraint_frames.cpp
	gmx/vphysics/constraint_patch.cpp
	gmx/vphysics/contact_point_patch.cpp
	gmx/vphysics/creation_patch.cpp
	gmx/vphysics/fast_impact.cpp
	gmx/vphysics/hull_patch.cpp
	gmx/vphysics/impact_patch.cpp
	gmx/vphysics/bsp_insert_physics.cpp
	gmx/vphysics/level_physics.cpp
	gmx/vphysics/physics_object_double.cpp
	gmx/vphysics/constraint_solver_patch.cpp
	gmx/vphysics/mindist_patch.cpp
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
	gmx/world/chunk_table.cpp
	gmx/world/chunks.cpp
	gmx/world/displacement_grid.cpp
	gmx/gpu/bvh.cpp
	gmx/world/face_mesh.cpp
	gmx/world/far_cells.cpp
	gmx/world/flat_ground.cpp
	gmx/client/render_thread.cpp
	gmx/client/dxvk_check.cpp
	gmx/client/bsp_insert_water.cpp
	gmx/client/game_files.cpp
	gmx/client/static_props.cpp
	gmx/world/mesh_trace.cpp
	gmx/world/noise_ground.cpp
	gmx/world/grid_ground.cpp
	gmx/world/heightmap_ground.cpp
	gmx/world/sea.cpp
	gmx/world/features.cpp
	gmx/world/paths.cpp
	gmx/world/footprints.cpp
	gmx/world/generator_registry.cpp
	gmx/world/bsp_insert_catalog.cpp
	gmx/world/bsp_insert_generators.cpp
	gmx/world/bsp_insert_mesh.cpp
	gmx/world/chunk_compiler.cpp
	gmx/world/keyvalue_text.cpp
	gmx/world/model_lighting.cpp
	gmx/world/pakfile.cpp
	gmx/world/ray_scene.cpp
	gmx/world/relight.cpp
	gmx/world/scatter.cpp
	gmx/world/lamps.cpp
	gmx/world/sky_light.cpp
	gmx/world/studio_model.cpp
	gmx/world/triangle_mesh.cpp
	gmx/world/vmt.cpp
	gmx/world/vtf.cpp
	gmx/world/world.cpp
)

if(WIN32)
	target_sources(gmx PRIVATE
		gmx/gpu/ray_tracer.cpp
		gmx/platform/windows/code_address.cpp
		gmx/platform/windows/module.cpp
		gmx/platform/windows/module_watcher.cpp
		gmx/platform/windows/pe_image.cpp
		gmx/platform/windows/process.cpp
		gmx/platform/windows/background_window.cpp
		gmx/platform/windows/d3d9_device_patch.cpp
		gmx/platform/windows/rtti.cpp
		gmx/platform/windows/watchpoints.cpp
		gmx/client/shader_api_patch.cpp
		gmx/shaders/embedded_sources.cpp
	gmx/shaders/shader_cache.cpp
	gmx/shaders/index_header.cpp
		gmx/shaders/shader_compiler.cpp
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
)
target_include_directories(gmx_bsp PUBLIC ${GMX_MAPBUILD_COMMON})
target_include_directories(gmx_bsp PRIVATE ${GMX_MAPBUILD_COMMON}/lzma/C)
target_compile_definitions(gmx_bsp PRIVATE _7ZIP_ST _CRT_SECURE_NO_WARNINGS)
if(MSVC)
	target_compile_options(gmx_bsp PRIVATE /W3 /utf-8)
endif()

target_link_libraries(gmx PRIVATE minhook ws2_32 gmx_bsp embree vulkan_headers)
# Embree is loaded the first time an bspInsert is relit: a server never needs it
target_link_options(gmx INTERFACE /DELAYLOAD:embree4.dll)
target_link_libraries(gmx INTERFACE delayimp)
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
	endif()
	target_link_libraries(${target} PRIVATE gmx)
	# the import library gets the target's name, gmx.lib is the static library's
	set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME ${outputName} ARCHIVE_OUTPUT_NAME ${target})
	gmx_configure_target(${target})
endfunction()

gmx_add_host_dll(ghostinj ghostinj)
target_compile_definitions(ghostinj PRIVATE SWDS)

if(WIN32)
	gmx_add_host_dll(gmx_client gmx)

	# gmx.dll is a shader DLL as well (client/shader_dll_patch.h)
	target_sources(gmx_client PRIVATE $<TARGET_OBJECTS:sdk_shaderlib>)
	target_link_libraries(gmx_client PRIVATE ${GMX_SDK_IMPORT_LIBS})

	# The shader sources gmx.dll compiles at run time (shaders/embedded_sources.h): the SDK's stdshaders, then GMX's own
	file(GLOB sdkShaderSources ${GMX_SDK_STDSHADERS_DIR}/*.fxc ${GMX_SDK_STDSHADERS_DIR}/*.h)
	file(GLOB gmxShaderSources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.fxc ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.h)
	set(shaderResources "")
	set(shaderTable "")
	set(resourceId 1000)
	foreach(file IN LISTS sdkShaderSources gmxShaderSources)
		get_filename_component(fileName ${file} NAME)
		string(APPEND shaderResources "${resourceId} RCDATA \"${file}\"\n")
		string(APPEND shaderTable "\t\t{\"${fileName}\", ${resourceId}},\n")
		math(EXPR resourceId "${resourceId} + 1")
	endforeach()
	set(generatedShaders ${CMAKE_CURRENT_BINARY_DIR}/generated/shader_sources)
	file(CONFIGURE OUTPUT ${generatedShaders}.rc CONTENT "${shaderResources}" @ONLY)
	file(CONFIGURE OUTPUT ${generatedShaders}.cpp CONTENT "#include \"gmx/shaders/embedded_sources.h\"

namespace
{
	const gmx::shaders::EmbeddedSource Table[] = {
${shaderTable}	};
	const bool Registered = (gmx::shaders::SetEmbeddedSourceTable(Table, sizeof(Table) / sizeof(Table[0])), true);
}
" @ONLY)
	set_source_files_properties(${generatedShaders}.rc PROPERTIES OBJECT_DEPENDS "${sdkShaderSources};${gmxShaderSources}")
	target_sources(gmx_client PRIVATE ${generatedShaders}.rc ${generatedShaders}.cpp)
	target_include_directories(gmx_client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

	# The .inc combo headers Source shader C++ includes, written from the shaders' sources at build time
	add_executable(gmx_shaderinc shaderinc/main.cpp gmx/shaders/combo_spec.cpp gmx/shaders/index_header.cpp)
	target_include_directories(gmx_shaderinc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	gmx_configure_target(gmx_shaderinc)

	# The stdshaders gmx.dll replaces the game's with, and GMX_World. Their shaders are asked for as gmx_<name>
	# (stdshaders/gmx_shader_names.h), so they compile at run time from the sources above
	set(stdshaderSources
		BaseVSShader.cpp
		cloak_blended_pass_helper.cpp
		emissive_scroll_blended_pass_helper.cpp
		flesh_interior_blended_pass_helper.cpp
		unlitgeneric_dx9.cpp
		vertexlitgeneric_dx9.cpp
	)
	list(TRANSFORM stdshaderSources PREPEND ${GMX_SDK_STDSHADERS_DIR}/)
	# GMX's own copies of SDK shader C++, changed for GMX
	set(gmxStdshaderSources
		stdshaders/gmx_sun.cpp
		stdshaders/gmx_world.cpp
		stdshaders/lightmappedgeneric_dx9_helper.cpp
		stdshaders/skin_dx9_helper.cpp
		stdshaders/vertexlitgeneric_dx9_helper.cpp
	)
	list(TRANSFORM gmxStdshaderSources PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
	set(shaderIncs "")
	foreach(source IN LISTS stdshaderSources gmxStdshaderSources sdkShaderSources)
		file(STRINGS ${source} includes REGEX "#include[ \t]+\"[A-Za-z0-9_]+\\.inc\"")
		foreach(line IN LISTS includes)
			string(REGEX REPLACE ".*\"([A-Za-z0-9_]+)\\.inc\".*" "\\1" incName "${line}")
			list(APPEND shaderIncs ${incName})
		endforeach()
	endforeach()
	list(REMOVE_DUPLICATES shaderIncs)
	set(incDir ${CMAKE_CURRENT_BINARY_DIR}/generated/shaderinc)
	set(incFiles "")
	foreach(incName IN LISTS shaderIncs)
		add_custom_command(OUTPUT ${incDir}/${incName}.inc
			COMMAND gmx_shaderinc ${incDir}/${incName}.inc ${incName} ${GMX_SDK_STDSHADERS_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/shaders
			DEPENDS gmx_shaderinc ${sdkShaderSources} ${gmxShaderSources}
			VERBATIM)
		list(APPEND incFiles ${incDir}/${incName}.inc)
	endforeach()
	add_custom_target(gmx_shader_incs DEPENDS ${incFiles})

	add_library(gmx_stdshaders OBJECT ${stdshaderSources} ${gmxStdshaderSources} stdshaders/shared_convars.cpp)
	add_dependencies(gmx_stdshaders gmx_shader_incs)
	target_link_libraries(gmx_stdshaders PRIVATE sdk_shaderlib)
	target_include_directories(gmx_stdshaders PRIVATE ${incDir} ${CMAKE_CURRENT_SOURCE_DIR}/stdshaders ${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_definitions(gmx_stdshaders PRIVATE STDSHADER_DX9_DLL_EXPORT)
	target_compile_options(gmx_stdshaders PRIVATE /w /FIminmax.h /FIgmx_shader_names.h)
	target_sources(gmx_client PRIVATE $<TARGET_OBJECTS:gmx_stdshaders>)
endif()

# The game client's launcher.dll: hands over to the stock one, loading gmx.dll first with -gmx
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
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GMX_EMBREE_RUNTIME} ${GMX_CLIENT_DIR}/bin/win64
		COMMAND ${CMAKE_COMMAND} -E make_directory ${GMX_CLIENT_DIR}/bin/win64/dxvk
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GMX_DXVK_RUNTIME} ${GMX_CLIENT_DIR}/bin/win64/dxvk/dxvk_d3d9.dll
		DEPENDS gmx_launcher gmx_client
		VERBATIM
	)
endif()

# dedicated.dll does LoadLibraryA("ghostinj.dll") with -usegh, so it goes next to srcds
add_custom_target(deploy-dedicated
	COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ghostinj> ${GMX_DEDICATED_DIR}
	COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_PDB_FILE:ghostinj> ${GMX_DEDICATED_DIR}
	DEPENDS ghostinj
	VERBATIM
)

# What a release ships, laid out as it's installed, under packages/: win64-launcher goes in the game client's folder
# (beside the stock launcher.dll, renamed launcher_stock.dll), win64-dedicated in the dedicated server's
if(WIN32)
	set(launcherPackage ${CMAKE_BINARY_DIR}/packages/win64-launcher)
	set(dedicatedPackage ${CMAKE_BINARY_DIR}/packages/win64-dedicated)
	add_custom_target(packages
		COMMAND ${CMAKE_COMMAND} -E rm -rf ${launcherPackage} ${dedicatedPackage}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${launcherPackage}/bin/win64/licenses/embree ${dedicatedPackage}
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_launcher> ${launcherPackage}/bin/win64/launcher.dll
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gmx_client> ${launcherPackage}/bin/win64/gmx.dll
		COMMAND ${CMAKE_COMMAND} -E copy ${GMX_EMBREE_RUNTIME} ${launcherPackage}/bin/win64
		COMMAND ${CMAKE_COMMAND} -E copy ${GMX_EMBREE_NOTICES} ${launcherPackage}/bin/win64/licenses/embree
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:ghostinj> ${dedicatedPackage}/ghostinj.dll
		DEPENDS gmx_launcher gmx_client ghostinj
		VERBATIM
	)
endif()