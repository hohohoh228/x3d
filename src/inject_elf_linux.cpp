#include "inject_elf_linux.h"

#if defined(__linux__) && defined(__x86_64__)

#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace x3d {

namespace {

struct MapRegion {
    std::uintptr_t start = 0;
    std::uintptr_t end = 0;
    std::uintptr_t offset = 0;
    std::string path;
    //std::string resolved_path;
};

std::string trim_left(std::string text) {
    std::size_t i = 0;
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
    return text.substr(i);
}

std::string basename_of(const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool read_file(const std::string& path, std::vector<unsigned char>& data) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > (256LL << 20)) return false;
    file.seekg(0, std::ios::beg);
    data.resize(static_cast<std::size_t>(size));
    file.read(reinterpret_cast<char*>(data.data()), size);
    return file.good() || file.eof();
}

bool read_maps(pid_t pid, std::vector<MapRegion>& regions) {
    std::ifstream file("/proc/" + std::to_string(pid) + "/maps");
    if (!file) return false;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream stream(line);
        std::string range;
        std::string perms;
        std::string offset_text;
        std::string dev;
        std::string inode_text;
        if (!(stream >> range >> perms >> offset_text >> dev >> inode_text)) continue;
        const std::size_t dash = range.find('-');
        if (dash == std::string::npos) continue;
        MapRegion region;
        region.start = static_cast<std::uintptr_t>(
            std::strtoull(range.substr(0, dash).c_str(), nullptr, 16));
        region.end = static_cast<std::uintptr_t>(
            std::strtoull(range.substr(dash + 1).c_str(), nullptr, 16));
        region.offset = static_cast<std::uintptr_t>(
            std::strtoull(offset_text.c_str(), nullptr, 16));
        std::string path;
        std::getline(stream, path);
        region.path = trim_left(path);
        const std::string deleted = " (deleted)";
        if (region.path.size() > deleted.size() &&
            region.path.compare(region.path.size() - deleted.size(), deleted.size(), deleted) == 0) {
            region.path.resize(region.path.size() - deleted.size());
        }
        if (!region.path.empty() && region.path[0] == '/') {
            region.resolved_path = "/proc/" + std::to_string(pid) + "/root" + region.path;
        }
        regions.push_back(region);
    }
    return !regions.empty();
}

bool find_library_base(const std::vector<MapRegion>& regions, const char* prefix,
                       std::uintptr_t& base, std::string& file_path) {
    bool found = false;
    std::uintptr_t best = 0;
    for (const MapRegion& region : regions) {
        if (region.path.empty() || region.path[0] != '/') continue;
        const std::string name = basename_of(region.path);
        if (name.rfind(prefix, 0) != 0) continue;
        const std::uintptr_t candidate = region.start - region.offset;
        if (!found || candidate < best) {
            best = candidate;
            file_path = region.resolved_path.empty() ? region.path : region.resolved_path;
            found = true;
        }
    }
    if (found) base = best;
    return found;
}

