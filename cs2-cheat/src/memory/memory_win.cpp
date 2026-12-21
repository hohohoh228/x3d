#include "memory/memory.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cctype>
#include <cwctype>
#include <string>

namespace memory {

namespace {

std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

std::wstring lower(std::wstring text) {
    for (wchar_t& c : text) c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

// "cs2", "cs2.exe" and "CS2.EXE" all match each other.
std::wstring stem(const std::wstring& name) {
    std::wstring value = lower(name);
    if (value.size() > 4 && value.compare(value.size() - 4, 4, L".exe") == 0) {
        value.resize(value.size() - 4);
    }
    return value;
}

bool name_matches(const std::wstring& candidate, const std::wstring& target) {
    return !candidate.empty() && stem(candidate) == stem(target);
}

} // namespace

Memory::~Memory() {
    detach();
}

bool Memory::attach(const std::string& process_name) {
    detach();
    const std::wstring target = widen(process_name);
    if (target.empty()) return false;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD found = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (name_matches(entry.szExeFile, target)) {
                found = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);

    if (found == 0 || found == GetCurrentProcessId()) return false;
    return attach_pid(found);
}

bool Memory::attach_pid(std::uint32_t pid) {
    detach();
    if (pid == 0) return false;

    HANDLE handle = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ |
                                    PROCESS_VM_WRITE | PROCESS_VM_OPERATION,
                                FALSE, static_cast<DWORD>(pid));
    if (!handle) {
        // Retry with a reduced access mask: some protected processes still
        // allow read-only diagnostics.
        handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                             FALSE, static_cast<DWORD>(pid));
        if (!handle) return false;
        writable_ = false;
    } else {
        writable_ = true;
    }

    handle_ = handle;
    pid_ = pid;
    attached_ = true;
    return true;
}

void Memory::detach() {
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
    attached_ = false;
    writable_ = false;
    pid_ = 0;
}

bool Memory::is_attached() const {
    return attached_ && handle_ != nullptr;
}

bool Memory::is_alive() const {
    if (!is_attached()) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(static_cast<HANDLE>(handle_), &code)) return false;
    return code == STILL_ACTIVE;
}

bool Memory::read_raw(std::uintptr_t address, void* buffer, std::size_t size) const {
    if (!is_attached() || !buffer || size == 0) return false;
    SIZE_T read = 0;
    if (!ReadProcessMemory(static_cast<HANDLE>(handle_),
                           reinterpret_cast<LPCVOID>(address), buffer, size, &read)) {
        return false;
    }
    return read == size;
}

bool Memory::write_raw(std::uintptr_t address, const void* buffer, std::size_t size) const {
    if (!is_attached() || !writable_ || !buffer || size == 0) return false;
    SIZE_T written = 0;
    if (!WriteProcessMemory(static_cast<HANDLE>(handle_),
                            reinterpret_cast<LPVOID>(address), buffer, size, &written)) {
        return false;
    }
    return written == size;
}

bool Memory::module_bounds(const std::string& module_name, std::uintptr_t& base,
                           std::size_t& size) const {
    base = 0;
    size = 0;
    if (!is_attached()) return false;
    const std::wstring target = widen(module_name);
    if (target.empty()) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                               static_cast<DWORD>(pid_));
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (name_matches(entry.szModule, target)) {
                base = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
                size = static_cast<std::size_t>(entry.modBaseSize);
                found = true;
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

bool Memory::is_self() const {
    return is_attached() && pid_ == GetCurrentProcessId();
}

std::uintptr_t Memory::allocate(std::size_t size, bool executable) const {
    if (!is_attached() || size == 0) return 0;
    void* ptr = VirtualAllocEx(static_cast<HANDLE>(handle_), nullptr, size,
                               MEM_COMMIT | MEM_RESERVE,
                               executable ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
    return reinterpret_cast<std::uintptr_t>(ptr);
}

void Memory::free_memory(std::uintptr_t address) const {
    if (!is_attached() || address == 0) return;
    VirtualFreeEx(static_cast<HANDLE>(handle_), reinterpret_cast<void*>(address), 0, MEM_RELEASE);
}

bool Memory::write_protected(std::uintptr_t address, const void* buffer, std::size_t size) const {
    if (!is_attached() || !buffer || size == 0) return false;
    DWORD old_protect = 0;
    if (!VirtualProtectEx(static_cast<HANDLE>(handle_), reinterpret_cast<void*>(address), size,
                          PAGE_EXECUTE_READWRITE, &old_protect)) {
        return false;
    }
    SIZE_T written = 0;
    const BOOL ok = WriteProcessMemory(static_cast<HANDLE>(handle_),
                                       reinterpret_cast<void*>(address), buffer, size, &written);
    DWORD ignored = 0;
    VirtualProtectEx(static_cast<HANDLE>(handle_), reinterpret_cast<void*>(address), size,
                     old_protect, &ignored);
    return ok && written == size;
}

bool Memory::call_function(std::uintptr_t address, std::uintptr_t arg) const {
    if (!is_attached() || address == 0) return false;
    HANDLE thread = CreateRemoteThread(static_cast<HANDLE>(handle_), nullptr, 0,
                                       reinterpret_cast<LPTHREAD_START_ROUTINE>(address),
                                       reinterpret_cast<LPVOID>(arg), 0, nullptr);
    if (!thread) return false;
    const DWORD wait = WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
    return wait == WAIT_OBJECT_0;
}

bool Memory::call_stub(const void* code, std::size_t size) const {
    if (!is_attached() || !code || size == 0) return false;
    const std::uintptr_t stub = allocate(size, true);
    if (stub == 0) return false;
    const bool ok = write_raw(stub, code, size) && call_function(stub);
    free_memory(stub);
    return ok;
}

std::uintptr_t Memory::module_base(const std::string& module_name) const {
    if (!is_attached()) return 0;
    const std::wstring target = widen(module_name);
    if (target.empty()) return 0;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                               static_cast<DWORD>(pid_));
    if (snapshot == INVALID_HANDLE_VALUE) return 0;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::uintptr_t base = 0;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (name_matches(entry.szModule, target)) {
                base = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return base;
}

} // namespace memory

#endif // _WIN32
