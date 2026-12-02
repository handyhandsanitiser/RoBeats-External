#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include <iostream>
#include "Memory.h"
#include "Instance.h"
#include "Vector3.h"
#include "RoBeats.h"
#include "RbxInput.h"
#include "OffsetUpdater.h"
#include "Pacer.h"
using namespace RoBeats;

// Layout contract with UI.Config (marshalled offsets measured on the UI side:
// 0 / 8 / 40 / 44 / 48 / 52, size 56). A mismatch here is a compile error instead
// of silent garbage in the Greats slider or the Force Greats toggle.
static_assert(sizeof(ExternalConfig) == 56, "ExternalConfig must match UI.Config");
static_assert(offsetof(ExternalConfig, ManualKeys) == 0, "ExternalConfig.ManualKeys offset");
static_assert(offsetof(ExternalConfig, Keys) == 8, "ExternalConfig.Keys offset");
static_assert(offsetof(ExternalConfig, TargetHz) == 40, "ExternalConfig.TargetHz offset");
static_assert(offsetof(ExternalConfig, LegitMode) == 44, "ExternalConfig.LegitMode offset");
static_assert(offsetof(ExternalConfig, Greats) == 48, "ExternalConfig.Greats offset");
static_assert(offsetof(ExternalConfig, ForceGreats) == 52, "ExternalConfig.ForceGreats offset");

HANDLE hPipe = INVALID_HANDLE_VALUE;
// Atomic: the UI thread reads this through IsAttached() while the loop thread
// writes it on attach and detach.
std::atomic<bool> running { false };
static Pacer pacer; // global so the UI can retune the read rate while attached
static bool offsetsLoaded = false;
static volatile unsigned long long iterationCount = 0;
static volatile unsigned long long pressCount = 0;
static volatile unsigned long long skippedCount = 0;
static volatile unsigned long long noteCount = 0;
static volatile unsigned long long watchedCount = 0;
static volatile unsigned long long legitGreatCount = 0;
static volatile unsigned long long forceGreatCount = 0;
static volatile unsigned long long tailReleaseCount = 0;
static volatile unsigned long long earlyPressCount = 0;
static volatile unsigned long long latePressCount = 0;

// Judgement split for the current run, classified with RoBeats' own windows
// (see InternalConfig): Perfect -20..+40 ms, Great -95..-20 and +40..+190, Okay
// beyond that. A Miss is a note that crossed its plane unpressed.
static volatile unsigned long long perfectCount = 0;
static volatile unsigned long long greatCount = 0;
static volatile unsigned long long okayCount = 0;
static volatile unsigned long long missCount = 0;

// Judgement mix from the window: relative weights for perfect, great, okay and
// miss. Normalised by their sum, so 40/40/20/0 and 4/4/2/0 mean the same thing.
static std::atomic<int> mixPerfect { 100 };
static std::atomic<int> mixGreat { 0 };
static std::atomic<int> mixOkay { 0 };
static std::atomic<int> mixMiss { 0 };

void SendEvent(string msg) {
    if (hPipe != INVALID_HANDLE_VALUE) {
        WriteFile(hPipe, (msg + '\n').c_str(), msg.length() + 1, 0, 0);
    }
}

// Folder this DLL sits in. Everything version-bound (offsets cache, ini) lives
// next to it, so the exe and the DLL can be moved as a pair.
static std::string ModuleDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&ModuleDirectory), &module))
        return {};

    char path[MAX_PATH]{};
    if (!GetModuleFileNameA(module, path, MAX_PATH))
        return {};

    // 0x5C avoids embedding a backslash literal here
    const char pathSeparator = static_cast<char>(0x5C);
    std::string directory(path);
    size_t separator = directory.find_last_of(pathSeparator);
    if (separator == std::string::npos)
        return {};
    return directory.substr(0, separator);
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

// Fetch (or reuse) the offsets for the Roblox build that is installed, then let
// offsets.ini override whatever a human knows better. The download runs before
// the first read: a stale table read once is a wrong offset for the whole
// session (cached pointers are never re-derived).
static void ApplyIniOverrides() {
    const std::string directory = ModuleDirectory();
    if (directory.empty())
        return;

    const std::string ini = directory + "\\offsets.ini";
    if (Offsets::Load(ini.c_str()) > 0)
        SendEvent("Offsets ini applied");
}

