add_library(BoringCodeUtil STATIC
    file_type.cpp file_type.hpp
    hash.cpp hash.hpp
    overload.hpp
)
target_include_directories(BoringCodeUtil PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(BoringCodeUtil PUBLIC ZLIB::ZLIB)
