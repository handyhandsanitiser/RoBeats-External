#pragma once
#include "Instance.h"
#include "Vector3.h"
#include <algorithm>
#include <map>
#include <string>
#include <array>
#include <cmath>
#include <vector>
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

    // Exact timing: no random offsets at all. Every note is pressed where its
    // plane is crossed (target 0 ms) and every held tail is released where its
    // tail edge reaches the plane, so the same run scores the same way twice.
    // Overrides the judgement mix and Force Greats.
    bool ExactTiming = false;
} ExternalConfig;

namespace RoBeats {
    struct InternalConfig {
        // Which adornment is which is decided by world Y, in bands of 0.1, and
        // these two numbers are EMPIRICAL: they are the bands a live client's note
        // and held-note bodies read at, not values that can be derived from the
        // client's own offsets.
        //
        // A tap body is placed at (environment centre Y + 0.25) (SingleNote.lua,
        // NoteAdornRender 0619) and a held body at (track end Y - 0.35)
        // (HeldNote.lua OVERALL_OFFSET, HeldNoteAdornRender 0998). The two bodies
        // are 0.6 apart only if the environment centre is the track end, and it is
        // not: the shipped pair is one band apart, i.e. 0.1, so the track end sits
        // ~0.5 above the environment centre. That is why the gap here is one and
        // why it must not be "corrected" from the offsets alone - a build that
        // moved the held body six bands down stopped seeing holds entirely.
        //
        // What the bands must do is keep a held body out of its OWN outlines: they
        // carry the same Height and sit 0.15 and 0.30 below it, so one band of
        // separation is all that can be spent, and the band - not the height - is
        // what selects the body. `bands.txt` (written next to the DLL while
        // attached) prints the bands actually seen, for when a client update moves
        // them.
        // Learned from the live client at attach (see LearnBands below) and kept
        // across stages; these are the values an observed client had. A band that
        // still sees note-shaped adornments is never overridden, so a working pair
        // cannot be broken by the learning pass.
        static int noteY, sliderY;
        constexpr static int defaultNoteY = 3879, defaultSliderY = 3878;
        constexpr static int laneDistanceThreshold = 25, gameStartCameraY = 4017;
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

        // Held notes are judged TWICE: the head press uses the windows above, and
        // the release is scored against the tail time with those windows scaled by
        // 2 (GearStats.note_hit_mode_get_time_multiplier returns 2 for HeldHitTail),
        // so the release window is Perfect -40..+80, Great -190..-40 and +80..+380.
        // A hold is let go of where its tail edge reaches the plane, which is dead
        // centre of that window.

        // Notes that are already this far past their plane are never pressed: the
        // game would score the press as a WhiffMiss, and stale held-note segments
        // would also steal presses from the real note behind them.
        constexpr static float pressStaleLateMs = 18.0f;

        // Exact timing presses on the crossing, so the only lateness it tolerates
        // is a frame that stepped over the plane. 40 ms late is still Perfect in
        // the game, and refusing would turn a skipped frame into a miss.
        constexpr static float exactLateGraceMs = 40.0f;
        // Guard rails for a bad speed reading.
        constexpr static float legitMinTrustedSpeed = 0.0005f; // units per ms
        constexpr static float legitMinMeasuredSpeed = 0.002f; // below this, ignore
        constexpr static float legitMaxPlausibleMs = 1000.0f;
        // Cap on forward prediction: a few frames past the last observed step.
        constexpr static float legitMaxExtrapolationMs = 64.0f;

        // The stage is over only once the camera has stayed out of script control
        // for this long. A one-frame blip must not reset the run: that reset used
        // to lift a held key mid-body, which the game scores as HeldReleaseEarly.
        constexpr static unsigned long long stageEndGraceMs = 400;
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
        return config.LegitMode || config.ForceGreats || config.ExactTiming;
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

    inline bool IsNote(const Adornment& adorn) {
        return floor(adorn.Position.y * 10) == InternalConfig::noteY && adorn.Transparency == 0;
    };

    inline bool IsSlider(const Adornment& adorn) {
        return floor(adorn.Position.y * 10) == InternalConfig::sliderY && adorn.Height > 0.2 && adorn.Transparency != 1;
    }

