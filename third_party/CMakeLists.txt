include(FetchContent)

# The danielga fork runs on Linux and macOS too
FetchContent_Declare(
	minhook
	GIT_REPOSITORY https://github.com/danielga/minhook.git
	GIT_TAG e2a49551a5c8b372cb962720997dc5c43df6b4b9
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(minhook)

add_library(minhook STATIC
	${minhook_SOURCE_DIR}/src/hook.c
	${minhook_SOURCE_DIR}/src/trampoline.c
	${minhook_SOURCE_DIR}/src/hde/hde64.c
)
# The fork's Linux buffer.c gives up when both addresses it asks mmap for are taken: GMX's looks for a free page
if(WIN32)
	target_sources(minhook PRIVATE ${minhook_SOURCE_DIR}/src/buffer.c)
else()
	target_sources(minhook PRIVATE ${PROJECT_SOURCE_DIR}/src/gmx/hooking/linux/minhook_buffer.c)
endif()
target_include_directories(minhook PUBLIC ${minhook_SOURCE_DIR}/include)
target_include_directories(minhook PRIVATE ${minhook_SOURCE_DIR}/src ${minhook_SOURCE_DIR}/src/hde)

# Mesh simplification for the map tools' LOD. Its sources are built into each target that uses it, as the map tools and the
# tests use different C runtimes
FetchContent_Declare(
	meshoptimizer
	GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
	GIT_TAG 6daea4695c48338363b08022d2fb15deaef6ac09
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(meshoptimizer)
set(GMX_MESHOPT_DIR ${meshoptimizer_SOURCE_DIR}/src PARENT_SCOPE)

# Zstandard, which GMX map lumps are packed with. Its sources are built into each target that reads or writes maps, as the
# map tools use a different C runtime
FetchContent_Declare(
	zstd
	GIT_REPOSITORY https://github.com/facebook/zstd.git
	GIT_TAG 794ea1b0afca0f020f4e57b6732332231fb23c70
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(zstd)
file(GLOB GMX_ZSTD_SOURCES ${zstd_SOURCE_DIR}/lib/common/*.c ${zstd_SOURCE_DIR}/lib/compress/*.c ${zstd_SOURCE_DIR}/lib/decompress/*.c)
set(GMX_ZSTD_SOURCES ${GMX_ZSTD_SOURCES} PARENT_SCOPE)
set(GMX_ZSTD_DIR ${zstd_SOURCE_DIR}/lib PARENT_SCOPE)

# Zip reading for the updater
FetchContent_Declare(
	miniz
	GIT_REPOSITORY https://github.com/richgel999/miniz.git
	GIT_TAG 293d4db1b7d0ffee9756d035b9ac6f7431ef8492
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(miniz)
add_library(miniz STATIC
	${miniz_SOURCE_DIR}/miniz.c
	${miniz_SOURCE_DIR}/miniz_tdef.c
	${miniz_SOURCE_DIR}/miniz_tinfl.c
	${miniz_SOURCE_DIR}/miniz_zip.c
)
# miniz's own CMake writes miniz_export.h; it's static here
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/miniz_export/miniz_export.h "#pragma once\n#define MINIZ_EXPORT\n")
target_include_directories(miniz PUBLIC ${miniz_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/miniz_export)
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

# The updater's window. Its sources are built here with the backend this platform has: GDI on Windows, X11 on Linux,
# loaded at runtime so the updater still runs where there's no X
FetchContent_Declare(
	milsko
	GIT_REPOSITORY https://github.com/pyrite-dev/milsko.git
	GIT_TAG 9742f4f89616755cc03439148656d02859787205
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(milsko)
file(GLOB GMX_MILSKO_SOURCES
	${milsko_SOURCE_DIR}/external/libz/src/*.c
	${milsko_SOURCE_DIR}/src/*.c
	${milsko_SOURCE_DIR}/src/cursor/*.c
	${milsko_SOURCE_DIR}/src/icon/*.c
	${milsko_SOURCE_DIR}/src/widget/*.c
	${milsko_SOURCE_DIR}/src/text/*.c
	${milsko_SOURCE_DIR}/src/text/font/*.c
	${milsko_SOURCE_DIR}/src/dialog/*.c
	${milsko_SOURCE_DIR}/src/abstract/*.c
	${milsko_SOURCE_DIR}/external/*.c
)
list(REMOVE_ITEM GMX_MILSKO_SOURCES ${milsko_SOURCE_DIR}/external/stb_truetype.c)
add_library(milsko STATIC ${GMX_MILSKO_SOURCES})
target_include_directories(milsko PUBLIC ${milsko_SOURCE_DIR}/include)
target_include_directories(milsko PRIVATE ${milsko_SOURCE_DIR}/external/libz/include)
# linked in statically, so its declarations are the library's own on both sides
target_compile_definitions(milsko PUBLIC _MILSKO _MILSKO_BUILD)
target_compile_definitions(milsko PRIVATE USE_STB_IMAGE)
if(WIN32)
	target_sources(milsko PRIVATE ${milsko_SOURCE_DIR}/src/backend/gdi.c)
	target_compile_definitions(milsko PRIVATE USE_GDI USE_GDI_TEXT)
	target_link_libraries(milsko PUBLIC gdi32 ole32 uuid user32 comdlg32 shell32)
	if(MSVC)
		target_compile_options(milsko PRIVATE /w)
	endif()
else()
	target_sources(milsko PRIVATE ${milsko_SOURCE_DIR}/src/backend/x11.c)
	target_compile_definitions(milsko PRIVATE USE_X11)
	target_link_libraries(milsko PUBLIC dl m)
	target_compile_options(milsko PRIVATE -w)
endif()

if(GMX_BUILD_TESTS OR WIN32)
	add_subdirectory(sourcesdk)
	set(GMX_SOURCESDK_DIR ${GMX_SOURCESDK_DIR} PARENT_SCOPE)
endif()
