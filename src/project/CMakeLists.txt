find_package(SQLite3 REQUIRED)

# Saving and reopening a project
add_library(BoringCodeProject STATIC project.cpp project.hpp merge.cpp merge.hpp)
target_link_libraries(BoringCodeProject PUBLIC BoringCodeModel BoringCodeBinary BoringCodeLoader)
target_link_libraries(BoringCodeProject PRIVATE SQLite3::SQLite3)

# Everything an application front end needs
add_library(BoringCodeSession INTERFACE)
target_sources(BoringCodeSession INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/session.hpp)
target_link_libraries(BoringCodeSession INTERFACE
    BoringCodeLoader BoringCodeBinary BoringCodeAnalysis BoringCodeSimplify BoringCodeProject)
