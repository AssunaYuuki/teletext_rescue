#include "release_update.h"
#include "json.h"
#include "version.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <memory>
#endif

namespace {
constexpr char releasePage[] = "https://github.com/AssunaYuuki/teletext_rescue/releases/";
constexpr size_t metadataLimit = 256 * 1024;
constexpr size_t installerLimit = 64 * 1024 * 1024;

std::string releaseNotes(std::string body, std::string version)
{
    std::replace(version.begin(), version.end(), '-', ' ');
    const std::string heading = "### What is new in ";
    const auto section = body.find(heading + version + "\n");
    const auto windowsSection = body.find(heading + version + "\r\n");
    const auto start = std::min(section, windowsSection);
    if (start != std::string::npos) {
        const auto firstLine = body.find('\n', start) + 1;
        body = body.substr(firstLine, body.find("\n" + heading, firstLine) - firstLine);
    }
    std::string text;
    size_t first = 0;
    while (first < body.size()) {
        const auto end = body.find('\n', first);
        auto line = body.substr(first, end - first);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto headingEnd = line.find_first_not_of('#');
        if (headingEnd != std::string::npos && headingEnd > 0 && line[headingEnd] == ' ')
            line.erase(0, headingEnd + 1);
        line.erase(std::remove(line.begin(), line.end(), '\x60'), line.end());
        for (size_t bold = line.find("**"); bold != std::string::npos; bold = line.find("**", bold))
            line.erase(bold, 2);
        if (text.size() + line.size() > 24000) break;
        if (!text.empty() || !line.empty()) text += line + "\n";
        if (end == std::string::npos) break;
        first = end + 1;
    }
    while (!text.empty() && text.back() == '\n') text.pop_back();
    return text;
}

bool versionParts(std::string_view text, std::array<int, 4> &parts)
{
    if (text.starts_with('v')) text.remove_prefix(1);
    for (size_t i = 0; i < 3; ++i) {
        if (text.empty()) return false;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), parts[i]);
        if (result.ec != std::errc{} || parts[i] < 0) return false;
        text.remove_prefix(result.ptr - text.data());
        if (text.empty()) return i >= 1;
        if (i == 2 || !text.starts_with('.')) {
            if (i == 0 || !(text.starts_with("-fix") || text.starts_with(" fix"))) return false;
            text.remove_prefix(4);
            parts[3] = 1;
            if (text.empty()) return true;
            const auto fix = std::from_chars(text.data(), text.data() + text.size(), parts[3]);
            return fix.ec == std::errc{} && fix.ptr == text.data() + text.size() && parts[3] >= 1;
        }
        text.remove_prefix(1);
    }
    return false;
}

std::string packageName(const std::string &tag, bool installer)
{
#ifdef _WIN32
    if (installer) return "TeletextRescue-Setup-" + tag + (sizeof(void*) == 4 ? "-x86.exe" : ".exe");
    return sizeof(void*) == 4 ? "TeletextRescue-windows-x86.zip" : "TeletextRescue-windows-x64.zip";
#elif defined(__APPLE__)
    return "TeletextRescue-macos-universal.tar.gz";
#elif defined(__aarch64__)
    return "TeletextRescue-linux-arm64.tar.gz";
#elif defined(__i386__)
    return "TeletextRescue-linux-x86.tar.gz";
#elif defined(__x86_64__)
    return "TeletextRescue-linux-x86_64.tar.gz";
#else
    return {};
#endif
}

#ifdef _WIN32
struct InternetClose {
    void operator()(void *handle) const { WinHttpCloseHandle(handle); }
};
using InternetHandle = std::unique_ptr<void, InternetClose>;

bool httpsRead(const wchar_t *host, const wchar_t *path, size_t limit, std::string &data,
               const std::function<bool(size_t)> &progress = {})
{
    InternetHandle session(WinHttpOpen(L"Teletext Rescue", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return false;
    WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 8000);
    InternetHandle connection(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) return false;
    InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return false;
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof redirects)) return false;
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return false;
    DWORD status = 0;
    DWORD length = sizeof status;
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX) || status != 200)
        return false;
    char buffer[16384];
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.get(), buffer, sizeof buffer, &count)) return false;
        if (!count) return true;
        if (count > limit - data.size()) return false;
        data.append(buffer, count);
        if (progress && !progress(data.size())) return false;
    }
}

