configure_file(version.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/cacheproxy/version.hpp" @ONLY)

# Ядро прокси собирается в статическую библиотеку: её используют
# исполняемый файл и модульные тесты.
add_library(cacheproxy_core STATIC
    cacheproxy/build_info.cpp)
target_include_directories(cacheproxy_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(cacheproxy_core
    PUBLIC Threads::Threads PkgConfig::PCRE2
    PRIVATE cacheproxy_warnings)

add_executable(cacheproxy main.cpp)
target_link_libraries(cacheproxy PRIVATE cacheproxy_core cacheproxy_warnings)
