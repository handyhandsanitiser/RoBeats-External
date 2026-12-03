// RoBeats External - Dear ImGui front end.
//
// Replaces the WPF window with a plain Win32 + DirectX 11 + ImGui host. The
// autoplayer itself is unchanged: this process loads RoBeats.dll, pushes the
// same ExternalConfig through SetOptions, and listens on the existing
// \\.\pipe\RoBeatsPipe for "Attached" / "Detached" events.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <cfloat>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <array>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#include "AppState.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ---------------------------------------------------------------- D3D11 ----
static ID3D11Device* g_device = nullptr;
static ID3D11DeviceContext* g_context = nullptr;
static IDXGISwapChain* g_swapChain = nullptr;
static ID3D11RenderTargetView* g_targetView = nullptr;
static bool g_swapChainOccluded = false;
static UINT g_resizeWidth = 0, g_resizeHeight = 0;

static void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (backBuffer) {
        g_device->CreateRenderTargetView(backBuffer, nullptr, &g_targetView);
        backBuffer->Release();
    }
}

static void CleanupRenderTarget() {
    if (g_targetView) {
        g_targetView->Release();
        g_targetView = nullptr;
    }
}

static bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 2;
    desc.BufferDesc.Width = 0;
    desc.BufferDesc.Height = 0;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferDesc.RefreshRate.Numerator = 60;
    desc.BufferDesc.RefreshRate.Denominator = 1;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
    if (D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                      D3D11_SDK_VERSION, &desc, &g_swapChain, &g_device, &obtained,
                                      &g_context) == S_OK)
        return true;

    // Fall back to WARP: a VM or a machine without a usable GPU still gets a UI.
    if (D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                      D3D11_SDK_VERSION, &desc, &g_swapChain, &g_device, &obtained,
                                      &g_context) == S_OK)
        return true;

    return false;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

// ------------------------------------------------------------ DLL bridge ----
struct Backend {
    HMODULE module = nullptr;
    int (*Inject)() = nullptr;
    void (*Detach)() = nullptr;
    void (*SetOptions)(UiConfig) = nullptr;
    void (*SetJudgementMix)(int, int, int, int) = nullptr;

    // Optional diagnostics. Present in current builds; a missing one simply
    // hides its row instead of breaking the window.
    unsigned long long (*GetIterations)() = nullptr;
    unsigned long long (*GetNotesSeen)() = nullptr;
    unsigned long long (*GetPresses)() = nullptr;
    unsigned long long (*GetSkipped)() = nullptr;
    unsigned long long (*GetForceGreats)() = nullptr;
    unsigned long long (*GetEarlyPresses)() = nullptr;
    unsigned long long (*GetLatePresses)() = nullptr;
    unsigned long long (*GetWatched)() = nullptr;
    unsigned long long (*GetPerfectCount)() = nullptr;
    unsigned long long (*GetGreatCount)() = nullptr;
    unsigned long long (*GetOkayCount)() = nullptr;
    unsigned long long (*GetMissCount)() = nullptr;
    int (*GetPeriodMs)() = nullptr;
    bool (*IsAttached)() = nullptr;

    // Offset auto-update state. Optional: an older DLL simply hides the tab body.
    const char* (*GetOffsetsSummary)() = nullptr;
    const char* (*GetOffsetsDetail)() = nullptr;
    int (*GetOffsetsState)() = nullptr; // 0 not fetched, 1 table in use, 2 none
    int (*RefreshOffsets)() = nullptr;


    std::string error;
};

static Backend g_backend;

