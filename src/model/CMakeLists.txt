add_library(BoringCodeModel STATIC
    address.hpp
    database.cpp database.hpp
    object.cpp object.hpp
    syscall.hpp
    system_module.hpp
    trace.cpp trace.hpp
    view.hpp
)
target_link_libraries(BoringCodeModel PUBLIC BoringCodeFormat BoringCodeUtil)
