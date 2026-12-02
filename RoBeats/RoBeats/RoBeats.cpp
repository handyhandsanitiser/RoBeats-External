#define NOMINMAX
#include "RoBeats.h"
#include "RbxInput.h"
#include <limits>
#include <algorithm>
#include <random>
using namespace RoBeats;

Instance RoBeats::game;
Workspace RoBeats::workspace;
GuiService RoBeats::guiService;
Bound<float> InternalConfig::distanceBound{ 0.3, 0.7 };
Bound<int> InternalConfig::delayBound{ 10, 16 }; // milliseconds

vector<vector<Vector3>> InternalConfig::lanePositions {
    {
        Vector3 { -309.00, 387.70, -181.09 },
        Vector3 { -306.87, 387.70, -178.56 },
        Vector3 { -304.53, 387.70, -176.21 },
        Vector3 { -301.99, 387.70, -174.08 }
    },
    {
        Vector3 { -301.99, 387.70, -235.64 },
        Vector3 { -304.53, 387.70, -233.51 },
        Vector3 { -306.87, 387.70, -231.16 },
        Vector3 { -309.00, 387.70, -228.60 }
    },
    {
        Vector3 { -247.44, 387.70, -228.63 },
        Vector3 { -249.57, 387.70, -231.16 },
        Vector3 { -251.92, 387.70, -233.51 },
        Vector3 { -254.46, 387.70, -235.64 }
    },
    {
        Vector3 { -254.46, 387.70, -174.08 },
        Vector3 { -251.92, 387.70, -176.21 },
        Vector3 { -249.57, 387.70, -178.56 },
        Vector3 { -247.44, 387.70, -181.09 }
    }
};

std::random_device randDevice;
std::mt19937 rng(randDevice());
std::uniform_real_distribution<float> distGen(InternalConfig::distanceBound.lower, InternalConfig::distanceBound.upper);
std::uniform_int_distribution delayGen(InternalConfig::delayBound.lower, InternalConfig::delayBound.upper);

// Legit mode distributions: when to fire relative to the plane, and whether
// this note is meant to be judged Perfect or Great.
std::uniform_real_distribution<float> unitGen(0.0f, 1.0f);
// Timing scatter for normal presses: bell shaped around a slightly late centre,
// clamped so every Perfect press stays inside the game's Perfect window.
std::normal_distribution<float> offsetGen(InternalConfig::legitPerfectCentreMs,
                                          InternalConfig::legitPerfectSigmaMs);
std::uniform_int_distribution<int> tapJitterGen(0, 7);

namespace RoBeats {
    ExternalConfig config;
    array<string, 4> keys { "", "", "", "" };
    array<unsigned long long, 4> releaseAt { 0, 0, 0, 0 };
    array<bool, 4> heldLanes { 0, 0, 0, 0 };
    int lanePositionsIndex = 0;

    bool GrabKeys() {
        bool found = false;

        for (const Instance& inst : workspace.GetDescendants()) {
            if (inst.GetName() != "ControlPopup")
                continue;

            Lane popupLane = GetNearestLane(BasePart(inst.GetAddress()).GetPosition());
            if (popupLane.Lane == -1)
                continue;

            // ControlPopup.SurfaceGui.Frame.Letter.Text, guarded against partial trees
            Instance surface = inst.FindFirstChildOfClass("SurfaceGui");
            if (surface.GetAddress() == 0)
                continue;

            Instance frame = surface.FindFirstChildOfClass("Frame");
            if (frame.GetAddress() == 0)
                continue;

            Instance letter = frame.FindFirstChild("Letter");
            if (letter.GetAddress() == 0)
                continue;

            string text = TextLabel(letter.GetAddress()).GetText();
            if (text.empty())
                continue;

            keys[popupLane.Lane] = text;
            found = true;
        }

        return found;
    }

    void Reset() {
        for (int i = 0; i < 4; i++) {
            if (releaseAt[i] || heldLanes[i]) {
                releaseAt[i] = 0;
                heldLanes[i] = false;
                RbxInput::Release(keys[i]);
            }
        }
    }

    void UpdateLanePositions() {
        Vector3 camPos = workspace.CurrentCamera.GetPosition();
        float nearestDistance = InternalConfig::laneDistanceThreshold;
        int nearestGroup = -1;

        for (int i = 0; i < (int)InternalConfig::lanePositions.size(); i++) {
            float distance = (InternalConfig::lanePositions[i][0] - camPos).magnitude;

            if (distance < nearestDistance) {
                nearestDistance = distance;
                nearestGroup = i;
            }
        }

        // Never fall through to lanePositions[-1]: keep the previous stage if the
        // camera is not near any known lane group yet.
        if (nearestGroup != -1)
            lanePositionsIndex = nearestGroup;
    }

