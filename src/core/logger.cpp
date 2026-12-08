#include "core/logger.hpp"

#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <mutex>

namespace Core {
namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;

} // namespace

bool Logger::Init(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        const uint64_t existingSize =
            (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
        if (existingSize >= 512) {
            std::wstring prevPath;
            const size_t dot = path.find_last_of(L'.');
            const size_t slash = path.find_last_of(L"\\/");
            if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
                prevPath = path.substr(0, dot) + L".prev" + path.substr(dot);
            } else {
                prevPath = path + L".prev";
            }
            MoveFileExW(path.c_str(), prevPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
    g_logFile = _wfopen(path.c_str(), L"w");
    return g_logFile != nullptr;
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Logger::Log(const char* level, const char* fmt, ...) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    char msg[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lk(g_logMutex);
    if (!g_logFile) {
        return;
    }
    std::fprintf(
        g_logFile,
        "[%04u-%02u-%02u %02u:%02u:%02u.%03u] [%s] %s\n",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        level, msg
    );
}

void Logger::Flush() {
    std::lock_guard<std::mutex> lk(g_logMutex);
    if (g_logFile) {
        std::fflush(g_logFile);
    }
}

} // namespace Core
