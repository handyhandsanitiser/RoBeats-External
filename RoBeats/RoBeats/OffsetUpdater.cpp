// Auto-updating Roblox offsets.
//
// See OffsetUpdater.h for the contract. This file only depends on Windows
// (WinHTTP, ToolHelp) and the Offsets table itself, so it can be exercised by a
// console harness without touching memory.

#define NOMINMAX
#include "OffsetUpdater.h"
#include "Offsets.h"

#include <windows.h>
#include <winhttp.h>
#include <tlhelp32.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "winhttp.lib")

// Present from the 8.1 SDK up; older SDK headers still compile with the plain
// proxy mode, which is configured on every shipping Windows.
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace Offsets {
namespace {

// Endpoints are served from the host root: /roblox/version, /<build>/offsets.json.
// https://getvexor.fyi/auto-update is the human-readable page for the same data.
constexpr wchar_t kHost[] = L"getvexor.fyi";
constexpr DWORD kConnectTimeout = 3000;
constexpr DWORD kSendTimeout = 3000;
constexpr DWORD kReceiveTimeout = 6000;
constexpr size_t kMaxBody = 512 * 1024;

std::wstring g_directory;
SyncResult g_last;

std::string TrimSpace(const std::string& in) {
    size_t a = in.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    size_t b = in.find_last_not_of(" \t\r\n");
    return in.substr(a, b - a + 1);
}

std::wstring Widen(const std::string& in) {
    if (in.empty())
        return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, in.c_str(), (int)in.size(), nullptr, 0);
    std::wstring out(size > 0 ? size : 0, L'\0');
    if (size > 0)
        MultiByteToWideChar(CP_UTF8, 0, in.c_str(), (int)in.size(), out.data(), size);
    return out;
}

std::string Narrow(const std::wstring& in) {
    if (in.empty())
        return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, in.c_str(), (int)in.size(), nullptr, 0, nullptr, nullptr);
    std::string out(size > 0 ? size : 0, '\0');
    if (size > 0)
        WideCharToMultiByte(CP_UTF8, 0, in.c_str(), (int)in.size(), out.data(), size, nullptr, nullptr);
    return out;
}

// ---------------------------------------------------------------- WinHTTP ---

// One HTTPS GET. Returns false and fills `error` when the request never reached
// the service or the service answered something other than 200.
bool HttpGet(const std::wstring& path, std::string& out, std::string& error) {
    out.clear();

    HINTERNET session = WinHttpOpen(L"RoBeats-Offsets/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        session = WinHttpOpen(L"RoBeats-Offsets/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        error = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(session, kConnectTimeout, kConnectTimeout, kSendTimeout, kReceiveTimeout);

    auto close = [&](HINTERNET handle) {
        if (handle)
            WinHttpCloseHandle(handle);
    };

    HINTERNET connect = WinHttpConnect(session, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) {
        error = "WinHttpConnect failed";
        close(session);
        return false;
    }

    HINTERNET request = WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        error = "WinHttpOpenRequest failed";
        close(connect);
        close(session);
        return false;
    }

    bool ok = false;
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        error = "request failed (" + std::to_string(GetLastError()) + ")";
    }
    else {
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            error = "HTTP " + std::to_string(status);
        }
        else {
            ok = true;
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(request, &available) && available > 0) {
                if (out.size() + available > kMaxBody) {
                    ok = false;
                    error = "response too large";
                    break;
                }
                std::vector<char> buffer(available);
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), available, &read) || read == 0)
                    break;
                out.append(buffer.data(), read);
            }
            if (ok && out.empty()) {
                ok = false;
                error = "empty response";
            }
        }
    }

    close(request);
    close(connect);
    close(session);
    return ok;
}

// ------------------------------------------------------- version detection ---

// Roblox installs every build into its own %LOCALAPPDATA%\Roblox\Versions folder,
// so the build name is part of the path. Prefer the running player: that is the
// build the offsets actually have to match.
std::string VersionFromPath(const std::wstring& path) {
    size_t pos = path.find(L"version-");
    if (pos == std::wstring::npos)
        return {};
    size_t end = path.find_first_of(L"\\/", pos);
    std::wstring token = path.substr(pos, end == std::wstring::npos ? std::wstring::npos : end - pos);
    if (token.size() < 9)
        return {};
    return Narrow(token);
}

// Client the caller is attached to. Set before Sync() so detection cannot pick
// the other running copy.
static unsigned long g_targetPid = 0;
static std::string g_versionOverride;

