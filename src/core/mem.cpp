#include "core/mem.hpp"
#include <cstring>

namespace Core {
namespace {

// Isolated POD-only SEH copy helper (no C++ objects with destructors in scope).
bool SehCopyBytes(const void* src, void* dst, size_t len) noexcept {
    __try {
        std::memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

bool IsReadableMemory(const void* addr, size_t size) {
    if (!addr || size == 0) {
        return false;
    }
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr);
    if (start < 0x10000u) {
        return false;
    }
    uintptr_t cur = start;
    uintptr_t end = start + size;
    if (end < start) {
        return false;
    }

    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) {
            return false;
        }
        const DWORD prot = mbi.Protect & 0xFFu;
        if ((mbi.Protect & PAGE_GUARD) != 0 || prot == PAGE_NOACCESS || prot == PAGE_EXECUTE) {
            return false;
        }
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= cur) {
            return false;
        }
        cur = regionEnd;
    }
    return true;
}

bool SafeReadBytes(uintptr_t addr, void* out, size_t len) {
    if (!out || len == 0) {
        return false;
    }
    const void* ptr = reinterpret_cast<const void*>(addr);
    if (!IsReadableMemory(ptr, len)) {
        return false;
    }
    return SehCopyBytes(ptr, out, len);
}

AiClassRef::AiClassRef() noexcept {
    HMODULE h = nullptr;
    if (GetModuleHandleExW(0, L"AICLASS_PC_F.dll", &h)) {
        mod_ = h;
    }
}

AiClassRef::~AiClassRef() {
    if (mod_) {
        FreeLibrary(mod_);
        mod_ = nullptr;
    }
}

} // namespace Core
