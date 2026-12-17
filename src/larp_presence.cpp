#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include "discord_presence.h"
#include "gameplay_activity.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using vexar::DiscordPresence;
using vexar::GameplayActivity;
using vexar::GameplayState;
using vexar::PublishResult;
using vexar::Region;

// The official Grand Theft Auto VI application on Discord. Its activity opens the real game page.
constexpr std::uint64_t officialApplicationId = 1445160676522856458;
// The cover application from the LeonidaCord project, with its cover and cover2 artwork keys.
constexpr std::uint64_t coverApplicationId = 1580938487501168728;
constexpr char defaultArtworkKey[] = "cover";
constexpr std::uint64_t unixEpochFileTime = 116444736000000000;
constexpr std::uint64_t fileTimeTicksPerSecond = 10000000;
constexpr DWORD processAccess = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
constexpr auto runnerStartupTimeout = 20s;
constexpr auto publishTimeout = 10s;
constexpr auto retryInterval = 5s;
constexpr auto refreshInterval = 15s;
constexpr auto detailsUpdateInterval = 5s;

// The supported game runners, one for each port. Matching is by process name, so any install folder works.
constexpr std::wstring_view defaultTargets[] = {L"MiniXS.exe", L"vodka.exe", L"larp.exe", L"victory-amd.exe"};

struct CloseWinHandle {
    void operator()(HANDLE handle) const {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }
};

using WinHandle = std::unique_ptr<void, CloseWinHandle>;

struct LocalArguments {
    void operator()(wchar_t** argv) const {
        LocalFree(argv);
    }
};

struct Runner {
    WinHandle process;
    DWORD pid;
    std::uint64_t created;
};

struct Settings {
    std::uint64_t appId = officialApplicationId;
    std::string artworkKey = defaultArtworkKey;
    bool gameplayText = false;
};

struct WatchTarget {
    std::filesystem::path expected;
    bool nameOnly;
};

struct UnmapGameplay {
    void operator()(LONG64* view) const { UnmapViewOfFile(view); }
};

using GameplayView = std::unique_ptr<LONG64, UnmapGameplay>;

void record(std::ostream& log, std::string_view message) {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    log << std::format("{:%FT%T}Z {}\n", now, message) << std::flush;
}

const char* appLabel(std::uint64_t appId) {
    return appId == officialApplicationId ? "official GTA VI app" : "cover app";
}

