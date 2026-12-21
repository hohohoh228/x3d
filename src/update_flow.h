#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "app_common.h"
#include "offsets/codec.h"
#include "offsets/offsets.h"
#include "offsets/updater.h"

namespace x3d {

namespace detail {

inline std::string short_text(const std::string& text, std::size_t max_len) {
    if (text.size() <= max_len) return text;
    return text.substr(0, max_len - 3) + "...";
}

inline std::string hex_offset(std::uintptr_t value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
    return buf;
}

} // namespace detail

// Shows whether a cached offsets.ini already exists (called on app startup).
inline void log_cached_offsets(AppState& state) {
    std::string text;
    offsets::Snapshot snapshot;
    std::string error;
    if (offsets::codec::read_file(offsets::codec::default_offsets_path(), text, &error) &&
        offsets::codec::deserialize(text, snapshot, &error) &&
        offsets::validate_snapshot(snapshot, &error)) {
        state.add_log(" OK ", LogKind::Ok, "offsets cache: " + snapshot.dump_time);
    } else {
        state.add_log(" .. ", LogKind::Info, "offsets not cached; cs2-cheat auto-fetches cs2-dumper");
    }
}

struct StartupCheckResult {
    updater::UpdateResult offsets;
    updater::UpdateCheckResult update;
};

// Runs on x3d startup in a worker thread: refreshes cs2-dumper offsets if
// they changed and checks GitHub for a newer x3d/cheat release.
inline StartupCheckResult run_startup_check(const std::string& local_app_version,
                                            const std::string& local_cheat_version) {
    StartupCheckResult result;
    result.offsets = updater::update_offsets();
    result.update = updater::check_for_updates(local_app_version, local_cheat_version);
    return result;
}

inline void log_offsets_update(AppState& state, const updater::UpdateResult& offsets) {
    if (offsets.ok) {
        state.add_log(" OK ", LogKind::Ok,
                      std::string(offsets.changed ? "offsets updated: " : "offsets up to date: ") +
                          offsets.dump_time);
    } else {
        state.add_log(" !! ", LogKind::Warn,
                      "dumper check failed: " + detail::short_text(offsets.error, 30));
        log_cached_offsets(state);
    }
}

// Handles the result of the startup GitHub check for app + cheat updates.
inline void apply_update_check(AppState& state, const updater::UpdateCheckResult& check) {
    if (!check.ok) {
        state.add_log(" .. ", LogKind::Info,
                      "update check skipped: " + detail::short_text(check.error, 40));
        return;
    }
    state.local_app_version = check.local_app_version;
    state.local_cheat_version = check.local_cheat_version;
    state.latest_app_version = check.latest_app_version;
    state.latest_cheat_version = check.latest_cheat_version;
    state.latest_version = check.latest_app_version;
    state.app_outdated = check.app_outdated;
    state.cheat_outdated = check.cheat_outdated;
    state.outdated = check.outdated;

    if (!check.outdated) {
        state.add_log(" OK ", LogKind::Ok,
                      "x3d + cheat up to date: " + check.latest_app_version);
        return;
    }
    if (check.app_outdated) {
        state.add_log(" !! ", LogKind::Warn,
                      "x3d outdated: " + check.local_app_version + " -> " +
                          check.latest_app_version + " (update recommended)");
    }
    if (check.cheat_outdated) {
        state.add_log(" !! ", LogKind::Warn,
                      "cheat outdated: " + check.local_cheat_version + " -> " +
                          check.latest_cheat_version + " (update recommended)");
    }
}

inline void apply_startup_check(AppState& state, const StartupCheckResult& result) {
    log_offsets_update(state, result.offsets);
    apply_update_check(state, result.update);
}

// Handles the result of the UPDATE button (app/cheat/icon self-update).
// Offsets are intentionally not part of UPDATE: x3d refreshes them at startup
// and cs2-cheat refreshes them automatically on launch. Returns true when x3d
// was updated and needs a full restart to load the new binary.
inline bool apply_update_result(AppState& state, const updater::MenuUpdateResult& result) {
    if (!result.manifest.ok) {
        state.add_log(" !! ", LogKind::Error,
                      "update check failed: " + detail::short_text(result.manifest.error, 48));
        state.finish_update(result.ok);
        return false;
    }

    const updater::Manifest& manifest = result.manifest.manifest;
    state.latest_version = manifest.version;
    state.latest_app_version = manifest.version;
    state.latest_cheat_version = manifest.cheat_version;

    // --- x3d application self-update -------------------------------------
    bool app_installed = false;
    if (!result.app.ok) {
        state.add_log(" !! ", LogKind::Error,
                      "x3d update failed: " + detail::short_text(result.app.error, 44));
    } else if (result.app.updated) {
        std::string commit_error;
        if (updater::commit_app_update(result.app, &commit_error)) {
            app_installed = true;
            state.local_app_version = result.app.version;
            state.add_log(" OK ", LogKind::Ok, "x3d updated -> " + result.app.version);
        } else {
            state.add_log(" !! ", LogKind::Error,
                          "x3d replace failed: " + detail::short_text(commit_error, 38));
        }
    } else {
        state.local_app_version = result.app.version;
    }
    state.app_outdated = updater::is_newer_version(manifest.version, state.local_app_version);

    // --- cheat self-update -----------------------------------------------
    bool cheat_updated = false;
    if (!result.cheat.ok) {
        state.add_log(" !! ", LogKind::Error,
                      "cheat update failed: " + detail::short_text(result.cheat.error, 42));
    } else {
        state.local_cheat_version = result.cheat.version;
        if (result.cheat.updated) {
            cheat_updated = true;
            state.add_log(" OK ", LogKind::Ok, "cheat updated -> " + result.cheat.version);
        }
    }
    if (!result.cheat.dll_ok) {
        state.add_log(" !! ", LogKind::Error,
                      "inject dll update failed: " + detail::short_text(result.cheat.dll_error, 32));
    } else if (result.cheat.dll_updated) {
        cheat_updated = true;
        state.add_log(" OK ", LogKind::Ok, "inject dll updated");
    }
    if (!result.cheat.so_ok) {
        state.add_log(" !! ", LogKind::Error,
                      "inject lib update failed: " + detail::short_text(result.cheat.so_error, 30));
    } else if (result.cheat.so_updated) {
        cheat_updated = true;
        state.add_log(" OK ", LogKind::Ok, "inject library updated");
    }
    state.cheat_outdated =
        updater::is_newer_version(manifest.cheat_version, state.local_cheat_version);

    // --- icons ------------------------------------------------------------
    bool icon_updated = false;
    if (!result.icon.ok) {
        state.add_log(" !! ", LogKind::Error,
                      "icon update failed: " + detail::short_text(result.icon.error, 40));
    } else if (result.icon.updated) {
        icon_updated = true;
        state.add_log(" OK ", LogKind::Ok, "icons updated");
    }

    const bool restart_needed = app_installed || cheat_updated || icon_updated;
    if (restart_needed) {
        state.add_log(" .. ", LogKind::Info, "restarting x3d...");
    } else if (result.ok) {
        state.add_log(" OK ", LogKind::Ok, "x3d + cheat up to date");
    }

    state.outdated = state.app_outdated || state.cheat_outdated;
    state.finish_update(result.ok);
    return restart_needed;
}

} // namespace x3d
