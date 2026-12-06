// aqua_injector.exe --pid <game pid> --image <game exe path> --dll <aqua_bedrock.dll>
//
// Loads Aqua's in-game client into the Minecraft Bedrock process with a standard
// LoadLibraryW remote thread. It refuses to touch any process whose executable path does not
// match the one the launcher validated, and it never injects twice.
//
// Prints exactly one line on stdout: "OK" / "ALREADY_LOADED" / "ERROR: <reason>".
#include <Windows.h>
#include <AccCtrl.h>
#include <AclAPI.h>
#include <sddl.h>
#include <TlHelp32.h>

#include <array>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>

namespace {

int fail(const std::string& reason) {
    std::printf("ERROR: %s\n", reason.c_str());
    std::fflush(stdout);
    return 1;
}

std::string win_error(const char* what) {
    return std::string(what) + " (Windows error " + std::to_string(GetLastError()) + ")";
}

struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE h = nullptr) : value(h) {}
    ~Handle() { if (value != nullptr && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

bool same_path(const std::wstring& a, const std::wstring& b) {
    std::array<wchar_t, 32768> left{};
    std::array<wchar_t, 32768> right{};
    const DWORD left_length = GetFullPathNameW(a.c_str(), static_cast<DWORD>(left.size()), left.data(), nullptr);
    const DWORD right_length = GetFullPathNameW(b.c_str(), static_cast<DWORD>(right.size()), right.data(), nullptr);
    return left_length > 0 && left_length < left.size() && right_length > 0 && right_length < right.size() &&
           CompareStringOrdinal(left.data(), static_cast<int>(left_length), right.data(),
                                static_cast<int>(right_length), TRUE) == CSTR_EQUAL;
}

// Packaged (UWP/GDK) processes can only load files that "ALL APPLICATION PACKAGES" may read.
bool grant_package_read(const std::filesystem::path& path, std::string& error) {
    PSID all_packages = nullptr;
    PSID all_restricted = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &all_packages) ||
        !ConvertStringSidToSidW(L"S-1-15-2-2", &all_restricted)) {
        error = win_error("Could not build the package SIDs");
        if (all_packages != nullptr) LocalFree(all_packages);
        return false;
    }
    EXPLICIT_ACCESSW access[2]{};
    PSID sids[2] = {all_packages, all_restricted};
    for (int i = 0; i < 2; ++i) {
        access[i].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        access[i].grfAccessMode = GRANT_ACCESS;
        access[i].grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        access[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access[i].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        access[i].Trustee.ptstrName = reinterpret_cast<LPWSTR>(sids[i]);
    }
    PACL old_acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    std::wstring native = path.wstring();
    DWORD status = GetNamedSecurityInfoW(native.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                         nullptr, nullptr, &old_acl, nullptr, &descriptor);
    PACL new_acl = nullptr;
    if (status == ERROR_SUCCESS) status = SetEntriesInAclW(2, access, old_acl, &new_acl);
    if (status == ERROR_SUCCESS)
        status = SetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                       nullptr, nullptr, new_acl, nullptr);
    if (new_acl != nullptr) LocalFree(new_acl);
    if (descriptor != nullptr) LocalFree(descriptor);
    LocalFree(all_packages);
    LocalFree(all_restricted);
    if (status != ERROR_SUCCESS) {
        error = "Could not grant package read access to " + path.string() + " (error " +
                std::to_string(status) + ")";
        return false;
    }
    return true;
}

bool module_loaded(DWORD pid, const std::wstring& module_name) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
    if (snapshot.value == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Module32FirstW(snapshot.value, &entry); ok; ok = Module32NextW(snapshot.value, &entry)) {
        if (_wcsicmp(entry.szModule, module_name.c_str()) == 0) return true;
    }
    return false;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    DWORD pid = 0;
    std::wstring image;
    std::wstring dll;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring key = argv[i];
        if (key == L"--pid") pid = static_cast<DWORD>(std::wcstoul(argv[i + 1], nullptr, 10));
        else if (key == L"--image") image = argv[i + 1];
        else if (key == L"--dll") dll = argv[i + 1];
    }
    if (pid == 0 || image.empty() || dll.empty())
        return fail("usage: aqua_injector --pid <pid> --image <game exe> --dll <aqua_bedrock.dll>");

    std::error_code ignored;
    const auto dll_path = std::filesystem::absolute(dll, ignored);
    if (!std::filesystem::is_regular_file(dll_path, ignored))
        return fail("The Aqua in-game DLL was not found: " + dll_path.string());

    Handle process(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_LIMITED_INFORMATION |
                                   PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                               FALSE, pid));
    if (process.value == nullptr) return fail(win_error("Could not open the Minecraft process"));

    std::array<wchar_t, 32768> actual{};
    DWORD actual_length = static_cast<DWORD>(actual.size());
    if (!QueryFullProcessImageNameW(process.value, 0, actual.data(), &actual_length))
        return fail(win_error("Could not read the Minecraft process path"));
    if (!same_path(std::wstring(actual.data(), actual_length), image))
        return fail("The target process is not the Minecraft executable the launcher validated.");

#if defined(_WIN64)
    BOOL wow64 = FALSE;
    if (IsWow64Process(process.value, &wow64) && wow64)
        return fail("Minecraft is a 32-bit process; the Aqua DLL is 64-bit.");
#endif

    const std::wstring module_name = dll_path.filename().wstring();
    if (module_loaded(pid, module_name)) {
        std::printf("ALREADY_LOADED\n");
        return 0;
    }

    std::string acl_error;
    if (!grant_package_read(dll_path.parent_path(), acl_error)) return fail(acl_error);

    const std::wstring native_path = dll_path.wstring();
    const SIZE_T bytes = (native_path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process.value, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote == nullptr) return fail(win_error("Could not allocate memory in Minecraft"));
    if (!WriteProcessMemory(process.value, remote, native_path.c_str(), bytes, nullptr)) {
        const auto message = win_error("Could not write the DLL path into Minecraft");
        VirtualFreeEx(process.value, remote, 0, MEM_RELEASE);
        return fail(message);
    }

    const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    const auto load_library = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        reinterpret_cast<void*>(GetProcAddress(kernel32, "LoadLibraryW")));
    Handle thread(CreateRemoteThread(process.value, nullptr, 0, load_library, remote, 0, nullptr));
    if (thread.value == nullptr) {
        const auto message = win_error("Could not start the loader thread in Minecraft");
        VirtualFreeEx(process.value, remote, 0, MEM_RELEASE);
        return fail(message);
    }
    const DWORD wait = WaitForSingleObject(thread.value, 10000);
    DWORD module_handle_low = 0;
    GetExitCodeThread(thread.value, &module_handle_low);
    VirtualFreeEx(process.value, remote, 0, MEM_RELEASE);
    if (wait != WAIT_OBJECT_0) return fail("Minecraft did not finish loading the DLL within 10 seconds.");
    if (module_handle_low == 0 && !module_loaded(pid, module_name))
        return fail("Windows refused to load the Aqua DLL into Minecraft (check the DLL's dependencies).");

    std::printf("OK\n");
    return 0;
}
