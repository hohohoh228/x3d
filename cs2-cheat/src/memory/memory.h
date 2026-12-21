#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace memory {

// Read/write access to another process (Windows) or another Linux process
// (native target or a CS2 instance running through Proton/Wine).
class Memory {
public:
    Memory() = default;
    ~Memory();

    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    // Finds a process by executable name (with or without ".exe") and attaches.
    bool attach(const std::string& process_name);
    // Attaches to an already resolved pid (used by the injected DLL and by
    // `cs2-cheat --pid <pid>`).
    bool attach_pid(std::uint32_t pid);
    void detach();
    bool is_attached() const;
    bool is_alive() const;

    std::uint32_t pid() const { return pid_; }

    bool read_raw(std::uintptr_t address, void* buffer, std::size_t size) const;
    bool write_raw(std::uintptr_t address, const void* buffer, std::size_t size) const;

    std::uintptr_t module_base(const std::string& module_name) const;
    // Full mapped range of a module (base + image size).
    bool module_bounds(const std::string& module_name, std::uintptr_t& base,
                       std::size_t& size) const;

    // True when the Memory object refers to the current process (injected DLL /
    // dlopen'ed .so build), so game functions can be called directly.
    bool is_self() const;

    // Allocation / code-execution helpers for the skin changer (FemboyChanger
    // logic: attribute lists, RegenerateWeaponSkins call, SetModel stub).
    std::uintptr_t allocate(std::size_t size, bool executable = false) const;
    void free_memory(std::uintptr_t address) const;
    bool write_protected(std::uintptr_t address, const void* buffer, std::size_t size) const;
    bool call_function(std::uintptr_t address, std::uintptr_t arg = 0) const;
    bool call_stub(const void* code, std::size_t size) const;

    template <typename T>
    bool read(std::uintptr_t address, T& out) const {
        return read_raw(address, &out, sizeof(T));
    }

    template <typename T>
    bool write(std::uintptr_t address, const T& value) const {
        return write_raw(address, &value, sizeof(T));
    }

private:
    bool attached_ = false;
    bool writable_ = false;
    std::uint32_t pid_ = 0;

#if defined(_WIN32)
    void* handle_ = nullptr;
#else
    int fd_ = -1;
#endif
};

} // namespace memory