static void PrepareOffsets() {
    if (offsetsLoaded)
        return;
    offsetsLoaded = true;

    const std::string directory = ModuleDirectory();
    if (!directory.empty())
        Offsets::SetDirectory(Widen(directory));

    // The offsets have to belong to the client being read. Two clients can run
    // side by side (Fishstrap next to the official install, or two accounts),
    // and process order in the snapshot is not stable.
    Offsets::SetTargetPid(procId);

    Offsets::SyncResult result = Offsets::Sync(false);
    SendEvent("Offsets " + Offsets::Summary() + (result.detail.empty() ? "" : " (" + result.detail + ")"));

    // A hand fix beats the download.
    ApplyIniOverrides();
    Offsets::UpdateAdornmentBlock();
}

// The game pools 300 note adornments, but depool() creates a brand new instance
// when the pool runs dry, and a fresh pool folder can appear between songs. A
// list built once at attach silently stops seeing those notes.
//
// Class descriptors are per-class singletons, so caching the cylinder descriptor
// lets the pool poll below tell a note from a hit-effect sphere with one read.
static uintptr_t cylinderDescriptor = 0;
static int poolFailures = 0;
static volatile unsigned long long poolAdds = 0;

struct AdornPool {
    uintptr_t Folder = 0;
    size_t Seen = 0; // children counted on the last successful poll
};

static vector<AdornPool> pools;
static uintptr_t cachedDataModel = 0;

// A teleport (guild hop, event place) replaces the DataModel; every cached
// pointer then points into freed memory. Two reads per second catch that.
// True when theo's FakeDataModel slot leads all the way to a Workspace. A slot
// holding a destroyed DataModel still reads class "DataModel" after a rejoin, so
// the Workspace read is what tells a live world from a dead one.
static bool ChainWorks(uintptr_t fake, uintptr_t& dm, uintptr_t& workspace) {
    dm = fake ? Read<uintptr_t>(fake + Offsets::FakeDataModelRealDataModel) : 0;
    if (!dm)
        return false;
    if (Instance(dm).GetClass() != "DataModel")
        return false;

    workspace = Read<uintptr_t>(dm + Offsets::DataModelWorkspace);
    return workspace != 0;
}

// Finds the module slot that does resolve, by scanning the image's data range for
// a pointer whose DataModel has a Workspace. Only runs when theo's slot is dead;
// the result is used for the rest of the session and never written to disk, so a
// Roblox update cannot inherit it.
static bool ScanDataModelSlot(uintptr_t& slotOffset, uintptr_t& dm, uintptr_t& workspace) {
    const uintptr_t start = baseAddress + 0x8000000;
    const uintptr_t end = baseAddress + 0x0B000000;
    vector<unsigned char> chunk(0x10000);

    for (uintptr_t address = start; address + chunk.size() <= end; address += chunk.size()) {
        if (!ReadRaw(address, chunk.data(), chunk.size()))
            continue;

        for (size_t i = 0; i + 8 <= chunk.size(); i += 8) {
            uintptr_t candidate = 0;
            memcpy(&candidate, chunk.data() + i, 8);
            if (candidate < 0x10000 || candidate > 0x7FFFFFFFFFFF)
                continue;

            uintptr_t foundDm = 0, foundWorkspace = 0;
            if (!ChainWorks(candidate, foundDm, foundWorkspace))
                continue;

            slotOffset = address + i - baseAddress;
            dm = foundDm;
            workspace = foundWorkspace;
            return true;
        }
    }
    return false;
}

// theo's slot first, then the slot scan. Sets `dm`/`workspace` on success.
static bool ResolveDataModel(uintptr_t& dm, uintptr_t& workspace) {
    const uintptr_t fake = Read<uintptr_t>(baseAddress + Offsets::FakeDataModelPointer);
    if (ChainWorks(fake, dm, workspace))
        return true;

    uintptr_t slot = 0;
    if (!ScanDataModelSlot(slot, dm, workspace))
        return false;

    Offsets::FakeDataModelPointer = slot;
    char buffer[64]{};
    snprintf(buffer, sizeof(buffer), "0x%llX", (unsigned long long)slot);
    SendEvent(string("DataModel slot repaired: FakeDataModel.Pointer=") + buffer);
    return true;
}

