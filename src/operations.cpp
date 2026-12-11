#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <utility>

namespace slate {
namespace {

class CursorAdornment {
public:
    CursorAdornment(HWND owner, int size, int fontHeight, int offset)
        : owner_(owner), size_(size), offset_(offset) {
        overlay_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            L"STATIC", nullptr, WS_POPUP, 0, 0, size, size, owner, nullptr, nullptr, nullptr);
        dc_ = CreateCompatibleDC(nullptr);
        if (!overlay_ || !dc_) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = size;
        info.bmiHeader.biHeight = -size;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        pixels_ = static_cast<std::uint32_t*>(bits);
        if (bitmap_) previousBitmap_ = SelectObject(dc_, bitmap_);
        font_ = CreateFontW(-fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI Symbol");
        if (font_) previousFont_ = SelectObject(dc_, font_);
        SetGraphicsMode(dc_, GM_ADVANCED);
        SetBkMode(dc_, TRANSPARENT);
        SetTextColor(dc_, RGB(255, 255, 255));
    }

    ~CursorAdornment() {
        if (overlay_) DestroyWindow(overlay_);
        if (previousFont_) SelectObject(dc_, previousFont_);
        if (previousBitmap_) SelectObject(dc_, previousBitmap_);
        if (font_) DeleteObject(font_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }

    void update(bool dark) {
        if (!pixels_ || !overlay_) return;
        POINT point{};
        if (!GetCursorPos(&point)) return;
        const auto under = WindowFromPoint(point);
        if (under != owner_ && under != overlay_ && !IsChild(owner_, under)) {
            if (IsWindowVisible(overlay_)) ShowWindow(overlay_, SW_HIDE);
            return;
        }
        const auto now = GetTickCount64();
        if (now - lastFrame_ < 25) return;
        lastFrame_ = now;
        GdiFlush();
        std::fill_n(pixels_, size_ * size_, 0u);
        const auto angle = 2 * std::numbers::pi * ((now - start_) % 900) / 900.0;
        const auto sine = static_cast<FLOAT>(std::sin(angle));
        const auto cosine = static_cast<FLOAT>(std::cos(angle));
        const auto center = size_ / 2.0f;
        const XFORM rotate{cosine, sine, -sine, cosine,
            center * (1 - cosine + sine), center * (1 - cosine - sine)};
        const int saved = SaveDC(dc_);
        SetWorldTransform(dc_, &rotate);
        RECT bounds{0, 0, size_, size_};
        DrawTextW(dc_, L"\u263b", 1, &bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOCLIP);
        RestoreDC(dc_, saved);
        GdiFlush();
        for (auto pixel = pixels_; pixel < pixels_ + size_ * size_; ++pixel) {
            const auto alpha = *pixel & 0xffu;
            *pixel = (alpha << 24) | (dark ? alpha * 0x010101u : 0u);
        }
        SIZE size{size_, size_};
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        point.x += offset_;
        point.y += offset_;
        if (UpdateLayeredWindow(overlay_, nullptr, &point, &size, dc_, &origin, 0, &blend, ULW_ALPHA) &&
            !IsWindowVisible(overlay_)) {
            SetWindowPos(overlay_, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    }

    CursorAdornment(const CursorAdornment&) = delete;
    CursorAdornment& operator=(const CursorAdornment&) = delete;

private:
    HWND owner_, overlay_{};
    int size_, offset_;
    HDC dc_{};
    HBITMAP bitmap_{};
    HFONT font_{};
    HGDIOBJ previousBitmap_{}, previousFont_{};
    std::uint32_t* pixels_{};
    ULONGLONG start_{GetTickCount64()}, lastFrame_{};
};

} // namespace

void Editor::runTask(std::wstring label, const std::function<void(const Progress&)>& work) {
    const auto complete = std::unique_ptr<void, decltype(&CloseHandle)>(
        CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    if (!complete) throw std::runtime_error("Could not start the file operation.");
    if (GetCapture()) ReleaseCapture();
    const auto event = complete.get();
    std::exception_ptr error;
    taskProgress_.store(-1, std::memory_order_relaxed);
    std::jthread worker([&] {
        try {
            work([&](int fraction) { taskProgress_.store(fraction, std::memory_order_relaxed); });
        } catch (...) {
            error = std::current_exception();
        }
        SetEvent(event);
    });

    taskLabel_ = std::move(label);
    positionChrome();
    InvalidateRect(status_, nullptr, FALSE);
    UpdateWindow(status_);
    CursorAdornment busyCursor(window_, scale(23), scale(15), scale(12));
    busyCursor.update(dark_);
    std::optional<int> quit;
    while (WaitForSingleObject(event, 0) == WAIT_TIMEOUT) {
        if (MsgWaitForMultipleObjectsEx(1, &event, 30, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) break;
        MSG message{};
        // Give the worker and progress display a turn even during heavy mouse input.
        for (int n = 0; n < 128 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++n) {
            if (message.message == WM_QUIT) {
                quit = static_cast<int>(message.wParam);
                continue;
            }
            if (!preTranslate(message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        busyCursor.update(dark_);
        InvalidateRect(status_, nullptr, FALSE);
        UpdateWindow(status_);
    }
    worker.join();
    taskLabel_.clear();
    positionChrome();
    InvalidateRect(status_, nullptr, FALSE);
    if (quit) PostQuitMessage(*quit);
    if (error) std::rethrow_exception(error);
}

} // namespace slate
