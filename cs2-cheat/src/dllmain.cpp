#include "cheat_core.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cwctype>
#include <string>

#include "offsets/codec.h"

namespace {

std::string narrow_utf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len,
                        nullptr, nullptr);
    return out;
}

// Installed layout: %LOCALAPPDATA%\x3d\cheat\cs2-cheat.dll -> data dir is
// %LOCALAPPDATA%\x3d, matching x3d.exe and the console cs2-cheat.exe.
void configure_data_dir(HMODULE module) {
    wchar_t path[4096] = {};
    const DWORD len = GetModuleFileNameW(module, path, static_cast<DWORD>(sizeof(path) / sizeof(path[0])));
    if (len == 0 || len >= static_cast<DWORD>(sizeof(path) / sizeof(path[0]))) return;
    std::wstring full(path, len);
    const std::size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    std::wstring dir = full.substr(0, slash);
    const std::size_t prev = dir.find_last_of(L"\\/");
    const std::wstring leaf = prev == std::wstring::npos ? dir : dir.substr(prev + 1);
    if (!leaf.empty() && std::towlower(leaf[0]) == L'c') {
        std::wstring lower = leaf;
        for (wchar_t& c : lower) c = static_cast<wchar_t>(std::towlower(c));
        if (lower == L"cheat" && prev != std::wstring::npos && prev > 0) {
            dir = dir.substr(0, prev);
        }
    }
    offsets::codec::set_data_dir_override(narrow_utf8(dir));
}

DWORD WINAPI worker_thread(LPVOID param) {
    const HMODULE module = static_cast<HMODULE>(param);
    configure_data_dir(module);

    cheat::Options options;
    options.console = false;
    options.pid = GetCurrentProcessId();
    cheat::run(options);
    // Panic button or normal stop: detach the overlay and fully unload this
    // DLL from cs2.exe. FreeLibraryAndExitThread never returns.
    FreeLibraryAndExitThread(module, 0);
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(module);
            // DllMain must return quickly: LoadLibraryW in the injector waits
            // for this function, while the real work runs on its own thread.
            if (HANDLE thread = CreateThread(nullptr, 0, worker_thread, module, 0, nullptr)) {
                CloseHandle(thread);
            }
            break;
        case DLL_PROCESS_DETACH:
            cheat::request_stop();
            break;
        default:
            break;
    }
    return TRUE;
}

// Keeps a stable export in the DLL so injectors can verify the payload and
// so linkers never strip the module to an empty image.
extern "C" __declspec(dllexport) int x3d_cheat_abi() {
    return 1;
}

#endif // _WIN32
