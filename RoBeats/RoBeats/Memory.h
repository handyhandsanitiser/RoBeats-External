// Roblox memory access (x64).
//
// Roblox is 64-bit and its anti-cheat strips PROCESS_VM_READ from handles opened
// by non-elevated callers, so the UI has to run as administrator.

#pragma once
#include <cstdint>
#include <string>
#include <Windows.h>
#include <TlHelp32.h>
#include "Vector3.h"
#include "Offsets.h"

using std::string;
using std::wstring;

extern HANDLE hProc;
extern HWND hwnd;
extern DWORD procId;
extern uintptr_t baseAddress;

// Process
DWORD GetProcessId(const wchar_t* name);
bool OpenRoblox();
uintptr_t GetBaseAddress(HANDLE process);

// Reading
bool ReadRaw(uintptr_t addr, void* buf, size_t size);
string ReadString(uintptr_t stringObject);

template<typename T>
T Read(const uintptr_t addr) {
    T buf{};
    if (!ReadRaw(addr, &buf, sizeof(T)))
        return {};
    return buf;
}

template<>
inline Vector3 Read(const uintptr_t addr) {
    float buf[3]{};
    if (!ReadRaw(addr, buf, sizeof(buf)))
        return { 0, 0, 0 };
    return { buf[0], buf[1], buf[2] };
}

template<>
inline bool Read(const uintptr_t addr) {
    unsigned char buf = 0;
    if (!ReadRaw(addr, &buf, 1))
        return false;
    return buf != 0;
}