static std::wstring ExeDirectory() {
    wchar_t path[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring directory(path, length);
    size_t separator = directory.find_last_of(L'\\');
    return separator == std::wstring::npos ? std::wstring(L".") : directory.substr(0, separator);
}

static void LoadBackend() {
    const std::wstring dllPath = ExeDirectory() + L"\\RoBeats.dll";
    g_backend.module = LoadLibraryW(dllPath.c_str());
    if (!g_backend.module) {
        g_backend.error = "RoBeats.dll missing next to the exe";
        return;
    }

    g_backend.Inject = reinterpret_cast<int (*)()>(GetProcAddress(g_backend.module, "Inject"));
    g_backend.Detach = reinterpret_cast<void (*)()>(GetProcAddress(g_backend.module, "Detach"));
    g_backend.SetOptions = reinterpret_cast<void (*)(UiConfig)>(GetProcAddress(g_backend.module, "SetOptions"));
    g_backend.SetJudgementMix = reinterpret_cast<void (*)(int, int, int, int)>(GetProcAddress(g_backend.module, "SetJudgementMix"));

    // Counters are all exported as `unsigned long long GetX()`.
    auto counter = [](const char* name) -> unsigned long long (*)() {
        return reinterpret_cast<unsigned long long (*)()>(GetProcAddress(g_backend.module, name));
    };
    g_backend.GetIterations = counter("GetIterations");
    g_backend.GetNotesSeen = counter("GetNotesSeen");
    g_backend.GetPresses = counter("GetPresses");
    g_backend.GetSkipped = counter("GetSkipped");
    g_backend.GetForceGreats = counter("GetForceGreats");
    g_backend.GetEarlyPresses = counter("GetEarlyPresses");
    g_backend.GetLatePresses = counter("GetLatePresses");
    g_backend.GetWatched = counter("GetWatched");
    g_backend.GetPerfectCount = counter("GetPerfectCount");
    g_backend.GetGreatCount = counter("GetGreatCount");
    g_backend.GetOkayCount = counter("GetOkayCount");
    g_backend.GetMissCount = counter("GetMissCount");
    g_backend.GetPeriodMs = reinterpret_cast<int (*)()>(GetProcAddress(g_backend.module, "GetPeriodMs"));
    g_backend.IsAttached = reinterpret_cast<bool (*)()>(GetProcAddress(g_backend.module, "IsAttached"));
    g_backend.GetOffsetsSummary = reinterpret_cast<const char* (*)()>(GetProcAddress(g_backend.module, "GetOffsetsSummary"));
    g_backend.GetOffsetsDetail = reinterpret_cast<const char* (*)()>(GetProcAddress(g_backend.module, "GetOffsetsDetail"));
    g_backend.GetOffsetsState = reinterpret_cast<int (*)()>(GetProcAddress(g_backend.module, "GetOffsetsState"));
    g_backend.RefreshOffsets = reinterpret_cast<int (*)()>(GetProcAddress(g_backend.module, "RefreshOffsets"));


    if (!g_backend.Inject || !g_backend.Detach || !g_backend.SetOptions)
        g_backend.error = "RoBeats.dll is missing its exports";
}

// ------------------------------------------------------------- UI state -----
static AppState g_state;
static std::array<std::array<char, 24>, 4> g_keyStorage{}; // owns the pointers handed to SetOptions
static std::array<char, 32> g_keyBuffer[4]{};
static std::string g_configPath;

static std::string Narrow(const std::wstring& value) {
    if (value.empty())
        return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(), nullptr, 0, nullptr, nullptr);
    std::string narrow(size > 0 ? size : 0, '\0');
    if (size > 0)
        WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(), narrow.data(), size, nullptr, nullptr);
    return narrow;
}

static std::wstring Widen(const std::string& value) {
    if (value.empty())
        return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), (int)value.size(), nullptr, 0);
    std::wstring wide(size > 0 ? size : 0, L'\0');
    if (size > 0)
        MultiByteToWideChar(CP_UTF8, 0, value.c_str(), (int)value.size(), wide.data(), size);
    return wide;
}

static std::atomic<bool> g_attached { false };
static std::atomic<bool> g_attaching { false };
static std::atomic<bool> g_detaching { false };
static std::atomic<bool> g_running { true };
static std::atomic<bool> g_pipeRunning { true };

// Offset refresh runs off the UI thread: one HTTPS request can take a second on
// a cold connection, and the window must keep painting.
static std::atomic<bool> g_refreshing { false };
static std::atomic<bool> g_refreshed { false };
static std::atomic<int> g_refreshApplied { 0 };

