#pragma once
#include "Instance.h"
#include "Vector3.h"
#include <map>
#include <string>
#include <array>
#include <cmath>
using std::array, std::string;

template<typename T>
struct Bound {
    T lower, upper;
};

struct Lane {
    Vector3 Position;
    int Lane;
};

typedef struct ExternalConfig {
    bool ManualKeys = false;
    const char* Keys[4] = { "", "", "", "" };
    int TargetHz = 700; // read rate cap requested by the UI

    // Legit mode: play like a person instead of a machine. Every note is still
    // pressed - no misses - but Greats is the percent of notes deliberately
    // pressed early enough to be judged "Great" instead of "Perfect".
    // Field order must match UI.Config.
    bool LegitMode = false;
    int Greats = 10;

    // Force Greats mode: every single note is deliberately placed inside the
    // Great window and nothing else - no Perfects, no Okays. Independent of the
    // Legit toggle and of the Greats slider, which it ignores.
    bool ForceGreats = false;
} ExternalConfig;

namespace RoBeats {
    struct InternalConfig {
        constexpr static int noteY = 3879, sliderY = 3878, laneDistanceThreshold = 25, gameStartCameraY = 4017;
        // Release windows in MILLISECONDS. They used to be counted in loop
        // iterations, which silently scaled with the polling rate: at the old
        // 64 Hz that was a 150-200 ms lockout per lane.
        constexpr static unsigned long long tapReleaseMs = 12, sliderReleaseMs = 20;
        static Bound<float> distanceBound;
        static Bound<int> delayBound;
        static vector<vector<Vector3>> lanePositions;

        // Legit mode timing, in MILLISECONDS relative to the lane plane.
        // POSITIVE = pressed early (note still approaching), NEGATIVE = pressed
        // late (note already past the plane). Every note draws its own offset,
        // so presses scatter around the plane instead of landing on one line.
        // RoBeats' own judgement windows in ms relative to the note time, read
        // out of the game's GearStats:get_note_times at base gear stats (the
        // anchor values at stat 0):
        //   Perfect -20..+40, Great -95..-20 and +40..+190, Okay beyond that.
        constexpr static float perfectEarlyMs = 20.0f, perfectLateMs = 40.0f;
        constexpr static float greatEarlyMs = 95.0f, greatLateMs = 190.0f;

        // Legit offsets are kept inside those windows with margin, so presses can
        // never fall through into Okay or Miss.
        // The Perfect window is only 20 ms wide on the early side but 40 ms on the
        // late side, so the natural scatter is clamped asymmetrically: presses
        // drift late freely, early ones stay inside -20.
        constexpr static float legitPerfectCentreMs = 2.0f;
        constexpr static float legitPerfectSigmaMs = 9.0f;
        constexpr static float legitPerfectMinMs = -16.0f, legitPerfectMaxMs = 14.0f;
        constexpr static float legitGreatEarlyMinMs = 28.0f, legitGreatEarlyMaxMs = 70.0f;
        constexpr static float legitGreatLateMinMs = 55.0f, legitGreatLateMaxMs = 150.0f;

        // Great only: every press is EARLY, deep inside the Great window. Perfect
        // ends at 20 ms early, Okay starts at 95 ms early, so the band sits at
        // 50-75 ms - 30 ms clear of Perfect and 20 ms clear of Okay, which even a
        // badly delivered input cannot cross. Nothing is pressed late: a late
        // press is what reaches toward the Okay edge and into the next note in
        // the lane.
        constexpr static float forceGreatEarlyMinMs = 50.0f, forceGreatEarlyMaxMs = 75.0f;

        // Okay: past the Great edge (95 ms early) but before a press stops being
        // meaningful. Kept well inside the Okay band so the judgement is certain.
        constexpr static float okayEarlyMinMs = 110.0f, okayEarlyMaxMs = 175.0f;

        // Held notes are judged TWICE. The head press uses the windows above, but
        // the tail release is scored against the tail time with the same windows
        // scaled by 2 - GearStats.note_hit_mode_get_time_multiplier returns 2 for
        // HeldHitTail, so the release window is Perfect -40..+80, Great -190..-40
        // and +80..+380 ms. Releasing outside that hands the game a Miss
        // (HeldReleaseEarly, grouped with WhiffMiss). Great only therefore times
        // the release early too, at 80-165 ms before the tail plane: 40 ms clear of
        // the Perfect edge and 25 ms clear of Okay.
        constexpr static float forceGreatTailEarlyMinMs = 80.0f, forceGreatTailEarlyMaxMs = 165.0f;

