set(TRITON_ROOT "" CACHE PATH "Triton source folder with a build/ inside it. Empty: use the installed Triton")

unset(TRITON_LIBRARY CACHE)
unset(TRITON_INCLUDE_DIR CACHE)
unset(TRITON_CONFIG_DIR CACHE)
unset(BC_TRITON_LINKS CACHE)

if(TRITON_ROOT)
    find_library(TRITON_LIBRARY triton PATHS ${TRITON_ROOT}/build/src/libtriton NO_DEFAULT_PATH)
    find_path(TRITON_INCLUDE_DIR triton/context.hpp PATHS ${TRITON_ROOT}/src/libtriton/includes NO_DEFAULT_PATH)
    find_path(TRITON_CONFIG_DIR triton/config.hpp PATHS ${TRITON_ROOT}/build/src/libtriton/includes NO_DEFAULT_PATH)
else()
    find_library(TRITON_LIBRARY triton)
    find_path(TRITON_INCLUDE_DIR triton/context.hpp)
    find_path(TRITON_CONFIG_DIR triton/config.hpp)
endif()

if(TRITON_LIBRARY AND TRITON_INCLUDE_DIR AND TRITON_CONFIG_DIR)
    # A Triton left over from before a system upgrade is found but does not link
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES ${TRITON_INCLUDE_DIR} ${TRITON_CONFIG_DIR})
    set(CMAKE_REQUIRED_LIBRARIES ${TRITON_LIBRARY})
    check_cxx_source_compiles("
        #include <triton/context.hpp>
        int main() { triton::Context ctx(triton::arch::ARCH_X86); return 0; }
    " BC_TRITON_LINKS)
endif()

if(BC_TRITON_LINKS)
    message(STATUS "Code analysis: using ${TRITON_LIBRARY}")
    add_library(BoringCodeSimplify STATIC simplifier.hpp simplifier.cpp printer.hpp printer.cpp)
    target_include_directories(BoringCodeSimplify PRIVATE ${TRITON_INCLUDE_DIR} ${TRITON_CONFIG_DIR})
    target_link_libraries(BoringCodeSimplify PRIVATE ${TRITON_LIBRARY})
else()
    message(STATUS "Code analysis: no usable Triton, building without it (see TRITON_ROOT)")
    add_library(BoringCodeSimplify STATIC simplifier.hpp simplifier_stub.cpp)
endif()

target_link_libraries(BoringCodeSimplify PUBLIC BoringCodeAnalysis)