std::string_view trimIniWhitespace(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

Settings readSettings(const std::filesystem::path& directory, std::ostream& log) {
    std::ifstream config(directory / "VexarDiscordPortVI.ini");
    Settings settings;
    for (std::string line; std::getline(config, line);) {
        std::string_view entry = line;
        if (entry.starts_with("\xEF\xBB\xBF")) {
            entry.remove_prefix(3);
        }
        entry = entry.substr(0, entry.find_first_of(";#"));
        const auto separator = entry.find('=');
        if (separator == std::string_view::npos) {
            continue;
        }
        const auto key = trimIniWhitespace(entry.substr(0, separator));
        const auto value = trimIniWhitespace(entry.substr(separator + 1));
        if (key == "image") {
            settings.artworkKey = value;
        } else if (key == "text") {
            settings.gameplayText = value == "on";
        } else if (key == "app") {
            const bool cover = value == "cover" || value == "leonidacord";
            settings.appId = cover ? coverApplicationId : officialApplicationId;
        }
    }

    if (settings.artworkKey != defaultArtworkKey && settings.artworkKey != "cover2") {
        record(log, "Invalid image in VexarDiscordPortVI.ini. Using cover.");
        settings.artworkKey = defaultArtworkKey;
    }
    // The artwork keys belong to the cover app. The official game app has its own icon.
    if (settings.appId == officialApplicationId) {
        settings.artworkKey.clear();
    }
    return settings;
}

bool parsePositiveInteger(const wchar_t* text, std::uint64_t& value) {
    const std::wstring_view digits(text);
    if (digits.empty() || digits.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        return false;
    }

    errno = 0;
    value = std::wcstoull(text, nullptr, 10);
    return errno != ERANGE && value > 0;
}

std::uint64_t creationTime(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        return 0;
    }

    return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

std::optional<std::filesystem::path> imagePath(HANDLE process) {
    std::wstring image(32768, L'\0');
    auto size = static_cast<DWORD>(image.size());
    if (!QueryFullProcessImageNameW(process, 0, image.data(), &size)) {
        return std::nullopt;
    }

    image.resize(size);
    return std::filesystem::path(image);
}

bool hasExpectedImage(HANDLE process, const std::filesystem::path& expected) {
    const auto image = imagePath(process);
    if (!image) {
        return false;
    }

    std::error_code error;
    const auto actual = std::filesystem::canonical(*image, error);
    return !error && CompareStringOrdinal(actual.c_str(), -1, expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool matchesTarget(const std::filesystem::path& image, const WatchTarget& target) {
    if (target.nameOnly) {
        return CompareStringOrdinal(image.filename().c_str(), -1, target.expected.c_str(), -1, TRUE) == CSTR_EQUAL;
    }

    std::error_code error;
    const auto actual = std::filesystem::canonical(image, error);
    return !error && CompareStringOrdinal(actual.c_str(), -1, target.expected.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<Runner> findRunner(DWORD launcherId, std::uint64_t launcherCreated,
                                 const std::filesystem::path& expected) {
    WinHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL found = Process32FirstW(snapshot.get(), &entry); found;
         found = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ParentProcessID != launcherId || _wcsicmp(entry.szExeFile, L"larp.exe") != 0) {
            continue;
        }

        WinHandle process(OpenProcess(processAccess, FALSE, entry.th32ProcessID));
        if (!process || !hasExpectedImage(process.get(), expected)) {
            continue;
        }

        const auto created = creationTime(process.get());
        if (created >= launcherCreated && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) {
            return Runner{std::move(process), entry.th32ProcessID, created};
        }
    }

    return std::nullopt;
}

std::optional<Runner> findLiveProcess(const std::vector<WatchTarget>& targets) {
    WinHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    const auto self = GetCurrentProcessId();
    std::optional<Runner> newest;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL found = Process32FirstW(snapshot.get(), &entry); found;
         found = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ProcessID == self) {
            continue;
        }

        bool possible = false;
        for (const auto& target : targets) {
            if (!target.nameOnly || _wcsicmp(entry.szExeFile, target.expected.c_str()) == 0) {
                possible = true;
                break;
            }
        }
        if (!possible) {
            continue;
        }

        WinHandle process(OpenProcess(processAccess, FALSE, entry.th32ProcessID));
        if (!process) {
            continue;
        }

        const auto created = creationTime(process.get());
        if (created == 0 || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) {
            continue;
        }
        if (newest && created <= newest->created) {
            continue;
        }

        const auto image = imagePath(process.get());
        if (!image) {
            continue;
        }
        const auto matches = std::any_of(targets.begin(), targets.end(), [&](const WatchTarget& target) {
            return matchesTarget(*image, target);
        });
        if (!matches) {
            continue;
        }

        newest = Runner{std::move(process), entry.th32ProcessID, created};
    }

    return newest;
}

std::optional<Runner> waitForRunner(HANDLE launcher, DWORD launcherId,
                                   std::uint64_t launcherCreated,
                                   const std::filesystem::path& expected) {
    const auto deadline = Clock::now() + runnerStartupTimeout;
    while (Clock::now() < deadline && WaitForSingleObject(launcher, 0) == WAIT_TIMEOUT) {
        if (auto runner = findRunner(launcherId, launcherCreated, expected)) {
            return runner;
        }
        WaitForSingleObject(launcher, 150);
    }
    return std::nullopt;
}

std::string gameplayDetails(GameplayActivity activity) {
    std::string_view movement;
    switch (activity.state) {
    case GameplayState::OnFoot: movement = "On foot"; break;
    case GameplayState::Walking: movement = "Walking"; break;
    case GameplayState::Running: movement = "Running"; break;
    case GameplayState::Driving: movement = "Driving"; break;
    case GameplayState::Passenger: movement = "Riding as a passenger"; break;
    case GameplayState::Swimming: movement = "Swimming"; break;
    case GameplayState::Motorcycling: movement = "Riding a motorcycle"; break;
    case GameplayState::Cycling: movement = "Cycling"; break;
    case GameplayState::Boating: movement = "Boating"; break;
    case GameplayState::Flying: movement = "Flying"; break;
    case GameplayState::InAircraft: movement = "In an aircraft"; break;
    case GameplayState::Loading: return "Loading";
    case GameplayState::Cutscene: return "In a cutscene";
    default: return {};
    }

    switch (activity.region) {
    case Region::ViceCity: return std::format("{} in Vice City", movement);
    case Region::ViceBeachOrKeys: return std::format("{} near Vice Beach / the Keys", movement);
    case Region::SouthCoast: return std::format("{} on the South Coast", movement);
    case Region::PortGellhorn: return std::format("{} in Port Gellhorn", movement);
    case Region::Highlands: return std::format("{} in the Leonida Highlands", movement);
    default: return std::string(movement);
    }
}

// Errors that mean Discord is not ready yet. They do not prove the app is rejected.
bool isTransientFailure(std::string_view reason) {
    return reason == "Discord is not running or refused the connection." ||
           reason.find("logged out") != std::string_view::npos;
}

void followSession(const Runner& runner, const Settings& settings, std::ostream& log) {
    const auto start = (runner.created - unixEpochFileTime) / fileTimeTicksPerSecond;
    std::string runnerName = "runner";
    if (const auto image = imagePath(runner.process.get())) {
        const auto filename = image->filename().wstring();
        runnerName.assign(filename.begin(), filename.end());
    }
    record(log, std::format("Attached to runner PID {} ({}). Session start: {}.", runner.pid, runnerName, start));

    WinHandle gameplayMapping;
    GameplayView gameplay;
    if (settings.gameplayText) {
        wchar_t name[64];
        vexar::gameplayMappingName(name, runner.pid);
        const auto mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                                0, sizeof(LONG64), name);
        const auto mappingError = GetLastError();
        gameplayMapping.reset(mapping);
        if (gameplayMapping && mappingError != ERROR_ALREADY_EXISTS) {
            gameplay.reset(static_cast<LONG64*>(MapViewOfFile(gameplayMapping.get(), FILE_MAP_WRITE,
                                                               0, 0, sizeof(LONG64))));
        }
    }

    std::unique_ptr<DiscordPresence> presence;
    std::shared_ptr<const PublishResult> pending;
    auto nextAction = Clock::now();
    auto nextDetailsUpdate = nextAction;
    GameplayActivity sentActivity;
    bool published = false;
    bool retrying = false;
    std::uint64_t activeAppId = settings.appId;
    std::string activeArtwork = settings.artworkKey;

    while (WaitForSingleObject(runner.process.get(), 0) == WAIT_TIMEOUT) {
        if (presence) {
            presence->poll();
        }
        const auto now = Clock::now();

        if (pending && (pending->state != PublishResult::State::Pending || now >= nextAction)) {
            if (pending->state == PublishResult::State::Published) {
                if (!published) {
                    record(log, std::format("Discord acknowledged Rich Presence. App: {}.", appLabel(activeAppId)));
                }
                published = true;
                retrying = false;
                nextAction = now + refreshInterval;
            } else {
                const auto reason = pending->error.empty()
                    ? "Discord did not acknowledge the activity"
                    : pending->error;
                presence.reset();
                if (activeAppId == officialApplicationId && !isTransientFailure(reason)) {
                    activeAppId = coverApplicationId;
                    activeArtwork = defaultArtworkKey;
                    record(log, std::format("Official GTA VI app error: {}. Falling back to cover app with cover artwork.", reason));
                    nextAction = now;
                } else {
                    if (!retrying) {
                        record(log, std::format("Discord RPC unavailable. Retrying. {}", reason));
                    }
                    nextAction = now + retryInterval;
                }
                published = false;
                retrying = true;
            }
            pending.reset();
        }

        const auto activity = vexar::readGameplay(gameplay.get());
        const bool updateDetails = published && activity != sentActivity && now >= nextDetailsUpdate;
        if (!pending && (now >= nextAction || updateDetails)) {
            if (!presence) {
                presence = std::make_unique<DiscordPresence>(activeAppId, activeArtwork, start);
            }
            pending = presence->publish(gameplayDetails(activity));
            sentActivity = activity;
            nextDetailsUpdate = now + detailsUpdateInterval;
            nextAction = now + publishTimeout;
        }

        if (WaitForSingleObject(runner.process.get(), 100) != WAIT_TIMEOUT) {
            break;
        }
    }

    if (presence) {
        presence->clear();
        const auto deadline = Clock::now() + 1s;
        while (Clock::now() < deadline) {
            presence->poll();
            std::this_thread::sleep_for(50ms);
        }
    }

    record(log, "Runner session ended. Discord activity released.");
}

