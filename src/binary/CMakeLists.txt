add_library(BoringCodeBinary STATIC
    direct.cpp direct.hpp
    provider.cpp provider.hpp
)
target_link_libraries(BoringCodeBinary PUBLIC BoringCodeModel ${CAPSTONE_TARGET} PRIVATE ZLIB::ZLIB)
