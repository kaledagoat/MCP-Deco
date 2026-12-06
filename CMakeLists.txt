cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(DecoMCP VERSION 1.0.0)

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)

add_library(${PROJECT_NAME} SHARED ${SOURCES})

# Geode's precompiled header includes windows.h, which pulls in the old winsock.h; the HTTP server needs
# winsock2.h first, so that one file is built without the precompiled header.
set_source_files_properties(src/HttpServer.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Header-only helpers: cpp-httplib for the local MCP endpoint, stb_image_write for editor screenshots.
# (DOWNLOAD_ONLY: httplib's own CMake would pull in OpenSSL/zlib if it found them; we want neither.)
CPMAddPackage(NAME httplib GITHUB_REPOSITORY yhirose/cpp-httplib GIT_TAG v0.28.0 DOWNLOAD_ONLY YES)
CPMAddPackage(NAME stb GITHUB_REPOSITORY nothings/stb GIT_TAG aeb69073d7570a481245a665dc17726d68827062 DOWNLOAD_ONLY YES)
target_include_directories(${PROJECT_NAME} PRIVATE ${httplib_SOURCE_DIR} ${stb_SOURCE_DIR})
if (WIN32)
    target_link_libraries(${PROJECT_NAME} ws2_32)
endif()

setup_geode_mod(${PROJECT_NAME})