static std::mutex g_statusMutex;
static std::string g_statusText = "Attach";
static ULONGLONG g_statusUntil = 0;

// Last "Offsets ..." line the DLL pushed down the pipe, shown on the loading
// screen so the wait has something to report.
static std::mutex g_offsetsLineMutex;
static std::string g_offsetsLine;

// Set when an attach ended without a usable offset table. The window then shows
// the production-channel gate instead of a bare error code.
static std::atomic<bool> g_offsetsGate { false };

static void PushConfig() {
    if (!g_backend.SetOptions)
        return;
    UiConfig wire{};
    BuildExternalConfig(g_state, g_keyStorage, wire);
    g_backend.SetOptions(wire);
}

// Judgement mix is its own call so the wire struct keeps its pinned layout.
static void PushMix() {
    if (g_backend.SetJudgementMix)
        g_backend.SetJudgementMix(g_state.MixPerfect, g_state.MixGreat, g_state.MixOkay, g_state.MixMiss);
}

static void SetStatus(const std::string& text, unsigned long long durationMs) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_statusText = text;
    g_statusUntil = durationMs ? GetTickCount64() + durationMs : 0;
}

// Inject() runs synchronously and fetches the offset table first, so the whole
// call can take a second or two. The loading overlay is up for exactly that
// long, and a failure with no table raises the gate instead of a bare code.
static void BeginAttach() {
    g_attaching = true;
    g_offsetsGate = false;
    {
        std::lock_guard<std::mutex> lock(g_offsetsLineMutex);
        g_offsetsLine.clear();
    }
    SetStatus("Attaching...", 0);
    PushConfig(); // the loop reads the rate and keys the moment it starts
    PushMix();

    std::thread([] {
        const int code = g_backend.Inject();
        const bool noTable = g_backend.GetOffsetsState && g_backend.GetOffsetsState() == 2;
        if (code != 0 && noTable)
            g_offsetsGate = true;
        g_attaching = false;
        switch (code) {
        case 0: break; // clean detach
        case 1: SetStatus("NO RBLX", 2500); break;
        case 2: SetStatus("NO WS", 2500); break;
        case 3: SetStatus("NO DM", 2500); break;
        default: SetStatus("ERROR: " + std::to_string(code), 2500); break;
        }
    }).detach();
}

// ------------------------------------------------------------- pipe feed ----
static void HandleEvent(const std::string& line) {
    if (line == "Attached") {
        g_attached = true;
        g_attaching = false;
        SetStatus("Detach", 0);
    }
    else if (line == "Detached") {
        g_attached = false;
        g_attaching = false;
        SetStatus("Attach", 0);
    }
    else if (line.rfind("Offsets ", 0) == 0) {
        std::lock_guard<std::mutex> lock(g_offsetsLineMutex);
        g_offsetsLine = line;
    }
}

static void PipeServer() {
    while (g_pipeRunning) {
        // DUPLEX: the DLL opens the client with GENERIC_READ | GENERIC_WRITE, so
        // an inbound-only server rejects its CreateFile and no events ever arrive.
        HANDLE pipe = CreateNamedPipeW(L"\\\\.\\pipe\\RoBeatsPipe", PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1, 4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(250);
            continue;
        }

        // The DLL is the client; it connects from Inject().
        if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            Sleep(100);
            continue;
        }

        std::string pending;
        char buffer[512];
        DWORD read = 0;
        while (g_pipeRunning && ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
            pending.append(buffer, read);
            size_t newline;
            while ((newline = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, newline);
                pending.erase(0, newline + 1);
                if (!line.empty())
                    HandleEvent(line);
            }
        }

        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        if (g_pipeRunning)
            Sleep(100); // let the DLL finish tearing its side down
    }
}

// ---------------------------------------------------------------- window ----
static WNDCLASSEXW g_windowClass{};

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_resizeWidth = (UINT)LOWORD(lParam);
        g_resizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) // disable ALT application menu
            return 0;
        break;
    case WM_CLOSE:
        // Only a fixed-size window exists, so close means quit.
        g_running = false;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ------------------------------------------------------------------ UI ------

