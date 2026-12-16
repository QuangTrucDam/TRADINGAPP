#include "CliConfiguration.hpp"
#include "ResultExporter.hpp"

#include "engine/TradingEngine.hpp"
#include "simulation/SimulationFactory.hpp"
#include "strategy/StrategyFactory.hpp"
#include "utils/Logger.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <queue>
#include <thread>
#include <utility>
#include <vector>
#include <exception>
#include <stdexcept>

namespace {

using namespace trading_app_cli;

// This function runs ONE single simulation. 
// It is completely self-contained and runs on a background worker thread.
RunResult runOne(
    RunConfiguration configuration,
    SimulationComponents components,
    std::filesystem::path temporaryDirectory
) {
    ResultExporter exporter(std::move(temporaryDirectory));

    TradingEngine engine(
        configuration,
        std::move(components.fill_model),
        createStrategy(
            configuration.strategy,
            configuration.simulation.instrument
        ),
        [&exporter](const CloseObservation& observation) {
            exporter.onClose(observation);
        }
    );

    auto result = engine.run(*components.feed);
    exporter.finish(result);
    return result;
}

} // namespace

int main(int argc, char* argv[]) {
    using namespace trading_app_cli;
    std::vector<std::filesystem::path> temporaryDirectories;
    try {
        const auto cli = parseCommandLine(argc, argv);

        if (cli.help) {
            printHelp(std::cout);
            return 0;
        }

        // 1. Prepare all simulation components ahead of time
        std::vector<SimulationComponents> components;
        components.reserve(cli.runs.size());

        for (const auto& configuration : cli.runs) {
            auto factory = makeSimulationFactory(configuration.simulation);
            components.push_back(factory->create());
        }

        // 2. Setup output directories
        const auto parent = cli.output_directory.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent);
        }

        if (!std::filesystem::create_directory(cli.output_directory)) {
            throw std::runtime_error("Output directory already exists: " + cli.output_directory.string());
        }

        // std::vector<std::filesystem::path> temporaryDirectories;
        std::vector<std::filesystem::path> finalDirectories;
        temporaryDirectories.reserve(cli.runs.size());
        finalDirectories.reserve(cli.runs.size());


        for (std::size_t i = 0; i < cli.runs.size(); ++i) {
            const auto name = std::to_string(i + 1) + "_" + cli.runs[i].simulation.instrument.symbol;
            temporaryDirectories.push_back(cli.output_directory / (name + ".incomplete"));
            finalDirectories.push_back(cli.output_directory / name);
        }

        // Open summary file
        std::ofstream summary;
        summary.exceptions(std::ios::failbit | std::ios::badbit);
        summary.open(cli.output_directory / "summary.csv");
        writeSummaryHeader(summary);
        summary.flush();

        // ==========================================
        // 3. EXPLICIT THREAD POOL / WORKER LOGIC
        // ==========================================
        
        // We use a shared index tracker so threads know which job to pick next.
        std::size_t nextJobIndex = 0;
        std::mutex indexMutex; // Protects access to nextJobIndex

        // Store results in a vector matching the input runs order
        std::vector<RunResult> results(cli.runs.size());
        std::vector<unsigned char> successFlags(cli.runs.size(), 0);
        // std::exception_ptr savedException = nullptr;
        std::vector<std::exception_ptr> errors(cli.runs.size());
        // std::mutex exceptionMutex;

        // Determine how many threads to spawn
        std::size_t workerCount = static_cast<unsigned int>(cli.workers);
        std::size_t totalRuns = static_cast<unsigned int>(cli.runs.size());
        const std::size_t actualThreads = std::min(workerCount, totalRuns);

        // Define what each worker thread will do
        auto workerTask = [&]() {
            while (true) {
                std::size_t currentIndex = 0;

                // Safely grab the next job index
                {
                    std::lock_guard<std::mutex> lock(indexMutex);
                    if (nextJobIndex >= cli.runs.size()) {
                        return; // No more jobs left, exit thread
                    }
                    currentIndex = nextJobIndex++;
                }

                // Run the simulation (outside the lock so threads run in parallel)
                try {
                    results[currentIndex] = runOne(
                        cli.runs[currentIndex],
                        std::move(components[currentIndex]),
                        temporaryDirectories[currentIndex]
                    );
                    successFlags[currentIndex] = 1;
                } catch (...) {
                    // std::lock_guard<std::mutex> lock(exceptionMutex);
                    // if (!savedException) {
                    //     savedException = std::current_exception();
                    // }
                    errors[currentIndex] =std::current_exception();
                }
            }
        };

        // Launch the worker threads
        std::vector<std::thread> threads;
        threads.reserve(actualThreads);

        try{
            for (std::size_t i = 0; i < actualThreads; ++i) {
            threads.emplace_back(workerTask);
            }
        }
        catch(...){
            for (auto& t : threads) {
            if(t.joinable())
                t.join();
            }
            throw;
        
        }

        // Wait for all threads to finish their work
        for(auto & t:threads){
            t.join();
        }

        // If any thread caught an exception, rethrow it now
        // if (savedException) {
        //     std::rethrow_exception(savedException);
        // }
        

        // ==========================================
        // 4. SEQUENTIAL POST-PROCESSING & EXPORT
        // ==========================================
        // Once all background work is done safely, the main thread 
        // processes the results in exact order.
        for (std::size_t i = 0; i < cli.runs.size(); ++i) {
            if (!successFlags[i]) {
                continue; // Skip failed runs
            }
            if (errors[i]) {
                std::rethrow_exception(errors[i]);
            }

            // Move files from temporary to final destination
            std::filesystem::rename(temporaryDirectories[i], finalDirectories[i]);

            // Write to summary
            writeSummaryRow(summary, results[i]);
            summary.flush();
            printSummary(std::cout, results[i]);
        }

        summary.close();
        std::cout << "Results exported to " << std::filesystem::absolute(cli.output_directory).string() << '\n';

        return 0;

    } catch (const std::exception& error) {
        for (const auto& directory : temporaryDirectories) {
            // Error-code overload prevents cleanup from throwing.
            std::error_code cleanupError;

            std::filesystem::remove_all(directory, cleanupError);

            if (cleanupError) {
                Logger::instance().error(
                    "Cannot clean " + directory.string()
                    + ": " + cleanupError.message()
                );
            }
        }
        Logger::instance().error(error.what());
        return 1;
    }
}