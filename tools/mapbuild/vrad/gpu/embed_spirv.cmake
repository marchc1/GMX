# A SPIR-V file as a C++ array: cmake -DINPUT=<spv> -DOUTPUT=<header> -DNAME=<array> -P embed_spirv.cmake
file(READ "${INPUT}" hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUTPUT}" "#pragma once\nalignas(4) inline constexpr unsigned char ${NAME}[] = {${bytes}};\n")