    // What the reader is looking at, per world Y band. This is the diagnostic
    // behind `bands.txt`: when a client update moves the notes, one attach says
    // where they went instead of a rebuild per guess. Hidden adornments are
    // skipped - a repooled one keeps whatever Y its last note died at - and the
    // result is sorted by band so two runs can be diffed line by line.
    struct BandBucket {
        int band = 0;
        unsigned count = 0;
        float minHeight = 0.0f, maxHeight = 0.0f;
        float minTransparency = 1.0f, maxTransparency = 0.0f;
    };

    inline vector<BandBucket> SummariseBands(const vector<Adornment>& watch) {
        vector<BandBucket> buckets;

        for (const Adornment& adorn : watch) {
            if (!adorn.Visible)
                continue;

            const int band = (int)floor(adorn.Position.y * 10);
            BandBucket* bucket = nullptr;
            for (BandBucket& candidate : buckets) {
                if (candidate.band == band) {
                    bucket = &candidate;
                    break;
                }
            }

            if (!bucket) {
                BandBucket fresh;
                fresh.band = band;
                fresh.minHeight = fresh.maxHeight = adorn.Height;
                fresh.minTransparency = fresh.maxTransparency = adorn.Transparency;
                buckets.push_back(fresh);
                bucket = &buckets.back();
            }

            bucket->count++;
            if (adorn.Height < bucket->minHeight)
                bucket->minHeight = adorn.Height;
            if (adorn.Height > bucket->maxHeight)
                bucket->maxHeight = adorn.Height;
            if (adorn.Transparency < bucket->minTransparency)
                bucket->minTransparency = adorn.Transparency;
            if (adorn.Transparency > bucket->maxTransparency)
                bucket->maxTransparency = adorn.Transparency;
        }

        std::sort(buckets.begin(), buckets.end(),
                  [](const BandBucket& a, const BandBucket& b) { return a.band < b.band; });
        return buckets;
    }

    // Bands, learned rather than pinned.
    //
    // The tap band and the held band are the only two numbers on the note path that
    // nothing in the client, the dump or the source can supply - and the previous
    // pass proved what happens when one is guessed wrong: taps keep working and
    // every hold silently disappears. They can be read off a live stage instead.
    //
    //   tap band: the band holding adornments with transparency exactly 0 and a
    //     height in (0.2, 2.0). The body outranks its own outlines - the client
    //     scales the body 1.5x and the outlines 0.5x / 0.25x the same note size -
    //     so the body's band has the largest height of the tap-shaped bands.
    //   held band: the highest of the adornments that share one height. A held note
    //     sets the body and both body outlines to the SAME height value and the
    //     body sits 0.15 above them, so the body is the top of an equal-height set.
    //     A hit effect also has a large height but nothing shares it, so it cannot
    //     be mistaken for a body.
    struct HeightBand {
        int band = 0;
        float height = 0.0f;
    };

    inline int CountBand(const vector<HeightBand>& samples, int band) {
        int count = 0;
        for (const HeightBand& sample : samples)
            if (sample.band == band)
                count++;
        return count;
    }

    // Largest-height tap-shaped band. False when no band has enough evidence.
    inline bool ChooseNoteBand(const vector<HeightBand>& samples, unsigned minSamples, int& band) {
        int best = 0;
        float bestHeight = 0.0f;
        bool found = false;

        for (const HeightBand& sample : samples) {
            if (!(sample.height > 0.2f && sample.height < 2.0f))
                continue;
            if ((unsigned)CountBand(samples, sample.band) < minSamples)
                continue;
            if (!found || sample.height > bestHeight) {
                best = sample.band;
                bestHeight = sample.height;
                found = true;
            }
        }

        if (!found)
            return false;
        band = best;
        return true;
    }

    // Top of an equal-height set - the held body, not its outlines, not an effect.
    inline bool ChooseHeldBand(const vector<HeightBand>& samples, unsigned minSamples, int& band) {
        int best = 0;
        int bestVotes = 0;

        for (const HeightBand& sample : samples) {
            if (sample.height <= 2.0f)
                continue;
            if ((unsigned)CountBand(samples, sample.band) < minSamples)
                continue;

            bool shared = false, highest = true;
            for (const HeightBand& other : samples) {
                if (other.band == sample.band)
                    continue;
                if (std::fabs(other.height - sample.height) > 0.01f)
                    continue;
                shared = true;
                if (other.band > sample.band)
                    highest = false;
            }

            if (!shared || !highest)
                continue;

            const int votes = CountBand(samples, sample.band);
            if (votes > bestVotes) {
                bestVotes = votes;
                best = sample.band;
            }
        }

        if (bestVotes == 0)
            return false;
        band = best;
        return true;
    }

