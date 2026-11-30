cmake_minimum_required(VERSION 3.16)

project(CacheProxy
    VERSION 1.0.0
    DESCRIPTION "HTTP caching forward proxy"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Приёмка выполняется на сборке Release (SRS, раздел 3.6).
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(CACHEPROXY_BUILD_TESTS "Build unit tests (GoogleTest)" ON)
option(CACHEPROXY_WERROR "Treat compiler warnings as errors" ON)
set(CACHEPROXY_SANITIZER "" CACHE STRING "Sanitizer: empty, address (ASan+UBSan) or thread (TSan)")
set_property(CACHE CACHEPROXY_SANITIZER PROPERTY STRINGS "" address thread)

# Санитайзеры включаются для всего проекта, включая тесты.
if(CACHEPROXY_SANITIZER STREQUAL "address")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
elseif(CACHEPROXY_SANITIZER STREQUAL "thread")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
elseif(NOT CACHEPROXY_SANITIZER STREQUAL "")
    message(FATAL_ERROR "Unknown CACHEPROXY_SANITIZER='${CACHEPROXY_SANITIZER}' (expected address or thread)")
endif()

# Фаззинг-тесты libFuzzer (NFR-5): только Clang; ядро инструментируется для сбора покрытия.
option(CACHEPROXY_BUILD_FUZZERS "Build libFuzzer targets (Clang only)" OFF)
if(CACHEPROXY_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "CACHEPROXY_BUILD_FUZZERS requires Clang (use the 'fuzz' preset)")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

# Предупреждения подключаются к целям проекта через эту интерфейсную цель,
# чтобы не применять -Werror к коду сторонних библиотек.
add_library(cacheproxy_warnings INTERFACE)
target_compile_options(cacheproxy_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align -Woverloaded-virtual
    $<$<BOOL:${CACHEPROXY_WERROR}>:-Werror>
    # GCC 11 на -O3 выдаёт ложное -Wstringop-overread внутри std::string_view::find
    # (memchr с границей npos; исправлено в GCC 12). Только для GCC < 12 (Ubuntu 22.04).
    $<$<AND:$<CXX_COMPILER_ID:GNU>,$<VERSION_LESS:$<CXX_COMPILER_VERSION>,12>>:-Wno-stringop-overread>)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)

add_subdirectory(src)

if(CACHEPROXY_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(CACHEPROXY_BUILD_FUZZERS)
    add_subdirectory(fuzz)
endif()

# ------------------------------------------------------------------ Установка (SRS 2.8)
# sudo cmake --install build/release
#   /usr/local/bin/cacheproxy, /etc/cacheproxy/{proxy.conf,blacklist.txt} (не перезаписываются),
#   /etc/systemd/system/cacheproxy.service, /etc/logrotate.d/cacheproxy,
#   /usr/local/share/doc/cacheproxy/README.md
include(GNUInstallDirs)
configure_file(packaging/cacheproxy.service.in "${CMAKE_CURRENT_BINARY_DIR}/cacheproxy.service" @ONLY)

install(TARGETS cacheproxy RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cacheproxy.service"
        DESTINATION /etc/systemd/system
        PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
install(FILES packaging/cacheproxy.logrotate
        DESTINATION /etc/logrotate.d RENAME cacheproxy
        PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
install(FILES README.md DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/cacheproxy)
install(CODE "set(CACHEPROXY_SOURCE_DIR \"${PROJECT_SOURCE_DIR}\")")
install(SCRIPT cmake/InstallConfigSamples.cmake)
