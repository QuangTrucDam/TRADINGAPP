#include "SessionRecorder.hpp"
#include <fstream>

namespace trading_app_cli::live {
void SessionRecorder::fail(FailureCause cause) noexcept {
    if (failure_)
        failure_->report(cause);
    failed_ = true;
}

SessionRecorder::SessionRecorder(const std::filesystem::path &path, RecorderOptions options,
                                 FailureState *failure)
    : failure_(failure), queue_(options.capacity) {
    writer_ = std::thread([this, path, options = std::move(options)]() noexcept {
        try {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream file(path, std::ios::out | std::ios::trunc);
            file.exceptions(std::ios::badbit | std::ios::failbit);
            std::size_t written = 0;
            std::string line;
            while (!queue_.drained()) {
                if (!queue_.pop(line))
                    continue;
                if (options.beforeWrite)
                    options.beforeWrite();
                if (line.size() >= options.limit - written) {
                    fail(FailureCause::RecorderLimit);
                    break;
                }
                file << line << '\n';
                written += line.size() + 1;
                file.flush();
            }
            file.close();
        } catch (const std::bad_alloc &) {
            fail(FailureCause::Resource);
        } catch (...) {
            fail(FailureCause::RecorderIO);
        }
        done_ = true;
    });
}

SessionRecorder::~SessionRecorder() {
    close();
    if (writer_.joinable())
        writer_.join();
}

bool SessionRecorder::append(std::string line) {
    if (failed_)
        return false;
    if (queue_.push(std::move(line)))
        return true;
    fail(FailureCause::RecorderFull);
    return false;
}
}
