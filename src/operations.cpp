#include "editor.hpp"

#include <exception>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

namespace slate {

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
    while (WaitForSingleObject(event, 0) == WAIT_TIMEOUT) {
        if (MsgWaitForMultipleObjectsEx(1, &event, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) break;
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