int watch(const std::vector<std::wstring>& names, const std::filesystem::path& directory,
          std::ostream& log) {
    std::vector<WatchTarget> targets;
    for (const auto& name : names) {
        const std::filesystem::path target(name);
        if (target.empty()) {
            continue;
        }

        // A bare file name follows that process name wherever the port is installed.
        WatchTarget candidate{target.filename(), !target.has_parent_path()};
        if (!candidate.nameOnly) {
            std::error_code error;
            candidate.expected = std::filesystem::canonical(target, error);
            if (error) {
                record(log, std::format("Skipping unavailable runner path: {}.", target.string()));
                continue;
            }
        }

        const bool duplicate = std::any_of(targets.begin(), targets.end(), [&](const WatchTarget& existing) {
            return existing.nameOnly == candidate.nameOnly &&
                   CompareStringOrdinal(existing.expected.c_str(), -1, candidate.expected.c_str(), -1, TRUE) == CSTR_EQUAL;
        });
        if (!duplicate) {
            targets.push_back(std::move(candidate));
        }
    }

    if (targets.empty()) {
        record(log, "No runner process to watch.");
        return 2;
    }

    std::string targetList;
    for (const auto& target : targets) {
        if (!targetList.empty()) {
            targetList += ", ";
        }
        targetList += target.expected.string();
    }

    const auto settings = readSettings(directory, log);
    record(log, std::format("Watching for {}. Discord: {}.", targetList, appLabel(settings.appId)));

    const auto mutexName = L"Local\\VexarDiscordPortVI-" + std::to_wstring(coverApplicationId);
    while (true) {
        auto runner = findLiveProcess(targets);
        while (!runner) {
            Sleep(500);
            runner = findLiveProcess(targets);
        }

        WinHandle instance(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
        if (!instance) {
            record(log, "The session guard could not be created.");
            return 1;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            // A companion that just updated itself may still be exiting. Wait briefly for it.
            bool acquired = false;
            for (int attempt = 0; attempt < 30; ++attempt) {
                Sleep(100);
                instance.reset(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
                if (instance && GetLastError() != ERROR_ALREADY_EXISTS) {
                    acquired = true;
                    break;
                }
            }
            if (!acquired) {
                record(log, "Presence is already managed by another companion.");
                return 0;
            }
        }

        followSession(*runner, settings, log);
        record(log, "Waiting for the game to start again.");
    }
}

int run(wchar_t** argv, std::ostream& log) {
    std::uint64_t launcherId = 0;
    std::uint64_t launcherCreated = 0;
    if (!parsePositiveInteger(argv[1], launcherId) || launcherId > std::numeric_limits<DWORD>::max() ||
        !parsePositiveInteger(argv[2], launcherCreated) || launcherCreated < unixEpochFileTime) {
        record(log, "Invalid launcher process identity.");
        return 2;
    }

    std::error_code pathError;
    const std::filesystem::path runnerPath(argv[3]);
    const auto expected = std::filesystem::canonical(runnerPath, pathError);
    if (pathError) {
        record(log, "Configured Larp executable is unavailable.");
        return 2;
    }

    const auto parentId = static_cast<DWORD>(launcherId);
    WinHandle launcher(OpenProcess(processAccess, FALSE, parentId));
    if (!launcher || creationTime(launcher.get()) != launcherCreated) {
        record(log, "The original Larp launcher process is unavailable.");
        return 1;
    }

    auto runner = waitForRunner(launcher.get(), parentId, launcherCreated, expected);
    if (!runner) {
        record(log, "Matching Larp runner did not start before the launcher exited or the wait expired.");
        return 1;
    }

    const auto mutexName = L"Local\\VexarDiscordPortVI-" + std::to_wstring(coverApplicationId);
    WinHandle instance(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
    const auto mutexError = GetLastError();
    if (!instance || mutexError == ERROR_ALREADY_EXISTS) {
        record(log, "Presence is already managed or the session guard could not be created.");
        return instance ? 0 : 1;
    }

    const auto settings = readSettings(runnerPath.parent_path().parent_path(), log);
    record(log, std::format("Discord: {}.", appLabel(settings.appId)));
    followSession(*runner, settings, log);
    return 0;
}

constexpr wchar_t appMutexName[] = L"Local\\VexarDiscordPortVI-App";
constexpr wchar_t updateUrl[] =
    L"https://github.com/aliabdolalinezhad-boop/Vexar-DiscordPort-VI/releases/latest/download/VexarDiscordPortVI.exe";
constexpr wchar_t popupClassName[] = L"VexarDiscordPortVIPopup";
constexpr UINT wmUpdateStatus = WM_APP + 1;
constexpr int idIcon = 201;
constexpr int idHeading = 202;
constexpr int idVersion = 203;
constexpr int idBody = 204;
constexpr int idStatus = 205;
constexpr int idUpdate = 206;
constexpr int idClose = 207;

#ifndef VEXAR_VERSION
#define VEXAR_VERSION "0.0.0"
#endif

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

HANDLE g_instanceMutex = nullptr;
std::filesystem::path g_selfExe;
bool g_alreadyRunning = false;

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::filesystem::path currentExePath() {
    std::wstring buffer(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    buffer.resize(size);
    return std::filesystem::path(buffer);
}

bool fetchLatestVersion(std::wstring& version, std::wstring& error) {
    constexpr wchar_t apiUrl[] =
        L"https://api.github.com/repos/aliabdolalinezhad-boop/Vexar-DiscordPort-VI/releases/latest";
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t object[1024]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host) - 1);
    parts.lpszUrlPath = object;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(object) - 1);
    if (!WinHttpCrackUrl(apiUrl, 0, 0, &parts)) {
        error = L"the update address is not valid";
        return false;
    }

    HINTERNET rawSession = WinHttpOpen(L"VexarDiscordPortVI", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!rawSession) {
        rawSession = WinHttpOpen(L"VexarDiscordPortVI", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!rawSession) {
        error = L"could not reach GitHub";
        return false;
    }
    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> session(rawSession, WinHttpCloseHandle);
    WinHttpSetTimeouts(session.get(), 10000, 12000, 15000, 20000);
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> connection(
        WinHttpConnect(session.get(), host, parts.nPort, 0), WinHttpCloseHandle);
    if (!connection) {
        error = L"could not connect to GitHub";
        return false;
    }

    const DWORD requestFlags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> request(
        WinHttpOpenRequest(connection.get(), L"GET", object, nullptr, WINHTTP_NO_REFERER,
                           WINHTTP_DEFAULT_ACCEPT_TYPES, requestFlags),
        WinHttpCloseHandle);
    if (!request) {
        error = L"could not reach GitHub";
        return false;
    }
    WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    WinHttpAddRequestHeaders(request.get(), L"User-Agent: VexarDiscordPortVI", static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    WinHttpAddRequestHeaders(request.get(), L"Accept: application/vnd.github+json", static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        error = L"could not check GitHub";
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        error = L"GitHub returned HTTP " + std::to_wstring(status);
        return false;
    }

    std::string body;
    std::vector<char> chunk(16384);
    for (;;) {
        DWORD received = 0;
        if (!WinHttpReadData(request.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &received)) {
            error = L"could not read the GitHub response";
            return false;
        }
        if (received == 0) {
            break;
        }
        body.append(chunk.data(), received);
        if (body.size() > 1024 * 1024) {
            error = L"the GitHub response is too large";
            return false;
        }
    }

    const auto key = body.find("\"tag_name\"");
    const auto colon = key == std::string::npos ? std::string::npos : body.find(':', key + 10);
    const auto openQuote = colon == std::string::npos ? std::string::npos : body.find('"', colon + 1);
    const auto closeQuote = openQuote == std::string::npos ? std::string::npos : body.find('"', openQuote + 1);
    if (closeQuote == std::string::npos) {
        error = L"GitHub did not return a version number";
        return false;
    }
    std::string tag = body.substr(openQuote + 1, closeQuote - openQuote - 1);
    if (!tag.empty() && (tag.front() == 'v' || tag.front() == 'V')) {
        tag.erase(tag.begin());
    }
    if (tag.empty()) {
        error = L"GitHub did not return a version number";
        return false;
    }
    version = widen(tag);
    return true;
}

std::vector<int> versionParts(std::wstring_view text) {
    std::vector<int> parts;
    int value = 0;
    bool digits = false;
    for (wchar_t ch : text) {
        if (ch >= L'0' && ch <= L'9') {
            value = value * 10 + (ch - L'0');
            digits = true;
        } else if (ch == L'.') {
            parts.push_back(digits ? value : 0);
            value = 0;
            digits = false;
        } else {
            break;
        }
    }
    parts.push_back(digits ? value : 0);
    return parts;
}

bool isNewerVersion(std::wstring_view latest, std::wstring_view current) {
    const auto left = versionParts(latest);
    const auto right = versionParts(current);
    const auto count = std::max(left.size(), right.size());
    for (size_t index = 0; index < count; ++index) {
        const int leftValue = index < left.size() ? left[index] : 0;
        const int rightValue = index < right.size() ? right[index] : 0;
        if (leftValue != rightValue) {
            return leftValue > rightValue;
        }
    }
    return false;
}

bool downloadLatestExe(const std::filesystem::path& destination, std::wstring& error) {
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256]{};
    wchar_t object[1024]{};
    parts.lpszHostName = host;
    parts.dwHostNameLength = static_cast<DWORD>(std::size(host) - 1);
    parts.lpszUrlPath = object;
    parts.dwUrlPathLength = static_cast<DWORD>(std::size(object) - 1);
    if (!WinHttpCrackUrl(updateUrl, 0, 0, &parts)) {
        error = L"the update address is not valid";
        return false;
    }

    HINTERNET rawSession = WinHttpOpen(L"VexarDiscordPortVI", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!rawSession) {
        rawSession = WinHttpOpen(L"VexarDiscordPortVI", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!rawSession) {
        error = L"could not reach GitHub";
        return false;
    }
    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> session(rawSession, WinHttpCloseHandle);
    WinHttpSetTimeouts(session.get(), 10000, 12000, 15000, 30000);
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> connection(
        WinHttpConnect(session.get(), host, parts.nPort, 0), WinHttpCloseHandle);
    if (!connection) {
        error = L"could not connect to GitHub";
        return false;
    }

    const DWORD requestFlags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    std::unique_ptr<void, decltype(&WinHttpCloseHandle)> request(
        WinHttpOpenRequest(connection.get(), L"GET", object, nullptr, WINHTTP_NO_REFERER,
                           WINHTTP_DEFAULT_ACCEPT_TYPES, requestFlags),
        WinHttpCloseHandle);
    if (!request) {
        error = L"could not reach GitHub";
        return false;
    }
    WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    WinHttpAddRequestHeaders(request.get(), L"User-Agent: VexarDiscordPortVI", static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        error = L"could not download from GitHub";
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        error = L"GitHub returned HTTP " + std::to_wstring(status);
        return false;
    }

    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = L"could not write the update file";
        return false;
    }
    std::vector<char> chunk(65536);
    std::uint64_t total = 0;
    for (;;) {
        DWORD received = 0;
        if (!WinHttpReadData(request.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &received)) {
            error = L"the download was interrupted";
            return false;
        }
        if (received == 0) {
            break;
        }
        output.write(chunk.data(), static_cast<std::streamsize>(received));
        if (!output) {
            error = L"could not save the update file";
            return false;
        }
        total += received;
        if (total > 64ULL * 1024 * 1024) {
            error = L"the update file is too large";
            return false;
        }
    }
    output.close();
    if (!output) {
        error = L"could not save the update file";
        return false;
    }
    if (total < 1024) {
        error = L"the update file is empty";
        return false;
    }
    std::ifstream check(destination, std::ios::binary);
    char header[2]{};
    check.read(header, 2);
    if (check.gcount() != 2 || header[0] != 'M' || header[1] != 'Z') {
        error = L"the update file is not a Windows program";
        return false;
    }
    return true;
}

bool filesEqual(const std::filesystem::path& first, const std::filesystem::path& second) {
    std::error_code firstError;
    std::error_code secondError;
    const auto firstSize = std::filesystem::file_size(first, firstError);
    const auto secondSize = std::filesystem::file_size(second, secondError);
    if (firstError || secondError || firstSize != secondSize) {
        return false;
    }
    std::ifstream left(first, std::ios::binary);
    std::ifstream right(second, std::ios::binary);
    if (!left || !right) {
        return false;
    }
    std::vector<char> leftBlock(65536);
    std::vector<char> rightBlock(65536);
    for (;;) {
        left.read(leftBlock.data(), static_cast<std::streamsize>(leftBlock.size()));
        right.read(rightBlock.data(), static_cast<std::streamsize>(rightBlock.size()));
        const auto count = left.gcount();
        if (count != right.gcount() || std::memcmp(leftBlock.data(), rightBlock.data(), static_cast<size_t>(count)) != 0) {
            return false;
        }
        if (count == 0) {
            return true;
        }
    }
}

void stopOtherInstances(const std::filesystem::path& exePath) {
    std::error_code expectedError;
    const auto expected = std::filesystem::weakly_canonical(exePath, expectedError);
    if (expectedError) {
        return;
    }
    const auto self = GetCurrentProcessId();
    WinHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot || snapshot.get() == INVALID_HANDLE_VALUE) {
        return;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL found = Process32FirstW(snapshot.get(), &entry); found;
         found = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ProcessID == self || _wcsicmp(entry.szExeFile, expected.filename().c_str()) != 0) {
            continue;
        }
        WinHandle process(OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                      FALSE, entry.th32ProcessID));
        if (!process) {
            continue;
        }
        const auto image = imagePath(process.get());
        if (!image) {
            continue;
        }
        std::error_code imageError;
        const auto actual = std::filesystem::weakly_canonical(*image, imageError);
        if (imageError || CompareStringOrdinal(actual.c_str(), -1, expected.c_str(), -1, TRUE) != CSTR_EQUAL) {
            continue;
        }
        TerminateProcess(process.get(), 0);
        WaitForSingleObject(process.get(), 2000);
    }
}

