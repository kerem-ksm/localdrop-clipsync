# Not: Geçici dizin derleme tanımı (-D) olarak değil argüman olarak verilir;
# proje yolundaki '&' gibi karakterler cmd.exe kabuğunda tanımları bozar.
set(LD_TEST_TMPDIR "${CMAKE_CURRENT_BINARY_DIR}/tmp")

add_executable(test_core test_core.c)
target_link_libraries(test_core PRIVATE ld_core ld_warnings)
add_test(NAME core COMMAND test_core)

add_executable(test_platform test_platform.c)
target_link_libraries(test_platform PRIVATE ld_platform ld_core ld_warnings)
add_test(NAME platform COMMAND test_platform "${LD_TEST_TMPDIR}")
