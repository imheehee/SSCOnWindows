#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include <microsoft.ui.xaml.window.h>
#include <shellapi.h>
#include <fstream>
#include <stdexcept>
#include "config_path.h"
#include "app_settings.h"
#include "ssc_runtime.h"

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
        if (is_portable()) {
            try {
                const auto directory = get_config_dir();
                std::ofstream log(directory + "\winui_debug.log", std::ios::app);
                if (!log) throw std::runtime_error("Portable Data is not writable");
            } catch (...) {
                MessageBoxW(nullptr,
                    L"Data 폴더를 만들거나 쓸 수 없습니다. ZIP 전체를 쓰기 가능한 폴더에 압축 해제하세요.\n"
                    L"Cannot write Portable Data. Extract the ZIP to a writable path supported by Windows.",
                    L"SSCOnWindows Portable", MB_OK | MB_ICONERROR);
                Exit();
                return;
            }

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
        const auto logPath = get_config_dir() + "\winui_debug.log";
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

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // This command checks the packaged binary and DLL even without a desktop session.
    bool check = false;
    int count = 0;
    if (auto args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        check = count == 2 && wcscmp(args[1], L"--portable-check") == 0;
        LocalFree(args);
    }
    if (check) {
        try {
            if (!is_portable()) return 2;
            const auto directory = get_config_dir();
            AppSettings settings;
            settings.load();
            const bool ok = settings.ssc_experimental_native && settings.a760_auto_init &&
                            ssc_native_self_test(44100) && ssc_native_self_test(48000);
            if (ok) settings.save();
            std::ofstream result(directory + "\portable-check.txt");
            result << (ok ? "PORTABLE_NATIVE_OK\n" : "PORTABLE_NATIVE_FAILED\n");
            result.close();
            return ok && result ? 0 : 3;
        } catch (...) {
            return 4;
        }
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);
    Microsoft::UI::Xaml::Application::Start([](auto&&) {
        winrt::make<winrt::A2DPWBWinUI::implementation::App>();
    });
    return 0;
}
