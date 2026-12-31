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
    CursorAdornment(HWND owner, HCURSOR& active, BusyCursorSettings settings)
        : owner_(owner), active_(active), period_(settings.periodMs), arrow_(LoadCursorW(nullptr, IDC_ARROW)) {
        ICONINFO arrowInfo{};
        if (!GetIconInfo(arrow_, &arrowInfo)) return;
        BITMAP bitmap{};
        const bool color = arrowInfo.hbmColor != nullptr;
        const auto described = GetObjectW(color ? arrowInfo.hbmColor : arrowInfo.hbmMask, sizeof(bitmap), &bitmap);
        if (arrowInfo.hbmColor) DeleteObject(arrowInfo.hbmColor);
        if (arrowInfo.hbmMask) DeleteObject(arrowInfo.hbmMask);
        if (!described) return;

        const auto arrowWidth = static_cast<int>(bitmap.bmWidth);
        const auto arrowHeight = static_cast<int>(bitmap.bmHeight / (color ? 1 : 2));
        const auto arrowX = -static_cast<int>(arrowInfo.xHotspot);
        const auto arrowY = -static_cast<int>(arrowInfo.yHotspot);
        const auto symbolSize = settings.size * 3 / 2 + 4;
        const auto left = std::min(settings.x, arrowX);
        const auto top = std::min(settings.y, arrowY);
        width_ = std::max(settings.x + symbolSize, arrowX + arrowWidth) - left;
        height_ = std::max(settings.y + symbolSize, arrowY + arrowHeight) - top;
        hotspot_ = {-left, -top};
        symbol_ = {settings.x - left, settings.y - top,
            settings.x - left + symbolSize, settings.y - top + symbolSize};

        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width_;
        info.bmiHeader.biHeight = -height_;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap_) return;
        pixels_ = static_cast<std::uint32_t*>(bits);
        previousBitmap_ = SelectObject(dc_, bitmap_);

        // Recover the base cursor's alpha even for a legacy monochrome mask.
        std::fill_n(pixels_, width_ * height_, 0u);
        DrawIconEx(dc_, arrowX - left, arrowY - top, arrow_, arrowWidth, arrowHeight, 0, nullptr, DI_NORMAL);
        GdiFlush();
        base_.assign(pixels_, pixels_ + width_ * height_);
        std::fill_n(pixels_, width_ * height_, 0x00ffffffu);
        DrawIconEx(dc_, arrowX - left, arrowY - top, arrow_, arrowWidth, arrowHeight, 0, nullptr, DI_NORMAL);
        GdiFlush();
        for (std::size_t n = 0; n < base_.size(); ++n) {
            const auto background = static_cast<int>(pixels_[n] & 0xffu) - static_cast<int>(base_[n] & 0xffu);
            const auto alpha = static_cast<std::uint32_t>(255 - std::clamp(background, 0, 255));
            base_[n] = (base_[n] & 0x00ffffffu) | (alpha << 24);
        }

        const std::vector<std::uint8_t> transparent((width_ + 15) / 16 * 2 * height_);
        mask_ = CreateBitmap(width_, height_, 1, 1, transparent.data());
        font_ = CreateFontW(-settings.size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI Symbol");
        if (font_) previousFont_ = SelectObject(dc_, font_);
        SetGraphicsMode(dc_, GM_ADVANCED);
        SetBkMode(dc_, TRANSPARENT);
        SetTextColor(dc_, RGB(255, 255, 255));
    }

    ~CursorAdornment() {
        if (active_) {
            if (GetCursor() == active_) SetCursor(arrow_);
            DestroyCursor(std::exchange(active_, nullptr));
        }
        if (previousFont_) SelectObject(dc_, previousFont_);
        if (previousBitmap_) SelectObject(dc_, previousBitmap_);
        if (font_) DeleteObject(font_);
        if (mask_) DeleteObject(mask_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }

    void update(COLORREF color) {
        if (!mask_ || !pixels_) return;
        POINT point{};
        if (!GetCursorPos(&point)) return;
        const auto under = WindowFromPoint(point);
        if (under != owner_ && !IsChild(owner_, under)) return;
        const auto now = GetTickCount64();
        if (now - lastFrame_ < 25) return;
        lastFrame_ = now;
        GdiFlush();
        std::fill_n(pixels_, width_ * height_, 0u);
        const auto angle = 2 * std::numbers::pi * ((now - start_) % period_) / period_;
        const auto sine = static_cast<FLOAT>(std::sin(angle));
        const auto cosine = static_cast<FLOAT>(std::cos(angle));
        const auto x = (symbol_.left + symbol_.right) / 2.0f;
        const auto y = (symbol_.top + symbol_.bottom) / 2.0f;
        const XFORM rotate{cosine, sine, -sine, cosine,
            x * (1 - cosine) + y * sine, y * (1 - cosine) - x * sine};
        const int saved = SaveDC(dc_);
        SetWorldTransform(dc_, &rotate);
        auto bounds = symbol_;
        DrawTextW(dc_, L"\u263b", 1, &bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOCLIP);
        RestoreDC(dc_, saved);
        GdiFlush();
        for (std::size_t n = 0; n < base_.size(); ++n) {
            const auto ink = pixels_[n] & 0xffu;
            const auto base = base_[n];
            const auto blend = [&](unsigned shift) {
                const auto channel = (base >> shift) & 0xffu;
                const auto foreground = shift == 24 ? 255 : shift == 16 ? GetRValue(color) :
                    shift == 8 ? GetGValue(color) : GetBValue(color);
                return (channel * (255 - ink) + foreground * ink + 127) / 255;
            };
            pixels_[n] = (blend(24) << 24) | (blend(16) << 16) | (blend(8) << 8) | blend(0);
        }
        ICONINFO info{FALSE, static_cast<DWORD>(hotspot_.x), static_cast<DWORD>(hotspot_.y), mask_, bitmap_};
        SelectObject(dc_, previousBitmap_);
        const auto next = CreateIconIndirect(&info);
        SelectObject(dc_, bitmap_);
        if (next) {
            const auto previous = std::exchange(active_, next);
            // The desktop compositor positions the cursor. Only its artwork is animated here.
            SetCursor(next);
            if (previous) DestroyCursor(previous);
        }
    }

    CursorAdornment(const CursorAdornment&) = delete;
    CursorAdornment& operator=(const CursorAdornment&) = delete;

private:
    HWND owner_;
    HCURSOR& active_;
    int period_;
    HCURSOR arrow_{};
    int width_{}, height_{};
    POINT hotspot_{};
    RECT symbol_{};
    HDC dc_{};
    HBITMAP bitmap_{}, mask_{};
    HFONT font_{};
    HGDIOBJ previousBitmap_{}, previousFont_{};
    std::uint32_t* pixels_{};
    std::vector<std::uint32_t> base_;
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
    std::optional<int> quit;
    {
        auto sprite = settings_.busyCursor;
        sprite.size = scale(sprite.size);
        sprite.x = scale(sprite.x);
        sprite.y = scale(sprite.y);
        CursorAdornment busyCursor(window_, busyCursor_, sprite);
        busyCursor.update(palette().busyInk);
        auto progressPainted = GetTickCount64();
        while (WaitForSingleObject(event, 0) == WAIT_TIMEOUT) {
            if (MsgWaitForMultipleObjectsEx(1, &event, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) break;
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
            busyCursor.update(palette().busyInk);
            const auto now = GetTickCount64();
            if (now - progressPainted >= 30) {
                InvalidateRect(status_, nullptr, FALSE);
                UpdateWindow(status_);
                progressPainted = now;
            }
        }
    }
    worker.join();
    taskLabel_.clear();
    refreshWorkspaceCursor();
    positionChrome();
    InvalidateRect(status_, nullptr, FALSE);
    if (quit) PostQuitMessage(*quit);
    if (error) std::rethrow_exception(error);
}

} // namespace slate
