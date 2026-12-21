#pragma once

#include <string>

namespace x3d {

// Injects a native ELF64 shared library into a running x86_64 process by
// temporarily hijacking one of its threads with ptrace and calling dlopen().
// Returns true when dlopen() returned a non-null handle.
bool inject_shared_library_linux(unsigned int pid, const std::string& library_path,
                                 std::string& error);

} // namespace x3d
