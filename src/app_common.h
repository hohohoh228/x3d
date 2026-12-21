#pragma once

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winreg.h>
#else
#include <sys/utsname.h>
#include <unistd.h>
#include <cctype>
#include <fstream>
#endif

namespace x3d {

constexpr int kWindowW = 600;
constexpr int kWindowH = 452;
constexpr const char* kVersion = "v0.9.11";
constexpr const char* kCheatVersion = "v0.9.11";

enum class Op { None, Inject, Update };

enum class LogKind { Ok, Info, Warn, Error };

enum class OsFamily { Windows, Linux, Unknown };

struct PlatformInfo {
    OsFamily family = OsFamily::Unknown;
    std::string os_title;     // "Windows 11", "Nyarch Linux (arch)"
    std::string variant;      // "24H2 (build 26100)", "rolling"
    std::string arch;         // "x64", "x86_64"
    std::string kernel;       // "26100", "7.2.9-arch1-1"
    std::string host_line;    // "Linux // Nyarch Linux (arch) // x86_64"
    std::string log_label;    // compact line for the log panel
    std::string inject_mode;  // "WINDOWS" / "LINUX"

    bool is_windows() const { return family == OsFamily::Windows; }
    bool is_linux() const { return family == OsFamily::Linux; }
};

namespace detail {

#if defined(_WIN32)

struct OsVersionInfoW {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
};

using RtlGetVersionFn = LONG(WINAPI*)(OsVersionInfoW*);

inline std::string wide_to_utf8(const wchar_t* data) {
    if (!data || !*data) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, data, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return std::string();
    std::string out(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, data, -1, &out[0], len, nullptr, nullptr);
    return out;
}

inline std::string windows_arch() {
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
#ifdef PROCESSOR_ARCHITECTURE_ARM64
        case PROCESSOR_ARCHITECTURE_ARM64: return "arm64";
#endif
        case PROCESSOR_ARCHITECTURE_AMD64: return "x64";
        case PROCESSOR_ARCHITECTURE_INTEL: return "x86";
        case PROCESSOR_ARCHITECTURE_ARM: return "arm";
        default: return "unknown";
    }
}

inline PlatformInfo detect_windows() {
    PlatformInfo info;
    info.family = OsFamily::Windows;
    info.inject_mode = "WINDOWS";

    ULONG major = 10;
    ULONG minor = 0;
    ULONG build = 0;
    bool got_version = false;

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (fn) {
            OsVersionInfoW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0) {
                major = vi.dwMajorVersion;
                minor = vi.dwMinorVersion;
                build = vi.dwBuildNumber;
                got_version = true;
            }
        }
    }
    if (!got_version) {
        const DWORD v = GetVersion();
        major = LOBYTE(LOWORD(v));
        minor = HIBYTE(LOWORD(v));
        build = static_cast<ULONG>(HIWORD(v) & 0xFFFF);
    }

    std::string title;
    if (build >= 22000) {
        title = "Windows 11";
    } else if (build >= 10240) {
        title = "Windows 10";
    } else if (build == 9600) {
        title = "Windows 8.1";
    } else if (build == 9200) {
        title = "Windows 8";
    } else if (major == 6 && minor == 1) {
        title = "Windows 7";
    } else if (major == 6 && minor == 0) {
        title = "Windows Vista";
    } else if (major == 5 && minor == 1) {
        title = "Windows XP";
    } else {
        title = "Windows " + std::to_string(major) + "." + std::to_string(minor);
    }

    // DisplayVersion ("24H2", "22H2", ...) comes from the registry.
    // ProductName is intentionally ignored: on Windows 11 it may still say "Windows 10".
    wchar_t display_version[64] = {};
    DWORD size = sizeof(display_version);
    std::string dv;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                     L"DisplayVersion", RRF_RT_REG_SZ, nullptr, display_version, &size) == ERROR_SUCCESS) {
        dv = wide_to_utf8(display_version);
    }

    const std::string build_text = std::to_string(build);
    const std::string variant = dv.empty() ? ("build " + build_text)
                                           : (dv + " (build " + build_text + ")");

    info.os_title = title;
    info.variant = variant;
    info.kernel = build_text;
    info.arch = windows_arch();
    info.host_line = title + " // " + variant + " // " + info.arch;
    info.log_label = title + " " + variant + " // " + info.arch;
    return info;
}

#else // Linux / POSIX

struct OsReleaseFields {
    std::string name;
    std::string pretty_name;
    std::string id;
    std::string id_like;
    std::string version_id;
    std::string version_codename;
    std::string version;
    std::string build_id;
};

