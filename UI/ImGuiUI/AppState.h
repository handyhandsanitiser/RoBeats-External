#pragma once
#include <array>
#include <string>

// Layout contract with RoBeats.dll's ExternalConfig (RoBeats.h). Every field
// offset and the total size are pinned by static_assert in the .cpp, so a
// mismatch is a compile error instead of silent garbage in the Greats slider.
struct UiConfig {
    bool ManualKeys;
    const char* Keys[4];
    int TargetHz;
    bool LegitMode;
    int Greats;
    bool ForceGreats;
    bool ExactTiming;
};

struct AppState {
    bool ManualKeys = true;
    std::array<std::string, 4> Keys { "A", "S", "L", "Semicolon" };
    int TargetHz = 700;
    bool LegitMode = false;
    int Greats = 10;
    bool ForceGreats = false;

    // No judgement rolls: every note is pressed on its plane and every held tail
    // is let go of where its tail edge reaches the plane. Overrides the mix.
    bool ExactTiming = false;

    // Judgement mix: relative weights, normalised by their sum. 100/0/0/0 is the
    // old "press on the plane" behaviour, 0/100/0/0 is the old Great-only mode.
    int MixPerfect = 100;
    int MixGreat = 0;
    int MixOkay = 0;
    int MixMiss = 0;
};

// Typed text -> Roblox KeyCode name (";" -> "Semicolon", "a" -> "A").
std::string KeyToEnum(const std::string& typed);

// Stored KeyCode name -> what the user typed ("Semicolon" -> ";").
std::string KeyToDisplay(const std::string& stored);

// Tolerant reader for the config format the WPF build wrote. Missing or
// malformed fields keep their defaults, so an old file still loads.
bool DeserializeConfig(const std::string& text, AppState& state);
std::string SerializeConfig(const AppState& state);

bool LoadConfig(const char* path, AppState& state);
void SaveConfig(const char* path, const AppState& state);

// Fills out.Keys with pointers into `storage`, which must outlive the
// SetOptions call. The DLL copies every name before it returns.
void BuildExternalConfig(const AppState& state,
                         std::array<std::array<char, 24>, 4>& storage,
                         UiConfig& out);
