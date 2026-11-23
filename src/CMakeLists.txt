configure_file(version.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/cacheproxy/version.hpp" @ONLY)

# Ядро прокси собирается в статическую библиотеку: её используют
# исполняемый файл и модульные тесты.
add_library(cacheproxy_core STATIC
    cacheproxy/app.cpp
    cacheproxy/body_reader.cpp
    cacheproxy/build_info.cpp
    cacheproxy/cache_control.cpp
    cacheproxy/cache_policy.cpp
    cacheproxy/client_session.cpp
    cacheproxy/command_line.cpp
    cacheproxy/config.cpp
    cacheproxy/http_headers.cpp
    cacheproxy/http_message.cpp
    cacheproxy/http_parser.cpp
    cacheproxy/log_level.cpp
    cacheproxy/logger.cpp
    cacheproxy/lru_cache.cpp
    cacheproxy/net_acl.cpp
    cacheproxy/proxy_server.cpp
    cacheproxy/socket.cpp
    cacheproxy/text_file.cpp
    cacheproxy/thread_pool.cpp
    cacheproxy/upstream_client.cpp
    cacheproxy/url.cpp
    cacheproxy/url_filter.cpp)
target_include_directories(cacheproxy_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(cacheproxy_core
    PUBLIC Threads::Threads PkgConfig::PCRE2
    PRIVATE cacheproxy_warnings)

add_executable(cacheproxy main.cpp)
target_link_libraries(cacheproxy PRIVATE cacheproxy_core cacheproxy_warnings)
