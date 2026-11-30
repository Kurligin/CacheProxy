# Инструмент нагрузочных сценариев: тестовый целевой сервер и держатель туннелей (SRS 3.6).
add_executable(load_tool load_tool.cpp)
target_link_libraries(load_tool PRIVATE cacheproxy_core cacheproxy_warnings)
