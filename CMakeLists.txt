cmake_minimum_required(VERSION 3.16)

project(LocalDrop
    VERSION 0.1.0
    DESCRIPTION "LocalDrop & ClipSync - LAN file and clipboard sync"
    LANGUAGES C)

# ---------------------------------------------------------------------------
# Dil standardı
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Seçenekler
# ---------------------------------------------------------------------------
option(LD_BUILD_TESTS      "Birim testlerini derle"                 ON)
option(LD_WARNINGS_AS_ERRORS "Uyarıları hata olarak ele al"         OFF)
option(LD_ENABLE_SANITIZERS "ASan/UBSan ile derle (GCC/Clang)"      OFF)

# ---------------------------------------------------------------------------
# Derleyici uyarıları (ortak arayüz hedefi)
# ---------------------------------------------------------------------------
add_library(ld_warnings INTERFACE)
if(MSVC)
    target_compile_options(ld_warnings INTERFACE /W4 /utf-8)
    target_compile_definitions(ld_warnings INTERFACE
        _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
    if(LD_WARNINGS_AS_ERRORS)
        target_compile_options(ld_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(ld_warnings INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
        -Wstrict-prototypes -Wmissing-prototypes)
    if(LD_WARNINGS_AS_ERRORS)
        target_compile_options(ld_warnings INTERFACE -Werror)
    endif()
    if(LD_ENABLE_SANITIZERS)
        target_compile_options(ld_warnings INTERFACE
            -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_link_options(ld_warnings INTERFACE -fsanitize=address,undefined)
    endif()
endif()

# ---------------------------------------------------------------------------
# Platform seçimi (bkz. docs/ARCHITECTURE.md)
# Platforma özel kaynaklar #ifdef yığını yerine derleme zamanında,
# dosya düzeyinde seçilir: src/platform/{win32,posix,macos,linux}/
# ---------------------------------------------------------------------------
if(WIN32)
    set(LD_PLATFORM "win32")
elseif(APPLE)
    set(LD_PLATFORM "macos")
elseif(UNIX)
    set(LD_PLATFORM "linux")
else()
    message(FATAL_ERROR "Desteklenmeyen platform")
endif()
message(STATUS "LocalDrop platform: ${LD_PLATFORM}")

# ---------------------------------------------------------------------------
# Hedefler
#
#   ld_core      (STATIC) : src/core/*          -> protokol, crc32, sha256
#   ld_platform  (STATIC) : src/platform/*      -> ws2_32 / Threads::Threads
#   ld_net       (STATIC) : src/net/*           -> discovery (UDP), transfer (TCP)
#   ld_clipboard (STATIC) : src/clipboard/*     -> ClipSync dedup + motor
#   localdrop    (EXE)    : src/app/main.c
#   tests/                : CTest ile birim testleri
# ---------------------------------------------------------------------------

add_library(ld_core STATIC
    src/core/crc32.c
    src/core/sha256.c
    src/core/protocol.c)
target_include_directories(ld_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(ld_core PRIVATE ld_warnings)

# Platform katmanı: dosya düzeyinde seçim (bkz. docs/ARCHITECTURE.md §2)
if(WIN32)
    add_library(ld_platform STATIC
        src/platform/win32/net.c
        src/platform/win32/sys.c
        src/platform/win32/file.c
        src/platform/win32/clip.c)
    # Windows 7+ API'leri (inet_pton, GetTickCount64, SRWLOCK)
    target_compile_definitions(ld_platform PUBLIC _WIN32_WINNT=0x0601)
    target_link_libraries(ld_platform PUBLIC ws2_32 iphlpapi bcrypt shell32 user32)
else()
    find_package(Threads REQUIRED)
    add_library(ld_platform STATIC
        src/platform/posix/net.c
        src/platform/posix/sys.c
        src/platform/posix/file.c
        src/platform/posix/clip.c)
    target_link_libraries(ld_platform PUBLIC Threads::Threads)
endif()
target_include_directories(ld_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(ld_platform PRIVATE ld_warnings)

add_library(ld_util STATIC
    src/util/queue.c
    src/util/approval.c)
target_link_libraries(ld_util PUBLIC ld_core ld_platform PRIVATE ld_warnings)

add_library(ld_net STATIC
    src/net/conn.c
    src/net/discovery.c
    src/net/server.c
    src/net/transfer.c)
target_link_libraries(ld_net PUBLIC ld_core ld_platform ld_util PRIVATE ld_warnings)

# ClipSync: dedup (saf mantık) + motor (izleyici iş parçacığı, eşlere gönderim)
add_library(ld_clipboard STATIC
    src/clipboard/dedup.c
    src/clipboard/clipsync.c)
target_link_libraries(ld_clipboard PUBLIC ld_net ld_core ld_platform PRIVATE ld_warnings)

add_executable(localdrop src/app/main.c)
target_link_libraries(localdrop PRIVATE ld_clipboard ld_net ld_warnings)

if(LD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
