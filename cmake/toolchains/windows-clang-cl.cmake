# Cross-builds the Windows DLLs on Linux: clang-cl and lld-link against the MSVC runtime and Windows SDK that xwin
# splats into XWIN_DIR (default ~/.local/share/xwin, from `xwin --accept-license splat --output <dir>`)

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if(NOT XWIN_DIR)
	set(XWIN_DIR "$ENV{HOME}/.local/share/xwin")
endif()
set(XWIN_DIR "${XWIN_DIR}" CACHE PATH "xwin splat output: crt/ and sdk/")

set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MT llvm-mt)
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

set(includes
	"${XWIN_DIR}/crt/include"
	"${XWIN_DIR}/sdk/include/ucrt"
	"${XWIN_DIR}/sdk/include/um"
	"${XWIN_DIR}/sdk/include/shared"
	"${XWIN_DIR}/sdk/include/winrt"
)
set(compileFlags "")
foreach(dir ${includes})
	string(APPEND compileFlags " /imsvc \"${dir}\"")
endforeach()
set(CMAKE_C_FLAGS_INIT "${compileFlags}")
set(CMAKE_CXX_FLAGS_INIT "${compileFlags}")
set(CMAKE_RC_FLAGS_INIT "-I \"${XWIN_DIR}/sdk/include/um\" -I \"${XWIN_DIR}/sdk/include/shared\"")

set(linkFlags "/manifest:no")
foreach(dir "${XWIN_DIR}/crt/lib/x86_64" "${XWIN_DIR}/sdk/lib/um/x86_64" "${XWIN_DIR}/sdk/lib/ucrt/x86_64")
	string(APPEND linkFlags " /libpath:\"${dir}\"")
endforeach()
set(CMAKE_EXE_LINKER_FLAGS_INIT "${linkFlags}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${linkFlags}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${linkFlags}")

# xwin leaves out the debug runtime unless asked, so CMake's compiler checks link against the release one
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
