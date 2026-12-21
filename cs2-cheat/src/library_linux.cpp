#include "cheat_core.h"

#if defined(__linux__)

#include <unistd.h>

#include <cstdint>
#include <thread>

namespace {

void start_cheat() {
    cheat::Options options;
    options.console = false;
    options.log_to_file = true;
    options.pid = static_cast<std::uint32_t>(::getpid());
    // The constructor must return quickly so dlopen() inside the game does not
    // wait for the cheat loop; all rendering and memory work runs on its own
    // thread inside the CS2 process.
    std::thread([options]() {
        cheat::run(options);
    }).detach();
}

} // namespace

__attribute__((constructor)) static void x3d_library_constructor() {
    // ВРЕМЕННО ОТКЛЮЧЕНО ДЛЯ ТЕСТА
    // start_cheat();
}

__attribute__((destructor)) static void x3d_library_destructor() {
    cheat::request_stop();
}

extern "C" __attribute__((visibility("default"))) int x3d_cheat_abi() {
    return 1;
}

#endif // __linux__