        // Notes that are already this far past their plane are never pressed: the
        // game would score the press as a WhiffMiss, and stale held-note segments
        // would also steal presses from the real note behind them.
        constexpr static float pressStaleLateMs = 18.0f;
        // Guard rails for a bad speed reading.
        constexpr static float legitMinTrustedSpeed = 0.0005f; // units per ms
        constexpr static float legitMinMeasuredSpeed = 0.002f; // below this, ignore
        constexpr static float legitMaxPlausibleMs = 1000.0f;
        // Cap on forward prediction: a few frames past the last observed step.
        constexpr static float legitMaxExtrapolationMs = 64.0f;
    };

    extern int lanePositionsIndex;
    extern ExternalConfig config;
    extern array<string, 4> keys;
    extern array<unsigned long long, 4> releaseAt; // GetTickCount64 deadline, 0 = idle
    extern array<bool, 4> heldLanes;
    extern Instance game;
    extern Workspace workspace;
    extern GuiService guiService;

    Lane GetNearestLane(Vector3 position);
    bool GrabKeys();
    void Reset();
    void UpdateLanePositions();
    float RandomDistance();
    int RandomDelay();

    // Legit mode helpers.
    inline float ClampFloat(float value, float lower, float upper) {
        return value < lower ? lower : (value > upper ? upper : value);
    }

    // Any mode that drives presses by target time instead of by distance.
    inline bool PreciseTiming() {
        return config.LegitMode || config.ForceGreats;
    }

    // Weighted pick from the judgement mix. Returns 0 perfect, 1 great, 2 okay,
    // 3 miss. Negative or zero weights fall back to all-perfect.
    int RollJudgement(int perfect, int great, int okay, int miss);

    // The mapping itself, split out from the RNG so it can be tested without a
    // game running. `roll01` is in [0,1); weights are relative and negative ones
    // count as zero. Slots are in order: perfect, great, okay, miss.
    inline int PickJudgement(int perfect, int great, int okay, int miss, float roll01) {
        const int weights[4] = { perfect, great, okay, miss };
        int total = 0;
        for (int weight : weights)
            total += weight > 0 ? weight : 0;

        if (total <= 0)
            return 0;

        int roll = (int)(roll01 * (float)total);
        if (roll < 0)
            roll = 0;
        if (roll >= total)
            roll = total - 1;

        for (int slot = 0; slot < 4; slot++) {
            const int weight = weights[slot] > 0 ? weights[slot] : 0;
            if (roll < weight)
                return slot;
            roll -= weight;
        }
        return 0;
    }

    // Target offset, in ms and signed (+ early), that lands a note in `slot`.
    float RandomJudgementOffsetMs(int slot);

    bool LegitRollGreat();             // true = this note should read as "Great"
    float RandomLegitOffsetMs(bool great);
    float RandomForceGreatTailOffsetMs(); // signed, inside the doubled tail window
    int LegitReleaseDelay();           // human-scale tap hold in milliseconds

    // Signed time until this note reaches its lane plane, in ms. Positive while
    // it is still approaching, negative once it has passed. Uses the note's own
    // measured velocity, so it works for any lane rotation and scroll speed.
    //
    // The position is extrapolated from the last observed one: the game only
    // steps note positions at its own frame rate (~60 Hz), so reading the raw
    // position would quantise every press onto the same few frames. Predicting
    // forward is what lets presses land 3 ms late or 12 ms early as asked.
    inline float PredictX(const Adornment& adorn, float x, unsigned long long now) {
        if (adorn.LastMoveTick && now > adorn.LastMoveTick) {
            float ahead = (float)(now - adorn.LastMoveTick);
            if (ahead > InternalConfig::legitMaxExtrapolationMs)
                ahead = InternalConfig::legitMaxExtrapolationMs;
            x += adorn.Vx * ahead;
        }

        return x;
    }

    inline float TimeToPlane(const Adornment& adorn, const Lane& lane, bool isSlider, unsigned long long now) {
        float x = isSlider
            ? (adorn.Position - adorn.LookVector * (adorn.Height / 2)).x
            : adorn.Position.x;

        return (lane.Position.x - PredictX(adorn, x, now)) / adorn.Vx;
    }