    // Runtime discovery of the HandleAdornment Height field.
    //
    // CFrame is the only HandleAdornment offset the dump publishes; Height is a
    // pinned guess (Offsets.h: theo reports 0 for it), and Height is the one field
    // the HELD-note path needs and the tap path never touches: IsSlider needs
    // Height > 0.2, and the press/release planes are the body's ends. A wrong
    // guess therefore reads as "taps are perfect, holds are never seen" - which is
    // what the pinned table produced.
    //
    // It can be derived from live data instead of guessed. The client gives a tap
    // body Height = Radius = the note's scale (0.25 -> 0.925, so 0.37..1.4) and a
    // held body Height = the hold's length in world units (tens) with a Radius of
    // ~0.3..0.6. So the Height channel is the one that is inside (0.2, 2.0) for
    // every tap body, above 2 for every held body, and moves as the note grows.
    // Rotation components cannot pass (they never exceed 2 on a held body), a
    // Radius cannot pass (it stays under 1 on a hold), and a bool or a 0/1 channel
    // cannot pass (0 is outside the tap window).
    struct HeightSamples {
        unsigned tapCount = 0;
        unsigned heldCount = 0;
        bool tapInRange = true; // every tap sample inside (0.2, 2.0)
        bool heldAbove = true;  // every held sample above 2.0
        float tapMin = 0.0f, tapMax = 0.0f;
    };

    inline void AddHeightSample(HeightSamples& samples, bool heldNote, float value) {
        if (heldNote) {
            samples.heldCount++;
            if (!(value > 2.0f))
                samples.heldAbove = false;
            return;
        }

        if (!(value > 0.2f && value < 2.0f))
            samples.tapInRange = false;
        if (samples.tapCount == 0) {
            samples.tapMin = samples.tapMax = value;
        }
        if (value < samples.tapMin)
            samples.tapMin = value;
        if (value > samples.tapMax)
            samples.tapMax = value;
        samples.tapCount++;
    }

    // Enough evidence from both kinds of note, and a tap scale that actually
    // changed: a constant channel sitting in the window is not Height.
    inline bool IsHeightChannel(const HeightSamples& samples) {
        return samples.tapCount >= 8 && samples.heldCount >= 4 &&
               samples.tapInRange && samples.heldAbove &&
               samples.tapMax - samples.tapMin > 0.05f;
    }

    // Which lane an adornment belongs to.
    //
    // A held note's BODY is the one cylinder the reader acts on: its CFrame sits
    // at the midpoint between the head and the tail (HeldNoteAdornRender
    // update_visual: position = (head + tail) / 2, Height = |head - tail|). The
    // four outlines are cylinders too, at the same CFrame plus a sideways offset
    // and 0.15 / 0.30 world units lower, which is why IsSlider's Y band - not a
    // count of adornments - is what selects the body. That midpoint trails half
    // the body length behind the judge line while the note
    // approaches - 130 units for a 2 s hold at 130 units/s - and GetNearestLane
    // only accepts a point within laneDistanceThreshold (25) of a lane. Past a
    // ~50-unit body the lookup returned -1, so the press never armed: measured in
    // the harness, the old code pressed a 2 s hold zero times in exact timing, and
    // in the untimed mode only once its centre drifted into range, ~808 ms late.
    // The release was never affected the same way - the body collapses toward the
    // tail, so its centre returns to the plane by then, and the harness measures
    // old releases at +5..+7 ms. Resolve a slider by the end the game judges - the
    // head while it approaches, the collapsed body once the tail arrives - before
    // falling back to the centre.
    inline Lane ResolveLane(const Adornment& adorn) {
        Lane centre = GetNearestLane(adorn.Position);
        if (centre.Lane != -1 || !IsSlider(adorn))
            return centre;

        const float half = adorn.Height * 0.5f;
        Lane head = GetNearestLane(adorn.Position - adorn.LookVector * half);
        if (head.Lane != -1)
            return head;
        return GetNearestLane(adorn.Position + adorn.LookVector * half);
    }