bool resolve_elf_symbol(const std::string& path, const char* wanted, std::uint64_t& value) {
    std::vector<unsigned char> data;
    if (!read_file(path, data)) return false;
    if (data.size() < sizeof(Elf64_Ehdr)) return false;
    Elf64_Ehdr ehdr{};
    std::memcpy(&ehdr, data.data(), sizeof(ehdr));
    if (std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0 ||
        ehdr.e_ident[EI_CLASS] != ELFCLASS64 || ehdr.e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr.e_machine != EM_X86_64) {
        return false;
    }
    if (ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shentsize < sizeof(Elf64_Shdr)) {
        return false;
    }
    if (ehdr.e_shoff + static_cast<std::uint64_t>(ehdr.e_shnum) * ehdr.e_shentsize > data.size()) {
        return false;
    }

    const std::size_t wanted_len = std::strlen(wanted);
    for (int pass = 0; pass < 2; ++pass) {
        const std::uint32_t want_type = pass == 0 ? SHT_DYNSYM : SHT_SYMTAB;
        for (std::uint16_t i = 0; i < ehdr.e_shnum; ++i) {
            Elf64_Shdr shdr{};
            std::memcpy(&shdr,
                        data.data() + ehdr.e_shoff + static_cast<std::size_t>(i) * ehdr.e_shentsize,
                        sizeof(shdr));
            if (shdr.sh_type != want_type || shdr.sh_link >= ehdr.e_shnum) continue;
            if (shdr.sh_offset + shdr.sh_size > data.size() || shdr.sh_size < sizeof(Elf64_Sym)) {
                continue;
            }
            Elf64_Shdr str_shdr{};
            std::memcpy(&str_shdr,
                        data.data() + ehdr.e_shoff +
                            static_cast<std::size_t>(shdr.sh_link) * ehdr.e_shentsize,
                        sizeof(str_shdr));
            if (str_shdr.sh_offset + str_shdr.sh_size > data.size()) continue;
            const std::size_t count = shdr.sh_size / sizeof(Elf64_Sym);
            for (std::size_t j = 0; j < count; ++j) {
                Elf64_Sym sym{};
                std::memcpy(&sym, data.data() + shdr.sh_offset + j * sizeof(Elf64_Sym),
                            sizeof(sym));
                if (sym.st_shndx == SHN_UNDEF || sym.st_value == 0) continue;
                if (sym.st_name >= str_shdr.sh_size) continue;
                const char* name = reinterpret_cast<const char*>(
                    data.data() + str_shdr.sh_offset + sym.st_name);
                const std::size_t avail = static_cast<std::size_t>(str_shdr.sh_size - sym.st_name);
                const std::size_t len = strnlen(name, avail);
                if (len == wanted_len && std::memcmp(name, wanted, wanted_len) == 0) {
                    value = static_cast<std::uint64_t>(sym.st_value);
                    return true;
                }
            }
        }
    }
    return false;
}

// Finds an executable `syscall` instruction in the target libc so we can use
// it for remote syscalls without patching any code shared with other threads.
bool find_syscall_gadget(const std::string& path, std::uint64_t& value) {
    std::vector<unsigned char> data;
    if (!read_file(path, data)) return false;
    if (data.size() < sizeof(Elf64_Ehdr)) return false;
    Elf64_Ehdr ehdr{};
    std::memcpy(&ehdr, data.data(), sizeof(ehdr));
    if (std::memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0 ||
        ehdr.e_ident[EI_CLASS] != ELFCLASS64 || ehdr.e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr.e_machine != EM_X86_64) {
        return false;
    }
    const std::size_t ph_size = std::min<std::size_t>(ehdr.e_phentsize, sizeof(Elf64_Phdr));
    if (ph_size < sizeof(Elf64_Phdr) || ehdr.e_phoff == 0 || ehdr.e_phnum == 0) return false;
    for (std::uint16_t i = 0; i < ehdr.e_phnum; ++i) {
        const std::size_t off = ehdr.e_phoff + static_cast<std::size_t>(i) * ehdr.e_phentsize;
        if (off + sizeof(Elf64_Phdr) > data.size()) break;
        Elf64_Phdr phdr{};
        std::memcpy(&phdr, data.data() + off, sizeof(phdr));
        if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_X) == 0 || phdr.p_filesz < 2) continue;
        const std::uint64_t start = phdr.p_offset;
        const std::uint64_t end = std::min<std::uint64_t>(data.size(), phdr.p_offset + phdr.p_filesz);
        if (start + 2 > end) continue;
        for (std::uint64_t j = start; j + 2 <= end; ++j) {
            if (data[static_cast<std::size_t>(j)] == 0x0f &&
                data[static_cast<std::size_t>(j + 1)] == 0x05) {
                value = phdr.p_vaddr + (j - phdr.p_offset);
                return true;
            }
        }
    }
    return false;
}

