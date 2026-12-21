#pragma once

#include <cstdint>

namespace cheat {

struct Options {
    bool force_update = false; // only refresh offsets and exit
    bool console = true;       // print progress to stdout/stderr
    bool log_to_file = false;  // append diagnostics to <data_dir>/cheat.log
    std::uint32_t pid = 0;     // attach to this pid instead of searching by name
};

// Signals the worker loop to stop (used by DLL_PROCESS_DETACH).
void request_stop();
bool stop_requested();

// Shared entry point for the console cheat and the injected DLL.
// Returns 0 when the target was attached successfully.
int run(const Options& options);

} // namespace cheat
