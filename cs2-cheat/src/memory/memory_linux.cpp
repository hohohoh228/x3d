#include "memory/memory.h"

#if defined(__linux__)

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <mutex>

namespace memory {

namespace {

std::string trim(const std::string& in) {
    std::size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    std::size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string stem(const std::string& name) {
    std::string value = lower(name);
    for (const char* ext : {".exe", ".dll", ".so"}) {
        const std::size_t len = std::char_traits<char>::length(ext);
        if (value.size() > len && value.compare(value.size() - len, len, ext) == 0) {
            value.resize(value.size() - len);
            break;
        }
    }
    // Native Linux CS2 ships libclient.so while Proton/Windows uses
    // client.dll; treat both as the same module id.
    if (value.size() > 3 && value.compare(0, 3, "lib") == 0) {
        value.erase(0, 3);
    }
    return value;
}

bool name_matches(const std::string& candidate, const std::string& target) {
    return !candidate.empty() && stem(candidate) == stem(target);
}

std::string read_small_file(const std::string& path) {
    std::ifstream file(path);
    if (!file) return std::string();
    std::string text;
    std::getline(file, text);
    return trim(text);
}

std::string read_link(const std::string& path) {
    char buf[4096] = {};
    const ssize_t len = ::readlink(path.c_str(), buf, sizeof(buf) - 1);
    if (len <= 0) return std::string();
    return std::string(buf, static_cast<std::size_t>(len));
}

std::string basename_of(std::string path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) path = path.substr(slash + 1);
    return path;
}

bool is_numeric(const char* text) {
    if (!text || !*text) return false;
    for (const char* p = text; *p; ++p) {
        if (!std::isdigit(static_cast<unsigned char>(*p))) return false;
    }
    return true;
}

} // namespace

Memory::~Memory() {
    detach();
}

bool Memory::attach(const std::string& process_name) {
    detach();
    if (process_name.empty()) return false;

    const std::uint32_t self = static_cast<std::uint32_t>(::getpid());
    DIR* proc = ::opendir("/proc");
    if (!proc) return false;

    std::uint32_t found = 0;
    while (dirent* entry = ::readdir(proc)) {
        if (!is_numeric(entry->d_name)) continue;
        const std::uint32_t pid = static_cast<std::uint32_t>(std::strtoul(entry->d_name, nullptr, 10));
        if (pid == 0 || pid == self) continue;

        const std::string base = std::string("/proc/") + entry->d_name;
        const std::string comm = read_small_file(base + "/comm");
        const std::string exe = basename_of(read_link(base + "/exe"));
        if (name_matches(comm, process_name) || name_matches(exe, process_name)) {
            found = pid;
            break;
        }
    }
    ::closedir(proc);

    if (found == 0) return false;
    return attach_pid(found);
}

bool Memory::attach_pid(std::uint32_t pid) {
    detach();
    if (pid == 0) return false;

    // An injected library runs inside cs2 itself, so attaching to our own
    // process uses /proc/self/mem and is allowed. External helpers attach to
    // the game's pid through /proc/<pid>/mem as before.
    const std::string mem_path =
        pid == static_cast<std::uint32_t>(::getpid())
            ? std::string("/proc/self/mem")
            : "/proc/" + std::to_string(pid) + "/mem";
    int fd = ::open(mem_path.c_str(), O_RDWR | O_CLOEXEC);
    writable_ = fd >= 0;
    if (fd < 0) {
        fd = ::open(mem_path.c_str(), O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0) return false;

    fd_ = fd;
    pid_ = pid;
    attached_ = true;
    return true;
}

void Memory::detach() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    attached_ = false;
    writable_ = false;
    pid_ = 0;
}

bool Memory::is_attached() const {
    return attached_ && fd_ >= 0;
}

bool Memory::is_alive() const {
    if (!is_attached()) return false;
    return ::kill(static_cast<pid_t>(pid_), 0) == 0;
}

bool Memory::read_raw(std::uintptr_t address, void* buffer, std::size_t size) const {
    if (!is_attached() || !buffer || size == 0) return false;

    // Fast path: process_vm_readv (no seek state, works for unaligned reads).
    iovec local{buffer, size};
    iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t read = ::process_vm_readv(static_cast<pid_t>(pid_), &local, 1, &remote, 1, 0);
    if (read == static_cast<ssize_t>(size)) return true;

    // Fallback: /proc/<pid>/mem (also covers kernels with process_vm disabled).
    const ssize_t direct = ::pread(fd_, buffer, size, static_cast<off_t>(address));
    return direct == static_cast<ssize_t>(size);
}

bool Memory::write_raw(std::uintptr_t address, const void* buffer, std::size_t size) const {
    if (!is_attached() || !writable_ || !buffer || size == 0) return false;

    iovec local{const_cast<void*>(buffer), size};
    iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t written = ::process_vm_writev(static_cast<pid_t>(pid_), &local, 1, &remote, 1, 0);
    if (written == static_cast<ssize_t>(size)) return true;

    const ssize_t direct = ::pwrite(fd_, buffer, size, static_cast<off_t>(address));
    return direct == static_cast<ssize_t>(size);
}

bool Memory::module_bounds(const std::string& module_name, std::uintptr_t& base,
                           std::size_t& size) const {
    base = 0;
    size = 0;
    if (!is_attached() || module_name.empty()) return false;
    const std::string maps_path = "/proc/" + std::to_string(pid_) + "/maps";
    std::ifstream maps(maps_path);
    if (!maps) return false;
    const std::string target = stem(basename_of(module_name));
    std::uintptr_t lo = 0;
    std::uintptr_t hi = 0;
    std::string line;
    while (std::getline(maps, line)) {
        std::istringstream stream(line);
        std::string range, perms, offset, dev;
        unsigned long inode = 0;
        if (!(stream >> range >> perms >> offset >> dev >> inode)) continue;
        std::string path;
        std::getline(stream, path);
        path = trim(path);
        if (path.empty() || path[0] == '[') continue;
        if (stem(basename_of(path)) != target) continue;
        const std::size_t dash = range.find('-');
        if (dash == std::string::npos) continue;
        const std::uintptr_t a =
            static_cast<std::uintptr_t>(std::strtoull(range.substr(0, dash).c_str(), nullptr, 16));
        const std::uintptr_t b =
            static_cast<std::uintptr_t>(std::strtoull(range.substr(dash + 1).c_str(), nullptr, 16));
        if (lo == 0 || a < lo) lo = a;
        if (b > hi) hi = b;
    }
    if (lo == 0 || hi <= lo) return false;
    base = lo;
    size = static_cast<std::size_t>(hi - lo);
    return true;
}

bool Memory::is_self() const {
    return is_attached() && pid_ == static_cast<std::uint32_t>(::getpid());
}

namespace {
std::mutex g_alloc_mutex;
std::unordered_map<std::uintptr_t, std::size_t> g_allocations;
std::mutex g_stub_mutex;
std::uintptr_t g_last_stub = 0;
std::size_t g_last_stub_size = 0;
} // namespace

std::uintptr_t Memory::allocate(std::size_t size, bool executable) const {
    if (!is_self() || size == 0) return 0;
    void* ptr = ::mmap(nullptr, size, PROT_READ | PROT_WRITE | (executable ? PROT_EXEC : 0),
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ptr == MAP_FAILED) return 0;
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(ptr);
    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        g_allocations[addr] = size;
    }
    return addr;
}