std::string VersionFromPid(unsigned long pid) {
    if (!pid)
        return {};

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return {};

    wchar_t image[MAX_PATH]{};
    DWORD length = MAX_PATH;
    std::string found;
    if (QueryFullProcessImageNameW(process, 0, image, &length)) {
        const std::wstring path(image, length);
        const size_t slash = path.find_last_of(L"\\/");
        const std::wstring exe = slash == std::wstring::npos ? path : path.substr(slash + 1);
        // A stale pid can be reused by anything; only trust the player binary.
        if (_wcsicmp(exe.c_str(), L"RobloxPlayerBeta.exe") == 0)
            found = VersionFromPath(path);
    }
    CloseHandle(process);
    return found;
}

std::string VersionFromProcess() {
    const std::string targeted = VersionFromPid(g_targetPid);
    if (!targeted.empty())
        return targeted;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return {};

    std::string found;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"RobloxPlayerBeta.exe") != 0)
                continue;

            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process)
                continue;

            wchar_t image[MAX_PATH]{};
            DWORD length = MAX_PATH;
            if (QueryFullProcessImageNameW(process, 0, image, &length))
                found = VersionFromPath(image);
            CloseHandle(process);
            if (!found.empty())
                break;
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return found;
}

// Newest Versions\*\RobloxPlayerBeta.exe. Studio lives in the same tree, so the
// player binary is what is looked for, not just any folder.
std::string VersionFromInstall() {
    wchar_t localAppData[MAX_PATH]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH))
        return {};

    const std::wstring versions = std::wstring(localAppData) + L"\\Roblox\\Versions\\*";
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(versions.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return {};

    std::string best;
    ULONGLONG bestTime = 0;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            continue;
        if (data.cFileName[0] == L'.' && data.cFileName[1] == L'\0')
            continue;

        const std::wstring exe = std::wstring(localAppData) + L"\\Roblox\\Versions\\" + data.cFileName +
                                 L"\\RobloxPlayerBeta.exe";
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &info))
            continue;

        ULONGLONG stamp = ((ULONGLONG)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
        if (stamp < bestTime)
            continue;

        std::string version = VersionFromPath(std::wstring(L"\\") + data.cFileName + L"\\");
        if (version.empty())
            continue;
        best = version;
        bestTime = stamp;
    } while (FindNextFileW(find, &data));

    FindClose(find);
    return best;
}

// ------------------------------------------------------------------- file ----

std::wstring CachePath(const wchar_t* name) {
    std::wstring directory = Directory();
    if (directory.empty())
        directory = L".";
    return directory + L"\\" + name;
}

std::string ReadFileText(const std::wstring& path) {
    FILE* file = _wfopen(path.c_str(), L"rb");
    if (!file)
        return {};
    std::string text;
    char buffer[4096];
    size_t read = 0;
    while ((read = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, read);
        if (text.size() > kMaxBody)
            break;
    }
    fclose(file);
    return text;
}

