cmake_minimum_required(VERSION 3.21)
project(raven_x C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

include(FetchContent)

set(RAVEN_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    raven
    GIT_REPOSITORY https://github.com/oscar-soirey/Raven.git
    GIT_TAG main
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(raven)

FetchContent_Declare(
    yyjson
    GIT_REPOSITORY https://github.com/ibireme/yyjson.git
    GIT_TAG 0.10.0
    GIT_SHALLOW TRUE
)
set(YYJSON_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(yyjson)

if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/sqlite/sqlite3.c")
    add_library(sqlite3 STATIC "${CMAKE_SOURCE_DIR}/third_party/sqlite/sqlite3.c")
    target_include_directories(sqlite3 PUBLIC "${CMAKE_SOURCE_DIR}/third_party/sqlite")
    target_compile_definitions(sqlite3 PRIVATE
        SQLITE_THREADSAFE=1
        SQLITE_OMIT_LOAD_EXTENSION=1
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    )
else()
    message(FATAL_ERROR "Missing third_party/sqlite/sqlite3.c and sqlite3.h.")
endif()

add_executable(raven_x WIN32
    src/main.c
    src/paths.c
    src/session_dpapi.c
    src/curl_import.c
    src/store.c
    src/http_winhttp.c
    src/tx_id.c
    src/graphql.c
    src/media_cache.c
    src/media_upload.c
)

target_include_directories(raven_x PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(raven_x PRIVATE raven::raven yyjson sqlite3)

if(WIN32)
    target_link_libraries(raven_x PRIVATE winhttp crypt32 bcrypt shell32 ole32 windowscodecs)
    target_compile_definitions(raven_x PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS
    )
endif()

if(MSVC)
    target_compile_options(raven_x PRIVATE /W4 /O2 /utf-8)
    target_link_options(raven_x PRIVATE /ENTRY:mainCRTStartup)
else()
    target_compile_options(raven_x PRIVATE -Wall -Wextra -O2)
endif()

add_custom_command(TARGET raven_x POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/ui" "$<TARGET_FILE_DIR:raven_x>/ui"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/config" "$<TARGET_FILE_DIR:raven_x>/config"
)
