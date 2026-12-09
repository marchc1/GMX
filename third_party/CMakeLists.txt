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
	${minhook_SOURCE_DIR}/src/buffer.c
	${minhook_SOURCE_DIR}/src/hook.c
	${minhook_SOURCE_DIR}/src/trampoline.c
	${minhook_SOURCE_DIR}/src/hde/hde64.c
)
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

if(GMX_BUILD_TESTS)
	add_subdirectory(sourcesdk)
endif()
