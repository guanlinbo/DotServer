cmake_minimum_required(VERSION 3.16)

project(DotDesk_Server)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(UWEBSOCKETS_DIR ${CMAKE_SOURCE_DIR}/uWebSockets)
set(USOCKETS_DIR ${UWEBSOCKETS_DIR}/uSockets)

file(GLOB USOCKETS_SOURCES
        ${USOCKETS_DIR}/src/*.c
        ${USOCKETS_DIR}/src/eventing/*.c
        ${USOCKETS_DIR}/src/crypto/*.c
        ${USOCKETS_DIR}/src/crypto/*.cpp
)

add_library(uSockets STATIC
        ${USOCKETS_SOURCES}
)

target_include_directories(uSockets PUBLIC
        ${USOCKETS_DIR}/src
)

target_compile_definitions(uSockets PRIVATE
        LIBUS_USE_OPENSSL
        LIBUS_USE_LIBUV
)

target_link_libraries(uSockets PUBLIC
        ssl
        crypto
        z
        uv
        pthread
)

add_executable(DotDesk_Server
        main.cpp
        Room.h
        Signalingserver.cpp
        Signalingserver.h
)

target_include_directories(DotDesk_Server PRIVATE
        ${UWEBSOCKETS_DIR}/src
        ${USOCKETS_DIR}/src
)

target_link_libraries(DotDesk_Server PRIVATE
        uSockets
)