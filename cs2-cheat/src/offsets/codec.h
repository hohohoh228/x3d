#pragma once

#include <string>

#include "offsets/offsets.h"

namespace offsets::codec {

// Parses https://github.com/a2x/cs2-dumper output:
//   offsets.hpp      -> module RVAs from the `client_dll` namespace
//   client_dll.hpp   -> schema field offsets from the `C_BaseEntity` namespace
bool parse_offsets_hpp(const std::string& text, Snapshot& out, std::string* error = nullptr);
bool parse_client_dll_hpp(const std::string& text, Snapshot& out, std::string* error = nullptr);

// offsets.ini (key=value, hex values).
std::string serialize(const Snapshot& snapshot);
bool deserialize(const std::string& text, Snapshot& out, std::string* error = nullptr);

// UTF-8 aware file helpers.
bool read_file(const std::string& path, std::string& out, std::string* error = nullptr);
bool write_file(const std::string& path, const std::string& text, std::string* error = nullptr);
bool ensure_parent_dir(const std::string& path);
bool file_exists(const std::string& path);
bool dir_exists(const std::string& path);

// Where UPDATE saves offsets.ini:
//   Windows: next to x3d.exe (or one level above cheat\cs2-cheat.exe)
//   Linux:   $XDG_DATA_HOME/x3d/offsets.ini (~/.local/share/x3d/offsets.ini)
std::string default_offsets_path();
// Overrides the folder that stores offsets.ini/cheat_version.txt (used by
// cs2-cheat.dll so it writes to the installed x3d folder, not the game dir).
void set_data_dir_override(const std::string& dir);
std::string now_utc();

} // namespace offsets::codec
