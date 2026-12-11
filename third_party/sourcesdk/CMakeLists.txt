# sourcesdk-minimal: Source SDK 2013 laid out like Garry's Mod's. The tests check GMX's double math against its float
# mathlib; the game client's VGUI part (src/vgui) is built from its tier1 and vgui_controls
include(FetchContent)

FetchContent_Declare(
	sourcesdk
	URL https://github.com/RaphaelIT7/sourcesdk-minimal/archive/670792b0d855c48e7df7a46307c8e76bf95643b9.tar.gz
	SOURCE_SUBDIR do-not-use-upstream-build
)
FetchContent_MakeAvailable(sourcesdk)
set(GMX_SOURCESDK_DIR ${sourcesdk_SOURCE_DIR} PARENT_SCOPE)

if(GMX_BUILD_TESTS)
	# The SDK's float mathlib, untouched, on a stand-in tier0
	add_library(sdk_mathlib STATIC
		${sourcesdk_SOURCE_DIR}/mathlib/mathlib_base.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/sseconst.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/sse.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/3dnow.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/vector.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/color_conversion.cpp
		tier0_stubs.cpp
	)

	target_include_directories(sdk_mathlib SYSTEM PUBLIC
		${sourcesdk_SOURCE_DIR}/public
		${sourcesdk_SOURCE_DIR}/public/mathlib
		${sourcesdk_SOURCE_DIR}/public/tier0
	)

	target_compile_definitions(sdk_mathlib PUBLIC RAD_TELEMETRY_DISABLED MATHLIB_LIB STATIC_TIER0)
	if(WIN32)
		target_compile_definitions(sdk_mathlib PUBLIC WIN32 _WIN32 COMPILER_MSVC COMPILER_MSVC64 PLATFORM_64BITS WIN64 _WIN64)
		target_compile_options(sdk_mathlib PRIVATE /w)
	else()
		target_compile_definitions(sdk_mathlib PUBLIC POSIX _POSIX LINUX _LINUX GNUC COMPILER_GCC PLATFORM_64BITS NO_MALLOC_OVERRIDE)
		target_compile_options(sdk_mathlib PRIVATE -w)
	endif()
endif()

if(NOT WIN32)
	return()
endif()

# Built as Valve's own projects build them: their defines, the static CRT, against the game's tier0 and vstdlib
add_library(sdk_build INTERFACE)
target_compile_definitions(sdk_build INTERFACE
	VPC SOURCESDK RAD_TELEMETRY_DISABLED VERSION_SAFE_STEAM_API_INTERFACES WIN32 _WIN32 _CRT_SECURE_NO_DEPRECATE
	_CRT_NONSTDC_NO_DEPRECATE PLATFORM_64BITS WIN64 _WIN64 COMPILER_MSVC64 COMPILER_MSVC _DLL_EXT=.dll FRAME_POINTER_OMISSION_DISABLED
	_ALLOW_RUNTIME_LIBRARY_MISMATCH _ALLOW_ITERATOR_DEBUG_LEVEL_MISMATCH _ALLOW_MSC_VER_MISMATCH
)
target_include_directories(sdk_build SYSTEM INTERFACE
	${sourcesdk_SOURCE_DIR}/common
	${sourcesdk_SOURCE_DIR}/public
	${sourcesdk_SOURCE_DIR}/public/tier0
	${sourcesdk_SOURCE_DIR}/public/tier1
)
# the code is from before MSVC's strict mode: VGUI's panels inherit virtually in a way it refuses
target_compile_options(sdk_build INTERFACE /GF /fp:fast /Zc:wchar_t /Zc:forScope /GR /permissive /w)
target_link_libraries(sdk_build INTERFACE
	${sourcesdk_SOURCE_DIR}/lib/public/x64/tier0.lib
	${sourcesdk_SOURCE_DIR}/lib/public/x64/vstdlib.lib
)

add_library(sdk_tier1 STATIC
	${sourcesdk_SOURCE_DIR}/tier1/bitbuf.cpp
	${sourcesdk_SOURCE_DIR}/tier1/byteswap.cpp
	${sourcesdk_SOURCE_DIR}/tier1/characterset.cpp
	${sourcesdk_SOURCE_DIR}/tier1/checksum_crc.cpp
	${sourcesdk_SOURCE_DIR}/tier1/checksum_md5.cpp
	${sourcesdk_SOURCE_DIR}/tier1/checksum_sha1.cpp
	${sourcesdk_SOURCE_DIR}/tier1/commandbuffer.cpp
	${sourcesdk_SOURCE_DIR}/tier1/convar.cpp
	${sourcesdk_SOURCE_DIR}/tier1/datamanager.cpp
	${sourcesdk_SOURCE_DIR}/tier1/diff.cpp
	${sourcesdk_SOURCE_DIR}/tier1/generichash.cpp
	${sourcesdk_SOURCE_DIR}/tier1/ilocalize.cpp
	${sourcesdk_SOURCE_DIR}/tier1/interface.cpp
	${sourcesdk_SOURCE_DIR}/tier1/keyvalues.cpp
	${sourcesdk_SOURCE_DIR}/tier1/kvpacker.cpp
	${sourcesdk_SOURCE_DIR}/tier1/mempool.cpp
	${sourcesdk_SOURCE_DIR}/tier1/memstack.cpp
	${sourcesdk_SOURCE_DIR}/tier1/NetAdr.cpp
	${sourcesdk_SOURCE_DIR}/tier1/splitstring.cpp
	${sourcesdk_SOURCE_DIR}/tier1/rangecheckedvar.cpp
	${sourcesdk_SOURCE_DIR}/tier1/reliabletimer.cpp
	${sourcesdk_SOURCE_DIR}/tier1/stringpool.cpp
	${sourcesdk_SOURCE_DIR}/tier1/strtools.cpp
	${sourcesdk_SOURCE_DIR}/tier1/strtools_unicode.cpp
	${sourcesdk_SOURCE_DIR}/tier1/tier1.cpp
	${sourcesdk_SOURCE_DIR}/tier1/tokenreader.cpp
	${sourcesdk_SOURCE_DIR}/tier1/sparsematrix.cpp
	${sourcesdk_SOURCE_DIR}/tier1/uniqueid.cpp
	${sourcesdk_SOURCE_DIR}/tier1/utlbuffer.cpp
	${sourcesdk_SOURCE_DIR}/tier1/utlbufferutil.cpp
	${sourcesdk_SOURCE_DIR}/tier1/utlstring.cpp
	${sourcesdk_SOURCE_DIR}/tier1/utlsymbol.cpp
	${sourcesdk_SOURCE_DIR}/tier1/utlbinaryblock.cpp
	${sourcesdk_SOURCE_DIR}/tier1/processor_detect.cpp
)
target_compile_definitions(sdk_tier1 PRIVATE TIER1_STATIC_LIB)
target_link_libraries(sdk_tier1 PUBLIC sdk_build)

file(GLOB GMX_VGUI_CONTROLS_SOURCES ${sourcesdk_SOURCE_DIR}/vgui2/vgui_controls/*.cpp)
add_library(sdk_vgui_controls STATIC
	${GMX_VGUI_CONTROLS_SOURCES}
	${sourcesdk_SOURCE_DIR}/vgui2/src/vgui_key_translation.cpp
	${sourcesdk_SOURCE_DIR}/public/filesystem_helpers.cpp
)
target_link_libraries(sdk_vgui_controls PUBLIC sdk_tier1)

foreach(target sdk_tier1 sdk_vgui_controls)
	set_target_properties(${target} PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded CXX_STANDARD 17)
endforeach()
