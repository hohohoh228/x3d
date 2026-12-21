#include "offsets/updater.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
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
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "offsets/codec.h"
#include "offsets/http.h"
#include "offsets/offsets.h"

namespace updater {

namespace {

constexpr const char* kOffsetsUrl =
    "https://raw.githubusercontent.com/a2x/cs2-dumper/main/output/offsets.hpp";
constexpr const char* kClientDllUrl =
    "https://raw.githubusercontent.com/a2x/cs2-dumper/main/output/client_dll.hpp";
constexpr const char* kManifestUrl =
    "https://github.com/hohohoh228/x3d/releases/latest/download/version.json";
// Manifest from the repository folder release/version.json: editing the number
// there (via GitHub web UI / git) is picked up as well.
constexpr const char* kRepoManifestUrl =
    "https://raw.githubusercontent.com/hohohoh228/x3d/main/release/version.json";

UpdateResult failure(const std::string& error) {
    UpdateResult result;
    result.ok = false;
    result.error = error;
    return result;
}

std::string trim(const std::string& in) {
    std::size_t a = 0;
    while (a < in.size() && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    std::size_t b = in.size();
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return in.substr(a, b - a);
}

std::string parent_dir(const std::string& path) {
    const std::size_t sep = path.find_last_of("\\/");
    if (sep == std::string::npos) return ".";
    if (sep == 0) return "/";
    return path.substr(0, sep);
}

char path_sep(const std::string& reference) {
    return reference.find('\\') != std::string::npos ? '\\' : '/';
}

bool json_get_string(const std::string& text, const std::string& key, std::string& out) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
    if (pos >= text.size() || text[pos] != ':') return false;
    ++pos;
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
    if (pos >= text.size() || text[pos] != '"') return false;
    ++pos;
    std::string value;
    while (pos < text.size()) {
        const char c = text[pos++];
        if (c == '"') {
            out = value;
            return true;
        }
        if (c == '\\' && pos < text.size()) {
            const char esc = text[pos++];
            switch (esc) {
                case 'n': value += '\n'; break;
                case 't': value += '\t'; break;
                case 'r': value += '\r'; break;
                case '"': value += '"'; break;
                case '\\': value += '\\'; break;
                case '/': value += '/'; break;
                default: value += esc; break;
            }
        } else {
            value += c;
        }
    }
    return false;
}

std::vector<int> version_parts(const std::string& version) {
    std::vector<int> parts;
    std::size_t i = 0;
    while (i < version.size()) {
        if (!std::isdigit(static_cast<unsigned char>(version[i]))) {
            ++i;
            continue;
        }
        int value = 0;
        while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i]))) {
            if (value < 100000) value = value * 10 + (version[i] - '0');
            ++i;
        }
        parts.push_back(value);
    }
    return parts;
}

bool same_offsets(const offsets::Snapshot& a, const offsets::Snapshot& b) {
    return a.dwEntityList == b.dwEntityList &&
           a.dwGlobalVars == b.dwGlobalVars &&
           a.dwLocalPlayerController == b.dwLocalPlayerController &&
           a.dwLocalPlayerPawn == b.dwLocalPlayerPawn &&
           a.dwViewMatrix == b.dwViewMatrix &&
           a.dwViewAngles == b.dwViewAngles &&
           a.dwCSGOInput == b.dwCSGOInput &&
           a.m_iHealth == b.m_iHealth &&
           a.m_iTeamNum == b.m_iTeamNum &&
           a.m_hPlayerPawn == b.m_hPlayerPawn &&
           a.m_pGameSceneNode == b.m_pGameSceneNode &&
           a.m_vecAbsOrigin == b.m_vecAbsOrigin &&
           a.m_bDormant == b.m_bDormant &&
           a.m_lifeState == b.m_lifeState &&
           a.m_vecAbsVelocity == b.m_vecAbsVelocity &&
           a.m_iPing == b.m_iPing &&
           a.m_pCollision == b.m_pCollision &&
           a.m_vecMins == b.m_vecMins &&
           a.m_vecMaxs == b.m_vecMaxs;
}

