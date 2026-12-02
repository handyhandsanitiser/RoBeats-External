#pragma once

// Roblox offset refresh.
//
// theo's dumper publishes a JSON table per Roblox build at
//   https://offsets.imtheo.lol/<version>/offsets.json
// where <version> is the "version-xxxxxxxxxxxxxxxx" folder the client runs from.
//
// Sync() compares that build against the copy cached next to RoBeats.dll and
// downloads only when they differ (or when asked), then writes every field it
// publishes straight into the Offsets table. Fields theo reports as 0 are left
// alone: 0 there means "not derived", and the pinned value in Offsets.h is the
// better answer.
//
// No third-party dependencies: WinHTTP ships with Windows and the JSON is read
// by the small parser in OffsetUpdater.cpp.

#include <cstdint>
#include <string>

namespace Offsets {

struct SyncResult {
    std::string version;  // build the table now belongs to, e.g. version-a6be0dc9d0dd480e
    std::string local;    // build installed here, even when nothing was applied
    std::string source;   // "download", "cache", "pinned"
    std::string detail;   // last error / note; empty when nothing went wrong
    int applied = 0;      // entries written by the last ApplyJson
    int published = 0;    // entries theo can supply
    int pinned = 0;       // entries that stay local (not in theo's dump)
    bool fresh = false;   // the table matches the Roblox build found locally
};

// Folder holding the cache; normally the directory of RoBeats.dll.
void SetDirectory(const std::wstring& directory);
const std::wstring& Directory();

// Version of the local player install ("version-xxxxxxxxxxxxxxxx"). Empty when
// no install was found. Prefers the running RobloxPlayerBeta.exe, then the
// newest Versions folder that actually contains a player binary.
std::string LocalVersion();

// Pin detection to the client the DLL is actually reading. Several clients can
// run at once (a Fishstrap install next to the official one, or two accounts),
// and the offsets have to match the one being read, not whichever process the
// snapshot happens to list first. Pass 0 to go back to automatic detection.
void SetTargetPid(unsigned long pid);

// Diagnostic hook: pretend the local client is `version-…`. The tests use it to
// exercise the "build not published yet" fallback without installing an old
// client. Empty string restores real detection.
void SetVersionOverride(const std::string& version);

// Parses a theo offsets.json body and applies every field it publishes.
// Returns the number of table entries written.
int ApplyJson(const std::string& body, std::string* version = nullptr);

// "Roblox Version" from a theo offsets.json body, empty when absent.
std::string JsonVersion(const std::string& body);

// Makes the in-memory table match the local client. One small request when the
// build changed, none when the cache already matches. Never throws and never
// leaves the table worse than it was.
SyncResult Sync(bool force = false);

const SyncResult& LastSync();

// Single line for the UI: "version-… | download | 17/26 fields".
std::string Summary();

} // namespace Offsets
