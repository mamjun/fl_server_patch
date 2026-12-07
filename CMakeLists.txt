cmake_minimum_required(VERSION 3.16)
project(fl_server_patch VERSION 0.5.0 LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$"
   OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "This module supports Linux x86-64 only.")
endif()

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR "Build with GCC or Clang (x86 CET compiler support required).")
endif()

set(FL_PATCH_REVISION "" CACHE STRING "Source Git revision for exported trees (hex SHA, optionally .dirty)")
set(version_source "${CMAKE_CURRENT_BINARY_DIR}/fl_patch_version.cpp")
# Check Git even on incremental builds. configure_file rewrites only changed output.
add_custom_target(fl_patch_version
    COMMAND "${CMAKE_COMMAND}"
        "-DRELEASE_VERSION=${PROJECT_VERSION}"
        "-DREVISION=${FL_PATCH_REVISION}"
        "-DOUTPUT=${version_source}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/src/build_version.cmake"
    BYPRODUCTS "${version_source}"
    VERBATIM)

set(metadata_source "${CMAKE_CURRENT_BINARY_DIR}/fl_patch_metadata.cpp")
add_custom_command(OUTPUT "${metadata_source}"
    COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${metadata_source}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/src/build_metadata.cmake"
    DEPENDS fl_server_patch.schema.json fl_server_patch.conf
        src/build_metadata.cmake src/build_metadata.cpp.in
    VERBATIM)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/workshop_manifest.py)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/workshop_manifest.py" WORKSHOP_MANIFEST_SCRIPT)
configure_file(src/workshop_manifest_script.hpp.in workshop_manifest_script.hpp @ONLY)

add_library(fl_server_patch SHARED
    "${version_source}"
    "${metadata_source}"
    src/shard_rpc_filter.cpp
    src/shard_rpc_routing.cpp
    src/frame_idle_gc.cpp
    src/memory_lock.cpp
    src/cpu_affinity.cpp
    src/cpu_affinity_config.cpp
    src/cpu_isolation.cpp
    src/rpc_locator.cpp
    src/patch_locator.cpp
    src/patch_locator_cache.cpp
    src/scan_catalog.cpp
    src/raknet_wrapper.cpp
    src/migration_direct.cpp
    src/migration_arrival_save.cpp
    src/workshop_manifest.cpp
    src/workshop_updates.cpp
    src/workshop_download.cpp
    src/steam_cm.cpp
    src/steam_cm_directory.cpp
    src/klei_http_proxy.cpp
    src/queryserver_patch.cpp
    src/sync_patch.cpp
    src/sync_clean_patch.cpp
    src/sleepers.cpp
    src/sleepers_reference_check.cpp
    src/sleepers_patch.cpp
    src/sync_search.cpp
    src/sync_locator.cpp
    src/sync_query.cpp
    src/netvar_dirty.cpp
    src/netvar_dirty_patch.cpp
    src/find_entities_patch.cpp
    src/find_entities_locator.cpp
    src/find_entities_query.cpp
    src/find_entities_sort.cpp
    src/find_entity_by.cpp
    src/find_entity_by_patch.cpp
    src/animation_cache.cpp
    src/cache_coordinator.cpp
    src/shared_cache_storage.cpp
    src/resource_path_index.cpp
    src/native_path_cache.cpp
    src/refused_path_log.cpp
    src/rpc_sender_details.cpp
    src/animation_cache_patch.cpp
    src/animation_snapshot.cpp
    src/animation_numa.cpp
    src/resource_buffer.cpp
    src/startup_resources.cpp
    src/startup_lua.cpp
    src/install_log.cpp
    src/startup_identity.cpp
    src/lua_bytecode_cache.cpp
    src/lua_source_transform.cpp
    src/po_cache.cpp
    src/po_cache_storage.cpp
    src/patch_config.cpp)
add_dependencies(fl_server_patch fl_patch_version)
target_include_directories(fl_server_patch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(fl_server_patch PRIVATE cxx_std_17)
target_compile_definitions(fl_server_patch PRIVATE _GNU_SOURCE)
# Diagnostics are compiled in only for Debug, including multi-config generators.
# RelWithDebInfo retains symbols but uses the production behavior.
target_compile_definitions(fl_server_patch PRIVATE
    FL_SERVER_PATCH_DIAGNOSTICS=$<IF:$<CONFIG:Debug>,1,0>)
target_compile_options(fl_server_patch PRIVATE
    -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti -fcf-protection=full)
# Query filtering and cached sort keys follow native scalar SSE float operations.
set_source_files_properties(src/find_entities_sort.cpp src/find_entity_by.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off;-mfpmath=sse;-msse2")
set_target_properties(fl_server_patch PROPERTIES
    PREFIX ""
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
# The game's entry continues to point into this module until process exit.
target_link_options(fl_server_patch PRIVATE
    "LINKER:--undefined=fl_patch_build_version"
    "LINKER:--undefined=fl_patch_metadata"
    "LINKER:-z,nodelete" "LINKER:-z,noexecstack" "LINKER:-z,relro" "LINKER:-z,now")
find_package(Threads REQUIRED)
target_link_libraries(fl_server_patch PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)

# Build explicitly for a diagnostic shard. There is no link dependency from the patch.
add_library(fl_lua_heap_probe MODULE EXCLUDE_FROM_ALL src/lua_heap_probe.cpp)
target_compile_features(fl_lua_heap_probe PRIVATE cxx_std_17)
target_compile_definitions(fl_lua_heap_probe PRIVATE FL_BUILD_HEAP_PROBE _GNU_SOURCE)
target_compile_options(fl_lua_heap_probe PRIVATE -Wall -Wextra -Wpedantic -fcf-protection=full)
set_target_properties(fl_lua_heap_probe PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)
target_link_libraries(fl_lua_heap_probe PRIVATE ${CMAKE_DL_LIBS})