// Neutral dark palette: the stock ImGui style mixes bright white frames with
// saturated blue accents, which reads as a wall of white on a dark desktop.
static void ApplyStyle() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.WindowBorderSize = 0.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.ScrollbarRounding = 3.0f;
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = ImVec4(0.90f, 0.90f, 0.91f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.52f, 0.55f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.075f, 0.082f, 1.00f);
    c[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.09f, 0.10f, 1.00f);
    c[ImGuiCol_Border] = ImVec4(0.20f, 0.20f, 0.22f, 1.00f);
    c[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.16f, 0.17f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.22f, 0.22f, 0.24f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.26f, 0.26f, 0.28f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.19f, 0.19f, 0.21f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.27f, 0.27f, 0.29f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.33f, 0.33f, 0.35f, 1.00f);
    c[ImGuiCol_CheckMark] = ImVec4(0.78f, 0.79f, 0.82f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.50f, 0.51f, 0.54f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.66f, 0.67f, 0.70f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.19f, 0.19f, 0.21f, 1.00f);
    c[ImGuiCol_Tab] = ImVec4(0.13f, 0.13f, 0.14f, 1.00f);
    c[ImGuiCol_TabHovered] = ImVec4(0.24f, 0.24f, 0.26f, 1.00f);
    c[ImGuiCol_TabActive] = ImVec4(0.20f, 0.20f, 0.22f, 1.00f);
    c[ImGuiCol_TabUnfocused] = ImVec4(0.11f, 0.11f, 0.12f, 1.00f);
    c[ImGuiCol_TabUnfocusedActive] = ImVec4(0.16f, 0.16f, 0.18f, 1.00f);
}

static void RefreshKeyBuffers() {
    for (size_t i = 0; i < 4; i++)
        std::snprintf(g_keyBuffer[i].data(), g_keyBuffer[i].size(), "%s",
                      KeyToDisplay(g_state.Keys[i]).c_str());
}

// The DLL only returns from Inject() on detach, so the pipe is the only push
// signal. Poll the loop's real state as well: if the pipe never connects, the
// button must still flip to Detach once the loop is running.
static void PollAttached() {
    if (!g_backend.IsAttached)
        return;

    const bool live = g_backend.IsAttached();
    if (!live) {
        g_detaching = false;
        if (g_attached) {
            g_attached = false;
            SetStatus("Attach", 0);
        }
        return;
    }

    if (g_attaching && !g_detaching) {
        g_attaching = false;
        g_attached = true;
        SetStatus("Detach", 0);
    }
}

static void StatRow(const char* label, unsigned long long value) {
    ImGui::TextUnformatted(label);
    ImGui::SameLine(185.0f);
    ImGui::Text("%llu", value);
}

static void DrawStatsTab() {
    if (!g_attached)
        ImGui::TextDisabled("Attach to see live counters.");

    if (g_backend.GetIterations)
        StatRow("Polls", g_backend.GetIterations());
    if (g_backend.GetPeriodMs) {
        ImGui::TextUnformatted("Pacer period");
        ImGui::SameLine(185.0f);
        ImGui::Text("%d ms", g_backend.GetPeriodMs());
    }
    if (g_backend.GetWatched)
        StatRow("Tracked notes", g_backend.GetWatched());
    if (g_backend.GetNotesSeen)
        StatRow("Notes crossed", g_backend.GetNotesSeen());
    if (g_backend.GetPresses)
        StatRow("Presses", g_backend.GetPresses());
    if (g_backend.GetSkipped)
        StatRow("Skipped", g_backend.GetSkipped());
    if (g_backend.GetEarlyPresses)
        StatRow("Early presses", g_backend.GetEarlyPresses());
    if (g_backend.GetLatePresses)
        StatRow("Late presses", g_backend.GetLatePresses());
    if (g_backend.GetForceGreats)
        StatRow("Great-only presses", g_backend.GetForceGreats());
    if (g_backend.GetPerfectCount)
        StatRow("Perfect notes", g_backend.GetPerfectCount());
    if (g_backend.GetGreatCount)
        StatRow("Great notes", g_backend.GetGreatCount());
    if (g_backend.GetOkayCount)
        StatRow("Okay notes", g_backend.GetOkayCount());
    if (g_backend.GetMissCount)
        StatRow("Missed notes", g_backend.GetMissCount());
}

