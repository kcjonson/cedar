# cedar_add_tests(<lib>): builds every *.test.cpp under the calling directory
# into cedar_<lib>_tests, linked against cedar::<lib> and gtest, and registers
# it with CTest. Every *.bench.cpp becomes cedar_<lib>_benchmarks against
# Google Benchmark, built but not registered. Nothing happens unless cedar is
# building its own tests, so a consumer never pays for gtest.
function(cedar_add_tests lib)
    if(NOT (CEDAR_BUILD_TESTS AND BUILD_TESTING))
        return()
    endif()

    file(GLOB_RECURSE test_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.test.cpp")
    if(test_sources)
        find_package(GTest CONFIG REQUIRED)
        add_executable(cedar_${lib}_tests ${test_sources})
        target_link_libraries(cedar_${lib}_tests
            PRIVATE
                cedar::${lib}
                GTest::gtest
                GTest::gtest_main
        )
        cedar_strict_floating_point(cedar_${lib}_tests)
        set_target_properties(cedar_${lib}_tests PROPERTIES FOLDER cedar/tests)
        add_test(NAME cedar_${lib}_tests COMMAND cedar_${lib}_tests)
    endif()

    file(GLOB_RECURSE bench_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.bench.cpp")
    if(bench_sources)
        find_package(benchmark CONFIG REQUIRED)
        add_executable(cedar_${lib}_benchmarks ${bench_sources})
        target_link_libraries(cedar_${lib}_benchmarks
            PRIVATE
                cedar::${lib}
                benchmark::benchmark
                benchmark::benchmark_main
        )
        cedar_strict_floating_point(cedar_${lib}_benchmarks)
        set_target_properties(cedar_${lib}_benchmarks PROPERTIES FOLDER cedar/benchmarks)
    endif()
endfunction()
