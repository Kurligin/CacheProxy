# Фаззинг-тесты libFuzzer (NFR-5). Собираются только Clang и пресетом fuzz.
add_executable(http_parser_fuzz http_parser_fuzz.cpp)
target_link_libraries(http_parser_fuzz PRIVATE cacheproxy_core cacheproxy_warnings)
target_link_options(http_parser_fuzz PRIVATE -fsanitize=fuzzer)
