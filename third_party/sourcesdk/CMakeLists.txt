# The SDK's float mathlib, untouched. Tests check GMX's double math against it
include(FetchContent)

FetchContent_Declare(
	sourcesdk
	URL https://github.com/RaphaelIT7/sourcesdk-minimal/archive/d5de29da7d341d04d10009d4d78ee8a49b615be7.tar.gz
	SOURCE_SUBDIR do-not-use-upstream-build
)
FetchContent_MakeAvailable(sourcesdk)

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
