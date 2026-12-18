find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Only the profiled executable compiles instrumented copies of production code.
set(profile_sources LivePipeline.cpp SessionArchive.cpp SessionRecorder.cpp TimingReporter.hpp)
add_custom_command(OUTPUT ${profile_sources}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/instrument.py"
            "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS scripts/instrument.py
            "${PROJECT_SOURCE_DIR}/src/live/TimingReporter.hpp"
            "${PROJECT_SOURCE_DIR}/apps/gui/live/LivePipeline.cpp"
            "${PROJECT_SOURCE_DIR}/apps/gui/live/SessionArchive.cpp"
            "${PROJECT_SOURCE_DIR}/src/recording/SessionRecorder.cpp"
    VERBATIM)
set_source_files_properties(SessionArchive.cpp PROPERTIES COMPILE_DEFINITIONS
    "M3_SOURCE_HASH=\"${M3_SOURCE_HASH}\";M3_BUILD_ID=\"${build_hash}\";M3_COMPILER_INFO=\"${compiler}\"")

add_executable(pipeline_control pipeline/Pipeline.cpp)
add_executable(pipeline_bench pipeline/Pipeline.cpp common/allocations.cpp ${profile_sources})
target_compile_definitions(pipeline_bench PRIVATE BENCH_PROFILE)
target_include_directories(pipeline_bench PRIVATE pipeline "${PROJECT_SOURCE_DIR}/src/recording")
add_executable(component_bench common/Components.cpp common/allocations.cpp
    marketdata/Processing.cpp analytics/Indicators.cpp execution/Orders.cpp storage/Archive.cpp)
target_link_libraries(component_bench PRIVATE simulation_wiring)
add_executable(depth_bench marketdata/OrderBook.cpp pipeline/DepthReplay.cpp
    gui/Rendering.cpp common/allocations.cpp)

set(benchmark_targets pipeline_control pipeline_bench component_bench depth_bench)
foreach(target IN LISTS benchmark_targets)
    target_include_directories(${target} PRIVATE common)
    target_link_libraries(${target} PRIVATE desktop_live)
    enable_warnings(${target})
endforeach()
add_custom_target(benchmarks DEPENDS ${benchmark_targets})

if(BUILD_TESTING)
    add_executable(BenchmarkFixtureTests ../tests/benchmarks/FixtureTests.cpp)
    target_include_directories(BenchmarkFixtureTests PRIVATE common)
    target_link_libraries(BenchmarkFixtureTests PRIVATE desktop_live simulation_wiring)
    enable_warnings(BenchmarkFixtureTests)
    add_test(NAME BenchmarkFixtureTests COMMAND BenchmarkFixtureTests)
    set_tests_properties(BenchmarkFixtureTests PROPERTIES TIMEOUT 30)
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/compiler.txt"
     CONTENT "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} C++${CMAKE_CXX_STANDARD} ${CMAKE_BUILD_TYPE}\n")
