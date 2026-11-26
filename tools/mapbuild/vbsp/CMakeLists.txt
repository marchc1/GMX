add_executable(vbsp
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
mb_tool(vbsp)
target_compile_definitions(vbsp PRIVATE MACRO_MATHLIB EXENAME=vbsp)
target_link_libraries(vbsp PRIVATE mb_fgdlib mb_vtf mb_bitmap odbc32 odbccp32)
# Built as written: /fp:fast in MSVC 19.5x rewrites x*(1/y) as x/y, which moves vbsp off GMod's output
target_compile_options(vbsp PRIVATE /fp:precise)
target_compile_definitions(vbsp PRIVATE POLYLIB_NO_FLOAT_BRIDGE)
