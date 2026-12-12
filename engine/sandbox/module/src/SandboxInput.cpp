//
// Created on 2026/12/06.
//

#include <editor/sandbox/SandboxModule.h>

#include <framework/window/NativeWindowManager.h>
#include <ui/text/UITextSystem.h>

namespace sky::editor {

    namespace {
        std::uint32_t ScanCodeToVirtualKey(sky::ScanCode code)
        {
            switch (code) {
            case sky::ScanCode::KEY_A: return 'A';
            case sky::ScanCode::KEY_B: return 'B';
            case sky::ScanCode::KEY_C: return 'C';
            case sky::ScanCode::KEY_D: return 'D';
            case sky::ScanCode::KEY_E: return 'E';
            case sky::ScanCode::KEY_F: return 'F';
            case sky::ScanCode::KEY_G: return 'G';
            case sky::ScanCode::KEY_H: return 'H';
            case sky::ScanCode::KEY_I: return 'I';
            case sky::ScanCode::KEY_J: return 'J';
            case sky::ScanCode::KEY_K: return 'K';
            case sky::ScanCode::KEY_L: return 'L';
            case sky::ScanCode::KEY_M: return 'M';
            case sky::ScanCode::KEY_N: return 'N';
            case sky::ScanCode::KEY_O: return 'O';
            case sky::ScanCode::KEY_P: return 'P';
            case sky::ScanCode::KEY_Q: return 'Q';
            case sky::ScanCode::KEY_R: return 'R';
            case sky::ScanCode::KEY_S: return 'S';
            case sky::ScanCode::KEY_T: return 'T';
            case sky::ScanCode::KEY_U: return 'U';
            case sky::ScanCode::KEY_V: return 'V';
            case sky::ScanCode::KEY_W: return 'W';
            case sky::ScanCode::KEY_X: return 'X';
            case sky::ScanCode::KEY_Y: return 'Y';
            case sky::ScanCode::KEY_Z: return 'Z';
            case sky::ScanCode::KEY_0: return '0';
            case sky::ScanCode::KEY_1: return '1';
            case sky::ScanCode::KEY_2: return '2';
            case sky::ScanCode::KEY_3: return '3';
            case sky::ScanCode::KEY_4: return '4';
            case sky::ScanCode::KEY_5: return '5';
            case sky::ScanCode::KEY_6: return '6';
            case sky::ScanCode::KEY_7: return '7';
            case sky::ScanCode::KEY_8: return '8';
            case sky::ScanCode::KEY_9: return '9';
            case sky::ScanCode::KEY_RETURN: return 0x0D;
            case sky::ScanCode::KEY_ESCAPE: return 0x1B;
            case sky::ScanCode::KEY_BACKSPACE: return 0x08;
            case sky::ScanCode::KEY_TAB: return 0x09;
            case sky::ScanCode::KEY_SPACE: return 0x20;
            case sky::ScanCode::KEY_LEFT: return 0x25;
            case sky::ScanCode::KEY_RIGHT: return 0x27;
            case sky::ScanCode::KEY_UP: return 0x26;
            case sky::ScanCode::KEY_DOWN: return 0x28;
            case sky::ScanCode::KEY_HOME: return 0x24;
            case sky::ScanCode::KEY_END: return 0x23;
            case sky::ScanCode::KEY_DELETE: return 0x2E;
            default: return 0;
            }
        }
    } // namespace

    bool SandboxModule::AcceptWindowEvent(sky::WindowID winID)
    {
        if (winID == 0) {
            return true; // id-less event: fall back to the active target
        }
        if (FloatingSurfaceForWindow(winID) != 0) {
            return false;
        }
        if (primaryWindowId == 0) {
            primaryWindowId = winID; // restored floating windows may receive input first
        }
        return winID == primaryWindowId;
    }

    uint32_t SandboxModule::FloatingSurfaceForWindow(sky::WindowID winID) const
    {
        auto *window = winID != 0 ? sky::NativeWindowManager::Get()->GetWindowByID(winID) : nullptr;
        return window != nullptr ? renderer.SurfaceIdForWindow(window) : 0;
    }

    void SandboxModule::RoutePointer(const sky::ui::UIPointerEvent &pointer, sky::WindowID winID)
    {
        if (viewportController)
            viewportController->SetPickSurface(FloatingSurfaceForWindow(winID));
        if (AcceptWindowEvent(winID)) {
            if (hubMode && browser != nullptr && browser->IsOpen()) {
                browser->OnPointerEvent(pointer);
            } else if (auto *target = ActiveTarget()) {
                target->OnPointer(pointer);
            }
        } else {
            RouteFloatingPointer(winID, pointer);
        }
        if (viewportController && !shell.IsPanelInputActive("viewport"))
            viewportController->Cancel();
    }

    bool SandboxModule::RouteFloatingPointer(sky::WindowID winID, const sky::ui::UIPointerEvent &pointer)
    {
        const uint32_t surfaceId = FloatingSurfaceForWindow(winID);
        if (surfaceId == 0) {
            return false;
        }
        shell.DispatchPointerToSurface(surfaceId, pointer);
        return true;
    }

