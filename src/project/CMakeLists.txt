# Everything an application front end needs
add_library(BoringCodeSession INTERFACE)
target_sources(BoringCodeSession INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/session.hpp)
target_link_libraries(BoringCodeSession INTERFACE BoringCodeLoader BoringCodeBinary BoringCodeAnalysis BoringCodeSimplify)
