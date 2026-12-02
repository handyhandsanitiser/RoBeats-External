#pragma once
#pragma warning(disable : 4996) // fopen is fine for a local ini

// Roblox offsets (x64).
//
// Every field offset is refreshed at attach time from theo's dump
// (https://offsets.imtheo.lol/<version>/offsets.json, fetched by
// OffsetUpdater.cpp), so a Roblox update does not require a rebuild.
//
// The values below are the last known good table: what is used before the first
// successful fetch, and what stays in place for the fields theo does not dump.
// theo writes 0 for those, and a 0 never replaces a working offset (see
// Acceptable()), so the pinned values here survive every sync. Everything is also
// overridable at runtime by an `offsets.ini` next to RoBeats.dll using
// `Key=0xVALUE` lines, which is applied *after* the download so a hand fix wins.
//
// `remote` is theo's `Namespace.Field` name for the value; an empty string means
// the dump has no such entry and the value here is pinned.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Offsets {

    // Instance
    inline uintptr_t InstanceParent = 0x60;
    inline uintptr_t InstanceChildrenStart = 0x70;
    inline uintptr_t InstanceChildrenEnd = 0x8;    // end pointer inside the vector
    inline uintptr_t InstanceChildrenStride = 16;  // shared_ptr entries   [structural]
    inline uintptr_t InstanceClassDescriptor = 0x18;
    inline uintptr_t InstanceClassName = 0x8;      // descriptor -> name string
    inline uintptr_t InstanceNameContainer = 0x68;
    inline uintptr_t InstanceName = 0x0;

    // Roblox std::string (SSO): length at +0x10, inline bytes up to 15 at +0x0
    inline uintptr_t StringLength = 0x10;
    inline uintptr_t StringInlineLimit = 15;       // [structural]

    // FakeDataModel / DataModel
    inline uintptr_t FakeDataModelPointer = 0x8e16368;
    inline uintptr_t FakeDataModelRealDataModel = 0x1f8;
    inline uintptr_t DataModelWorkspace = 0x168;

    // Workspace
    inline uintptr_t WorkspaceCurrentCamera = 0x4a0;

    // Camera. theo reports Position/Rotation as 0 (its dumper does not resolve
    // them), so these are the hardcoded values and a sync leaves them alone.
    inline uintptr_t CameraPosition = 0xe4;          // [hardcoded]
    inline uintptr_t CameraRotation = 0xc0;          // [hardcoded]
    inline uintptr_t CameraType = 0x120;
    inline int CameraTypeScriptable = 6;           // Roblox enum value       [structural]

    // BasePart
    inline uintptr_t BasePartPrimitive = 0x178;
    inline uintptr_t PrimitivePosition = 0xd4;

    // HandleAdornment. CFrame is dumped; Transparency and Height are hardcoded
    // here because theo reports 0 for both. Height is what separates a held note
    // from a tap note.
    inline uintptr_t AdornmentCFrame = 0x100;
    inline uintptr_t AdornmentTransparency = 0xcc;   // [hardcoded]
    inline uintptr_t AdornmentHeight = 0x194;        // [hardcoded]
    // One contiguous read covers Color3, Transparency, CFrame and Height,
    // turning 3 ReadProcessMemory calls per note into 1.
    inline uintptr_t AdornmentBlock = 0xc0;
    inline uintptr_t AdornmentBlockSize = 0xe0;      // [structural] buffer size

    // TextLabel
    inline uintptr_t TextLabelText = 0xa30;          // [measured]

    // GuiService.MenuIsOpen is not resolved by theo. 0 disables the menu check;
    // put a measured value in offsets.ini if you ever need it.
    inline uintptr_t GuiServiceMenuIsOpen = 0x0;     // [hardcoded]

    struct Value {
        const char* key;         // name used by offsets.ini
        const char* remote;      // theo's `<Namespace>.<Field>`, "" when not dumped
        uintptr_t* ptr;
        bool zeroIsValid = false; // a real offset of 0 exists (Instance.Name)
    };

    inline const std::vector<Value>& Table() {
        static const std::vector<Value> values = {
            {"Instance.Parent", "Instance.Parent", &InstanceParent},
            {"Instance.ChildrenStart", "Instance.ChildrenStart", &InstanceChildrenStart},
            {"Instance.ChildrenEnd", "Instance.ChildrenEnd", &InstanceChildrenEnd},
            {"Instance.ChildrenStride", "", &InstanceChildrenStride},
            {"Instance.ClassDescriptor", "Instance.ClassDescriptor", &InstanceClassDescriptor},
            {"Instance.ClassName", "Instance.ClassName", &InstanceClassName},
            {"Instance.NameContainer", "Instance.NameContainer", &InstanceNameContainer},
            {"Instance.Name", "Instance.Name", &InstanceName, true},
            {"String.Length", "Misc.StringLength", &StringLength},
            {"String.InlineLimit", "", &StringInlineLimit},
            {"FakeDataModel.Pointer", "FakeDataModel.Pointer", &FakeDataModelPointer},
            {"FakeDataModel.RealDataModel", "FakeDataModel.RealDataModel", &FakeDataModelRealDataModel},
            {"DataModel.Workspace", "DataModel.Workspace", &DataModelWorkspace},
            {"Workspace.CurrentCamera", "Workspace.CurrentCamera", &WorkspaceCurrentCamera},
            {"Camera.Position", "Camera.Position", &CameraPosition},
            {"Camera.Rotation", "Camera.Rotation", &CameraRotation},
            {"Camera.Type", "Camera.CameraType", &CameraType},
            {"BasePart.Primitive", "BasePart.Primitive", &BasePartPrimitive},
            {"Primitive.Position", "Primitive.Position", &PrimitivePosition},
            {"HandleAdornment.CFrame", "HandleAdornment.CFrame", &AdornmentCFrame},
            {"HandleAdornment.Transparency", "HandleAdornment.Transparency", &AdornmentTransparency},
            {"HandleAdornment.Height", "HandleAdornment.Height", &AdornmentHeight},
            {"HandleAdornment.Block", "", &AdornmentBlock},
            {"HandleAdornment.BlockSize", "", &AdornmentBlockSize},
            {"TextLabel.Text", "GuiObject.Text", &TextLabelText},
            {"GuiService.MenuIsOpen", "GuiService.MenuIsOpen", &GuiServiceMenuIsOpen},
        };
        return values;
    }

    // Number of fields theo publishes for us, and how many are pinned locally.
    inline int PublishedCount() {
        int count = 0;
        for (const Value& value : Table())
            if (value.remote && *value.remote)
                count++;
        return count;
    }

    inline int PinnedCount() {
        return (int)Table().size() - PublishedCount();
    }

    inline uintptr_t* Find(const char* key) {
        if (!key)
            return nullptr;
        for (const Value& value : Table())
            if (std::strcmp(value.key, key) == 0)
                return value.ptr;
        return nullptr;
    }

    // Largest value we will accept from the dump. Field offsets live far below
    // this; FakeDataModel.Pointer is a module offset (~0x8E00000) and still fits.
    inline constexpr uintptr_t MaxRemoteValue = 0x40000000;

    // True when `value` is usable as a field offset. theo writes 0 for fields its
    // dumper could not derive, and a 0 clobbering a working offset breaks every
    // read, so zero is only accepted where 0 is a real offset (Instance.Name).
    inline bool Acceptable(const Value& entry, uintptr_t value) {
        if (value >= MaxRemoteValue)
            return false;
        return value != 0 || entry.zeroIsValid;
    }

    // Writes `value` into the table entry named `key`. Returns false when the key
    // is unknown or the value fails the sanity gate (a zero from the dumper means
    // "not found", and must never clobber a working offset).
    inline bool Set(const char* key, uintptr_t value) {
        for (const Value& entry : Table()) {
            if (std::strcmp(entry.key, key) != 0)
                continue;
            if (!Acceptable(entry, value))
                return false;
            *entry.ptr = value;
            return true;
        }
        return false;
    }

    inline std::string Trim(const std::string& in) {
        size_t a = in.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        size_t b = in.find_last_not_of(" \t\r\n");
        return in.substr(a, b - a + 1);
    }

    // Parses `Key=0xVALUE` lines. Returns how many values were applied.
    inline int Load(const char* path) {
        FILE* file = fopen(path, "rb");
        if (!file) return 0;

        int applied = 0;
        char line[256];
        while (fgets(line, sizeof(line), file)) {
            char* eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            std::string key = Trim(line);
            if (key.empty() || key[0] == '#') continue;

            for (const Value& value : Table()) {
                if (key != value.key) continue;
                *value.ptr = static_cast<uintptr_t>(strtoull(eq + 1, nullptr, 0));
                applied++;
                break;
            }
        }

        fclose(file);
        return applied;
    }

    // Keeps the one-shot block read in Instance.h wide enough for whatever the
    // table holds once theo's download and offsets.ini have been applied, so the
    // window is recomputed from the table, not assumed.
    inline void UpdateAdornmentBlock() {
        uintptr_t low = AdornmentCFrame < AdornmentTransparency ? AdornmentCFrame : AdornmentTransparency;
        if (AdornmentHeight < low)
            low = AdornmentHeight;

        uintptr_t high = AdornmentCFrame + 48;         // CFrame: 9 + 3 floats
        if (AdornmentTransparency + 4 > high)
            high = AdornmentTransparency + 4;
        if (AdornmentHeight + 4 > high)
            high = AdornmentHeight + 4;

        low &= ~(uintptr_t)0xF;                        // keep 16-byte alignment
        high = (high + 0xF) & ~(uintptr_t)0xF;
        if (low >= 0x10)
            low -= 0x10;                               // slack for a partial read
        uintptr_t size = high - low;
        if (size < 0x80)
            size = 0x80;
        if (size > 0x400)
            size = 0x400;

        AdornmentBlock = low;
        AdornmentBlockSize = size;
    }

    // Writes the whole table as ini lines. Used to drop a human-editable copy of
    // whatever the download produced.
    inline bool Save(const wchar_t* path) {
        FILE* file = _wfopen(path, L"wb");
        if (!file) return false;
        fprintf(file, "# RoBeats offsets - written from theo's dump\n");
        for (const Value& value : Table())
            fprintf(file, "%s=0x%llX\n", value.key, (unsigned long long)*value.ptr);
        fclose(file);
        return true;
    }
}