// Offset state: which Roblox build the table belongs to, where it came from, and
// how many fields the service could supply. The rest are pinned in the DLL.
static void DrawOffsetsTab() {
    if (!g_backend.GetOffsetsSummary) {
        ImGui::TextDisabled("RoBeats.dll does not report offsets.");
        return;
    }

    ImGui::TextWrapped("%s", g_backend.GetOffsetsSummary());

    if (g_backend.GetOffsetsDetail) {
        const char* detail = g_backend.GetOffsetsDetail();
        if (detail && *detail)
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), "%s", detail);
    }

    ImGui::Separator();
    ImGui::TextDisabled(
        "Field offsets are fetched for the Roblox build installed here. A matching "
        "cache is reused, so a normal start makes no request.");

    ImGui::Spacing();
    ImGui::BeginDisabled(g_attached || g_attaching || g_refreshing);
    if (ImGui::Button("Refresh now", ImVec2(-FLT_MIN, 0))) {
        g_refreshing = true;
        g_refreshed = false;
        std::thread([] {
            g_refreshApplied = g_backend.RefreshOffsets();
            g_refreshing = false;
            g_refreshed = true;
        }).detach();
    }
    ImGui::EndDisabled();

    if (g_refreshing) {
        ImGui::TextDisabled("Checking getvexor.fyi...");
    }
    else if (g_refreshed) {
        const int applied = g_refreshApplied;
        if (applied < 0)
            ImGui::TextDisabled("Detach first: offsets are read once at attach.");
        else
            ImGui::Text("Refreshed: %d fields applied.", applied);
    }
    else if (g_attached || g_attaching) {
        ImGui::TextDisabled("Detach to refresh.");
    }
    else {
        ImGui::TextDisabled("Checks the service for this Roblox build.");
    }

    if (g_attached || g_attaching)
        ImGui::TextDisabled("The table is read once at attach, so refreshing after a "
                            "clientside update means detaching and attaching again.");
}

// ------------------------------------------------------------- overlays -----
static const char* kChannelDocs = "https://getvexor.fyi/auto-update";

