# The control links the ordinary libraries. The profiled binary compiles private
# copies of three translation units, leaving even an opt-in GUI uninstrumented.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(profile_sources LivePipeline.cpp SessionArchive.cpp SessionRecorder.cpp TimingReporter.hpp)
add_custom_command(OUTPUT ${profile_sources}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/probes.py"
            "${PROJECT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS probes.py "${PROJECT_SOURCE_DIR}/src/live/TimingReporter.hpp" "${PROJECT_SOURCE_DIR}/apps/gui/live/LivePipeline.cpp"
            "${PROJECT_SOURCE_DIR}/apps/gui/live/SessionArchive.cpp"
            "${PROJECT_SOURCE_DIR}/src/recording/SessionRecorder.cpp"
    VERBATIM)
set_source_files_properties(SessionArchive.cpp PROPERTIES COMPILE_DEFINITIONS
    "M3_SOURCE_HASH=\"${M3_SOURCE_HASH}\";M3_BUILD_ID=\"${build_hash}\";M3_COMPILER_INFO=\"${compiler}\"")
add_executable(r6_control main.cpp)
add_executable(r6_bench main.cpp micro.cpp allocations.cpp ${profile_sources})
target_compile_definitions(r6_bench PRIVATE R6_PROFILE)
foreach(t r6_bench r6_control)
    target_include_directories(${t} PRIVATE . "${PROJECT_SOURCE_DIR}/src/recording")
    target_link_libraries(${t} PRIVATE desktop_live simulation_wiring)
    enable_warnings(${t})
endforeach()
