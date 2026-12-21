#include <cstdlib>
#include <string>

#include "cheat_core.h"

int main(int argc, char** argv) {
    cheat::Options options;
    options.console = true;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--update") {
            options.force_update = true;
        } else if (arg == "--pid" && i + 1 < argc) {
            options.pid = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--quiet") {
            options.console = false;
        }
    }

    return cheat::run(options);
}