    // Signed time until the TAIL edge of a held note reaches its lane plane.
    // This is the edge the game times the release against.
    inline float TimeToTail(const Adornment& adorn, const Lane& lane, unsigned long long now) {
        float x = (adorn.Position + adorn.LookVector * (adorn.Height / 2)).x;

        return (lane.Position.x - PredictX(adorn, x, now)) / adorn.Vx;
    }

    inline bool IsNote(const Adornment& adorn) {
        return floor(adorn.Position.y * 10) == InternalConfig::noteY && adorn.Transparency == 0;
    };

    inline bool IsSlider(const Adornment& adorn) {
        return floor(adorn.Position.y * 10) == InternalConfig::sliderY && adorn.Height > 0.2 && adorn.Transparency != 1;
    }

    // True when the note was on the other side of the lane plane in the
    // previous sample. A capped read rate can jump straight over the narrow
    // 0.3-0.7 unit window, so the frame that crosses the plane also counts.
    inline bool CrossedPlane(const Adornment& adorn, float planeX) {
        float before = adorn.PreviousPosition.x - planeX;
        float after = adorn.Position.x - planeX;
        return (before > 0.0f) != (after > 0.0f);
    }

    inline bool CanHit(const Adornment& adorn, Lane lane, unsigned long long now) {
        bool isSlider = IsSlider(adorn);

        // A note the mix assigned to Miss is never pressed: the game scores the
        // note as a miss when it crosses the plane.
        if (adorn.WillMiss)
            return false;

        if (lane.Lane == -1 || releaseAt[lane.Lane] || adorn.WasPressed || (!isSlider && !IsNote(adorn)))
            return false;

        float distance = isSlider ? (adorn.Position - adorn.LookVector * (adorn.Height / 2)).x - lane.Position.x : adorn.Position.x - lane.Position.x;

        if (lanePositionsIndex > 1)
            distance = abs(distance);

        // Legit mode: fire at this note's own signed offset - early or late.
        // There is deliberately no crossing fallback here: it would snap every
        // late press onto the plane and flatten the timing again.
        if (PreciseTiming() && std::fabs(adorn.Vx) >= InternalConfig::legitMinTrustedSpeed) {
            float timeToPlane = TimeToPlane(adorn, lane, isSlider, now);
            if (std::fabs(timeToPlane) <= InternalConfig::legitMaxPlausibleMs) {
                if (isSlider && heldLanes[lane.Lane])
                    return false;
                // Never fire at a note that is already well past the plane, or well
                // past its own target: that press is a WhiffMiss, and for a held
                // note every trailing segment would fire one too and steal presses
                // from the real note behind it. Great only is early-only, so its
                // held notes may not be pressed at or past the plane at all.
                float earliestAllowed = adorn.LegitOffsetMs - 60.0f;
                if (earliestAllowed > -InternalConfig::pressStaleLateMs)
                    earliestAllowed = -InternalConfig::pressStaleLateMs;
                if (config.ForceGreats && isSlider)
                    earliestAllowed = 1.0f;
                if (timeToPlane < earliestAllowed)
                    return false;
                return timeToPlane <= adorn.LegitOffsetMs;
            }
        }

        if (isSlider)
            return !heldLanes[lane.Lane] && distance <= RandomDistance();

        return distance <= RandomDistance() || CrossedPlane(adorn, lane.Position.x);
    }

    inline bool CanRelease(const Adornment& adorn, Lane lane, unsigned long long now) {
        if (lane.Lane == -1 || !heldLanes[lane.Lane] || !IsSlider(adorn))
            return false;

        // Force Greats: the release is its own judgement. Time it into the Great
        // band of the doubled tail window instead of letting the tail edge brush
        // the plane, which is what reads as Perfect - or as HeldReleaseEarly.
        if (config.ForceGreats && std::fabs(adorn.Vx) >= InternalConfig::legitMinTrustedSpeed) {
            float timeToTail = TimeToTail(adorn, lane, now);
            if (std::fabs(timeToTail) <= InternalConfig::legitMaxPlausibleMs)
                return timeToTail <= adorn.TailOffsetMs;
        }

        float distance = (adorn.Position + adorn.LookVector * (adorn.Height / 2)).x - lane.Position.x;

        if (lanePositionsIndex > 1)
            distance = abs(distance);

        return distance <= RandomDistance();
    }
};
