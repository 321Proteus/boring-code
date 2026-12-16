# The trace format, shared by the tracer and the application
add_library(BoringCodeFormat INTERFACE)
target_include_directories(BoringCodeFormat INTERFACE ${PROJECT_SOURCE_DIR}/src)
