cmake_minimum_required(VERSION 3.14)
project(BioEntryController LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR
        "in-source builds are not allowed\ncreate a separate build directory and run cmake from there:\nmkdir build&&cd build && cmake .. -DCMAKE_BUILD_TYPE=Release"
    )
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fdiagnostics-color=always")

set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0 -DDEBUG -Wall -Wextra -Wpedantic")

include_directories(
    ./include
    ./include/BSCommon
    /usr/local/include
)

find_package(PkgConfig REQUIRED)
pkg_check_modules(JPEG REQUIRED libjpeg)
include_directories(${JPEG_INCLUDE_DIRS})

file(GLOB SOURCES *.cpp)

add_executable(BioEntryController ${SOURCES})

set_target_properties(BioEntryController PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_link_directories(BioEntryController PRIVATE
    ./lib
    /usr/local/lib64
    /usr/local/lib
)

target_link_libraries(BioEntryController PRIVATE
    BS_SDK_V2
    drogon
    trantor
    jsoncpp
    ssl
    crypto
    pthread
    dl
    pqxx
    pq
    ${JPEG_LIBRARIES}
)

target_link_options(BioEntryController PRIVATE
    "LINKER:-rpath=\$ORIGIN/../bin"
    "LINKER:-rpath=/usr/local/lib64"
)