static bool RefreshDataModel() {
    uintptr_t dm = 0, workspaceAddr = 0;
    if (!ResolveDataModel(dm, workspaceAddr))
        return false;
    if (dm == cachedDataModel)
        return false;

    cachedDataModel = dm;
    RoBeats::game = Instance(dm);
    RoBeats::workspace = Workspace(workspaceAddr);
    RoBeats::guiService = GuiService(RoBeats::game.FindFirstChildOfClass("GuiService"));
    return true;
}

static void ScanAdornments(vector<Adornment>& watch) {
    std::unordered_set<uintptr_t> known;
    for (const Adornment& a : watch)
        known.insert(a.GetAddress());

    vector<AdornPool> found;

    for (const Instance& inst : workspace.GetDescendants()) {
        if (inst.GetClass() != "CylinderHandleAdornment")
            continue;

        if (!cylinderDescriptor)
            cylinderDescriptor = Read<uintptr_t>(inst.GetAddress() + Offsets::InstanceClassDescriptor);
        if (known.insert(inst.GetAddress()).second)
            watch.emplace_back(inst.GetAddress());

        // The adornment pool is whatever folder holds the notes. Following the
        // parent instead of a fixed folder name survives the game rebuilding it.
        uintptr_t parent = Read<uintptr_t>(inst.GetAddress() + Offsets::InstanceParent);
        bool seenPool = false;
        for (const AdornPool& pool : found)
            if (pool.Folder == parent && parent)
                seenPool = true;
        if (parent && !seenPool)
            found.push_back({ parent, 0 });
    }

    if (!found.empty())
        pools.swap(found);
}

static bool ReadPoolChildren(uintptr_t folder, vector<uintptr_t>& children) {
    uintptr_t childVector = Read<uintptr_t>(folder + Offsets::InstanceChildrenStart);
    if (!childVector)
        return false;

    uintptr_t header[2]{};
    if (!ReadRaw(childVector, header, sizeof(header)))
        return false;

    children.clear();
    if (!header[0] || header[1] <= header[0])
        return true;

    size_t stride = Offsets::InstanceChildrenStride ? Offsets::InstanceChildrenStride : 16;
    size_t count = (header[1] - header[0]) / stride;
    if (count > 4096)
        count = 4096;

    vector<unsigned char> buffer(count * stride);
    if (!ReadRaw(header[0], buffer.data(), buffer.size()))
        return false;

    children.reserve(count);
    for (size_t i = 0; i < count; i++) {
        uintptr_t child = *reinterpret_cast<uintptr_t*>(&buffer[i * stride]);
        if (child)
            children.push_back(child);
    }
    return true;
}

// Pick up adornments the pool created after attach. Returns false while no pool
// container is known, so the caller can fall back to a full workspace walk.
static bool PollPool(vector<Adornment>& watch) {
    if (pools.empty() || !cylinderDescriptor)
        return false;

    vector<uintptr_t> children;
    bool anyRead = false;

    for (AdornPool& pool : pools) {
        if (!ReadPoolChildren(pool.Folder, children)) {
            pool.Seen = 0;
            continue;
        }
        anyRead = true;

        std::unordered_set<uintptr_t> known;
        if (children.size() == pool.Seen || children.size() < pool.Seen) {
            pool.Seen = children.size();
            continue;
        }

        pool.Seen = children.size();
        known.reserve(watch.size() * 2);
        for (const Adornment& a : watch)
            known.insert(a.GetAddress());

        for (uintptr_t child : children) {
            if (!known.insert(child).second)
                continue;
            if (Read<uintptr_t>(child + Offsets::InstanceClassDescriptor) != cylinderDescriptor)
                continue; // spheres are hit effects, not notes
            watch.emplace_back(child);
            poolAdds++;
        }
    }

    if (anyRead)
        poolFailures = 0;
    else if (++poolFailures >= 3) {
        // Place reload: the containers died with the old DataModel, and so did
        // every entry in the list. Drop both and let a full scan rebuild them.
        poolFailures = 0;
        pools.clear();
        watch.clear();
        return false;
    }

    return anyRead;
}

