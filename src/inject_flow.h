#pragma once

#include <string>
#include <utility>
#include <vector>

#include "app_common.h"

namespace x3d {

struct InjectStep {
    std::string tag;
    LogKind kind = LogKind::Info;
    std::string text;
};

struct InjectResult {
    bool ok = false;
    unsigned long pid = 0;
    std::string mode; // "DLL", "HELPER"
    std::string error;
    std::vector<InjectStep> steps;

    void add(const char* tag, LogKind kind, const std::string& text) {
        steps.push_back(InjectStep{tag, kind, text});
    }
};

// Implemented per platform:
//   src/inject_win32.cpp -> find cs2.exe, inject cs2-cheat.dll via remote thread
//   src/inject_linux.cpp -> find cs2, inject cs2-cheat.so via remote dlopen
//                           (Proton/Wine or fallback: launch cs2-cheat helper)
InjectResult run_inject();

inline std::string clip_inject_text(const std::string& text, std::size_t max_len = 68) {
    if (text.size() <= max_len) return text;
    return text.substr(0, max_len - 3) + "...";
}

inline void apply_inject_result(AppState& state, const InjectResult& result) {
    for (const InjectStep& step : result.steps) {
        state.add_log(step.tag.c_str(), step.kind, clip_inject_text(step.text));
    }
    if (result.ok) {
        state.add_log(" OK ", LogKind::Ok,
                      result.mode + " injected into cs2 (pid " + std::to_string(result.pid) + ")");
    } else {
        state.add_log(" !! ", LogKind::Error,
                      clip_inject_text(result.error.empty() ? "injection failed" : result.error));
    }
    state.finish_inject(result.ok);
}

} // namespace x3d
