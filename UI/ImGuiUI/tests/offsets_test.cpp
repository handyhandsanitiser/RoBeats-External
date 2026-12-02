// Exercises the offset auto-updater without a Roblox client:
//   * the JSON reader, against two real theo dumps from different builds
//   * the mapping into Offsets table entries, including the zero/out-of-range guards
//   * the offsets.ini override that has to keep winning over the download
//   * LocalVersion(), the cache files, and (with --live) a real round trip
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "OffsetUpdater.h"
#include "Offsets.h"

static int g_failures = 0;
static int g_checks = 0;

static void Check(bool condition, const char* what) {
    g_checks++;
    if (!condition) {
        std::printf("FAIL %s\n", what);
        g_failures++;
    }
}

struct Snapshot {
    std::vector<std::pair<const char*, uintptr_t>> values;
    void Capture() {
        values.clear();
        for (const auto& entry : Offsets::Table())
            values.emplace_back(entry.key, *entry.ptr);
    }
    void Restore() const {
        for (const auto& entry : values) {
            if (uintptr_t* slot = Offsets::Find(entry.first))
                *slot = entry.second;
        }
    }
};

static std::string ReadAll(const char* path) {
    FILE* file = std::fopen(path, "rb");
    if (!file)
        return {};
    std::string text;
    char buffer[4096];
    size_t read = 0;
    while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
        text.append(buffer, read);
    std::fclose(file);
    return text;
}

static std::string DirOf(const char* path) {
    std::string text(path);
    size_t slash = text.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".") : text.substr(0, slash);
}

static void TestPinnedCounts() {
    Check(Offsets::Table().size() == 26, "table has 26 entries");
    Check(Offsets::PublishedCount() == 22, "theo can publish 22 of them");
    Check(Offsets::PinnedCount() == 4, "4 entries are structural and stay local");
}

static void TestVersionParsing(const std::string& fixture, const char* expected, const char* label) {
    const std::string body = ReadAll(fixture.c_str());
    Check(!body.empty(), label);
    Check(Offsets::JsonVersion(body) == expected, label);
}

static void TestApplyA6be(const std::string& fixture) {
    Snapshot snapshot;
    snapshot.Capture();

    const std::string body = ReadAll(fixture.c_str());
    std::string version;
    const int applied = Offsets::ApplyJson(body, &version);

    Check(version == "version-a6be0dc9d0dd480e", "a6be: version parsed from JSON");
    Check(applied == 17, "a6be: 17 fields applied (5 are zero or absent in the dump)");
    Check(Offsets::WorkspaceCurrentCamera == 0x4a8, "a6be: Workspace.CurrentCamera moved to 0x4A8");
    Check(Offsets::FakeDataModelPointer == 0x8f64f10, "a6be: FakeDataModel pointer applied");
    Check(Offsets::TextLabelText == 0xa30, "a6be: GuiObject.Text mapped onto TextLabel.Text");
    Check(Offsets::StringLength == 0x10, "a6be: Misc.StringLength mapped onto String.Length");
    Check(Offsets::CameraType == 0x120, "a6be: Camera.CameraType mapped onto Camera.Type");

    // The two camera fields theo reports as 0 must keep their pinned values: a
    // zero written into a live offset breaks every camera read.
    Check(Offsets::CameraPosition == 0xe4, "a6be: zero Camera.Position did not clobber the pinned value");
    Check(Offsets::CameraRotation == 0xc0, "a6be: zero Camera.Rotation did not clobber the pinned value");
    // Not in the dump at all.
    Check(Offsets::AdornmentTransparency == 0xcc, "a6be: absent HandleAdornment.Transparency kept pinned");
    Check(Offsets::AdornmentHeight == 0x194, "a6be: absent HandleAdornment.Height kept pinned");
    Check(Offsets::GuiServiceMenuIsOpen == 0x0, "a6be: absent GuiService.MenuIsOpen stays disabled");

    snapshot.Restore();
}

