cmake_minimum_required(VERSION 4.0)

project(gmx VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
	message(FATAL_ERROR "GMX only targets 64-bit")
endif()

if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
	message(FATAL_ERROR "GMX builds for Windows and Linux")
endif()
# GMX's static library goes into shared objects on Linux
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The release build is RelWithDebInfo: full inlining and whole-program optimization (GMX_LTCG), with debug info
if(MSVC)
	foreach(flags CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_RELWITHDEBINFO)
		string(REPLACE "/Ob1" "/Ob2" ${flags} "${${flags}}")
	endforeach()
	foreach(flags CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO CMAKE_MODULE_LINKER_FLAGS_RELWITHDEBINFO)
		string(REPLACE "/INCREMENTAL" "/INCREMENTAL:NO" ${flags} "${${flags}}")
		string(APPEND ${flags} " /OPT:REF /OPT:ICF")
	endforeach()
endif()
option(GMX_LTCG "Whole-program optimization in the release build: faster code, much slower links" ON)
if(GMX_LTCG)
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
endif()

option(GMX_BUILD_TESTS "Build the test suite" ON)
option(GMX_AVX2 "Build the GMX library with AVX2 and FMA" ON)
option(GMX_BUILD_MAP_TOOLS "Build vbsp, vvis and vrad from tools/mapbuild" OFF)
option(GMX_FUZZ "Build the libFuzzer targets in tests/fuzz, with everything under AddressSanitizer" OFF)
if(GMX_FUZZ)
	if(NOT MSVC)
		message(FATAL_ERROR "GMX_FUZZ builds with MSVC")
	endif()
	set(GMX_LTCG OFF CACHE BOOL "" FORCE)
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO OFF)
	# coverage for libFuzzer everywhere, its runtime only in the fuzz targets
	add_compile_options(/fsanitize=address /fsanitize-coverage=inline-8bit-counters /fsanitize-coverage=edge
		/fsanitize-coverage=trace-cmp /fsanitize-coverage=trace-div)
endif()
set(GMX_DEDICATED_DIR "" CACHE PATH "Dedicated server root, used by the deploy-dedicated target")
set(GMX_CLIENT_DIR "" CACHE PATH "Game client root, used by the deploy-client target")
set(GMX_RELEASE "" CACHE STRING "The release this build is, YYYYMMDDRR as its tag. Empty for a dev build, which never offers updates")
set(GMX_REPOSITORY "ACF-Team/GMX" CACHE STRING "The GitHub repository releases come from, as owner/name")
if(GMX_RELEASE AND NOT GMX_RELEASE MATCHES "^[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]$")
	message(FATAL_ERROR "GMX_RELEASE is YYYYMMDDRR, not ${GMX_RELEASE}")
endif()

include(cmake/GmxTargets.cmake)

add_subdirectory(third_party)
add_subdirectory(src)

if(GMX_BUILD_MAP_TOOLS)
	add_subdirectory(tools/mapbuild)
endif()

if(GMX_BUILD_TESTS)
	enable_testing()
	add_subdirectory(tests)
endif()

if(GMX_FUZZ)
	add_subdirectory(tests/fuzz)
endif()
