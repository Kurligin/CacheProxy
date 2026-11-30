find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(unit_tests
    smoke_test.cpp)
target_link_libraries(unit_tests PRIVATE
    cacheproxy_core
    cacheproxy_warnings
    GTest::gtest_main)

# TSan в LLVM 18 / GCC 13 не работает при vm.mmap_rnd_bits = 32 (ядра Ubuntu 24.04):
# процесс падает с "unexpected memory mapping". Вместо изменения sysctl тесты под TSan
# запускаются через setarch -R, который отключает ASLR только для этого процесса.
if(CACHEPROXY_SANITIZER STREQUAL "thread" AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set_property(TARGET unit_tests PROPERTY
        CROSSCOMPILING_EMULATOR setarch ${CMAKE_HOST_SYSTEM_PROCESSOR} -R)
endif()

gtest_discover_tests(unit_tests DISCOVERY_TIMEOUT 30)
