#include "inject_flow.h"

#if defined(__linux__)

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "inject_elf_linux.h"
#include "offsets/codec.h"
#include "offsets/updater.h"

namespace x3d {

namespace {

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string stem(const std::string& name) {
    std::string value = lower(name);
    if (value.size() > 4 && value.compare(value.size() - 4, 4, ".exe") == 0) {
        value.resize(value.size() - 4);
    }
    return value;
}

std::string trim(const std::string& in) {
    std::size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    std::size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

bool is_numeric(const char* text) {
    if (!text || !*text) return false;
    for (const char* p = text; *p; ++p) {
        if (!std::isdigit(static_cast<unsigned char>(*p))) return false;
    }
    return true;
}

std::string read_small(const std::string& path) {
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

std::vector<std::string> read_cmdline_tokens(const std::string& path) {
    std::vector<std::string> tokens;
    std::ifstream file(path, std::ios::binary);
    if (!file) return tokens;
    std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string token;
    for (char c : data) {
        if (c == '\0') {
            if (!token.empty()) tokens.push_back(token);
            token.clear();
        } else {
            token += c;
        }
    }
    if (!token.empty()) tokens.push_back(token);
    return tokens;
}

std::string basename_of(std::string path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) path = path.substr(slash + 1);
    return path;
}

struct Target {
    std::uint32_t pid = 0;
    std::string exe;
    std::string comm;
    bool wine_like = false;
};

bool find_target(Target& out) {
    const std::uint32_t self = static_cast<std::uint32_t>(::getpid());
    DIR* proc = ::opendir("/proc");
    if (!proc) return false;

    bool found = false;
    while (dirent* entry = ::readdir(proc)) {
        if (!is_numeric(entry->d_name)) continue;
        const std::uint32_t pid = static_cast<std::uint32_t>(std::strtoul(entry->d_name, nullptr, 10));
        if (pid == 0 || pid == self) continue;

        const std::string base = std::string("/proc/") + entry->d_name;
        const std::string comm = read_small(base + "/comm");
        const std::string exe = read_link(base + "/exe");
        const std::vector<std::string> cmd_tokens = read_cmdline_tokens(base + "/cmdline");
        const std::string exe_base = basename_of(exe);

        std::string cmdline;
        for (const std::string& token : cmd_tokens) cmdline += token + " ";

        bool match = stem(comm) == "cs2" || stem(exe_base) == "cs2";
        if (!match) {
            // Proton/Wine can wrap the game in a loader whose comm is not
            // cs2.exe, but an argv entry still points at cs2.exe.
            for (const std::string& token : cmd_tokens) {
                if (stem(basename_of(token)) == "cs2") {
                    match = true;
                    break;
                }
            }
        }
        if (!match) continue;

        out.pid = pid;
        out.exe = exe;
        out.comm = comm.empty() ? exe_base : comm;
        const std::string probe = lower(out.exe + " " + cmdline);
        const std::string lower_comm = lower(out.comm);
        out.wine_like =
            (lower_comm.size() >= 4 &&
             lower_comm.compare(lower_comm.size() - 4, 4, ".exe") == 0) ||
            probe.find("wine") != std::string::npos ||
            probe.find("proton") != std::string::npos;
        found = true;
        break;
    }
    ::closedir(proc);
    return found;
}

} // namespace

InjectResult run_inject() {
    InjectResult result;
    result.mode = "HELPER";

    Target target;
    if (!find_target(target)) {
        result.error = "cs2 process not found";
        result.add(" !! ", LogKind::Warn, "target process: cs2 / cs2.exe not running");
        return result;
    }
    result.pid = target.pid;
    result.add(" OK ", LogKind::Ok,
               "target: " + target.comm + " (pid " + std::to_string(target.pid) + ")");
    if (target.wine_like) {
        result.add(" .. ", LogKind::Info, "proton/wine target: memory via /proc");
    }

    // Native Linux CS2: perform a real in-process injection by dlopen'ing
    // cs2-cheat.so inside the running game with ptrace. The cheat then runs
    // inside the CS2 process and the overlay is embedded into its window.
    if (!target.wine_like) {
        const std::string library = updater::cheat_library_path();
        if (!library.empty() && ::access(library.c_str(), R_OK) == 0) {
            result.add(" .. ", LogKind::Info, "injecting cs2-cheat.so into cs2 via dlopen");
            std::string inject_error;
            if (inject_shared_library_linux(target.pid, library, inject_error)) {
                result.mode = "ELF";
                result.add(" OK ", LogKind::Ok, "cs2-cheat.so loaded inside cs2");
                result.ok = true;
                return result;
            }
            result.add(" !! ", LogKind::Warn,
                       "native dlopen inject failed: " + inject_error);
            result.add(" .. ", LogKind::Info, "falling back to helper process");
        } else {
            result.add(" .. ", LogKind::Info,
                       "cs2-cheat.so missing; falling back to helper process");
        }
    } else {
        result.add(" .. ", LogKind::Info,
                   "proton/wine: helper attaches to game and embeds into its window");
    }

    const std::string cheat = updater::cheat_binary_path();
    if (cheat.empty() || ::access(cheat.c_str(), X_OK) != 0) {
        result.error = "cs2-cheat binary missing";
        result.add(" !! ", LogKind::Error, "inject payload missing: cs2-cheat");
        return result;
    }

    // Keep helper output for diagnostics next to offsets.ini.
    const std::string offsets_path = offsets::codec::default_offsets_path();
    const std::size_t slash = offsets_path.find_last_of('/');
    const std::string data_dir = slash == std::string::npos ? "." : offsets_path.substr(0, slash);
    const std::string log_path = data_dir + "/cheat.log";
    offsets::codec::ensure_parent_dir(log_path);

    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        result.error = "pipe failed";
        result.add(" !! ", LogKind::Error, "cannot create exec pipe");
        return result;
    }