    void SandboxModule::OnMouseButtonDown(const sky::MouseButtonEvent &event)
    {
        viewportAlt = (event.modifiers & static_cast<uint32_t>(KeyMod::ALT)) != 0;
        sky::ui::UIPointerEvent pointer;
        pointer.action    = sky::ui::UIPointerAction::DOWN;
        pointer.button    = static_cast<uint32_t>(event.button);
        pointer.modifiers = event.modifiers;
        pointer.x         = static_cast<float>(event.x);
        pointer.y         = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);
        if (viewportController)
            viewportController->NavigationKey(0x10, (event.modifiers & static_cast<uint32_t>(KeyMod::SHIFT)) != 0);
        if (!hubMode) {
            // Begin a drag: take OS pointer capture so motion keeps arriving even
            // when the cursor leaves the window (main and floating alike).
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                window->SetPointerCapture(true);
            }
        }
    }

    void SandboxModule::OnMouseButtonUp(const sky::MouseButtonEvent &event)
    {
        sky::ui::UIPointerEvent pointer;
        pointer.action    = sky::ui::UIPointerAction::UP;
        pointer.button    = static_cast<uint32_t>(event.button);
        pointer.modifiers = event.modifiers;
        pointer.x         = static_cast<float>(event.x);
        pointer.y         = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);
        if (!hubMode) {
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                window->SetPointerCapture(shell.HasPointerCapture(renderer.SurfaceIdForWindow(window)));
            }
        }
    }

    void SandboxModule::OnMouseMotion(const sky::MouseMotionEvent &event)
    {
        sky::ui::UIPointerEvent pointer;
        pointer.action = sky::ui::UIPointerAction::MOVE;
        pointer.x      = static_cast<float>(event.x);
        pointer.y      = static_cast<float>(event.y);
        RoutePointer(pointer, event.winID);

        // Reflect the hovered element's cursor (e.g. a resize cursor on a
        // splitter) on the window under the pointer.
        if (!hubMode) {
            if (auto *window = sky::NativeWindowManager::Get()->GetWindowByID(event.winID)) {
                const uint32_t surfaceId = renderer.SurfaceIdForWindow(window);
                window->SetCursor(shell.DesiredCursor(surfaceId));
            }
        }
    }

    void SandboxModule::OnMouseWheel(const sky::MouseWheelEvent &event)
    {
        if (hubMode) {
            return;
        }
        sky::ui::UIPointerEvent pointer;
        pointer.action     = sky::ui::UIPointerAction::WHEEL;
        pointer.x          = static_cast<float>(event.x);
        pointer.y          = static_cast<float>(event.y);
        pointer.wheelDelta = static_cast<float>(event.delta);
        RoutePointer(pointer, event.winID);
    }

    void SandboxModule::OnMouseLeave(sky::WindowID winID)
    {
        if (hubMode)
            return;
        if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0)
            shell.CancelTooltip(surfaceId);
        else if (AcceptWindowEvent(winID))
            shell.CancelTooltip();
    }

    void SandboxModule::OnKeyDown(const sky::KeyboardEvent &event)
    {
        sky::ui::UIKeyEvent key;
        key.keyCode   = ScanCodeToVirtualKey(event.scanCode);
        key.action    = sky::ui::UIKeyAction::DOWN;
        key.modifiers = static_cast<uint32_t>(event.mod);
        RouteKey(key, event.winID);
    }

    void SandboxModule::OnKeyUp(const sky::KeyboardEvent &event)
    {
        sky::ui::UIKeyEvent key;
        key.keyCode   = ScanCodeToVirtualKey(event.scanCode);
        key.action    = sky::ui::UIKeyAction::UP;
        key.modifiers = static_cast<uint32_t>(event.mod);
        RouteKey(key, event.winID);
    }

    void SandboxModule::RouteKey(const sky::ui::UIKeyEvent &key, sky::WindowID winID)
    {
        viewportAlt = (key.modifiers & static_cast<uint32_t>(KeyMod::ALT)) != 0;
        if (viewportController)
            viewportController->NavigationKey(0x10, (key.modifiers & static_cast<uint32_t>(KeyMod::SHIFT)) != 0);
        if (!AcceptWindowEvent(winID)) {
            if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0) {
                shell.DispatchKeyToSurface(surfaceId, key);
            }
            return;
        }
        if (hubMode && browser != nullptr && browser->IsOpen()) {
            browser->OnKeyEvent(key);
        } else if (auto *target = ActiveTarget()) {
            target->OnKey(key);
        }
    }

    void SandboxModule::OnTextInput(sky::WindowID winID, const char *text)
    {
        if (text == nullptr) {
            return;
        }
        // TranslateMessage emits WM_CHAR control codes for Backspace/Enter/Tab/Esc
        // (0x08/0x0D/0x09/0x1B); drop them so they are not inserted as text.
        sky::ui::UITextInputEvent input;
        for (const char *p = text; *p != '\0'; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c >= 0x20 && c != 0x7F) {
                input.text.push_back(static_cast<char>(c));
            }
        }
        if (input.text.empty()) {
            return;
        }
        if (!AcceptWindowEvent(winID)) {
            if (const uint32_t surfaceId = FloatingSurfaceForWindow(winID); surfaceId != 0) {
                shell.DispatchTextToSurface(surfaceId, input);
            }
            return;
        }
        if (hubMode && browser != nullptr && browser->IsOpen()) {
            browser->OnTextInput(input);
        } else if (auto *target = ActiveTarget()) {
            target->OnText(input);
        }
    }

} // namespace sky::editor
