#include "offsets/codec.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/stat.h>
#include <sys/types.h>
#endif

namespace offsets::codec {

namespace {

std::string g_data_dir_override;

} // namespace

void set_data_dir_override(const std::string& dir) {
    g_data_dir_override = dir;
    while (g_data_dir_override.size() > 1 &&
           (g_data_dir_override.back() == '/' || g_data_dir_override.back() == '\\')) {
        g_data_dir_override.pop_back();
    }
}

namespace {

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

std::string trim(const std::string& in) {
    std::size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    std::size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// Extracts the contributed address from a cs2-dumper line such as
//   constexpr std::ptrdiff_t dwEntityList = 0x27145B0;
//   constexpr std::ptrdiff_t m_iHealth = 0x34C; // int32
bool parse_assignment(const std::string& line, std::string& name, std::uintptr_t& value) {
    const std::string marker = "constexpr ";
    std::size_t pos = line.find(marker);
    if (pos == std::string::npos) return false;
    pos += marker.size();

    auto skip_ws = [&]() {
        while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) ++pos;
    };
    skip_ws();

    // Type name (e.g. std::ptrdiff_t).
    const std::size_t type_start = pos;
    while (pos < line.size() && !std::isspace(static_cast<unsigned char>(line[pos])) &&
           line[pos] != '=') {
        ++pos;
    }
    if (pos == type_start) return false;
    skip_ws();

    const std::size_t name_start = pos;
    while (pos < line.size() && is_ident_char(line[pos])) ++pos;
    if (pos == name_start) return false;
    name = line.substr(name_start, pos - name_start);

    skip_ws();
    if (pos >= line.size() || line[pos] != '=') return false;
    ++pos;
    skip_ws();
    if (pos + 1 >= line.size() || line[pos] != '0' || (line[pos + 1] != 'x' && line[pos + 1] != 'X')) {
        return false;
    }
    pos += 2;

    const std::uintptr_t kMax = static_cast<std::uintptr_t>(-1);
    std::uintptr_t result = 0;
    bool any = false;
    while (pos < line.size() && std::isxdigit(static_cast<unsigned char>(line[pos]))) {
        const char c = line[pos];
        int digit = 0;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else digit = c - 'A' + 10;
        if (result > (kMax - static_cast<std::uintptr_t>(digit)) / 16) return false;
        result = result * 16 + static_cast<std::uintptr_t>(digit);
        any = true;
        ++pos;
    }
    if (!any) return false;

    value = result;
    return true;
}

bool namespace_opens(const std::string& line, std::string& name) {
    const std::string marker = "namespace ";
    std::size_t pos = line.find(marker);
    if (pos == std::string::npos) return false;
    if (pos > 0 && is_ident_char(line[pos - 1])) return false;
    pos += marker.size();
    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) ++pos;
    const std::size_t start = pos;
    while (pos < line.size() && is_ident_char(line[pos])) ++pos;
    if (pos == start) return false;
    name = line.substr(start, pos - start);
    return true;
}

std::string extract_dump_time(const std::string& line) {
    const std::size_t comment = line.find("//");
    if (comment == std::string::npos) return std::string();
    std::string text = trim(line.substr(comment + 2));
    const std::size_t utc = text.find(" UTC");
    if (utc == std::string::npos) return std::string();
    // Drop the fractional seconds: "19:37:53.981484600 UTC" -> "19:37:53 UTC".
    const std::size_t dot = text.find('.');
    if (dot != std::string::npos && dot < utc) {
        text.erase(dot, utc - dot);
    }
    return text;
}

bool ensure_dir_path(const std::string& dir) {
    if (dir.empty()) return true;
#ifdef _WIN32
    // Convert to wide and create recursively.
    const int len = MultiByteToWideChar(CP_UTF8, 0, dir.data(), static_cast<int>(dir.size()), nullptr, 0);
    if (len <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, dir.data(), static_cast<int>(dir.size()), &wide[0], len);
    for (wchar_t& c : wide) {
        if (c == L'/') c = L'\\';
    }
    while (wide.size() > 3 && wide.back() == L'\\') wide.pop_back();
    const std::size_t sep = wide.find_last_of(L'\\');
    if (sep != std::wstring::npos && sep > 2) {
        if (!ensure_dir_path(dir.substr(0, dir.find_last_of("\\/")))) return false;
    }
    if (CreateDirectoryW(wide.c_str(), nullptr)) return true;
    const DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        const DWORD attrs = GetFileAttributesW(wide.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return false;
#else
    std::string prefix;
    prefix.reserve(dir.size());
    for (std::size_t i = 0; i < dir.size(); ++i) {
        prefix += dir[i];
        if (dir[i] == '/' && prefix.size() > 1) {
            if (::mkdir(prefix.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    }
    if (::mkdir(prefix.c_str(), 0755) != 0 && errno != EEXIST) return false;
    struct stat st{};
    return ::stat(prefix.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

#ifdef _WIN32
std::string narrow_utf8(const std::wstring& in) {
    if (in.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), &out[0], len,
                        nullptr, nullptr);
    return out;
}

std::wstring widen_utf8(const std::string& in) {
    if (in.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), &out[0], len);
    return out;
}

std::wstring lower_wide(std::wstring in) {
    for (wchar_t& c : in) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return in;
}
#endif

} // namespace

bool parse_offsets_hpp(const std::string& text, Snapshot& out, std::string* error) {
    if (text.empty()) return fail(error, "empty offsets.hpp");

    std::vector<std::string> scopes;
    bool got_entity_list = false;
    bool got_local_controller = false;
    bool got_local_pawn = false;
    bool got_view_matrix = false;

    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        if (out.dump_time.empty()) {
            const std::string stamp = extract_dump_time(line);
            if (!stamp.empty()) out.dump_time = stamp;
        }

        std::string ns;
        if (namespace_opens(line, ns)) {
            scopes.push_back(ns);
            continue;
        }
        const std::string trimmed = trim(line);
        if (!trimmed.empty() && trimmed[0] == '}') {
            if (!scopes.empty()) scopes.pop_back();
            continue;
        }

        std::string name;
        std::uintptr_t value = 0;
        if (!parse_assignment(line, name, value)) continue;
        if (scopes.empty() || scopes.back() != "client_dll") continue;

        if (name == "dwEntityList") {
            out.dwEntityList = value;
            got_entity_list = true;
        } else if (name == "dwGlobalVars") {
            out.dwGlobalVars = value;
        } else if (name == "dwLocalPlayerController") {
            out.dwLocalPlayerController = value;
            got_local_controller = true;
        } else if (name == "dwLocalPlayerPawn") {
            out.dwLocalPlayerPawn = value;
            got_local_pawn = true;
        } else if (name == "dwViewMatrix") {
            out.dwViewMatrix = value;
            got_view_matrix = true;
        } else if (name == "dwViewAngles") {
            out.dwViewAngles = value;
        } else if (name == "dwCSGOInput") {
            out.dwCSGOInput = value;
        }
    }

    if (!got_entity_list) return fail(error, "missing dwEntityList in offsets.hpp");
    if (!got_local_controller) return fail(error, "missing dwLocalPlayerController in offsets.hpp");
    if (!got_local_pawn) return fail(error, "missing dwLocalPlayerPawn in offsets.hpp");
    if (!got_view_matrix) return fail(error, "missing dwViewMatrix in offsets.hpp");
    if (out.dump_time.empty()) out.dump_time = "unknown";
    return true;
}

bool parse_client_dll_hpp(const std::string& text, Snapshot& out, std::string* error) {
    if (text.empty()) return fail(error, "empty client_dll.hpp");

    std::vector<std::string> scopes;
    bool got_health = false;
    bool got_team = false;

    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        std::string ns;
        if (namespace_opens(line, ns)) {
            scopes.push_back(ns);
            continue;
        }
        const std::string trimmed = trim(line);
        if (!trimmed.empty() && trimmed[0] == '}') {
            if (!scopes.empty()) scopes.pop_back();
            continue;
        }

        std::string name;
        std::uintptr_t value = 0;
        if (!parse_assignment(line, name, value)) continue;
        if (scopes.empty()) continue;
        const std::string& scope = scopes.back();

        if (name == "m_vecAbsVelocity" || name == "m_vecVelocity") {
            out.m_vecAbsVelocity = value;
            continue;
        }

        if (scope == "C_BaseEntity") {
            if (name == "m_iHealth") {
                out.m_iHealth = value;
                got_health = true;
            } else if (name == "m_iTeamNum") {
                out.m_iTeamNum = value;
                got_team = true;
            } else if (name == "m_pGameSceneNode") {
                out.m_pGameSceneNode = value;
            } else if (name == "m_lifeState") {
                out.m_lifeState = value;
            } else if (name == "m_pCollision") {
                out.m_pCollision = value;
            }
        } else if (scope == "CGameSceneNode") {
            if (name == "m_vecAbsOrigin") {
                out.m_vecAbsOrigin = value;
            } else if (name == "m_bDormant") {
                out.m_bDormant = value;
            }
        } else if (scope == "CCollisionProperty") {
            if (name == "m_vecMins") {
                out.m_vecMins = value;
            } else if (name == "m_vecMaxs") {
                out.m_vecMaxs = value;
            }
        } else if (scope == "CCSPlayerController" || scope == "C_CSPlayerController") {
            if (name == "m_hPlayerPawn") {
                out.m_hPlayerPawn = value;
            } else if (name == "m_iPing") {
                out.m_iPing = value;
            }
        }
    }

    if (!got_health) return fail(error, "missing m_iHealth in client_dll.hpp");
    if (!got_team) return fail(error, "missing m_iTeamNum in client_dll.hpp");
    return true;
}

std::string serialize(const Snapshot& snapshot) {
    char buf[64];
    std::string out;
    out += "# x3d offsets - generated by UPDATE (source: cs2-dumper)\n";
    out += "version=1\n";
    out += "updated_at=" + now_utc() + "\n";
    out += "dump_time=" + snapshot.dump_time + "\n";
    out += "source=https://github.com/a2x/cs2-dumper\n";

    auto add = [&](const char* key, std::uintptr_t value) {
        std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
        out += key;
        out += '=';
        out += buf;
        out += '\n';
    };
    add("dwEntityList", snapshot.dwEntityList);
    add("dwGlobalVars", snapshot.dwGlobalVars);
    add("dwLocalPlayerController", snapshot.dwLocalPlayerController);
    add("dwLocalPlayerPawn", snapshot.dwLocalPlayerPawn);
    add("dwViewMatrix", snapshot.dwViewMatrix);
    add("dwViewAngles", snapshot.dwViewAngles);
    add("dwCSGOInput", snapshot.dwCSGOInput);
    add("m_iHealth", snapshot.m_iHealth);
    add("m_iTeamNum", snapshot.m_iTeamNum);
    add("m_hPlayerPawn", snapshot.m_hPlayerPawn);
    add("m_pGameSceneNode", snapshot.m_pGameSceneNode);
    add("m_vecAbsOrigin", snapshot.m_vecAbsOrigin);
    add("m_bDormant", snapshot.m_bDormant);
    add("m_lifeState", snapshot.m_lifeState);
    add("m_vecAbsVelocity", snapshot.m_vecAbsVelocity);
    add("m_iPing", snapshot.m_iPing);
    add("m_pCollision", snapshot.m_pCollision);
    add("m_vecMins", snapshot.m_vecMins);
    add("m_vecMaxs", snapshot.m_vecMaxs);
    return out;
}

bool deserialize(const std::string& text, Snapshot& out, std::string* error) {
    struct Field {
        const char* name;
        std::uintptr_t* target;
        bool found;
        bool required;
    };
    Field fields[] = {
        {"dwEntityList", &out.dwEntityList, false, true},
        {"dwGlobalVars", &out.dwGlobalVars, false, false},
        {"dwLocalPlayerController", &out.dwLocalPlayerController, false, true},
        {"dwLocalPlayerPawn", &out.dwLocalPlayerPawn, false, true},
        {"dwViewMatrix", &out.dwViewMatrix, false, true},
        {"dwViewAngles", &out.dwViewAngles, false, false},
        {"dwCSGOInput", &out.dwCSGOInput, false, false},
        {"m_iHealth", &out.m_iHealth, false, true},
        {"m_iTeamNum", &out.m_iTeamNum, false, true},
        {"m_hPlayerPawn", &out.m_hPlayerPawn, false, false},
        {"m_pGameSceneNode", &out.m_pGameSceneNode, false, false},
        {"m_vecAbsOrigin", &out.m_vecAbsOrigin, false, false},
        {"m_bDormant", &out.m_bDormant, false, false},
        {"m_lifeState", &out.m_lifeState, false, false},
        {"m_vecAbsVelocity", &out.m_vecAbsVelocity, false, false},
        {"m_iPing", &out.m_iPing, false, false},
        {"m_pCollision", &out.m_pCollision, false, false},
        {"m_vecMins", &out.m_vecMins, false, false},
        {"m_vecMaxs", &out.m_vecMaxs, false, false},
    };

    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;

        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (key.empty()) continue;

        if (key == "dump_time") {
            out.dump_time = value;
            continue;
        }

        for (Field& field : fields) {
            if (key != field.name) continue;
            if (value.size() < 3 || value[0] != '0' || (value[1] != 'x' && value[1] != 'X')) {
                return fail(error, "invalid value for " + key);
            }
            char* endp = nullptr;
            errno = 0;
            const unsigned long long parsed = std::strtoull(value.c_str() + 2, &endp, 16);
            if (errno != 0 || endp == value.c_str() + 2 || *endp != '\0') {
                return fail(error, "invalid value for " + key);
            }
            *field.target = static_cast<std::uintptr_t>(parsed);
            field.found = true;
            break;
        }
    }

    for (const Field& field : fields) {
        if (field.required && !field.found) {
            return fail(error, std::string("missing ") + field.name);
        }
    }
    if (out.dump_time.empty()) out.dump_time = "unknown";
    return true;
}

bool read_file(const std::string& path, std::string& out, std::string* error) {
    out.clear();
#ifdef _WIN32
    const std::wstring wpath = widen_utf8(path);
    if (wpath.empty()) return fail(error, "invalid path");
    HANDLE file = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail(error, "file not found");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        return fail(error, "file too large");
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    BOOL ok = TRUE;
    if (!out.empty()) {
        ok = ReadFile(file, &out[0], static_cast<DWORD>(out.size()), &read, nullptr);
    }
    CloseHandle(file);
    if (!ok || read != out.size()) return fail(error, "read failed");
    return true;
#else
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return fail(error, "file not found");
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return fail(error, "read failed");
    }
    const long size = std::ftell(file);
    if (size < 0 || size > 16 * 1024 * 1024) {
        std::fclose(file);
        return fail(error, "file too large");
    }
    std::rewind(file);
    out.resize(static_cast<std::size_t>(size));
    const std::size_t read = out.empty() ? 0 : std::fread(&out[0], 1, out.size(), file);
    std::fclose(file);
    if (read != out.size()) return fail(error, "read failed");
    return true;
#endif
}

