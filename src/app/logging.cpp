#include "app/logging.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>

namespace ump::logging {
namespace {

constexpr long long kMaxLogBytes = 2LL * 1024 * 1024;

std::mutex g_mutex;
std::ofstream g_stream;
std::filesystem::path g_path;
bool g_ready = false;
std::terminate_handler g_previousTerminate = nullptr;

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &seconds);
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
    return buffer;
}

void write(const char* level, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ready || !g_stream.is_open()) {
        return;
    }
    g_stream << timestamp() << " [" << level << "] " << message << '\n';
    g_stream.flush();
}

void rotateIfNeeded(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return;
    }
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error || size < static_cast<std::uintmax_t>(kMaxLogBytes)) {
        return;
    }
    std::filesystem::path old = path;
    old += L".1";
    std::filesystem::remove(old, error);
    std::filesystem::rename(path, old, error);
}

// وقت الانهيار قد يكون القفل مأخوذًا من الخيط نفسه: نحاول بلا انتظار
// حتى لا يتجمّد البرنامج بدل أن ينتهي.
void writeCrash(const std::string& message) {
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !g_ready || !g_stream.is_open()) {
        return;
    }
    g_stream << timestamp() << " [CRASH] " << message << '\n';
    g_stream.flush();
}

bool g_handlersInstalled = false;

[[noreturn]] void onTerminate() {
    std::string reason = "std::terminate";
    if (const std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& exception) {
            reason = std::string("Uncaught exception: ") + exception.what();
        } catch (...) {
            reason = "Uncaught non-standard exception";
        }
    }
    writeCrash(reason);
    if (g_previousTerminate && g_previousTerminate != onTerminate) {
        g_previousTerminate();
    }
    std::abort();
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS* info) {
    char buffer[256] = {};
    if (info && info->ExceptionRecord) {
        std::snprintf(buffer, sizeof(buffer),
                      "Unhandled SEH exception 0x%08lX at address %p",
                      static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode),
                      info->ExceptionRecord->ExceptionAddress);
        writeCrash(buffer);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void installHandlersOnce() {
    if (g_handlersInstalled) {
        return;
    }
    g_handlersInstalled = true;
    g_previousTerminate = std::set_terminate(onTerminate);
    SetUnhandledExceptionFilter(crashFilter);
}

}  // namespace

bool init(const std::filesystem::path& file) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_path = file;
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    rotateIfNeeded(file);
    g_stream.open(file, std::ios::out | std::ios::app | std::ios::binary);
    g_ready = g_stream.is_open();
    if (!g_ready) {
        return false;
    }
    g_stream << "\n=== Universal Media Player C++ ===\n";
    g_stream.flush();
    installHandlersOnce();
    return true;
}

void info(const std::string& message) { write("INFO", message); }
void warning(const std::string& message) { write("WARN", message); }
void error(const std::string& message) { write("ERROR", message); }

void installCrashHandler() {
    std::lock_guard<std::mutex> lock(g_mutex);
    installHandlersOnce();
}

void shutdown() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_stream.is_open()) {
        g_stream.flush();
        g_stream.close();
    }
    g_ready = false;
}

}  // namespace ump::logging
