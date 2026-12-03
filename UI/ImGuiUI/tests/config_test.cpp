// Checks the ImGui UI's config layer against the DLL's own contract and
// against the JSON the old WPF UI wrote.
#define NOMINMAX
#include <windows.h>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

#include "AppState.h"
#include "RoBeats.h" // the DLL's ExternalConfig, for the layout comparison

static int g_failures = 0;
static int g_checks = 0;

static void Check(bool condition, const char* what) {
    g_checks++;
    if (!condition) {
        std::printf("FAIL %s\n", what);
        g_failures++;
    }
}

// The UI hands this struct straight to SetOptions, so it must be byte-for-byte
// what RoBeats.dll expects.
static_assert(sizeof(UiConfig) == sizeof(ExternalConfig), "UiConfig size must match ExternalConfig");
static_assert(offsetof(UiConfig, ManualKeys) == offsetof(ExternalConfig, ManualKeys), "ManualKeys offset");
static_assert(offsetof(UiConfig, Keys) == offsetof(ExternalConfig, Keys), "Keys offset");
static_assert(offsetof(UiConfig, TargetHz) == offsetof(ExternalConfig, TargetHz), "TargetHz offset");
static_assert(offsetof(UiConfig, LegitMode) == offsetof(ExternalConfig, LegitMode), "LegitMode offset");
static_assert(offsetof(UiConfig, Greats) == offsetof(ExternalConfig, Greats), "Greats offset");
static_assert(offsetof(UiConfig, ForceGreats) == offsetof(ExternalConfig, ForceGreats), "ForceGreats offset");

static void TestKeyNames() {
    Check(KeyToEnum(";") == "Semicolon", "';' maps to Semicolon");
    Check(KeyToEnum(",") == "Comma", "',' maps to Comma");
    Check(KeyToEnum("\\") == "BackSlash", "'\\\\' maps to BackSlash");
    Check(KeyToEnum("`") == "Backquote", "'`' maps to Backquote");
    Check(KeyToEnum("a") == "A", "letter upper-cased");
    Check(KeyToEnum("  s  ") == "S", "whitespace trimmed");
    Check(KeyToEnum("Space") == "Space", "KeyCode name preserved");
    Check(KeyToEnum("") == "", "empty stays empty");
    Check(KeyToEnum("   ") == "", "blank stays empty");

    Check(KeyToDisplay("Semicolon") == ";", "Semicolon displays as ';'");
    Check(KeyToDisplay("A") == "A", "A displays as A");
    Check(KeyToDisplay("Space") == "Space", "unknown name passes through");

    // The round trip the key boxes rely on.
    const char* specials[] = { ",", "-", ".", "0", "5", ";", "=", "[", "\\", "/", "`" };
    for (const char* special : specials) {
        std::string label = std::string("round trip ") + special;
        Check(KeyToDisplay(KeyToEnum(special)) == special, label.c_str());
    }
}

static void TestRoundTrip() {
    AppState state;
    state.ManualKeys = false;
    state.Keys = { "Z", "X", "Semicolon", "Space" };
    state.TargetHz = 240;
    state.LegitMode = true;
    state.Greats = 37;
    state.ForceGreats = true;
    state.ExactTiming = true;

    const std::string text = SerializeConfig(state);
    AppState loaded;
    Check(DeserializeConfig(text, loaded), "serialized config parses");
    Check(loaded.ManualKeys == false, "ManualKeys round trip");
    Check(loaded.Keys[0] == "Z" && loaded.Keys[1] == "X" && loaded.Keys[2] == "Semicolon" &&
          loaded.Keys[3] == "Space", "Keys round trip");
    Check(loaded.TargetHz == 240, "TargetHz round trip");
    Check(loaded.LegitMode == true, "LegitMode round trip");
    Check(loaded.Greats == 37, "Greats round trip");
    Check(loaded.ForceGreats == true, "ForceGreats round trip");
    Check(loaded.ExactTiming == true, "ExactTiming round trip");

    state.MixPerfect = 40;
    state.MixGreat = 35;
    state.MixOkay = 20;
    state.MixMiss = 5;
    const std::string withMix = SerializeConfig(state);
    AppState mixLoaded;
    Check(DeserializeConfig(withMix, mixLoaded), "config with a judgement mix parses");
    Check(mixLoaded.MixPerfect == 40 && mixLoaded.MixGreat == 35 && mixLoaded.MixOkay == 20 &&
          mixLoaded.MixMiss == 5, "judgement mix round trip");

    AppState clamped;
    Check(DeserializeConfig("{\"MixPerfect\":-4,\"MixGreat\":900}", clamped), "out-of-range mix parses");
    Check(clamped.MixPerfect == 0 && clamped.MixGreat == 100, "mix weights clamped to 0..100");

    // A file written before the sliders existed keeps the defaults.
    AppState legacyMix;
    Check(DeserializeConfig("{\"TargetHz\":700}", legacyMix), "config without a mix parses");
    Check(legacyMix.MixPerfect == 100 && legacyMix.MixGreat == 0 && legacyMix.MixOkay == 0 &&
          legacyMix.MixMiss == 0, "missing mix keeps the all-perfect default");
}

