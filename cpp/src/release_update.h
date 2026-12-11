#pragma once

#include <cstddef>
#include <functional>
#include <string>

enum class UpdateStatus { Failed, Current, Available };

struct ReleaseUpdate {
    UpdateStatus status = UpdateStatus::Failed;
    std::string tag;
    std::string page;
    std::string notes;
    std::string assetUrl;
    std::string sha256;
    size_t assetSize = 0;
};

ReleaseUpdate parseReleaseUpdate(const std::string &json, const std::string &currentVersion, bool windowsInstaller);
ReleaseUpdate checkReleaseUpdate(bool windowsInstaller = false);

#ifdef _WIN32
bool saveReleaseInstaller(const ReleaseUpdate &release, std::wstring &path,
                          const std::function<bool(size_t)> &progress = {});
bool saveReleasePackage(const ReleaseUpdate &release, bool installer, std::wstring &path,
                        const std::function<bool(size_t)> &progress = {});
bool applyPortableUpdate(const std::wstring &zipPath, std::string &error);
void cleanupOldExecutable();
#endif