bool has_binary_magic(const std::string& body) {
#if defined(_WIN32)
    return body.size() > 2 && static_cast<unsigned char>(body[0]) == 'M' &&
           static_cast<unsigned char>(body[1]) == 'Z';
#else
    return body.size() >= 4 && static_cast<unsigned char>(body[0]) == 0x7f &&
           body[1] == 'E' && body[2] == 'L' && body[3] == 'F';
#endif
}

bool has_icon_magic(const std::string& body) {
#if defined(_WIN32)
    return body.size() >= 6 && static_cast<unsigned char>(body[0]) == 0 &&
           static_cast<unsigned char>(body[1]) == 0 &&
           static_cast<unsigned char>(body[2]) == 1 &&
           static_cast<unsigned char>(body[3]) == 0;
#else
    static const unsigned char png_sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    return body.size() >= 8 && std::memcmp(body.data(), png_sig, sizeof(png_sig)) == 0;
#endif
}

#if defined(_WIN32)
std::wstring to_wide(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

std::string to_utf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len,
                        nullptr, nullptr);
    return out;
}
#endif

} // namespace

UpdateResult update_offsets() {
    std::string offsets_body;
    std::string client_body;
    std::string error;

    if (!offsets::http::get(kOffsetsUrl, offsets_body, error)) {
        return failure("offsets.hpp: " + error);
    }
    if (!offsets::http::get(kClientDllUrl, client_body, error)) {
        return failure("client_dll.hpp: " + error);
    }

    offsets::Snapshot snapshot;
    if (!offsets::codec::parse_offsets_hpp(offsets_body, snapshot, &error)) {
        return failure(error);
    }
    if (!offsets::codec::parse_client_dll_hpp(client_body, snapshot, &error)) {
        return failure(error);
    }
    if (!offsets::validate_snapshot(snapshot, &error)) {
        return failure(error);
    }

    const std::string path = offsets::codec::default_offsets_path();
    offsets::Snapshot cached;
    std::string cached_text;
    std::string ignored;
    const bool has_cache = offsets::codec::read_file(path, cached_text, &ignored) &&
                           offsets::codec::deserialize(cached_text, cached, &ignored) &&
                           offsets::validate_snapshot(cached, &ignored);
    const bool changed = !has_cache || !same_offsets(cached, snapshot) ||
                         cached.dump_time != snapshot.dump_time;

    if (changed) {
        if (!offsets::codec::ensure_parent_dir(path)) {
            return failure("cannot create data folder");
        }
        if (!offsets::codec::write_file(path, offsets::codec::serialize(snapshot), &error)) {
            return failure("offsets.ini: " + error);
        }
    }

    offsets::apply(snapshot);

    UpdateResult result;
    result.ok = true;
    result.changed = changed;
    result.updated = 6;
    result.dump_time = snapshot.dump_time;
    result.offsets_path = path;
    result.values = snapshot;
    result.message = (changed ? "offsets updated (" : "offsets up to date (") +
                     snapshot.dump_time + ") -> " + path;
    return result;
}

bool is_newer_version(const std::string& remote, const std::string& local) {
    const std::vector<int> r = version_parts(remote);
    const std::vector<int> l = version_parts(local);
    if (r.empty()) return false;
    const std::size_t count = r.size() > l.size() ? r.size() : l.size();
    for (std::size_t i = 0; i < count; ++i) {
        const int rv = i < r.size() ? r[i] : 0;
        const int lv = i < l.size() ? l[i] : 0;
        if (rv != lv) return rv > lv;
    }
    return false;
}

bool versions_differ(const std::string& remote, const std::string& local) {
    auto normalize = [](std::string value) {
        value = trim(value);
        if (!value.empty() && (value[0] == 'v' || value[0] == 'V')) value.erase(0, 1);
        return value;
    };
    const std::string r = normalize(remote);
    const std::string l = normalize(local);
    if (r.empty()) return false;
    return r != l;
}

