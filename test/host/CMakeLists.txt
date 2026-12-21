cmake_minimum_required(VERSION 3.16)
project(esp_cockpit_host_tests LANGUAGES C CXX)

enable_testing()

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

add_library(esp_cockpit_stub STATIC
    "${REPO_ROOT}/src/core/esp_cockpit_core.c"
    "${REPO_ROOT}/src/transport/esp_cockpit_transport.c"
    "${REPO_ROOT}/src/rpc/esp_cockpit_rpc.c"
    "${REPO_ROOT}/src/security/esp_cockpit_security.c"
    "${REPO_ROOT}/src/webui/esp_cockpit_webui.c"
    "${REPO_ROOT}/src/sub/esp_cockpit_sub.c"
)

target_include_directories(esp_cockpit_stub
    PUBLIC
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
    PRIVATE
        "${REPO_ROOT}/src"
)

target_compile_options(esp_cockpit_stub PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror
)

include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)

add_executable(test_api_c "${CMAKE_CURRENT_LIST_DIR}/test_api_c.c")
target_link_libraries(test_api_c PRIVATE esp_cockpit_stub)
target_compile_options(test_api_c PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror
)
add_test(NAME api_c_gnu17 COMMAND test_api_c)

check_c_compiler_flag("-std=gnu23" HAS_C_GNU23)
if(HAS_C_GNU23)
    add_executable(test_api_c_gnu23 "${CMAKE_CURRENT_LIST_DIR}/test_api_c.c")
    target_link_libraries(test_api_c_gnu23 PRIVATE esp_cockpit_stub)
    target_compile_options(test_api_c_gnu23 PRIVATE
        -std=gnu23 -Wall -Wextra -Wpedantic -Werror
    )
    add_test(NAME api_c_gnu23 COMMAND test_api_c_gnu23)
else()
    message(STATUS "Compiler does not support -std=gnu23; skipping api_c_gnu23 test")
endif()

add_executable(test_api_cpp "${CMAKE_CURRENT_LIST_DIR}/test_api_cpp.cpp")
target_link_libraries(test_api_cpp PRIVATE esp_cockpit_stub)
target_compile_options(test_api_cpp PRIVATE
    -std=gnu++20 -Wall -Wextra -Wpedantic -Werror
)
add_test(NAME api_cpp_gnu20 COMMAND test_api_cpp)

check_cxx_compiler_flag("-std=gnu++26" HAS_CXX_GNU26)
if(HAS_CXX_GNU26)
    add_executable(test_api_cpp_gnu26 "${CMAKE_CURRENT_LIST_DIR}/test_api_cpp.cpp")
    target_link_libraries(test_api_cpp_gnu26 PRIVATE esp_cockpit_stub)
    target_compile_options(test_api_cpp_gnu26 PRIVATE
        -std=gnu++26 -Wall -Wextra -Wpedantic -Werror
    )
    add_test(NAME api_cpp_gnu26 COMMAND test_api_cpp_gnu26)
else()
    message(STATUS "Compiler does not support -std=gnu++26; skipping api_cpp_gnu26 test")
endif()

add_test(
    NAME webui_embed_cmake
    COMMAND "${CMAKE_COMMAND}"
        "-DREPO_ROOT=${REPO_ROOT}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/webui_embed_test"
        -P "${CMAKE_CURRENT_LIST_DIR}/test_webui_embed.cmake"
)

find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(
    NAME pack_webui_py
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_pack_webui.py"
)
