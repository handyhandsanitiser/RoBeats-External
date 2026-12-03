// Long-hold harness.
//
// Models a held note exactly as the client renders it (decompiled
// HeldNoteAdornRender.update_visual, script dump 0998): ONE cylinder adornment
// for the body, CFrame at the midpoint between the head and the tail,
// Height = |head - tail|, LookVector built from head -> tail. Once the head is
// hit the client pins that head to the judge line (did_trigger_head() -> v32 =
// v13), so the body collapses toward the tail as it arrives.
//
// The real CanHit / CanRelease / ResolveLane code is then driven
// against that geometry at a configurable loop period, so every number below is
// comparable to the game's millisecond judgement windows.
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "RoBeats.h"

using namespace RoBeats;

namespace {

int holdChecks = 0;
int holdFailures = 0;

void Check(bool condition, const char* what) {
    holdChecks++;
    if (!condition) {
        std::printf("FAIL %s\n", what);
        holdFailures++;
    }
}

// The body adornment's y, as a live client reads it: one band under the tap band.
// It is empirical - a tap body is (environment centre + 0.25) and a held body
// (track end - 0.35), but the track end is not the environment centre, so the two
// cannot be related by arithmetic. What the band must do is keep the body clear
// of its own outlines, 0.15 and 0.30 below it.
constexpr double kBodyY = 387.85;

// The release judgement is Perfect -40..+80 ms around the tail plane (the held
// window is the tap window scaled by 2). Past it the template's AudioManager
// removes the note (NoteRemoveTimeMS = -200) and charges a miss. There is only
// one release path: the body's tail edge inside the 0.3..0.7 unit distance band,
// so a release always lands up to band / speed ms BEFORE that edge and never
// after it - 2..20 ms across the speeds below.
constexpr int kPerfectTailEarlyMs = -40, kPerfectTailLateMs = 80;

bool InTailWindow(int offset) {
    return offset >= kPerfectTailEarlyMs && offset <= kPerfectTailLateMs;
}

struct Stage {
    int lane = 0;
    Vector3 plane{ 0, 0, 0 };
    Vector3 travel{ 0, 0, 0 }; // unit velocity, toward the judge line
    float speed = 0.13f;       // units per millisecond
    float holdMs = 2000.0f;
};

// Notes travel across the line the four lanes sit on, so the travel direction is
// that line's perpendicular, taken from the shipped table. Orientation matters:
// the DLL's distance test reads a note as approaching when its x is above the
// plane's, which is why the lanePositionsIndex > 1 abs() branch exists, so
// groups 0 and 1 travel in -x.
Stage MakeStage(int lane, float speed, float holdMs) {
    const Vector3& p0 = InternalConfig::lanePositions[0][0];
    const Vector3& p1 = InternalConfig::lanePositions[0][1];
    const double dx = p1.x - p0.x;
    const double dz = p1.z - p0.z;
    const double length = std::sqrt(dx * dx + dz * dz);

    Stage stage;
    stage.lane = lane;
    stage.plane = InternalConfig::lanePositions[0][lane];
    stage.travel = Vector3(-dz / length, 0.0, dx / length);
    stage.speed = speed;
    stage.holdMs = holdMs;
    return stage;
}

// The body adornment at one tick, placed exactly as 0998 places it: midpoint of
// head and tail, Height = |head - tail|, LookVector from head to tail, head
// pinned to the judge line once the press has happened.
Adornment BodyAt(const Stage& stage, int tick, int headCrossingTick, bool pressed) {
    const float headTraveled = stage.speed * (float)(tick - headCrossingTick);
    const float tailDistance = headTraveled - stage.speed * stage.holdMs;
    const float headDistance = pressed ? 0.0f : headTraveled;

    const Vector3 headPoint = stage.plane + stage.travel * headDistance;
    const Vector3 tailPoint = stage.plane + stage.travel * tailDistance;
    Vector3 centre = stage.plane + stage.travel * ((headDistance + tailDistance) * 0.5f);
    centre.y = kBodyY;

    const Vector3 axis = tailPoint - headPoint;

    Adornment body;
    body.Position = centre;
    body.PreviousPosition = centre;
    body.LookVector = axis.magnitude > 1e-6
        ? Vector3(axis.x / axis.magnitude, 0.0, axis.z / axis.magnitude)
        : stage.travel * -1.0f;
    body.Height = std::fabs(tailDistance - headDistance);
    body.Transparency = 0.25f;
    body.Vx = (float)(stage.travel.x * stage.speed);
    body.WasPressed = pressed;
    return body;
}

struct Sim {
    bool pressed = false;
    int pressTick = -1;
    int releaseTick = -1;
    bool laneAtPress = false;
    double centreDistanceAtPress = 0.0;
};

// stepMs / phase model the loop's read period: the real one is TargetHz (700 Hz
// is 1.4 ms). A hold ends only where the client's tail edge reaches the plane,
// so the period is what decides how close to that instant the release lands.
Sim Run(const Stage& stage, bool fixedCode, bool exact, int stepMs = 1, int phase = 0) {
    config.ExactTiming = exact;
    config.ForceGreats = false;
    config.LegitMode = false;
    lanePositionsIndex = 0;

    for (int i = 0; i < 4; i++) {
        heldLanes[i] = false;
        releaseAt[i] = 0;
    }

    Sim sim;
    const int headCrossingTick = 100;
    const int lastTick = headCrossingTick + (int)stage.holdMs + 400;

    for (int tick = headCrossingTick - 200 + phase; tick <= lastTick; tick += stepMs) {
        Adornment body = BodyAt(stage, tick, headCrossingTick, sim.pressed);
        Lane lane = fixedCode ? ResolveLane(body) : GetNearestLane(body.Position);

        if (!sim.pressed) {
            if (CanHit(body, lane, (unsigned long long)tick)) {
                sim.pressed = true;
                sim.pressTick = tick;
                sim.laneAtPress = lane.Lane == stage.lane;
                sim.centreDistanceAtPress = (body.Position - stage.plane).magnitude;
                heldLanes[stage.lane] = true;
            }
            continue;
        }

        if (CanRelease(body, lane)) {
            sim.releaseTick = tick;
            heldLanes[stage.lane] = false;
            releaseAt[stage.lane] = 0;
            break;
        }
    }

    return sim;
}

int ReleaseOffset(const Sim& sim, const Stage& stage) {
    if (sim.releaseTick < 0)
        return -9999;
    return sim.releaseTick - (100 + (int)stage.holdMs);
}

// Defect 1: the only adornment a held note exposes is its body, whose centre is
// half the body length behind the judge line. For a 2 s hold at 130 units/s that
// is 130 units, five times the lane lookup's radius, so the old code never
// resolved the lane and never pressed.
void TestLongHoldIsNeverPressedByTheOldLookup() {
    const Stage stage = MakeStage(0, 0.13f, 2000.0f);

    Sim broken = Run(stage, false, true);
    Sim fixed = Run(stage, true, true);

    std::printf("2 s hold, 130 u/s: old pressed=%d | body centre at the crossing would be "
                "%.0f units from the judge line (lookup radius %d)\n",
                broken.pressed ? 1 : 0, stage.speed * stage.holdMs * 0.5,
                InternalConfig::laneDistanceThreshold);

    Check(!broken.pressed, "old lookup cannot press a 2 s hold");
    Check(fixed.pressed, "fixed code presses the 2 s hold");
    Check(fixed.laneAtPress, "fixed code resolves the held note's lane");
    Check(std::abs(fixed.pressTick - 100) <= 1, "fixed hold presses on the head crossing");

    const int releaseOffset = ReleaseOffset(fixed, stage);
    std::printf("2 s hold release: %+d ms from the tail plane (Perfect is -40..+80)\n", releaseOffset);
    Check(InTailWindow(releaseOffset), "fixed hold releases inside the Perfect tail window");
}

// Isolates the failure to the press. Sweeping the loop period and phase, the old
// release is a few ms late at every phase (the collapsing body's tail edge),
// well inside the +80 ms Perfect tail window - so releases were never the bug;
// the press is. The fixed press lands on the head crossing, and its release on
// the distance band that ends the hold.
void TestReleasesAtEveryLoopPhase() {
    const Stage stage = MakeStage(0, 0.04f, 1200.0f);
    int oldWorst = 0;
    int oldBest = 0;
    int runs = 0;

    for (int step = 1; step <= 3; step++) {
        for (int phase = 0; phase < step; phase++) {
            Sim broken = Run(stage, false, true, step, phase);
            Sim fixed = Run(stage, true, true, step, phase);
            const int brokenOffset = ReleaseOffset(broken, stage);
            const int fixedOffset = ReleaseOffset(fixed, stage);

            runs++;
            if (runs == 1 || brokenOffset < oldBest)
                oldBest = brokenOffset;
            oldWorst = std::max(oldWorst, brokenOffset);

            std::printf("loop %d ms, phase %d: old release %+d ms | fixed release %+d ms\n",
                        step, phase, brokenOffset, fixedOffset);

            Check(fixed.pressed, "fixed code presses at every loop phase");
            Check(InTailWindow(fixedOffset), "fixed release lands inside the tail window at every loop phase");
        }
    }

    std::printf("release path: old %+d..%+d ms over %d loop phases (tail window is -40..+80)\n",
                oldBest, oldWorst, runs);
    Check(oldBest >= -40 && oldWorst <= 80, "old releases were inside the tail window: the press was the defect");
}

void TestSpeedIndependence() {
    const float speeds[] = { 0.04f, 0.13f, 0.30f };
    for (float speed : speeds) {
        const Stage stage = MakeStage(2, speed, 2000.0f);
        Sim fixed = Run(stage, true, true);
        std::printf("speed %.2f u/ms: press=%+d ms release=%+d ms\n",
                    speed,
                    fixed.pressTick >= 0 ? fixed.pressTick - 100 : -9999,
                    ReleaseOffset(fixed, stage));
        Check(fixed.pressed, "long hold is pressed at every scroll speed");
        Check(InTailWindow(ReleaseOffset(fixed, stage)),
              "long hold releases inside the tail window at every scroll speed");
    }
}

void TestNonExactModeStillReleases() {
    // Not exact timing: the release comes from CanRelease's distance test on the
    // tail edge, a few ms before the plane. There is no other release path.
    const Stage stage = MakeStage(0, 0.13f, 1500.0f);
    Sim untimed = Run(stage, true, false);
    const int offset = ReleaseOffset(untimed, stage);
    std::printf("non-exact 1500 ms hold: press=%+d ms release=%+d ms\n",
                untimed.pressTick >= 0 ? untimed.pressTick - 100 : -9999, offset);
    Check(untimed.pressed, "non-exact mode presses the hold");
    Check(offset >= -40 && offset <= 20, "non-exact release lands inside the tail window");
}

void TestAxisAlignedLane() {
    Stage stage = MakeStage(1, 0.13f, 1500.0f);
    stage.travel = Vector3(-1.0, 0.0, 0.0);

    Sim fixed = Run(stage, true, true);
    const int releaseOffset = ReleaseOffset(fixed, stage);
    std::printf("axis-aligned lane: press %+d ms, release %+d ms\n",
                fixed.pressTick - 100, releaseOffset);
    Check(fixed.pressed && std::abs(fixed.pressTick - 100) <= 1, "axis-aligned lane: press stays exact");
    Check(InTailWindow(releaseOffset), "axis-aligned lane: release inside the tail window");
}

void TestTapInsideAHoldDoesNotArmAKeyup() {
    Check(TapReleaseDeadline(true, 1000, 12) == 0, "tap inside a held lane arms no keyup");
    Check(TapReleaseDeadline(false, 1000, 12) == 1012, "tap in a free lane still arms its keyup");
    Check(TapReleaseDeadline(false, 0, 0) == 0, "zero-length tap hold is inert");
}

void TestLaneRadiusBoundary() {
    // Body length 48 units: the centre trails 24, inside the 25-unit radius, so
    // the old lookup resolved this one. Past 50 units it did not.
    const Stage inside = MakeStage(0, 0.13f, 48.0f / 0.13f);
    Check(Run(inside, false, true).pressed, "48-unit body: the old centre lookup still presses");

    const Stage outside = MakeStage(0, 0.13f, 60.0f / 0.13f);
    Sim broken = Run(outside, false, true);
    Sim fixed = Run(outside, true, true);
    const int lateMs = broken.pressed ? broken.pressTick - 100 : -1;
    std::printf("60-unit body: old press=%+d ms, fixed press=%+d ms\n",
                broken.pressed ? lateMs : -9999, fixed.pressTick - 100);
    Check(broken.pressed && lateMs > 20, "60-unit body: the old press only fires tens of ms late");
    Check(std::abs(fixed.pressTick - 100) <= 1, "60-unit body: the fixed lookup presses on time");
}

// A one-frame camera blip is not the end of the stage: resetting on it lifts the
// key of a live hold, which the game scores as HeldReleaseEarly.
void TestCameraBlipIsNotTheEndOfTheStage() {
    unsigned long long since = 0;
    Check(!StageEnded(true, 1000, since), "a scriptable camera keeps the stage alive");
    Check(!StageEnded(false, 1000, since) && since == 1000, "the blip starts its clock");
    Check(!StageEnded(false, 1300, since), "300 ms without a camera script is still a blip");
    Check(StageEnded(false, 1400, since), "400 ms without a camera script ends the stage");
    Check(!StageEnded(true, 1450, since) && since == 0, "the camera coming back clears the clock");
    Check(!StageEnded(false, 1500, since) && since == 1500, "and a later blip restarts it");
}

// SendInput routes to the foreground window, so a keyup issued while the game's
// window is in the background is lost: the game's input manager keeps that key
// down, and a later keydown on it produces no fresh InputBegan. This models the
// key state on both sides of the boundary.
struct ClientKeys {
    bool down[4] = { false, false, false, false };
    bool focused = true;
    unsigned staleKeys = 0;

