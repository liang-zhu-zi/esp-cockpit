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

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Split portable core logic from target-only transport adapters.
set(ESP_COCKPIT_PORTABLE_SRCS
    "${REPO_ROOT}/src/core/esp_cockpit_core.c"
    "${REPO_ROOT}/src/core/esp_cockpit_osal.c"
    "${REPO_ROOT}/src/core/esp_cockpit_value.c"
    "${REPO_ROOT}/src/transport/esp_cockpit_transport_logic.c"
    "${REPO_ROOT}/src/rpc/esp_cockpit_json_scan.c"
    "${REPO_ROOT}/src/rpc/esp_cockpit_rpc.c"
    "${REPO_ROOT}/src/rpc/esp_cockpit_rpc_dispatch.c"
    "${REPO_ROOT}/src/security/esp_cockpit_crypto.c"
    "${REPO_ROOT}/src/security/esp_cockpit_kdf.c"
    "${REPO_ROOT}/src/security/esp_cockpit_pki.c"
    "${REPO_ROOT}/src/security/esp_cockpit_store_nvs.c"
    "${REPO_ROOT}/src/security/esp_cockpit_ecwp.c"
    "${REPO_ROOT}/src/security/esp_cockpit_audit.c"
    "${REPO_ROOT}/src/security/esp_cockpit_session.c"
    "${REPO_ROOT}/src/security/esp_cockpit_security.c"
    "${REPO_ROOT}/src/webui/esp_cockpit_fextra.c"
    "${REPO_ROOT}/src/webui/esp_cockpit_webui.c"
    "${REPO_ROOT}/src/sub/esp_cockpit_sub.c"
)

set(ESP_COCKPIT_TRANSPORT_SRCS
    "${REPO_ROOT}/src/transport/esp_cockpit_transport.c"
)

