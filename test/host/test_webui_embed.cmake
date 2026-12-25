cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED REPO_ROOT OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "REPO_ROOT and WORK_DIR must be defined")
endif()

include("${REPO_ROOT}/cmake/webui_embed.cmake")

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# Positive case: validate default assets/webui_default.gz
set(OUT_GZ "${WORK_DIR}/webui_embedded.gz")
esp_cockpit_prepare_embedded_webui("${REPO_ROOT}" "${REPO_ROOT}" "${OUT_GZ}")
if(NOT EXISTS "${OUT_GZ}")
    message(FATAL_ERROR "Expected output bundle was not created: ${OUT_GZ}")
endif()

# Create fixture script for negative subprocess calls
file(WRITE "${WORK_DIR}/run_case.cmake" [=[
include("${REPO_ROOT}/cmake/webui_embed.cmake")
set(ESP_COCKPIT_CUSTOM_WEBUI_GZ "${CUSTOM_PATH}")
esp_cockpit_prepare_embedded_webui("${REPO_ROOT}" "${REPO_ROOT}" "${OUT_GZ}")
]=])

# Copy default gz to generate mutated fixtures using Python stdlib
if(NOT DEFINED PYTHON3_EXECUTABLE OR "${PYTHON3_EXECUTABLE}" STREQUAL "")
    set(PYTHON3_EXECUTABLE "python3")
endif()
execute_process(
    COMMAND "${PYTHON3_EXECUTABLE}" -c [=[
from pathlib import Path
import struct, sys
work = Path(sys.argv[1])
repo = Path(sys.argv[2])
orig = (repo / "assets" / "webui_default.gz").read_bytes()
(work / "not_gzip.gz").write_bytes(b"X" * 200)
# Valid gzip without FEXTRA flag
plain_gz = struct.pack("<2sBBIBB", bytes([0x1F, 0x8B]), 8, 0, 0, 2, 0xFF) + b"\x00" * 160
(work / "no_fextra.gz").write_bytes(plain_gz)
# Mutate ECUI magic to XXXX
bad_magic = bytearray(orig)
bad_magic[16:20] = b"XXXX"
(work / "bad_ecui.gz").write_bytes(bytes(bad_magic))
# Mutate protocol_major to 2
bad_major = bytearray(orig)
struct.pack_into("<H", bad_major, 20, 2)
(work / "bad_major.gz").write_bytes(bytes(bad_major))
# Mutate bundle_version to 0
bad_version = bytearray(orig)
struct.pack_into("<I", bad_version, 22, 0)
(work / "bad_version.gz").write_bytes(bytes(bad_version))
]=] "${WORK_DIR}" "${REPO_ROOT}"
    RESULT_VARIABLE _py_res
)
if(NOT _py_res EQUAL 0)
    message(FATAL_ERROR "Failed to generate negative fixtures")
endif()

foreach(_case_pair
    "missing|${WORK_DIR}/does_not_exist.gz"
    "not_gzip|${WORK_DIR}/not_gzip.gz"
    "no_fextra|${WORK_DIR}/no_fextra.gz"
    "bad_ecui|${WORK_DIR}/bad_ecui.gz"
    "bad_major|${WORK_DIR}/bad_major.gz"
    "bad_version|${WORK_DIR}/bad_version.gz"
)
    string(REPLACE "|" ";" _parts "${_case_pair}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _path)
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DREPO_ROOT=${REPO_ROOT}"
            "-DCUSTOM_PATH=${_path}"
            "-DOUT_GZ=${WORK_DIR}/out_${_name}.gz"
            -P "${WORK_DIR}/run_case.cmake"
        RESULT_VARIABLE _res
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(_res EQUAL 0)
        message(FATAL_ERROR "Negative case '${_name}' unexpectedly succeeded")
    endif()
    message(STATUS "PASS negative case: ${_name}")
endforeach()

message(STATUS "test_webui_embed: PASS")
