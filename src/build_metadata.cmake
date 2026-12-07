cmake_minimum_required(VERSION 3.16)

get_filename_component(source_dir "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(READ "${source_dir}/fl_server_patch.schema.json" schema)
file(READ "${source_dir}/fl_server_patch.conf" default_config)
string(LENGTH "${default_config}" config_size)
if(config_size GREATER 131072)
    message(FATAL_ERROR "Patch default_config exceeds 128 KiB")
endif()
# CMake 3.16 has no JSON parser. This maintained input is validated when editing;
# keep the build dependency limited to CMake and enforce the format size limits.
string(STRIP "${schema}" schema)
if(NOT schema MATCHES "^\\[" OR NOT schema MATCHES "\\]$")
    message(FATAL_ERROR "Patch schema must be a JSON array")
endif()
string(REGEX MATCHALL "\"key\"[ \t\r\n]*:" fields "${schema}")
list(LENGTH fields field_count)
if(field_count GREATER 256)
    message(FATAL_ERROR "Patch schema exceeds 256 fields")
endif()

# Preserve UTF-8 bytes and escape JSON string syntax plus every control byte.
string(REPLACE "\\" "\\\\" quoted_config "${default_config}")
string(REPLACE "\"" "\\\"" quoted_config "${quoted_config}")
set(hex_digits "0123456789abcdef")
foreach(code RANGE 1 31)
    string(ASCII ${code} control)
    math(EXPR high "${code} / 16")
    math(EXPR low "${code} % 16")
    string(SUBSTRING "${hex_digits}" ${high} 1 high_hex)
    string(SUBSTRING "${hex_digits}" ${low} 1 low_hex)
    string(REPLACE "${control}" "\\u00${high_hex}${low_hex}" quoted_config "${quoted_config}")
endforeach()
set(metadata "{\"format_version\":1,\"default_config\":\"${quoted_config}\",\"schema\":${schema},\"aliases\":{\"queryserver_unrestricted\":\"url_whitelist_unrestricted\"},\"retired_keys\":[\"startup_crash_fallback\",\"memory_probe\",\"animation_shared_arena\",\"animation_ksm_dedup\"]}")
string(LENGTH "${metadata}" metadata_size)
# The embedded array adds one terminal NUL, included in the 1 MiB section cap.
if(metadata_size GREATER 1048575)
    message(FATAL_ERROR "Patch metadata section exceeds 1 MiB")
endif()

# Numeric bytes avoid source/exec charset conversion and C++ string escaping.
# file(READ HEX) is available in 3.16, unlike string(HEX) and string(JSON).
set(scratch "${OUTPUT}.json.tmp")
file(WRITE "${scratch}" "${metadata}")
file(READ "${scratch}" metadata_hex HEX)
file(REMOVE "${scratch}")
string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," metadata_bytes "${metadata_hex}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/build_metadata.cpp.in" "${OUTPUT}" @ONLY)