# Vendored Unity library (compile without -Werror to avoid modifying third-party source).
add_library(unity STATIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/unity/unity.c"
)
target_include_directories(unity PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/unity"
)
target_compile_options(unity PRIVATE ${ESP_COCKPIT_SAN_FLAGS})
target_link_options(unity PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

# Vendored cJSON matching espressif/cjson ^1.7.19 (compile without -Werror).
add_library(cjson STATIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/cjson/cJSON.c"
)
target_include_directories(cjson PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/third_party/cjson"
)
target_compile_options(cjson PRIVATE ${ESP_COCKPIT_SAN_FLAGS})
target_link_options(cjson PUBLIC ${ESP_COCKPIT_SAN_FLAGS})

# Helper to build consistent host static libraries with all required dependencies.
function(esp_cockpit_add_host_lib target_name c_std)
    add_library(${target_name} STATIC ${ARGN})
    target_include_directories(${target_name}
        PUBLIC
            "${REPO_ROOT}/include"
            "${CMAKE_CURRENT_LIST_DIR}/stubs"
        PRIVATE
            "${REPO_ROOT}/src"
    )
    target_compile_options(${target_name} PRIVATE
        "-std=${c_std}" -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
    )
    target_link_libraries(${target_name} PUBLIC
        cjson
        ZLIB::ZLIB
        OpenSSL::Crypto
        Threads::Threads
        m
    )
    target_link_options(${target_name} PUBLIC ${ESP_COCKPIT_SAN_FLAGS})
endfunction()

esp_cockpit_add_host_lib(esp_cockpit_stub gnu17 ${ESP_COCKPIT_PORTABLE_SRCS} ${ESP_COCKPIT_TRANSPORT_SRCS})

esp_cockpit_add_host_lib(esp_cockpit_stub_fi gnu17
    ${ESP_COCKPIT_PORTABLE_SRCS}
    ${ESP_COCKPIT_TRANSPORT_SRCS}
    "${REPO_ROOT}/src/core/esp_cockpit_fi.c"
)
target_compile_definitions(esp_cockpit_stub_fi PUBLIC
    CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=1
)
target_include_directories(esp_cockpit_stub_fi PRIVATE "${REPO_ROOT}/test/include")

esp_cockpit_add_host_lib(esp_cockpit_stub_trimmed gnu17 ${ESP_COCKPIT_PORTABLE_SRCS} ${ESP_COCKPIT_TRANSPORT_SRCS})
target_compile_definitions(esp_cockpit_stub_trimmed PRIVATE
    CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT=0
    CONFIG_ESP_COCKPIT_ENABLE_SECURITY_AUDIT=0
    CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP=0
    CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI=0
)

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

# Mock transactional store helper for FI-05 tests.
add_library(cockpit_mock_store STATIC "${CMAKE_CURRENT_LIST_DIR}/mock_store.c")
target_include_directories(cockpit_mock_store
    PUBLIC "${CMAKE_CURRENT_LIST_DIR}"
    PRIVATE "${REPO_ROOT}/src" "${CMAKE_CURRENT_LIST_DIR}/stubs"
)
target_compile_options(cockpit_mock_store PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)

# C17/C23/C++20/C++26 API compatibility tests.
add_executable(test_api_c "${CMAKE_CURRENT_LIST_DIR}/test_api_c.c")
target_link_libraries(test_api_c PRIVATE esp_cockpit_stub)
target_compile_options(test_api_c PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME api_c_gnu17 COMMAND test_api_c)

check_c_compiler_flag("-std=gnu23" HAS_C_GNU23)
if(HAS_C_GNU23)
    esp_cockpit_add_host_lib(esp_cockpit_stub_gnu23 gnu23 ${ESP_COCKPIT_PORTABLE_SRCS} ${ESP_COCKPIT_TRANSPORT_SRCS})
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

# Unity L1 unit test suites.
function(esp_cockpit_add_unity_test test_name src_file)
    add_executable(${test_name} "${CMAKE_CURRENT_LIST_DIR}/${src_file}")
    target_link_libraries(${test_name} PRIVATE
        esp_cockpit_stub_fi
        esp_cockpit_ecwp_host
        cockpit_mock_store
        unity
    )
    target_include_directories(${test_name} PRIVATE
        "${REPO_ROOT}/src"
        "${REPO_ROOT}/test/include"
        "${CMAKE_CURRENT_LIST_DIR}"
    )
    target_compile_options(${test_name} PRIVATE
        -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
    )
    add_test(NAME ${test_name} COMMAND ${test_name})
endfunction()

esp_cockpit_add_unity_test(test_unit_unity test_unit_unity.c)
esp_cockpit_add_unity_test(test_core_unit test_core_unit.c)
esp_cockpit_add_unity_test(test_rpc_unit test_rpc_unit.c)
esp_cockpit_add_unity_test(test_datamodel_unit test_datamodel_unit.c)
esp_cockpit_add_unity_test(test_webui_unit test_webui_unit.c)
target_compile_definitions(test_webui_unit PRIVATE
    ESP_COCKPIT_REPO_ROOT="${REPO_ROOT}"
)
esp_cockpit_add_unity_test(test_security_unit test_security_unit.c)
esp_cockpit_add_unity_test(test_sub_unit test_sub_unit.c)
esp_cockpit_add_unity_test(test_pki_kdf_unit test_pki_kdf_unit.c)
esp_cockpit_add_unity_test(test_transport_unit test_transport_unit.c)

add_executable(test_trimmed_c "${CMAKE_CURRENT_LIST_DIR}/test_trimmed_c.c")
target_link_libraries(test_trimmed_c PRIVATE esp_cockpit_stub_trimmed unity)
target_include_directories(test_trimmed_c PRIVATE "${REPO_ROOT}/src")
target_compile_options(test_trimmed_c PRIVATE
    -std=gnu17 -Wall -Wextra -Wpedantic -Werror ${ESP_COCKPIT_SAN_FLAGS}
)
add_test(NAME trimmed_config_unity COMMAND test_trimmed_c)

# Pure CMake validator tests for cmake/webui_embed.cmake.
add_test(
    NAME webui_embed_cmake
    COMMAND "${CMAKE_COMMAND}"
        "-DREPO_ROOT=${REPO_ROOT}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/webui_embed_test"
        -P "${CMAKE_CURRENT_LIST_DIR}/test_webui_embed.cmake"
)

# Python packaging tool unit tests (checks stdlib-only unsigned mode and default bundle consistency).
add_test(
    NAME pack_webui_py
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_pack_webui.py"
)

# Python ECWP v1 weak password generator unit tests.
add_test(
    NAME gen_weak_passwords_py
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/test_gen_weak_passwords.py"
)