void MainLoop() {
    vector<Adornment> watch;
    bool inGame = false, focused = true;

    ScanAdornments(watch);

    SendEvent("Attached");

    unsigned long long nextKeyGrab = 0, nextPoolPoll = 0, nextDeepScan = 0, nextWorldCheck = 0;

    while (IsWindow(hwnd) && running) {
        iterationCount++;
        pacer.Wait();

        unsigned long long now = GetTickCount64();

        // Runs even while unfocused, so the pool is complete before a song
        // starts. Cheap: one pointer read unless the pool actually grew.
        if (now >= nextPoolPoll) {
            if (!PollPool(watch))
                ScanAdornments(watch);
            watchedCount = watch.size();
            // Back off to a workspace walk per second until a stage exists
            nextPoolPoll = now + (pools.empty() ? 1000 : 100);
        }

        // A pool folder that was rebuilt for the same DataModel (new stage) is
        // picked up here without waiting for a read failure.
        if (now >= nextDeepScan) {
            ScanAdornments(watch);
            watchedCount = watch.size();
            nextDeepScan = now + 10000;
        }

        if (now >= nextWorldCheck) {
            if (RefreshDataModel()) {
                // Everything cached was part of the old place.
                Reset();
                inGame = false;
                watch.clear();
                pools.clear();
                cylinderDescriptor = 0;
                watchedCount = 0;
                nextDeepScan = 0;
            }
            nextWorldCheck = now + 1000;
        }

        if (GetForegroundWindow() != hwnd || guiService.IsMenuOpen()) {
            if (focused) {
                focused = false;
                Reset();
            }
            continue;
        }
        else {
            focused = true;
        }

        bool isCameraScriptable = workspace.CurrentCamera.IsScriptable();

        if (!inGame) {
            // Song start: scriptable camera means the stage is driving it. The
            // camera-height check only confirms we are on the default stage, so
            // failing it must not stop us from playing - manual keys still work.
            if (isCameraScriptable) {
                unsigned long long nowTicks = GetTickCount64();
                bool haveKeys = config.ManualKeys;

                // GrabKeys walks the whole workspace; do not run it every frame.
                if (!haveKeys && nowTicks >= nextKeyGrab) {
                    haveKeys = GrabKeys();
                    nextKeyGrab = nowTicks + 100;
                }

                if (haveKeys) {
                    inGame = true;
                    UpdateLanePositions();
                    // New chart: the judgement split describes this run only.
                    perfectCount = 0;
                    greatCount = 0;
                    okayCount = 0;
                    missCount = 0;
                }
            }

            if (!inGame)
                continue;
        }
        else if (inGame && !isCameraScriptable) {
            inGame = false;
            Reset();
            continue;
        }

        for (int i = 0; i < 4; i++) {
            if (releaseAt[i] && now >= releaseAt[i]) {
                RbxInput::Release(keys[i]);
                releaseAt[i] = 0;
            }
        }

        for (Adornment& inst : watch) {
            inst.Update();

            // Timing modes have to act between the game's position updates, or
            // every press collapses onto the same frame and the timing is canned.
            if (!inst.Visible || (!inst.CFrameChanged && !PreciseTiming()))
                continue;

            Lane lane = GetNearestLane(inst.Position);

            // Legit timing needs to know how fast this note approaches, and the
            // game only steps positions in bursts. Sample between changes (at
            // least 8 ms apart) and smooth the result.
            // Velocity from the first sighting to the latest game step, not from
            // single-frame deltas: those are quantised by the game's update rate
            // and a noisy speed turns into a badly timed press.
            if (inst.CFrameChanged && PreciseTiming()) {
                if (!inst.FirstMoveTick) {
                    inst.FirstMoveTick = now;
                    inst.FirstX = inst.Position.x;
                }
                inst.LastMovePos = inst.Position;
                inst.LastMoveTick = now;

                if (now > inst.FirstMoveTick && now - inst.FirstMoveTick >= 25) {
                    float span = (float)(now - inst.FirstMoveTick);
                    float delta = inst.Position.x - inst.FirstX;
                    float speed = delta / span;
                    if (std::fabs(speed) >= InternalConfig::legitMinMeasuredSpeed)
                        inst.Vx = speed;
                }
            }

            // One judgement roll per note, straight from the mix sliders. A note
            // rolled as Miss is never pressed, so the game scores it as one.
            if (PreciseTiming() && !inst.LegitDecided && (IsNote(inst) || IsSlider(inst))) {
                inst.LegitDecided = true;
                const int slot = config.ForceGreats
                    ? 1
                    : RollJudgement(mixPerfect, mixGreat, mixOkay, mixMiss);
                inst.JudgeSlot = slot;
                inst.WillMiss = slot == 3;
                inst.LegitGreat = slot == 1;
                inst.LegitOffsetMs = RandomJudgementOffsetMs(slot);
                inst.LegitOffsetIsLate = inst.LegitOffsetMs < 0.0f;
                if (inst.LegitGreat)
                    legitGreatCount++;

                // Held notes are judged a second time when the key comes up, on
                // the doubled tail window. Give that release its own target so it
                // lands in the Great band too, instead of brushing the tail plane.
                if (config.ForceGreats && IsSlider(inst))
                    inst.TailOffsetMs = RandomForceGreatTailOffsetMs();
            }

            // A note that crosses its lane plane with the lane locked out (or
            // already handled) is a miss we can count.
            if (!IsSlider(inst) && IsNote(inst) && lane.Lane != -1 && CrossedPlane(inst, lane.Position.x)) {
                noteCount++;
                if (inst.WasPressed || releaseAt[lane.Lane])
                    skippedCount++;
            }

            // Signed offset at the moment of the press, before the key goes
            // down: positive = early, negative = late. Used only for the
            // judgement split; untimed presses are not counted in it.
            const bool timed = std::fabs(inst.Vx) >= InternalConfig::legitMinTrustedSpeed;
            const float pressOffsetMs = timed ? TimeToPlane(inst, lane, IsSlider(inst), now) : 0.0f;

            if (CanHit(inst, lane, now)) {
                RbxInput::Press(keys[lane.Lane]);
                pressCount++;

                if (timed && std::fabs(pressOffsetMs) <= InternalConfig::legitMaxPlausibleMs) {
                    if (pressOffsetMs <= InternalConfig::perfectEarlyMs &&
                        pressOffsetMs >= -InternalConfig::perfectLateMs)
                        perfectCount++;
                    else if ((pressOffsetMs > InternalConfig::perfectEarlyMs &&
                              pressOffsetMs <= InternalConfig::greatEarlyMs) ||
                             (pressOffsetMs < -InternalConfig::perfectLateMs &&
                              pressOffsetMs >= -InternalConfig::greatLateMs))
                        greatCount++;
                    else
                        okayCount++;
                }
                if (PreciseTiming()) {
                    if (config.ForceGreats)
                        forceGreatCount++;
                    if (inst.LegitOffsetIsLate)
                        latePressCount++;
                    else
                        earlyPressCount++;
                }
                inst.WasPressed = true;
                if (IsSlider(inst)) {
                    heldLanes[lane.Lane] = true;
                }
                else {
                    releaseAt[lane.Lane] = now + (unsigned long long)(PreciseTiming() ? LegitReleaseDelay() : RandomDelay());
                }
            }
            else if (CanRelease(inst, lane, now)) {
                if (config.ForceGreats)
                    tailReleaseCount++;
                heldLanes[lane.Lane] = false;
                RbxInput::Release(keys[lane.Lane]);
                releaseAt[lane.Lane] = now + InternalConfig::sliderReleaseMs;
            }

            // A note left behind the plane unpressed is a miss. The latch keeps
            // it to one count while the pooled instance is still on screen.
            if (!inst.MissCounted && !inst.WasPressed && !IsSlider(inst) && IsNote(inst) && lane.Lane != -1 &&
                timed && pressOffsetMs < -InternalConfig::pressStaleLateMs) {
                inst.MissCounted = true;
                missCount++;
            }
        }

    }

    SendEvent("Detached");
}