inline std::string trim_ws(const std::string& in) {
    std::size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    std::size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

inline std::string strip_quotes(const std::string& in) {
    if (in.size() >= 2 && ((in.front() == '"' && in.back() == '"') ||
                           (in.front() == '\'' && in.back() == '\''))) {
        return in.substr(1, in.size() - 2);
    }
    return in;
}

inline OsReleaseFields read_os_release() {
    OsReleaseFields fields;
    const char* paths[] = {"/etc/os-release", "/usr/lib/os-release"};
    for (const char* path : paths) {
        std::ifstream file(path);
        if (!file) continue;
        std::string line;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            line = trim_ws(line);
            if (line.empty() || line[0] == '#') continue;
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq);
            const std::string value = strip_quotes(trim_ws(line.substr(eq + 1)));
            if (key == "NAME") fields.name = value;
            else if (key == "PRETTY_NAME") fields.pretty_name = value;
            else if (key == "ID") fields.id = value;
            else if (key == "ID_LIKE") fields.id_like = value;
            else if (key == "VERSION_ID") fields.version_id = value;
            else if (key == "VERSION_CODENAME") fields.version_codename = value;
            else if (key == "VERSION") fields.version = value;
            else if (key == "BUILD_ID") fields.build_id = value;
        }
        break;
    }
    return fields;
}

inline std::string first_token(const std::string& in) {
    std::size_t i = 0;
    while (i < in.size() && std::isspace(static_cast<unsigned char>(in[i]))) ++i;
    std::size_t j = i;
    while (j < in.size() && !std::isspace(static_cast<unsigned char>(in[j]))) ++j;
    return in.substr(i, j - i);
}

inline std::string lower_ascii(std::string in) {
    for (char& c : in) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return in;
}

inline bool contains_word(const std::string& haystack, const std::string& word) {
    if (word.empty()) return true;
    const std::string hay = lower_ascii(haystack);
    const std::string needle = lower_ascii(word);
    std::size_t i = 0;
    while (i < hay.size()) {
        while (i < hay.size() && !std::isalnum(static_cast<unsigned char>(hay[i]))) ++i;
        std::size_t j = i;
        while (j < hay.size() && std::isalnum(static_cast<unsigned char>(hay[j]))) ++j;
        if (j > i && hay.compare(i, j - i, needle) == 0) return true;
        i = j;
    }
    return false;
}

inline std::string normalize_linux_arch(const std::string& machine) {
    if (machine.empty()) return "unknown";
    if (machine == "aarch64" || machine == "arm64") return "arm64";
    if (machine == "i386" || machine == "i486" || machine == "i586" || machine == "i686") return "x86";
    return machine;
}

inline PlatformInfo detect_linux() {
    PlatformInfo info;
    info.family = OsFamily::Linux;
    info.inject_mode = "LINUX";

    utsname uts{};
    std::string machine = "unknown";
    std::string release = "unknown";
    if (uname(&uts) == 0) {
        machine = uts.machine;
        release = uts.release;
    }

    const OsReleaseFields f = read_os_release();
    std::string title = !f.pretty_name.empty() ? f.pretty_name : (!f.name.empty() ? f.name : "Linux");
    if (!f.version_id.empty() && title.find(f.version_id) == std::string::npos) {
        title += " " + f.version_id;
    }
    if (!f.version_codename.empty() && title.find(f.version_codename) == std::string::npos) {
        title += " (" + f.version_codename + ")";
    }

    // Show the base distro when PRETTY_NAME does not mention it (Nyarch -> arch,
    // EndeavourOS -> arch-based, Linux Mint -> ubuntu-based, etc.).
    std::string base;
    bool based_on_other = false;
    if (!f.id_like.empty()) {
        base = first_token(f.id_like);
        based_on_other = true;
    }
    if (base.empty()) {
        base = f.id;
    }
    if (!base.empty() && !contains_word(title, base)) {
        title += " (" + base + (based_on_other ? "-based" : "") + ")";
    }

    info.os_title = title;
    info.variant = !f.build_id.empty() ? f.build_id : f.version_id;
    info.kernel = release;
    info.arch = normalize_linux_arch(machine);
    info.host_line = "Linux // " + title + " // " + info.arch;
    info.log_label = title + " // " + info.arch + " // kernel " + info.kernel;
    return info;
}

#endif

inline PlatformInfo detect_platform() {
#if defined(_WIN32)
    return detect_windows();
#elif defined(__linux__)
    return detect_linux();
#else
    PlatformInfo info;
    info.family = OsFamily::Unknown;
    info.inject_mode = "UNKNOWN";
    info.os_title = "Unknown OS";
    info.arch = "unknown";
    info.kernel = "unknown";
    info.host_line = "Unknown OS // unknown";
    info.log_label = "Unknown OS // unknown";
    return info;
#endif
}

} // namespace detail

