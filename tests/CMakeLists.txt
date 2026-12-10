add_executable(test_core test_core.c)
target_link_libraries(test_core PRIVATE ld_core ld_warnings)
add_test(NAME core COMMAND test_core)
