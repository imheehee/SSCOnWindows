#include "pch.h"
#include "App.xaml.h"
#include "../app/resources/resource.h"
#include "eq_diagnostics.h"
#include "MainWindow.xaml.h"
#include <microsoft.ui.xaml.window.h>
#include <shellapi.h>
#include <algorithm>
#include <fstream>
#include <cstdlib>
#include <stdexcept>
#include <stdexcept>
#include "config_path.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::A2DPWBWinUI::implementation
{
    App::App()
    {
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e) noexcept {
            try { eq_diagnostics::log("XAML unhandled", static_cast<unsigned long>(e.Exception().value),
                                     winrt::to_string(e.Message()).c_str()); }
            catch (...) {}
        });
    }

    App::~App()
    {
        if (instanceMutex_) CloseHandle(instanceMutex_);
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        bool startInTray = false;
        bool resumeSetup = false;
        bool showEqualizer = false;
        int argumentCount = 0;
        if (auto arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount)) {
            for (int i = 1; i < argumentCount; ++i) {
                showEqualizer |= wcscmp(arguments[i], L"--show-eq") == 0;
                startInTray |= wcscmp(arguments[i], L"--start-in-tray") == 0;
                resumeSetup |= wcscmp(arguments[i], L"--resume-setup") == 0;
            }
            LocalFree(arguments);
        }
        if (is_portable()) {
            try {
                const auto directory = get_config_dir();
                std::ofstream log(directory + "\\winui_debug.log", std::ios::app);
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
                PostMessageW(existing, MainWindow::RestoreMessage(), (resumeSetup ? 1 : 0) | (showEqualizer ? 2 : 0), 0);
            }
            Exit();
            return;
        }
        eq_diagnostics::initialize();
        // Redirect stderr to log file for BTstack/debug output
        const auto logPath = get_config_dir() + "\\winui_debug.log";
        freopen(logPath.c_str(), "w", stderr);

        auto main = make_self<MainWindow>();
        window = main.as<Microsoft::UI::Xaml::Window>();

        HWND hwnd = nullptr;
        if (auto native = window.try_as<IWindowNative>()) native->get_WindowHandle(&hwnd);

        if (hwnd) {
            const auto module = GetModuleHandleW(nullptr);
            const auto dpi = GetDpiForWindow(hwnd);
            for (const auto kind : {ICON_SMALL, ICON_BIG}) {
                const int metric = kind == ICON_SMALL ? SM_CXSMICON : SM_CXICON;
                const int pixels = GetSystemMetricsForDpi(metric, dpi);
                const auto icon = LoadImageW(module, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, pixels, pixels, LR_SHARED);
                if (icon) SendMessageW(hwnd, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
            }
        }

        try {
            auto appWindow = window.AppWindow();
            const auto area = Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(appWindow.Id(),
                Microsoft::UI::Windowing::DisplayAreaFallback::Primary).WorkArea();
            const auto dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
            appWindow.Resize({std::min(MulDiv(1120, dpi, 96), area.Width),
                              std::min(MulDiv(820, dpi, 96), area.Height)});
        } catch (...) {}

        main->ShowAtLaunch(hwnd, startInTray, resumeSetup);
        if (showEqualizer) {
            if (const auto path = _wgetenv(L"SSCONWINDOWS_EQ_CAPTURE")) main->SetEqualizerCapturePath(path);
            main->OnEqualizerClick(nullptr, nullptr);
        }
    }
}