bool write_file(const std::string& path, const std::string& text, std::string* error) {
#ifdef _WIN32
    const std::wstring wpath = widen_utf8(path);
    if (wpath.empty()) return fail(error, "invalid path");
    HANDLE file = CreateFileW(wpath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return fail(error, "cannot create file");
    DWORD written = 0;
    BOOL ok = TRUE;
    if (!text.empty()) {
        ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    }
    CloseHandle(file);
    if (!ok || written != text.size()) return fail(error, "write failed");
    return true;
#else
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return fail(error, "cannot create file");
    const std::size_t written = text.empty() ? 0 : std::fwrite(text.data(), 1, text.size(), file);
    const bool closed = std::fclose(file) == 0;
    if (written != text.size() || !closed) return fail(error, "write failed");
    return true;
#endif
}

bool ensure_parent_dir(const std::string& path) {
    const std::size_t sep = path.find_last_of("\\/");
    if (sep == std::string::npos || sep == 0) return true;
    return ensure_dir_path(path.substr(0, sep));
}

bool file_exists(const std::string& path) {
    if (path.empty()) return false;
#ifdef _WIN32
    const std::wstring wpath = widen_utf8(path);
    if (wpath.empty()) return false;
    const DWORD attrs = GetFileAttributesW(wpath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#endif
}

bool dir_exists(const std::string& path) {
    if (path.empty()) return false;
#ifdef _WIN32
    const std::wstring wpath = widen_utf8(path);
    if (wpath.empty()) return false;
    const DWORD attrs = GetFileAttributesW(wpath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

std::string now_utc() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", &tm);
    return std::string(buf);
}

std::string default_offsets_path() {
#ifdef _WIN32
    if (!g_data_dir_override.empty()) {
        return g_data_dir_override + "\\offsets.ini";
    }
    wchar_t buf[4096] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len > 0 && len < std::size(buf)) {
        std::wstring exe_path(buf, len);
        const std::size_t slash = exe_path.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring dir = exe_path.substr(0, slash);
            const std::size_t dir_slash = dir.find_last_of(L"\\/");
            const std::wstring leaf = (dir_slash == std::wstring::npos) ? dir : dir.substr(dir_slash + 1);
            // Installed layout: %LOCALAPPDATA%\x3d\cheat\cs2-cheat.exe -> offsets.ini lives one level up.
            if (lower_wide(leaf) == L"cheat" && dir_slash != std::wstring::npos && dir_slash > 0) {
                dir = dir.substr(0, dir_slash);
            }
            return narrow_utf8(dir + L"\\offsets.ini");
        }
    }
    wchar_t local[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, static_cast<DWORD>(std::size(local)));
    if (n > 0 && n < std::size(local)) {
        return narrow_utf8(std::wstring(local, n) + L"\\x3d\\offsets.ini");
    }
    return "offsets.ini";
#else
    if (!g_data_dir_override.empty()) {
        return g_data_dir_override + "/offsets.ini";
    }
    const char* xdg = std::getenv("XDG_DATA_HOME");
    std::string base;
    if (xdg && *xdg) {
        base = xdg;
    } else {
        const char* home = std::getenv("HOME");
        base = (home && *home) ? (std::string(home) + "/.local/share") : ".";
    }
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    return base + "/x3d/offsets.ini";
#endif
}

} // namespace offsets::codec