extern "C" {
    __declspec(dllexport) int Inject() {
        if (hPipe == INVALID_HANDLE_VALUE) {
            // Built from char codes: no string-escaping layer can corrupt this path.
            static const wchar_t pipePath[] = {
                (wchar_t)0x5C, (wchar_t)0x5C, L'.', (wchar_t)0x5C, L'p', L'i', L'p', L'e', (wchar_t)0x5C,
                L'R', L'o', L'B', L'e', L'a', L't', L's', L'P', L'i', L'p', L'e', 0
            };
            hPipe = CreateFileW(pipePath, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
            SendEvent("Initialized");
        }

        timeBeginPeriod(1);

        if (!OpenRoblox())
            return 1; // NO RBLX (or not elevated: Roblox strips PROCESS_VM_READ)

        // After the handle exists: the table has to match the client that was
        // opened, and that is only known now.
        PrepareOffsets();

        // theo's slot can hold a DataModel that died with the previous place, in
        // which case the chain stops at Workspace. ResolveDataModel repairs the
        // slot once instead of failing the attach.
        uintptr_t dataModelAddr = 0, workspaceAddr = 0;
        if (!ResolveDataModel(dataModelAddr, workspaceAddr))
            return 2; // NO WS

        Instance game(dataModelAddr);
        if (game.GetClass() != "DataModel")
            return 3; // NO DM (offsets stale)

        RoBeats::game = game;
        RoBeats::workspace = Workspace(workspaceAddr);
        RoBeats::guiService = GuiService(game.FindFirstChildOfClass("GuiService"));
        cachedDataModel = dataModelAddr;

        running = true;
        pacer.SetHz(config.TargetHz);
        Reset();
        MainLoop();

        return 0;
    }

    // Diagnostic: loop iterations since attach (used to measure polling rate)
    __declspec(dllexport) unsigned long long GetIterations() {
        return iterationCount;
    }

    // Diagnostic: the pacer period actually in force
    __declspec(dllexport) int GetPeriodMs() {
        return pacer.PeriodMs();
    }

    // Diagnostics: note planes crossed, keypresses sent, crossings we could not
    // act on (locked out by the 10-16 ms release timer, or already pressed).
    __declspec(dllexport) unsigned long long GetNotesSeen() {
        return noteCount;
    }

    __declspec(dllexport) unsigned long long GetPresses() {
        return pressCount;
    }

    __declspec(dllexport) unsigned long long GetSkipped() {
        return skippedCount;
    }

    // Diagnostics: notes legit mode aimed at a "Great" judgement.
    __declspec(dllexport) unsigned long long GetLegitGreats() {
        return legitGreatCount;
    }

    // Diagnostics: presses fired while Force Greats was on. Every one of these
    // is aimed inside the Great window.
    __declspec(dllexport) unsigned long long GetForceGreats() {
        return forceGreatCount;
    }

    // Diagnostics: held-note releases timed into the Great tail band.
    __declspec(dllexport) unsigned long long GetTailReleases() {
        return tailReleaseCount;
    }

    // Diagnostics: presses fired before vs after the lane plane. Both must be
    // nonzero in legit mode - that is what makes the timing look human.
    __declspec(dllexport) unsigned long long GetEarlyPresses() {
        return earlyPressCount;
    }

    __declspec(dllexport) unsigned long long GetLatePresses() {
        return latePressCount;
    }

    // Judgement split for the current run, classified with RoBeats' own windows.
    // Perfect/Great/Okay count presses wherever the note actually was when the key
    // went down; Miss counts note heads that crossed their plane unpressed.
    __declspec(dllexport) unsigned long long GetPerfectCount() {
        return perfectCount;
    }

    __declspec(dllexport) unsigned long long GetGreatCount() {
        return greatCount;
    }

    __declspec(dllexport) unsigned long long GetOkayCount() {
        return okayCount;
    }

    __declspec(dllexport) unsigned long long GetMissCount() {
        return missCount;
    }

    // One weight back, so the window (and the tests) can prove the mix arrived.
    // 0 perfect, 1 great, 2 okay, 3 miss; anything else returns 0.
    __declspec(dllexport) int GetJudgementWeight(int slot) {
        switch (slot) {
        case 0: return mixPerfect;
        case 1: return mixGreat;
        case 2: return mixOkay;
        case 3: return mixMiss;
        default: return 0;
        }
    }

    // Weights for the judgement mix, set from the window's four sliders. Only
    // their ratio matters; each is clamped to 0..100.
    __declspec(dllexport) void SetJudgementMix(int perfect, int great, int okay, int miss) {
        auto clamp = [](int value) { return value < 0 ? 0 : (value > 100 ? 100 : value); };
        mixPerfect = clamp(perfect);
        mixGreat = clamp(great);
        mixOkay = clamp(okay);
        mixMiss = clamp(miss);
    }

    // Diagnostics: adornments currently tracked, and how many the pool handed us
    // after attach (a nonzero, growing value here means the preallocated 300 was
    // not enough and the old build would have missed every one of them).
    __declspec(dllexport) unsigned long long GetWatched() {
        return watchedCount;
    }

    __declspec(dllexport) unsigned long long GetPoolAdds() {
        return poolAdds;
    }

    // Diagnostics: children seen in the pool containers on the last poll (all
    // adornments, cylinders and spheres alike). Compare with an external dump of
    // the folder to prove the poll is reading the real container.
    __declspec(dllexport) unsigned long long GetPoolSize() {
        unsigned long long total = 0;
        for (const AdornPool& pool : pools)
            total += pool.Seen;
        return total;
    }

    __declspec(dllexport) void Detach() {
        running = false;
    }

    // True while the autoplayer loop is live. The UI polls this instead of
    // relying only on the pipe: a pipe that fails to open (wrong direction,
    // another server instance) used to leave the button stuck on "Attaching"
    // even though the loop was already playing.
    __declspec(dllexport) bool IsAttached() {
        return running;
    }

    // Offsets state for the UI: one line summary, then the failure text if the
    // download did not work (empty when the table is current).
    __declspec(dllexport) const char* GetOffsetsSummary() {
        static std::string text;
        text = Offsets::Summary();
        return text.c_str();
    }

    __declspec(dllexport) const char* GetOffsetsDetail() {
        static std::string text;
        text = Offsets::LastSync().detail;
        return text.c_str();
    }

    __declspec(dllexport) int GetOffsetsApplied() {
        return Offsets::LastSync().applied;
    }

    __declspec(dllexport) int GetOffsetsPublished() {
        return Offsets::LastSync().published;
    }

    // 0 = nothing fetched yet, 1 = a table is in use (downloaded or cached),
    // 2 = no table at all, so the loop runs on the pinned defaults. The UI gates
    // attach on this instead of guessing from the summary text.
    __declspec(dllexport) int GetOffsetsState() {
        const Offsets::SyncResult& status = Offsets::LastSync();
        if (status.version.empty() && status.source.empty())
            return 0;
        if (status.source == "download" || status.source == "cache")
            return 1;
        return 2;
    }

    // Forces a re-check against the service. Returns how many fields were
    // written, or -1 while the loop is attached: the offsets are read by the
    // loop thread, so swapping them under it is not something to do on demand.
    __declspec(dllexport) int RefreshOffsets() {
        if (running)
            return -1;

        PrepareOffsets();
        Offsets::SyncResult result = Offsets::Sync(true);
        SendEvent("Offsets " + Offsets::Summary() + (result.detail.empty() ? "" : " (" + result.detail + ")"));
        ApplyIniOverrides(); // a refresh must not undo a local override
        return result.applied;
    }

    __declspec(dllexport) void SetOptions(ExternalConfig config) {
        RoBeats::config = config;
        pacer.SetHz(config.TargetHz);
        for (int i = 0; i < 4; i++) {
            keys[i] = string(config.Keys[i]);
        }
    }
}