bool parse_manifest_body(const std::string& body, Manifest& manifest, std::string& error) {
    if (!json_get_string(body, "version", manifest.version)) {
        error = "invalid manifest";
        return false;
    }
    json_get_string(body, "cheat_version", manifest.cheat_version);
    if (manifest.cheat_version.empty()) manifest.cheat_version = manifest.version;
    json_get_string(body, "windows_url", manifest.windows_url);
    json_get_string(body, "windows_dll_url", manifest.windows_dll_url);
    json_get_string(body, "linux_url", manifest.linux_url);
    json_get_string(body, "linux_so_url", manifest.linux_so_url);
    json_get_string(body, "windows_app_url", manifest.windows_app_url);
    json_get_string(body, "linux_app_url", manifest.linux_app_url);
    json_get_string(body, "windows_icon_url", manifest.windows_icon_url);
    json_get_string(body, "linux_icon_url", manifest.linux_icon_url);
    json_get_string(body, "notes", manifest.notes);
    if (manifest.cheat_version.empty() ||
        (manifest.windows_url.empty() && manifest.linux_url.empty())) {
        error = "manifest is incomplete";
        return false;
    }
    return true;
}

ManifestResult fetch_manifest() {
    ManifestResult result;
    std::string repo_body, release_body, repo_error, release_error;
    const bool have_repo = offsets::http::get(kRepoManifestUrl, repo_body, repo_error);
    const bool have_release = offsets::http::get(kManifestUrl, release_body, release_error);

    Manifest repo_manifest, release_manifest;
    const bool repo_ok = have_repo &&
                         parse_manifest_body(repo_body, repo_manifest, repo_error);
    const bool release_ok = have_release &&
                            parse_manifest_body(release_body, release_manifest, release_error);

    if (!repo_ok && !release_ok) {
        result.error = release_error.empty() ? repo_error : release_error;
        return result;
    }
    if (repo_ok && release_ok) {
        // Pick the newer manifest: release/version.json in main usually carries
        // the edited cheat_version, while the release asset carries the rest.
        const bool repo_newer =
            is_newer_version(repo_manifest.cheat_version, release_manifest.cheat_version) ||
            (!versions_differ(repo_manifest.cheat_version, release_manifest.cheat_version) &&
             is_newer_version(repo_manifest.version, release_manifest.version));
        result.manifest = repo_newer ? repo_manifest : release_manifest;
    } else {
        result.manifest = repo_ok ? repo_manifest : release_manifest;
    }
    result.ok = true;
    return result;
}

std::string cheat_version_file() {
    const std::string offsets_path = offsets::codec::default_offsets_path();
    const char sep = path_sep(offsets_path);
    return parent_dir(offsets_path) + sep + "cheat_version.txt";
}

std::string local_cheat_version(const std::string& fallback) {
    std::string text;
    if (offsets::codec::read_file(cheat_version_file(), text, nullptr)) {
        const std::size_t nl = text.find_first_of("\r\n");
        if (nl != std::string::npos) text.resize(nl);
        text = trim(text);
        if (!text.empty()) return text;
    }
    return fallback;
}

bool install_cheat_version(const std::string& version, std::string* error) {
    const std::string path = cheat_version_file();
    if (!offsets::codec::ensure_parent_dir(path)) {
        if (error) *error = "cannot create data folder";
        return false;
    }
    return offsets::codec::write_file(path, version + "\n", error);
}

std::string cheat_binary_path() {
    const std::string offsets_path = offsets::codec::default_offsets_path();
    const std::string base = parent_dir(offsets_path);
#if defined(_WIN32)
    const char sep = path_sep(offsets_path);
    const std::string cheat_dir = base + sep + "cheat";
    if (offsets::codec::dir_exists(cheat_dir)) {
        return cheat_dir + sep + "cs2-cheat.exe";
    }
    return base + sep + "cs2-cheat.exe";
#else
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return std::string(home) + "/.local/bin/cs2-cheat";
    }
    return base + "/cs2-cheat";