struct UpdateMessage {
    std::wstring text;
    bool enableUpdate;
};

void postUpdateStatus(HWND window, std::wstring text, bool enableUpdate) {
    auto* message = new UpdateMessage{std::move(text), enableUpdate};
    if (!PostMessageW(window, wmUpdateStatus, 0, reinterpret_cast<LPARAM>(message))) {
        delete message;
    }
}

void updateWorker(HWND window, const std::filesystem::path& selfExe) {
    wchar_t tempDirectory[MAX_PATH]{};
    const DWORD tempLength = GetTempPathW(MAX_PATH, tempDirectory);
    if (tempLength == 0 || tempLength >= MAX_PATH) {
        postUpdateStatus(window, L"Update failed: no temp folder available.", true);
        return;
    }
    const std::filesystem::path tempFile =
        std::filesystem::path(tempDirectory) /
        (L"VexarDiscordPortVI-update-" + std::to_wstring(GetCurrentProcessId()) + L".exe");
    postUpdateStatus(window, L"Checking GitHub for the latest version...", false);
    std::wstring error;
    std::wstring latestVersion;
    if (!fetchLatestVersion(latestVersion, error)) {
        postUpdateStatus(window, L"Update failed: " + error + L".", true);
        return;
    }
    if (!isNewerVersion(latestVersion, widen(VEXAR_VERSION))) {
        postUpdateStatus(window, L"You already have the latest version (v" + widen(VEXAR_VERSION) + L").", true);
        return;
    }
    postUpdateStatus(window, L"Version v" + latestVersion + L" is available. Downloading...", false);
    if (!downloadLatestExe(tempFile, error)) {
        DeleteFileW(tempFile.c_str());
        postUpdateStatus(window, L"Update failed: " + error + L".", true);
        return;
    }
    if (filesEqual(tempFile, selfExe)) {
        DeleteFileW(tempFile.c_str());
        postUpdateStatus(window, L"You already have the latest version (v" + widen(VEXAR_VERSION) + L").", true);
        return;
    }
    postUpdateStatus(window, L"Installing version v" + latestVersion + L"...", false);
    std::filesystem::path oldExe = selfExe;
    oldExe += L".old";
    DeleteFileW(oldExe.c_str());
    if (!MoveFileExW(selfExe.c_str(), oldExe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tempFile.c_str());
        postUpdateStatus(window, L"Update failed: could not replace the app file.", true);
        return;
    }
    if (!MoveFileExW(tempFile.c_str(), selfExe.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(oldExe.c_str(), selfExe.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(tempFile.c_str());
        postUpdateStatus(window, L"Update failed: could not install the new version.", true);
        return;
    }
    stopOtherInstances(selfExe);
    if (g_instanceMutex) {
        CloseHandle(g_instanceMutex);
        g_instanceMutex = nullptr;
    }
    std::wstring command = L"\"" + selfExe.wstring() + L"\" --watch";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const auto workingDirectory = selfExe.parent_path().wstring();
    if (!CreateProcessW(selfExe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        workingDirectory.c_str(), &startup, &process)) {
        postUpdateStatus(window, L"Update installed. Start the app again to use it.", true);
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    postUpdateStatus(window, L"Updated to v" + latestVersion + L". Restarting...", false);
    Sleep(300);
    ExitProcess(0);
}

LRESULT CALLBACK popupWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    static HFONT headingFont = nullptr;
    static HFONT bodyFont = nullptr;
    static HFONT smallFont = nullptr;
    static HICON popupIcon = nullptr;
    switch (message) {
    case WM_CREATE: {
        popupIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1),
                                                  IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR));
        headingFont = CreateFontW(-21, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        bodyFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        smallFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window, GWLP_HINSTANCE));
        auto addControl = [&](const wchar_t* className, const wchar_t* text, DWORD style, int x, int y, int width,
                              int height, int id, HFONT font) {
            HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style, x, y, width,
                                           height, window,
                                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (control && font) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            }
            return control;
        };
        const std::wstring version = widen(VEXAR_VERSION);
        HWND iconControl = addControl(L"STATIC", L"", SS_ICON, 24, 22, 48, 48, idIcon, nullptr);
        if (iconControl && popupIcon) {
            SendMessageW(iconControl, STM_SETICON, reinterpret_cast<WPARAM>(popupIcon), 0);
        }
        addControl(L"STATIC", g_alreadyRunning ? L"Already running" : L"Installed successfully", SS_LEFT,
                   86, 20, 320, 30, idHeading, headingFont);
        addControl(L"STATIC", (L"Vexar DiscordPort VI v" + version).c_str(), SS_LEFT,
                   86, 52, 320, 20, idVersion, bodyFont);
        const std::wstring body = g_alreadyRunning
            ? L"Vexar DiscordPort VI is already active in the background.\nYou can close this window."
            : L"Vexar DiscordPort VI is active in the background.\nStart the game from MiniXS, VODKA, LarpCity or VIctory Bogdy to show it on Discord.\nYou can close this window. The companion keeps running.";
        addControl(L"STATIC", body.c_str(), SS_LEFT, 24, 88, 386, 62, idBody, bodyFont);
        addControl(L"STATIC", L"Click the update button to get the newest version from GitHub.", SS_LEFT,
                   24, 152, 386, 20, idStatus, smallFont);
        addControl(L"BUTTON", L"Update from GitHub", BS_PUSHBUTTON | WS_TABSTOP, 124, 182, 192, 30,
                   idUpdate, bodyFont);
        addControl(L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, 326, 182, 80, 30,
                   idClose, bodyFont);
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (id == idUpdate) {
            EnableWindow(GetDlgItem(window, idUpdate), FALSE);
            SetDlgItemTextW(window, idStatus, L"Checking GitHub for the latest version...");
            const auto self = g_selfExe;
            std::thread([window, self]() { updateWorker(window, self); }).detach();
        } else if (id == idClose) {
            DestroyWindow(window);
        }
        return 0;
    }
    case wmUpdateStatus: {
        std::unique_ptr<UpdateMessage> update(reinterpret_cast<UpdateMessage*>(lParam));
        if (update) {
            SetDlgItemTextW(window, idStatus, update->text.c_str());
            EnableWindow(GetDlgItem(window, idUpdate), update->enableUpdate ? TRUE : FALSE);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC deviceContext = reinterpret_cast<HDC>(wParam);
        SetBkMode(deviceContext, TRANSPARENT);
        const HWND control = reinterpret_cast<HWND>(lParam);
        if (control == GetDlgItem(window, idStatus) || control == GetDlgItem(window, idVersion)) {
            SetTextColor(deviceContext, RGB(96, 96, 96));
        } else {
            SetTextColor(deviceContext, RGB(20, 20, 20));
        }
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (headingFont) DeleteObject(headingFont);
        if (bodyFont) DeleteObject(bodyFont);
        if (smallFont) DeleteObject(smallFont);
        if (popupIcon) DestroyIcon(popupIcon);
        headingFont = nullptr;
        bodyFont = nullptr;
        smallFont = nullptr;
        popupIcon = nullptr;
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wParam, lParam);
    }
}

