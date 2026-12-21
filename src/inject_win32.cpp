#include "inject_flow.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cwctype>
#include <string>

#include "offsets/codec.h"
#include "offsets/http.h"
#include "offsets/updater.h"

namespace x3d {

namespace {

std::wstring widen(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], len);
    return out;
}

bool iequals(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

DWORD find_process(const wchar_t* exe_name) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD pid = 0;
    const DWORD self = GetCurrentProcessId();
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID != 0 && entry.th32ProcessID != self &&
                (iequals(entry.szExeFile, exe_name) || iequals(entry.szExeFile, L"cs2"))) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return pid;
}

// The DLL is shipped in the release and refreshed by UPDATE, but also fetch
// it on demand so an older install that only updated x3d.exe can inject too.
bool ensure_dll(const std::wstring& dll_wide, const std::string& dll_utf8,
                InjectResult& result, std::string& error) {
    if (GetFileAttributesW(dll_wide.c_str()) != INVALID_FILE_ATTRIBUTES) return true;

    result.add(" .. ", LogKind::Info, "cs2-cheat.dll missing; downloading...");
    const updater::ManifestResult manifest = updater::fetch_manifest();
    if (!manifest.ok) {
        error = "manifest: " + manifest.error;
        return false;
    }
    const std::string& url = manifest.manifest.windows_dll_url;
    if (url.empty()) {
        error = "no dll url in manifest";
        return false;
    }
    std::string body;
    std::string http_error;
    if (!offsets::http::get(url, body, http_error)) {
        error = "dll download: " + http_error;
        return false;
    }
    if (body.size() <= 2 || body[0] != 'M' || body[1] != 'Z') {
        error = "downloaded dll is invalid";
        return false;
    }
    if (!offsets::codec::ensure_parent_dir(dll_utf8)) {
        error = "cannot create cheat folder";
        return false;
    }
    std::string write_error;
    if (!offsets::codec::write_file(dll_utf8, body, &write_error)) {
        error = "dll write: " + write_error;
        return false;
    }
    result.add(" OK ", LogKind::Ok, "cs2-cheat.dll downloaded");
    return true;
}

} // namespace

InjectResult run_inject() {
    InjectResult result;
    result.mode = "DLL";

    const DWORD pid = find_process(L"cs2.exe");
    if (pid == 0) {
        result.error = "cs2.exe not found";
        result.add(" !! ", LogKind::Warn, "target process: cs2.exe not running");
        return result;
    }
    result.pid = pid;
    result.add(" OK ", LogKind::Ok, "target: cs2.exe (pid " + std::to_string(pid) + ")");

    const std::string dll_utf8 = updater::cheat_dll_path();
    const std::wstring dll = widen(dll_utf8);
    if (dll.empty()) {
        result.error = "cs2-cheat.dll path unknown";
        result.add(" !! ", LogKind::Error, "inject payload path unknown");
        return result;
    }
    std::string ensure_error;
    if (!ensure_dll(dll, dll_utf8, result, ensure_error)) {
        result.error = "cs2-cheat.dll missing (run UPDATE)";
        result.add(" !! ", LogKind::Error,
                   "inject payload missing: " + ensure_error);
        return result;
    }

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                     PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                                     PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process) {
        result.error = "cannot open cs2.exe (run as administrator)";
        result.add(" !! ", LogKind::Error, "OpenProcess failed: " + std::to_string(GetLastError()));
        return result;
    }

    const std::size_t path_bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote_path = VirtualAllocEx(process, nullptr, path_bytes, MEM_COMMIT | MEM_RESERVE,
                                       PAGE_READWRITE);
    if (!remote_path) {
        const DWORD err = GetLastError();
        CloseHandle(process);
        result.error = "VirtualAllocEx failed";
        result.add(" !! ", LogKind::Error, "VirtualAllocEx failed: " + std::to_string(err));
        return result;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(process, remote_path, dll.c_str(), path_bytes, &written) ||
        written != path_bytes) {
        const DWORD err = GetLastError();
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        result.error = "WriteProcessMemory failed";
        result.add(" !! ", LogKind::Error, "WriteProcessMemory failed: " + std::to_string(err));
        return result;
    }

    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC load_library = kernel32 ? GetProcAddress(kernel32, "LoadLibraryW") : nullptr;
    if (!load_library) {
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        result.error = "LoadLibraryW not resolved";
        result.add(" !! ", LogKind::Error, "cannot resolve LoadLibraryW");
        return result;
    }

    result.add(" .. ", LogKind::Info, "loading cs2-cheat.dll via LoadLibraryW");
    HANDLE thread = CreateRemoteThread(process, nullptr, 0,
                                       reinterpret_cast<LPTHREAD_START_ROUTINE>(load_library),
                                       remote_path, 0, nullptr);
    if (!thread) {
        const DWORD err = GetLastError();
        VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
        CloseHandle(process);
        result.error = "CreateRemoteThread failed";
        result.add(" !! ", LogKind::Error, "CreateRemoteThread failed: " + std::to_string(err));
        return result;
    }

    const DWORD wait = WaitForSingleObject(thread, 15000);
    DWORD exit_code = 0;
    bool loaded = false;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeThread(thread, &exit_code);
        loaded = exit_code != 0 && exit_code != STILL_ACTIVE;
    }

    CloseHandle(thread);
    VirtualFreeEx(process, remote_path, 0, MEM_RELEASE);
    CloseHandle(process);

    if (wait != WAIT_OBJECT_0) {
        result.error = "LoadLibrary timed out";
        result.add(" !! ", LogKind::Error, "remote thread timed out");
        return result;
    }
    if (!loaded) {
        result.error = "cs2-cheat.dll failed to load";
        result.add(" !! ", LogKind::Error, "LoadLibraryW returned 0 (payload rejected)");
        return result;
    }

    result.add(" OK ", LogKind::Ok, "remote thread finished: module loaded");
    result.ok = true;
    return result;
}

} // namespace x3d

#endif // _WIN32
