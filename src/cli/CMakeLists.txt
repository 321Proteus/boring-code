add_executable(BoringCodeCLI
    main.cpp
    commands.hpp
    view.cpp view.hpp
)
target_link_libraries(BoringCodeCLI PRIVATE BoringCodeSession)
set_target_properties(BoringCodeCLI PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/..)
