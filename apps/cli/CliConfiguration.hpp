#pragma once
#include "core/Types.hpp"

#include <cstddef>
#include <filesystem>
#include <iosfwd>
#include <vector>

namespace trading_app_cli {
struct CliConfiguration {
    bool help{};

    std::size_t workers{1};

    std::filesystem::path output_directory{"results"};
    std::vector<RunConfiguration> runs;
};
CliConfiguration parseCommandLine(int argc, const char* const* argv);
void printHelp(std::ostream& output);
} // namespace trading_app_cli
