# The built-in rules are compiled in as a string
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/builtin.rules BC_BUILTIN_RULES)
configure_file(builtin_rules.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/generated/analysis/builtin_rules.hpp @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/builtin.rules)

add_library(BoringCodeAnalysis STATIC
    featured.cpp featured.hpp
    lookup.cpp lookup.hpp
    rules.cpp rules.hpp
)
target_include_directories(BoringCodeAnalysis PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(BoringCodeAnalysis PUBLIC BoringCodeBinary Threads::Threads)

add_subdirectory(simplify)