std::string sha256(const std::string &data)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::array<unsigned char, 32> bytes{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    const bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
                    BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char *>(data.data())),
                                   static_cast<ULONG>(data.size()), 0) >= 0 &&
                    BCryptFinishHash(hash, bytes.data(), static_cast<ULONG>(bytes.size()), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return {};
    const char hex[] = "0123456789abcdef";
    std::string digest;
    for (unsigned char c : bytes) {
        digest += hex[c >> 4];
        digest += hex[c & 15];
    }
    return digest;
}
#endif
}

ReleaseUpdate parseReleaseUpdate(const std::string &json, const std::string &currentVersion, bool windowsInstaller)
{
    try {
        const Json root = Json::parse(json);
        ReleaseUpdate result;
        const auto tag = root.get_str("tag_name");
        std::array<int, 4> version{}, installed{};
        if (!tag.starts_with('v') || tag.size() > 30 || tag.find(' ') != std::string::npos ||
            !versionParts(tag, version) || !versionParts(currentVersion, installed) ||
            root.get_bool("draft") || root.get_bool("prerelease"))
            return result;
        if (version <= installed) {
            result.status = UpdateStatus::Current;
            return result;
        }

        result.status = UpdateStatus::Available;
        result.tag = tag;
        result.page = releasePage + std::string("tag/") + tag;
        result.notes = releaseNotes(root.get_str("body"), tag.substr(1));
        const std::string name = packageName(tag, windowsInstaller);
        const std::string expected = releasePage + std::string("download/") + tag + "/" + name;
        for (const auto &asset : root["assets"].a) {
            if (name.empty() || asset.get_str("name") != name || asset.get_str("browser_download_url") != expected ||
                asset.get_str("state") != "uploaded") continue;
            result.assetUrl = expected;
            const auto digest = asset.get_str("digest");
            const double size = asset.get_num("size");
            if (size > 0 && size <= installerLimit && digest.starts_with("sha256:") && digest.size() == 71 &&
                std::all_of(digest.begin() + 7, digest.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                })) {
                result.assetSize = static_cast<size_t>(size);
                if (static_cast<double>(result.assetSize) == size) result.sha256 = digest.substr(7);
            }
            break;
        }
        return result;
    } catch (const std::exception &) {
        return {};
    }
}

ReleaseUpdate checkReleaseUpdate(bool windowsInstaller)
{
    std::string metadata;
#ifdef _WIN32
    if (!httpsRead(L"api.github.com", L"/repos/AssunaYuuki/teletext_rescue/releases/latest", metadataLimit, metadata))
        return {};
#else
    FILE *pipe = popen("curl --fail --silent --proto '=https' --connect-timeout 5 --max-time 12 "
                       "https://api.github.com/repos/AssunaYuuki/teletext_rescue/releases/latest", "r");
    if (!pipe) return {};
    char buffer[8192];
    size_t count;
    while ((count = fread(buffer, 1, sizeof buffer, pipe)) != 0 && count <= metadataLimit - metadata.size())
        metadata.append(buffer, count);
    if (pclose(pipe) != 0 || count != 0) return {};
#endif
    return parseReleaseUpdate(metadata, TR_VERSION, windowsInstaller);
}

#ifdef _WIN32
bool saveReleaseInstaller(const ReleaseUpdate &release, std::wstring &path,
                          const std::function<bool(size_t)> &progress)
{
    if (release.status != UpdateStatus::Available || !release.assetSize || release.sha256.empty()) return false;
    const std::string expected = releasePage + std::string("download/") + release.tag + "/" + packageName(release.tag, true);
    if (release.assetUrl != expected) return false;
    constexpr size_t hostEnd = sizeof("https://github.com") - 1;
    const std::wstring request(expected.begin() + hostEnd, expected.end());
    std::string bytes;
    if (!httpsRead(L"github.com", request.c_str(), release.assetSize, bytes, progress) ||
        bytes.size() != release.assetSize || sha256(bytes) != release.sha256) return false;
    if (progress && !progress(bytes.size())) return false;

    wchar_t dir[MAX_PATH + 1], temporary[MAX_PATH + 1];
    const DWORD dirLength = GetTempPathW(MAX_PATH, dir);
    if (dirLength == 0 || dirLength >= MAX_PATH || !GetTempFileNameW(dir, L"TR", 0, temporary)) return false;
    std::wstring file = std::wstring(temporary) + L".exe";
    HANDLE output = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DeleteFileW(temporary);
    if (output == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(output, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                    written == bytes.size() && FlushFileBuffers(output);
    CloseHandle(output);
    if (!ok) { DeleteFileW(file.c_str()); return false; }
    path = std::move(file);
    return true;
}
#endif
