add_executable(tlsrun tlsrun.c)
target_compile_definitions(tlsrun PRIVATE WINDOWS X86_32 DR_DO_NOT_DEFINE_bool)
target_include_directories(tlsrun PRIVATE ${DR_EXT}/../include)
target_link_libraries(tlsrun PRIVATE drinjectlib drconfiglib)

set_target_properties(tlsrun PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)

# tlsrun needs the DynamoRIO DLLs next to it
add_custom_command(TARGET tlsrun POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:drinjectlib> $<TARGET_FILE:drconfiglib> $<TARGET_FILE_DIR:tlsrun>)

add_executable(tls_sample tls_sample.c)
set_target_properties(tls_sample PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
target_link_options(tls_sample PRIVATE /DYNAMICBASE:NO /FIXED /INCREMENTAL:NO)
