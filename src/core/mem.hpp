#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace Core {

/// Checks VirtualQuery page commitment and readable protection before touching memory.
bool IsReadableMemory(const void* addr, size_t size);

/// SEH-guarded raw byte copy; returns false if any page faults or is unreadable.
bool SafeReadBytes(uintptr_t addr, void* out, size_t len);

template <typename T>
inline bool SafeRead(uintptr_t addr, T& out) {
    return SafeReadBytes(addr, &out, sizeof(T));
}

/// RAII pin on AICLASS_PC_F.dll via GetModuleHandleExW so it cannot unload mid-read.
class AiClassRef {
public:
    AiClassRef() noexcept;
    ~AiClassRef();

    AiClassRef(const AiClassRef&) = delete;
    AiClassRef& operator=(const AiClassRef&) = delete;

    explicit operator bool() const noexcept { return mod_ != nullptr; }
    uintptr_t Base() const noexcept { return reinterpret_cast<uintptr_t>(mod_); }

private:
    HMODULE mod_ = nullptr;
};

} // namespace Core