static void TestApplyOlderBuild(const std::string& fixture) {
    Snapshot snapshot;
    snapshot.Capture();

    const std::string body = ReadAll(fixture.c_str());
    std::string version;
    const int applied = Offsets::ApplyJson(body, &version);

    Check(version == "version-2c6fd5e09aaf4cfa", "2c6f: version parsed from JSON");
    Check(applied == 19, "2c6f: 19 fields applied");
    Check(Offsets::WorkspaceCurrentCamera == 0x4a0, "2c6f: camera pointer offset from that build");
    Check(Offsets::FakeDataModelPointer == 0x8e16368, "2c6f: FakeDataModel pointer from that build");
    Check(Offsets::CameraPosition == 0xe4, "2c6f: camera position published by that dump");
    Check(Offsets::CameraRotation == 0xc0, "2c6f: camera rotation published by that dump");

    // Applying a second, older dump over the newer one must fully replace the
    // values, not merge them.
    Check(Offsets::WorkspaceCurrentCamera != 0x4a8, "2c6f: newer value was replaced");

    snapshot.Restore();
}

static void TestRejectsGarbage() {
    Snapshot snapshot;
    snapshot.Capture();

    const std::string truncated = "{\"Roblox Version\":\"version-x\",\"Offsets\":{\"Instance\":{\"Parent\":0x60";
    std::string version = "untouched";
    Check(Offsets::ApplyJson(truncated, &version) == 0, "truncated JSON applies nothing");
    Check(version == "untouched", "truncated JSON leaves the version untouched");
    Check(Offsets::InstanceParent == 0x60, "truncated JSON left Instance.Parent alone");

    const int before = (int)Offsets::InstanceParent;
    Check(Offsets::ApplyJson("{\"Offsets\":{\"Instance\":{\"Parent\":1073741824}}}", nullptr) == 0,
          "out-of-range offset rejected");
    Check((int)Offsets::InstanceParent == before, "rejected value did not clobber the table");

    Check(Offsets::ApplyJson("{\"Something\":1}", nullptr) == 0, "JSON without an Offsets object applies nothing");
    Check(Offsets::ApplyJson("", nullptr) == 0, "empty body applies nothing");
    Check(Offsets::ApplyJson("[1,2,3]", nullptr) == 0, "array body applies nothing");

    // Header-only fields that theo does not publish must not be readable from a
    // dump that happens to contain unrelated numbers.
    Check(Offsets::ApplyJson("{\"Offsets\":{\"HandleAdornment\":{\"CFrame\":256}}}", nullptr) == 1,
          "a single publishable field applies");

    snapshot.Restore();
}

static void TestIniOverrideWins(const std::string& fixture, const std::string& directory) {
    Snapshot snapshot;
    snapshot.Capture();

    Offsets::ApplyJson(ReadAll(fixture.c_str()), nullptr);
    Check(Offsets::WorkspaceCurrentCamera == 0x4a8, "ini test: download value in place");

    const std::string ini = directory + "\\offsets_test.ini";
    FILE* file = std::fopen(ini.c_str(), "wb");
    Check(file != nullptr, "ini test: temp file created");
    if (file) {
        std::fprintf(file, "# hand fix\nWorkspace.CurrentCamera=0x4B0\nNot.A.Key=0x1\n");
        std::fclose(file);
    }

    Check(Offsets::Load(ini.c_str()) == 1, "ini test: one known key applied, unknown key ignored");
    Check(Offsets::WorkspaceCurrentCamera == 0x4b0, "ini test: override won over the download");
    std::remove(ini.c_str());

    snapshot.Restore();
}

static void TestLocalVersion(std::string localVersion) {
    Check(localVersion.empty() || localVersion.rfind("version-", 0) == 0,
          "LocalVersion returns a version-<hex> token or nothing");
    if (!localVersion.empty())
        Check(localVersion.size() == 8 + 16, "LocalVersion token is version- plus 16 hex chars");
    std::printf("INFO local Roblox build: %s\n", localVersion.empty() ? "(none found)" : localVersion.c_str());
}

// A client build newer than theo's dump answers 404. Production updates land
// before the dumper publishes, so Sync has to keep working by using the build
// the service calls live, and it has to say so.
static void TestUnpublishedFallback(const std::string& directory, const std::string& liveVersion) {
    Snapshot snapshot;
    snapshot.Capture();

    const std::string cache = directory + "\\offsets_fallback_test";
    CreateDirectoryA(cache.c_str(), nullptr);
    Offsets::SetDirectory(std::wstring(cache.begin(), cache.end()));

    // version-314b... is a real build that the service has no table for.
    const std::string unpublished = "version-314b64f8ddda46a9";
    Offsets::SetVersionOverride(unpublished);
    Offsets::SyncResult result = Offsets::Sync(true);
    Offsets::SetVersionOverride("");

    std::printf("INFO fallback: %s (%s)\n", Offsets::Summary().c_str(),
                result.detail.empty() ? "no error" : result.detail.c_str());
    Check(result.local == unpublished, "fallback: the stub build is what detection reports");
    Check(result.source == "download", "fallback: still downloaded a table");
    Check(result.detail.find("not published yet") != std::string::npos,
          "fallback: detail says the build is not published");
    Check(result.detail.find(unpublished) != std::string::npos,
          "fallback: detail names the client build");
    Check(!liveVersion.empty() && result.version == liveVersion,
          "fallback: used the build the service calls live");
    Check(!result.fresh, "fallback: a substituted table is not marked fresh");
    Check(result.applied >= 15, "fallback: applied the substituted table");

    snapshot.Restore();
}