// The mix sliders are only as good as this mapping: which judgement a note gets
// for a given weight table and roll.
static void TestJudgementMix() {
    Check(RoBeats::PickJudgement(100, 0, 0, 0, 0.0f) == 0, "all perfect: roll 0");
    Check(RoBeats::PickJudgement(100, 0, 0, 0, 0.999f) == 0, "all perfect: roll near 1");
    Check(RoBeats::PickJudgement(0, 100, 0, 0, 0.0f) == 1, "all greats: roll 0");
    Check(RoBeats::PickJudgement(0, 0, 100, 0, 0.5f) == 2, "all okays");
    Check(RoBeats::PickJudgement(0, 0, 0, 100, 0.5f) == 3, "all misses");

    Check(RoBeats::PickJudgement(50, 50, 0, 0, 0.0f) == 0, "50/50: first half is perfect");
    Check(RoBeats::PickJudgement(50, 50, 0, 0, 0.49f) == 0, "50/50: 49% is perfect");
    Check(RoBeats::PickJudgement(50, 50, 0, 0, 0.50f) == 1, "50/50: 50% flips to great");
    Check(RoBeats::PickJudgement(50, 50, 0, 0, 0.99f) == 1, "50/50: 99% is great");

    Check(RoBeats::PickJudgement(25, 25, 25, 25, 0.0f) == 0, "quarters: perfect");
    Check(RoBeats::PickJudgement(25, 25, 25, 25, 0.30f) == 1, "quarters: great");
    Check(RoBeats::PickJudgement(25, 25, 25, 25, 0.60f) == 2, "quarters: okay");
    Check(RoBeats::PickJudgement(25, 25, 25, 25, 0.90f) == 3, "quarters: miss");

    // Weights are relative, not percentages.
    Check(RoBeats::PickJudgement(4, 4, 2, 0, 0.5f) == 1, "4/4/2 behaves like 40/40/20");
    Check(RoBeats::PickJudgement(0, 0, 0, 0, 0.5f) == 0, "no weights falls back to perfect");
    Check(RoBeats::PickJudgement(-5, 100, 0, 0, 0.9f) == 1, "negative weight counts as zero");
}

static void TestLegacyConfig() {
    // Exactly what the WPF build wrote before LegitMode/ForceGreats existed.
    const std::string legacy = "{\"ManualKeys\":true,\"Keys\":[\"A\",\"S\",\"L\",\"Semicolon\"],\"TargetHz\":700}";
    AppState state;
    state.Greats = 42; // must survive a file that has no Greats field
    state.ForceGreats = true;
    Check(DeserializeConfig(legacy, state), "legacy config parses");
    Check(state.ManualKeys == true, "legacy ManualKeys");
    Check(state.Keys[3] == "Semicolon", "legacy Keys");
    Check(state.TargetHz == 700, "legacy TargetHz");
    Check(state.LegitMode == false, "legacy LegitMode default");
    Check(state.Greats == 42, "missing Greats keeps current value");
    Check(state.ForceGreats == true, "missing ForceGreats keeps current value");

    AppState empty;
    Check(!DeserializeConfig("", empty), "empty text rejected");
    Check(!DeserializeConfig("   ", empty), "blank text rejected");

    AppState partial;
    Check(DeserializeConfig("{\"Greats\":999,\"TargetHz\":1}", partial), "partial config parses");
    Check(partial.Greats == 50, "Greats clamped to 50");
    Check(partial.TargetHz == 30, "TargetHz clamped to 30");
}