    const std::string pid_text = std::to_string(target.pid);
    const pid_t child = ::fork();
    if (child < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        result.error = "fork failed";
        result.add(" !! ", LogKind::Error, "cannot spawn cs2-cheat helper");
        return result;
    }

    if (child == 0) {
        ::close(pipefd[0]);
        ::setsid();

        const int in_fd = ::open("/dev/null", O_RDONLY);
        if (in_fd >= 0) {
            ::dup2(in_fd, STDIN_FILENO);
            if (in_fd > STDERR_FILENO) ::close(in_fd);
        }
        const int out_fd = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (out_fd >= 0) {
            ::dup2(out_fd, STDOUT_FILENO);
            ::dup2(out_fd, STDERR_FILENO);
            if (out_fd > STDERR_FILENO) ::close(out_fd);
        }

        ::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
        std::vector<char*> args;
        args.push_back(const_cast<char*>(cheat.c_str()));
        args.push_back(const_cast<char*>("--pid"));
        args.push_back(const_cast<char*>(pid_text.c_str()));
        args.push_back(nullptr);
        ::execv(cheat.c_str(), args.data());
        const int err = errno;
        (void)!::write(pipefd[1], &err, sizeof(err));
        ::_exit(127);
    }

    ::close(pipefd[1]);
    int child_errno = 0;
    ssize_t n = 0;
    do {
        n = ::read(pipefd[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    ::close(pipefd[0]);

    if (n > 0) {
        result.error = "cannot launch cs2-cheat binary";
        result.add(" !! ", LogKind::Error, "exec cs2-cheat failed (errno " + std::to_string(child_errno) + ")");
        return result;
    }

    result.add(" .. ", LogKind::Info, "spawned cs2-cheat helper (pid " + std::to_string(child) + ")");

    // Give the helper a moment to attach so obvious failures surface in the UI.
    ::usleep(350000);
    int status = 0;
    const pid_t exited = ::waitpid(child, &status, WNOHANG);
    if (exited == child && WIFEXITED(status) && WEXITSTATUS(status) != 0) {
        result.error = "cs2-cheat failed to attach (see cheat.log)";
        result.add(" !! ", LogKind::Error,
                   "helper exited with code " + std::to_string(WEXITSTATUS(status)));
        return result;
    }

    result.ok = true;
    return result;
}

} // namespace x3d

#endif // __linux__