    // A keyup in a lane that is still holding would end the hold - the game
    // scores a release inside the body as HeldReleaseEarly and never lets the note
    // reach its tail - so a tap that lands inside a hold never arms one. Returns
    // the deadline, or 0 for "none".
    inline unsigned long long TapReleaseDeadline(bool laneHeld, unsigned long long now, unsigned long long holdMs) {
        return laneHeld ? 0ull : now + holdMs;
    }

    // A keyup only reaches the game's window when that window has focus: SendInput
    // injects into the system queue, which routes to the foreground window, so a
    // release issued while the window is in the background is dropped. The game's
    // input manager then still holds that key down, and a later keydown for the
    // same key never produces a fresh InputBegan, so the lane stays dead. Lanes
    // whose release could not be delivered are remembered and replayed on the
    // first focused tick.
    inline unsigned DeferRelease(unsigned staleKeys, bool windowFocused, int lane) {
        return windowFocused ? staleKeys : (staleKeys | (1u << lane));
    }

    // True once the camera has stayed out of script control for stageEndGraceMs.
    // A blip shorter than that is not the end of the stage: resetting on it lifts
    // the key of a live hold, which ends the note.
    inline bool StageEnded(bool cameraScriptable, unsigned long long now, unsigned long long& notScriptableSince) {
        if (cameraScriptable) {
            notScriptableSince = 0;
            return false;
        }

        if (!notScriptableSince)
            notScriptableSince = now;
        return now - notScriptableSince >= InternalConfig::stageEndGraceMs;
    }

    // True when the note was on the other side of the lane plane in the
    // previous sample. A capped read rate can jump straight over the narrow
    // 0.3-0.7 unit window, so the frame that crosses the plane also counts.
    inline bool CrossedPlane(const Adornment& adorn, float planeX) {
        float before = adorn.PreviousPosition.x - planeX;
        float after = adorn.Position.x - planeX;
        return (before > 0.0f) != (after > 0.0f);
    }

    // Same test against the HEAD edge of a slider, which is the point the game
    // judges. Exact timing falls back to this when the speed reading is not
    // trustworthy, so it never needs the random distance band.
    inline bool CrossedHeadPlane(const Adornment& adorn, float planeX) {
        const float halfHeight = adorn.Height * 0.5f;
        float before = (adorn.PreviousPosition - adorn.LookVector * halfHeight).x - planeX;
        float after = (adorn.Position - adorn.LookVector * halfHeight).x - planeX;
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
                if (config.ExactTiming)
                    earliestAllowed = -InternalConfig::exactLateGraceMs;
                if (config.ForceGreats && isSlider)
                    earliestAllowed = 1.0f;
                if (timeToPlane < earliestAllowed)
                    return false;
                return timeToPlane <= adorn.LegitOffsetMs;
            }
        }

        // Exact timing: the random distance band is never used. When the speed
        // is not trusted the plane crossing is the only trigger, which is
        // deterministic instead of a dice roll.
        if (config.ExactTiming) {
            if (isSlider)
                return !heldLanes[lane.Lane] && CrossedHeadPlane(adorn, lane.Position.x);
            return CrossedPlane(adorn, lane.Position.x);
        }

        if (isSlider)
            return !heldLanes[lane.Lane] && distance <= RandomDistance();

        return distance <= RandomDistance() || CrossedPlane(adorn, lane.Position.x);
    }

    // The hold ends when the client's own tail edge reaches the lane plane, in
    // every mode: the game times the release against that edge, so nothing else
    // has to be measured, predicted or armed.
    inline bool CanRelease(const Adornment& adorn, Lane lane) {
        if (lane.Lane == -1 || !heldLanes[lane.Lane] || !IsSlider(adorn))
            return false;

        float distance = (adorn.Position + adorn.LookVector * (adorn.Height / 2)).x - lane.Position.x;

        if (lanePositionsIndex > 1)
            distance = abs(distance);

        return distance <= RandomDistance();
    }
};