static void TestMarshalling() {
    AppState state;
    state.Keys = { "A", "Semicolon", "BackSlash", "Space" };
    state.TargetHz = 480;
    state.LegitMode = true;
    state.Greats = 20;
    state.ForceGreats = true;
    state.ExactTiming = true;

    std::array<std::array<char, 24>, 4> storage{};
    UiConfig wire{};
    BuildExternalConfig(state, storage, wire);

    Check(wire.TargetHz == 480 && wire.LegitMode && wire.Greats == 20 && wire.ForceGreats,
          "scalar fields marshalled");
    Check(wire.ExactTiming, "ExactTiming marshalled");
    for (int i = 0; i < 4; i++) {
        Check(wire.Keys[i] == storage[i].data(), "key pointer aliases its own storage");
        Check(std::strcmp(wire.Keys[i], state.Keys[i].c_str()) == 0, "key text marshalled");
    }

    // Overflow must truncate instead of writing past the storage.
    AppState longName;
    longName.Keys = { "Supercalifragilisticexpialidocious", "B", "C", "D" };
    BuildExternalConfig(longName, storage, wire);
    Check(std::strlen(wire.Keys[0]) < storage[0].size(), "long key name truncated");
    Check(wire.Keys[0][storage[0].size() - 1] == '\0', "truncated key still terminated");
}

// The real proof that the struct crosses the DLL boundary intact: push a config
// through the shipped RoBeats.dll and read back the pacer period it derived.
static void TestDllAbi(const char* dllPath) {
    HMODULE module = LoadLibraryA(dllPath);
    if (!module) {
        std::printf("SKIP dll test: %s not found\n", dllPath);
        return;
    }

    auto setOptions = reinterpret_cast<void (*)(UiConfig)>(GetProcAddress(module, "SetOptions"));
    auto period = reinterpret_cast<int (*)()>(GetProcAddress(module, "GetPeriodMs"));
    auto setMix = reinterpret_cast<void (*)(int, int, int, int)>(GetProcAddress(module, "SetJudgementMix"));
    auto weight = reinterpret_cast<int (*)(int)>(GetProcAddress(module, "GetJudgementWeight"));
    Check(setOptions != nullptr, "RoBeats.dll exports SetOptions");
    Check(period != nullptr, "RoBeats.dll exports GetPeriodMs");
    Check(setMix != nullptr, "RoBeats.dll exports SetJudgementMix");
    Check(weight != nullptr, "RoBeats.dll exports GetJudgementWeight");

    if (setMix && weight) {
        setMix(40, 35, 20, 5);
        Check(weight(0) == 40 && weight(1) == 35 && weight(2) == 20 && weight(3) == 5,
              "judgement mix reaches the DLL");
        setMix(-5, 250, 0, 7);
        Check(weight(0) == 0 && weight(1) == 100 && weight(2) == 0 && weight(3) == 7,
              "judgement mix clamped by the DLL");
        setMix(100, 0, 0, 0); // back to the default for anything after this
    }

    if (setOptions && period) {
        AppState state;
        std::array<std::array<char, 24>, 4> storage{};
        UiConfig wire{};

        state.TargetHz = 250;
        state.Keys = { "A", "Semicolon", "Space", "LeftBracket" };
        state.ForceGreats = true;
        BuildExternalConfig(state, storage, wire);
        setOptions(wire);
        Check(period() == 4, "250 Hz reaches the DLL as a 4 ms pacer period");

        state.TargetHz = 60;
        BuildExternalConfig(state, storage, wire);
        setOptions(wire);
        Check(period() == 17, "60 Hz reaches the DLL as a 17 ms pacer period");
    }

    FreeLibrary(module);
}

int main(int argc, char** argv) {
    TestKeyNames();
    TestRoundTrip();
    TestJudgementMix();
    TestLegacyConfig();
    TestMarshalling();
    TestDllAbi(argc > 1 ? argv[1] : "..\\..\\..\\..\\RoBeats\\RoBeats\\x64\\Release\\RoBeats.dll");

    // Deterministic hold harness: drives the real CanHit / CanRelease against
    // the shipped lane table and the client's held-note geometry.
    extern int RunHoldTests();
    g_failures += RunHoldTests();

    std::printf("%s: %d checks, %d failure(s), UiConfig %zu bytes\n",
                g_failures ? "FAIL" : "PASS", g_checks, g_failures, sizeof(UiConfig));
    return g_failures ? 1 : 0;
}
