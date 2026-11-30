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

# Embree traces the relighter's rays: Intel's release, embree4.dll and the TBB it threads with. gmx.dll delay-loads it,
# so only a client that relights needs the DLLs
FetchContent_Declare(
	embree_prebuilt
	URL https://github.com/RenderKit/embree/releases/download/v4.3.3/embree-4.3.3.x64.windows.zip
	URL_HASH SHA256=d4c07f88df9f009dd84e4e9b9dcec32ad7d96f927bd88de00b721b0923d481a9
)
FetchContent_MakeAvailable(embree_prebuilt)
add_library(embree SHARED IMPORTED GLOBAL)
set_target_properties(embree PROPERTIES
	IMPORTED_LOCATION ${embree_prebuilt_SOURCE_DIR}/bin/embree4.dll
	IMPORTED_IMPLIB ${embree_prebuilt_SOURCE_DIR}/lib/embree4.lib
	INTERFACE_INCLUDE_DIRECTORIES ${embree_prebuilt_SOURCE_DIR}/include
)
set(GMX_EMBREE_RUNTIME
	${embree_prebuilt_SOURCE_DIR}/bin/embree4.dll
	${embree_prebuilt_SOURCE_DIR}/bin/tbb12.dll
	${embree_prebuilt_SOURCE_DIR}/bin/tbbmalloc.dll
	CACHE INTERNAL "")
set(GMX_EMBREE_NOTICES
	${embree_prebuilt_SOURCE_DIR}/doc/LICENSE.txt
	${embree_prebuilt_SOURCE_DIR}/doc/third-party-programs.txt
	${embree_prebuilt_SOURCE_DIR}/doc/third-party-programs-TBB.txt
	CACHE INTERNAL "")

if(GMX_BUILD_TESTS)
	add_subdirectory(sourcesdk)
endif()
