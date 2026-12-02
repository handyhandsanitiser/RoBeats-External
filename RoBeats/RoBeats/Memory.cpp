#include "Memory.h"
#include <vector>

HANDLE hProc = 0;
HWND hwnd = 0;
DWORD procId = 0;
uintptr_t baseAddress = 0;

// Process

struct WindowSearch {
    DWORD pid;
    HWND best;
    long long bestArea;
};

static BOOL CALLBACK EnumWindowsCallback(HWND candidate, LPARAM param) {
    WindowSearch* search = reinterpret_cast<WindowSearch*>(param);

    DWORD windowPid = 0;
    GetWindowThreadProcessId(candidate, &windowPid);
    if (windowPid != search->pid || !IsWindowVisible(candidate))
        return TRUE;

    RECT rect{};
    if (!GetClientRect(candidate, &rect))
        return TRUE;

    // Roblox keeps splash and hidden windows around; take the largest visible one.
    long long area = static_cast<long long>(rect.right - rect.left) * (rect.bottom - rect.top);
    if (area > search->bestArea) {
        search->bestArea = area;
        search->best = candidate;
    }

    return TRUE;
}

DWORD GetProcessId(const wchar_t* name) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD found = 0;

    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, name) == 0) {
                found = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return found;
}

uintptr_t GetBaseAddress(HANDLE process) {
    if (!process)
        return 0;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, procId);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;

    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    uintptr_t base = 0;

    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szModule, L"RobloxPlayerBeta.exe") == 0) {
                base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return base;
}

bool OpenRoblox() {
    procId = GetProcessId(L"RobloxPlayerBeta.exe");
    if (!procId)
        return false;

    hProc = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, procId);
    if (!hProc)
        return false; // Almost always "not running as administrator"

    WindowSearch search{ procId, 0, 0 };
    EnumWindows(EnumWindowsCallback, reinterpret_cast<LPARAM>(&search));
    hwnd = search.best;

    baseAddress = GetBaseAddress(hProc);
    return baseAddress != 0;
}

// Reading

bool ReadRaw(uintptr_t addr, void* buf, size_t size) {
    if (!hProc || !addr || !buf || !size)
        return false;

    SIZE_T read = 0;
    return ReadProcessMemory(hProc, reinterpret_cast<LPCVOID>(addr), buf, size, &read) && read == size;
}

string ReadString(uintptr_t stringObject) {
    if (!stringObject)
        return "";

    int length = Read<int>(stringObject + Offsets::StringLength);
    if (length <= 0 || length > 512)
        return "";

    std::vector<char> buffer(static_cast<size_t>(length) + 1, 0);
    uintptr_t source = length <= static_cast<int>(Offsets::StringInlineLimit)
        ? stringObject
        : Read<uintptr_t>(stringObject);
    if (!source || !ReadRaw(source, buffer.data(), static_cast<size_t>(length)))
        return "";

    return string(buffer.data(), static_cast<size_t>(length));
}