    void Release(int lane) {
        if (focused)
            down[lane] = false;
        staleKeys = DeferRelease(staleKeys, focused, lane);
    }

    void Replay() {
        for (int lane = 0; lane < 4; lane++) {
            if (!(staleKeys & (1u << lane)) || !focused)
                continue;
            down[lane] = false;
            staleKeys &= ~(1u << lane);
        }
    }

    // A press only reaches the game as InputBegan on an up -> down transition.
    bool Press(int lane) {
        if (!focused)
            return false;
        const bool began = !down[lane];
        down[lane] = true;
        return began;
    }
};

void TestUnfocusedReleaseIsReplayedOnRefocus() {
    const int lane = 0;
    const Stage stage = MakeStage(lane, 0.04f, 1200.0f);

    ClientKeys keys;
    Check(keys.Press(lane), "the first press reaches the game");

    // The window loses focus mid-hold and the release is issued while it is away.
    keys.focused = false;
    keys.Release(lane);
    const bool remembered = (keys.staleKeys & (1u << lane)) != 0;
    const bool stillDown = keys.down[lane];

    std::printf("unfocused tail: release remembered=%d, client key still down=%d\n",
                remembered ? 1 : 0, stillDown ? 1 : 0);
    Check(remembered, "a release that cannot be delivered is remembered");
    Check(stillDown, "and the client still holds the key");
    Check(!keys.Press(lane), "no press can reach the game while unfocused");

    // Nothing is retried while the window is still away.
    keys.Replay();
    Check((keys.staleKeys & (1u << lane)) != 0, "no retry is attempted while unfocused");

    // Focus returns: the pending release is delivered, then the lane works again.
    keys.focused = true;
    keys.Replay();
    const bool freed = !keys.down[lane];
    const bool registered = keys.Press(lane);
    std::printf("refocus: staleKeys=%u, key freed=%d, next press registers=%d\n",
                keys.staleKeys, freed ? 1 : 0, registered ? 1 : 0);
    Check(keys.staleKeys == 0, "the replay clears the pending release");
    Check(freed, "the replay frees the key the game still held down");
    Check(registered, "and the next press registers again");
    Check(keys.down[lane], "leaving the key down again, as a press should");

    // The lane itself is free, so the next held note is accepted.
    const int nextCross = 100 + (int)stage.holdMs + 60;
    const Adornment next = BodyAt(stage, nextCross, nextCross, false);
    Check(CanHit(next, ResolveLane(next), (unsigned long long)nextCross),
          "the lane accepts the next held note after the replay");

    // Before the replay existed: the same sequence leaves the lane dead.
    ClientKeys old;
    old.Press(lane);
    old.focused = false;
    old.down[lane] = true;  // the lost keyup never cleared it
    old.focused = true;
    std::printf("without replay: next press registers=%d\n", old.Press(lane) ? 1 : 0);
    Check(!old.Press(lane), "without the replay the lane stays dead (the hole)");
}

// A held note is five cylinders (HeldNoteAdornRender 0998: body, two body
// outlines at -0.15, head and tail outlines at -0.30), and the outlines carry the
// BODY's Height, so height cannot tell them apart - the Y band is the only thing
// that can, and it has 0.15 of world height to spend on it. This pins that the
// shipped band selects the body and nothing else of the same hold, and that a tap
// body is neither.
void TestHeldBodyBandIsUnique() {
    constexpr double kTapBodyY = 387.95;  // one band up from the held body, live
    constexpr double kHeldBodyY = 387.85; // the band the reader looks in

    auto body = [](double y, float height, float transparency) {
        Adornment a;
        a.Position = Vector3{ 0.0, y, 0.0 };
        a.LookVector = Vector3{ 1.0, 0.0, 0.0 };
        a.Height = height;
        a.Transparency = transparency;
        return a;
    };

    std::printf("bands: note %d, held %d (%d apart), held body at y=%.2f\n",
                InternalConfig::noteY, InternalConfig::sliderY,
                InternalConfig::noteY - InternalConfig::sliderY, kHeldBodyY);

    const Adornment tapBody = body(kTapBodyY, 0.83f, 0.0f);
    const Adornment heldBody = body(kHeldBodyY, 130.0f, 0.25f);

    Check(InternalConfig::noteY != InternalConfig::sliderY, "taps and holds have their own bands");
    Check(IsNote(tapBody), "a tap body at the tap band reads as a note");
    Check(!IsSlider(tapBody), "and never as a held note");
    Check(IsSlider(heldBody), "a held body at the held band reads as a held note");
    Check(!IsNote(heldBody), "and never as a tap note");

    // A held note's outlines carry the body's full height, so only the band can
    // separate them: BodyOutlineLeft/Right sit 0.15 below the body, the head and
    // tail outlines 0.30 below. Reading any of them as the body would give one
    // hold three presses.
    Check(!IsSlider(body(kHeldBodyY - 0.15, 130.0f, 0.25f)), "the body outlines are not the body");
    Check(!IsSlider(body(kHeldBodyY - 0.30, 130.0f, 0.25f)), "the head/tail outlines are not the body");

    // A tap's outlines scale with the note, so their Y drifts through several
    // bands on the way in - at a plausible proto offset none of it reaches the
    // held band. Printed, not asserted as a general rule: the tap proto's own
    // offset is not in the dump, and the band test is only exact at the 0.15
    // spacing a held note has.
    int swept = 0;
    for (int step = 0; step <= 20; step++) {
        const double size = 0.25 + (0.925 - 0.25) * step / 20.0;
        const double outlineY = kTapBodyY - 0.4 * size; // 0.4 = a plausible proto offset
        if (IsSlider(body(outlineY, (float)(size * 0.5), 0.0f)))
            swept++;
    }
    std::printf("tap outline sweep (0.4-unit proto offset): %d of 21 samples in the held band\n", swept);
    Check(swept == 0, "that sweep stays clear of the held band");
}

// bands.txt is the reader's only self-report, so the aggregation behind it is
// tested rather than eyeballed: hidden adornments are noise and must not appear,
// and the ranges have to describe the band a stage actually put there.
void TestBandReportAggregates() {
    auto adorn = [](double y, float height, float transparency, bool visible) {
        Adornment a;
        a.Position = Vector3{ 0.0, y, 0.0 };
        a.Height = height;
        a.Transparency = transparency;
        a.Visible = visible;
        return a;
    };

    vector<Adornment> watch {
        adorn(387.95, 0.83f, 0.0f, true),   // tap body, band 3879
        adorn(387.95, 0.41f, 0.2f, true),   // a tap outline in the same band
        adorn(387.98, 1.10f, 0.0f, true),
        adorn(387.85, 70.0f, 0.925f, true), // hit effect, band 3878
        adorn(387.85, 130.0f, 0.50f, true), // held body
        adorn(390.04, 9.0f, 0.0f, false),   // repooled: whatever it died at
    };

    const vector<BandBucket> buckets = SummariseBands(watch);
    std::printf("band report: %u bands", (unsigned)buckets.size());
    for (const BandBucket& bucket : buckets)
        std::printf(" | %d x%u h%.2f..%.2f t%.3f..%.3f",
                    bucket.band, bucket.count, bucket.minHeight, bucket.maxHeight,
                    bucket.minTransparency, bucket.maxTransparency);
    std::printf("\n");

    Check(buckets.size() == 2, "two visible bands are reported");
    if (buckets.size() == 2) {
        Check(buckets[0].band == 3878 && buckets[0].count == 2, "the held band counts its adornments");
        Check(std::fabs(buckets[0].minHeight - 70.0f) < 0.01f &&
              std::fabs(buckets[0].maxHeight - 130.0f) < 0.01f, "the held band's height range");
        Check(std::fabs(buckets[0].minTransparency - 0.5f) < 0.01f &&
              std::fabs(buckets[0].maxTransparency - 0.925f) < 0.01f, "the held band's transparency range");
        Check(buckets[1].band == 3879 && buckets[1].count == 3, "the tap band counts its adornments");
        Check(std::fabs(buckets[1].minHeight - 0.41f) < 0.01f &&
              std::fabs(buckets[1].maxHeight - 1.10f) < 0.01f, "the tap band's height range");
    }
    for (const BandBucket& bucket : buckets)
        Check(bucket.band != 3900, "a repooled adornment is left out");
}

// Height is the only HandleAdornment field the held-note path needs and nothing
// publishes, so it is found by scoring every float after the CFrame matrix. The
// scoring is the whole safety of that: a rotation component, a radius, a bool or a
// constant channel must all be rejected, or the bot calibrates onto garbage.
void TestHeightChannelScoring() {
    // The real thing: a tap note's scale (0.25 -> 0.925, x1.5) and a hold length.
    HeightSamples height;
    for (int i = 0; i <= 9; i++) {
        const float size = 0.25f + (0.925f - 0.25f) * i / 9.0f;
        AddHeightSample(height, false, size * 1.5f);
    }
    for (int i = 0; i < 4; i++)
        AddHeightSample(height, true, 65.0f + i * 20.0f);
    std::printf("height probe: taps %.2f..%.2f x%u, holds x%u -> %s\n",
                height.tapMin, height.tapMax, height.tapCount, height.heldCount,
                IsHeightChannel(height) ? "height" : "rejected");
    Check(IsHeightChannel(height), "a note scale plus a hold length is the Height channel");

    // A rotation component: inside the tap window, but never above 2 on a hold.
    HeightSamples rotation;
    for (int i = 0; i <= 9; i++)
        AddHeightSample(rotation, false, 0.3f + 0.06f * i);
    for (int i = 0; i < 4; i++)
        AddHeightSample(rotation, true, 0.9f);
    Check(!IsHeightChannel(rotation), "a rotation component is rejected by the held samples");

    // Radius: same shape on a tap, but ~0.3 on a hold, so the tap window alone
    // would accept it - the held samples are what rule it out.
    HeightSamples radius;
    for (int i = 0; i <= 9; i++)
        AddHeightSample(radius, false, 0.4f + 0.09f * i);
    for (int i = 0; i < 4; i++)
        AddHeightSample(radius, true, 0.3f + 0.05f * i);
    Check(!IsHeightChannel(radius), "a radius is rejected by the held samples");

    // A bool / constant channel: 0 is outside the tap window.
    HeightSamples flag;
    for (int i = 0; i <= 9; i++)
        AddHeightSample(flag, false, 0.0f);
    for (int i = 0; i < 4; i++)
        AddHeightSample(flag, true, 1.0f);
    Check(!IsHeightChannel(flag), "a 0/1 channel is rejected");

    // A constant inside the window is not a scale that grows.
    HeightSamples constant;
    for (int i = 0; i <= 9; i++)
        AddHeightSample(constant, false, 1.0f);
    for (int i = 0; i < 4; i++)
        AddHeightSample(constant, true, 70.0f);
    Check(!IsHeightChannel(constant), "a channel that never moves is not the scale");

    // Too little evidence must not calibrate, however good it looks.
    HeightSamples thin;
    AddHeightSample(thin, false, 0.5f);
    AddHeightSample(thin, false, 1.2f);
    AddHeightSample(thin, true, 130.0f);
    Check(!IsHeightChannel(thin), "two tap samples and one hold are not enough evidence");
}

// The bands are read off a live stage now, so the two choosers are the whole
// safety of that: they must find the body and not its outlines, not a hit effect,
// and must refuse when the evidence is thin.
void TestBandChoosers() {
    // Tap band: body at 3879 scaled 1.5x (0.4..1.39), its outlines 0.5x / 0.25x of
    // the same note size in the bands below and above it.
    vector<HeightBand> taps;
    for (int i = 0; i < 8; i++) {
        const float size = 0.4f + 0.08f * i;
        taps.push_back({ 3879, size * 1.5f });  // body
        taps.push_back({ 3878, size * 0.5f });  // bottom outline
        taps.push_back({ 3880, size * 0.25f }); // top outline
    }
    int noteBand = 0;
    const bool noteFound = ChooseNoteBand(taps, 8, noteBand);
    std::printf("band choosers: tap band=%d %s", noteBand, noteFound ? "found" : "none");
    Check(noteFound && noteBand == 3879, "the tap body outranks its own outlines");

    // Held band: body and both body outlines share one height; the body is the
    // highest. A hit effect has a big height of its own and nothing shares it.
    vector<HeightBand> holds;
    for (int i = 0; i < 5; i++) {
        const float length = 60.0f + i * 25.0f;
        holds.push_back({ 3878, length });       // body
        holds.push_back({ 3877, length });       // body outline left
        holds.push_back({ 3876, length });       // body outline right
        holds.push_back({ 3879, 70.0f });        // hit effect, unshared
    }
    int heldBand = 0;
    const bool heldFound = ChooseHeldBand(holds, 3, heldBand);
    std::printf(", held band=%d %s\n", heldBand, heldFound ? "found" : "none");
    Check(heldFound && heldBand == 3878, "the held body is the top of an equal-height set");

    // An effect-only stage must not nominate a band: nothing shares its height.
    vector<HeightBand> effects;
    for (int i = 0; i < 6; i++)
        effects.push_back({ 3879, 70.0f });
    Check(!ChooseHeldBand(effects, 3, heldBand), "an unshared height is not a held body");

    // Thin evidence refuses.
    vector<HeightBand> thin { { 3879, 1.2f }, { 3879, 1.1f } };
    Check(!ChooseNoteBand(thin, 8, noteBand), "two tap samples are not enough to move a band");
}

} // namespace

int RunHoldTests() {
    std::printf("-- long hold --\n");
    TestLongHoldIsNeverPressedByTheOldLookup();
    TestReleasesAtEveryLoopPhase();
    TestSpeedIndependence();
    TestNonExactModeStillReleases();
    TestAxisAlignedLane();
    TestTapInsideAHoldDoesNotArmAKeyup();
    TestLaneRadiusBoundary();
    TestCameraBlipIsNotTheEndOfTheStage();
    TestUnfocusedReleaseIsReplayedOnRefocus();
    TestHeldBodyBandIsUnique();
    TestBandReportAggregates();
    TestHeightChannelScoring();
    TestBandChoosers();

    std::printf("%s: %d hold checks, %d failure(s)\n",
                holdFailures ? "FAIL" : "PASS", holdChecks, holdFailures);
    return holdFailures;
}