int showPopup(HINSTANCE instance) {
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = popupWindowProc;
    windowClass.hInstance = instance;
    windowClass.hIcon = static_cast<HICON>(
        LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    windowClass.hIconSm = windowClass.hIcon;
    windowClass.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    windowClass.lpszClassName = popupClassName;
    RegisterClassExW(&windowClass);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    RECT rect{0, 0, 438, 234};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&rect, style, FALSE, 0);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    const int x = workArea.left + ((workArea.right - workArea.left) - width) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - height) / 2;
    HWND window = CreateWindowExW(0, popupClassName, L"Vexar DiscordPort VI", style, x, y, width, height,
                                  nullptr, nullptr, instance, nullptr);
    if (!window) {
        return 1;
    }
    ShowWindow(window, SW_SHOWNORMAL);
    UpdateWindow(window);
    SetForegroundWindow(window);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    std::unique_ptr<wchar_t*, LocalArguments> argv(CommandLineToArgvW(GetCommandLineW(), &argc));
    const auto selfExe = currentExePath();
    const auto directory = selfExe.parent_path();

    // Remove the previous executable left behind by an in-place update.
    std::filesystem::path oldExe = selfExe;
    oldExe += L".old";
    DeleteFileW(oldExe.c_str());

    std::ofstream log(directory / "VexarDiscordPortVI.log", std::ios::app);
    try {
        if (argv && argc >= 2 && std::wstring_view(argv.get()[1]) == L"--watch") {
            std::vector<std::wstring> targets;
            for (int index = 2; index < argc; ++index) {
                targets.emplace_back(argv.get()[index]);
            }
            if (targets.empty()) {
                for (const auto name : defaultTargets) {
                    targets.emplace_back(name);
                }
            }
            g_instanceMutex = CreateMutexW(nullptr, FALSE, appMutexName);
            if (g_instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
                record(log, "Another companion is already running.");
                CloseHandle(g_instanceMutex);
                g_instanceMutex = nullptr;
                return 0;
            }
            return watch(targets, directory, log);
        }
        if (argv && argc >= 2) {
            if (argc != 4) {
                return 2;
            }
            return run(argv.get(), log);
        }

        // A plain double-click starts the companion and shows the status window with the GitHub updater.
        std::vector<std::wstring> targets;
        for (const auto name : defaultTargets) {
            targets.emplace_back(name);
        }
        g_instanceMutex = CreateMutexW(nullptr, FALSE, appMutexName);
        g_alreadyRunning = g_instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS;
        if (g_alreadyRunning) {
            CloseHandle(g_instanceMutex);
            g_instanceMutex = nullptr;
        }
        g_selfExe = selfExe;
        std::thread watcher;
        if (!g_alreadyRunning) {
            watcher = std::thread([targets = std::move(targets), directory, &log]() {
                try {
                    watch(targets, directory, log);
                } catch (const std::exception& error) {
                    record(log, std::format("Presence stopped: {}", error.what()));
                }
            });
        } else {
            record(log, "Companion is already running. Showing the status window.");
        }
        const int result = showPopup(instance);
        if (watcher.joinable()) {
            watcher.join();
        }
        return result;
    } catch (const std::exception& error) {
        record(log, std::format("Presence stopped: {}", error.what()));
        return 1;
    }
}
