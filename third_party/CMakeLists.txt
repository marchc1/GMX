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

# Embree traces the relighter's rays. Built in as a static library, with only triangles and single rays, for AVX2 (its
# AVX2 kernels need its AVX ones)
set(EMBREE_STATIC_LIB ON CACHE BOOL "" FORCE)
set(EMBREE_TASKING_SYSTEM INTERNAL CACHE STRING "" FORCE)
set(EMBREE_ISPC_SUPPORT OFF CACHE BOOL "" FORCE)
set(EMBREE_TUTORIALS OFF CACHE BOOL "" FORCE)
set(EMBREE_ZIP_MODE OFF CACHE BOOL "" FORCE)
set(EMBREE_INSTALL_DEPENDENCIES OFF CACHE BOOL "" FORCE)
set(EMBREE_RAY_PACKETS OFF CACHE BOOL "" FORCE)
set(EMBREE_FILTER_FUNCTION OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_CURVE OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_GRID OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_POINT OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_QUAD OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_SUBDIVISION OFF CACHE BOOL "" FORCE)
set(EMBREE_GEOMETRY_USER OFF CACHE BOOL "" FORCE)
set(EMBREE_MAX_ISA NONE CACHE STRING "" FORCE)
set(EMBREE_ISA_SSE2 ON CACHE BOOL "" FORCE)
set(EMBREE_ISA_SSE42 OFF CACHE BOOL "" FORCE)
set(EMBREE_ISA_AVX ON CACHE BOOL "" FORCE)
set(EMBREE_ISA_AVX2 ON CACHE BOOL "" FORCE)
set(EMBREE_ISA_AVX512 OFF CACHE BOOL "" FORCE)
set(EMBREE_TESTING_INTENSITY 0 CACHE STRING "" FORCE)
# its CMakeLists asks for 3.1, older than CMake 4 accepts
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_Declare(
	embree
	URL https://github.com/RenderKit/embree/archive/refs/tags/v4.3.3.tar.gz
)
FetchContent_MakeAvailable(embree)
unset(CMAKE_POLICY_VERSION_MINIMUM)

if(GMX_BUILD_TESTS)
	add_subdirectory(sourcesdk)
endif()
