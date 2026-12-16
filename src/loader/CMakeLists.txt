add_library(BoringCodeLoader STATIC loader.cpp loader.hpp)
target_link_libraries(BoringCodeLoader PUBLIC BoringCodeModel)
