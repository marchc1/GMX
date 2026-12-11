function(gmx_configure_target target)
	if(MSVC)
		target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8 /Zc:__cplusplus)
		# the fuzz build may use an older toolset, the one with the sanitizers, whose warnings differ
		if(GMX_FUZZ)
			target_compile_options(${target} PRIVATE /WX-)
		endif()
		target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
		# clang-cl's /W4 adds warnings MSVC doesn't have, about code that is fine as written
		if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
			target_compile_options(${target} PRIVATE -Wno-missing-field-initializers
				-Wno-missing-designated-field-initializers -Wno-unused-const-variable -Wno-unused-function)
			target_compile_options(${target} PRIVATE /clang:-ffp-contract=off)
		endif()
	else()
		target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
		# no fused multiply-adds, as MSVC: a Linux server works out the same doubles as a Windows client
		target_compile_options(${target} PRIVATE -ffp-contract=off)
		# the same as clang-cl's above
		if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
			target_compile_options(${target} PRIVATE -Wno-missing-field-initializers
				-Wno-missing-designated-field-initializers -Wno-unused-const-variable -Wno-unused-function)
		elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
			target_compile_options(${target} PRIVATE -Wno-missing-field-initializers -Wno-unused-function)
		endif()
	endif()
endfunction()

function(gmx_enable_avx2 target)
	if(MSVC)
		target_compile_options(${target} PRIVATE /arch:AVX2)
	else()
		target_compile_options(${target} PRIVATE -mavx2 -mfma)
	endif()
endfunction()
