#pragma once
#include "Memory.h"
#include "Vector3.h"
#include <string>
#include <vector>
using std::string;
using std::vector;

class Instance
{
public:
    Instance GetParent() const;
    string GetName() const;
    string GetClass() const;
    vector<Instance> GetDescendants() const;
    Instance FindFirstChild(string name, bool recursive = false) const;
    Instance FindFirstChildOfClass(string className) const;
    uintptr_t GetAddress() const;
    operator uintptr_t() {
        return GetAddress();
    };
    virtual ~Instance() {}
    Instance()
        : addr(0)
    {}
    Instance(uintptr_t addr)
        : addr(addr)
    {}
protected:
    vector<uintptr_t> _getChildren() const;
    uintptr_t addr;
};

struct TextLabel : Instance {
    using Instance::Instance;
    string GetText() const {
        return ReadString(addr + Offsets::TextLabelText);
    }
};

struct BasePart : Instance {
    using Instance::Instance;

    Vector3 GetPosition() const {
        return Read<Vector3>(Read<uintptr_t>(addr + Offsets::BasePartPrimitive) + Offsets::PrimitivePosition);
    }
};

struct Camera : Instance {
    using Instance::Instance;

    Vector3 GetPosition() {
        return Read<Vector3>(addr + Offsets::CameraPosition);
    }

    Vector3 GetLookVector() {
        float rotation[9]{};
        if (!ReadRaw(addr + Offsets::CameraRotation, rotation, sizeof(rotation)))
            return { 0, 0, 0 };
        return { -rotation[2], -rotation[5], -rotation[8] };
    }

    bool IsScriptable() {
        return Read<int>(addr + Offsets::CameraType) == Offsets::CameraTypeScriptable;
    }
};

struct Workspace : Instance {
    Camera CurrentCamera;

    Workspace(uintptr_t addr = 0) : Instance(addr) {
        CurrentCamera = Camera(Read<uintptr_t>(addr + Offsets::WorkspaceCurrentCamera));
    }
};

struct GuiService : Instance {
    using Instance::Instance;

    bool IsMenuOpen() {
        if (!Offsets::GuiServiceMenuIsOpen)
            return false; // offset not derived for this version
        return Read<bool>(addr + Offsets::GuiServiceMenuIsOpen);
    }
};

struct Adornment : Instance {
    using Instance::Instance;

    bool Visible = false, CFrameChanged = false;
    // One keypress per note. The game scores a press that matches no note as a
    // WhiffMiss, so pressing the same note on several frames adds misses.
    bool WasPressed = false;
    // The judgement counters must see each note once: a note left behind the
    // plane stays in the pool for several frames.
    bool MissCounted = false;
    // Which judgement this note was assigned by the mix: 0 perfect, 1 great,
    // 2 okay, 3 miss. A miss is never pressed at all.
    int JudgeSlot = 0;
    bool WillMiss = false;
    // Legit mode: one decision per note (Perfect or Great, early or late) so the
    // same note is never re-rolled on the next frame, plus the signed velocity
    // that turns a target time offset into a distance along the lane.
    bool LegitDecided = false, LegitGreat = false, LegitOffsetIsLate = false;
    float LegitOffsetMs = 0.0f; // signed: + early, - late
    // Held notes: one release decision per note, timed against the tail edge on
    // the doubled tail window. Negative = release after the tail plane.
    float TailOffsetMs = 0.0f;
    float Vx = 0.0f;           // signed lane units per millisecond, 0 = unmeasured
    unsigned long long LastMoveTick = 0;
    unsigned long long FirstMoveTick = 0;
    float FirstX = 0.0f;
    Vector3 LastMovePos{ 0, 0, 0 };
    Vector3 Position{ 0, 0, 0 }, LookVector{ 0, 0, 0 }, PreviousPosition{ 0, 0, 0 };
    float Transparency = 1, Height = 0;

    void Update() {
        Vector3 lastPos = Position;
        PreviousPosition = lastPos;

        // Wide enough for whatever window Offsets::UpdateAdornmentBlock() picked:
        // derived fields do not have to match the compiled layout.
        unsigned char block[0x400]{};
        size_t blockSize = Offsets::AdornmentBlockSize;
        if (blockSize == 0 || blockSize > sizeof(block))
            blockSize = sizeof(block);
        if (!ReadRaw(addr + Offsets::AdornmentBlock, block, blockSize))
            return;

        const unsigned char* cf = block + (Offsets::AdornmentCFrame - Offsets::AdornmentBlock);
        const float* values = reinterpret_cast<const float*>(cf);

        Position = { values[9], values[10], values[11] };
        LookVector = { -values[2], -values[5], -values[8] };
        CFrameChanged = Position != lastPos;

        Transparency = *reinterpret_cast<const float*>(block + (Offsets::AdornmentTransparency - Offsets::AdornmentBlock));
        Height = *reinterpret_cast<const float*>(block + (Offsets::AdornmentHeight - Offsets::AdornmentBlock));
        // Pooled adornments are hidden by setting transparency to 1
        Visible = Transparency < 1.0f;

        // Hidden (repooled) or teleported far: this is a different note reusing
        // the pooled instance, so the press latch and the legit roll must clear.
        if (!Visible || (Position - PreviousPosition).magnitude > 8.0f) {
            WasPressed = false;
            MissCounted = false;
            WillMiss = false;
            JudgeSlot = 0;
            LegitDecided = false;
            LegitGreat = false;
            LegitOffsetIsLate = false;
            LegitOffsetMs = 0.0f;
            TailOffsetMs = 0.0f;
            Vx = 0.0f;
            LastMoveTick = 0;
            FirstMoveTick = 0;
            FirstX = 0.0f;
            LastMovePos = { 0, 0, 0 };
        }
    }
};
