# Atrium Enhanced Search indexer static library and Windows service executable.

add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/WX;/permissive-;/utf-8;/DUNICODE;/D_UNICODE>")

add_library(atrium_index STATIC
    volume_store.cpp
    volume_store_paths.cpp
    pinyin_table.cpp
    query_filters.cpp
    query_plan.cpp
    query_match.cpp
    query.cpp
    mft_parser.cpp
    ntfs_volume.cpp
    index_cache.cpp
    usn_journal.cpp
    dir_walker.cpp
    device_notify.cpp
    frecency_store.cpp
    index_protocol.cpp
    volume_manager.cpp
    pipe_server.cpp)

target_include_directories(atrium_index PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(atrium_index PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(atrium_index PUBLIC advapi32 userenv shell32 ole32 psapi version cfgmgr32)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/index_protocol.h")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/index_protocol.h" _atrium_proto_hdr)
string(REGEX MATCH "kIndexerBuild[ \t]*=[ \t]*([0-9]+)" _atrium_build_match "${_atrium_proto_hdr}")
if(NOT CMAKE_MATCH_1)
    message(FATAL_ERROR "Failed to parse kIndexerBuild from index_protocol.h")
endif()
set(ATRIUM_INDEXER_BUILD "${CMAKE_MATCH_1}")
math(EXPR ATRIUM_INDEXER_BUILD_LOW16 "${ATRIUM_INDEXER_BUILD} & 65535")
configure_file(service/indexer.rc.in "${CMAKE_CURRENT_BINARY_DIR}/indexer.rc" @ONLY)

add_executable(atrium_indexer
    service/indexer_log.cpp
    service/service_main.cpp
    service/indexer.manifest
    "${CMAKE_CURRENT_BINARY_DIR}/indexer.rc")
set_target_properties(atrium_indexer PROPERTIES OUTPUT_NAME "AtriumIndexer" RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
target_link_libraries(atrium_indexer PRIVATE atrium_index)
