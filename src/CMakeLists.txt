find_package(ZLIB REQUIRED)

if(WIN32)
    find_package(capstone CONFIG REQUIRED)
    set(CAPSTONE_TARGET capstone::capstone)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CAPSTONE REQUIRED IMPORTED_TARGET capstone)
    set(CAPSTONE_TARGET PkgConfig::CAPSTONE)
endif()

set(CMAKE_CXX_STANDARD 17)

set(CORE_SOURCES
    core/address.hpp
    core/database.cpp
    core/database.hpp
    core/format.h
    core/util/hash.cpp

    core/loader.cpp
    core/loader.hpp
    core/object.cpp
    core/object.hpp
    core/overload.hpp
    core/syscall.hpp

    core/view.hpp
    
    data/provider.hpp
    data/provider.cpp
    data/featured.hpp
    data/featured.cpp
    data/lookup.hpp
    data/lookup.cpp
)

set(APP_COMMON_SOURCES
    data/session.hpp
)

set(APP_CLI_SOURCES
    cli/main.cpp
    cli/commands.hpp

    cli/view.cpp
    cli/view.hpp
)

set(APP_PROVIDER_DIRECT providers/direct.hpp providers/direct.cpp)

add_library(BoringCodeCore STATIC ${CORE_SOURCES})
add_library(BoringCodeAppCommon INTERFACE)
add_library(BoringCodeDirect STATIC ${APP_PROVIDER_DIRECT})

target_link_libraries(BoringCodeCore PUBLIC ${CAPSTONE_TARGET} ZLIB::ZLIB)
target_include_directories(BoringCodeCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(BoringCodeDirect PUBLIC BoringCodeCore)

target_link_libraries(BoringCodeAppCommon INTERFACE BoringCodeDirect)

add_executable(BoringCodeCLI ${APP_CLI_SOURCES})
target_link_libraries(BoringCodeCLI PRIVATE BoringCodeAppCommon)

add_subdirectory(analysis)

if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_subdirectory(gui)
endif()

add_subdirectory(tools)