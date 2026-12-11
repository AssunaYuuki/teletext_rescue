#include "gui_app.h"
#include "release_update.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <shellapi.h>
#include <thread>

namespace ui {
namespace {

constexpr int kInstall = 210, kLater = 211;
constexpr UINT_PTR kAnimation = 1;
HWND updateWindow = nullptr;

struct SetupDownload {
    std::atomic<size_t> bytes{0};
    std::atomic<bool> cancelled{false}, done{false};
    std::wstring path;
    ~SetupDownload() { if (!path.empty()) DeleteFileW(path.c_str()); }
};

struct ReleaseWin : Window {
    ReleaseUpdate release;
    std::shared_ptr<SetupDownload> download;
    HWND notes = nullptr, install = nullptr, later = nullptr;
    ULONGLONG opened = 0;
    bool portable = false, ready = false, installing = false;

    void start_download()
    {
        download = std::make_shared<SetupDownload>();
        std::thread([state = download, update = release, installer = !portable] {
            std::wstring path;
            if (saveReleasePackage(update, installer, path, [state](size_t bytes) {
                state->bytes = bytes;
                return !state->cancelled;
            })) state->path = std::move(path);
            state->done = true;
        }).detach();
    }

    void launch()
    {
        if (installing) return;
        if (!download || (download->done && download->path.empty())) {
            const auto &url = portable && !release.assetUrl.empty() ? release.assetUrl : release.page;
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", W(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32) {
                ask(hwnd, "Updates", "Could not open the browser.", MB_ICONERROR);
                return;
            }
        } else {
            if (!ready) return;
            if (portable) {
                installing = true;
                EnableWindow(install, FALSE);
                EnableWindow(later, FALSE);
                InvalidateRect(hwnd, nullptr, FALSE);
                UpdateWindow(hwnd);
                HCURSOR prevCursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                std::string error;
                const bool ok = applyPortableUpdate(download->path, error);
                SetCursor(prevCursor);
                if (!ok) {
                    installing = false;
                    EnableWindow(install, TRUE);
                    EnableWindow(later, TRUE);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    ask(hwnd, "Updates", error.empty() ? "Could not apply the portable update." : error, MB_ICONERROR);
                    return;
                }
                HWND ownerWnd = GetWindow(hwnd, GW_OWNER);
                DestroyWindow(hwnd);
                if (ownerWnd) PostMessageW(ownerWnd, WM_CLOSE, 0, 0);
                return;
            }
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof info;
            info.fMask = SEE_MASK_NOCLOSEPROCESS;
            info.hwnd = hwnd;
            info.lpFile = download->path.c_str();
            info.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&info)) {
                ask(hwnd, "Updates", "Could not start the verified installer.", MB_ICONERROR);
                return;
            }
            if (info.hProcess) std::thread([handle = info.hProcess, state = download] {
                WaitForSingleObject(handle, INFINITE);
                CloseHandle(handle);
            }).detach();
        }
        DestroyWindow(hwnd);
    }

    void draw(HDC dc, RECT rc)
    {
        const int p = S(hwnd, 24);
        const int right = rc.right - p;
        const auto elapsed = GetTickCount64() - opened;
        const int x = p + S(hwnd, 16);
        RECT banner{p, S(hwnd, 15), right, S(hwnd, 100)};
        fill(dc, banner, PANEL);
        fill(dc, {banner.left, banner.top, banner.left + S(hwnd, 3), banner.bottom}, ACCENT);
        text_out(dc, x, S(hwnd, 31), "Teletext Rescue " + release.tag.substr(1), FG, font(hwnd, 22, true));
        text_out(dc, x, S(hwnd, 70), "A new version is available from GitHub Releases", MUTED, font(hwnd, 10));

        std::string status = portable ? "Download the package for this computer" : "Open the release on GitHub";
        const bool active = download && !download->done;
        if (installing) {
            status = "Unpacking and installing update\xE2\x80\xA6";
        } else if (download) {
            const auto bytes = download->bytes.load();
            if (active) {
                status = bytes == release.assetSize
                    ? (portable ? "Verifying the package\xE2\x80\xA6" : "Verifying the installer\xE2\x80\xA6")
                    : fmt("Downloading  \xC2\xB7  %.1f of %.1f MiB", bytes / 1048576.0, release.assetSize / 1048576.0);
            } else status = ready ? "Download complete  \xC2\xB7  SHA-256 verified" : "The download failed. Open the release on GitHub.";
        }
        text_out(dc, p, S(hwnd, 116), status, ready ? ACCENT2 : MUTED, font(hwnd, 10));

        if (download) {
            const RECT track{p, S(hwnd, 142), right, S(hwnd, 149)};
            fill(dc, track, LINE);
            const int width = std::max(0L, track.right - track.left);
            const int done = static_cast<int>(width * (download->bytes.load() / static_cast<double>(release.assetSize)));
            if (done > 0) fill(dc, {track.left, track.top, track.left + done, track.bottom}, ACCENT);
            if (active && width > 0) {
                const int band = S(hwnd, 105);
                const int head = track.left - band + static_cast<int>(elapsed % 1400) * (width + band) / 1400;
                for (int i = 0; i < 8; ++i) {
                    const LONG a = std::max(track.left, LONG(head + i * band / 8));
                    const LONG b = std::min(track.right, LONG(head + (i + 1) * band / 8));
                    if (a < b) fill(dc, {a, track.top, b, track.bottom}, RGB(128 + i * 15, 72 + i * 15, 18 + i * 10));
                }
            }
        }
        text_out(dc, p, S(hwnd, 168), "What's new", FG, font(hwnd, 12, true));
    }

    LRESULT proc(UINT m, WPARAM w, LPARAM l) override
    {
        switch (m) {
        case WM_CREATE: {
            dark_window(hwnd);
            opened = GetTickCount64();
            notes = edit(hwnd, 0, "", ES_READONLY | ES_MULTILINE | WS_VSCROLL | ES_AUTOVSCROLL);
            SetWindowLongPtrW(notes, GWL_STYLE, GetWindowLongPtrW(notes, GWL_STYLE) & ~ES_AUTOHSCROLL);
            set_text(notes, release.notes.empty() ? "No release notes were published." : replace_all(release.notes, "\n", "\r\n"));
            install = button(hwnd, kInstall, portable && !release.assetUrl.empty() ? "Download package" : "Open release", BTN_ACCENT);
            later = button(hwnd, kLater, "Later");
            if (!release.sha256.empty() && !release.assetUrl.empty()) {
                set_text(install, portable ? "Update && restart" : "Install update");
                EnableWindow(install, FALSE);
                start_download();
                SetTimer(hwnd, kAnimation, 40, nullptr);
            }
            return 0;
        }
        case WM_SIZE: {
            const int p = S(hwnd, 24);
            const int height = HIWORD(l), width = LOWORD(l);
            const int bottom = height - S(hwnd, 58);
            MoveWindow(notes, p, S(hwnd, 197), std::max(0, width - 2*p), std::max(0, bottom - S(hwnd, 210)), TRUE);
            MoveWindow(later, width - p - S(hwnd, 265), bottom, S(hwnd, 100), S(hwnd, 34), TRUE);
            MoveWindow(install, width - p - S(hwnd, 153), bottom, S(hwnd, 153), S(hwnd, 34), TRUE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HDC buffer = CreateCompatibleDC(dc);
            HBITMAP bitmap = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HGDIOBJ previous = bitmap && buffer ? SelectObject(buffer, bitmap) : nullptr;
            HDC target = previous ? buffer : dc;
            fill(target, rc, BG);
            draw(target, rc);
            if (previous) {
                const auto &r = paint.rcPaint;
                BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, buffer, r.left, r.top, SRCCOPY);
                SelectObject(buffer, previous);
            }
            if (bitmap) DeleteObject(bitmap);
            if (buffer) DeleteDC(buffer);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_DRAWITEM: if (draw_item(l)) return TRUE; break;
        case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: return ctl_colour(m, w, l);
        case WM_TIMER:
            if (w == kAnimation && download) {
                if (download->done) {
                    ready = !download->path.empty();
                    set_text(install, ready ? (portable ? "Update && restart" : "Install update") : "Open release");
                    EnableWindow(install, TRUE);
                    KillTimer(hwnd, kAnimation);
                }
                RECT progress{};
                GetClientRect(hwnd, &progress);
                progress.top = S(hwnd, 103);
                progress.bottom = S(hwnd, 156);
                InvalidateRect(hwnd, &progress, FALSE);
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(w) == kLater) DestroyWindow(hwnd);
            else if (LOWORD(w) == kInstall) launch();
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kAnimation);
            if (download) download->cancelled = true;
            if (updateWindow == hwnd) updateWindow = nullptr;
            break;
        case WM_NCDESTROY: {
            const auto result = Window::proc(m, w, l);
            delete this;
            return result;
        }
        }
        return Window::proc(m, w, l);
    }
};

} // namespace

void release_update_window(HWND owner, const ReleaseUpdate &release, bool installed)
{
    if (updateWindow && IsWindow(updateWindow)) {
        SetForegroundWindow(updateWindow);
        return;
    }
    auto *window = new ReleaseWin;
    window->release = release;
    window->portable = !installed;
    updateWindow = window->create(L"TRReleaseUpdate", "Teletext Rescue · Update", WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                                  S(owner, 630), S(owner, 505), owner);
    if (!updateWindow) return;
    RECT parent{}, popup{};
    GetWindowRect(owner, &parent);
    GetWindowRect(updateWindow, &popup);
    SetWindowPos(updateWindow, nullptr, (parent.left + parent.right - popup.right + popup.left) / 2,
                 (parent.top + parent.bottom - popup.bottom + popup.top) / 2, 0, 0, SWP_NOZORDER | SWP_NOSIZE);
    ShowWindow(updateWindow, SW_SHOWNORMAL);
}

} // namespace ui