#endif
}

std::string cheat_dll_path() {
    const std::string exe = cheat_binary_path();
    const std::string dir = parent_dir(exe);
    const char sep = path_sep(exe);
    return dir + sep + "cs2-cheat.dll";
}

std::string cheat_library_path() {
    const std::string exe = cheat_binary_path();
    const std::string dir = parent_dir(exe);
    const char sep = path_sep(exe);
    return dir + sep + "cs2-cheat.so";
}

std::string app_binary_path() {
#if defined(_WIN32)
    wchar_t buf[4096] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
    if (len > 0 && len < static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]))) {
        return to_utf8(std::wstring(buf, len));
    }
    wchar_t local[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local,
                                            static_cast<DWORD>(sizeof(local) / sizeof(local[0])));
    if (n > 0 && n < static_cast<DWORD>(sizeof(local) / sizeof(local[0]))) {
        return to_utf8(std::wstring(local, n) + L"\\x3d\\x3d.exe");
    }
    return "x3d.exe";
#else
    char buf[4096] = {};
    const ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) return std::string(buf, static_cast<std::size_t>(len));
    const char* home = std::getenv("HOME");
    if (home && *home) return std::string(home) + "/.local/bin/x3d";
    return "x3d";
#endif
}

std::string icon_path() {
    const std::string base = parent_dir(offsets::codec::default_offsets_path());
#if defined(_WIN32)
    return base + "\\x3d.ico";
#else
    return parent_dir(base) + "/icons/hicolor/256x256/apps/x3d.png";
#endif
}

