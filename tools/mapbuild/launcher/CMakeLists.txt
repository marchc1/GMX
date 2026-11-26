# vvis.exe and vrad.exe load vvis_dll.dll and vrad_dll.dll, as GMod ships them
foreach(tool vvis vrad)
	add_executable(${tool}_launcher ${tool}/${tool}_launcher.cpp ${SDK}/public/tier0/memoverride.cpp)
	mb_sdk2013(${tool}_launcher)
	set_target_properties(${tool}_launcher PROPERTIES OUTPUT_NAME ${tool})
	target_compile_definitions(${tool}_launcher PRIVATE EXENAME=${tool})
	target_include_directories(${tool}_launcher PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/${tool})
	target_link_libraries(${tool}_launcher PRIVATE mb_tier1 mb_tier0 mb_vstdlib)
	add_dependencies(${tool}_launcher ${tool}_dll)
endforeach()

# RecursiveLeafFlow frames are bigger with double windings. GMod's vvis.exe reserves 1 MB
target_link_options(vvis_launcher PRIVATE /STACK:0x400000)
