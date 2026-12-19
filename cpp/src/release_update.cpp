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
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>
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

bool versionParts(std::string_view text, std::array<int, 5> &parts)
{
    parts.fill(0);
    if (text.starts_with('v')) text.remove_prefix(1);
    for (size_t i = 0; i < 4; ++i) {
        if (text.empty()) return false;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), parts[i]);
        if (result.ec != std::errc{} || parts[i] < 0) return false;
        text.remove_prefix(result.ptr - text.data());
        if (text.empty()) return i >= 1;
        if (i == 3 || !text.starts_with('.')) {
            if (i == 0 || !(text.starts_with("-fix") || text.starts_with(" fix"))) return false;
            text.remove_prefix(4);
            parts[4] = 1;
            if (text.empty()) return true;
            const auto fix = std::from_chars(text.data(), text.data() + text.size(), parts[4]);
            return fix.ec == std::errc{} && fix.ptr == text.data() + text.size() && parts[4] >= 1;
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
        std::array<int, 5> version{}, installed{};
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
namespace {
constexpr size_t portableUnpackedLimit = 128 * 1024 * 1024;
constexpr size_t portableFileLimit = 64 * 1024 * 1024;
constexpr size_t portableMaxFiles = 256;

uint16_t rd16(const uint8_t *p)
{
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

uint32_t rd32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

uint32_t zipCrc32(const uint8_t *data, size_t len)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

struct BitReader {
    const uint8_t *data = nullptr;
    size_t len = 0, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool ok = true;

    uint32_t bits(int n)
    {
        while (cnt < n) {
            if (pos >= len) { ok = false; return 0; }
            buf |= uint32_t(data[pos++]) << cnt;
            cnt += 8;
        }
        const uint32_t v = buf & ((1u << n) - 1u);
        buf >>= n;
        cnt -= n;
        return v;
    }

    void align()
    {
        buf = 0;
        cnt = 0;
    }
};

struct HuffTable {
    static constexpr int MAXBITS = 15;
    int count[MAXBITS + 1]{};
    int sym[320]{};

    bool build(const int *lengths, int n)
    {
        std::fill(std::begin(count), std::end(count), 0);
        for (int i = 0; i < n; ++i) {
            if (lengths[i] < 0 || lengths[i] > MAXBITS) return false;
            if (lengths[i] > 0) count[lengths[i]]++;
        }
        int left = 1;
        for (int len = 1; len <= MAXBITS; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        int offs[MAXBITS + 1]{};
        for (int len = 1; len < MAXBITS; ++len) offs[len + 1] = offs[len] + count[len];
        for (int i = 0; i < n; ++i)
            if (lengths[i] > 0) sym[offs[lengths[i]]++] = i;
        return true;
    }

    int decode(BitReader &br) const
    {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MAXBITS; ++len) {
            code |= int(br.bits(1));
            if (!br.ok) return -1;
            const int c = count[len];
            if (code - c < first) return sym[index + (code - first)];
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

bool inflateRaw(const uint8_t *src, size_t srcLen, std::vector<uint8_t> &out, size_t expectedLen)
{
    static constexpr int lenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static constexpr int lenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static constexpr int distBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static constexpr int distExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static constexpr int clOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};

    out.clear();
    out.reserve(expectedLen);
    BitReader br{src, srcLen};

    for (;;) {
        const uint32_t bfinal = br.bits(1);
        const uint32_t btype = br.bits(2);
        if (!br.ok) return false;

        if (btype == 0) {
            br.align();
            if (br.pos + 4 > br.len) return false;
            const uint16_t len = rd16(br.data + br.pos);
            const uint16_t nlen = rd16(br.data + br.pos + 2);
            br.pos += 4;
            if ((len ^ 0xFFFFu) != nlen || br.pos + len > br.len || out.size() + len > expectedLen) return false;
            out.insert(out.end(), br.data + br.pos, br.data + br.pos + len);
            br.pos += len;
        } else if (btype == 1 || btype == 2) {
            HuffTable litHuff, distHuff;
            if (btype == 1) {
                int ll[288], dl[30];
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                for (int i = 0; i < 30; ++i) dl[i] = 5;
                if (!litHuff.build(ll, 288) || !distHuff.build(dl, 30)) return false;
            } else {
                const int hlit = int(br.bits(5)) + 257;
                const int hdist = int(br.bits(5)) + 1;
                const int hclen = int(br.bits(4)) + 4;
                if (!br.ok || hlit > 286 || hdist > 30) return false;
                int cl[19]{};
                for (int i = 0; i < hclen; ++i) cl[clOrder[i]] = int(br.bits(3));
                if (!br.ok) return false;
                HuffTable clHuff;
                if (!clHuff.build(cl, 19)) return false;
                int lens[316]{};
                const int total = hlit + hdist;
                for (int i = 0; i < total;) {
                    const int s = clHuff.decode(br);
                    if (s < 0) return false;
                    if (s < 16) {
                        lens[i++] = s;
                    } else {
                        int val = 0, rep = 0;
                        if (s == 16) {
                            if (i == 0) return false;
                            val = lens[i - 1];
                            rep = 3 + int(br.bits(2));
                        } else if (s == 17) {
                            rep = 3 + int(br.bits(3));
                        } else if (s == 18) {
                            rep = 11 + int(br.bits(7));
                        } else return false;
                        if (!br.ok || i + rep > total) return false;
                        while (rep--) lens[i++] = val;
                    }
                }
                if (!litHuff.build(lens, hlit) || !distHuff.build(lens + hlit, hdist)) return false;
            }

            for (;;) {
                const int sym = litHuff.decode(br);
                if (sym < 0) return false;
                if (sym < 256) {
                    if (out.size() >= expectedLen) return false;
                    out.push_back(uint8_t(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    const int lc = sym - 257;
                    if (lc < 0 || lc >= 29) return false;
                    const size_t length = size_t(lenBase[lc]) + size_t(br.bits(lenExtra[lc]));
                    const int dc = distHuff.decode(br);
                    if (!br.ok || dc < 0 || dc >= 30) return false;
                    const size_t dist = size_t(distBase[dc]) + size_t(br.bits(distExtra[dc]));
                    if (!br.ok || dist == 0 || dist > out.size() || out.size() + length > expectedLen) return false;
                    for (size_t k = 0; k < length; ++k) out.push_back(out[out.size() - dist]);
                }
            }
        } else {
            return false;
        }
        if (bfinal) break;
    }
    return out.size() == expectedLen;
}

struct ZipEntry {
    std::string relPath;
    std::vector<uint8_t> data;
};

bool isSafeZipPath(std::string &path)
{
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos) return false;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const auto part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == "..") return false;
        for (unsigned char c : part)
            if (c < 0x20 || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*') return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

std::wstring utf8ToWide(const std::string &s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

bool iequalsAscii(const std::string &a, const char *b)
{
    size_t i = 0;
    for (; i < a.size() && b[i]; ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if ((ca >= 'A' && ca <= 'Z' ? ca + 32 : ca) != (cb >= 'A' && cb <= 'Z' ? cb + 32 : cb)) return false;
    }
    return i == a.size() && b[i] == '\0';
}

bool extractZip(const std::vector<uint8_t> &zip, std::vector<ZipEntry> &entries)
{
    if (zip.size() < 22) return false;
    const size_t minOff = zip.size() > 65557 ? zip.size() - 65557 : 0;
    size_t eocd = std::string::npos;
    for (size_t i = zip.size() - 22;; --i) {
        if (rd32(&zip[i]) == 0x06054B50u && i + 22 + rd16(&zip[i + 20]) == zip.size()) {
            eocd = i;
            break;
        }
        if (i == minOff) break;
    }
    if (eocd == std::string::npos) return false;

    const uint16_t diskNo = rd16(&zip[eocd + 4]);
    const uint16_t cdDisk = rd16(&zip[eocd + 6]);
    const uint16_t count = rd16(&zip[eocd + 10]);
    const uint32_t cdSize = rd32(&zip[eocd + 12]);
    const uint32_t cdOff = rd32(&zip[eocd + 16]);
    if (diskNo != 0 || cdDisk != 0 || count == 0 || count > portableMaxFiles ||
        size_t(cdOff) + size_t(cdSize) > eocd) return false;

    entries.clear();
    size_t pos = cdOff;
    size_t totalUnpacked = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 46 > size_t(cdOff) + size_t(cdSize) || rd32(&zip[pos]) != 0x02014B50u) return false;
        const uint16_t flags = rd16(&zip[pos + 8]);
        const uint16_t method = rd16(&zip[pos + 10]);
        const uint32_t crc = rd32(&zip[pos + 16]);
        const uint32_t compSize = rd32(&zip[pos + 20]);
        const uint32_t uncompSize = rd32(&zip[pos + 24]);
        const uint16_t nameLen = rd16(&zip[pos + 28]);
        const uint16_t extraLen = rd16(&zip[pos + 30]);
        const uint16_t commentLen = rd16(&zip[pos + 32]);
        const uint32_t localOff = rd32(&zip[pos + 42]);
        if (pos + 46 + nameLen + extraLen + commentLen > size_t(cdOff) + size_t(cdSize)) return false;

        std::string name(reinterpret_cast<const char *>(&zip[pos + 46]), nameLen);
        pos += 46 + nameLen + extraLen + commentLen;
        if (!name.empty() && (name.back() == '/' || name.back() == '\\')) continue;
        if ((flags & 1u) != 0 || !isSafeZipPath(name)) return false;
        if (uncompSize > portableFileLimit || totalUnpacked + uncompSize > portableUnpackedLimit) return false;

        if (size_t(localOff) + 30 > zip.size() || rd32(&zip[localOff]) != 0x04034B50u) return false;
        const uint16_t lfNameLen = rd16(&zip[localOff + 26]);
        const uint16_t lfExtraLen = rd16(&zip[localOff + 28]);
        const size_t dataOff = size_t(localOff) + 30 + lfNameLen + lfExtraLen;
        if (dataOff + compSize > zip.size()) return false;

        ZipEntry entry;
        entry.relPath = std::move(name);
        if (method == 0) {
            if (compSize != uncompSize) return false;
            entry.data.assign(&zip[dataOff], &zip[dataOff + compSize]);
        } else if (method == 8) {
            if (!inflateRaw(&zip[dataOff], compSize, entry.data, uncompSize)) return false;
        } else {
            return false;
        }
        if (zipCrc32(entry.data.data(), entry.data.size()) != crc) return false;
        totalUnpacked += entry.data.size();
        entries.push_back(std::move(entry));
    }

    if (entries.empty()) return false;
    // Strip a single common top-level directory (e.g. "Teletext Rescue 1.7.6/")
    const size_t firstSlash = entries[0].relPath.find('/');
    if (firstSlash != std::string::npos) {
        const std::string prefix = entries[0].relPath.substr(0, firstSlash + 1);
        const bool allShare = std::all_of(entries.begin(), entries.end(), [&](const ZipEntry &e) {
            return e.relPath.size() > prefix.size() && e.relPath.compare(0, prefix.size(), prefix) == 0;
        });
        if (allShare) {
            for (auto &e : entries) e.relPath.erase(0, prefix.size());
        }
    }
    return true;
}

bool writeAllFile(const std::filesystem::path &dst, const void *data, size_t size)
{
    HANDLE h = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const auto *p = static_cast<const uint8_t *>(data);
    size_t rem = size;
    bool ok = true;
    while (rem > 0) {
        const DWORD chunk = rem > 0x40000000u ? 0x40000000u : DWORD(rem);
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written != chunk) { ok = false; break; }
        p += chunk;
        rem -= chunk;
    }
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) DeleteFileW(dst.c_str());
    return ok;
}

bool readAllFile(const std::wstring &path, std::vector<uint8_t> &out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > static_cast<LONGLONG>(installerLimit)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t off = 0;
    bool ok = true;
    while (off < out.size()) {
        const DWORD chunk = (out.size() - off) > 0x40000000u ? 0x40000000u : DWORD(out.size() - off);
        DWORD got = 0;
        if (!ReadFile(h, out.data() + off, chunk, &got, nullptr) || got == 0) { ok = false; break; }
        off += got;
    }
    CloseHandle(h);
    return ok && off == out.size();
}
} // namespace

bool saveReleasePackage(const ReleaseUpdate &release, bool installer, std::wstring &path,
                        const std::function<bool(size_t)> &progress)
{
    if (release.status != UpdateStatus::Available || !release.assetSize || release.sha256.empty()) return false;
    const std::string expected = releasePage + std::string("download/") + release.tag + "/" + packageName(release.tag, installer);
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
    std::wstring file = std::wstring(temporary) + (installer ? L".exe" : L".zip");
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

bool saveReleaseInstaller(const ReleaseUpdate &release, std::wstring &path,
                          const std::function<bool(size_t)> &progress)
{
    return saveReleasePackage(release, true, path, progress);
}

bool applyPortableUpdate(const std::wstring &zipPath, std::string &error)
{
    namespace fs = std::filesystem;
    error.clear();

    std::vector<uint8_t> zipBytes;
    std::vector<ZipEntry> entries;
    if (!readAllFile(zipPath, zipBytes) || !extractZip(zipBytes, entries)) {
        error = "Could not unpack the downloaded archive.";
        return false;
    }

    int mainExeIdx = -1;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (iequalsAscii(entries[i].relPath, "Teletext Rescue.exe") ||
            iequalsAscii(entries[i].relPath, "TeletextRescue.exe")) {
            mainExeIdx = int(i);
            break;
        }
    }
    if (mainExeIdx < 0) {
        error = "The downloaded archive does not contain Teletext Rescue.";
        return false;
    }

    wchar_t moduleBuf[32768];
    const DWORD modLen = GetModuleFileNameW(nullptr, moduleBuf, DWORD(std::size(moduleBuf)));
    if (modLen == 0 || modLen >= std::size(moduleBuf)) {
        error = "Could not determine the application folder.";
        return false;
    }
    const fs::path currentExe(moduleBuf);
    const fs::path appDir = currentExe.parent_path();
    const std::wstring currentExeName = currentExe.filename().wstring();

    // Stage extracted files inside the application folder so moves are atomic on the same volume
    // and write permission is verified before touching any existing file.
    const DWORD pid = GetCurrentProcessId();
    const fs::path stageDir = appDir / (L".tr_update_" + std::to_wstring(pid));
    std::error_code ec;
    fs::remove_all(stageDir, ec);
    if (!CreateDirectoryW(stageDir.c_str(), nullptr)) {
        error = "Cannot write to the application folder. Move the portable folder to a writable location or update manually.";
        return false;
    }
    SetFileAttributesW(stageDir.c_str(), FILE_ATTRIBUTE_HIDDEN);

    struct PlannedFile {
        fs::path staged;
        fs::path target;
        bool isMainExe = false;
    };
    std::vector<PlannedFile> plan;
    plan.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        const bool isMain = (int(i) == mainExeIdx);
        const fs::path rel = isMain ? fs::path(currentExeName) : fs::path(utf8ToWide(entries[i].relPath));
        if (rel.empty()) {
            fs::remove_all(stageDir, ec);
            error = "The downloaded archive contains an invalid file name.";
            return false;
        }
        const fs::path staged = stageDir / rel;
        fs::create_directories(staged.parent_path(), ec);
        if (ec || !writeAllFile(staged, entries[i].data.data(), entries[i].data.size())) {
            fs::remove_all(stageDir, ec);
            error = "Could not write the unpacked update files.";
            return false;
        }
        plan.push_back({staged, appDir / rel, isMain});
    }

    struct Swapped {
        fs::path target;
        fs::path backup;
        bool hadOriginal = false;
    };
    std::vector<Swapped> swapped;
    swapped.reserve(plan.size());

    auto rollback = [&] {
        for (auto it = swapped.rbegin(); it != swapped.rend(); ++it) {
            DeleteFileW(it->target.c_str());
            if (it->hadOriginal) MoveFileExW(it->backup.c_str(), it->target.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        fs::remove_all(stageDir, ec);
    };

    for (const auto &item : plan) {
        fs::create_directories(item.target.parent_path(), ec);
        Swapped s;
        s.target = item.target;
        const DWORD attrs = GetFileAttributesW(item.target.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            s.hadOriginal = true;
            s.backup = item.isMainExe
                ? fs::path(item.target.wstring() + L".old")
                : fs::path(item.target.wstring() + L".tr_old");
            DeleteFileW(s.backup.c_str());
            if (GetFileAttributesW(s.backup.c_str()) != INVALID_FILE_ATTRIBUTES)
                s.backup = fs::path(item.target.wstring() + L".old." + std::to_wstring(pid));
            if (!MoveFileExW(item.target.c_str(), s.backup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                rollback();
                error = "Could not replace an existing file in the application folder. Close any running tools from this folder and try again.";
                return false;
            }
        }
        if (!MoveFileExW(item.staged.c_str(), item.target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            if (s.hadOriginal) MoveFileExW(s.backup.c_str(), item.target.c_str(), MOVEFILE_REPLACE_EXISTING);
            rollback();
            error = "Could not install the unpacked update files.";
            return false;
        }
        swapped.push_back(std::move(s));
    }

    fs::remove_all(stageDir, ec);
    for (const auto &s : swapped) {
        if (!s.hadOriginal) continue;
        if (!DeleteFileW(s.backup.c_str()))
            MoveFileExW(s.backup.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }

    std::wstring cmd = L"\"" + currentExe.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(currentExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, appDir.c_str(), &si, &pi)) {
        error = "Update installed, but the new version could not be restarted automatically. Please start Teletext Rescue again.";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void cleanupOldExecutable()
{
    wchar_t moduleBuf[32768];
    const DWORD modLen = GetModuleFileNameW(nullptr, moduleBuf, DWORD(std::size(moduleBuf)));
    if (modLen == 0 || modLen >= std::size(moduleBuf)) return;
    const std::wstring exePath(moduleBuf);
    const std::filesystem::path dir = std::filesystem::path(exePath).parent_path();

    std::vector<std::wstring> leftover;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((exePath + L".old*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                leftover.push_back((dir / fd.cFileName).wstring());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (leftover.empty()) return;

    std::vector<std::wstring> retry;
    for (const auto &p : leftover) {
        if (!DeleteFileW(p.c_str())) retry.push_back(p);
    }
    if (!retry.empty()) {
        std::thread([files = std::move(retry)] {
            for (int attempt = 0; attempt < 30; ++attempt) {
                Sleep(150);
                bool anyLeft = false;
                for (const auto &p : files) {
                    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(p.c_str()))
                        anyLeft = true;
                }
                if (!anyLeft) break;
            }
        }).detach();
    }
}
#endif