pid_t select_inject_thread(pid_t pid) {
    // Prefer a thread sleeping in poll/epoll/futex/nanosleep so we do not
    // interrupt a thread while it holds an allocator or loader lock.
    const std::string task_dir = "/proc/" + std::to_string(pid) + "/task";
    DIR* dir = ::opendir(task_dir.c_str());
    if (!dir) return pid;

    pid_t preferred = 0;
    pid_t any_sleeping = 0;
    pid_t first = 0;
    while (dirent* entry = ::readdir(dir)) {
        char* end = nullptr;
        const long tid = std::strtol(entry->d_name, &end, 10);
        if (!end || *end != '\0' || tid <= 0) continue;
        if (first == 0) first = static_cast<pid_t>(tid);
        std::ifstream syscall_file(task_dir + "/" + entry->d_name + "/syscall");
        std::string token;
        if (!(syscall_file >> token) || token == "running" || token == "-1") continue;
        char* nr_end = nullptr;
        const long nr = std::strtol(token.c_str(), &nr_end, 10);
        if (!nr_end || *nr_end != '\0') continue;
        any_sleeping = any_sleeping == 0 ? static_cast<pid_t>(tid) : any_sleeping;
        switch (nr) {
            case 7:   // poll
            case 23:  // select
            case 34:  // pause
            case 35:  // nanosleep
            case 202: // futex
            case 230: // clock_nanosleep
            case 232: // epoll_wait
            case 271: // ppoll
            case 281: // epoll_pwait
                preferred = preferred == 0 ? static_cast<pid_t>(tid) : preferred;
                break;
            default:
                break;
        }
    }
    ::closedir(dir);
    if (preferred) return preferred;
    if (any_sleeping) return any_sleeping;
    if (first) return first;
    return pid;
}

long ptrace_peek(pid_t tid, std::uintptr_t address, std::uint64_t& value,
                 enum __ptrace_request request) {
    errno = 0;
    const long result = ::ptrace(request, tid, reinterpret_cast<void*>(address), nullptr);
    if (result == -1 && errno != 0) return -1;
    value = static_cast<std::uint64_t>(static_cast<unsigned long>(result));
    return 0;
}

bool ptrace_write_word(pid_t tid, std::uintptr_t address, std::uint64_t value) {
    return ::ptrace(PTRACE_POKEDATA, tid, reinterpret_cast<void*>(address),
                    reinterpret_cast<void*>(static_cast<std::uintptr_t>(value))) == 0;
}

bool ptrace_write_bytes(pid_t tid, std::uintptr_t address, const void* data, std::size_t size) {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    std::size_t offset = 0;
    while (offset < size) {
        std::uint64_t word = 0;
        const std::size_t chunk = std::min<std::size_t>(8, size - offset);
        if (chunk < 8) {
            std::uint64_t existing = 0;
            if (ptrace_peek(tid, address + offset, existing, PTRACE_PEEKDATA) != 0) return false;
            word = existing;
        }
        std::memcpy(&word, bytes + offset, chunk);
        if (!ptrace_write_word(tid, address + offset, word)) return false;
        offset += 8;
    }
    return true;
}

void append_u64(std::vector<unsigned char>& code, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        code.push_back(static_cast<unsigned char>((value >> (i * 8)) & 0xFF));
    }
}

} // namespace