    Lane GetNearestLane(Vector3 position) {
        float nearestDistance = InternalConfig::laneDistanceThreshold;
        int nearestLane = -1;

        if (lanePositionsIndex < 0 || lanePositionsIndex >= (int)InternalConfig::lanePositions.size())
            return Lane{ Vector3 { 0, 0, 0 }, -1 };

        for (int i = 0; i < 4; i++) {
            float distance = (InternalConfig::lanePositions[lanePositionsIndex][i] - position).magnitude;

            if (distance < nearestDistance) {
                nearestLane = i;
                nearestDistance = distance;
            }
        }

        return Lane{ nearestLane != -1 ? InternalConfig::lanePositions[lanePositionsIndex][nearestLane] : Vector3 { 0, 0, 0 }, nearestLane};
    }

    float RandomDistance() {
        return distGen(rng);
    }

    int RandomDelay() {
        return delayGen(rng);
    }

    // Weighted judgement pick for the mix sliders. Weights are relative, so any
    // four numbers work; a total of zero means "all perfect" instead of a
    // division by nothing.
    int RollJudgement(int perfect, int great, int okay, int miss) {
        return PickJudgement(perfect, great, okay, miss, unitGen(rng));
    }

    // Offset that puts a note into `slot`, signed milliseconds (positive early).
    // Each band keeps a margin from the window edges, because a press that lands
    // on the boundary reads as the next judgement down.
    float RandomJudgementOffsetMs(int slot) {
        if (slot == 2)
            return InternalConfig::okayEarlyMinMs
                 + unitGen(rng) * (InternalConfig::okayEarlyMaxMs - InternalConfig::okayEarlyMinMs);

        if (slot == 3)
            return 0.0f; // never pressed

        return RandomLegitOffsetMs(slot == 1);
    }

    // Share of notes that should be pressed early enough to read as "Great".
    // Nothing is ever skipped: a legit run still hits every note.
    bool LegitRollGreat() {
        // Force Greats: no roll at all, every note is a Great.
        if (config.ForceGreats)
            return true;

        if (!config.LegitMode)
            return false;

        int greats = config.Greats;
        if (greats < 0)
            greats = 0;
        if (greats > 100)
            greats = 100;

        return unitGen(rng) < greats / 100.0f;
    }

    // Signed offset in milliseconds: + means press early, - means press late.
    //
    // Every value here is chosen to stay inside the game's windows:
    //   Perfect -20..+40 ms  -> perfect presses stay within -10..+28
    //   Great   -95..-20 and +40..+190 -> greats land 28-70 early or 55-150 late
    // so a press can read as Perfect or Great, but never Okay or Miss.
    float RandomLegitOffsetMs(bool great) {
        if (!great)
            return ClampFloat(offsetGen(rng),
                              InternalConfig::legitPerfectMinMs,
                              InternalConfig::legitPerfectMaxMs);

        // Great only: always EARLY. A late press runs toward the Okay edge and
        // into whatever note comes next in the lane, so this mode never goes
        // past the plane. Legit mode keeps its early/late human scatter.
        if (config.ForceGreats)
            return InternalConfig::forceGreatEarlyMinMs
                 + unitGen(rng) * (InternalConfig::forceGreatEarlyMaxMs - InternalConfig::forceGreatEarlyMinMs);

        float earlyMin = InternalConfig::legitGreatEarlyMinMs;
        float earlyMax = InternalConfig::legitGreatEarlyMaxMs;
        float lateMin = InternalConfig::legitGreatLateMinMs;
        float lateMax = InternalConfig::legitGreatLateMaxMs;

        bool late = unitGen(rng) < 0.5f;
        if (late) {
            float magnitude = lateMin + unitGen(rng) * (lateMax - lateMin);
            return -magnitude;
        }

        return earlyMin + unitGen(rng) * (earlyMax - earlyMin);
    }

    // Tail offset for a held note, in milliseconds relative to the tail plane.
    // Positive = release early, negative = late. Great only always releases
    // EARLY, inside the doubled Great band -190..-40 ms, so the release can
    // never run into HeldReleaseEarly (a miss) or the Okay edge.
    float RandomForceGreatTailOffsetMs() {
        return InternalConfig::forceGreatTailEarlyMinMs
             + unitGen(rng) * (InternalConfig::forceGreatTailEarlyMaxMs - InternalConfig::forceGreatTailEarlyMinMs);
    }

    // Short tap hold. The long 10-25 ms hold used to lock a lane shut long enough
    // to swallow the next note in dense patterns, which scored as a miss.
    int LegitReleaseDelay() {
        return 8 + tapJitterGen(rng);
    }
}
