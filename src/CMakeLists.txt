find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

if(WIN32)
    find_package(capstone CONFIG REQUIRED)
    set(CAPSTONE_TARGET capstone::capstone)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CAPSTONE REQUIRED IMPORTED_TARGET capstone)
    set(CAPSTONE_TARGET PkgConfig::CAPSTONE)
endif()

set(CMAKE_CXX_STANDARD 17)

add_subdirectory(format)
add_subdirectory(util)
add_subdirectory(model)
add_subdirectory(loader)
add_subdirectory(binary)
add_subdirectory(analysis)
add_subdirectory(project)
add_subdirectory(cli)
add_subdirectory(mcp)

if (CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_subdirectory(gui)
endif()

add_subdirectory(tools)