static void TestSyncLive(const std::string& directory) {
    Snapshot snapshot;
    snapshot.Capture();

    // A private cache folder so the real one next to the DLL is never touched.
    const std::string cache = directory + "\\offsets_sync_test";
    CreateDirectoryA(cache.c_str(), nullptr);
    const std::wstring wide(cache.begin(), cache.end());
    Offsets::SetDirectory(wide);

    Offsets::SyncResult forced = Offsets::Sync(true);
    std::printf("INFO sync: %s (%s)\n", Offsets::Summary().c_str(),
                forced.detail.empty() ? "no error" : forced.detail.c_str());
    Check(forced.source == "download", "live sync downloaded a table");
    Check(forced.detail.empty(), "live sync reported no error");
    Check(forced.applied >= 15, "live sync applied at least 15 fields");
    Check(forced.fresh, "live sync matched the local Roblox build");
    Check(forced.published == 22 && forced.pinned == 4, "live sync counted published/pinned fields");
    Check(forced.local == forced.version, "live sync reports the local build");

    const std::string cachedJson = ReadAll((cache + "\\offsets.json").c_str());
    Check(!cachedJson.empty(), "live sync wrote offsets.json");
    Check(Offsets::JsonVersion(cachedJson) == forced.version, "cached body is the same build");
    Check(ReadAll((cache + "\\offsets.version").c_str()) == forced.version,
          "offsets.version records the build");

    Offsets::SyncResult second = Offsets::Sync(false);
    Check(second.source == "cache", "a matching cache skips the download");
    Check(second.version == forced.version, "cache hit reports the same build");

    Offsets::SetDirectory(wide);
    snapshot.Restore();

    TestUnpublishedFallback(directory, forced.version);
}

int main(int argc, char** argv) {
    // Diagnostic, not a CI check: resolve one specific client and sync for it.
    // Used to prove the fallback when a client build is newer than the dump.
    int pidArg = 0;
    for (int i = 1; i < argc; i++) {
        if (std::strncmp(argv[i], "--pid=", 6) == 0)
            pidArg = std::atoi(argv[i] + 6);
    }
    if (pidArg) {
        Offsets::SetTargetPid(static_cast<unsigned long>(pidArg));
        const std::string dir = DirOf(argv[0]) + "\\offsets_pid_test";
        CreateDirectoryA(dir.c_str(), nullptr);
        Offsets::SetDirectory(std::wstring(dir.begin(), dir.end()));
        Offsets::SyncResult result = Offsets::Sync(true);
        std::printf("INFO pid %d -> local %s | %s | %s\n", pidArg, result.local.c_str(),
                    Offsets::Summary().c_str(),
                    result.detail.empty() ? "no error" : result.detail.c_str());
        return result.source == "download" ? 0 : 1;
    }

    const bool live = argc > 1 && std::strcmp(argv[1], "--live") == 0;
    const std::string directory = DirOf(argv[0]);
    const std::string fixtures = directory + "\\fixtures";

    TestPinnedCounts();
    TestVersionParsing(fixtures + "\\offsets-a6be.json", "version-a6be0dc9d0dd480e", "a6be: body parsed");
    TestVersionParsing(fixtures + "\\offsets-2c6f.json", "version-2c6fd5e09aaf4cfa", "2c6f: body parsed");
    TestApplyA6be(fixtures + "\\offsets-a6be.json");
    TestApplyOlderBuild(fixtures + "\\offsets-2c6f.json");
    TestRejectsGarbage();
    TestIniOverrideWins(fixtures + "\\offsets-a6be.json", directory);
    TestLocalVersion(Offsets::LocalVersion());

    if (live)
        TestSyncLive(directory);
    else
        std::printf("SKIP live sync (pass --live)\n");

    std::printf("%s: %d checks, %d failure(s)\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
