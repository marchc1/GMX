# vbsp, vvis and vrad from Source SDK 2013, built against GMod's SDK fork (sourcesdk-minimal patch-7)
include(FetchContent)

# Same pin as third_party/sourcesdk
FetchContent_Declare(
	sourcesdk
	URL https://github.com/RaphaelIT7/sourcesdk-minimal/archive/d5de29da7d341d04d10009d4d78ee8a49b615be7.tar.gz
	SOURCE_SUBDIR do-not-use-upstream-build
)
FetchContent_MakeAvailable(sourcesdk)

set(SDK ${sourcesdk_SOURCE_DIR})
set(MB ${CMAKE_CURRENT_SOURCE_DIR})

set(GMX_MAP_TOOLS_OUTPUT_DIR ${CMAKE_BINARY_DIR}/mapbuild/$<CONFIG> CACHE STRING "Where the map tool binaries go")

function(mb_configure target)
	set_target_properties(${target} PROPERTIES
		CXX_STANDARD 17
		CXX_EXTENSIONS OFF
		MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
		RUNTIME_OUTPUT_DIRECTORY ${GMX_MAP_TOOLS_OUTPUT_DIR}
		LIBRARY_OUTPUT_DIRECTORY ${GMX_MAP_TOOLS_OUTPUT_DIR}
		PDB_OUTPUT_DIRECTORY ${GMX_MAP_TOOLS_OUTPUT_DIR}
		FOLDER mapbuild
	)
	target_compile_definitions(${target} PRIVATE
		WIN32 _WIN32 _WINDOWS WIN64 _WIN64 PLATFORM_64BITS COMPILER_MSVC COMPILER_MSVC64
		_DLL_EXT=.dll RAD_TELEMETRY_DISABLED
		_CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE _SCL_SECURE_NO_WARNINGS
		_ALLOW_RUNTIME_LIBRARY_MISMATCH _ALLOW_ITERATOR_DEBUG_LEVEL_MISMATCH _ALLOW_MSC_VER_MISMATCH
		$<$<CONFIG:Debug>:_DEBUG DEBUG>
		$<$<NOT:$<CONFIG:Debug>>:NDEBUG>
	)
	# Valve's settings: /fp:fast, RTTI, no thread safe statics
	target_compile_options(${target} PRIVATE /W0 /fp:fast /GR /Zc:threadSafeInit- /Zc:inline /permissive /utf-8 /bigobj)
	target_include_directories(${target} SYSTEM PRIVATE
		${SDK}/common
		${SDK}/public
		${SDK}/public/tier0
		${SDK}/public/tier1
	)
endfunction()

# Code from Source SDK 2013 built on patch-7 headers
function(mb_sdk2013 target)
	mb_configure(${target})
	target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/FImb_compat.h>)
	# Tool side headers that replace patch-7's come first
	target_include_directories(${target} BEFORE PRIVATE ${MB}/common/include)
endfunction()

# SDK libraries, from the patch-7 sources

add_library(mb_tier1 STATIC
	${SDK}/tier1/bitbuf.cpp ${SDK}/tier1/byteswap.cpp ${SDK}/tier1/characterset.cpp ${SDK}/tier1/checksum_crc.cpp
	${SDK}/tier1/checksum_md5.cpp ${SDK}/tier1/checksum_sha1.cpp ${SDK}/tier1/commandbuffer.cpp ${SDK}/tier1/convar.cpp
	${SDK}/tier1/datamanager.cpp ${SDK}/tier1/diff.cpp ${SDK}/tier1/generichash.cpp ${SDK}/tier1/ilocalize.cpp
	${SDK}/tier1/interface.cpp ${SDK}/tier1/keyvalues.cpp ${SDK}/tier1/kvpacker.cpp ${SDK}/tier1/lzmaDecoder.cpp
	${SDK}/tier1/mempool.cpp ${SDK}/tier1/memstack.cpp ${SDK}/tier1/NetAdr.cpp ${SDK}/tier1/splitstring.cpp
	${SDK}/tier1/rangecheckedvar.cpp ${SDK}/tier1/reliabletimer.cpp ${SDK}/tier1/stringpool.cpp ${SDK}/tier1/strtools.cpp
	${SDK}/tier1/strtools_unicode.cpp ${SDK}/tier1/tier1.cpp ${SDK}/tier1/tokenreader.cpp ${SDK}/tier1/sparsematrix.cpp
	${SDK}/tier1/uniqueid.cpp ${SDK}/tier1/utlbuffer.cpp ${SDK}/tier1/utlbufferutil.cpp ${SDK}/tier1/utlstring.cpp
	${SDK}/tier1/utlsymbol.cpp ${SDK}/tier1/utlbinaryblock.cpp ${SDK}/tier1/snappy.cpp ${SDK}/tier1/snappy-sinksource.cpp
	${SDK}/tier1/snappy-stubs-internal.cpp ${SDK}/tier1/processor_detect.cpp
)
mb_configure(mb_tier1)
target_compile_definitions(mb_tier1 PRIVATE TIER1_STATIC_LIB)