void Memory::free_memory(std::uintptr_t address) const {
    if (!is_self() || address == 0) return;
    std::size_t size = 0;
    {
        std::lock_guard<std::mutex> lock(g_alloc_mutex);
        const auto it = g_allocations.find(address);
        if (it == g_allocations.end()) return;
        size = it->second;
        g_allocations.erase(it);
    }
    ::munmap(reinterpret_cast<void*>(address), size);
}

bool Memory::write_protected(std::uintptr_t address, const void* buffer, std::size_t size) const {
    if (!is_attached() || !buffer || size == 0) return false;
    if (!is_self()) {
        // External process: try direct write; kernel refuses read-only pages.
        return write_raw(address, buffer, size);
    }
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page <= 0) return false;
    const std::uintptr_t start = address & ~(static_cast<std::uintptr_t>(page) - 1);
    const std::uintptr_t end = (address + size + static_cast<std::uintptr_t>(page) - 1) &
                               ~(static_cast<std::uintptr_t>(page) - 1);
    if (::mprotect(reinterpret_cast<void*>(start), end - start,
                   PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(address), buffer, size);
    ::mprotect(reinterpret_cast<void*>(start), end - start, PROT_READ | PROT_EXEC);
    return true;
}

bool Memory::call_function(std::uintptr_t address, std::uintptr_t arg) const {
    if (!is_self() || address == 0) return false;
    using Fn = void (*)(std::uintptr_t);
    reinterpret_cast<Fn>(address)(arg);
    return true;
}

bool Memory::call_stub(const void* code, std::size_t size) const {
    if (!is_self() || !code || size == 0) return false;
    void* mem = ::mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return false;
    std::memcpy(mem, code, size);
    reinterpret_cast<void (*)()>(mem)();
    ::munmap(mem, size);
    return true;
}

std::uintptr_t Memory::module_base(const std::string& module_name) const {
    if (!is_attached() || module_name.empty()) return 0;

    const std::string maps_path = "/proc/" + std::to_string(pid_) + "/maps";
    std::ifstream maps(maps_path);
    if (!maps) return 0;

    const std::string target = stem(basename_of(module_name));
    std::string line;
    while (std::getline(maps, line)) {
        std::istringstream stream(line);
        std::string range;
        std::string perms;
        std::string offset;
        std::string dev;
        unsigned long inode = 0;
        if (!(stream >> range >> perms >> offset >> dev >> inode)) continue;
        std::string path;
        std::getline(stream, path);
        path = trim(path);
        if (path.empty() || path[0] == '[') continue;
        if (stem(basename_of(path)) != target) continue;

        const std::size_t dash = range.find('-');
        if (dash == std::string::npos) continue;
        return static_cast<std::uintptr_t>(std::strtoull(range.substr(0, dash).c_str(), nullptr, 16));
    }
    return 0;
}

} // namespace memory

#endif // __linux__