// Full-window state, painted straight into the foreground draw list. A second
// ImGui window was tried first and stayed behind the focused main window, so
// this draws itself and hit-tests its own controls. It also covers the whole
// window while Inject() runs, which is where the offsets fetch happens.
static void DrawLoadingOverlay() {
    const bool loading = g_attaching;
    if (!loading && !g_offsetsGate)
        return;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const ImVec2 origin = viewport->Pos;
    const ImVec2 size = viewport->Size;
    const float centerX = origin.x + size.x * 0.5f;

    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(11, 11, 13, 255));

    auto centerText = [&](const char* text, ImU32 color, float y) {
        const ImVec2 extent = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2(centerX - extent.x * 0.5f, y), color, text);
        return extent.y;
    };

    if (loading) {
        float y = origin.y + size.y * 0.34f;

        const ImVec2 spinner(centerX, y + 18.0f);
        const float start = static_cast<float>(ImGui::GetTime()) * 5.0f;
        draw->PathClear();
        draw->PathArcTo(spinner, 18.0f, start, start + 4.2f, 40);
        draw->PathStroke(IM_COL32(184, 189, 204, 255), 0, 3.5f);

        y += 44.0f;
        y += centerText("Fetching offsets", IM_COL32(235, 235, 240, 255), y) + 6.0f;

        std::string line;
        {
            std::lock_guard<std::mutex> lock(g_offsetsLineMutex);
            line = g_offsetsLine;
        }
        y += centerText(line.empty() ? "Checking getvexor.fyi for your Roblox build" : line.c_str(),
                        IM_COL32(133, 133, 140, 255), y) + 8.0f;
        centerText("This runs once per Roblox update.", IM_COL32(115, 115, 120, 255), y);
        return;
    }

    float y = origin.y + size.y * 0.28f;
    y += centerText("Offsets are unavailable", IM_COL32(255, 140, 128, 255), y) + 4.0f;
    y += centerText("Are you on the Production channel?", IM_COL32(230, 230, 235, 255), y) + 8.0f;

    if (g_backend.GetOffsetsDetail) {
        const char* detail = g_backend.GetOffsetsDetail();
        if (detail && *detail) {
            std::string text = detail;
            if (text.size() > 52)
                text = text.substr(0, 51) + "...";
            y += centerText(text.c_str(), IM_COL32(140, 140, 145, 255), y) + 10.0f;
        }
    }

    const char* label = "getvexor.fyi/auto-update";
    const ImVec2 extent = ImGui::CalcTextSize(label);
    const ImVec2 linkMin(centerX - extent.x * 0.5f, y);
    const ImVec2 linkMax(linkMin.x + extent.x, linkMin.y + extent.y);
    draw->AddText(linkMin, IM_COL32(140, 186, 255, 255), label);
    draw->AddLine(ImVec2(linkMin.x, linkMax.y - 1.0f), ImVec2(linkMax.x, linkMax.y - 1.0f),
                  IM_COL32(140, 186, 255, 255));

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    auto inside = [&](const ImVec2& min, const ImVec2& max) {
        return mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y;
    };

    if (inside(linkMin, linkMax)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            ShellExecuteW(nullptr, L"open", Widen(kChannelDocs).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    y = linkMax.y + 18.0f;
    const ImVec2 buttonSize(104.0f, 26.0f);
    const ImVec2 tryMin(centerX - buttonSize.x - 5.0f, y);
    const ImVec2 tryMax(tryMin.x + buttonSize.x, tryMin.y + buttonSize.y);
    const ImVec2 closeMin(centerX + 5.0f, y);
    const ImVec2 closeMax(closeMin.x + buttonSize.x, closeMin.y + buttonSize.y);

    auto button = [&](const ImVec2& min, const ImVec2& max, const char* text, bool hot) {
        draw->AddRectFilled(min, max, hot ? IM_COL32(69, 69, 74, 255) : IM_COL32(48, 48, 53, 255), 4.0f);
        const ImVec2 textSize = ImGui::CalcTextSize(text);
        draw->AddText(ImVec2((min.x + max.x - textSize.x) * 0.5f, (min.y + max.y - textSize.y) * 0.5f),
                      IM_COL32(225, 225, 230, 255), text);
    };

    const bool tryHot = inside(tryMin, tryMax);
    const bool closeHot = inside(closeMin, closeMax);
    button(tryMin, tryMax, "Try again", tryHot);
    button(closeMin, closeMax, "Close", closeHot);

    if (tryHot || closeHot)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (tryHot)
            BeginAttach();
        else if (closeHot)
            g_offsetsGate = false;
    }

    centerText("Switch channels from the Roblox launcher.", IM_COL32(100, 100, 105, 255), closeMax.y + 16.0f);
    centerText("Relaunch it, then press Try again.", IM_COL32(100, 100, 105, 255), closeMax.y + 33.0f);
}

