# Not: Geçici dizin derleme tanımı (-D) olarak değil argüman olarak verilir;
# proje yolundaki '&' gibi karakterler cmd.exe kabuğunda tanımları bozar.
set(LD_TEST_TMPDIR "${CMAKE_CURRENT_BINARY_DIR}/tmp")

add_executable(test_core test_core.c)
target_link_libraries(test_core PRIVATE ld_core ld_warnings)
add_test(NAME core COMMAND test_core)

add_executable(test_platform test_platform.c)
target_link_libraries(test_platform PRIVATE ld_platform ld_core ld_warnings)
add_test(NAME platform COMMAND test_platform "${LD_TEST_TMPDIR}")

add_executable(test_discovery test_discovery.c)
target_link_libraries(test_discovery PRIVATE ld_net ld_warnings)
add_test(NAME discovery COMMAND test_discovery)
set_tests_properties(discovery PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

add_executable(test_transfer test_transfer.c)
target_link_libraries(test_transfer PRIVATE ld_net ld_warnings)
add_test(NAME transfer COMMAND test_transfer "${LD_TEST_TMPDIR}")
set_tests_properties(transfer PROPERTIES TIMEOUT 120)

add_executable(test_queue test_queue.c)
target_link_libraries(test_queue PRIVATE ld_util ld_warnings)
add_test(NAME queue COMMAND test_queue)
set_tests_properties(queue PROPERTIES TIMEOUT 60)

add_executable(test_approval test_approval.c)
target_link_libraries(test_approval PRIVATE ld_util ld_warnings)
add_test(NAME approval COMMAND test_approval)
set_tests_properties(approval PROPERTIES TIMEOUT 60)

add_executable(test_server test_server.c)
target_link_libraries(test_server PRIVATE ld_net ld_warnings)
add_test(NAME server COMMAND test_server "${LD_TEST_TMPDIR}")
set_tests_properties(server PROPERTIES TIMEOUT 120)

# Gerçek panoya yazar: yalnız LD_TEST_CLIPBOARD=1 iken çalışır, yoksa SKIP.
add_executable(test_clipboard test_clipboard.c)
target_link_libraries(test_clipboard PRIVATE ld_platform ld_core ld_warnings)
add_test(NAME clipboard COMMAND test_clipboard)
set_tests_properties(clipboard PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

add_executable(test_clip_dedup test_clip_dedup.c)
target_link_libraries(test_clip_dedup PRIVATE ld_clipboard ld_warnings)
add_test(NAME clip_dedup COMMAND test_clip_dedup)

add_executable(test_clipsync test_clipsync.c)
target_link_libraries(test_clipsync PRIVATE ld_clipboard ld_warnings)
add_test(NAME clipsync COMMAND test_clipsync "${LD_TEST_TMPDIR}")
set_tests_properties(clipsync PROPERTIES TIMEOUT 60)

# Gerçek Ctrl+C (Windows: konsol olayı, POSIX: SIGINT) ile temiz kapanış.
add_executable(test_shutdown test_shutdown.c)
target_link_libraries(test_shutdown PRIVATE ld_net ld_warnings)
add_dependencies(test_shutdown localdrop)
add_test(NAME shutdown COMMAND test_shutdown "$<TARGET_FILE:localdrop>" "${LD_TEST_TMPDIR}")
set_tests_properties(shutdown PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