bool inject_shared_library_linux(unsigned int pid_value, const std::string& library_path,
                                 std::string& error) {
    const pid_t pid = static_cast<pid_t>(pid_value);
    if (pid <= 0) {
        error = "invalid pid";
        return false;
    }
    if (library_path.empty() || ::access(library_path.c_str(), R_OK) != 0) {
        error = "inject library missing: " + library_path;
        return false;
    }
    if (library_path.size() > 900) {
        error = "inject library path too long";
        return false;
    }

    std::vector<MapRegion> regions;
    if (!read_maps(pid, regions)) {
        error = "cannot read target maps";
        return false;
    }

    std::uintptr_t lib_base = 0;
    std::string lib_path;
    if (!find_library_base(regions, "libc.so", lib_base, lib_path)) {
        error = "libc not found in target maps";
        return false;
    }

    std::string sym_lib_path = lib_path;
    std::uintptr_t sym_lib_base = lib_base;
    std::uint64_t dlopen_offset = 0;
    if (!resolve_elf_symbol(sym_lib_path, "dlopen", dlopen_offset)) {
        // Older glibc keeps dlopen/dlerror in libdl.so.
        std::uintptr_t dl_base = 0;
        std::string dl_path;
        if (!find_library_base(regions, "libdl.so", dl_base, dl_path) ||
            !resolve_elf_symbol(dl_path, "dlopen", dlopen_offset)) {
            error = "dlopen symbol not found in target libc";
            return false;
        }
        sym_lib_base = dl_base;
        sym_lib_path = dl_path;
    }
    std::uint64_t dlerror_offset = 0;
    std::string dlerror_path = sym_lib_path;
    std::uintptr_t dlerror_base = sym_lib_base;
    if (!resolve_elf_symbol(dlerror_path, "dlerror", dlerror_offset)) {
        std::uintptr_t dl_base = 0;
        std::string dl_path;
        if (!find_library_base(regions, "libdl.so", dl_base, dl_path) ||
            !resolve_elf_symbol(dl_path, "dlerror", dlerror_offset)) {
            error = "dlerror symbol not found in target libc";
            return false;
        }
        dlerror_base = dl_base;
        dlerror_path = dl_path;
    }
    const std::uintptr_t dlopen_addr = sym_lib_base + static_cast<std::uintptr_t>(dlopen_offset);
    const std::uintptr_t dlerror_addr =
        dlerror_base + static_cast<std::uintptr_t>(dlerror_offset);

    std::uint64_t syscall_offset = 0;
    if (!find_syscall_gadget(lib_path, syscall_offset)) {
        error = "syscall instruction not found in target libc";
        return false;
    }
    const std::uintptr_t syscall_addr = lib_base + static_cast<std::uintptr_t>(syscall_offset);

    const pid_t tid = select_inject_thread(pid);
    if (::ptrace(PTRACE_ATTACH, tid, nullptr, nullptr) != 0) {
        error = std::string("ptrace attach failed: ") + std::strerror(errno);
        return false;
    }

    int status = 0;
    bool attached = true;
    bool saved_regs_ok = false;
    bool regs_changed = false;
    struct user_regs_struct saved_regs {};
    struct user_regs_struct current_regs {};
    std::uintptr_t mapped_page = 0;
    bool ok = false;

    auto stop_request = [&]() -> bool {
        for (;;) {
            const pid_t waited = ::waitpid(tid, &status, __WALL);
            if (waited < 0 && errno == EINTR) continue;
            if (waited != tid) {
                error = std::string("waitpid failed: ") + std::strerror(errno);
                return false;
            }
            if (!WIFSTOPPED(status)) {
                error = "target exited during injection";
                attached = false;
                return false;
            }
            return true;
        }
    };

    auto restore_and_detach = [&]() {
        if (!attached) return;
        if (saved_regs_ok) {
            ::ptrace(PTRACE_SETREGS, tid, nullptr, &saved_regs);
        }
        ::ptrace(PTRACE_DETACH, tid, nullptr, nullptr);
        attached = false;
    };

    if (!stop_request()) {
        restore_and_detach();
        return false;
    }
    if (WSTOPSIG(status) != SIGSTOP) {
        error = "target did not stop for attach";
        restore_and_detach();
        return false;
    }
    if (::ptrace(PTRACE_GETREGS, tid, nullptr, &saved_regs) != 0) {
        error = std::string("ptrace getregs failed: ") + std::strerror(errno);
        restore_and_detach();
        return false;
    }
    current_regs = saved_regs;
    saved_regs_ok = true;

    // Execute a single syscall in the target via PTRACE_SINGLESTEP on a libc
    // `syscall` instruction. This never modifies any of the target's code.
    auto remote_syscall = [&](long nr, std::uint64_t a1, std::uint64_t a2,
                              std::uint64_t a3, std::uint64_t a4, std::uint64_t a5,
                              std::uint64_t a6, std::uint64_t& result) -> bool {
        struct user_regs_struct regs = saved_regs;
        regs.rip = syscall_addr;
        regs.rax = static_cast<unsigned long long>(nr);
        regs.rdi = a1;
        regs.rsi = a2;
        regs.rdx = a3;
        regs.r10 = a4;
        regs.r8 = a5;
        regs.r9 = a6;
        regs.orig_rax = static_cast<unsigned long long>(-1);
        if (::ptrace(PTRACE_SETREGS, tid, nullptr, &regs) != 0) {
            error = std::string("ptrace setregs failed: ") + std::strerror(errno);
            return false;
        }
        regs_changed = true;
        current_regs = regs;
        if (::ptrace(PTRACE_SINGLESTEP, tid, nullptr, nullptr) != 0) {
            error = std::string("ptrace singlestep failed: ") + std::strerror(errno);
            return false;
        }
        if (!stop_request()) return false;
        const int sig = WSTOPSIG(status);
        if (sig != SIGTRAP) {
            // A signal arrived before the step completed. Forward it and
            // retry the single step.
            const int forward = (sig == SIGSTOP || sig == SIGTSTP) ? 0 : sig;
            if (::ptrace(PTRACE_SINGLESTEP, tid, nullptr,
                         reinterpret_cast<void*>(static_cast<std::uintptr_t>(forward))) != 0) {
                error = std::string("ptrace singlestep resume failed: ") + std::strerror(errno);
                return false;
            }
            if (!stop_request()) return false;
            if (WSTOPSIG(status) != SIGTRAP) {
                error = "syscall single-step did not trap";
                return false;
            }
        }
        if (::ptrace(PTRACE_GETREGS, tid, nullptr, &current_regs) != 0) {
            error = "cannot read registers after remote syscall";
            return false;
        }
        result = static_cast<std::uint64_t>(current_regs.rax);
        return true;
    };

    // 1. Allocate one RWX page inside the target for our call stub + path.
    std::uint64_t map_result = 0;
    if (!remote_syscall(SYS_mmap, 0, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, static_cast<std::uint64_t>(-1), 0,
                        map_result)) {
        restore_and_detach();
        return false;
    }
    if (static_cast<long long>(map_result) < 0 || map_result == 0) {
        error = "remote mmap failed";
        restore_and_detach();
        return false;
    }
    mapped_page = static_cast<std::uintptr_t>(map_result);

    // 2. Write path and a small call stub:
    //    mov rdi, path ; mov rsi, RTLD_NOW ; mov rax, dlopen ; call rax ; int3
    const std::uintptr_t path_addr = mapped_page + 0x800;
    std::vector<unsigned char> code;
    code.push_back(0x48);
    code.push_back(0xBF);
    append_u64(code, static_cast<std::uint64_t>(path_addr));
    // mov esi, RTLD_NOW (zero-extends into rsi)
    code.push_back(0xBE);
    code.push_back(2);
    code.push_back(0);
    code.push_back(0);
    code.push_back(0);
    code.push_back(0x48);
    code.push_back(0xB8);
    append_u64(code, static_cast<std::uint64_t>(dlopen_addr));
    code.push_back(0xFF);
    code.push_back(0xD0);
    const std::size_t dlopen_trap = code.size();
    code.push_back(0xCC);

    const std::size_t dlerror_code = code.size();
    code.push_back(0x48);
    code.push_back(0xB8);
    append_u64(code, static_cast<std::uint64_t>(dlerror_addr));
    code.push_back(0xFF);
    code.push_back(0xD0);
    const std::size_t dlerror_trap = code.size();
    code.push_back(0xCC);

    if (!ptrace_write_bytes(tid, mapped_page, code.data(), code.size()) ||
        !ptrace_write_bytes(tid, path_addr, library_path.c_str(), library_path.size() + 1)) {
        error = "cannot write inject stub into target";
        remote_syscall(SYS_munmap, mapped_page, 0x1000, 0, 0, 0, 0, map_result);
        mapped_page = 0;
        restore_and_detach();
        return false;
    }

    // The shellcode executes `call rax`, so the stack must be 16-byte aligned
    // before the call and live below the interrupted thread's stack pointer.
    const std::uintptr_t stub_rsp =
        (static_cast<std::uintptr_t>(saved_regs.rsp) - 0x400) & ~static_cast<std::uintptr_t>(0xF);

    auto run_stub = [&](std::uintptr_t entry, std::size_t trap_offset,
                        std::uint64_t& result, std::string& call_error) -> bool {
        struct user_regs_struct regs = saved_regs;
        regs.rip = entry;
        regs.rsp = stub_rsp;
        regs.orig_rax = static_cast<unsigned long long>(-1);
        if (::ptrace(PTRACE_SETREGS, tid, nullptr, &regs) != 0) {
            call_error = "ptrace setregs failed";
            return false;
        }
        regs_changed = true;
        if (::ptrace(PTRACE_CONT, tid, nullptr, nullptr) != 0) {
            call_error = "ptrace continue failed";
            return false;
        }
        for (;;) {
            if (!stop_request()) {
                call_error = error;
                return false;
            }
            const int sig = WSTOPSIG(status);
            struct user_regs_struct now {};
            if (::ptrace(PTRACE_GETREGS, tid, nullptr, &now) != 0) {
                call_error = "cannot read registers after remote call";
                return false;
            }
            if (sig == SIGTRAP && now.rip == entry + trap_offset + 1) {
                result = static_cast<std::uint64_t>(now.rax);
                return true;
            }
            if (sig == SIGSEGV || sig == SIGILL || sig == SIGBUS || sig == SIGABRT ||
                sig == SIGFPE) {
                call_error = "target received a fatal signal during remote call";
                return false;
            }
            if (sig == SIGTRAP) {
                call_error = "unexpected breakpoint during remote call";
                return false;
            }
            const int forward = (sig == SIGSTOP || sig == SIGTSTP) ? 0 : sig;
            if (::ptrace(PTRACE_CONT, tid, nullptr,
                         reinterpret_cast<void*>(static_cast<std::uintptr_t>(forward))) != 0) {
                call_error = "ptrace resume failed";
                return false;
            }
        }
    };

    std::uint64_t handle = 0;
    std::string call_error;
    if (!run_stub(mapped_page, dlopen_trap, handle, call_error)) {
        error = call_error;
    } else if (handle != 0) {
        ok = true;
    } else {
        error = "dlopen returned null";
        std::uint64_t err_ptr = 0;
        if (run_stub(mapped_page + dlerror_code, dlerror_trap, err_ptr, call_error) &&
            err_ptr != 0) {
            std::string remote;
            for (std::size_t offset = 0; offset < 512; offset += 8) {
                std::uint64_t word = 0;
                if (ptrace_peek(tid, static_cast<std::uintptr_t>(err_ptr) + offset, word,
                                PTRACE_PEEKDATA) != 0) {
                    break;
                }
                const char* bytes = reinterpret_cast<const char*>(&word);
                bool done = false;
                for (std::size_t i = 0; i < 8; ++i) {
                    if (bytes[i] == '\0') {
                        done = true;
                        break;
                    }
                    remote.push_back(bytes[i]);
                }
                if (done) break;
            }
            if (!remote.empty()) error += ": " + remote;
        }
    }

    // 3. Free the stub page, restore the interrupted thread and detach.
    if (mapped_page != 0 && attached) {
        std::uint64_t ignored = 0;
        std::string ignored_error;
        remote_syscall(SYS_munmap, mapped_page, 0x1000, 0, 0, 0, 0, ignored);
        mapped_page = 0;
    }
    restore_and_detach();
    return ok;
}

} // namespace x3d

#else

namespace x3d {

bool inject_shared_library_linux(unsigned int, const std::string&, std::string& error) {
    error = "native ELF injection is only supported on Linux x86_64";
    return false;
}

} // namespace x3d

#endif
