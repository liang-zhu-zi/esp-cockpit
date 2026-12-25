cmake_minimum_required(VERSION 3.16)
project(esp_cockpit_host_tests LANGUAGES C CXX)

enable_testing()

option(ESP_COCKPIT_HOST_SANITIZERS "Enable ASan and UBSan on host tests" ON)

include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)

set(ESP_COCKPIT_SAN_FLAGS "")
if(ESP_COCKPIT_HOST_SANITIZERS)
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address,undefined")
    check_c_compiler_flag("-fsanitize=address,undefined" HAS_ASAN_UBSAN)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(HAS_ASAN_UBSAN)
        set(ESP_COCKPIT_SAN_FLAGS "-fsanitize=address,undefined" "-fno-omit-frame-pointer")
        message(STATUS "Host sanitizers enabled: ASan + UBSan")
    else()
        message(WARNING "Compiler does not support -fsanitize=address,undefined; continuing without sanitizers")
    endif()
endif()

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

set(ESP_COCKPIT_CORE_SRCS
    "${REPO_ROOT}/src/core/esp_cockpit_core.c"
    "${REPO_ROOT}/src/transport/esp_cockpit_transport.c"
    "${REPO_ROOT}/src/rpc/esp_cockpit_rpc.c"
    "${REPO_ROOT}/src/security/esp_cockpit_security.c"
    "${REPO_ROOT}/src/webui/esp_cockpit_webui.c"
    "${REPO_ROOT}/src/sub/esp_cockpit_sub.c"
)

