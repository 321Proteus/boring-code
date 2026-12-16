cmake_minimum_required(VERSION 3.16)
project(BoringTool C)
set(CMAKE_C_STANDARD 11)

message(STATUS "Pointer size: ${CMAKE_SIZEOF_VOID_P}")

find_package(DynamoRIO REQUIRED)
find_package(DrMemoryFramework REQUIRED)
find_package(ZLIB REQUIRED)

set(TOOL_SOURCES
    main.c main.h
    record.c record.h
    syscall.c syscall.h
    counter.h
)

add_library(boringtool SHARED ${TOOL_SOURCES})

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set_target_properties(boringtool PROPERTIES OUTPUT_NAME "boringtool64")
else()
    set_target_properties(boringtool PROPERTIES OUTPUT_NAME "boringtool")
endif()

target_compile_definitions(boringtool PRIVATE DR_DO_NOT_DEFINE_bool)
target_compile_options(boringtool PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/FIstdbool.h,-includestdbool.h>)

cmake_path(GET DynamoRIO_DIR PARENT_PATH DR_EXT)
cmake_path(APPEND DR_EXT "ext")

target_include_directories(boringtool PRIVATE ${DR_EXT}/include)
target_include_directories(boringtool PRIVATE ${DrMemoryFramework_DIR}/include)
target_link_libraries(boringtool drmgr drreg drx drsyscall ZLIB::ZLIB BoringCodeCore)

configure_DynamoRIO_client(boringtool)

use_DynamoRIO_extension(boringtool drmgr)
use_DynamoRIO_extension(boringtool drreg)
use_DynamoRIO_extension(boringtool drx)
use_DynamoRIO_extension(boringtool drsyscall)

if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    add_subdirectory(experimental)
endif()