add_library(mb_mathlib STATIC
	${SDK}/mathlib/color_conversion.cpp ${SDK}/mathlib/halton.cpp ${SDK}/mathlib/lightdesc.cpp ${SDK}/mathlib/mathlib_base.cpp
	${SDK}/mathlib/powsse.cpp ${SDK}/mathlib/sparse_convolution_noise.cpp ${SDK}/mathlib/sseconst.cpp ${SDK}/mathlib/sse.cpp
	${SDK}/mathlib/ssenoise.cpp ${SDK}/mathlib/anorms.cpp ${SDK}/mathlib/bumpvects.cpp ${SDK}/mathlib/IceKey.cpp
	${SDK}/mathlib/imagequant.cpp ${SDK}/mathlib/polyhedron.cpp ${SDK}/mathlib/quantize.cpp ${SDK}/mathlib/randsse.cpp
	${SDK}/mathlib/spherical.cpp ${SDK}/mathlib/simdvectormatrix.cpp ${SDK}/mathlib/vector.cpp ${SDK}/mathlib/vmatrix.cpp
	${SDK}/mathlib/almostequal.cpp ${SDK}/mathlib/3dnow.cpp
)
mb_configure(mb_mathlib)
target_compile_definitions(mb_mathlib PRIVATE MATHLIB_LIB)
target_include_directories(mb_mathlib SYSTEM PRIVATE ${SDK}/public/mathlib)

add_library(mb_tier2 STATIC ${SDK}/tier2/tier2.cpp)
mb_configure(mb_tier2)
target_compile_definitions(mb_tier2 PRIVATE TIER2_STATIC_LIB)
target_include_directories(mb_tier2 SYSTEM PRIVATE ${SDK}/public/tier2)

# Valve's LZMA glue and the LZMA SDK it was written for
file(GLOB MB_LZMA_C ${MB}/common/lzma/C/*.c)
add_library(mb_lzma STATIC ${MB}/common/lzma/lzma.cpp ${MB_LZMA_C})
mb_sdk2013(mb_lzma)
target_compile_definitions(mb_lzma PRIVATE _7ZIP_ST)
target_include_directories(mb_lzma PRIVATE ${MB}/common/lzma)

# Zstandard, which gmxmaplib packs GMX lumps with
add_library(mb_zstd STATIC ${GMX_ZSTD_SOURCES})
set_target_properties(mb_zstd PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" FOLDER mapbuild)
target_compile_definitions(mb_zstd PRIVATE ZSTD_DISABLE_ASM)
target_include_directories(mb_zstd PUBLIC ${GMX_ZSTD_DIR})

add_library(mb_fgdlib STATIC
	${MB}/common/fgdlib/gamedata.cpp ${MB}/common/fgdlib/gdclass.cpp ${MB}/common/fgdlib/gdvar.cpp
	${MB}/common/fgdlib/inputoutput.cpp ${MB}/common/fgdlib/wckeyvalues.cpp
)
mb_sdk2013(mb_fgdlib)
target_include_directories(mb_fgdlib PRIVATE ${MB}/common)

# bitmap and vtf have no source in either SDK, only Valve's prebuilt x64 libs from Source SDK 2013
add_library(mb_bitmap STATIC IMPORTED)
set_target_properties(mb_bitmap PROPERTIES IMPORTED_LOCATION ${MB}/common/lib/x64/bitmap.lib)
add_library(mb_vtf STATIC IMPORTED)
set_target_properties(mb_vtf PROPERTIES IMPORTED_LOCATION ${MB}/common/lib/x64/vtf.lib)

# GMod's tier0.dll and vstdlib.dll
add_library(mb_tier0 STATIC IMPORTED)
set_target_properties(mb_tier0 PROPERTIES IMPORTED_LOCATION ${SDK}/lib/public/x64/tier0.lib)
add_library(mb_vstdlib STATIC IMPORTED)
set_target_properties(mb_vstdlib PROPERTIES IMPORTED_LOCATION ${SDK}/lib/public/x64/vstdlib.lib)

# Shared tool sources, compiled into each tool with that tool's defines
set(MB_COMMON_SOURCES
	${MB}/common/bsplib.cpp
	${MB}/common/cmdlib.cpp
	${MB}/common/filesystem_tools.cpp
	${MB}/common/pacifier.cpp
	${MB}/common/scriplib.cpp
	${MB}/common/threads.cpp
	${MB}/common/tools_minidump.cpp
	${MB}/common/public/collisionutils.cpp
	${MB}/common/public/filesystem_helpers.cpp
	${MB}/common/public/filesystem_init.cpp
	${MB}/common/public/loadcmdline.cpp
	${MB}/common/public/lumpfiles.cpp
	${MB}/common/public/scratchpad3d.cpp
	${MB}/common/public/zip_utils.cpp
	${SDK}/public/tier0/memoverride.cpp
)

function(mb_tool target)
	mb_sdk2013(${target})
	target_compile_definitions(${target} PRIVATE PROTECTED_THINGS_DISABLE)
	target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${MB}/common)
	target_link_libraries(${target} PRIVATE mb_tier2 mb_mathlib mb_tier1 mb_lzma mb_tier0 mb_vstdlib ws2_32 rpcrt4 winmm)
endfunction()

add_subdirectory(vbsp)
add_subdirectory(vvis)
add_subdirectory(vrad)
add_subdirectory(launcher)

add_custom_target(mapbuild DEPENDS vbsp gmxc vvis_launcher vrad_launcher)