inline const PlatformInfo& platform_info() {
    static const PlatformInfo info = detail::detect_platform();
    return info;
}

inline const char* platform_label() {
    return platform_info().log_label.c_str();
}

inline const char* runtime_backend_label() {
#if defined(_WIN32)
    return "win32 // gdi";
#elif defined(__linux__)
    return "gtk3 // cairo";
#else
    return "unknown";
#endif
}

struct LogLine {
    std::string tag;   // " OK ", " .. ", " >> ", " !! "
    LogKind kind;
    std::string text;
};

struct AppState {
    Op op = Op::None;
    int progress = 0;
    int stage = 0;
    bool cursor_on = true;
    bool wait_for_update = false;
    bool wait_for_inject = false;
    bool outdated = false;
    bool app_outdated = false;
    bool cheat_outdated = false;
    std::string local_app_version = kVersion;
    std::string latest_app_version;
    std::string local_cheat_version;
    std::string latest_cheat_version;
    std::string latest_version;
    std::vector<LogLine> logs;

    AppState() { reset_logs(); }

    bool busy() const { return op != Op::None; }

    void add_log(const char* tag, LogKind kind, const std::string& text) {
        logs.push_back(LogLine{tag, kind, text});
        while (logs.size() > 5) {
            logs.erase(logs.begin());
        }
    }

    void reset_logs() {
        logs.clear();
        const PlatformInfo& info = platform_info();
        add_log(" OK ", LogKind::Ok, "x3d initialized");
        add_log(" OK ", LogKind::Ok, "host: " + info.log_label);
        add_log(" OK ", LogKind::Ok, "inject mode: " + info.inject_mode);
        add_log(" .. ", LogKind::Info, "awaiting operator input");
    }

    void start(Op new_op) {
        if (busy()) return;
        op = new_op;
        progress = 0;
        stage = 0;
        wait_for_update = (op == Op::Update);
        wait_for_inject = (op == Op::Inject);
        if (op == Op::Inject) {
            add_log(" >> ", LogKind::Info, "starting injection sequence...");
        } else if (op == Op::Update) {
            add_log(" >> ", LogKind::Info, "checking x3d + cheat updates...");
        }
    }

    // Advances the current operation. Returns false when the operation finishes.
    bool tick() {
        if (!busy()) return false;

        if (op == Op::Update && wait_for_update) {
            // Real network work runs on a worker thread; the bar fills up to
            // 88% and waits for the result (finish_update()).
            if (progress < 88) {
                progress += 3;
                if (progress > 88) progress = 88;
            }
            if (stage == 0 && progress >= 22) {
                stage = 1;
                add_log(" .. ", LogKind::Info, "checking latest GitHub release...");
            }
            if (stage == 1 && progress >= 55) {
                stage = 2;
                add_log(" .. ", LogKind::Info, "updating x3d / cheat / icons...");
            }
            return true;
        }

        if (op == Op::Inject && wait_for_inject) {
            // Real inject work runs on a worker thread; the bar fills up to
            // 88% and waits for the result (finish_inject()).
            if (progress < 88) {
                progress += 3;
                if (progress > 88) progress = 88;
            }
            if (stage == 0 && progress >= 22) {
                stage = 1;
                add_log(" .. ", LogKind::Info, "scanning for target process...");
            }
            if (stage == 1 && progress >= 55) {
                stage = 2;
                add_log(" .. ", LogKind::Info, "preparing injector module...");
            }
            return true;
        }

        progress += 3;
        if (progress > 100) progress = 100;
        return true;
    }

    void finish_update(bool ok) {
        wait_for_update = false;
        progress = ok ? 100 : 0;
        stage = 0;
        op = Op::None;
    }

    void finish_inject(bool ok) {
        wait_for_inject = false;
        progress = ok ? 100 : 0;
        stage = 0;
        op = Op::None;
    }

    std::string meta_text() const {
        if (outdated) {
            return "OUTDATED // update: " +
                   (latest_version.empty() ? latest_cheat_version : latest_version);
        }
        return std::string("INJECT // ") + platform_info().inject_mode;
    }

    std::string status_text() const {
        switch (op) {
            case Op::Inject: return "INJECTING";
            case Op::Update: return "UPDATING";
            default: return "READY";
        }
    }

    std::string progress_bar() const {
        constexpr int kCells = 22;
        const int filled = (progress * kCells + 50) / 100;
        std::string bar = "[";
        for (int i = 0; i < kCells; ++i) {
            bar += (i < filled) ? "\xE2\x96\x88" : "\xE2\x96\x91"; // U+2588 / U+2591
        }
        bar += "] ";
        char pct[8];
        std::snprintf(pct, sizeof(pct), "%3d%%", progress);
        bar += pct;
        return bar;
    }
};

} // namespace x3d
