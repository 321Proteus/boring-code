find_package(nlohmann_json 3.2.0 REQUIRED)

# The tools and the protocol, apart from where the messages come from
add_library(BoringCodeMcp STATIC server.cpp server.hpp)
target_link_libraries(BoringCodeMcp PUBLIC BoringCodeSession nlohmann_json::nlohmann_json)

add_executable(BoringCodeMCP main.cpp)
target_link_libraries(BoringCodeMCP PRIVATE BoringCodeMcp)
set_target_properties(BoringCodeMCP PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/..)
