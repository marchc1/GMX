set(VBSP_SOURCES
	boundbox.cpp brushbsp.cpp csg.cpp cubemap.cpp detail.cpp detailobjects.cpp disp_ivp.cpp disp_vbsp.cpp
	faces.cpp glfile.cpp gmx.cpp ivp.cpp leakfile.cpp manifest.cpp map.cpp materialpatch.cpp materialsub.cpp
	nodraw.cpp normals.cpp overlay.cpp portals.cpp prtfile.cpp staticprop.cpp textures.cpp tree.cpp
	vbsp.cpp worldvertextransitionfixup.cpp writebsp.cpp
	${MB_COMMON_SOURCES}
	${MB}/common/gmxbsplib.cpp
	${MB}/common/map_shared.cpp
	${MB}/common/mstristrip.cpp
	${MB}/common/physdll.cpp
	${MB}/common/polylib.cpp
	${MB}/common/scratchpad_helpers.cpp
	${MB}/common/utilmatlib.cpp
	${MB}/common/public/builddisp.cpp
	${MB}/common/public/chunkfile.cpp
	${MB}/common/public/disp_common.cpp
	${MB}/common/public/disp_powerinfo.cpp
)
add_executable(vbsp ${VBSP_SOURCES})
mb_tool(vbsp)
target_compile_definitions(vbsp PRIVATE MACRO_MATHLIB EXENAME=vbsp)
target_link_libraries(vbsp PRIVATE mb_fgdlib mb_vtf mb_bitmap odbc32 odbccp32)
# Built as written: /fp:fast in MSVC 19.5x rewrites x*(1/y) as x/y, which moves vbsp off GMod's output
target_compile_options(vbsp PRIVATE /fp:precise)
target_compile_definitions(vbsp PRIVATE POLYLIB_NO_FLOAT_BRIDGE)

# gmx_layer's generators for gmxc, from GMX's own sources and in its C++ (gmxc_layers.h)
set(GMX_SRC ${MB}/../../src)
add_library(gmxc_layers STATIC
	gmxc_layers.cpp
	${GMX_SRC}/gmx/partition/spatial_grid.cpp
	${GMX_SRC}/gmx/world/boxes.cpp
	${GMX_SRC}/gmx/world/brush_faces.cpp
	${GMX_SRC}/gmx/world/features.cpp
	${GMX_SRC}/gmx/world/flat_ground.cpp
	${GMX_SRC}/gmx/world/footprints.cpp
	${GMX_SRC}/gmx/world/generator_registry.cpp
	${GMX_SRC}/gmx/world/grid_ground.cpp
	${GMX_SRC}/gmx/world/heightmap_ground.cpp
	${GMX_SRC}/gmx/world/keyvalue_text.cpp
	${GMX_SRC}/gmx/world/mesh_simplify.cpp
	${GMX_MESHOPT_DIR}/simplifier.cpp
	${GMX_MESHOPT_DIR}/allocator.cpp
	${GMX_SRC}/gmx/world/noise_ground.cpp
	${GMX_SRC}/gmx/world/paths.cpp
	${GMX_SRC}/gmx/world/scatter.cpp
	${GMX_SRC}/gmx/world/sea.cpp
	${GMX_SRC}/gmx/world/triangle_mesh.cpp
)
set_target_properties(gmxc_layers PROPERTIES
	CXX_STANDARD 23
	CXX_STANDARD_REQUIRED ON
	CXX_EXTENSIONS OFF
	MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
	FOLDER mapbuild
)
target_include_directories(gmxc_layers PRIVATE ${GMX_SRC} ${GMX_MESHOPT_DIR})
target_compile_definitions(gmxc_layers PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(gmxc_layers PRIVATE /permissive- /utf-8 /Zc:__cplusplus)

# vbsp's .vmf handling writing a GMX map (gmxc.cpp)
add_executable(gmxc ${VBSP_SOURCES} gmxc.cpp ${MB}/common/gmxmaplib.cpp)
mb_tool(gmxc)
target_compile_definitions(gmxc PRIVATE MACRO_MATHLIB EXENAME=gmxc GMXC)
target_link_libraries(gmxc PRIVATE mb_fgdlib mb_vtf mb_bitmap odbc32 odbccp32 gmxc_layers mb_zstd)
target_compile_options(gmxc PRIVATE /fp:precise)
target_compile_definitions(gmxc PRIVATE POLYLIB_NO_FLOAT_BRIDGE)
