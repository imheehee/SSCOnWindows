#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include <microsoft.ui.xaml.window.h>
#include <shellapi.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::A2DPWBWinUI::implementation
{
    App::App()
    {
#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e)
        {
            if (IsDebuggerPresent())
            {
                auto errorMessage = e.Message();
                __debugbreak();
            }
        });
#endif
    }

    App::~App()
    {
        if (instanceMutex_) CloseHandle(instanceMutex_);
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        bool startInTray = false;
        bool resumeSetup = false;
        int argumentCount = 0;
        if (auto arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount)) {
            for (int i = 1; i < argumentCount; ++i) {
                startInTray |= wcscmp(arguments[i], L"--start-in-tray") == 0;
                resumeSetup |= wcscmp(arguments[i], L"--resume-setup") == 0;
            }
            LocalFree(arguments);
        }
        instanceMutex_ = CreateMutexW(nullptr, FALSE, L"Local\\SSCOnWindows.WinUI");
        if (instanceMutex_ && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = nullptr;
            for (unsigned attempt = 0; attempt < 20 && !existing; ++attempt) {
                EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
                    if (!GetPropW(hwnd, MainWindow::InstanceWindowProperty())) return TRUE;
                    *reinterpret_cast<HWND *>(data) = hwnd;
                    return FALSE;
                }, reinterpret_cast<LPARAM>(&existing));
                if (!existing) Sleep(50);
            }
            if (existing) {
                DWORD pid = 0;
                GetWindowThreadProcessId(existing, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(existing, MainWindow::RestoreMessage(), resumeSetup ? 1 : 0, 0);
            }
            Exit();
            return;
        }
        // Redirect stderr to log file for BTstack/debug output
        std::string logPath = []() {
            char* appdata = nullptr;
            size_t len = 0;
            if (_dupenv_s(&appdata, &len, "APPDATA") != 0 || !appdata) return std::string("debug.log");
            std::string path = std::string(appdata) + "\\A2DPWB\\winui_debug.log";
            free(appdata);
            return path;
        }();
        freopen(logPath.c_str(), "w", stderr);

        auto main = make_self<MainWindow>();
        window = main.as<Microsoft::UI::Xaml::Window>();

        // Reasonable default size so the right-hand panels aren't clipped
        try {
            auto appWindow = window.AppWindow();
            appWindow.Resize({ 1100, 760 });
        } catch (...) {}

        HWND hwnd = nullptr;
        if (auto native = window.try_as<IWindowNative>()) native->get_WindowHandle(&hwnd);
        main->ShowAtLaunch(hwnd, startInTray, resumeSetup);
    }
}
