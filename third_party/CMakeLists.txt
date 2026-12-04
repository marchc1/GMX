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

# DXVK runs the game's D3D9 on Vulkan with -gmx_dxvk: its d3d9.dll goes in a folder of its own as dxvk_d3d9.dll, so
# only what GMX hands it to uses it
FetchContent_Declare(
	dxvk_prebuilt
	URL https://github.com/doitsujin/dxvk/releases/download/v3.1.1/dxvk-3.1.1.tar.gz
	URL_HASH SHA256=40565b4a724aadc4433fa4e010b4b23916d9b1f1baeee64e17186db94f54e608
)
FetchContent_MakeAvailable(dxvk_prebuilt)
set(GMX_DXVK_RUNTIME ${dxvk_prebuilt_SOURCE_DIR}/x64/d3d9.dll CACHE INTERNAL "")

# Headers only: GMX calls Vulkan through the device DXVK made
FetchContent_Declare(
	vulkan_headers
	URL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.3.296.tar.gz
	URL_HASH SHA256=e204e0b3c19f622d197df945737f5db913d6621830999b8578d34e80a7c90585
	SOURCE_SUBDIR do-not-use-upstream-cmake
)
FetchContent_MakeAvailable(vulkan_headers)
add_library(vulkan_headers INTERFACE)
target_include_directories(vulkan_headers INTERFACE ${vulkan_headers_SOURCE_DIR}/include)

if(GMX_BUILD_TESTS)
	add_subdirectory(sourcesdk)
endif()