add_library(esp_cockpit_stub STATIC ${ESP_COCKPIT_CORE_SRCS})
target_include_directories(esp_cockpit_stub
    PUBLIC
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
    PRIVATE
        "${REPO_ROOT}/src"
)
target_compile_options(esp_cockpit_stub PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
target_link_options(esp_cockpit_stub PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Fault-injection enabled library (compiles src/core/esp_cockpit_fi.c only here).
add_library(esp_cockpit_stub_fi STATIC
    ${ESP_COCKPIT_CORE_SRCS}
    "${REPO_ROOT}/src/core/esp_cockpit_fi.c"
)
target_compile_definitions(esp_cockpit_stub_fi PUBLIC
    CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=1
)
target_include_directories(esp_cockpit_stub_fi
    PUBLIC
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
    PRIVATE
        "${REPO_ROOT}/src"
        "${REPO_ROOT}/test/include"
)
target_compile_options(esp_cockpit_stub_fi PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
target_link_libraries(esp_cockpit_stub_fi PUBLIC Threads::Threads)
target_link_options(esp_cockpit_stub_fi PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

# Trimmed library verifying disabled bool Kconfig options are honored cleanly.
add_library(esp_cockpit_stub_trimmed STATIC ${ESP_COCKPIT_CORE_SRCS})
target_compile_definitions(esp_cockpit_stub_trimmed PRIVATE
    CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT=0
    CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT=0
    CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP=0
    CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI=0
)
target_include_directories(esp_cockpit_stub_trimmed
    PUBLIC
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_LIST_DIR}/stubs"
    PRIVATE
        "${REPO_ROOT}/src"
)
target_compile_options(esp_cockpit_stub_trimmed PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
target_link_options(esp_cockpit_stub_trimmed PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

# Vendored Unity library (compile without -Werror to avoid modifying third-party source).
add_library(unity STATIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/unity/unity.c"
)
target_include_directories(unity PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/unity"
)
target_compile_options(unity PRIVATE ${ESP_COCKPIT_SAN_FLAGS})
target_link_options(unity PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

add_executable(test_api_c "${CMAKE_CURRENT_LIST_DIR}/test_api_c.c")
target_link_libraries(test_api_c PRIVATE esp_cockpit_stub)
target_compile_options(test_api_c PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME api_c_gnu17 COMMAND test_api_c)

check_c_compiler_flag("-std=gnu23" HAS_C_GNU23)
if(HAS_C_GNU23)
    add_library(esp_cockpit_stub_gnu23 STATIC ${ESP_COCKPIT_CORE_SRCS})
    target_include_directories(esp_cockpit_stub_gnu23
        PUBLIC
            "${REPO_ROOT}/include"
            "${CMAKE_CURRENT_LIST_DIR}/stubs"
        PRIVATE
            "${REPO_ROOT}/src"
    )
    target_compile_options(esp_cockpit_stub_gnu23 PRIVATE
        -std=gnu23 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
    )
    target_link_options(esp_cockpit_stub_gnu23 PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

    add_executable(test_api_c_gnu23 "${CMAKE_CURRENT_LIST_DIR}/test_api_c.c")
    target_link_libraries(test_api_c_gnu23 PRIVATE esp_cockpit_stub_gnu23)
    target_compile_options(test_api_c_gnu23 PRIVATE
        -std=gnu23 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
    )
    add_test(NAME api_c_gnu23 COMMAND test_api_c_gnu23)
else()
    message(STATUS "Compiler does not support -std=gnu23; skipping api_c_gnu23 test")
endif()

add_executable(test_api_cpp "${CMAKE_CURRENT_LIST_DIR}/test_api_cpp.cpp")
target_link_libraries(test_api_cpp PRIVATE esp_cockpit_stub)
target_compile_options(test_api_cpp PRIVATE
    -std=gnu++20 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME api_cpp_gnu20 COMMAND test_api_cpp)

check_cxx_compiler_flag("-std=gnu++26" HAS_CXX_GNU26)
if(HAS_CXX_GNU26)
    add_executable(test_api_cpp_gnu26 "${CMAKE_CURRENT_LIST_DIR}/test_api_cpp.cpp")
    target_link_libraries(test_api_cpp_gnu26 PRIVATE esp_cockpit_stub)
    target_compile_options(test_api_cpp_gnu26 PRIVATE
        -std=gnu++26 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
    )
    add_test(NAME api_cpp_gnu26 COMMAND test_api_cpp_gnu26)
else()
    message(STATUS "Compiler does not support -std=gnu++26; skipping api_cpp_gnu26 test")
endif()

# Vendored cJSON matching espressif/cjson ^1.7.19 (compile without -Werror).
add_library(cjson STATIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/cjson/cJSON.c"
)
target_include_directories(cjson PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/cjson"
)
target_compile_options(cjson PRIVATE ${ESP_COCKPIT_SAN_FLAGS})
target_link_options(cjson PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

# Generate linkable ECWP v1 table for Linux host L1 tests.
set(HOST_ECWP_C "${CMAKE_CURRENT_BINARY_DIR}/weak_passwords_ecwp_host.c")
add_custom_command(
    OUTPUT "${HOST_ECWP_C}"
    COMMAND "${Python3_EXECUTABLE}" "${REPO_ROOT}/tools/gen_weak_passwords.py"
        --input "${REPO_ROOT}/assets/weak_passwords_default.txt"
        --output-c "${HOST_ECWP_C}"
        --c-symbol esp_cockpit_weak_passwords_ecwp_host
    DEPENDS
        "${REPO_ROOT}/tools/gen_weak_passwords.py"
        "${REPO_ROOT}/assets/weak_passwords_default.txt"
    COMMENT "Generating ECWP v1 host test C array"
)
add_library(esp_cockpit_ecwp_host STATIC "${HOST_ECWP_C}")
target_compile_options(esp_cockpit_ecwp_host PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
target_link_options(esp_cockpit_ecwp_host PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

add_executable(test_unit_unity "${CMAKE_CURRENT_LIST_DIR}/test_unit_unity.c")
target_link_libraries(test_unit_unity PRIVATE
    esp_cockpit_stub_fi
    esp_cockpit_ecwp_host
    unity
    cjson
    ZLIB::ZLIB
    Threads::Threads
)
target_include_directories(test_unit_unity PRIVATE
    "${REPO_ROOT}/src"
    "${REPO_ROOT}/test/include"
)
target_compile_options(test_unit_unity PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME unit_unity_fi COMMAND test_unit_unity)

add_executable(test_trimmed_c "${CMAKE_CURRENT_LIST_DIR}/test_trimmed_c.c")
target_link_libraries(test_trimmed_c PRIVATE esp_cockpit_stub_trimmed unity)
target_compile_options(test_trimmed_c PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME trimmed_config_unity COMMAND test_trimmed_c)

add_test(
    NAME webui_embed_cmake
    COMMAND "${CMAKE_COMMAND}"
        "-DREPO_ROOT=${REPO_ROOT}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/webui_embed_test"
        "-DPYTHON3_EXECUTABLE=${Python3_EXECUTABLE}"
        -P "${CMAKE_CURRENT_LIST_DIR}/test_webui_embed.cmake"
)

add_test(
    NAME pack_webui_py
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_pack_webui.py"
)
add_test(
    NAME gen_weak_passwords_py
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_gen_weak_passwords.py"
)
