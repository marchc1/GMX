# The SDK's float mathlib, untouched. Tests check GMX's double math against it
include(FetchContent)

FetchContent_Declare(
	sourcesdk
	URL https://github.com/RaphaelIT7/sourcesdk-minimal/archive/008c75f23a46bbc74f2dc1cfeea12f19668b7b7d.tar.gz
	SOURCE_SUBDIR do-not-use-upstream-build
)
FetchContent_MakeAvailable(sourcesdk)
set(GMX_SDK_STDSHADERS_DIR ${sourcesdk_SOURCE_DIR}/materialsystem/stdshaders CACHE INTERNAL "")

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
endif()

# shaderlib with the tier1 and mathlib it needs, for shaders built into the client's gmx.dll. Links the game's own tier0
# and vstdlib, so it only works inside the game
if(WIN32)
	add_library(sdk_shaderlib OBJECT
		${sourcesdk_SOURCE_DIR}/materialsystem/shaderlib/BaseShader.cpp
		${sourcesdk_SOURCE_DIR}/materialsystem/shaderlib/ShaderDLL.cpp
		${sourcesdk_SOURCE_DIR}/materialsystem/shaderlib/shaderlib_cvar.cpp
		${sourcesdk_SOURCE_DIR}/tier1/characterset.cpp
		${sourcesdk_SOURCE_DIR}/tier1/convar.cpp
		${sourcesdk_SOURCE_DIR}/tier1/generichash.cpp
		${sourcesdk_SOURCE_DIR}/tier1/interface.cpp
		${sourcesdk_SOURCE_DIR}/tier1/keyvalues.cpp
		${sourcesdk_SOURCE_DIR}/tier1/strtools.cpp
		${sourcesdk_SOURCE_DIR}/tier1/strtools_unicode.cpp
		${sourcesdk_SOURCE_DIR}/tier1/tier1.cpp
		${sourcesdk_SOURCE_DIR}/tier1/utlbuffer.cpp
		${sourcesdk_SOURCE_DIR}/tier1/utlstring.cpp
		${sourcesdk_SOURCE_DIR}/tier1/utlsymbol.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/mathlib_base.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/sseconst.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/sse.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/3dnow.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/vector.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/vmatrix.cpp
		${sourcesdk_SOURCE_DIR}/mathlib/color_conversion.cpp
	)
	target_include_directories(sdk_shaderlib SYSTEM PUBLIC
		${sourcesdk_SOURCE_DIR}/public
		${sourcesdk_SOURCE_DIR}/public/tier0
		${sourcesdk_SOURCE_DIR}/public/tier1
		${sourcesdk_SOURCE_DIR}/public/mathlib
		${sourcesdk_SOURCE_DIR}/public/shaderlib
		${sourcesdk_SOURCE_DIR}/materialsystem
		${sourcesdk_SOURCE_DIR}/materialsystem/shaderlib
		${sourcesdk_SOURCE_DIR}/materialsystem/stdshaders
	)
	target_compile_definitions(sdk_shaderlib PUBLIC RAD_TELEMETRY_DISABLED TIER1_STATIC_LIB MATHLIB_LIB _DLL_EXT=.dll
		WIN32 _WIN32 COMPILER_MSVC COMPILER_MSVC64 PLATFORM_64BITS WIN64 _WIN64 FAST_MATERIALVAR_ACCESS)
	target_compile_options(sdk_shaderlib PRIVATE /w)
	set(GMX_SDK_IMPORT_LIBS
		${sourcesdk_SOURCE_DIR}/lib/public/x64/tier0.lib
		${sourcesdk_SOURCE_DIR}/lib/public/x64/vstdlib.lib
		CACHE INTERNAL "")
endif()