bool commit_app_update(const AppUpdateResult& app, std::string* error) {
    if (app.staged_path.empty() || app.path.empty()) {
        if (error) *error = "nothing to install";
        return false;
    }
#if defined(_WIN32)
    const std::wstring exe = to_wide(app.path);
    const std::wstring staged = to_wide(app.staged_path);
    if (exe.empty() || staged.empty()) {
        if (error) *error = "invalid path";
        return false;
    }
    const std::wstring old_file = exe + L".old";
    DeleteFileW(old_file.c_str());
    if (MoveFileExW(exe.c_str(), old_file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (!MoveFileExW(staged.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(old_file.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);
            if (error) *error = "replace failed";
            return false;
        }
    } else if (!MoveFileExW(staged.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (error) *error = "cannot replace running x3d.exe";
        return false;
    }
    return true;
#else
    if (::rename(app.staged_path.c_str(), app.path.c_str()) != 0) {
        if (error) *error = "replace failed";
        return false;
    }
    ::chmod(app.path.c_str(), 0755);
    return true;
#endif
}

UpdateCheckResult check_for_updates(const std::string& local_app_version,
                                    const std::string& local_cheat_version) {
    UpdateCheckResult result;
    result.local_app_version = local_app_version;
    result.local_cheat_version = local_cheat_version;
    const ManifestResult manifest = fetch_manifest();
    if (!manifest.ok) {
        result.error = manifest.error;
        return result;
    }
    result.ok = true;
    result.latest_app_version = manifest.manifest.version;
    result.latest_cheat_version = manifest.manifest.cheat_version;
    result.notes = manifest.manifest.notes;
    // The injector itself (x3d) is never auto-updated: only the cheat files
    // (cs2-cheat / cs2-cheat.so / cs2-cheat.dll) are synced from the release.
    result.app_outdated = false;
    result.cheat_outdated = versions_differ(result.latest_cheat_version, local_cheat_version);
    result.outdated = result.cheat_outdated;
    return result;
}

MenuUpdateResult update_everything(const std::string& local_app_version,
                                   const std::string& local_cheat_version,
                                   bool include_app) {
    MenuUpdateResult result;
    result.manifest = fetch_manifest();

    if (result.manifest.ok) {
        const Manifest& manifest = result.manifest.manifest;

        // --- Cheat binary ------------------------------------------------
        CheatUpdateResult& cheat = result.cheat;
        cheat.version = manifest.cheat_version;
#if defined(_WIN32)
        const std::string& url = manifest.windows_url;
#else
        const std::string& url = manifest.linux_url;
#endif
        cheat.binary_path = cheat_binary_path();

        if (url.empty()) {
            cheat.error = "no binary for this platform";
        } else {
            std::string body;
            std::string error;
            std::string existing;
            if (!offsets::http::get(url, body, error)) {
                cheat.error = "download: " + error;
            } else if (!has_binary_magic(body)) {
                cheat.error = "downloaded file is not an executable";
            } else if (offsets::codec::read_file(cheat.binary_path, existing, nullptr) &&
                       existing == body) {
                // File already matches the release; just keep the version file in sync.
                std::string ver_error;
                if (versions_differ(manifest.cheat_version, local_cheat_version) &&
                    !install_cheat_version(manifest.cheat_version, &ver_error)) {
                    cheat.error = "version file: " + ver_error;
                } else {
                    cheat.ok = true;
                    cheat.up_to_date = !versions_differ(manifest.cheat_version, local_cheat_version);
                    cheat.updated = versions_differ(manifest.cheat_version, local_cheat_version);
                    cheat.version = manifest.cheat_version;
                }
            } else if (!offsets::codec::ensure_parent_dir(cheat.binary_path)) {
                cheat.error = "cannot create install folder";
            } else if (!offsets::codec::write_file(cheat.binary_path, body, &error)) {
                cheat.error = "write: " + error;
            } else {
#if !defined(_WIN32)
                ::chmod(cheat.binary_path.c_str(), 0755);
#endif
                std::string ver_error;
                if (!install_cheat_version(manifest.cheat_version, &ver_error)) {
                    cheat.error = "version file: " + ver_error;
                } else {
                    cheat.ok = true;
                    cheat.updated = true;
                    cheat.version = manifest.cheat_version;
                }
            }
        }

#if defined(_WIN32)
        // --- Windows injectable DLL --------------------------------------
        // The x3d injector loads cs2-cheat.dll into cs2.exe. It is shipped
        // alongside the console cs2-cheat.exe and refreshed together.
        cheat.dll_path = cheat_dll_path();
        if (!manifest.windows_dll_url.empty()) {
            std::string body;
            std::string error;
            std::string existing;
            if (!offsets::http::get(manifest.windows_dll_url, body, error)) {
                cheat.dll_ok = false;
                cheat.dll_error = "download: " + error;
            } else if (!has_binary_magic(body)) {
                cheat.dll_ok = false;
                cheat.dll_error = "downloaded file is not a DLL";
            } else if (offsets::codec::read_file(cheat.dll_path, existing, nullptr) &&
                       existing == body) {
                cheat.dll_ok = true;
                cheat.dll_updated = false;
            } else if (!offsets::codec::ensure_parent_dir(cheat.dll_path)) {
                cheat.dll_ok = false;
                cheat.dll_error = "cannot create cheat folder";
            } else if (!offsets::codec::write_file(cheat.dll_path, body, &error)) {
                cheat.dll_ok = false;
                cheat.dll_error = "write: " + error;
            } else {
                cheat.dll_ok = true;
                cheat.dll_updated = true;
            }
        }
#else
        // --- Linux injectable shared library -----------------------------
        // Native CS2 is injected by dlopen'ing cs2-cheat.so directly inside
        // the game process. It lives next to the helper binary and is
        // refreshed together with it on every UPDATE.
        cheat.so_path = cheat_library_path();
        if (!manifest.linux_so_url.empty()) {
            std::string body;
            std::string error;
            std::string existing;
            if (!offsets::http::get(manifest.linux_so_url, body, error)) {
                cheat.so_ok = false;
                cheat.so_error = "download: " + error;
            } else if (!has_binary_magic(body)) {
                cheat.so_ok = false;
                cheat.so_error = "downloaded file is not a shared library";
            } else if (offsets::codec::read_file(cheat.so_path, existing, nullptr) &&
                       existing == body) {
                cheat.so_ok = true;
                cheat.so_updated = false;
            } else if (!offsets::codec::ensure_parent_dir(cheat.so_path)) {
                cheat.so_ok = false;
                cheat.so_error = "cannot create install folder";
            } else if (!offsets::codec::write_file(cheat.so_path, body, &error)) {
                cheat.so_ok = false;
                cheat.so_error = "write: " + error;
            } else {
                ::chmod(cheat.so_path.c_str(), 0755);
                cheat.so_ok = true;
                cheat.so_updated = true;
            }
        }
#endif

        // --- x3d application binary -------------------------------------
        // Auto-update (include_app=false) leaves the injector untouched; manual
        // UPDATE (include_app=true) may update x3d itself as before.
        AppUpdateResult& app = result.app;
        app.path = app_binary_path();
        if (!include_app) {
            app.ok = true;
            app.up_to_date = true;
            app.version = local_app_version;
        } else {
#if defined(_WIN32)
        const std::string& app_url = manifest.windows_app_url;
#else
        const std::string& app_url = manifest.linux_app_url;
#endif
        if (!versions_differ(manifest.version, local_app_version)) {
            app.ok = true;
            app.up_to_date = true;
            app.version = local_app_version;
        } else if (app_url.empty()) {
            app.error = "no app binary for this platform";
        } else if (app.path.empty()) {
            app.error = "application path unknown";
        } else {
            std::string body;
            std::string error;
            if (!offsets::http::get(app_url, body, error)) {
                app.error = "download: " + error;
            } else if (!has_binary_magic(body)) {
                app.error = "downloaded file is not an executable";
            } else {
                app.staged_path = app.path + ".new";
                if (!offsets::codec::ensure_parent_dir(app.staged_path)) {
                    app.error = "cannot create install folder";
                } else if (!offsets::codec::write_file(app.staged_path, body, &error)) {
                    app.error = "write: " + error;
                } else {
#if !defined(_WIN32)
                    ::chmod(app.staged_path.c_str(), 0755);
#endif
                    app.ok = true;
                    app.updated = true;
                    app.version = manifest.version;
                }
            }
        }
        }

        // --- Application icon -------------------------------------------
        IconUpdateResult& icon = result.icon;
        if (!include_app) {
            icon.ok = true;
            icon.updated = false;
        } else {
#if defined(_WIN32)
        const std::string& icon_url = manifest.windows_icon_url;
#else
        const std::string& icon_url = manifest.linux_icon_url;
#endif
        if (!icon_url.empty()) {
            icon.path = icon_path();
            std::string body;
            std::string error;
            if (!offsets::http::get(icon_url, body, error)) {
                icon.ok = false;
                icon.error = "download: " + error;
            } else if (!has_icon_magic(body)) {
                icon.ok = false;
                icon.error = "downloaded file is not an icon";
            } else {
                std::string existing;
                if (offsets::codec::read_file(icon.path, existing, nullptr) && existing == body) {
                    icon.ok = true;
                    icon.updated = false;
                } else if (!offsets::codec::ensure_parent_dir(icon.path)) {
                    icon.ok = false;
                    icon.error = "cannot create icon folder";
                } else if (!offsets::codec::write_file(icon.path, body, &error)) {
                    icon.ok = false;
                    icon.error = "write: " + error;
                } else {
#if !defined(_WIN32)
                    ::chmod(icon.path.c_str(), 0644);
#endif
                    icon.ok = true;
                    icon.updated = true;
                }
            }
        }
        }
    }

    result.ok = result.manifest.ok && result.cheat.ok && result.cheat.dll_ok &&
                result.cheat.so_ok && (!include_app || (result.app.ok && result.icon.ok));
    return result;
}

} // namespace updater
