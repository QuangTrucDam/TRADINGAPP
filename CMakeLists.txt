cmake_minimum_required(VERSION 3.16)
project(M1FixedPoint LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(DATE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/date"
    CACHE PATH "Path to Howard Hinnant date source (tested with v3.0.3)")
if(NOT EXISTS "${DATE_SOURCE_DIR}/CMakeLists.txt"
   OR NOT EXISTS "${DATE_SOURCE_DIR}/include/date/tz.h"
   OR NOT EXISTS "${DATE_SOURCE_DIR}/src/tz.cpp")
    message(FATAL_ERROR
        "Howard Hinnant date source is missing. Clone v3.0.3 into external/date "
        "or set DATE_SOURCE_DIR to its checkout. See README.md.")
endif()
# Select the compiler thread flag before Qt can change cached thread detection.
set(THREADS_PREFER_PTHREAD_FLAG TRUE)
find_package(Threads REQUIRED)
# Linux: use the local OS timezone database, with no curl or runtime downloads.
set(BUILD_TZ_LIB ON CACHE BOOL "Build date timezone library" FORCE)
set(USE_SYSTEM_TZ_DB ON CACHE BOOL "Use local OS timezone database" FORCE)
set(ENABLE_DATE_TESTING OFF CACHE BOOL "Disable upstream date tests" FORCE)
set(ENABLE_DATE_INSTALL OFF CACHE BOOL "Do not install bundled date" FORCE)
add_subdirectory("${DATE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/external/date" EXCLUDE_FROM_ALL)

function(enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(trading_core
    src/core/FixedPoint.cpp 
    src/core/OrderManager.cpp
    src/portfolio/PortfolioAccounting.cpp
    src/execution/NextBarOpenFillModel.cpp 
    src/execution/PaperBroker.cpp
    src/marketstate/MarketState.cpp
    src/strategy/DoNothingStrategy.cpp 
    src/strategy/ScriptedStrategy.cpp
    src/strategy/MomentumStrategy.cpp 
    src/strategy/StrategyFactory.cpp
    src/strategy/VNMomentumStrategy.cpp
    src/engine/SimulationClock.cpp 
    src/engine/TradingEngine.cpp
    src/utils/Logger.cpp)
target_include_directories(trading_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(trading_core PUBLIC Threads::Threads)
enable_warnings(trading_core)
add_library(historical_data src/storage/CsvReader.cpp src/marketdata/HistoricalFeed.cpp)
target_link_libraries(historical_data PUBLIC trading_core date::date-tz)
enable_warnings(historical_data)
add_library(simulation_wiring src/simulation/HistoricalSimulationFactory.cpp src/simulation/SimulationFactory.cpp)
target_link_libraries(simulation_wiring PUBLIC historical_data trading_core)
enable_warnings(simulation_wiring)

set(M1_BUILD_ID "unknown" CACHE STRING "Optional source revision/build identifier")
add_library(cli_support apps/cli/CliConfiguration.cpp apps/cli/ResultExporter.cpp)
target_include_directories(cli_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/apps/cli")
target_link_libraries(cli_support PUBLIC simulation_wiring)
target_compile_definitions(cli_support PRIVATE M1_BUILD_ID="${M1_BUILD_ID}")
enable_warnings(cli_support)
add_executable(trading_cli apps/cli/main.cpp)
target_link_libraries(trading_cli PRIVATE cli_support)
enable_warnings(trading_cli)

option(TRADING_BUILD_GUI "Build Qt desktop" ON)
option(TRADING_BUILD_LIVE "Build live/replay backend" ON)
if(TRADING_BUILD_GUI AND NOT TRADING_BUILD_LIVE)
    message(FATAL_ERROR "GUI requires live backend; set both flags OFF for historical libraries only")
endif()
if(TRADING_BUILD_GUI OR TRADING_BUILD_LIVE)
    set(QT_ROOT "$ENV{HOME}/Qt/6.5.3/gcc_64" CACHE PATH "Qt6 installation prefix")
    if(DEFINED ENV{QT_ROOT} AND NOT "$ENV{QT_ROOT}" STREQUAL "")
        set(QT_ROOT "$ENV{QT_ROOT}" CACHE PATH "Qt6 installation prefix" FORCE)
    endif()
    if(EXISTS "${QT_ROOT}/lib/cmake/Qt6/Qt6Config.cmake")
        list(PREPEND CMAKE_PREFIX_PATH "${QT_ROOT}")
    endif()
    find_package(Qt6 6.2 REQUIRED COMPONENTS Core Network WebSockets)
endif()
if(TRADING_BUILD_LIVE)
    set(TRADING_OPENSSL_PREFIX "$ENV{HOME}/.local/openssl-3" CACHE PATH "Trusted OpenSSL 3 runtime prefix")
    # Qt may dlopen unversioned names first. Keep aliases private to this build.
    foreach(subdir lib lib64)
        set(alias_dir "${CMAKE_CURRENT_BINARY_DIR}/qt-openssl/${subdir}")
        file(MAKE_DIRECTORY "${alias_dir}")
        foreach(library libcrypto libssl)
            file(CREATE_LINK "${TRADING_OPENSSL_PREFIX}/${subdir}/${library}.so.3"
                 "${alias_dir}/${library}.so" SYMBOLIC)
        endforeach()
    endforeach()
    configure_file(cmake/runtime.in with-openssl @ONLY)
    set(CONCURRENTQUEUE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/concurrentqueue" CACHE PATH "ConcurrentQueue headers")
    foreach(header concurrentqueue.h blockingconcurrentqueue.h lightweightsemaphore.h)
        if(NOT EXISTS "${CONCURRENTQUEUE_DIR}/${header}")
            message(FATAL_ERROR "Missing ${header}. See README or set CONCURRENTQUEUE_DIR")
        endif()
    endforeach()
    add_library(trading_live_core
        src/live/LiveSession.cpp src/live/LiveProcessor.cpp src/live/SyntheticSession.cpp
        src/marketdata/live/LiveBarBuilder.cpp src/marketdata/live/Microstructure.cpp
        src/marketdata/live/DepthAnalytics.cpp src/marketdata/live/DepthBook.cpp src/marketdata/live/DepthSync.cpp src/marketdata/live/LiveConfiguration.cpp)
    target_link_libraries(trading_live_core PUBLIC trading_core)
    enable_warnings(trading_live_core)
    add_library(live_market_data
        apps/gui/live/ProviderNormalizer.cpp apps/gui/live/DepthDecoder.cpp
        apps/gui/live/ProviderStreamClient.cpp
        apps/gui/live/LivePipeline.cpp 
        apps/gui/live/SessionArchive.cpp
        apps/gui/live/SessionReader.cpp
        src/recording/SessionRecorder.cpp)
    target_include_directories(live_market_data PUBLIC src apps/gui/live "${CONCURRENTQUEUE_DIR}")
    target_link_libraries(live_market_data PUBLIC trading_live_core Qt6::Core Qt6::Network Qt6::WebSockets)
    file(GLOB_RECURSE M3_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/gui/*.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/apps/gui/*.cpp")
    list(SORT M3_SOURCE_FILES)
    set(M3_SOURCE_DIGEST "")
    foreach(source_file IN LISTS M3_SOURCE_FILES)
        file(SHA256 "${source_file}" source_hash)
        file(RELATIVE_PATH source_name "${CMAKE_CURRENT_SOURCE_DIR}" "${source_file}")
        string(APPEND M3_SOURCE_DIGEST "${source_name}:${source_hash}\n")
    endforeach()
    # Globbing detects additions. Explicit dependencies also track edits to existing inputs.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${M3_SOURCE_FILES})
    foreach(header concurrentqueue.h blockingconcurrentqueue.h lightweightsemaphore.h)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CONCURRENTQUEUE_DIR}/${header}")
        file(SHA256 "${CONCURRENTQUEUE_DIR}/${header}" header_hash)
        string(APPEND M3_SOURCE_DIGEST "${header}:${header_hash}\n")
    endforeach()
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt" cmake_hash)
    string(SHA256 M3_SOURCE_HASH "${M3_SOURCE_DIGEST}${cmake_hash}")
    string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type)
    set(compiler "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}-${CMAKE_BUILD_TYPE}")
    # Record only the digest. Never embed arbitrary command-line options or paths.
    set(options "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${build_type}}")
    foreach(prefix CMAKE_CURRENT_SOURCE_DIR CMAKE_BINARY_DIR QT_ROOT CONCURRENTQUEUE_DIR)
        string(REPLACE "${${prefix}}" "${prefix}" options "${options}")
    endforeach()
    string(SHA256 build_hash "${M3_SOURCE_HASH}|${compiler}|C++20|Qt${Qt6_VERSION}|${options}|${TRADING_BUILD_GUI}")
    set_source_files_properties(apps/gui/live/SessionArchive.cpp PROPERTIES COMPILE_DEFINITIONS
        "M3_SOURCE_HASH=\"${M3_SOURCE_HASH}\";M3_BUILD_ID=\"${build_hash}\";M3_COMPILER_INFO=\"${compiler}\"")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/recording-id" "${build_hash}\n")
    enable_warnings(live_market_data)
endif()
if(TRADING_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Gui Widgets Concurrent)
    configure_file(cmake/run-gui.in run-gui @ONLY)
    add_library(desktop_backtest apps/gui/backtest/BackTestingPage.cpp apps/gui/backtest/BackTestingPage.hpp
        apps/gui/backtest/TradingAPI.cpp apps/gui/backtest/MarketChart.cpp)
    target_include_directories(desktop_backtest PUBLIC apps/gui apps/gui/backtest)
    target_link_libraries(desktop_backtest PUBLIC Qt6::Widgets Qt6::Concurrent simulation_wiring)
    enable_warnings(desktop_backtest)
    add_library(desktop_live apps/gui/live/DepthPanel.cpp apps/gui/live/LiveFeedController.cpp apps/gui/live/LiveTradingPage.cpp
        apps/gui/live/LiveMarketChart.cpp apps/gui/live/SessionReviewDialog.cpp
        apps/gui/live/LiveTradingPage.hpp apps/gui/live/SessionReviewDialog.hpp)
    target_include_directories(desktop_live PUBLIC apps/gui apps/gui/live)
    target_link_libraries(desktop_live PUBLIC Qt6::Widgets Qt6::Concurrent live_market_data)
    enable_warnings(desktop_live)
    add_executable(trading_gui apps/gui/main.cpp apps/gui/AppWindow.hpp)
    target_link_libraries(trading_gui PRIVATE desktop_backtest desktop_live)
    set_target_properties(desktop_backtest desktop_live trading_gui PROPERTIES AUTOMOC ON)
    enable_warnings(trading_gui)
endif()

option(BUILD_TESTING "Build local regression suites" OFF)
if(BUILD_TESTING)
    enable_testing()
    include(tests/Tests.cmake)
endif()

option(TRADING_BUILD_BENCHMARKS "Build offline R6 measurement tools" OFF)
if(TRADING_BUILD_BENCHMARKS)
    if(NOT TRADING_BUILD_GUI)
        message(FATAL_ERROR "R6 includes the offscreen chart and requires TRADING_BUILD_GUI")
    endif()
    add_subdirectory(benchmarks)
endif()
