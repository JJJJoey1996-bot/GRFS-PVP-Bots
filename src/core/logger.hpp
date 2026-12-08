#pragma once

#include <cstdarg>
#include <string>

namespace Core {

class Logger {
public:
    static bool Init(const std::wstring& path);
    static void Shutdown();
    static void Log(const char* level, const char* fmt, ...);
    static void Flush();
};

} // namespace Core
