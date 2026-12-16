#include "utils/Logger.hpp"
#include <iostream>
namespace trading_app_cli {
Logger& Logger::instance() { static Logger logger; return logger; }
void Logger::write(std::string_view level, std::string_view message) {
    const std::lock_guard<std::mutex> lock(mutex_);
    // Existing callers include exception messages, user paths and free-form timer labels.
    // Log only a fixed category. Never forward a suffix or a user-controlled line break.
    std::string_view category = level == "ERROR" ? "Operation failed" : "Diagnostic event";
    for (std::string_view prefix : {"Cannot clean", "Cannot open runs configuration",
            "Invalid integer", "Output directory already exists", "Missing runs column",
            "Invalid symbol", "Unknown option", "Required option/column", "Runs CSV line"})
        if (message.starts_with(prefix))
            category = prefix;
    std::clog << '[' << level << "] " << category << '\n';
}
void Logger::info(std::string_view message) { write("INFO", message); }
void Logger::error(std::string_view message) { write("ERROR", message); }
} // namespace trading_app_cli