bool WriteFileText(const std::wstring& path, const std::string& text) {
    const std::wstring temporary = path + L".tmp";
    FILE* file = _wfopen(temporary.c_str(), L"wb");
    if (!file)
        return false;
    const bool written = fwrite(text.data(), 1, text.size(), file) == text.size();
    fclose(file);
    if (!written) {
        _wremove(temporary.c_str());
        return false;
    }
    // Replace the old cache in one step so a crash mid-write cannot leave a
    // half-downloaded table behind.
    return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// ------------------------------------------------------------- JSON parser ---
//
// Deliberately small: the dump is objects, arrays, strings and integers. It
// still rejects malformed input instead of walking off the end of the buffer,
// because a truncated download must never be applied as offsets.

struct JsonValue {
    enum Type { Null, Bool, Number, String, Object, Array } type = Null;
    double number = 0.0;
    bool boolean = false;
    std::string text;
    std::vector<std::pair<std::string, JsonValue>> members;
    std::vector<JsonValue> items;

    const JsonValue* Find(const char* key) const {
        for (const auto& member : members)
            if (member.first == key)
                return &member.second;
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& source) : cursor(source.data()), end(source.data() + source.size()) {}

    bool Parse(JsonValue& out, std::string& error) {
        SkipSpace();
        if (!ParseValue(out, 0)) {
            error = message.empty() ? "malformed JSON" : message;
            return false;
        }
        SkipSpace();
        if (cursor != end) {
            error = "trailing data after JSON value";
            return false;
        }
        return true;
    }

private:
    const char* cursor;
    const char* end;
    std::string message;

    void SkipSpace() {
        while (cursor < end && (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n'))
            cursor++;
    }

    bool Fail(const char* why) {
        if (message.empty())
            message = why;
        return false;
    }

    bool ParseString(std::string& out) {
        if (cursor >= end || *cursor != '"')
            return Fail("expected string");
        cursor++;
        out.clear();
        while (cursor < end) {
            char c = *cursor++;
            if (c == '"')
                return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (cursor >= end)
                break;
            char escape = *cursor++;
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u':
                // Escape code: keep a placeholder. No offset key or version
                // string in the dump uses one.
                if (end - cursor < 4)
                    return Fail("bad \\u escape");
                cursor += 4;
                out.push_back('?');
                break;
            default:
                return Fail("bad escape");
            }
        }
        return Fail("unterminated string");
    }

    bool ParseValue(JsonValue& out, int depth) {
        if (depth > 32)
            return Fail("JSON nested too deep");
        SkipSpace();
        if (cursor >= end)
            return Fail("unexpected end of JSON");

        switch (*cursor) {
        case '{': {
            out.type = JsonValue::Object;
            cursor++;
            SkipSpace();
            if (cursor < end && *cursor == '}') {
                cursor++;
                return true;
            }
            while (true) {
                SkipSpace();
                std::string key;
                if (!ParseString(key))
                    return false;
                SkipSpace();
                if (cursor >= end || *cursor != ':')
                    return Fail("expected ':'");
                cursor++;
                JsonValue value;
                if (!ParseValue(value, depth + 1))
                    return false;
                out.members.emplace_back(std::move(key), std::move(value));
                SkipSpace();
                if (cursor < end && *cursor == ',') {
                    cursor++;
                    continue;
                }
                if (cursor < end && *cursor == '}') {
                    cursor++;
                    return true;
                }
                return Fail("expected ',' or '}'");
            }
        }
        case '[': {
            out.type = JsonValue::Array;
            cursor++;
            SkipSpace();
            if (cursor < end && *cursor == ']') {
                cursor++;
                return true;
            }
            while (true) {
                JsonValue value;
                if (!ParseValue(value, depth + 1))
                    return false;
                out.items.push_back(std::move(value));
                SkipSpace();
                if (cursor < end && *cursor == ',') {
                    cursor++;
                    continue;
                }
                if (cursor < end && *cursor == ']') {
                    cursor++;
                    return true;
                }
                return Fail("expected ',' or ']'");
            }
        }
        case '"':
            out.type = JsonValue::String;
            return ParseString(out.text);
        case 't':
            if ((size_t)(end - cursor) >= 4 && std::strncmp(cursor, "true", 4) == 0) {
                cursor += 4;
                out.type = JsonValue::Bool;
                out.boolean = true;
                return true;
            }
            return Fail("bad literal");
        case 'f':
            if ((size_t)(end - cursor) >= 5 && std::strncmp(cursor, "false", 5) == 0) {
                cursor += 5;
                out.type = JsonValue::Bool;
                return true;
            }
            return Fail("bad literal");
        case 'n':
            if ((size_t)(end - cursor) >= 4 && std::strncmp(cursor, "null", 4) == 0) {
                cursor += 4;
                out.type = JsonValue::Null;
                return true;
            }
            return Fail("bad literal");
        default: {
            char* stop = nullptr;
            const char* start = cursor;
            double value = std::strtod(start, &stop);
            if (stop == start)
                return Fail("bad number");
            cursor = stop;
            out.type = JsonValue::Number;
            out.number = value;
            return true;
        }
        }
    }
};

} // namespace

// --------------------------------------------------------------------- API ---

void SetTargetPid(unsigned long pid) {
    g_targetPid = pid;
}

void SetVersionOverride(const std::string& version) {
    g_versionOverride = version;
}

void SetDirectory(const std::wstring& directory) {
    g_directory = directory;
}

const std::wstring& Directory() {
    return g_directory;
}

std::string JsonVersion(const std::string& body) {
    JsonValue root;
    std::string error;
    if (!JsonParser(body).Parse(root, error))
        return {};
    const JsonValue* version = root.Find("Roblox Version");
    return version && version->type == JsonValue::String ? version->text : std::string{};
}

std::string LocalVersion() {
    wchar_t override_[64]{};
    if (GetEnvironmentVariableW(L"ROBEATS_ROBLOX_VERSION", override_, 64) > 0)
        return Narrow(override_);

    std::string version = VersionFromProcess();
    if (!version.empty())
        return version;
    return VersionFromInstall();
}

int ApplyJson(const std::string& body, std::string* version) {
    JsonValue root;
    std::string error;
    if (!JsonParser(body).Parse(root, error))
        return 0;

    if (version) {
        if (const JsonValue* parsed = root.Find("Roblox Version"); parsed && parsed->type == JsonValue::String)
            *version = parsed->text;
    }

    const JsonValue* offsets = root.Find("Offsets");
    if (!offsets || offsets->type != JsonValue::Object)
        return 0;

    int applied = 0;
    for (const Value& entry : Table()) {
        if (!entry.remote || !*entry.remote)
            continue;

        std::string remote(entry.remote);
        size_t dot = remote.find('.');
        if (dot == std::string::npos)
            continue;

        const JsonValue* group = offsets->Find(remote.substr(0, dot).c_str());
        if (!group || group->type != JsonValue::Object)
            continue;

        const JsonValue* field = group->Find(remote.substr(dot + 1).c_str());
        if (!field || field->type != JsonValue::Number)
            continue;

        const auto value = static_cast<uintptr_t>(static_cast<long long>(std::llround(field->number)));
        if (Set(entry.key, value))
            applied++;
    }
    return applied;
}

SyncResult Sync(bool force) {
    SyncResult result;
    result.published = PublishedCount();
    result.pinned = PinnedCount();

    const std::wstring jsonPath = CachePath(L"offsets.json");
    const std::wstring versionPath = CachePath(L"offsets.version");

    const std::string local = g_versionOverride.empty() ? LocalVersion() : g_versionOverride;
    result.local = local;
    const std::string cachedVersion = TrimSpace(ReadFileText(versionPath));
    std::string body = ReadFileText(jsonPath);
    const bool haveCache = !body.empty();

    std::string error;
    if (!force && haveCache && !local.empty() && cachedVersion == local) {
        result.source = "cache";
    }
    else {
        // The client on disk decides which dump we need; when there is no client
        // at all, fall back to whatever build the service says is live.
        std::string target = local;
        if (target.empty()) {
            std::string live;
            if (HttpGet(L"/roblox/version", live, error))
                target = TrimSpace(live);
        }

        std::string downloaded;
        std::string downloadError;
        if (!target.empty() &&
            HttpGet(L"/" + Widen(target) + L"/offsets.json", downloaded, downloadError)) {
            body = downloaded;
            result.source = "download";
            if (WriteFileText(jsonPath, body))
                WriteFileText(versionPath, target);
            else
                result.detail = "could not write offsets.json next to the DLL";
        }
        else if (!target.empty() && downloadError.rfind("HTTP 404", 0) == 0) {
            // Production clients take a build before theo's dumper has published
            // it, so the exact build 404s for a while. Use the build the service
            // calls live instead of leaving the table on the pinned defaults, and
            // say which one is in use.
            std::string live;
            std::string liveError;
            if (HttpGet(L"/roblox/version", live, liveError)) {
                live = TrimSpace(live);
                std::string retried;
                std::string retryError;
                if (!live.empty() && live != target &&
                    HttpGet(L"/" + Widen(live) + L"/offsets.json", retried, retryError)) {
                    body = retried;
                    result.source = "download";
                    result.detail = target + " is not published yet, using " + live;
                    if (WriteFileText(jsonPath, body)) {
                        WriteFileText(versionPath, live);
                    }
                    else {
                        result.detail = "could not write offsets.json next to the DLL";
                    }
                }
                else if (retryError.empty() && !live.empty()) {
                    downloadError = target + " is not published yet";
                }
            }
        }
        else if (target.empty() && error.empty()) {
            downloadError = "no Roblox install found";
        }

        if (result.source.empty()) {
            // Keep serving the last good table rather than dropping to defaults.
            result.source = haveCache ? "cache" : "pinned";
            result.detail = downloadError.empty() ? error : downloadError;
        }
    }

    if (!body.empty()) {
        std::string appliedVersion;
        result.applied = ApplyJson(body, &appliedVersion);
        if (!appliedVersion.empty())
            result.version = appliedVersion;

        // Leave a readable copy of exactly what the table now holds. `offsets.ini`
        // is the input; this file is the result, so a stale field is obvious.
        if (result.source == "download")
            Save(CachePath(L"offsets.current.ini").c_str());
    }
    else {
        result.source = "pinned";
        if (result.detail.empty())
            result.detail = "no offsets cached yet";
    }

    if (!local.empty() && !result.version.empty())
        result.fresh = local == result.version;

    g_last = result;
    return g_last;
}

const SyncResult& LastSync() {
    return g_last;
}

std::string Summary() {
    const SyncResult& status = g_last;
    if (status.version.empty() && status.source.empty())
        return "not fetched yet";

    // Name the installed build even when no table could be applied: "unknown
    // build" tells nobody anything when the client version is known.
    std::string text;
    if (!status.version.empty())
        text += status.version;
    else if (!status.local.empty())
        text += status.local + " (no table)";
    else
        text += "unknown build";
    text += " | ";
    text += status.source.empty() ? std::string("-") : status.source;
    text += " | ";
    text += std::to_string(status.applied) + "/" + std::to_string(PublishedCount()) + " fields";
    return text;
}

} // namespace Offsets
