include(FetchContent)

set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
	googletest
	URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
)
FetchContent_MakeAvailable(googletest)

# Kept apart so SDK headers and their macros never meet GMX or gtest code
add_library(sdk_reference STATIC math/sdk_reference.cpp)
target_link_libraries(sdk_reference PUBLIC sdk_mathlib)
target_include_directories(sdk_reference PRIVATE ${PROJECT_SOURCE_DIR}/src)

add_executable(gmx_tests
	detour_tests.cpp
	patch_registry_tests.cpp
	signature_tests.cpp
	math/agreement_tests.cpp
	math/convention_tests.cpp
	math/precision_tests.cpp
)

if(WIN32)
	target_sources(gmx_tests PRIVATE
		platform/windows/module_tests.cpp
		platform/windows/module_watcher_tests.cpp
	)
endif()

target_link_libraries(gmx_tests PRIVATE gmx sdk_reference GTest::gtest_main)
gmx_configure_target(gmx_tests)

# Something for the module watcher to see get loaded
add_library(gmx_test_module SHARED fixtures/test_module.cpp)
add_dependencies(gmx_tests gmx_test_module)
target_compile_definitions(gmx_tests PRIVATE GMX_TEST_MODULE_PATH="$<TARGET_FILE:gmx_test_module>")

include(GoogleTest)
gtest_discover_tests(gmx_tests)
