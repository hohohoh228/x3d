#pragma once

#include <string>

#include "offsets/offsets.h"

namespace updater {

struct UpdateResult {
    bool ok = false;
    bool changed = false;     // offsets.ini was created/updated by this call
    int updated = 0;
    std::string message;      // human-readable summary
    std::string error;        // short failure reason when ok == false
    std::string dump_time;    // timestamp reported by cs2-dumper
    std::string offsets_path; // where offsets.ini is stored
    offsets::Snapshot values; // freshly downloaded offsets
};

struct Manifest {
    std::string version;
    std::string cheat_version;
    std::string windows_url;
    std::string windows_dll_url;
    std::string linux_url;
    std::string linux_so_url;
    std::string windows_app_url;
    std::string linux_app_url;
    std::string windows_icon_url;
    std::string linux_icon_url;
    std::string notes;
};

struct ManifestResult {
    bool ok = false;
    std::string error;
    Manifest manifest;
};

struct UpdateCheckResult {
    bool ok = false;
    bool outdated = false;
    bool app_outdated = false;
    bool cheat_outdated = false;
    std::string local_app_version;
    std::string latest_app_version;
    std::string local_cheat_version;
    std::string latest_cheat_version;
    std::string notes;
    std::string error;
};

struct CheatUpdateResult {
    bool ok = false;
    bool updated = false;
    bool up_to_date = false;
    std::string version;
    std::string binary_path;
    std::string error;
    // Windows injectable payload (cs2-cheat.dll), updated together with the exe.
    bool dll_ok = true;
    bool dll_updated = false;
    std::string dll_path;
    std::string dll_error;
    // Linux injectable shared library (cs2-cheat.so), updated together with
    // the helper binary. Kept ok=true on platforms where it is not used.
    bool so_ok = true;
    bool so_updated = false;
    std::string so_path;
    std::string so_error;
};

struct AppUpdateResult {
    bool ok = false;
    bool updated = false;
    bool up_to_date = false;
    std::string version;
    std::string path;        // final path of the x3d application binary
    std::string staged_path; // downloaded replacement, swapped in by commit_app_update()
    std::string error;
};

struct IconUpdateResult {
    bool ok = true; // no icon url in the manifest means "nothing to do"
    bool updated = false;
    std::string path;
    std::string error;
};

struct MenuUpdateResult {
    bool ok = false;
    ManifestResult manifest;
    CheatUpdateResult cheat;
    AppUpdateResult app;
    IconUpdateResult icon;
};

// Downloads the latest offset dumps from a2x/cs2-dumper, parses
// offsets.hpp + client_dll.hpp, validates the values, saves them to
// offsets.ini (see codec::default_offsets_path) and applies them to the
// runtime `offsets` namespace. Only rewrites offsets.ini when the dump
// changed (or the file is missing/invalid).
UpdateResult update_offsets();

// Fetches version.json from the latest GitHub release of the project
// (hohohoh228/x3d) which lists the current app/cheat versions, binaries
// and icons.
ManifestResult fetch_manifest();

// Compares dotted versions like "v0.4.0" / "v0.4.1". Returns true when
// `remote` is strictly newer than `local`.
bool is_newer_version(const std::string& remote, const std::string& local);

// True when the release version differs from the local one (leading "v" is
// ignored). Any mismatch triggers a full sync of the cheat files from the
// latest GitHub release.
bool versions_differ(const std::string& remote, const std::string& local);

std::string cheat_version_file();
std::string local_cheat_version(const std::string& fallback);
bool install_cheat_version(const std::string& version, std::string* error = nullptr);
std::string cheat_binary_path();
// Windows: path to the injectable DLL next to cs2-cheat.exe.
std::string cheat_dll_path();
// Linux: path to the injectable ELF shared library next to cs2-cheat.
std::string cheat_library_path();

// Paths of the installed application binary and its desktop icon.
std::string app_binary_path();
std::string icon_path();

// Replaces the running x3d binary with the staged download. The caller
// restarts x3d afterwards so the new image is loaded.
bool commit_app_update(const AppUpdateResult& app, std::string* error = nullptr);

// Used by the x3d menu on startup: checks whether the installed app or
// cheat is older than the latest published release.
UpdateCheckResult check_for_updates(const std::string& local_app_version,
                                    const std::string& local_cheat_version);

// Used by the x3d UPDATE button: self-updates the app, the cheat binary
// and the icons from the latest GitHub release. Offsets (cs2-dumper) are
// NOT touched here: cs2-cheat refreshes them automatically on every launch.
MenuUpdateResult update_everything(const std::string& local_app_version,
                                   const std::string& local_cheat_version,
                                   bool include_app = true);

} // namespace updater