static void DrawUi() {
    PollAttached();

    // The loading screen owns the window while Inject() runs and stays up as the
    // channel gate afterwards. Skipping the main UI also keeps its widgets from
    // taking clicks through the overlay.
    if (g_attaching || g_offsetsGate) {
        DrawLoadingOverlay();
        return;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("RoBeats External", nullptr, flags);

    bool changed = false;

    // Attach / detach. The button label doubles as the status line.
    std::string label;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        if (g_attaching)
            label = "Attaching...";
        else if (g_attached)
            label = "Detach";
        else if (g_statusUntil && GetTickCount64() < g_statusUntil)
            label = g_statusText;
        else
            label = "Attach";
    }

    if (g_attaching || g_refreshing || !g_backend.Inject)
        ImGui::BeginDisabled();
    if (ImGui::Button(label.c_str(), ImVec2(-FLT_MIN, 0))) {
        if (!g_attached) {
            BeginAttach();
        }
        else {
            g_backend.Detach();
            g_detaching = true;
            g_attached = false;
            SetStatus("Attach", 0);
        }
    }
    if (g_attaching || g_refreshing || !g_backend.Inject)
        ImGui::EndDisabled();

    if (!g_backend.error.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", g_backend.error.c_str());

    ImGui::Separator();

    if (ImGui::BeginTabBar("RoBeatsTabs")) {
        if (ImGui::BeginTabItem("Autoplay")) {
            if (ImGui::Checkbox("Manual keys", &g_state.ManualKeys))
                changed = true;

            ImGui::BeginDisabled(!g_state.ManualKeys);
            // Width is measured once: after SameLine() the cursor sits at the
            // start of the previous box, so measuring in the loop shrinks each
            // box in turn.
            const float keyWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 3) / 4.0f;
            for (int i = 0; i < 4; i++) {
                ImGui::PushID(i);
                if (i)
                    ImGui::SameLine();
                ImGui::SetNextItemWidth(keyWidth);
                ImGui::InputText("##key", g_keyBuffer[i].data(), g_keyBuffer[i].size());
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    const std::string typed = g_keyBuffer[i].data();
                    const std::string mapped = KeyToEnum(typed);
                    if (mapped.empty()) {
                        // Empty box: keep the key that was already there.
                        std::snprintf(g_keyBuffer[i].data(), g_keyBuffer[i].size(), "%s",
                                      KeyToDisplay(g_state.Keys[i]).c_str());
                    }
                    else {
                        g_state.Keys[i] = mapped;
                        std::snprintf(g_keyBuffer[i].data(), g_keyBuffer[i].size(), "%s",
                                      KeyToDisplay(mapped).c_str());
                        changed = true;
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndDisabled();
            ImGui::TextDisabled("Lane order as they appear in game.");

            if (ImGui::SliderInt("Read rate", &g_state.TargetHz, 30, 1000, "%d Hz", ImGuiSliderFlags_AlwaysClamp))
                changed = true;
            ImGui::TextDisabled("Memory polling rate while attached.");

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Timing")) {
            // Exact timing turns the judgement mix off: every note is pressed on
            // its plane at 0 ms with no jitter, so nothing is rolled.
            if (ImGui::Checkbox("Exact timing (nothing random)", &g_state.ExactTiming))
                changed = true;
            ImGui::TextDisabled("Presses every note on its plane and lets every tail go at the tail plane.");
            ImGui::TextDisabled("Overrides the mix below, so every run scores the same way.");
            ImGui::Separator();

            // Four weights instead of one "Greats" slider: every note is rolled
            // against them, so the run's judgement split is chosen here.
            ImGui::BeginDisabled(g_state.ExactTiming);
            bool mixChanged = false;
            mixChanged |= ImGui::SliderInt("Perfect", &g_state.MixPerfect, 0, 100, "%d",
                                           ImGuiSliderFlags_AlwaysClamp);
            mixChanged |= ImGui::SliderInt("Greats", &g_state.MixGreat, 0, 100, "%d",
                                           ImGuiSliderFlags_AlwaysClamp);
            mixChanged |= ImGui::SliderInt("Okays", &g_state.MixOkay, 0, 100, "%d",
                                           ImGuiSliderFlags_AlwaysClamp);
            mixChanged |= ImGui::SliderInt("Miss", &g_state.MixMiss, 0, 100, "%d",
                                           ImGuiSliderFlags_AlwaysClamp);
            ImGui::EndDisabled();

            if (mixChanged) {
                changed = true;
                PushMix();
            }

            // Weights are relative, so show what they actually add up to.
            const int total = g_state.MixPerfect + g_state.MixGreat + g_state.MixOkay + g_state.MixMiss;
            if (g_state.ExactTiming) {
                ImGui::Separator();
                ImGui::Text("Exact timing: mix ignored, every note pressed on its plane.");
            }
            else if (total > 0) {
                auto share = [total](int weight) { return (weight * 100 + total / 2) / total; };
                ImGui::Separator();
                ImGui::Text("Perfect %d%%", share(g_state.MixPerfect));
                ImGui::Text("Greats %d%%", share(g_state.MixGreat));
                ImGui::Text("Okays %d%%", share(g_state.MixOkay));
                ImGui::Text("Miss %d%%", share(g_state.MixMiss));
            }
            else {
                ImGui::TextDisabled("All weights are zero: every note is pressed perfectly.");
            }

            ImGui::TextDisabled("Misses are notes left unpressed, so they score as the game's own miss.");

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Stats")) {
            DrawStatsTab();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Offsets")) {
            DrawOffsetsTab();
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    ImGui::Separator();
    ImGui::TextDisabled("%s", g_attached ? "Attached" : "Not attached");

    if (changed)
        PushConfig();

    ImGui::End();
}

// ---------------------------------------------------------------- entry -----
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    g_configPath = Narrow(ExeDirectory() + L"\\RoBeats.config");
    if (!LoadConfig(g_configPath.c_str(), g_state))
        LoadConfig("RoBeats.config", g_state); // launched from another cwd

    // The mix replaces the old Legit-mode / Greats / Great-only controls: those
    // flags are pinned here so a stale config file cannot override the sliders.
    g_state.LegitMode = true;
    g_state.ForceGreats = false;
    RefreshKeyBuffers();

    LoadBackend();
    PushConfig();
    PushMix();

    // Icon comes from resource.rc (built from asset\RoBeats.ico).
    HICON bigIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0,
                                      LR_DEFAULTSIZE | LR_SHARED);
    HICON smallIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                        LR_SHARED);

    g_windowClass = { sizeof(WNDCLASSEXW), CS_CLASSDC, WndProc, 0, 0, instance, bigIcon, nullptr,
                      nullptr, nullptr, L"RoBeatsImGui", smallIcon };
    RegisterClassExW(&g_windowClass);

    RECT rect{ 0, 0, 460, 380 };
    AdjustWindowRect(&rect, WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    HWND hwnd = CreateWindowW(g_windowClass.lpszClassName, L"RoBeats External",
                              WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                              CW_USEDEFAULT, CW_USEDEFAULT,
                              rect.right - rect.left, rect.bottom - rect.top,
                              nullptr, nullptr, instance, nullptr);
    if (!hwnd)
        return 1;

    // Native dark title bar. Attribute 20 is the current id, 19 the pre-20H1 one.
    BOOL darkTitle = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &darkTitle, sizeof(darkTitle))))
        DwmSetWindowAttribute(hwnd, 19, &darkTitle, sizeof(darkTitle));

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(g_windowClass.lpszClassName, instance);
        MessageBoxW(nullptr, L"Direct3D 11 could not be initialised.", L"RoBeats External", MB_ICONERROR);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    // WM_SETICON covers the title bar and taskbar button explicitly.
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)bigIcon);
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)smallIcon);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // no imgui.ini clutter next to the exe
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ApplyStyle();

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    std::thread(PipeServer).detach();

    CreateRenderTarget();

    while (g_running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                g_running = false;
        }
        if (!g_running)
            break;

        if (g_swapChainOccluded && g_swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            Sleep(10);
            continue;
        }
        g_swapChainOccluded = false;

        if (g_resizeWidth && g_resizeHeight) {
            CleanupRenderTarget();
            g_swapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = g_resizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        DrawUi();

        ImGui::Render();
        const float clear[4] = { 0.07f, 0.07f, 0.07f, 1.0f };
        g_context->OMSetRenderTargets(1, &g_targetView, nullptr);
        g_context->ClearRenderTargetView(g_targetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT present = g_swapChain->Present(1, 0);
        g_swapChainOccluded = present == DXGI_STATUS_OCCLUDED;
    }

    if (g_attached)
        g_backend.Detach();
    SaveConfig(g_configPath.c_str(), g_state);

    g_pipeRunning = false;
    // The pipe thread may still sit inside ConnectNamedPipe; process exit ends it.

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(g_windowClass.lpszClassName, instance);

    // RoBeats.dll is deliberately not unloaded: a detach may still be unwinding
    // its loop thread, and process teardown frees it anyway.
    return 0;
}
