#include "pch.h"
#include <array>
#include "diagnostics.h"
#include "airpods_protocol.h"
#include "connection_session.h"
#include "aptx_encoder.h"
#include "ldac_encoder.h"
#include "MainWindow.xaml.h"
#include "../app/resources/resource.h"
#include "eq_diagnostics.h"
#include "eq_presets.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif
#include "driver_mode.h"
#include "config_path.h"
#include "a760_diagnostics.h"
#include "ssc_runtime.h"
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "advapi32.lib")
#include <shobjidl.h>
#include <fstream>
#include "driver_switch.h"
#include "ssc_encoder.h"
#include "codec_policy.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <thread>
#include <cwchar>
#include <ctime>
#include <optional>
#include <utility>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
    bool IsKorean()
    {
        static const bool korean = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_KOREAN;
        return korean;
    }

    const char* UiText(const char* english, const char* korean)
    {
        return IsKorean() ? korean : english;
    }

    const wchar_t* UiText(const wchar_t* english, const wchar_t* korean)
    {
        return IsKorean() ? korean : english;
    }

    const wchar_t* AirPodsModelName(buds::Model model)
    {
        switch (model) {
        case buds::Model::AirPodsPro2Lightning: return L"AirPods Pro 2 · Lightning";
        case buds::Model::AirPodsPro2UsbC: return L"AirPods Pro 2 · USB-C";
        case buds::Model::AirPodsPro3: return L"AirPods Pro 3";
        default: return L"AirPods Pro";
        }
    }

    winrt::fire_and_forget CaptureEqualizer(FrameworkElement element, std::wstring path)
    {
        try {
            winrt::apartment_context ui;
            co_await winrt::resume_after(std::chrono::seconds(1));
            co_await ui;
            Microsoft::UI::Xaml::Media::Imaging::RenderTargetBitmap render;
            co_await render.RenderAsync(element);
            const auto width = render.PixelWidth(), height = render.PixelHeight();
            if (width < 400 || height < 300) co_return;
            const auto buffer = co_await render.GetPixelsAsync();
            std::vector<uint8_t> pixels(buffer.Length());
            Windows::Storage::Streams::DataReader::FromBuffer(buffer).ReadBytes(pixels);
            const auto file = co_await Windows::Storage::StorageFile::GetFileFromPathAsync(path);
            const auto stream = co_await file.OpenAsync(Windows::Storage::FileAccessMode::ReadWrite);
            stream.Size(0);
            using namespace Windows::Graphics::Imaging;
            const auto encoder = co_await BitmapEncoder::CreateAsync(BitmapEncoder::PngEncoderId(), stream);
            encoder.SetPixelData(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied,
                                 width, height, 96., 96., pixels);
            co_await encoder.FlushAsync();
            stream.Close();
        } catch (const winrt::hresult_error& error) {
            fprintf(stderr, "EQ screenshot: %s\n", winrt::to_string(error.message()).c_str());
        }
    }

    std::filesystem::path ChooseA760Path(bool saveLog, bool encoder = false, const wchar_t* logName = L"a760-session.txt", const wchar_t* extension = L"txt")
    {
        auto dialog = saveLog
            ? winrt::create_instance<IFileDialog>(CLSID_FileSaveDialog)
            : winrt::create_instance<IFileDialog>(CLSID_FileOpenDialog);
        FILEOPENDIALOGOPTIONS options{};
        winrt::check_hresult(dialog->GetOptions(&options));
        winrt::check_hresult(dialog->SetOptions(options | FOS_FORCEFILESYSTEM |
                                               (saveLog ? FOS_OVERWRITEPROMPT : encoder ? FOS_FILEMUSTEXIST : FOS_PICKFOLDERS)));
        if (saveLog) {
            winrt::check_hresult(dialog->SetFileName(logName));
            winrt::check_hresult(dialog->SetDefaultExtension(extension));
            if (std::wstring_view(extension) == L"zip") {
                winrt::com_ptr<IShellItem> desktop;
                if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Desktop, KF_FLAG_DEFAULT, nullptr, __uuidof(IShellItem), desktop.put_void())))
                    dialog->SetDefaultFolder(desktop.get());
            }
        } else if (encoder) {
            winrt::check_hresult(dialog->SetTitle(L"libScalable_Encoder.so"));
            COMDLG_FILTERSPEC filter{L"libScalable_Encoder.so", L"libScalable_Encoder.so"};
            winrt::check_hresult(dialog->SetFileTypes(1, &filter));
        } else {
            winrt::check_hresult(dialog->SetTitle(UiText(L"Select the folder containing both firmware files",
                                                       L"펌웨어 파일 두 개가 있는 폴더를 선택하세요")));
        }
        const HRESULT shown = dialog->Show(GetActiveWindow());
        if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
        winrt::check_hresult(shown);
        winrt::com_ptr<IShellItem> item;
        winrt::check_hresult(dialog->GetResult(item.put()));
        PWSTR path{};
        winrt::check_hresult(item->GetDisplayName(SIGDN_FILESYSPATH, &path));
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> holder(path, CoTaskMemFree);
        return std::filesystem::path(path);
    }

    std::string ExplainSsc(const std::string& report, bool native)
    {
        std::string result;
        const auto explain = [&](const char* key, const char* english, const char* korean) {
            if (report.find(key) != std::string::npos) result += std::string(UiText(english, korean)) + "\n";
        };
        explain("SSC_CHECK_OK", "Encoder files and runtime were found.", "인코더 파일과 실행 환경이 확인됐습니다.");
        explain("SSC_PORT_20248_FREE", "TCP port 20248 is available.", "TCP 포트 20248을 사용할 수 있습니다.");
        explain("SSC_SELF_TEST_OK", "PCM encoding test passed. The daemon has stopped.",
                "PCM 인코딩 자체 테스트가 통과했고 데몬을 종료했습니다.");
        explain("SSC_DEP_BLOB", "Choose your libScalable_Encoder.so using the setup button.",
                "설치 버튼으로 직접 확보한 libScalable_Encoder.so를 선택하세요.");
        explain("SSC_DEP_WSL2", "Check wsl -l -v and the selected Ubuntu WSL2 distribution.",
                "wsl -l -v에서 Ubuntu가 WSL2인지 확인하고 해당 배포판을 실행하세요.");
        explain("SSC_DEP_QEMU", "Install qemu-user and libc6-arm64-cross via the setup console.",
                "설치 콘솔에서 Ubuntu의 qemu-user 및 libc6-arm64-cross를 준비하세요.");
        explain("SSC_DEP_WSL_ASSETS", "Run setup to rebuild the managed WSL daemon and copy its helper.",
                "설치 메뉴에서 관리형 WSL 데몬을 다시 빌드하고 헬퍼와 shim을 설치하세요.");
        explain("SSC_DEP_PYTHON", "Install Python 3.14 with py, then check py -3.14 --version.",
                "Python 3.14와 py 런처를 설치한 후 py -3.14 --version으로 확인하세요.");
        explain("SSC_DEP_QILING", "Install Qiling for Python 3.14 from the setup console.",
                "설치 콘솔에서 Python 3.14용 Qiling을 설치하세요.");
        explain("SSC_DEP_NATIVE_ASSETS", "Check the ARM64 rootfs and Qiling dependency import.",
                "ARM64 rootfs의 helper, shims, lib와 Qiling 의존성 로딩을 확인하세요.");
        explain("SSC_DEP_PORT", "TCP 20248 is occupied. Close the other encoder instance and retest.",
                "TCP 20248이 사용 중입니다. 해당 프로세스나 다른 인코더 인스턴스를 확인하고 다시 시험하세요.");
        explain("SSC_DEP_SOCKET", "Windows Winsock initialization failed.", "Windows Winsock 초기화에 실패했습니다.");
        explain("SSC_DEP_START", "The selected daemon process could not start.", "선택한 인코더 데몬을 실행하지 못했습니다.");
        if (report.find("SSC_DEP_CONNECT") != std::string::npos) {
            result += native ? UiText("Check Qiling startup errors and localhost TCP 20248.\n",
                                      "Qiling 시작 오류와 로컬 TCP 20248을 확인하세요.\n")
                             : UiText("Check WSL localhost forwarding to TCP 20248 and the daemon output.\n",
                                      "WSL의 localhost 포트 전달과 데몬 출력에서 TCP 20248을 확인하세요.\n");
        }
        explain("SSC_DEP_ENCODE", "The daemon started but returned no frame. Check blob compatibility and dependency errors below.",
                "데몬이 시작됐지만 SSC 프레임을 받지 못했습니다. 아래 로그에서 바이너리 호환성과 의존성 오류를 확인하세요.");
        return result + "\n" + report;
    }

    struct Rtl8761Adapter {
        uint16_t vid;
        uint16_t pid;
        uint16_t firmware_pid;
        DongleDriverStatus status;
    };

    std::optional<Rtl8761Adapter> FindRtl8761Adapter()
    {
        constexpr uint16_t firmware_pid = 0x8771;
        std::optional<Rtl8761Adapter> selected;
        for (const auto& id : {std::pair{0x2357, 0x0604}, std::pair{0x0BDA, 0x8771}}) {
            auto vid = static_cast<uint16_t>(id.first);
            auto pid = static_cast<uint16_t>(id.second);
            auto status = detect_dongle_driver(vid, pid);
            if (status.mode == DongleDriverMode::NotPresent) continue;
            if (selected) return std::nullopt;
            selected = Rtl8761Adapter{vid, pid, firmware_pid, std::move(status)};
        }
        return selected;
    }

    std::string WToA(hstring const& ws)
    {
        if (ws.empty()) return {};
        int len = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
        std::string result(len, 0);
        WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), result.data(), len, nullptr, nullptr);
        return result;
    }

    hstring AToW(const std::string& s)
    {
        if (s.empty()) return {};
        int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
        std::wstring result(len, 0);
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), result.data(), len);
        return hstring(result);
    }

    /* Effective theme of the main surface. A plain ResourceDictionary lookup cannot
     * see ThemeDictionaries under C++/WinRT, so the palette is stored as explicit
     * Light/Dark pairs and the right one is picked here. */
    bool g_dark_theme = false;

    struct ThemeOption {
        const char* setting;
        ElementTheme theme;
    };

    // Matches the order of the items in ThemeCombo.
    constexpr std::array<ThemeOption, 3> kThemeOptions{{
        { "system", ElementTheme::Default },
        { "light", ElementTheme::Light },
        { "dark", ElementTheme::Dark },
    }};

    /* PLAN_UX_DESIGN Faz 3: user opt-out from optional motion. The app has no
     * decorative animation today; this guards whatever is added next. */
    bool g_reduce_motion = false;

    /* Live severity brushes. Their colours are copied from the App.xaml palette,
     * which stays the single source of truth. Because callers keep a reference to
     * these objects instead of the App.xaml ones, a theme change recolours every
     * element in place - including log lines written minutes ago - with no walk of
     * the visual tree. */
    struct SeverityToken {
        const wchar_t* key;
        Microsoft::UI::Xaml::Media::SolidColorBrush brush;
    };
    SeverityToken g_severity[] = {
        { L"TagOkBrush",    nullptr },
        { L"TagWarnBrush",  nullptr },
        { L"TagErrorBrush", nullptr },
        { L"TagDataBrush",  nullptr },
    };

    void RefreshSeverityBrushes()
    {
        try {
            auto resources = Application::Current().Resources();
            for (auto& token : g_severity) {
                hstring themed = hstring(token.key) + (g_dark_theme ? L"Dark" : L"Light");
                auto value = resources.TryLookup(winrt::box_value(themed));
                if (!value) continue;
                auto src = value.as<Microsoft::UI::Xaml::Media::SolidColorBrush>();
                if (!token.brush) token.brush = Microsoft::UI::Xaml::Media::SolidColorBrush();
                token.brush.Color(src.Color());
            }
        } catch (...) {}
    }

    /* True while the user has a high-contrast theme active. Severity colours are
     * dropped then, so the system palette wins and text stays readable. */
    bool InHighContrast()
    {
        try {
            Windows::UI::ViewManagement::AccessibilitySettings settings;
            return settings.HighContrast();
        } catch (...) {
            return false;
        }
    }

    /* Severity brush lookup for the current theme (App.xaml tokens).
     * Returns null for unknown keys and under high contrast, so callers fall back to
     * the default text colour. */
    Microsoft::UI::Xaml::Media::SolidColorBrush TagBrush(const wchar_t* key)
    {
        if (InHighContrast()) return nullptr;
        for (auto& token : g_severity) {
            if (wcscmp(token.key, key) == 0) return token.brush;
        }
        return nullptr;
    }

    /* ------------------------------------------------------------------
     * User-facing copy for the status card (docs/dev/PLAN_UX_DESIGN.md Faz 1).
     *
     * A2dpService::notify_state() hands the UI localization *keys*
     * ("status.ready", "error.pairing_hint", ...), not prose. Showing them
     * verbatim meant the app said "status.connected" to the user. Every key now
     * maps to three fields:
     *   headline - the state, in one or two words
     *   detail   - the technical term PLUS a plain-language explanation
     *   action   - the single most useful next step ("do this, then that")
     * The raw key is still written to the activity log for diagnostics, so
     * nothing is lost.
     *
     * Phase copy for a healthy transition is picked by the State enum; the
     * per-key entries below only refine it (or override it for errors).
     * ------------------------------------------------------------------ */
    /* Severity of a status-card update. Mirrors implementation::LogTag but lives
     * at file scope so the copy table does not depend on the implementation
     * namespace being declared first. */
    enum class Tone { Info, Ok, Warn, Error };

    struct StateCopy {
        const char* headline;
        const char* detail;
        const char* action;   /* "" -> the action line is hidden */
        wchar_t glyph;        /* single Segoe Fluent Icons code point */
        Tone tone;
    };

    /* Segoe Fluent Icons glyphs: color is never the only signal (Faz 1).
     * Info / Sync / Accept (checkmark) / Error / Warning. */
    constexpr wchar_t kGlyphInfo    = 0xE946;
    constexpr wchar_t kGlyphSync    = 0xE895;
    constexpr wchar_t kGlyphCheck   = 0xE73E;
    constexpr wchar_t kGlyphError   = 0xE783;
    constexpr wchar_t kGlyphWarning = 0xE7BA;

    const StateCopy& CopyForKey(const std::string& key)
    {
        static const StateCopy kUnknown{"", "", "", kGlyphSync, Tone::Info};

        static const std::pair<const char*, StateCopy> kTable[] = {
            /* ---- healthy transitions ---- */
            { "status.ready",
              { UiText("Ready", "준비됨"),
                UiText("No device connected yet.", "연결된 장치가 없습니다."),
                UiText("Press 'Scan Devices' to look for headsets, or 'Direct Connect' if you know the address.", "장치 검색으로 헤드셋을 찾거나 주소로 연결하세요."),
                kGlyphInfo, Tone::Info } },
            { "status.waiting_saved_device",
              { UiText("Bluetooth ready · Waiting for a device", "Bluetooth 준비 완료 · 연결 대기 중"),
                UiText("A760 is listening for the saved device to reconnect.", "A760에서 저장된 기기의 재연결을 기다립니다."),
                UiText("Open the case or turn on the receiver. You can also select the device and press Connect.", "케이스를 열거나 수신기 전원을 켜세요. 기기를 선택하고 직접 연결할 수도 있습니다."),
                kGlyphInfo, Tone::Info } },
            { "status.initializing",
              { UiText("Starting up", "시작 중"),
                UiText("Bringing up the Bluetooth stack.", "Bluetooth 스택을 시작하고 있습니다."),
                "",
                kGlyphSync, Tone::Info } },
            { "status.initializing_btstack",
              { UiText("Starting the dongle", "동글 시작 중"),
                UiText("Opening the USB Bluetooth dongle and loading its firmware.", "USB Bluetooth 동글을 열고 펌웨어를 불러옵니다."),
                UiText("This takes a second. Keep the dongle plugged in.", "동글을 연결한 상태로 기다리세요."),
                kGlyphSync, Tone::Info } },
            { "status.connecting_device",
              { UiText("Pairing with the headset", "헤드셋 페어링 중"),
                UiText("Negotiating the A2DP profile.", "A2DP 프로필을 협상하고 있습니다."),
                UiText("Keep the headset close, powered on and out of the case.", "헤드셋 전원을 켜고 케이스에서 꺼낸 뒤 가까이 두세요."),
                kGlyphSync, Tone::Info } },
            { "status.waiting_audio",
              { UiText("Waiting for audio", "오디오 입력 대기 중"),
                UiText("The A2DP stream is ready. Waiting for the first Windows audio packet.", "A2DP 준비가 끝났습니다. 첫 오디오 패킷을 기다립니다."),
                "", kGlyphSync, Tone::Info } },
            { "status.disconnecting",
              { UiText("Disconnecting", "연결 해제 중"),
                UiText("Releasing the current Bluetooth session.", "현재 Bluetooth 세션을 정리하고 있습니다."),
                "", kGlyphSync, Tone::Info } },
            { "status.initializing_audio",
              { UiText("Starting audio", "오디오 시작 중"),
                UiText("Opening Windows loopback capture and the audio encoder.", "Windows 루프백 캡처와 인코더를 시작합니다."),
                "",
                kGlyphSync, Tone::Info } },
            { "status.connected",
              { UiText("Connected", "연결됨"),
                UiText("The headset accepted the connection.", "헤드셋이 연결을 수락했습니다."),
                "",
                kGlyphCheck, Tone::Ok } },
            { "status.reconnected",
              { UiText("Reconnected", "다시 연결됨"),
                UiText("The headset link came back up.", "헤드셋 연결이 복구됐습니다."),
                "",
                kGlyphCheck, Tone::Ok } },
            { "status.connection_lost",
              { UiText("Connection lost", "연결 끊김"),
                UiText("The headset link dropped.", "헤드셋 연결이 끊겼습니다."),
                UiText("Reconnect, or move closer to the dongle.", "동글에 가까이 이동한 뒤 다시 연결하세요."),
                kGlyphWarning, Tone::Warn } },

            /* ---- actionable errors ---- */
            { "error.invalid_address",
              { UiText("Check the address", "주소를 확인하세요"),
                UiText("That Bluetooth address is not in the expected XX:XX:XX:XX:XX:XX form.", "Bluetooth 주소 형식은 XX:XX:XX:XX:XX:XX입니다."),
                UiText("Fix the address, then press 'Direct Connect'.", "주소를 수정한 뒤 주소로 연결을 누르세요."),
                kGlyphError, Tone::Error } },
            { "error.pairing_hint",
              { UiText("Bluetooth audio connection failed", "Bluetooth 오디오 연결 실패"),
                UiText("A2DP signaling or service discovery did not complete.", "A2DP 신호 연결 또는 서비스 검색을 완료하지 못했습니다."),
                UiText("Check the HCI and AVDTP status in the diagnostic log.", "진단 로그에서 HCI 및 AVDTP 상태를 확인하세요."),
                kGlyphError, Tone::Error } },
            { "error.no_compatible_codec",
              { UiText("No compatible codec", "호환 코덱 없음"),
                UiText("This headset does not offer a codec the app can use (SSC, AAC or SBC), so it cannot "
                "be streamed to.", "헤드셋이 앱에서 사용할 수 있는 SSC, AAC, SBC 코덱을 제공하지 않습니다."),
                UiText("Try another codec under 'Audio settings'. If none work, this headset is not supported.", "오디오 설정에서 지원 코덱을 확인하세요."),
                kGlyphError, Tone::Error } },
            { "error.btstack_init",
              { UiText("Dongle not available", "동글을 열 수 없음"),
                UiText("The USB Bluetooth dongle could not be opened, so no connection is possible.", "USB Bluetooth 동글을 열지 못했습니다."),
                UiText("Open 'Troubleshooting' and check the dongle shows 'WinUSB (Streaming mode)'. "
                "If needed, open the WinUSB setup instructions.", "문제 해결에서 동글의 WinUSB 상태와 설정 안내를 확인하세요."),
                kGlyphError, Tone::Error } },
            { "error.acl_connect",
              { UiText("Bluetooth link failed", "Bluetooth ACL 연결 실패"),
                UiText("The radio link could not be established. See the HCI status in diagnostics.", "무선 링크를 열지 못했습니다. 진단의 HCI 상태를 확인하세요."),
                "", kGlyphError, Tone::Error } },
            { "error.link_security",
              { UiText("Bluetooth link security failed", "Bluetooth 링크 보안 실패"),
                UiText("See the authentication and encryption events for the exact stage.", "진단의 인증 및 암호화 이벤트에서 실패 단계를 확인하세요."),
                "", kGlyphError, Tone::Error } },
            { "error.sdp_sink",
              { UiText("Audio service unavailable", "SDP 오디오 수신 서비스 미확인"),
                "", "", kGlyphError, Tone::Error } },
            { "error.bond_missing",
              { UiText("Saved link key unavailable", "저장된 링크 키를 사용할 수 없음"),
                "", "", kGlyphError, Tone::Error } },
            { "error.l2cap_connect",
              { UiText("L2CAP channel failed", "L2CAP 채널 연결 실패"),
                "", "", kGlyphError, Tone::Error } },
            { "error.signaling_unfinished",
              { UiText("Bluetooth signaling did not finish", "Bluetooth 시그널링 미완료"),
                UiText("The exact cause is unknown. See the last completed step in diagnostics.", "정확한 원인은 확인되지 않았습니다. 진단에서 마지막 완료 단계를 확인하세요."),
                "", kGlyphError, Tone::Error } },
            { "error.capability_incomplete",
              { UiText("Capability discovery incomplete", "코덱 기능 조회 미완료"),
                UiText("One or more SEP queries did not complete.", "일부 SEP 기능 조회가 완료되지 않았습니다."),
                "", kGlyphError, Tone::Error } },
            { "error.codec_configure",
              { UiText("Codec setup failed", "코덱 설정 실패"),
                UiText("The requested format could not be configured. See the AVDTP diagnostics.", "요청한 형식을 설정하지 못했습니다. AVDTP 진단 로그를 확인하세요."),
                "", kGlyphError, Tone::Error } },
            { "error.acl_credit_stall",
              { UiText("Bluetooth transport stalled", "Bluetooth 전송 정체"),
                UiText("The controller stopped returning ACL credits while audio was queued.", "오디오가 대기하는 동안 컨트롤러의 ACL 크레딧 반환이 멈췄습니다."),
                "", kGlyphError, Tone::Error } },
            { "status.acl_credit_recovery",
              { UiText("Recovering Bluetooth transport", "Bluetooth 전송 복구 중"),
                UiText("Reopening the affected Bluetooth link with the same audio settings.", "같은 오디오 설정으로 해당 Bluetooth 링크를 다시 엽니다."),
                "", kGlyphSync, Tone::Info } },
            { "error.avdtp_rejected",
              { UiText("Headset rejected AVDTP", "헤드셋이 AVDTP 요청을 거부함"),
                UiText("See the diagnostics for the command and peer error code.", "진단 로그에 거부된 명령과 상대 기기의 오류 코드가 기록됩니다."),
                "", kGlyphError, Tone::Error } },
            { "error.avdtp_released",
              { UiText("Signaling closed during configuration", "코덱 설정 중 연결 종료"),
                UiText("The AVDTP channel closed before the selected codec opened.", "선택한 코덱이 시작되기 전에 AVDTP 채널이 닫혔습니다."),
                "", kGlyphError, Tone::Error } },
            { "error.avdtp_timeout",
              { UiText("AVDTP setup timed out", "AVDTP 설정 시간 초과"),
                UiText("The selected codec did not finish configuration and Open.", "선택한 코덱의 설정과 Open 절차가 완료되지 않았습니다."),
                "", kGlyphError, Tone::Error } },
            { "error.codec_unimplemented",
              { UiText("Codec unavailable in this build", "이 빌드에서 사용할 수 없는 코덱"),
                UiText("A matching encoder and negotiation path are required.", "해당 코덱의 인코더와 협상 구현이 필요합니다."),
                "", kGlyphError, Tone::Error } },
            { "error.lhdc_unadvertised",
              { UiText("No LHDC endpoint reported", "현재 연결에서 LHDC SEP 미확인"),
                UiText("The peer did not report an LHDC codec for this session.", "이 세션에서 상대 기기의 LHDC 코덱 정보가 확인되지 않았습니다."),
                "", kGlyphError, Tone::Error } },
            { "error.lhdc_incompatible",
              { UiText("No compatible LHDC V5 format", "호환 LHDC V5 설정 없음"),
                UiText("The reported LHDC generation or format does not match this transmitter.", "광고된 LHDC 세대 또는 형식과 현재 송신 설정이 일치하지 않습니다."),
                "", kGlyphError, Tone::Error } },
            { "error.adaptive_unadvertised",
              { UiText("No Adaptive endpoint reported", "현재 연결에서 Adaptive SEP 미확인"),
                "", "", kGlyphError, Tone::Error } },
            { "error.adaptive_incompatible",
              { UiText("No compatible Adaptive format", "호환 Adaptive 설정 없음"),
                "", "", kGlyphError, Tone::Error } },
            { "error.adaptive_busy",
              { UiText("Adaptive endpoint is occupied", "Adaptive SEP 사용 중"),
                "", "", kGlyphError, Tone::Error } },
            { "error.adaptive_incomplete",
              { UiText("Adaptive capability search incomplete", "Adaptive 기능 조회 미완료"),
                "", "", kGlyphError, Tone::Error } },
            { "error.encoder_init",
              { UiText("Encoder could not start", "인코더를 시작할 수 없음"),
                UiText("The selected audio encoder failed to initialise.", "선택한 오디오 인코더를 초기화하지 못했습니다."),
                UiText("Check the activity log. For SSC, run the encoder self-test.",
                       "활동 로그를 확인하세요. SSC를 선택했다면 인코더 자체 테스트를 실행하세요."),
                kGlyphError, Tone::Error } },
            { "error.stream_start",
              { UiText("Could not start audio", "오디오를 시작할 수 없음"),
                UiText("The headset accepted the connection but the audio stream would not start.", "헤드셋이 연결을 수락했지만 오디오 스트림을 시작하지 못했습니다."),
                UiText("Disconnect and reconnect. If it repeats, unplug and replug the dongle.", "다시 연결하세요. 문제가 반복되면 동글을 뺐다가 연결하세요."),
                kGlyphError, Tone::Error } },
            { "error.wasapi_init",
              { UiText("Audio capture failed", "오디오 캡처 실패"),
                UiText("Windows loopback capture could not be opened, so there is no audio to stream.", "Windows 루프백 캡처를 열지 못했습니다."),
                UiText("Check that the default playback device is active and its format is set to 48 kHz.", "기본 재생 장치가 활성화됐는지, 형식이 48 kHz인지 확인하세요."),
                kGlyphError, Tone::Error } },
            { "error.encode_thread",
              { UiText("Encoder stopped", "인코더 중지됨"),
                UiText("The thread that encodes and sends audio stopped unexpectedly.", "오디오 인코딩 및 전송이 예기치 않게 중지됐습니다."),
                UiText("Read the activity log, then reconnect.", "활동 로그를 확인한 후 다시 연결하세요."),
                kGlyphError, Tone::Error } },
            { "error.speaker_mute",
              { UiText("Could not mute speakers", "스피커를 음소거하지 못했습니다."),
                UiText("Windows did not accept the mute request for the capture endpoint.", "Windows가 캡처 출력 장치의 음소거 요청을 처리하지 못했습니다."),
                UiText("Check the active Windows output device before reconnecting.", "Windows의 현재 출력 장치를 확인한 뒤 다시 연결하세요."),
                kGlyphError, Tone::Error } },
            { "error.reconnect_failed",
              { UiText("Reconnect failed", "재연결 실패"),
                UiText("Automatic reconnection gave up after several attempts.", "여러 차례 자동 재연결을 시도했지만 연결되지 않았습니다."),
                UiText("Press 'Reconnect Last', or scan again if the headset was reset.", "마지막 장치에 다시 연결하거나 헤드셋을 다시 검색하세요."),
                kGlyphError, Tone::Error } },
            { "error.btstack_crash_scan",
              { UiText("Bluetooth stack stopped while scanning", "검색 중 Bluetooth 스택 중지"),
                UiText("The Bluetooth stack stopped unexpectedly during the device scan.", "장치 검색 중 Bluetooth 스택이 예기치 않게 중지됐습니다."),
                UiText("Unplug and replug the dongle, then scan again.", "동글을 뺐다가 연결한 후 다시 검색하세요."),
                kGlyphError, Tone::Error } },
            { "error.btstack_crash_stream",
              { UiText("Bluetooth stack stopped while streaming", "스트리밍 중 Bluetooth 스택 중지"),
                UiText("The Bluetooth stack stopped unexpectedly, so audio stopped.", "Bluetooth 스택이 중지되어 오디오가 끊겼습니다."),
                UiText("Unplug and replug the dongle, then reconnect.", "동글을 뺐다가 연결한 후 다시 연결하세요."),
                kGlyphError, Tone::Error } },
            { "error.aac_unavailable",
              { UiText("AAC not available", "AAC를 사용할 수 없음"),
                UiText("This build has no AAC encoder, so the stream falls back to SBC.", "이 빌드에는 AAC 인코더가 없어 SBC를 사용합니다."),
                UiText("Prefer SSC (Samsung Scalable Codec) for the best quality on Galaxy earbuds.", "Galaxy 이어버드를 사용한다면 SSC를 선택할 수 있습니다."),
                kGlyphWarning, Tone::Warn } },
            { "error.virtual_capture_init",
              { UiText("Virtual audio device unavailable", "가상 오디오 장치를 사용할 수 없음"),
                UiText("The virtual audio endpoint needed to capture microphone input could not be created.", "마이크 입력 캡처에 필요한 가상 오디오 장치를 만들지 못했습니다."),
                UiText("Install the virtual output driver, or switch the capture mode to loopback.", "가상 출력 드라이버를 설치하거나 루프백 캡처로 전환하세요."),
                kGlyphError, Tone::Error } },
        };

        for (const auto& entry : kTable) {
            if (key == entry.first) return entry.second;
        }
        return kUnknown;
    }

    /* Base copy for a State enum value; per-key text from CopyForKey()
     * overrides detail/action when the service sent a known key. */
    StateCopy BaseCopyForState(A2dpService::State state)
    {
        switch (state) {
        case A2dpService::State::Connecting:
            return { UiText("Connecting...", "연결 중…"),
                UiText("Talking to the headset.", "헤드셋과 연결을 설정하고 있습니다."),
                UiText("Keep the headset close and powered on.", "헤드셋 전원을 켜고 가까이 두세요."),
                kGlyphSync, Tone::Info };
        case A2dpService::State::Streaming:
            return { UiText("Streaming audio", "오디오 스트리밍 중"),
                UiText("Windows audio is on its way to the headset.", "Windows 오디오를 헤드셋에 보내고 있습니다."),
                "",
                kGlyphCheck, Tone::Ok };
        case A2dpService::State::Reconnecting:
            return { UiText("Reconnecting...", "재연결 중…"),
                UiText("The link dropped; retrying automatically.", "연결이 끊겨 자동으로 다시 연결하고 있습니다."),
                UiText("If this keeps happening, press 'Reconnect Last'.", "반복되면 마지막 장치에 다시 연결을 누르세요."),
                kGlyphSync, Tone::Warn };
        case A2dpService::State::Error:
            return { UiText("Something went wrong", "작업 실패"),
                UiText("The last operation did not finish.", "이전 작업을 완료하지 못했습니다."),
                UiText("See the activity log below for the raw error.", "활동 로그에서 오류를 확인하세요."),
                kGlyphError, Tone::Error };
        case A2dpService::State::Idle:
        default:
            return { UiText("Ready", "준비됨"),
                UiText("Not connected to a device.", "연결된 장치가 없습니다."),
                UiText("Press 'Scan Devices' to look for headsets.", "장치 검색을 눌러 헤드셋을 찾으세요."),
                kGlyphInfo, Tone::Info };
        }
    }
}

namespace winrt::A2DPWBWinUI::implementation
{
    MainWindow::MainWindow()
    {
        InitializeComponent();

        VersionCreditText().Text(L"v" + AToW(std::string(APP_VERSION)) + L" \u00B7 by Salvetum");

        // Mica is decided after the settings load (ApplyBackdrop), because the
        // user can opt out and high contrast must win over the request.

        // Severity palette follows the effective theme (PLAN_UX_DESIGN Faz 3).
        try {
            auto root = this->Content().try_as<Microsoft::UI::Xaml::FrameworkElement>();
            if (root) {
                g_dark_theme =
                    (root.ActualTheme() == Microsoft::UI::Xaml::ElementTheme::Dark);
                root.ActualThemeChanged([](auto const& sender, auto const&) {
                        g_dark_theme = (sender.ActualTheme() ==
                                        Microsoft::UI::Xaml::ElementTheme::Dark);
                        RefreshSeverityBrushes();
                    });
            }
            RefreshSeverityBrushes();
        } catch (...) {}

        dispatcher_ = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();

        service_ = std::make_unique<A2dpService>();

        // Load settings and saved devices (mirrors wxWidgets MainFrame init)
        settings_.load();
        for (int32_t i = 0; i < static_cast<int32_t>(kThemeOptions.size()); ++i) {
            const auto& option = kThemeOptions[i];
            if (settings_.winui_theme == option.setting) {
                ThemeCombo().SelectedIndex(i);
                PageScroller().RequestedTheme(option.theme);
                SettingsSurface().RequestedTheme(option.theme);
                break;
            }
        }
        EqualizerButton().Content(box_value(UiText(L"Audio EQ", L"오디오 EQ")));
        ApplyDeviceEqualizer(settings_.last_device_mac);
        SscAutoBitrate().Content(box_value(UiText(L"Automatic bitrate", L"비트레이트 자동")));
        SscStableBitrate().Content(box_value(UiText(L"Stability first", L"안정성 우선")));
        SscQualityBitrate().Content(box_value(UiText(L"Quality first", L"음질 우선")));
        SscManualBitrate().Content(box_value(UiText(L"Manual bitrate", L"비트레이트 수동")));
        SscExperimentalBitrate().Content(box_value(UiText(L"Allow experimental SSC bitrate", L"실험용 SSC 고비트레이트 허용")));
        settings_.ssc_bitrate_mode = std::clamp(settings_.ssc_bitrate_mode, 0, 3);
        SscBitrateModeCombo().SelectedIndex(settings_.ssc_bitrate_mode);
        SscExperimentalBitrate().IsChecked(settings_.ssc_experimental_bitrate);
        BitrateSlider().IsEnabled(settings_.ssc_bitrate_mode == 3);
        CloseToTrayCheck().Content(box_value(UiText(L"Close to notification area", L"닫을 때 시스템 트레이로 숨기기")));
        StartWithWindowsCheck().Content(box_value(UiText(L"Start with Windows", L"Windows 시작 시 실행")));
        StartInTrayCheck().Content(box_value(UiText(L"Start in notification area", L"시스템 트레이에서 시작")));
        SscProbeCheck().Content(box_value(UiText(L"Record first 128 SSC frames for diagnosis", L"진단용 SSC 초기 128프레임 저장")));
        SscProbeCheck().IsChecked(settings_.capture_ssc_probe);

        CloseToTrayCheck().IsChecked(settings_.minimize_to_tray);
        StartWithWindowsCheck().IsChecked(settings_.start_with_windows);
        StartInTrayCheck().IsChecked(settings_.start_minimized);
        UpdateDeviceCompatibility();
        const auto buffer = std::clamp<uint32_t>(settings_.audio_buffer_ms, 10, 150);
        settings_.audio_buffer_ms = buffer;
        AudioBufferSlider().Value(buffer);
        const int inferred = buffer == 16 ? 0 : buffer == 40 ? 1 : buffer == 80 ? 2 : 3;
        AudioBufferPreset().SelectedIndex(settings_.audio_buffer_preset == 3 ? 3 : inferred);
        settings_.playback_volume_percent = std::min(settings_.playback_volume_percent, 100u);
        playbackVolume_ = settings_.playback_volume_percent;
        VolumeSlider().Value(playbackVolume_);
        VolumeBoostText().Text(UiText(L"Volume Boost · 0 dB (off)", L"추가 음량 증폭 · 0dB (꺼짐)"));
        RemoteVolumeText().Text(UiText(L"Device volume · unknown", L"기기 볼륨 · 미조회"));
        VolumeBoostSlider().ValueChanged([this](auto const&, auto const&) {
            const int db = static_cast<int>(VolumeBoostSlider().Value());
            VolumeBoostText().Text(db ? std::wstring(UiText(L"Volume Boost · +", L"추가 음량 증폭 · +")) + std::to_wstring(db) + L"dB"
                                      : UiText(L"Volume Boost · 0 dB (off)", L"추가 음량 증폭 · 0dB (꺼짐)"));
            service_->set_volume_boost(db);
            if (uiReady_ && !loadingDeviceAudio_ && !settings_.last_device_mac.empty()) {
                settings_.device_volume_boost[settings_.last_device_mac] = db;
                settings_.save();
            }
        });
        const auto adjustRemote = [this](int delta) {
            const auto reported = service_->reported_device_volume();
            const auto accepted = service_->step_device_volume(delta > 0);
            diagnostic::event(diagnostic::Severity::Info, "ui", "device_volume",
                std::string(delta > 0 ? "volume + clicked" : "volume - clicked") +
                " previous=" + (reported <= 127 ? std::to_string(reported) : "unknown") +
                " queued=" + std::to_string(accepted));
        };
        RemoteVolumeDown().Click([adjustRemote](auto const&, auto const&) { adjustRemote(-5); });
        RemoteVolumeUp().Click([adjustRemote](auto const&, auto const&) { adjustRemote(5); });
        VolumeValueText().Text(AToW(std::to_string(settings_.playback_volume_percent) + "%"));
        service_->set_playback_volume(settings_.playback_volume_percent);
        UpdateBufferState();
        A760AutoInitCheck().IsChecked(settings_.a760_auto_init);
        ExperimentalEngineItem().Content(box_value(UiText(L"Windows native SSC (experimental)", L"Windows 네이티브 SSC (실험용)")));
        SscEngineCombo().SelectedIndex(settings_.ssc_experimental_native ? 2 : settings_.ssc_native ? 1 : 0);
        service_->load_saved_devices();
        const auto adapter = FindRtl8761Adapter();
        const bool adapter_ready = adapter && adapter->status.mode == DongleDriverMode::WinUsbStream;
        const auto chip_pid = settings_.bt_chip_pid == 0 && adapter_ready
            ? adapter->firmware_pid : settings_.bt_chip_pid;
        service_->set_bt_chip_pid(chip_pid);
        service_->set_bt_chip_fw_stem(settings_.bt_chip_fw_stem);
        service_->set_debug_mode(settings_.debug_mode);
        service_->set_auto_mute_output(settings_.auto_mute_output);
        AutoMuteCheck().IsChecked(settings_.auto_mute_output);

        // State callback (worker thread â†’ UI)
        service_->set_state_callback([weak = get_weak(), queue = dispatcher_, service = service_.get()](A2dpService::State state, const std::string& text) {
            const auto generation = service->connection_generation();
            queue.TryEnqueue([weak, generation, state, text]() {
                if (auto captured = weak.get(); captured && !captured->trayExit_ &&
                    connection_session::current_generation(captured->service_->connection_generation(), generation) &&
                    state == captured->service_->state()) captured->UpdateUI(state, text);
            });
        });

        service_->set_standby_callback([weak = get_weak(), queue = dispatcher_] {
            queue.TryEnqueue([weak] {
                if (auto self = weak.get()) self->TryAutoConnect();
            });
        });
        service_->set_headset_status_callback([weak = get_weak(), queue = dispatcher_, service = service_.get()] {
            const auto generation = service->connection_generation();
            queue.TryEnqueue([weak, generation] {
                if (auto self = weak.get(); self && !self->trayExit_ &&
                    connection_session::current_generation(self->service_->connection_generation(), generation) &&
                    self->refreshDeviceControls_) self->refreshDeviceControls_();
            });
        });

        // Stream info callback (worker thread â†’ UI)
        service_->set_stream_info_callback([weak = get_weak(), queue = dispatcher_, service = service_.get()](const A2dpService::StreamInfo& info) {
            const auto generation = service->connection_generation();
            queue.TryEnqueue([weak, generation, info]() {
                auto captured = weak.get();
                if (!captured || captured->trayExit_ || !connection_session::current_generation(captured->service_->connection_generation(), generation) ||
                    captured->service_->state() != A2dpService::State::Streaming) return;
                if (captured->a760Active_) {
                    captured->AppendLog(LogTag::Data, "A760 stream: " + info.codec + " " +
                        std::to_string(info.sample_rate) + " Hz, capture " +
                        std::to_string(info.source_sample_rate) + " Hz, " +
                        std::to_string(info.bitrate_kbps) + " kbps");
                }
                captured->AppendLog(LogTag::Data, "UI active BTstack stream: peer=" +
                    captured->startingProfile_.device_address + " codec=" + info.codec +
                    " negotiated_hz=" + std::to_string(info.negotiated_rate) +
                    " input_bits=" + std::to_string(info.pcm_input_bits) +
                    " encoder_kbps=" + std::to_string(info.bitrate_kbps) +
                    " session=" + std::to_string(generation));
                captured->trayFormat_ = info.codec + " " + std::to_string(info.negotiated_rate) + " Hz " +
                    std::to_string(info.bitrate_kbps) + " kbps";
                captured->RefreshTray();
                const auto selected = captured->startingProfile_.codec;
                captured->CodecText().Text(AToW(std::string(UiText("Requested / negotiated: ", "선택 / 협상: ")) + selected + " / " + info.codec));
                captured->BitrateText().Text(UiText(L"Applied bitrate: ", L"적용 비트 전송률: ") + AToW(std::to_string(info.bitrate_kbps) + " kbps"));
                const auto hz = [](uint32_t rate) { return rate ? std::to_string(rate) + " Hz" : std::string("—"); };
                captured->SampleRateText().Text(UiText(L"Negotiated: ", L"협상: ") + AToW(hz(info.negotiated_rate)));
                std::string summary = info.codec;
                if (info.negotiated_rate) {
                    const auto rate = info.negotiated_rate;
                    summary += " · " + std::to_string(rate / 1000);
                    if (rate % 1000) {
                        auto fraction = std::to_string(1000 + rate % 1000).substr(1);
                        fraction.erase(fraction.find_last_not_of('0') + 1);
                        summary += "." + fraction;
                    }
                    summary += " kHz";
                }
                captured->StreamSummaryText().Text(AToW(summary));
                captured->StreamSummaryText().Visibility(Visibility::Visible);
                const auto rates = std::string(UiText("Requested / Windows mix / capture / encoder: ", "설정 / Windows 믹스 / 캡처 / 인코더: ")) +
                    (info.requested_rate ? hz(info.requested_rate) : UiText("Auto", "자동")) + " / " + hz(info.mix_rate) + " / " + hz(info.source_sample_rate) + " / " + hz(info.sample_rate);
                char format[256];
                snprintf(format, sizeof(format), UiText(
                    "Windows mix %s %u valid bits / %u-bit container | capture/mix %.6f | %u samples/channel per encode",
                    "Windows 믹스 %s 유효 %u비트 / 컨테이너 %u비트 | 캡처/믹스 %.6f | 인코딩 호출당 채널별 %u샘플"),
                    info.mix_integer_pcm ? "PCM" : "Float",
                    info.mix_valid_bits, info.mix_container_bits,
                    info.mix_rate ? static_cast<double>(info.source_sample_rate) / info.mix_rate : 0.0,
                    info.encoder_frame_samples);
                captured->RateDetailsText().Text(AToW(rates + "\n" + format + UiText(" | encoder PCM ", " | 인코더 PCM ") +
                    std::to_string(info.pcm_input_bits) + UiText(" valid bits / ", " 유효 비트 / ") +
                    std::to_string(info.pcm_container_bits) + UiText(" container bits | DSP PCM ", " 컨테이너 비트 | DSP PCM ") +
                    std::to_string(info.dsp_pcm_bits) + UiText(" bit", "비트")));
                captured->AppendLog(LogTag::Data, rates + UiText(" | negotiated ", " | 협상 ") + hz(info.negotiated_rate) + "\n" + format);
                captured->appliedBufferMs_ = info.applied_playout_ms;
                captured->UpdateBufferState();
                captured->activeRequestRate_ = info.requested_rate;
                captured->activeEncodedRate_ = info.sample_rate;
                captured->activeLdac_ = info.codec == "LDAC";
                captured->activeCodecName_ = info.codec;
                captured->activeBitrateKbps_ = info.bitrate_kbps;
                captured->UpdateQualityLabels();
                captured->ChannelsText().Text(UiText(L"Channels: ", L"채널: ") + AToW(std::to_string(info.channels)));

                if (info.source_sample_rate > 0) {
                    std::string src = std::to_string(info.source_sample_rate) + " Hz, "
                                    + std::to_string(info.source_channels) + " ch, "
                                    + std::to_string(info.source_bit_depth) + " bit";
                    captured->SourceInfoText().Text(UiText(L"Source: ", L"소스: ") + AToW(src));
                }
                /* Faz 1: explain what the numbers mean, not just show them. */
                std::string hint;
                if (info.sample_rate >= 96000 && info.codec == "SSC") {
                    hint = "96 kHz UHQ is upsampled from 48 kHz loopback capture; the headset must "
                           "advertise UHQ support or you will hear silence.";
                } else if (info.source_sample_rate > 0 &&
                           info.source_sample_rate != info.sample_rate) {
                    hint = "Capture and stream rates differ, so the audio is resampled before encoding.";
                } else {
                    hint = "Loopback capture is taken before the Windows volume mixer, so the speaker "
                           "volume slider does not change what the headset plays.";
                }
                if (auto h = captured->AudioStatusHintText()) h.Text(AToW(hint));
            });
        });

        // Live stats callback (worker thread â†’ UI, ~2 s cadence)
        service_->set_stats_callback([weak = get_weak(), queue = dispatcher_, service = service_.get()](const A2dpService::StreamStats& stats) {
            const auto generation = service->connection_generation();
            queue.TryEnqueue([weak, generation, stats]() {
                if (auto captured = weak.get(); captured && !captured->trayExit_ &&
                    connection_session::current_generation(captured->service_->connection_generation(), generation) &&
                    captured->service_->state() == A2dpService::State::Streaming) {
                    captured->UpdateStats(stats);
                    const int boost = static_cast<int>(captured->VolumeBoostSlider().Value());
                    if (boost) {
                        wchar_t label[128]{};
                        swprintf_s(label, UiText(L"Volume Boost +%d dB · Peak reduction %.1f dB · Clips %llu",
                                                 L"추가 음량 증폭 +%ddB · 피크 감쇄 %.1fdB · 클리핑 %llu"),
                                   boost, captured->service_->equalizer_limiter_db(),
                                   static_cast<unsigned long long>(captured->service_->equalizer_clips()));
                        captured->VolumeBoostText().Text(label);
                    }
                    const auto reported = captured->service_->reported_device_volume();
                    const bool step_down = captured->service_->can_step_device_volume(false);
                    const bool step_up = captured->service_->can_step_device_volume(true);
                    captured->RemoteVolumeDown().IsEnabled(step_down);
                    captured->RemoteVolumeUp().IsEnabled(step_up);
                    captured->RemoteVolumeText().Text(reported <= 127
                        ? std::wstring(UiText(L"Device volume · ", L"기기 볼륨 · ")) + std::to_wstring((reported * 100 + 63) / 127) + L"%"
                        : (step_down || step_up)
                            ? UiText(L"Device volume · relative commands", L"기기 볼륨 · 상대 명령")
                            : UiText(L"Device volume · unknown", L"기기 볼륨 · 미조회"));

                }
            });
        });

        service_->set_name_callback([weak = get_weak(), queue = dispatcher_](const std::string& address, const std::string& name) {
            queue.TryEnqueue([weak, address, name]() {
                auto self = weak.get();
                if (!self || self->trayExit_) return;
                const auto devices = self->service_->get_devices();
                const auto registered = std::find_if(devices.begin(), devices.end(), [&](const auto& entry) {
                    return entry.addr_str == address && entry.saved;
                });
                if (registered != devices.end() && registered->name != name)
                    self->service_->save_device(address.c_str(), name);
                if (self->startingProfile_.device_address == address) {
                    self->startingProfile_.device_name = name;
                    self->UpdateStatusDevice(name, address);
                }
                if (self->workingProfile_.device_address == address) self->workingProfile_.device_name = name;
                if (self->settings_.last_device_mac == address) self->RememberLastDevice(address, name);
                self->RefreshDeviceList();
            });
        });

        // Scan complete callback (worker thread â†’ UI)
        service_->set_scan_complete_callback([weak = get_weak(), queue = dispatcher_]() {
            queue.TryEnqueue([weak]() {
                auto captured = weak.get();
                if (!captured || captured->trayExit_) return;
                if (!captured->queuedReconnectAddress_.empty()) {
                    const auto address = std::exchange(captured->queuedReconnectAddress_, {});
                    const auto name = std::exchange(captured->queuedReconnectName_, {});
                    captured->LoadDeviceAudio(address, true);
                    captured->StartStream(address, name, UiText("Manual connection", "수동 연결"));
                    return;
                }
                auto devices = captured->service_->get_devices();
                captured->RefreshConnectionActions();
                if (devices.empty()) {
                    captured->AppendLog(LogTag::Warn, "No devices found.");
                } else {
                    captured->AppendLog(LogTag::Ok, "Found " + std::to_string(devices.size()) + " device(s).");
                    captured->RefreshDeviceList();
                    const auto last = std::find_if(devices.begin(), devices.end(), [&](const auto& device) {
                        return device.addr_str == captured->settings_.last_device_mac && !device.name.empty();
                    });
                    if (last != devices.end() && last->name != captured->settings_.last_device_name) {
                        captured->settings_.last_device_name = last->name;
                        captured->settings_.save();
                        captured->UpdateStatusDevice(last->name, last->addr_str);
                    }
                }
            });
        });

        DiagnosticLevelCombo().Header(box_value(UiText(L"Diagnostic detail", L"진단 로그 수준")));
        for (const auto label : {UiText(L"General", L"일반"), UiText(L"Detailed", L"상세"), UiText(L"Protocol trace", L"프로토콜 추적")})
            DiagnosticLevelCombo().Items().Append(box_value(label));
        DiagnosticLevelCombo().SelectedIndex(settings_.diagnostic_level);
        diagnostic::set_level(static_cast<diagnostic::Level>(settings_.diagnostic_level));
        OpenDiagnosticFolderButton().Content(box_value(UiText(L"Open log folder", L"로그 폴더 열기")));

        AppendLog(LogTag::Data, "Settings loaded. Chip PID: 0x" + [&]() {
            char buf[8]; snprintf(buf, sizeof(buf), "%04X", settings_.bt_chip_pid); return std::string(buf);
        }() + ", FW stem: " + (settings_.bt_chip_fw_stem.empty() ? "(none)" : settings_.bt_chip_fw_stem) + ". Ready.");

        // Last-device / auto-connect UI state (persisted in settings.json)
        autoAdapterReady_ = adapter_ready;
        for (const auto label : {UiText(L"Smart auto-connect", L"스마트 자동 연결"),
                                 UiText(L"Last device only", L"마지막 장치만 자동 연결"),
                                 UiText(L"Auto-connect off", L"자동 연결 사용 안 함")})
            AutoConnectModeCombo().Items().Append(box_value(label));
        AutoConnectModeCombo().Header(box_value(UiText(L"Automatic Bluetooth connection", L"Bluetooth 자동 연결")));
        AutoConnectModeCombo().SelectedIndex(settings_.auto_connect_mode);
        DeviceAutoConnectCombo().Header(box_value(UiText(L"Selected device auto-connect", L"선택 장치 자동 연결")));
        for (const auto label : {UiText(L"Blocked", L"차단"), UiText(L"Allowed", L"허용"), UiText(L"Preferred", L"우선 연결")})
            DeviceAutoConnectCombo().Items().Append(box_value(label));
        AdaptiveReprobeButton().Content(box_value(UiText(L"Retry aptX Adaptive discovery", L"aptX Adaptive 호환성 재탐색")));
        for (const auto& [address, priority] : settings_.auto_connect_devices)
            autoConnect_.set_allowed(address, priority >= 0);
        UpdateStatusDevice(settings_.last_device_name, settings_.last_device_mac);

        /* Appearance (PLAN_UX_DESIGN Faz 3). Set the control values without
         * letting the change handler save them straight back, then decide the
         * backdrop once the user preference is known. */
        MicaCheck().IsChecked(settings_.mica_enabled);
        ReduceMotionCheck().IsChecked(settings_.reduce_motion);
        g_reduce_motion = settings_.reduce_motion;
        ApplyBackdrop();

        // Detect the dongle's driver mode (WinUSB vs BTHUSB) once at startup
        RefreshDriverMode();

        // Normalize bit-depth control after UI is fully loaded
        uiReady_ = true;
        SetSscBusy(false);
        UpdateBitDepthForCodec();
        RefreshDeviceList();
        LoadDeviceAudio(settings_.last_device_mac);
        UpdateQualityLabels();

        /* Plan Faz 2: nothing pushes stats while the stream is stopped, so the
         * freshness label and the "grey out stale values" rule need their own
         * heartbeat to stay honest. */
        if (auto dq = dispatcher_) {
            freshness_timer_ = dq.CreateTimer();
            freshness_timer_.Interval(std::chrono::milliseconds(1000));
            freshness_timer_.Tick([this](Microsoft::UI::Dispatching::DispatcherQueueTimer const&,
                                         IInspectable const&) {
                if (!trayHidden_) UpdateFreshness();
                if (appliedProfileUntil_ && GetTickCount64() >= appliedProfileUntil_) {
                    AppliedProfileText().Visibility(Visibility::Collapsed);
                    appliedProfileUntil_ = 0;
                }
                if (trayExit_ || a760Busy_ || sscBusy_ || applyingAudioSettings_) return;
                const bool busy = service_->bluetooth_busy();
                if ((a760Active_ || is_portable() || a760ReplugPending_) && GetTickCount64() >= adapterProbeAt_) {
                    adapterProbeAt_ = GetTickCount64() + 4000;
                    const bool present = detect_dongle_driver(A760_VID, A760_PID).mode == DongleDriverMode::WinUsbStream;
                    if (!present && !a760ReplugPending_) {
                        a760ReplugPending_ = true;
                        autoAdapterReady_ = false;
                        if (busy && a760Active_ && !service_->is_scanning()) {
                            AppendLog(LogTag::Warn, UiText("A760 detached. Waiting for it to return.", "A760 연결이 끊겼습니다. 다시 연결될 때까지 기다립니다."));
                            service_->stop_streaming();
                        }
                    }
                    if (present && !busy && a760ReplugPending_) {
                        a760ReplugPending_ = false;
                        autoConnect_.reset_attempts(GetTickCount64());
                        InitializeA760(true);
                        return;
                    }
                }
                TryAutoConnect();
            });
            freshness_timer_.Start();
        }
        UpdateFreshness();

        UpdateIncomingPermission();
        if (detect_dongle_driver(A760_VID, A760_PID).mode == DongleDriverMode::WinUsbStream) {
            autoAdapterReady_ = false;
            dispatcher_.TryEnqueue([weak = get_weak()] {
                if (auto self = weak.get()) self->InitializeA760(true);
            });
        } else if (is_portable()) {
            const auto driver = detect_dongle_driver(A760_VID, A760_PID);
            const auto message = driver.mode == DongleDriverMode::NotPresent
                ? UiText("Connect the ipTIME BT60XR A760 and reopen the app.", "ipTIME BT60XR A760을 연결한 후 앱을 다시 여세요.")
                : UiText("A760 driver service: ", "A760 드라이버 서비스: ") + driver.service +
                  UiText(". For WinUSB setup, see Troubleshooting and select only USB\\VID_0BDA&PID_A760&REV_0200.",
                         ". 문제 해결의 WinUSB 안내를 열고 Zadig에서 USB\\VID_0BDA&PID_A760&REV_0200 장치만 선택하세요.");
            ShowA760Result(message);
            a760ReplugPending_ = driver.mode == DongleDriverMode::NotPresent;
        } else if (autoAdapterReady_) {
            autoAdapterReady_ = false;
            PrepareBluetoothStandby();
        }
    }

    MainWindow::~MainWindow()
    {
        if (freshness_timer_) freshness_timer_.Stop();
        if (trayHwnd_) {
            NOTIFYICONDATAW icon{sizeof(icon)};
            icon.hWnd = trayHwnd_;
            icon.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &icon);
            RemovePropW(trayHwnd_, InstanceWindowProperty());
            RemoveWindowSubclass(trayHwnd_, TrayWindowProc, 1);
        }
        if (service_) {
            service_->stop_streaming();
        }
    }

    void MainWindow::ShowAtLaunch(HWND hwnd, bool startInTray, bool resumeSetup)
    {
        trayHwnd_ = hwnd;
        if (trayHwnd_ &&
            SetWindowSubclass(trayHwnd_, TrayWindowProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            SetPropW(trayHwnd_, InstanceWindowProperty(), reinterpret_cast<HANDLE>(1));
            RefreshTray();
        } else trayHwnd_ = nullptr;
        wchar_t runValue[32768]{};
        DWORD valueBytes = sizeof(runValue);
        settings_.start_with_windows = !is_portable() && RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"SSCOnWindows", RRF_RT_REG_SZ,
            nullptr, runValue, &valueBytes) == ERROR_SUCCESS && *runValue;
        uiReady_ = false;
        StartWithWindowsCheck().IsChecked(settings_.start_with_windows);
        StartWithWindowsCheck().IsEnabled(!is_portable());
        uiReady_ = true;
        Activate();
        if (!is_portable() && (resumeSetup || (!settings_.first_run_done && settings_.last_device_mac.empty()))) {
            dispatcher_.TryEnqueue([weak = get_weak()] {
                if (auto self = weak.get()) self->ShowFirstRun();
            });
        } else if (startInTray || (settings_.start_minimized && settings_.minimize_to_tray)) {
            HideToTray();
        }
    }

    void MainWindow::RefreshTray()
    {
        if (!trayHwnd_) return;
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = trayHwnd_;
        data.uID = 1;
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        data.uCallbackMessage = WM_APP + 42;
        const auto dpi = GetDpiForWindow(trayHwnd_);
        const auto pixels = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
        data.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON),
                                                  IMAGE_ICON, pixels, pixels, LR_SHARED));
        std::wstring tooltip = L"SSCOnWindows";
        if (trayState_ == A2dpService::State::Streaming)
            tooltip = AToW(settings_.last_device_name + " | " + trayFormat_).c_str();
        wcsncpy_s(data.szTip, tooltip.c_str(), _TRUNCATE);
        trayRegistered_ = Shell_NotifyIconW(trayRegistered_ ? NIM_MODIFY : NIM_ADD, &data) != FALSE;
        if (!trayRegistered_ && trayHidden_) RestoreFromTray();
    }

    bool MainWindow::HideToTray()
    {
        if (!trayRegistered_) RefreshTray();
        if (!trayRegistered_) return false;
        trayHidden_ = true;
        ShowWindow(trayHwnd_, SW_HIDE);
        return true;
    }

    void MainWindow::RestoreFromTray()
    {
        if (!trayHwnd_) return;
        trayHidden_ = false;
        ShowWindow(trayHwnd_, SW_RESTORE);
        SetForegroundWindow(trayHwnd_);
        if (!graphStats_.empty()) {
            const auto last = graphStats_.back();
            UpdateStats(last, true);
        }
        UpdateFreshness();
    }

    void MainWindow::ShowTrayMenu()
    {
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, 1, UiText(L"Open SSCOnWindows", L"SSCOnWindows 열기"));
        const wchar_t *status = trayState_ == A2dpService::State::Streaming ? (IsKorean() ? L"재생 중" : L"Streaming") :
           trayState_ == A2dpService::State::Connecting || trayState_ == A2dpService::State::Reconnecting ?
             (IsKorean() ? L"연결 중" : L"Connecting") : trayState_ == A2dpService::State::Error ?
             (IsKorean() ? L"연결 실패" : L"Connection failed") : (IsKorean() ? L"연결 안 됨" : L"Disconnected");
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 2, status);
        if (trayState_ == A2dpService::State::Streaming) {
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 3, AToW(settings_.last_device_name).c_str());
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 4, AToW(trayFormat_).c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (isStreaming_ || settings_.last_device_mac.empty() ? MF_GRAYED : 0), 5,
                    UiText(L"Connect last device", L"마지막 장치 연결"));
        AppendMenuW(menu, MF_STRING | (!isStreaming_ ? MF_GRAYED : 0), 6,
                    UiText(L"Disconnect", L"연결 해제"));
        AppendMenuW(menu, MF_STRING, 7, (playbackVolume_ ?
                    UiText(L"Mute", L"음소거") : UiText(L"Unmute", L"음소거 해제")));
        AppendMenuW(menu, MF_STRING, 8, UiText(L"Exit", L"완전 종료"));
        POINT point{};
        GetCursorPos(&point);
        SetForegroundWindow(trayHwnd_);
        const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                            point.x, point.y, 0, trayHwnd_, nullptr);
        DestroyMenu(menu);
        PostMessageW(trayHwnd_, WM_NULL, 0, 0);
        switch (command) {
        case 1: RestoreFromTray(); break;
        case 5: OnReconnectLastClick(nullptr, nullptr); break;
        case 6: StopStream(); break;
        case 7: VolumeSlider().Value(playbackVolume_ ? 0 : muteRestore_); break;
        case 8: trayExit_ = true; PostMessageW(trayHwnd_, WM_CLOSE, 0, 0); break;
        }
    }

    LRESULT CALLBACK MainWindow::TrayWindowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp,
                                                UINT_PTR id, DWORD_PTR context)
    {
        auto &self = *reinterpret_cast<MainWindow *>(context);
        static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        if (message == WM_CLOSE) {
            if (!self.trayExit_ && self.settings_.minimize_to_tray && self.HideToTray()) return 0;
            self.trayExit_ = true;
            if (self.settingsWindow_) self.settingsWindow_.Close();
            if (self.equalizerWindow_) self.equalizerWindow_.Close();
            if (self.service_) self.service_->stop_streaming_and_wait();
        }
        if (message == RestoreMessage()) {
            self.RestoreFromTray();
            if (wp & 1) self.ShowFirstRun();
            if (wp & 2) self.OnEqualizerClick(nullptr, nullptr);
            return 0;
        }
        if (message == taskbarCreated) {
            self.trayRegistered_ = false;
            self.RefreshTray();
        }
        if (message == WM_APP + 42) {
            if (lp == WM_LBUTTONDBLCLK) self.RestoreFromTray();
            if (lp == WM_RBUTTONUP) self.ShowTrayMenu();
            return 0;
        }
        if (message == WM_POWERBROADCAST && (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)) {
            self.autoConnect_.reset_attempts(GetTickCount64());
        }
        if (message == WM_ENDSESSION && wp) {
            self.trayExit_ = true;
            if (self.service_) self.service_->stop_streaming_and_wait();
        }
        if (message == WM_NCDESTROY) {
            NOTIFYICONDATAW data{sizeof(data)};
            data.hWnd = hwnd;
            data.uID = 1;
            Shell_NotifyIconW(NIM_DELETE, &data);
            RemovePropW(hwnd, InstanceWindowProperty());
            RemoveWindowSubclass(hwnd, TrayWindowProc, id);
            self.trayHwnd_ = nullptr;
            self.trayRegistered_ = false;
        }
        return DefSubclassProc(hwnd, message, wp, lp);
    }

    void MainWindow::OnBackgroundSettings(IInspectable const&, RoutedEventArgs const&)
    {
        if (!uiReady_) return;
        settings_.minimize_to_tray = CloseToTrayCheck().IsChecked().Value();
        settings_.start_minimized = StartInTrayCheck().IsChecked().Value();
        settings_.capture_ssc_probe = SscProbeCheck().IsChecked().Value();
        const bool startup = StartWithWindowsCheck().IsChecked().Value();
        if (!is_portable() && startup != settings_.start_with_windows) {
            HKEY key = nullptr;
            LSTATUS result = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                                          0, KEY_SET_VALUE, &key);
            if (result == ERROR_SUCCESS) {
                wchar_t executable[32768]{};
                if (startup) {
                    const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
                    if (!length || length >= ARRAYSIZE(executable)) result = ERROR_INSUFFICIENT_BUFFER;
                    else {
                        const std::wstring command = L"\"" + std::wstring(executable, length) + L"\"";
                        result = RegSetValueExW(key, L"SSCOnWindows", 0, REG_SZ,
                            reinterpret_cast<const BYTE *>(command.c_str()),
                            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
                    }
                } else {
                    result = RegDeleteValueW(key, L"SSCOnWindows");
                    if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
                }
                RegCloseKey(key);
            }
            if (result == ERROR_SUCCESS) settings_.start_with_windows = startup;
            else {
                AppendLog(LogTag::Error, "Windows startup registration: " + std::to_string(result));
                StartWithWindowsCheck().IsChecked(settings_.start_with_windows);
            }
        }
        settings_.save();
    }

    void MainWindow::UpdateDeviceCompatibility()
    {
        DeviceRecognitionText().Text(UiText(L"Device model recognition is automatic during connection.", L"연결할 때 기기 모델을 자동으로 확인합니다."));
    }

    std::vector<auto_connect::Device> MainWindow::AutoConnectDevices() const
    {
        std::vector<auto_connect::Device> result;
        if (!service_) return result;
        for (const auto& device : service_->get_devices()) {
            if (!device.saved) continue;
            const auto priority = settings_.auto_connect_devices.find(device.addr_str);
            result.push_back({device.addr_str, device.name,
                              priority == settings_.auto_connect_devices.end() ? 0 : priority->second});
        }
        return result;
    }

    void MainWindow::UpdateIncomingPermission()
    {
        if (!service_) return;
        const auto mode = static_cast<auto_connect::Mode>(settings_.auto_connect_mode);
        std::vector<auto_connect::IncomingPeer> peers;
        for (const auto& device : AutoConnectDevices()) {
            if (autoConnect_.allowed(mode, device.address, settings_.last_device_mac))
                peers.push_back({device.address, connection_session::authenticate_before_profile(device.name)});
        }
        service_->set_auto_connect_mode(mode);
        service_->allow_incoming_peers(peers);
    }

    winrt::fire_and_forget MainWindow::PrepareBluetoothStandby()
    {
        auto lifetime = get_strong();
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        const bool ready = service_->prepare_standby();
        co_await ui;
        if (trayExit_) co_return;
        autoAdapterReady_ = ready;
        autoConnect_.reset_attempts(GetTickCount64());
        if (ready) {
            if (settings_.auto_connect_mode != 2 && !service_->bluetooth_busy())
                UpdateStatusCard(A2dpService::State::Idle, "status.waiting_saved_device");
            TryAutoConnect();
        }
    }

    void MainWindow::TryAutoConnect()
    {
        if (!service_ || !autoAdapterReady_ || a760ReplugPending_ || service_->bluetooth_busy() ||
            isStreaming_ || releasingSession_ || trayExit_ || a760Busy_ || sscBusy_ ||
            applyingAudioSettings_ || pendingAudioSettings_ || restoringAudioSettings_ || firstRunShowing_ ||
            !queuedReconnectAddress_.empty()) return;
        const auto mode = static_cast<auto_connect::Mode>(settings_.auto_connect_mode);
        if (mode == auto_connect::Mode::Off) return;
        const auto devices = AutoConnectDevices();
        auto incoming = service_->pending_incoming_peer();
        std::transform(incoming.begin(), incoming.end(), incoming.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const auto now = GetTickCount64();
        if (auto observed = service_->take_standby_observations()) {
            for (auto& address : *observed)
                std::transform(address.begin(), address.end(), address.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            autoConnect_.observe(*observed, now);
            diagnostic::event(diagnostic::Severity::Debug, "ui", "standby_observation",
                              "registered_candidates=" + std::to_string(devices.size()) +
                              " observed=" + std::to_string(observed->size()) +
                              " mode=" + std::to_string(settings_.auto_connect_mode));
        }
        if (incoming.empty() && service_->standby_outbound_blocked()) return;
        const auto* next = autoConnect_.next(devices, mode, settings_.last_device_mac, incoming, now);
        if (!next) return;
        diagnostic::event(diagnostic::Severity::Info, "ui", "auto_connect_candidate",
                          "peer=" + next->address + (next->address == incoming ? " source=incoming" : " source=observed") +
                          " selected=" + (hasSelectedDevice_ ? selectedDevice_.addr_str : std::string("none")));
        LoadDeviceAudio(next->address, true);
        if (StartStream(next->address, next->name, next->address == incoming
            ? UiText("Registered device requested connection", "등록 장치의 연결 요청")
            : UiText("Auto-connect candidate", "자동 연결 후보"), true))
            autoConnect_.attempted(next->address, now, next->address == incoming);
    }

    void MainWindow::RefreshDeviceAutoConnect()
    {
        if (!DeviceAutoConnectCombo()) return;
        updatingAutoConnect_ = true;
        const bool saved = hasSelectedDevice_ && selectedDevice_.saved;
        DeviceAutoConnectCombo().IsEnabled(saved);
        const auto priority = settings_.auto_connect_devices.find(selectedDevice_.addr_str);
        DeviceAutoConnectCombo().SelectedIndex(saved
            ? (priority == settings_.auto_connect_devices.end() ? 1 : std::clamp(priority->second + 1, 0, 2)) : -1);
        AdaptiveReprobeButton().IsEnabled((saved || isStreaming_) && (AdaptiveEncoder::available() || AdaptiveEncoder::r1_available()));
        updatingAutoConnect_ = false;
    }

    void MainWindow::OnDeviceAutoConnectChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_ || updatingAutoConnect_ || !hasSelectedDevice_ || !selectedDevice_.saved) return;
        const int choice = DeviceAutoConnectCombo().SelectedIndex();
        if (choice < 0) return;
        settings_.auto_connect_devices[selectedDevice_.addr_str] = choice - 1;
        autoConnect_.set_allowed(selectedDevice_.addr_str, choice != 0);
        UpdateIncomingPermission();
        settings_.save();
    }

    void MainWindow::RefreshConnectionActions()
    {
        if (!uiReady_ || !service_) return;
        const bool scanning = service_->is_scanning();
        const bool idle = trayState_ == A2dpService::State::Idle || trayState_ == A2dpService::State::Error;
        const bool available = !a760Busy_ && !sscBusy_ && !applyingAudioSettings_;
        auto caption = UiText(L"Scan Devices", L"장치 검색");
        bool enabled = available;
        if (releasingSession_) {
            caption = UiText(L"Disconnecting…", L"연결 해제 중…");
            enabled = false;
        } else if (trayState_ == A2dpService::State::Streaming) {
            const bool switching = hasSelectedDevice_ && selectedDevice_.addr_str != startingProfile_.device_address;
            caption = switching ? UiText(L"Switch device", L"선택 장치로 전환") : UiText(L"Disconnect", L"연결 끊기");
        } else if (!idle) {
            caption = UiText(L"Cancel", L"연결 취소");
        } else if (hasSelectedDevice_) {
            caption = UiText(L"Connect", L"연결");
        } else if (scanning) {
            caption = UiText(L"Searching…", L"검색 중…");
            enabled = false;
        }
        ConnectButton().Content(box_value(caption));
        ConnectButton().IsEnabled(enabled);
        ScanButton().IsEnabled(available && idle && !scanning && !releasingSession_);
        ReconnectLastButton().IsEnabled(available && idle && !scanning && !releasingSession_ && !settings_.last_device_mac.empty());
    }

    void MainWindow::OnScanClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!service_ || applyingAudioSettings_ || a760Busy_ || sscBusy_ || service_->bluetooth_busy() || releasingSession_) return;

        AppendLog(UiText("Scanning for Bluetooth audio devices (about 8 seconds)…", "Bluetooth 오디오 장치를 검색하고 있습니다. 약 8초 걸립니다."));
        RefreshDeviceList();
        service_->start_scan();
        RefreshConnectionActions();
        // Scan result handled by scan_complete_callback (wired in constructor)
    }

    void MainWindow::OnConnectClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!service_ || a760Busy_ || sscBusy_) return;
        if (releasingSession_ || applyingAudioSettings_) return;
        if (trayState_ == A2dpService::State::Connecting || trayState_ == A2dpService::State::Reconnecting) {
            StopStream();
            return;
        }
        if (service_->bluetooth_busy() && !service_->is_scanning()) {
            const bool switching = hasSelectedDevice_ && selectedDevice_.addr_str != startingProfile_.device_address;
            StopStream();
            if (switching) {
                queuedReconnectAddress_ = selectedDevice_.addr_str;
                queuedReconnectName_ = selectedDevice_.name;
            }
            return;
        }
        if (!hasSelectedDevice_) {
            OnScanClick(nullptr, nullptr);
            return;
        }
        if (service_->is_scanning()) {
            queuedReconnectAddress_ = selectedDevice_.addr_str;
            queuedReconnectName_ = selectedDevice_.name;
            service_->cancel_scan();
            return;
        }
        if (audioSettingsAddress_ != selectedDevice_.addr_str)
            LoadDeviceAudio(selectedDevice_.addr_str, true);
        StartStream(selectedDevice_.addr_str, selectedDevice_.name, UiText("Connect", "연결"));
    }

    void MainWindow::OnDirectConnectClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!service_ || applyingAudioSettings_ || a760Busy_ || sscBusy_) return;

        // Read MAC from text box
        auto macHstring = MacAddressBox().Text();
        std::string mac = WToA(macHstring);
        if (mac.empty() || mac.size() < 17) {
            AppendLog(LogTag::Error, UiText("Invalid MAC address.", "MAC 주소가 올바르지 않습니다."));
            return;
        }

        // Validate MAC format
        unsigned int a[6];
        if (sscanf_s(mac.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x",
                     &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) != 6) {
            AppendLog(LogTag::Error, UiText("Invalid MAC format. Use XX:XX:XX:XX:XX:XX.", "MAC 주소는 XX:XX:XX:XX:XX:XX 형식으로 입력하세요."));
            return;
        }

        // Convert to uppercase
        for (auto& c : mac) c = (char)toupper((unsigned char)c);

        std::string name = mac;
        for (const auto& device : service_->get_devices()) {
            if (device.addr_str == mac && !device.name.empty()) {
                name = device.name;
                break;
            }
        }
        if (service_->bluetooth_busy() && !service_->is_scanning()) {
            StopStream();
            queuedReconnectAddress_ = mac;
            queuedReconnectName_ = name;
            return;
        }
        if (service_->is_scanning()) {
            queuedReconnectAddress_ = mac;
            queuedReconnectName_ = name;
            service_->cancel_scan();
            return;
        }
        if (audioSettingsAddress_ != mac) LoadDeviceAudio(mac, true);
        StartStream(mac, name, UiText("Direct connect", "주소로 연결"));
    }

    void MainWindow::OnClearLogClick(IInspectable const&, RoutedEventArgs const&)
    {
        LogLines().Children().Clear();
    }

    void MainWindow::OnDeviceSelectionChanged(IInspectable const&, Controls::SelectionChangedEventArgs const&)
    {
        if (!uiReady_ || !service_) return;
        const auto devices = service_->get_devices();
        auto row = DeviceListView().SelectedItem().try_as<Controls::ListViewItem>();
        const auto address = row ? WToA(unbox_value<hstring>(row.Tag())) : std::string{};
        const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& entry) {
            return entry.addr_str == address;
        });

        const bool busy = service_->bluetooth_busy();
        if (device != devices.end()) {
            selectedDevice_ = *device;
            hasSelectedDevice_ = true;
            if (!isStreaming_ && !busy) LoadDeviceAudio(selectedDevice_.addr_str, true);
            UpdateDeviceCompatibility();
            if (!isStreaming_ && !busy && trayState_ == A2dpService::State::Idle)
                UpdateStatusDevice(selectedDevice_.name, selectedDevice_.addr_str);
            AppendLog(LogTag::Data, "Selected: " + selectedDevice_.name);
            diagnostic::event(diagnostic::Severity::Debug, "ui", "select_device", "selected=" + selectedDevice_.addr_str +
                              " active=" + (isStreaming_ ? startingProfile_.device_address : std::string{}));
        } else {
            hasSelectedDevice_ = false;
            UpdateDeviceCompatibility();
            if (!busy && trayState_ == A2dpService::State::Idle)
                UpdateStatusDevice(settings_.last_device_name, settings_.last_device_mac);
        }
        RefreshDeviceAutoConnect();
        UpdateDeviceCaps();
        RefreshConnectionActions();
    }

    namespace {
        // Keep persisted profile ids independent of the visual row order.
        constexpr std::array<int, 14> codecRows{4, 2, 5, 1, 0, 9, 10, 3, 6, 7, 8, 11, 12, 13};
        constexpr std::array<int, 4> qualityRows{3, 0, 1, 2};
        template<size_t N> int RowFor(const std::array<int, N>& rows, int id) {
            return static_cast<int>(std::find(rows.begin(), rows.end(), id) - rows.begin());
        }
    }

    void MainWindow::UpdateQualityLabels()
    {
        const bool ldac = selectedCodecIndex_ == 3;
        const bool aac = selectedCodecIndex_ == 1;
        const bool fixed = (selectedCodecIndex_ >= 5 && selectedCodecIndex_ <= 8) || selectedCodecIndex_ == 11 || selectedCodecIndex_ == 13;
        auto quality = QualityCombo();
        const auto choice = quality.SelectedIndex();
        const auto aptxName = selectedCodecIndex_ == 6 ? "aptX" : selectedCodecIndex_ == 7 ? "aptX HD" : "aptX Low Latency";
        unsigned rate = SelectedSampleRate();
        if (!rate && ((ldac && activeLdac_) || (fixed && activeCodecName_ == aptxName)))
            rate = activeEncodedRate_;
        const auto ldacBase = ldac::bitrate_base(rate);
        const auto option = [&](int index, std::wstring label) {
            auto item = quality.Items().GetAt(index).as<ComboBoxItem>();
            if (unbox_value<hstring>(item.Content()) == hstring(label)) return;
            // WinUI caches selected content for the closed combo box.
            if (index == choice) quality.SelectedIndex(-1);
            item.Content(box_value(hstring(label)));
        };

        updatingQualityLabels_ = true;
        quality.Items().GetAt(0).as<ComboBoxItem>().IsEnabled(ldac);
        option(0, ldac ? UiText(L"Auto · adaptive bitrate", L"자동 · 가변 전송률") :
                         UiText(L"Auto · unavailable", L"자동 · 미지원"));
        const std::array<int, 3> aacTargets{256, 192, 128};
        const wchar_t* labels[]{UiText(L"High", L"높음"), UiText(L"Standard", L"표준"), UiText(L"Mobile", L"모바일")};
        for (int id = 0; id < 3; ++id) {
            std::wstring label = labels[id];
            if (aac) label += L" · " + std::to_wstring(aacTargets[id]) + UiText(L" kbps target", L" kbps 목표");
            if (ldacBase && ldac) label += L" · " + std::to_wstring(ldacBase * (3 - id)) + L" kbps";
            if (ldac && !ldacBase) label += L" · " + std::to_wstring(303 * (3 - id)) + L"/" +
                std::to_wstring(330 * (3 - id)) + L" kbps";
            option(RowFor(qualityRows, id), std::move(label));
        }
        if (quality.SelectedIndex() != choice) quality.SelectedIndex(choice);
        updatingQualityLabels_ = false;
        quality.Visibility(fixed ? Visibility::Collapsed : Visibility::Visible);
        FixedQualityText().Visibility(fixed ? Visibility::Visible : Visibility::Collapsed);
        std::wstring fixedRate;
        if (selectedCodecIndex_ >= 6 && selectedCodecIndex_ <= 8) {
            if (rate == 44100 || rate == 48000) {
                const auto tenths = rate * aptx::bits_per_stereo_sample(aptx::codecs[selectedCodecIndex_ - 6].kind) / 100;
                fixedRate = std::to_wstring(tenths / 10);
                if (tenths % 10) fixedRate += L"." + std::to_wstring(tenths % 10);
            } else {
                fixedRate = selectedCodecIndex_ == 7 ? L"529.2/576" : L"352.8/384";
            }
            fixedRate += L" kbps";
        } else if (selectedCodecIndex_ == 11) {
            fixedRate = L"R1/R2 · 48 kHz";
        } else if (selectedCodecIndex_ == 5 && activeCodecName_ == "SBC XQ" && activeBitrateKbps_) {
            fixedRate = std::to_wstring(activeBitrateKbps_) + L" kbps";
        } else if (fixed) {
            fixedRate = UiText(L"Determined by negotiation", L"협상으로 결정");
        }
        if (fixed)
            FixedQualityText().Text(hstring(std::wstring(UiText(L"Fixed · ", L"고정 · ")) + fixedRate));

        auto bitrate = BitrateValueText();
        if (ldac) {
            bitrate.Text(selectedQualityIndex_ == 3 ? hstring(UiText(L"Adaptive", L"가변")) :
                ldacBase ? AToW(std::to_string(ldacBase * (3 - std::clamp(selectedQualityIndex_, 0, 2))) + " kbps") :
                hstring(UiText(L"Depends on negotiated rate", L"협상 주파수에 따라 결정")));
        } else if (selectedCodecIndex_ != 0) {
            bitrate.Text(fixed ? hstring(fixedRate) : hstring(UiText(L"Set by quality and negotiation", L"음질 및 협상으로 결정")));
        } else {
            bitrate.Text(selectedBitrateKbps_ ? AToW(std::to_string(selectedBitrateKbps_) + " kbps") :
                                                hstring(UiText(L"Auto", L"자동")));
        }
    }

    void MainWindow::OnCodecChanged(IInspectable const&, Controls::SelectionChangedEventArgs const&)
    {
        const int row = CodecCombo().SelectedIndex();
        if (row < 0 || row >= static_cast<int>(codecRows.size())) return;
        selectedCodecIndex_ = codecRows[row];
        if (uiReady_) {
            const bool ldacSelected = selectedCodecIndex_ == 3;
            if (!ldacSelected && selectedQualityIndex_ == 3) QualityCombo().SelectedIndex(RowFor(qualityRows, 1));
            if (ldacSelected && selectedRateIndex_ == 4) RateCombo().SelectedIndex(3);
            if ((!ldacSelected && selectedRateIndex_ == 5) || selectedCodecIndex_ == 4) RateCombo().SelectedIndex(0);
            RateCombo().IsEnabled(selectedCodecIndex_ != 4 && selectedCodecIndex_ != 9 && selectedCodecIndex_ != 10 && selectedCodecIndex_ != 11);
            UpdateQualityLabels();
            SscBitrateModeCombo().IsEnabled(selectedCodecIndex_ == 0);
            SscExperimentalBitrate().IsEnabled(selectedCodecIndex_ == 0);
            BitrateSlider().IsEnabled(selectedCodecIndex_ == 0 && settings_.ssc_bitrate_mode == 3);
            UpdateBitDepthForCodec();
            UpdateDeviceCaps();
            if (!loadingDeviceAudio_ && selectedRateIndex_ > 0 &&
                !RateCombo().Items().GetAt(selectedRateIndex_).as<ComboBoxItem>().IsEnabled())
                RateCombo().SelectedIndex(0);
            MarkAudioSettingsChanged();
        }
    }

    void MainWindow::OnQualityChanged(IInspectable const&, Controls::SelectionChangedEventArgs const&)
    {
        if (updatingQualityLabels_) return;
        const int row = QualityCombo().SelectedIndex();
        if (row < 0 || row >= static_cast<int>(qualityRows.size())) return;
        selectedQualityIndex_ = qualityRows[row];
        if (uiReady_ && !loadingDeviceAudio_) UpdateQualityLabels();
        if (uiReady_ && !loadingDeviceAudio_ && activeLdac_ && selectedCodecIndex_ == 3 && !pendingAudioSettings_ && !applyingAudioSettings_) {
            service_->set_ldac_quality(selectedQualityIndex_);
            ldacQualityPending_ = true;
            ReconnectSettingsText().Text(UiText(L"Waiting for LDAC encoder output…", L"LDAC 품질 적용 확인 중…"));
            return;
        }
        MarkAudioSettingsChanged();
    }

    void MainWindow::OnPageSizeChanged(IInspectable const&, SizeChangedEventArgs const& args)
    {
        if (!AudioScroll() || !StatusDevicePanel()) return;
        const auto width = args.NewSize().Width;
        const bool threeColumns = width >= 980;
        const bool singleColumn = width < 640;
        const GridLength zero{0, GridUnitType::Pixel};
        const GridLength star{1, GridUnitType::Star};
        const GridLength doubleStar{2, GridUnitType::Star};

        DevicesColumn().Width(threeColumns ? GridLength{250, GridUnitType::Pixel} : star);
        CenterColumn().Width(threeColumns ? star : zero);
        AudioColumn().Width(singleColumn ? zero : GridLength{threeColumns ? 330.0 : 300.0, GridUnitType::Pixel});
        MainColumns().ColumnSpacing(threeColumns ? 12 : 0);
        MainFirstRow().Height(star);
        MainSecondRow().Height(threeColumns ? zero : doubleStar);
        MainThirdRow().Height(singleColumn ? doubleStar : zero);

        Grid::SetColumn(CenterScroll(), threeColumns ? 1 : 0);
        Grid::SetRow(CenterScroll(), threeColumns ? 0 : 1);
        Grid::SetColumn(AudioScroll(), singleColumn ? 0 : 2);
        Grid::SetRow(AudioScroll(), singleColumn ? 2 : 0);
        Grid::SetRowSpan(AudioScroll(), !threeColumns && !singleColumn ? 2 : 1);
        CenterScroll().Margin({0, threeColumns ? 0.0 : 8.0, 0, 0});
        AudioScroll().Margin({!threeColumns && !singleColumn ? 12.0 : 0.0, singleColumn ? 8.0 : 0.0, 0, 0});

        const double height = args.NewSize().Height;
        if (DeviceListView()) DeviceListView().MaxHeight(std::clamp(height * 0.30, 96.0, 280.0));
        const double chartGrowth = threeColumns ? std::clamp((height - 830.) * 0.34, 0., 115.) : 0.;
        if (StatsGraph() && QueueGraph()) {
            StatsGraph().Height(112. + chartGrowth * 0.7);
            QueueGraph().Height(52. + chartGrowth * 0.3);
        }

        const bool stackStatus = width < 760;
        Grid::SetColumn(StatusDevicePanel(), stackStatus ? 1 : 2);
        Grid::SetRow(StatusDevicePanel(), stackStatus ? 1 : 0);
        StatusDevicePanel().HorizontalAlignment(stackStatus ? HorizontalAlignment::Left : HorizontalAlignment::Right);
    }

    uint32_t MainWindow::SelectedSampleRate() const
    {
        if (selectedCodecIndex_ == 9 || selectedCodecIndex_ == 11) return 48000;
        if (selectedCodecIndex_ == 10) return 96000;
        switch (selectedRateIndex_) {
        case 1: return 96000;
        case 2: return 44100;
        case 3: case 4: return 48000;
        case 5: return 88200;
        default: return 0;
        }
    }

    void MainWindow::OnRateChanged(IInspectable const&, Controls::SelectionChangedEventArgs const&)
    {
        selectedRateIndex_ = RateCombo().SelectedIndex();
        /* Re-snap the bitrate to the new mode's valid set (48k vs 96k UHQ).
         * Guarded: during XBF load IsSelected="True" fires this before the
         * BitrateSlider/BitrateValueText elements are connected. */
        if (uiReady_) {
            UpdateQualityLabels();
            if (selectedCodecIndex_ == 0) ApplyBitrateSnap(selectedBitrateKbps_);
            MarkAudioSettingsChanged();
        }
    }

    void MainWindow::OnBitDepthChanged(IInspectable const&, Controls::SelectionChangedEventArgs const&)
    {
        selectedBitDepthIndex_ = BitDepthCombo().SelectedIndex();
        if (selectedCodecIndex_ == 3 && (selectedBitDepthIndex_ == 1 || selectedBitDepthIndex_ == 2))
            ldacBitDepthIndex_ = selectedBitDepthIndex_;
        MarkAudioSettingsChanged();
    }

    void MainWindow::UpdateBitDepthForCodec()
    {
        // Codec-based bit-depth display (sample width is fixed per codec):
        //   SSC     : fixed int32 (daemon wire protocol)
        //   AAC, SBC: fixed int16
        BitDepthCombo().Items().GetAt(0).as<ComboBoxItem>().IsEnabled(selectedCodecIndex_ != 3);
        BitDepthCombo().Items().GetAt(3).as<ComboBoxItem>().IsEnabled(selectedCodecIndex_ != 3);
        switch (selectedCodecIndex_) {
        case 0: /* SSC */
            BitDepthCombo().IsEnabled(false);
            BitDepthCombo().SelectedIndex(3); /* forced 32-bit */
            BitDepthHintText().Text(UiText(L"Fixed SSC PCM format: 32-bit container", L"SSC PCM 컨테이너는 32비트로 고정됩니다."));
            break;
        case 7: case 11:
            BitDepthCombo().IsEnabled(false);
            BitDepthCombo().SelectedIndex(2);
            BitDepthHintText().Text(UiText(L"24-bit PCM in a 32-bit container", L"32비트 컨테이너에 24비트 PCM 입력"));
            break;
        case 9: case 10:
            BitDepthCombo().IsEnabled(false);
            BitDepthCombo().SelectedIndex(3);
            BitDepthHintText().Text(UiText(L"SSC PCM: 32-bit container", L"SSC PCM: 32비트 컨테이너"));
            break;
        case 1:
            BitDepthCombo().IsEnabled(false);
            BitDepthCombo().SelectedIndex(1);
            BitDepthHintText().Text(UiText(L"AAC DSP uses 32-bit PCM. FDK-AAC receives 16-bit PCM.",
                                          L"AAC DSP는 32비트 PCM으로 처리하며 FDK-AAC는 16비트 PCM을 받습니다."));
            break;
        case 2: case 5: case 6: case 8:
            BitDepthCombo().IsEnabled(false);
            BitDepthCombo().SelectedIndex(1); /* forced 16-bit */
            BitDepthHintText().Text(UiText(L"Fixed encoder PCM input: 16 bit", L"인코더 PCM 입력은 16비트로 고정됩니다."));
            break;
        case 3:
            BitDepthCombo().IsEnabled(true);
            BitDepthCombo().SelectedIndex(ldacBitDepthIndex_);
            BitDepthHintText().Text(UiText(L"LDAC PCM input: 16 or 24 bit", L"LDAC PCM 입력: 16 또는 24비트"));
            break;
        default:
            break;
            break;
        }
    }

    void MainWindow::OnSscBitrateModeChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_) return;
        settings_.ssc_bitrate_mode = std::clamp(SscBitrateModeCombo().SelectedIndex(), 0, 3);
        BitrateSlider().IsEnabled(settings_.ssc_bitrate_mode == 3);
        settings_.save();
        MarkAudioSettingsChanged();
    }

    void MainWindow::OnSscExperimentalBitrate(IInspectable const&, RoutedEventArgs const&)
    {
        if (!uiReady_) return;
        settings_.ssc_experimental_bitrate = SscExperimentalBitrate().IsChecked().Value();
        settings_.save();
        if (selectedCodecIndex_ == 0 || selectedCodecIndex_ == 4) MarkAudioSettingsChanged();
    }

    void MainWindow::OnBitrateChanged(IInspectable const&, Controls::Primitives::RangeBaseValueChangedEventArgs const& e)
    {
        if (!uiReady_) return;
        ApplyBitrateSnap(static_cast<int>(e.NewValue()));
    }

    void MainWindow::ApplyBitrateSnap(int requestedKbps)
    {
        /* SSC bitrates are mode-gated; snap so the slider can never hand the
         * blob an unsupported value (which garbles audio). */
        uint32_t rate = SelectedSampleRate();
        int snapped = static_cast<int>(SscEncoder::snap_bitrate_kbps(
            static_cast<uint32_t>(requestedKbps), rate));
        if (selectedBitrateKbps_ != snapped) MarkAudioSettingsChanged();
        selectedBitrateKbps_ = snapped;
        /* Null-safe: these elements may not be connected yet during XBF load. */
        if (auto slider = BitrateSlider()) {
            if (static_cast<int>(slider.Value()) != snapped)
                slider.Value(snapped);
        }
        if (auto text = BitrateValueText()) {
            text.Text(AToW(snapped == 0 ? std::string("auto")
                                        : std::to_string(snapped) + " kbps"));
        }
    }

    void MainWindow::OnVolumeChanged(IInspectable const&, Controls::Primitives::RangeBaseValueChangedEventArgs const& e)
    {
        if (!uiReady_) return;
        int pct = static_cast<int>(e.NewValue());
        if (auto text = VolumeValueText())
            text.Text(AToW(std::to_string(pct) + "%"));
        if (!loadingDeviceAudio_) ApplyPlaybackVolume(static_cast<uint32_t>(pct));
    }

    void MainWindow::ApplyPlaybackVolume(uint32_t percent)
    {
        if (percent == playbackVolume_) return;
        diagnostic::event(diagnostic::Severity::Debug, "ui", "playback_volume",
                          "source=software previous=" + std::to_string(playbackVolume_) +
                          " next=" + std::to_string(percent));
        if (!percent && playbackVolume_) muteRestore_ = playbackVolume_;
        playbackVolume_ = percent;
        if (playbackVolumeAddress_.empty())
            settings_.playback_volume_percent = percent;
        else
            settings_.device_playback_volume[playbackVolumeAddress_] = percent;
        if (service_) service_->set_playback_volume(percent);
        settings_.save();
    }

    void MainWindow::OnAutoMuteChanged(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&)
    {
        if (uiReady_ && service_) {
            bool enabled = AutoMuteCheck().IsChecked().Value();
            if (!service_->set_auto_mute_output(enabled)) {
                AppendLog(LogTag::Error, UiText("Windows could not apply the speaker mute state.",
                                               "Windows가 스피커 음소거 상태를 변경하지 못했습니다."));
            }
            settings_.auto_mute_output = enabled;
            settings_.save();
            AppendLog(LogTag::Data, enabled ? "Auto-mute output: ON (speakers muted while streaming)"
                                            : "Auto-mute output: OFF");
        }
    }

    void MainWindow::OnAutoConnectChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_ || AutoConnectModeCombo().SelectedIndex() < 0) return;
        settings_.auto_connect_mode = AutoConnectModeCombo().SelectedIndex();
        autoConnect_.reset_attempts(GetTickCount64());
        UpdateIncomingPermission();
        settings_.save();
    }

    void MainWindow::OnThemeChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_) return;
        const auto index = ThemeCombo().SelectedIndex();
        if (index < 0 || index >= static_cast<int32_t>(kThemeOptions.size())) return;

        const auto& option = kThemeOptions[index];
        PageScroller().RequestedTheme(option.theme);
        SettingsSurface().RequestedTheme(option.theme);
        if (equalizerWindow_) {
            equalizerWindow_.Content().as<FrameworkElement>().RequestedTheme(option.theme);
        }
        settings_.winui_theme = option.setting;
        settings_.save();
    }

    void MainWindow::ApplyBackdrop()
    {
        if (!uiReady_ && !this->Content()) return;

        const bool wanted = settings_.mica_enabled;
        const bool hc = InHighContrast();

        if (!wanted || hc) {
            /* Opaque fallback: clearing SystemBackdrop leaves the window on the
             * solid theme background, which is exactly what the plan requires
             * where Mica cannot be used. */
            this->SystemBackdrop(nullptr);
            if (settingsWindow_) settingsWindow_.SystemBackdrop(nullptr);
            if (auto t = BackdropStateText()) {
                if (hc) {
                    t.Text(L"High contrast is on, so the window uses a solid background.");
                } else {
                    t.Text(L"Solid background. Turn this on to use the Windows 11 material.");
                }
            }
            return;
        }

        try {
            this->SystemBackdrop(Microsoft::UI::Xaml::Media::MicaBackdrop());
            if (settingsWindow_) settingsWindow_.SystemBackdrop(Microsoft::UI::Xaml::Media::MicaBackdrop());
            if (auto t = BackdropStateText()) {
                t.Text(L"Translucent background active.");
            }
        } catch (...) {
            /* Older Windows build without Mica: fall back to the solid theme
             * background and say so instead of failing silently. */
            this->SystemBackdrop(nullptr);
            if (settingsWindow_) settingsWindow_.SystemBackdrop(nullptr);
            if (auto t = BackdropStateText()) {
                t.Text(L"This Windows version does not support the translucent background; using a solid background.");
            }
        }
    }

    void MainWindow::OnAppearanceChanged(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&)
    {
        if (!uiReady_) return;
        if (auto c = MicaCheck()) {
            settings_.mica_enabled = c.IsChecked().Value();
        }
        if (auto c = ReduceMotionCheck()) {
            g_reduce_motion = c.IsChecked().Value();
            settings_.reduce_motion = g_reduce_motion;
        }
        settings_.save();
        ApplyBackdrop();
    }

    void MainWindow::RememberLastDevice(const std::string& mac, const std::string& name)
    {
        const bool changed = settings_.last_device_mac != mac || settings_.last_device_name != name;
        settings_.last_device_mac = mac;
        settings_.last_device_name = name;
        UpdateIncomingPermission();
        if (changed) settings_.save();
        RefreshConnectionActions();
        UpdateStatusDevice(name, mac);
    }

    void MainWindow::RestorePlaybackVolume(const std::string& address)
    {
        playbackVolumeAddress_ = address;
        const auto saved = settings_.device_playback_volume.find(address);
        playbackVolume_ = saved == settings_.device_playback_volume.end()
            ? settings_.playback_volume_percent : std::min(saved->second, 100u);
        muteRestore_ = playbackVolume_ ? playbackVolume_ : 100;
        loadingDeviceAudio_ = true;
        VolumeSlider().Value(playbackVolume_);
        loadingDeviceAudio_ = false;
        service_->set_playback_volume(playbackVolume_);
    }

    void MainWindow::PrepareDevicePlayback(const std::string& address)
    {
        RestorePlaybackVolume(address);
        const auto boost = settings_.device_volume_boost.find(address);
        loadingDeviceAudio_ = true;
        VolumeBoostSlider().Value(boost == settings_.device_volume_boost.end() ? 0 : std::clamp(boost->second, 0, 6));
        loadingDeviceAudio_ = false;
        ApplyDeviceEqualizer(address);
        UpdateDeviceCompatibility();
    }

    void MainWindow::MarkAudioSettingsChanged()
    {
        if (!uiReady_ || loadingDeviceAudio_) return;
        if (applyingAudioSettings_ || pendingAudioSettings_) {
            if (!restoringAudioSettings_) audioSettingsChangedDuringApply_ = true;
            return;
        }
        if (!isStreaming_ || trayState_ != A2dpService::State::Streaming) return;
        if (!audioSettingsTimer_) {
            audioSettingsTimer_ = dispatcher_.CreateTimer();
            audioSettingsTimer_.Interval(std::chrono::milliseconds(450));
            audioSettingsTimer_.IsRepeating(false);
            audioSettingsTimer_.Tick([weak = get_weak()](auto const&, auto const&) {
                if (auto self = weak.get()) self->ApplyPendingSettings();
            });
        }
        audioSettingsTimer_.Stop();
        audioSettingsTimer_.Start();
        ApplyAudioSettings().Visibility(Visibility::Collapsed);
        ReconnectSettingsText().Text(UiText(L"Applying audio settings…", L"오디오 설정 적용 대기 중…"));
    }

    void MainWindow::SetStreamingUi(bool streaming)
    {
        isStreaming_ = streaming;
        if (!streaming) {
            if (!playbackVolumeAddress_.empty() && !pendingAudioSettings_ && !applyingAudioSettings_ && !restoringAudioSettings_)
                RestorePlaybackVolume({});
            StreamSummaryText().Visibility(Visibility::Collapsed);
            AppliedProfileText().Visibility(Visibility::Collapsed);
            appliedProfileUntil_ = 0;
            activeLdac_ = false;
            ldacQualityPending_ = false;
            activeRequestRate_ = 0;
            activeEncodedRate_ = 0;
            activeCodecName_.clear();
            activeBitrateKbps_ = 0;
            if (uiReady_) UpdateQualityLabels();
            if (ReconnectSettingsText()) ReconnectSettingsText().Text(L"");
            ApplyAudioSettings().Visibility(Visibility::Collapsed);
            appliedBufferMs_ = 0;
            UpdateBufferState();
            ResetStatistics();
            for (auto text : { CodecText(), BitrateText(), SampleRateText(), ChannelsText(), SourceInfoText(), RateDetailsText() })
                text.Text(L"—");
            /* The stats callback stops firing, so the last values are no longer
             * current - grey them out instead of leaving them to look live. */
            stats_are_fresh_ = false;
            if (StatsFreshnessText()) UpdateFreshness();
            if (DeviceCapsText()) UpdateDeviceCaps();
        }
        DirectConnectButton().IsEnabled(!streaming);
        DirectConnectButton().Content(winrt::box_value(UiText(L"Direct Connect", L"주소로 연결")));
    }

    void MainWindow::StopStream()
    {
        if (!service_ || applyingAudioSettings_) return;
        autoConnect_.reset_attempts(GetTickCount64());
        autoConnect_.manual_disconnect(startingProfile_.device_address);
        releasingSession_ = true;
        queuedReconnectAddress_.clear();
        queuedReconnectName_.clear();
        UpdateIncomingPermission();
        if (audioSettingsTimer_) audioSettingsTimer_.Stop();
        pendingAudioSettings_ = false;
        restoringAudioSettings_ = false;
        adaptiveReprobeActive_ = false;
        audioApplyTick_ = 0;
        audioSettingsChangedDuringApply_ = false;
        service_->stop_streaming();
        RefreshConnectionActions();
    }

    bool MainWindow::StartStream(const std::string& mac, const std::string& name, const std::string& logText, bool automatic, bool reprobe)
    {
        if (!service_ || applyingAudioSettings_ || a760Busy_ || sscBusy_ || isStreaming_ || mac.empty()) {
            if (isStreaming_) AppendLog(LogTag::Warn, "Disconnect first.");
            return false;
        }

        ConnectionProfile profile{};
        profile.device_address = mac;
        profile.device_name = name;
        profile.codec = ProfileManager::index_to_codec(selectedCodecIndex_);
        profile.quality = ProfileManager::index_to_quality(selectedQualityIndex_);
        profile.bitrate_kbps = selectedCodecIndex_ == 0 ? static_cast<uint32_t>(selectedBitrateKbps_) : 0;
        profile.ssc_bitrate_mode = static_cast<SscBitrateMode>(settings_.ssc_bitrate_mode);
        profile.ssc_experimental_bitrate = settings_.ssc_experimental_bitrate;
        profile.bit_depth = ProfileManager::index_to_bit_depth(selectedBitDepthIndex_);
        profile.capture_mode = "loopback";
        profile.sample_rate = SelectedSampleRate();
        profile.ssc_48_mode = selectedRateIndex_ == 3 ? Ssc48Mode::Standard :
                              selectedRateIndex_ == 4 ? Ssc48Mode::HiFi : Ssc48Mode::Automatic;
        profile.confirmed_sm_r190 = std::find(settings_.sm_r190_addresses.begin(), settings_.sm_r190_addresses.end(),
                                               profile.device_address) != settings_.sm_r190_addresses.end();
        profile.capture_ssc_probe = settings_.capture_ssc_probe;
        profile.ssc_native = settings_.ssc_native;
        profile.ssc_experimental_native = settings_.ssc_experimental_native;
        profile.audio_buffer_ms = settings_.audio_buffer_ms;

        profile.automatic_connection = automatic;
        profile.adaptive_reprobe = reprobe;
        if (reprobe) {
            profile.codec = "aptx_adaptive";
            profile.sample_rate = 48000;
            profile.bit_depth = 24;
            profile.bitrate_kbps = 0;
        }
        if (!automatic) {
            autoConnect_.manual_connect(mac);
            UpdateIncomingPermission();
        }
        AppendLog(logText + " -> " + name + " [" + profile.codec + "]...");
        PrepareDevicePlayback(mac);
        if (!service_->start_streaming(profile)) {
            RestorePlaybackVolume({});
            AppendLog(LogTag::Warn, UiText("Connection did not start. Check the current operation and try again.",
                                          "연결을 시작하지 못했습니다. 진행 중인 작업을 확인하고 다시 시도하세요."));
            return false;
        }
        startingProfile_ = profile;
        trayState_ = service_->state();
        UpdateStatusDevice(name, mac);
        RefreshConnectionActions();
        return true;
    }

    void MainWindow::OnReconnectLastClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!service_ || service_->bluetooth_busy() || releasingSession_ || applyingAudioSettings_ ||
            a760Busy_ || sscBusy_ || settings_.last_device_mac.empty()) return;
        LoadDeviceAudio(settings_.last_device_mac, true);
        StartStream(settings_.last_device_mac, settings_.last_device_name, UiText("Reconnecting", "재연결"));
    }

    void MainWindow::ApplyDeviceEqualizer(const std::string& address)
    {
        pcm_eq::Settings eq;
        auto found = settings_.device_equalizers.find(address);
        if (found == settings_.device_equalizers.end()) found = settings_.device_equalizers.find("");
        if (found != settings_.device_equalizers.end()) {
            const auto& values = found->second;
            eq.enabled = values[0] != 0;
            eq.preamp = std::clamp(values[1], -12, 12);
            for (size_t i = 0; i < eq.bands.size(); ++i) eq.bands[i] = std::clamp(values[i + 2], -12, 12);
        }
        eq.protection = static_cast<pcm_eq::Protection>(std::clamp(settings_.equalizer_protection, 0, 2));
        eq.compensate = settings_.equalizer_compensation;
        service_->set_equalizer(eq);
    }

    void MainWindow::OnEqLogsClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!eq_diagnostics::directory.empty())
            ShellExecuteW(nullptr, L"open", eq_diagnostics::directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    winrt::fire_and_forget MainWindow::OnEqualizerClick(IInspectable const&, RoutedEventArgs const&)
    {
        const auto guard = [](const char* phase, auto handler) {
            return [phase, handler](auto const& sender, auto const& args) noexcept {
                try { handler(sender, args); }
                catch (...) { eq_diagnostics::current_exception(phase); }
            };
        };
        try {
        eq_diagnostics::log("EQ open requested");
        if (equalizerWindow_) {
            equalizerWindow_.Activate();
            co_return;
        }
        auto lifetime = get_strong();
        std::string address = settings_.last_device_mac;
        Window panel;
        eq_diagnostics::log("EQ Window constructed");
        panel.Title(UiText(L"SSCOnWindows — Audio EQ", L"SSCOnWindows — 오디오 EQ"));
        ScrollViewer scroll;
        scroll.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
        scroll.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        scroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
        Grid layout;
        layout.MinWidth(488);
        layout.Padding({16, 14, 16, 14});
        layout.ColumnSpacing(14);
        layout.RowSpacing(14);
        ColumnDefinition leftColumn, rightColumn;
        RowDefinition firstRow, secondRow;
        layout.ColumnDefinitions().Append(leftColumn);
        layout.ColumnDefinitions().Append(rightColumn);
        layout.RowDefinitions().Append(firstRow);
        layout.RowDefinitions().Append(secondRow);
        scroll.Content(layout);

        const auto themedBorder = [](const wchar_t* markup) {
            return Markup::XamlReader::Load(markup).as<Border>();
        };
        auto back = themedBorder(LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource SolidBackgroundFillColorBaseBrush}"/>)");
        Grid eqRoot;
        RowDefinition actionsRow, eqBodyRow;
        actionsRow.Height({0, GridUnitType::Auto});
        eqRoot.RowDefinitions().Append(actionsRow);
        eqRoot.RowDefinitions().Append(eqBodyRow);
        Button eqLogs;
        Automation::AutomationProperties::SetAutomationId(eqLogs, L"EqLogsButton");
        eqLogs.Content(box_value(UiText(L"EQ logs", L"EQ 로그")));
        eqLogs.HorizontalAlignment(HorizontalAlignment::Right);
        eqLogs.Margin({16, 10, 16, 0});
        eqLogs.Click({this, &MainWindow::OnEqLogsClick});
        eqRoot.Children().Append(eqLogs);
        Grid::SetRow(scroll, 1);
        eqRoot.Children().Append(scroll);
        back.Child(eqRoot);
        eq_diagnostics::log("EQ resource root created");
        StackPanel sidebar, device, body, quickPresets;
        sidebar.Spacing(8);
        quickPresets.Spacing(6);
        Grid tabs;
        tabs.ColumnSpacing(4);
        ColumnDefinition deviceTabColumn, softwareTabColumn;
        deviceTabColumn.Width({3, GridUnitType::Star});
        softwareTabColumn.Width({2, GridUnitType::Star});
        tabs.ColumnDefinitions().Append(deviceTabColumn);
        tabs.ColumnDefinitions().Append(softwareTabColumn);
        const auto controlCommand = [&] { return service_->headset_control(); };
        RadioButton softwareTab, budsTab;
        softwareTab.GroupName(L"EqTabs");
        budsTab.GroupName(L"EqTabs");
        TextBlock softwareTabLabel, deviceTabLabel;
        softwareTabLabel.Text(UiText(L"Software EQ", L"프로그램 EQ"));
        softwareTabLabel.TextWrapping(TextWrapping::Wrap);
        deviceTabLabel.TextWrapping(TextWrapping::Wrap);
        softwareTab.MinWidth(0);
        budsTab.MinWidth(0);
        softwareTab.Content(softwareTabLabel);
        budsTab.Content(deviceTabLabel);
        Grid::SetColumn(softwareTab, 1);
        Automation::AutomationProperties::SetAutomationId(softwareTab, L"EqSoftwareTab");
        Automation::AutomationProperties::SetAutomationId(budsTab, L"EqBudsTab");
        tabs.Children().Append(budsTab);
        tabs.Children().Append(softwareTab);
        sidebar.Children().Append(tabs);
        sidebar.Children().Append(quickPresets);
        sidebar.Children().Append(device);
        const bool showBudsFirst = trayState_ == A2dpService::State::Streaming && controlCommand();
        device.Visibility(showBudsFirst ? Visibility::Visible : Visibility::Collapsed);
        quickPresets.Visibility(showBudsFirst ? Visibility::Collapsed : Visibility::Visible);
        budsTab.IsChecked(showBudsFirst);
        softwareTab.IsChecked(!showBudsFirst);
        auto softwareTabEvent = softwareTab.Checked(guard("EQ software tab", [&](auto const&, auto const&) {
            device.Visibility(Visibility::Collapsed);
            quickPresets.Visibility(Visibility::Visible);
        }));
        auto budsTabEvent = budsTab.Checked(guard("EQ Buds tab", [&](auto const&, auto const&) {
            device.Visibility(Visibility::Visible);
            quickPresets.Visibility(Visibility::Collapsed);
        }));
        device.Spacing(8);
        body.Spacing(8);
        const auto card = [&](const StackPanel& content) {
            auto border = themedBorder(LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource CardBackgroundFillColorDefaultBrush}" BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}"/>)");
            border.Padding({14, 12, 14, 12});
            border.CornerRadius({8, 8, 8, 8});
            border.BorderThickness({1, 1, 1, 1});
            border.VerticalAlignment(VerticalAlignment::Top);
            border.Child(content);
            layout.Children().Append(border);
            return border;
        };
        auto leftCard = card(sidebar);
        auto rightCard = card(body);
        const auto title = [](const StackPanel& parent, const wchar_t* text, double size = 15.) {
            TextBlock label;
            label.Text(text);
            label.FontSize(size);
            label.FontWeight(Windows::UI::Text::FontWeight{600});
            label.TextWrapping(TextWrapping::Wrap);
            parent.Children().Append(label);
        };
        title(body, UiText(L"Software EQ", L"프로그램 EQ"), 20);

        ToggleSwitch enabled;
        enabled.Header(box_value(UiText(L"PCM equalizer", L"PCM 이퀄라이저")));
        Automation::AutomationProperties::SetAutomationId(enabled, L"EqEnabled");
        StackPanel options;
        options.Orientation(Orientation::Horizontal);
        options.Spacing(12);
        enabled.MinWidth(0);
        options.Children().Append(enabled);
        ComboBox protection;
        protection.Header(box_value(UiText(L"Peak protection", L"클리핑 방지")));
        Automation::AutomationProperties::SetAutomationId(protection, L"EqProtection");
        for (const auto label : {UiText(L"Automatic", L"자동"), UiText(L"Limiter · loudness", L"리미터 · 음량 우선"), UiText(L"Manual", L"수동")})
            protection.Items().Append(box_value(label));
        protection.SelectedIndex(std::clamp(settings_.equalizer_protection, 0, 2));
        options.Children().Append(protection);
        ToggleSwitch compensate;
        compensate.Header(box_value(UiText(L"Loudness compensation", L"음량 보상")));
        compensate.MinWidth(0);
        compensate.IsOn(settings_.equalizer_compensation);
        options.Children().Append(compensate);
        body.Children().Append(options);
        TextBlock graphLabel, clipStatus;
        clipStatus.FontSize(12);
        graphLabel.FontSize(12);
        graphLabel.TextWrapping(TextWrapping::Wrap);
        StackPanel meter;
        meter.Orientation(Orientation::Vertical);
        meter.Spacing(2);
        meter.Children().Append(graphLabel);
        meter.Children().Append(clipStatus);
        body.Children().Append(meter);
        Grid chart;
        chart.Height(134);
        Automation::AutomationProperties::SetAutomationId(chart, L"EqResponse");
        auto chartBackground = themedBorder(LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Background="{ThemeResource ControlFillColorDefaultBrush}"/>)");
        chart.Children().Append(chartBackground);
        Shapes::Polyline curve;
        curve.Stretch(Media::Stretch::None);
        curve.HorizontalAlignment(HorizontalAlignment::Left);
        curve.VerticalAlignment(VerticalAlignment::Top);
        curve.Stroke(Media::SolidColorBrush(Windows::UI::Color{255, 53, 156, 235}));
        curve.StrokeThickness(2);
        Shapes::Polyline rawCurve;
        rawCurve.Stroke(Media::SolidColorBrush(Windows::UI::Color{255, 200, 130, 56}));
        rawCurve.StrokeThickness(1);
        Media::DoubleCollection dashes;
        dashes.Append(4);
        dashes.Append(3);
        rawCurve.StrokeDashArray(dashes);
        Canvas plot;
        Canvas gridLines;
        plot.Children().Append(gridLines);
        plot.Children().Append(rawCurve);
        plot.Children().Append(curve);
        chart.Children().Append(plot);
        body.Children().Append(chart);
        Grid axis;
        const wchar_t* ticks[] = {L"20 Hz", L"200 Hz", L"2 kHz", L"20 kHz"};
        for (int i = 0; i < 4; ++i) {
            ColumnDefinition column;
            column.Width({1, GridUnitType::Star});
            axis.ColumnDefinitions().Append(column);
            TextBlock tick;
            tick.Text(ticks[i]);
            tick.FontSize(11);
            tick.HorizontalAlignment(i == 0 ? HorizontalAlignment::Left : i == 3 ? HorizontalAlignment::Right : HorizontalAlignment::Center);
            Grid::SetColumn(tick, i);
            axis.Children().Append(tick);
        }
        body.Children().Append(axis);

        Grid bands;
        body.Children().Append(bands);
        std::array<Slider, 11> sliders;
        std::array<TextBlock, 11> gains;
        std::array<event_token, 11> doubleTaps{}, wheels{};
        for (size_t i = 0; i < sliders.size(); ++i) {
            ColumnDefinition column;
            column.Width({1, GridUnitType::Star});
            bands.ColumnDefinitions().Append(column);
            StackPanel band;
            band.HorizontalAlignment(HorizontalAlignment::Center);
            band.Spacing(5);
            Grid::SetColumn(band, static_cast<int>(i));
            bands.Children().Append(band);
            gains[i].HorizontalAlignment(HorizontalAlignment::Center);
            gains[i].FontSize(12);
            band.Children().Append(gains[i]);
            auto& slider = sliders[i];
            slider.Minimum(-12);
            slider.Maximum(12);
            slider.StepFrequency(1);
            slider.Orientation(Orientation::Vertical);
            slider.Height(180);
            slider.MinWidth(22);
            const auto frequency = i == 0 ? 0 : pcm_eq::frequencies[i - 1];
            const std::wstring name = i == 0 ? UiText(L"Preamp", L"프리앰프")
                : frequency >= 1000 ? std::to_wstring(frequency / 1000) + L"k" : std::to_wstring(frequency);
            Automation::AutomationProperties::SetAutomationId(slider, L"EqBand" + std::to_wstring(i));
            Automation::AutomationProperties::SetName(slider, i ? name + L" Hz" : name);
            doubleTaps[i] = slider.DoubleTapped([slider](auto const&, auto const& e) {
                slider.Value(0);
                e.Handled(true);
            });
            wheels[i] = slider.PointerWheelChanged([slider](auto const&, auto const& e) {
                const int delta = e.GetCurrentPoint(slider).Properties().MouseWheelDelta();
                if (delta) slider.Value(std::clamp(slider.Value() + (delta > 0 ? 1. : -1.), -12., 12.));
                e.Handled(true);
            });
            band.Children().Append(slider);
            TextBlock caption;
            caption.HorizontalAlignment(HorizontalAlignment::Center);
            caption.FontSize(11);
            caption.Text(name);
            band.Children().Append(caption);
        }
        std::optional<bool> lastWide;
        const auto reflow = [&] {
            const bool wide = scroll.ActualWidth() >= 860;
            if (lastWide == wide) return;
            lastWide = wide;
            leftColumn.Width(wide ? GridLength{304, GridUnitType::Pixel} : GridLength{1, GridUnitType::Star});
            rightColumn.Width(wide ? GridLength{1, GridUnitType::Star} : GridLength{0, GridUnitType::Pixel});
            Grid::SetColumn(rightCard, wide ? 1 : 0);
            Grid::SetRow(rightCard, wide ? 0 : 1);
        };

        TextBlock hover;
        hover.Text(UiText(L"Amber: filters · Blue: with preamp", L"주황: 필터 · 파랑: 프리앰프 포함"));
        body.Children().Append(hover);
        pcm_eq::FilterBank plottedFilters{};
        pcm_eq::GainPlan plottedPlan;
        unsigned plottedRate = 48000;
        bool applying = false;
        int activePreset = -1;
        bool syncingTiles = false;
        std::vector<Primitives::ToggleButton> presetTiles;
        TextBlock presetStatus;
        ComboBox presets;
        const auto update = [&] {
            if (applying) return;
            AppSettings::EqualizerValues values{};
            values[0] = enabled.IsOn();
            pcm_eq::Settings eq;
            eq.enabled = values[0];
            eq.protection = static_cast<pcm_eq::Protection>(std::max(0, protection.SelectedIndex()));
            eq.compensate = compensate.IsOn();
            compensate.IsEnabled(eq.protection != pcm_eq::Protection::Manual);
            eq.preamp = static_cast<int>(sliders[0].Value());
            values[1] = eq.preamp;
            for (size_t i = 0; i < eq.bands.size(); ++i) {
                eq.bands[i] = static_cast<int>(sliders[i + 1].Value());
                values[i + 2] = eq.bands[i];
            }
            for (size_t i = 0; i < gains.size(); ++i) {
                const int gain = values[i + 1];
                gains[i].Text((gain > 0 ? std::wstring(L"+") : std::wstring()) + std::to_wstring(gain));
            }
            settings_.device_equalizers[address] = values;
            if (settings_.last_device_mac == address) service_->set_equalizer(eq);
            const unsigned rate = activeEncodedRate_ ? activeEncodedRate_ : 48000;
            plottedFilters = eq.enabled ? pcm_eq::filter_bank(eq, rate) : pcm_eq::FilterBank{};
            plottedPlan = pcm_eq::gain_plan(eq, rate, plottedFilters);
            wchar_t gainLabel[200];
            swprintf_s(gainLabel, UiText(L"Set %+d · Auto −%.1f · Match %+.1f · Applied %+.1f dB",
                L"설정 %+d · 자동 −%.1f · 보상 %+.1f · 적용 %+.1f dB"),
                eq.preamp, plottedPlan.automatic_db, plottedPlan.compensation_db, plottedPlan.applied_db);
            graphLabel.Text(gainLabel);
            plottedRate = rate;
            const double width = std::max(1., chart.ActualWidth() - 38.);
            double limit = 12.;
            std::array<double, 81> adjusted{}, raw{};
            for (unsigned i = 0; i <= 80; ++i) {
                const double hz = 20 * std::pow(1000., i / 80.);
                raw[i] = pcm_eq::filter_response(plottedFilters, rate, hz);
                adjusted[i] = raw[i] + plottedPlan.applied_db;
                limit = std::max({limit, std::abs(raw[i]), std::abs(adjusted[i])});
            }
            limit = std::ceil(limit / 6.) * 6.;
            const auto py = [limit](double db) { return 7. + (limit - db) * 116. / (2. * limit); };
            gridLines.Children().Clear();
            const auto line = [&](double x1, double y1, double x2, double y2, bool zero) {
                Shapes::Line gridLine;
                gridLine.X1(x1); gridLine.Y1(y1); gridLine.X2(x2); gridLine.Y2(y2);
                gridLine.Stroke(Media::SolidColorBrush(Windows::UI::Color{static_cast<uint8_t>(zero ? 170 : 68), 128, 128, 128}));
                gridLines.Children().Append(gridLine);
            };
            for (int i = -2; i <= 2; ++i) {
                const auto db = i * limit / 2.;
                const auto y = py(db);
                line(34., y, width + 34., y, i == 0);
                TextBlock tick;
                tick.FontSize(10);
                tick.Text(std::to_wstring(static_cast<int>(db)));
                Canvas::SetTop(tick, y - 7.);
                gridLines.Children().Append(tick);
            }
            for (int i = 0; i <= 3; ++i) {
                const auto x = 34. + i * width / 3.;
                line(x, 7., x, 123., false);
            }
            Media::PointCollection wet, dry;
            for (unsigned i = 0; i <= 80; ++i) {
                const float x = static_cast<float>(34. + i * width / 80.);
                wet.Append({x, static_cast<float>(py(adjusted[i]))});
                dry.Append({x, static_cast<float>(py(raw[i]))});
            }
            curve.Points(wet);
            rawCurve.Points(dry);
            syncingTiles = true;
            for (size_t i = 0; i < presetTiles.size(); ++i) {
                const bool selected = static_cast<int>(i) == (activePreset < 0 ? pcm_eq::preset_count : activePreset);
                const auto& tile = presetTiles[i];
                tile.IsChecked(selected);
                if (selected) {
                    tile.Background(Media::SolidColorBrush(Windows::UI::Color{255, 0, 92, 168}));
                    tile.Foreground(Media::SolidColorBrush(Windows::UI::Color{255, 255, 255, 255}));
                } else {
                    tile.ClearValue(Control::BackgroundProperty());
                    tile.ClearValue(Control::ForegroundProperty());
                }
            }
            syncingTiles = false;
            presetStatus.Text(activePreset < 0 ? UiText(L"Custom", L"사용자 정의") :
                UiText(pcm_eq::presets[activePreset].english, pcm_eq::presets[activePreset].korean));
        };
        const auto load = [&](const AppSettings::EqualizerValues& values, int index = -1) {
            activePreset = index;
            applying = true;
            enabled.IsOn(values[0] != 0);
            for (size_t i = 0; i < sliders.size(); ++i) sliders[i].Value(std::clamp(values[i + 1], -12, 12));
            applying = false;
            update();
        };
        std::array<event_token, 11> sliderEvents{};
        for (size_t i = 0; i < sliders.size(); ++i)
            sliderEvents[i] = sliders[i].ValueChanged(guard("EQ gain", [&](auto const&, auto const&) {
                if (!applying) {
                    activePreset = -1;
                    presets.SelectedIndex(-1);
                    update();
                }
            }));
        auto enableEvent = enabled.Toggled(guard("EQ enable", [&](auto const&, auto const&) { update(); }));
        auto protectionEvent = protection.SelectionChanged(guard("EQ mode", [&](auto const&, auto const&) {
            settings_.equalizer_protection = protection.SelectedIndex();
            settings_.equalizer_protection_confirmed = true;
            update();
        }));
        auto compensationEvent = compensate.Toggled(guard("EQ compensation", [&](auto const&, auto const&) {
            settings_.equalizer_compensation = compensate.IsOn();
            update();
        }));
        auto sizeEvent = scroll.SizeChanged(guard("EQ resize", [&](auto const&, auto const&) { reflow(); }));
        auto chartEvent = chart.SizeChanged(guard("EQ graph resize", [&](auto const&, auto const&) { update(); }));
        auto hoverEvent = chart.PointerMoved(guard("EQ chart hover", [&](auto const&, auto const& e) {
            const auto x = e.GetCurrentPoint(chart).Position().X;
            const auto f = 20. * std::pow(1000., std::clamp((x - 34.) / std::max(1., chart.ActualWidth() - 38.), 0., 1.));
            wchar_t label[100];
            swprintf_s(label, L"%.0f Hz  ·  %.1f / %.1f dB", f,
                pcm_eq::filter_response(plottedFilters, plottedRate, f),
                pcm_eq::filter_response(plottedFilters, plottedRate, f) + plottedPlan.applied_db);
            hover.Text(label);
        }));
        const auto loadDevice = [&] {
            auto found = settings_.device_equalizers.find(address);
            if (found == settings_.device_equalizers.end()) found = settings_.device_equalizers.find("");
            const auto values = found != settings_.device_equalizers.end() ? found->second : AppSettings::EqualizerValues{};
            int index = -1;
            for (int i = 0; i < pcm_eq::preset_count; ++i)
                if (pcm_eq::presets[i].values == values) { index = i; break; }
            load(values, index);
        };
        loadDevice();
        StackPanel presetBar;
        presetBar.Orientation(Orientation::Horizontal);
        presetBar.Spacing(5);
        body.Children().Append(presetStatus);
        body.Children().Append(presetBar);
        presets.Width(135);
        Automation::AutomationProperties::SetAutomationId(presets, L"EqPresetPicker");
        presets.PlaceholderText(UiText(L"Presets", L"프리셋"));
        presetBar.Children().Append(presets);
        TextBox preset;
        preset.Width(103);
        preset.PlaceholderText(UiText(L"Name", L"이름"));
        presetBar.Children().Append(preset);
        const auto fillPresets = [&](const winrt::hstring& selected) {
            presets.Items().Clear();
            int index = 0;
            for (const auto& [name, values] : settings_.equalizer_presets) {
                const auto label = winrt::to_hstring(name);
                presets.Items().Append(box_value(label));
                if (label == selected) presets.SelectedIndex(index);
                ++index;
            }
        };
        fillPresets({});
        auto presetEvent = presets.SelectionChanged(guard("EQ preset selection", [&](auto const&, auto const&) {
            if (auto item = presets.SelectedItem()) {
                const auto label = unbox_value<hstring>(item);
                preset.Text(label);
                const auto found = settings_.equalizer_presets.find(winrt::to_string(label));
                if (found != settings_.equalizer_presets.end()) load(found->second);
            }
        }));

        std::vector<std::pair<Button, event_token>> buttons;
        const auto button = [&](const auto& parent, const wchar_t* text, auto handler) {
            Button b;
            b.Content(box_value(text));
            buttons.emplace_back(b, b.Click(guard("EQ command", handler)));
            parent.Children().Append(b);
            return b;
        };
        button(presetBar, UiText(L"Save", L"저장"), [&](auto const&, auto const&) {
            const auto label = preset.Text();
            if (label.empty()) return;
            settings_.equalizer_presets[winrt::to_string(label)] = settings_.device_equalizers[address];
            fillPresets(label);
        });
        button(presetBar, UiText(L"Delete", L"삭제"), [&](auto const&, auto const&) {
            if (presets.SelectedIndex() >= 0)
                settings_.equalizer_presets.erase(winrt::to_string(unbox_value<hstring>(presets.SelectedItem())));
            fillPresets({});
            preset.Text(L"");
        });
        if (!settings_.equalizer_protection_confirmed) {
            StackPanel review;
            review.Spacing(4);
            TextBlock explanation;
            explanation.TextWrapping(TextWrapping::Wrap);
            explanation.Text(UiText(L"Automatic was saved by an earlier version. Choose a mode to confirm it.",
                                     L"이전 버전에 자동 모드가 저장되어 있습니다. 사용할 모드를 확인하세요."));
            review.Children().Append(explanation);
            StackPanel choices;
            choices.Orientation(Orientation::Horizontal);
            choices.Spacing(6);
            review.Children().Append(choices);
            button(choices, UiText(L"Use limiter", L"리미터 사용"), [&, review](auto const&, auto const&) {
                protection.SelectedIndex(static_cast<int>(pcm_eq::Protection::Limiter));
                review.Visibility(Visibility::Collapsed);
            });
            button(choices, UiText(L"Keep automatic", L"자동 유지"), [&, review](auto const&, auto const&) {
                settings_.equalizer_protection_confirmed = true;
                review.Visibility(Visibility::Collapsed);
            });
            body.Children().Append(review);
        }
        button(presetBar, UiText(L"Reset", L"초기화"), [&](auto const&, auto const&) { presets.SelectedIndex(-1); load({}); });
        button(body, UiText(L"Open diagnostic logs", L"진단 로그 폴더 열기"), [&](auto const&, auto const&) {
            if (!eq_diagnostics::directory.empty())
                ShellExecuteW(nullptr, L"open", eq_diagnostics::directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        });

        TextBlock model, budsStatus, combinedEq, wearStatus;
        sidebar.Children().InsertAt(0, model);
        combinedEq.TextWrapping(TextWrapping::Wrap);
        device.Children().Append(combinedEq);
        title(quickPresets, UiText(L"Software presets", L"프로그램 프리셋"), 20);
        Grid tiles;
        tiles.ColumnSpacing(5);
        tiles.RowSpacing(5);
        for (int i = 0; i < 2; ++i) {
            ColumnDefinition column;
            column.Width({1, GridUnitType::Star});
            tiles.ColumnDefinitions().Append(column);
        }
        std::vector<event_token> tileEvents, tileClickEvents;
        for (int i = 0; i <= pcm_eq::preset_count; ++i) {
            if (i % 2 == 0) tiles.RowDefinitions().Append(RowDefinition());
            Primitives::ToggleButton tile;
            tile.Content(box_value(i == pcm_eq::preset_count ? UiText(L"Custom", L"사용자 정의") :
                UiText(pcm_eq::presets[i].english, pcm_eq::presets[i].korean)));
            tile.HorizontalAlignment(HorizontalAlignment::Stretch);
            Automation::AutomationProperties::SetAutomationId(tile, L"EqPreset" + std::to_wstring(i));
            tileEvents.push_back(tile.Checked(guard("EQ preset button", [&, i](auto const&, auto const&) {
                if (syncingTiles) return;
                if (i < pcm_eq::preset_count) load(pcm_eq::presets[i].values, i);
                else { activePreset = -1; presets.SelectedIndex(-1); update(); }
            })));
            tileClickEvents.push_back(tile.Click(guard("EQ preset indicator", [&, i](auto const& sender, auto const&) {
                if (i != (activePreset < 0 ? pcm_eq::preset_count : activePreset)) return;
                syncingTiles = true;
                sender.template as<Primitives::ToggleButton>().IsChecked(true);
                syncingTiles = false;
            })));
            tiles.Children().Append(tile);
            Grid::SetColumn(tile, i % 2);
            Grid::SetRow(tile, i / 2);
            presetTiles.push_back(tile);
        }
        quickPresets.Children().Append(tiles);
        update();
        model.FontSize(14);
        model.TextWrapping(TextWrapping::Wrap);
        budsStatus.TextWrapping(TextWrapping::Wrap);
        device.Children().Append(budsStatus);
        ComboBox preview;
        preview.Header(box_value(UiText(L"Device panel diagnostic preview", L"기기 제어 화면 진단 미리보기")));
        for (const auto label : {UiText(L"Live", L"실제 연결"), L"Galaxy Buds Pro", L"Galaxy Buds4 Pro",
                                 L"AirPods Pro 2", L"AirPods Pro 3", UiText(L"Generic device", L"일반 기기"),
                                 UiText(L"Disconnected", L"미연결")})
            preview.Items().Append(box_value(label));
        int initialPreview = 0;
        if (!equalizerCapturePath_.empty()) {
            wchar_t mode[4]{};
            if (GetEnvironmentVariableW(L"SSCONWINDOWS_EQ_PREVIEW", mode, static_cast<DWORD>(std::size(mode))) == 1 &&
                mode[0] >= L'1' && mode[0] <= L'6') initialPreview = mode[0] - L'0';
        }
        preview.SelectedIndex(initialPreview);
        if (initialPreview) {
            budsTab.IsChecked(true);
            device.Visibility(Visibility::Visible);
            quickPresets.Visibility(Visibility::Collapsed);
        }
        device.Children().Append(preview);
        const auto eligible = [&] { return preview.SelectedIndex() == 0 && controlCommand() != 0; };
        auto open = button(device, UiText(L"Reconnect controls", L"제어 채널 다시 연결"),
            [&](auto const&, auto const&) { if (eligible()) service_->request_buds(controlCommand()); });

        Grid batteries;
        std::array<TextBlock, 3> batteryValues;
        const wchar_t* labels[] = {UiText(L"Left", L"왼쪽"), UiText(L"Right", L"오른쪽"), UiText(L"Case", L"케이스")};
        for (size_t i = 0; i < batteryValues.size(); ++i) {
            ColumnDefinition column;
            column.Width({1, GridUnitType::Star});
            batteries.ColumnDefinitions().Append(column);
            StackPanel item;
            item.Spacing(2);
            item.HorizontalAlignment(HorizontalAlignment::Center);
            SymbolIcon symbol;
            symbol.Symbol(i == 2 ? Symbol::Folder : Symbol::Audio);
            item.Children().Append(symbol);
            title(item, labels[i], 11);
            batteryValues[i].HorizontalAlignment(HorizontalAlignment::Center);
            item.Children().Append(batteryValues[i]);
            batteries.Children().Append(item);
            Grid::SetColumn(item, static_cast<int>(i));
        }
        device.Children().Append(batteries);
        device.Children().Append(wearStatus);
        const auto apply = [&](uint8_t id, int value) {
            if (eligible() && service_->buds_status().valid)
                service_->request_buds((static_cast<unsigned>(id) << 8) | static_cast<unsigned>(value));
        };
        std::vector<std::pair<Primitives::ToggleButton, event_token>> choiceEvents;
        std::array<TextBlock, 2> sectionTitles;
        const auto makeChoices = [&](auto labels, uint8_t command, int count, const wchar_t* caption) {
            auto heading = sectionTitles[command == buds::equalizer ? 0 : 1];
            heading.Text(caption);
            heading.FontWeight(Windows::UI::Text::FontWeight{600});
            device.Children().Append(heading);
            Grid grid;
            grid.ColumnSpacing(5);
            grid.RowSpacing(5);
            for (int i = 0; i < (count == 6 ? 2 : 3); ++i) {
                ColumnDefinition column;
                column.Width({1, GridUnitType::Star});
                grid.ColumnDefinitions().Append(column);
            }
            std::vector<Primitives::ToggleButton> choices;
            const int columns = count == 6 ? 2 : 3;
            for (int i = 0; i < count; ++i) {
                if (i % columns == 0) grid.RowDefinitions().Append(RowDefinition());
                Primitives::ToggleButton child;
                child.Content(box_value(labels[i]));
                choiceEvents.emplace_back(child, child.Click([&, command, i, child](auto const&, auto const&) {
                    const auto state = service_->buds_status();
                    child.IsChecked((command == buds::equalizer ? state.eq : state.noise_mode) == i);
                    apply(command, i);
                }));
                grid.Children().Append(child);
                child.HorizontalAlignment(HorizontalAlignment::Stretch);
                Grid::SetColumn(child, i % columns);
                Grid::SetRow(child, i / columns);
                choices.push_back(child);
            }
            device.Children().Append(grid);
            return choices;
        };
        const wchar_t* eqNames[] = {UiText(L"Normal", L"일반"), UiText(L"Bass boost", L"저음 강조"),
            UiText(L"Soft", L"부드러운"), UiText(L"Dynamic", L"풍성한"), UiText(L"Clear", L"선명한"),
            UiText(L"Treble boost", L"고음 강조")};
        const wchar_t* noiseNames[] = {UiText(L"Off", L"끄기"), L"ANC", UiText(L"Ambient", L"주변 소리"), UiText(L"Adaptive", L"적응형")};
        auto eqButtons = makeChoices(eqNames, buds::equalizer, 6, UiText(L"Buds sound preset", L"버즈 순정 EQ"));
        auto noiseButtons = makeChoices(noiseNames, buds::noise, 4, UiText(L"Noise control", L"소음 제어"));
        ToggleSwitch touchLock, conversation;
        const auto setupSwitch = [&](auto control) {
            control.OnContent(box_value(UiText(L"On", L"켜짐")));
            control.OffContent(box_value(UiText(L"Off", L"꺼짐")));
            control.MinWidth(0);
            device.Children().Append(control);
        };
        setupSwitch(touchLock);
        setupSwitch(conversation);
        auto touchEvent = touchLock.Toggled([&](auto const&, auto const&) {
            if (!applying && service_->buds_status().touch >= 0) apply(buds::touch_lock, touchLock.IsOn());
        });
        auto conversationEvent = conversation.Toggled([&](auto const&, auto const&) {
            if (!applying) apply(buds::conversation, conversation.IsOn());
        });
        unsigned drawnRate = activeEncodedRate_;
        const auto refreshMeters = [&] {
            if (drawnRate != activeEncodedRate_) {
                drawnRate = activeEncodedRate_;
                update();
            }
            const auto clips = service_->equalizer_clips();
            auto attenuation = service_->equalizer_limiter_db();
            wchar_t meterLabel[160];
            if (isStreaming_) {
                swprintf_s(meterLabel, UiText(L"Peak reduction %.1f dB · Clipped %llu", L"피크 감쇄 %.1f dB · 클리핑 %llu"),
                           attenuation, static_cast<unsigned long long>(clips));
                clipStatus.Text(protection.SelectedIndex() == static_cast<int>(pcm_eq::Protection::Manual) && clips
                    ? std::wstring(UiText(L"Clipping detected · ", L"클리핑 감지 · ")) + meterLabel
                    : std::wstring(meterLabel));
            } else clipStatus.Text(UiText(L"Peak reduction — · Clipping —", L"피크 감쇄 — · 클리핑 —"));
        };
        uint64_t loggedNoiseReady = 0, loggedNoiseReport = 0;
        const auto refresh = [&] {
            if (address != settings_.last_device_mac) {
                address = settings_.last_device_mac;
                loadDevice();
            }
            const bool live = controlCommand() || isStreaming_;
            if (live && preview.SelectedIndex() != 0) preview.SelectedIndex(0);
            preview.IsEnabled(!live);
            const int demo = preview.SelectedIndex();
            auto state = eligible() ? service_->buds_status() : buds::Status{};
            const auto kind = demo ? demo <= 2 ? buds::open_vendor : demo <= 4 ? airpods::open : 0 : controlCommand();
            const bool apple = kind == airpods::open;
            const bool galaxy = kind && !apple;
            if (demo >= 1 && demo <= 4) {
                state.valid = true;
                state.left = 93; state.right = 88; state.battery_case = 75;
                state.noise_mode = 1; state.detect = 1;
                state.eq = galaxy ? 0 : -1;
                state.touch = galaxy ? 0 : -1;
                state.adaptive = apple;
                state.wear = {0, 1};
                state.model = demo == 4 ? buds::Model::AirPodsPro3 : buds::Model::AirPodsPro2UsbC;
            }
            const bool connected = demo ? demo != 6 : eligible() || isStreaming_;
            const auto name = demo ? winrt::unbox_value<hstring>(preview.Items().GetAt(demo)) :
                              apple && state.model != buds::Model::Unknown ? hstring(AirPodsModelName(state.model)) :
                              connected && !settings_.last_device_name.empty() ? AToW(settings_.last_device_name) : hstring{};
            const auto tabName = (apple || galaxy) && !name.empty() ? std::wstring(name) + UiText(L" controls", L" 제어")
                : connected ? UiText(L"Device information", L"기기 정보 및 제어") : UiText(L"Device controls", L"기기 제어");
            deviceTabLabel.Text(tabName);
            Automation::AutomationProperties::SetName(budsTab, tabName);
            batteries.Visibility(apple || galaxy ? Visibility::Visible : Visibility::Collapsed);
            sectionTitles[0].Visibility(galaxy ? Visibility::Visible : Visibility::Collapsed);
            sectionTitles[1].Visibility(apple || galaxy ? Visibility::Visible : Visibility::Collapsed);
            for (auto &item : eqButtons) item.Visibility(galaxy ? Visibility::Visible : Visibility::Collapsed);
            for (size_t i = 0; i < noiseButtons.size(); ++i)
                noiseButtons[i].Visibility((galaxy && i < 3) || (apple && (i < 3 || state.adaptive || airpods::can_set_optional(state))) ? Visibility::Visible : Visibility::Collapsed);
            touchLock.Visibility(galaxy ? Visibility::Visible : Visibility::Collapsed);
            conversation.Visibility(galaxy ? Visibility::Visible : Visibility::Collapsed);
            model.Text(!name.empty() ? name : hstring(connected ? UiText(L"Connected Bluetooth device", L"연결된 Bluetooth 기기")
                                                                 : UiText(L"No headset connected", L"연결된 이어폰이 없습니다")));
            const auto wear = [](int value) {
                return value == 0 ? UiText(L"In ear", L"착용") : value == 1 ? UiText(L"Out of ear", L"미착용") :
                       value == 2 ? UiText(L"In case", L"케이스 안") : L"—";
            };
            wearStatus.Visibility(apple ? Visibility::Visible : Visibility::Collapsed);
            if (apple) wearStatus.Text(std::wstring(UiText(L"Wear · Primary ", L"착용 · 주 ")) + wear(state.wear[0]) +
                                      UiText(L" / Secondary ", L" / 보조 ") + wear(state.wear[1]));
            if (connected && !apple && !galaxy && !demo) {
                wearStatus.Visibility(Visibility::Visible);
                wearStatus.Text(CodecText().Text());
            }
            combinedEq.Text(state.valid && state.eq > 0 && enabled.IsOn()
                ? UiText(L"Buds EQ + software EQ both active", L"버즈 자체 EQ와 프로그램 EQ가 모두 적용 중입니다.")
                : UiText(L"Device audio processing is separate from software EQ.", L"기기 자체 음향은 프로그램 EQ와 독립적입니다."));
            open.Visibility(state.unavailable ? Visibility::Visible : Visibility::Collapsed);
            open.IsEnabled(eligible());
            const auto error = [&]() -> const wchar_t* {
                switch (state.failure) {
                case buds::Failure::StatusTimeout: return UiText(L"No status response", L"이어폰 상태 응답 시간 초과");
                case buds::Failure::ServiceAbsent: return UiText(L"SPP service not found", L"SPP 서비스 없음");
                case buds::Failure::ChannelClosed: return apple ? UiText(L"AAP channel closed", L"AAP 채널 종료") : UiText(L"RFCOMM channel closed", L"RFCOMM 채널 종료");
                case buds::Failure::Sdp: return UiText(L"SDP discovery failed", L"SDP 서비스 조회 실패");
                default: return apple ? UiText(L"AAP L2CAP open failed", L"AAP L2CAP 연결 실패") : UiText(L"RFCOMM open failed", L"RFCOMM 연결 실패");
                }
            };
            budsStatus.Text(demo ? std::wstring(UiText(L"Preview only · Simulated data · Commands disabled", L"진단 미리보기 · 모의 데이터 · 명령 전송 꺼짐")) :
                state.command_pending ? UiText(L"Waiting for device confirmation…", L"기기 응답 대기 중…") :
                state.command_outcome == buds::Status::CommandOutcome::SendError ?
                    UiText(L"Could not send device setting", L"기기 설정 명령을 전송하지 못했습니다") :
                state.command_outcome == buds::Status::CommandOutcome::DifferentValue ?
                    UiText(L"Device reported a different setting", L"기기가 요청과 다른 설정값을 보고했습니다") :
                state.command_failed ? UiText(L"No matching setting response", L"일치하는 설정 응답이 없습니다") :
                state.unavailable ? std::wstring(error()) + L" · " + std::to_wstring(state.error)
                : std::wstring(state.valid && apple && state.noise_mode < 0
                    ? (airpods::can_control_noise(state)
                        ? UiText(L"Noise controls ready · current mode unknown", L"소음 제어 가능 · 현재 모드 미조회")
                        : UiText(L"Control connected · verifying noise control support…", L"제어 채널 연결됨 · 소음 제어 지원 확인 중…")) :
                    state.valid ? UiText(L"Control connected", L"제어 채널 연결됨") :
                    eligible() ? UiText(L"Waiting for headset status…", L"이어폰 상태 수신 중…") :
                    isStreaming_ ? UiText(L"No supported control protocol identified", L"지원되는 제어 프로토콜을 확인하지 못했습니다") :
                    UiText(L"No headset connected", L"연결된 이어폰이 없습니다")));
            const int values[] = {state.left, state.right, state.battery_case};
            for (size_t i = 0; i < batteryValues.size(); ++i) {
                auto label = values[i] >= 0 ? std::to_wstring(values[i]) + (state.charging[i] ? L"% ⚡" : L"%") :
                    state.last_battery[i] >= 0 ? std::wstring(UiText(L"Last ", L"마지막 ")) + std::to_wstring(state.last_battery[i]) + L"%" : L"—";
                batteryValues[i].Text(label);
                if (state.battery_time[i]) {
                    const auto received = static_cast<std::time_t>(state.battery_time[i]);
                    std::tm local{};
                    wchar_t at[32]{};
                    if (localtime_s(&local, &received) == 0) std::wcsftime(at, std::size(at), L"%H:%M:%S", &local);
                    ToolTipService::SetToolTip(batteryValues[i], box_value(std::wstring(UiText(L"Last update ", L"마지막 수신 ")) + at));
                } else ToolTipService::SetToolTip(batteryValues[i], nullptr);
            }
            const auto highlight = [&](const auto& group, int selected) {
                for (size_t i = 0; i < group.size(); ++i) {
                    const auto& item = group[i];
                    const bool active = state.valid && static_cast<int>(i) == selected;
                    item.IsEnabled(!demo && !state.command_pending && state.valid && selected >= 0);
                    item.IsChecked(active);
                }
            };
            highlight(eqButtons, state.eq);
            highlight(noiseButtons, state.noise_mode);
            if (apple) {
                const bool ready = !demo && !state.command_pending && airpods::can_control_noise(state);
                for (size_t i = 0; i < noiseButtons.size(); ++i)
                    noiseButtons[i].IsEnabled(ready && airpods::can_set_noise(state, static_cast<unsigned>(i)));
                if (!airpods::can_set_noise(state, 0)) ToolTipService::SetToolTip(noiseButtons[0], box_value(UiText(
                    L"Off requires permission reported by the AirPods", L"AirPods에서 소음 제어 끄기 허용 상태를 확인해야 합니다")));
                else ToolTipService::SetToolTip(noiseButtons[0], nullptr);
                const auto readyTick = ready && state.noise_ready_tick != loggedNoiseReady ? state.noise_ready_tick : 0;
                const auto reportTick = !demo && state.noise_report_tick != loggedNoiseReport ? state.noise_report_tick : 0;
                if (readyTick) loggedNoiseReady = readyTick;
                if (reportTick) loggedNoiseReport = reportTick;
                if (readyTick || reportTick) service_->log_device_control_ui(readyTick, reportTick);
            } else {
                ToolTipService::SetToolTip(noiseButtons[0], nullptr);
            }
            applying = true;
            touchLock.Header(box_value(state.touch < 0 ? UiText(L"Touch lock · unknown", L"터치 잠금 · 미조회") : UiText(L"Touch lock", L"터치 잠금")));
            conversation.Header(box_value(state.detect < 0 ? UiText(L"Conversation · unknown", L"대화 감지 · 미조회") : UiText(L"Conversation", L"대화 감지")));
            touchLock.IsEnabled(!demo && state.valid && state.touch >= 0);
            conversation.IsEnabled(!demo && state.valid && state.detect >= 0);
            if (state.touch >= 0) touchLock.IsOn(state.touch == 1);
            if (state.detect >= 0) conversation.IsOn(state.detect == 1);
            touchLock.Opacity(state.touch < 0 ? 0.55 : 1.);
            conversation.Opacity(state.detect < 0 ? 0.55 : 1.);
            if (state.touch < 0) { touchLock.OnContent(box_value(L"—")); touchLock.OffContent(box_value(L"—")); }
            else { touchLock.OnContent(box_value(UiText(L"On", L"켜짐"))); touchLock.OffContent(box_value(UiText(L"Off", L"꺼짐"))); }
            if (state.detect < 0) { conversation.OnContent(box_value(L"—")); conversation.OffContent(box_value(L"—")); }
            else { conversation.OnContent(box_value(UiText(L"On", L"켜짐"))); conversation.OffContent(box_value(UiText(L"Off", L"꺼짐"))); }
            applying = false;
        };
        auto timer = dispatcher_.CreateTimer();
        timer.Interval(std::chrono::milliseconds(500));
        auto subscription = timer.Tick(guard("EQ meter refresh", [&](auto const&, auto const&) { refreshMeters(); }));
        auto previewEvent = preview.SelectionChanged(guard("Device preview", [&](auto const&, auto const&) { refresh(); }));
        refreshMeters();
        refresh();

        winrt::handle closed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        if (!closed) winrt::throw_last_error();
        auto closeEvent = panel.Closed([signal = closed.get(), weak = get_weak(), timer](auto const&, auto const&) noexcept {
            try {
                timer.Stop();
                if (auto self = weak.get()) {
                    self->refreshDeviceControls_ = {};
                    self->equalizerWindow_ = nullptr;
                    self->settings_.save();
                }
            } catch (...) { eq_diagnostics::current_exception("EQ close"); }
            eq_diagnostics::log("EQ closed");
            SetEvent(signal);
        });
        auto bounds = panel.AppWindow();
        const auto area = Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(AppWindow().Id(),
            Microsoft::UI::Windowing::DisplayAreaFallback::Primary).WorkArea();
        const auto dpi = trayHwnd_ ? GetDpiForWindow(trayHwnd_) : 96;
        const int width = std::min(MulDiv(1050, dpi, 96), area.Width);
        const int height = std::min(MulDiv(760, dpi, 96), area.Height);
        bounds.MoveAndResize({area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height});
        eq_diagnostics::log("EQ controls constructed");
        back.RequestedTheme(PageScroller().RequestedTheme());
        panel.Content(back);
        equalizerWindow_ = panel;
        try {
            refreshDeviceControls_ = [&refresh] {
                try { refresh(); }
                catch (...) { eq_diagnostics::current_exception("EQ device status refresh"); }
            };
            panel.Activate();
            eq_diagnostics::log("EQ activated");
        } catch (...) {
            refreshDeviceControls_ = {};
            equalizerWindow_ = nullptr;
            timer.Stop();
            panel.Closed(closeEvent);
            try { panel.Close(); } catch (...) {}
            throw;
        }
        timer.Start();
        if (!equalizerCapturePath_.empty()) CaptureEqualizer(back, std::exchange(equalizerCapturePath_, {}));
        winrt::apartment_context ui;
        co_await winrt::resume_on_signal(closed.get());
        co_await ui;
        panel.Closed(closeEvent);
        timer.Stop();
        timer.Tick(subscription);
        presets.SelectionChanged(presetEvent);
        touchLock.Toggled(touchEvent);
        conversation.Toggled(conversationEvent);
        preview.SelectionChanged(previewEvent);
        for (const auto& [control, event] : buttons) control.Click(event);
        for (const auto& [control, event] : choiceEvents) control.Click(event);
        scroll.SizeChanged(sizeEvent);
        chart.SizeChanged(chartEvent);
        chart.PointerMoved(hoverEvent);
        for (size_t i = 0; i < tileEvents.size(); ++i) {
            presetTiles[i].Checked(tileEvents[i]);
            presetTiles[i].Click(tileClickEvents[i]);
        }
        for (size_t i = 0; i < sliders.size(); ++i) {
            sliders[i].ValueChanged(sliderEvents[i]);
            sliders[i].DoubleTapped(doubleTaps[i]);
            sliders[i].PointerWheelChanged(wheels[i]);
        }
        enabled.Toggled(enableEvent);
        protection.SelectionChanged(protectionEvent);
        compensate.Toggled(compensationEvent);
        softwareTab.Checked(softwareTabEvent);
        budsTab.Checked(budsTabEvent);
        } catch (...) {
            eq_diagnostics::current_exception("EQ open or teardown");
            AppendLog(LogTag::Error, UiText("Audio EQ error. See the diagnostic logs.", "오디오 EQ 오류. 진단 로그를 확인하세요."));
        }
    }

    void MainWindow::OnSetupClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (settingsWindow_) {
            settingsWindow_.AppWindow().Show();
            settingsWindow_.Activate();
            return;
        }

        Window panel;
        panel.Title(UiText(L"Setup & Help", L"설정 및 도움말"));
        const auto area = Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(AppWindow().Id(),
            Microsoft::UI::Windowing::DisplayAreaFallback::Primary).WorkArea();
        const auto dpi = trayHwnd_ ? GetDpiForWindow(trayHwnd_) : 96;
        const int width = std::min(MulDiv(660, dpi, 96), area.Width);
        const int height = std::min(MulDiv(720, dpi, 96), area.Height);
        panel.AppWindow().MoveAndResize({area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2,
            width, height});
        panel.AppWindow().Closing([weak = get_weak()](auto const& sender, auto const& args) {
            if (auto self = weak.get(); self && !self->trayExit_) {
                args.Cancel(true);
                sender.Hide();
            }
        });
        SettingsHome().Children().RemoveAt(0);
        panel.Content(SettingsSurface());
        settingsWindow_ = panel;
        ApplyBackdrop();
        panel.Activate();
    }

    void MainWindow::OnSetupGuideClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (is_portable()) ShowSetupGuide();
        else ShowFirstRun();
    }

    XamlRoot MainWindow::SettingsDialogRoot()
    {
        return settingsWindow_ && settingsWindow_.AppWindow().IsVisible()
            ? SettingsSurface().XamlRoot() : Content().XamlRoot();
    }

    winrt::fire_and_forget MainWindow::ShowFirstRun()
    {
        if (firstRunShowing_) co_return;
        auto lifetime = get_strong();
        firstRunShowing_ = true;
        struct ResetShowing {
            bool& value;
            ~ResetShowing() { value = false; }
        } showing{firstRunShowing_};
        try {
            ContentDialog dialog;
            dialog.Title(box_value(UiText(L"SSCOnWindows first-run setup", L"SSCOnWindows 최초 설정")));
            StackPanel body;
            body.Spacing(12);
            TextBlock instructions;
            instructions.TextWrapping(TextWrapping::Wrap);
            const auto adapter = detect_dongle_driver(A760_VID, A760_PID);
            const wchar_t *driver = adapter.mode == DongleDriverMode::WinUsbStream
                ? UiText(L"A760 detected with WinUSB.", L"A760 WinUSB 확인 완료.")
                : UiText(L"A760 WinUSB unavailable. Connect the dongle and check its driver.", L"A760 WinUSB를 사용할 수 없습니다. 동글을 연결하고 드라이버를 확인하세요.");
            instructions.Text(std::wstring(driver) + L"\n" + UiText(
                L"Set up the adapter and encoder, then place the headset in pairing mode and start discovery. Reopen Setup & Help for the next step.",
                L"동글과 인코더를 준비한 다음 이어폰을 페어링 모드로 전환하여 검색하세요. 다음 단계는 ‘설정 및 도움말’에서 열 수 있습니다."));
            body.Children().Append(instructions);
            ComboBox actions;
            actions.HorizontalAlignment(HorizontalAlignment::Stretch);
            const wchar_t *labels[] = {
                UiText(L"Check A760 and WinUSB", L"A760 및 WinUSB 확인"),
                UiText(L"WinUSB setup and driver recovery instructions", L"WinUSB 설치 및 드라이버 복원 안내"),
                UiText(L"Verify firmware and offer RAM initialization", L"펌웨어 검증 및 RAM 초기화"),
                UiText(L"Install WSL2 and Ubuntu", L"WSL2 및 Ubuntu 설치"),
                UiText(L"Register a local Samsung encoder file", L"삼성 인코더 파일 등록"),
                UiText(L"Import from my authorized Android phone (ADB)", L"승인한 내 Android 스마트폰에서 가져오기 (ADB)"),
                UiText(L"Check encoder and start self-test", L"인코더 실행 및 자체 테스트"),
                UiText(L"Scan for headphones", L"이어폰 검색"),
                UiText(L"Save setup as complete", L"설정 완료로 저장"),
            };
            for (auto label : labels) actions.Items().Append(box_value(label));
            actions.SelectedIndex(0);
            body.Children().Append(actions);
            CheckBox reconnect;
            reconnect.Content(box_value(UiText(L"Automatically connect to registered devices", L"등록 장치 자동 연결")));
            reconnect.IsChecked(settings_.auto_connect_mode != 2);
            body.Children().Append(reconnect);
            dialog.Content(body);
            dialog.PrimaryButtonText(UiText(L"Run selected step", L"선택 단계 실행"));
            dialog.SecondaryButtonText(UiText(L"Open guide", L"안내서 열기"));
            dialog.CloseButtonText(UiText(L"Later", L"나중에"));
            dialog.XamlRoot(SettingsDialogRoot());
            const auto choice = co_await dialog.ShowAsync();
            if (choice == ContentDialogResult::Secondary) { ShowSetupGuide(); co_return; }
            if (choice != ContentDialogResult::Primary) co_return;
            if (!reconnect.IsChecked().Value()) AutoConnectModeCombo().SelectedIndex(2);
            else if (settings_.auto_connect_mode == 2) AutoConnectModeCombo().SelectedIndex(0);
            switch (actions.SelectedIndex()) {
            case 0: RefreshDriverMode(); RunA760Diagnostics(); break;
            case 1: ShowDriverInstructions(true); break;
            case 2:
                if (adapter.mode == DongleDriverMode::WinUsbStream && !a760Active_)
                    VerifyA760Firmware({}, true);
                else RunA760Diagnostics();
                break;
            case 3: {
                if (sscBusy_ || a760Busy_ || service_->bluetooth_busy()) break;
                SetSscBusy(true);
                SscResult().Text(UiText(L"Checking WSL2…", L"WSL2 상태를 확인하고 있습니다…"));
                winrt::apartment_context ui;
                co_await winrt::resume_background();
                std::string report;
                try {
                    report = ssc_diagnose(false);
                } catch (...) {
                    report = "SSC_DEP_WSL2";
                }
                co_await ui;
                SetSscBusy(false);
                SscResult().Text(AToW(ExplainSsc(report, false)));
                if (report.find("SSC_DEP_WSL2") == std::string::npos) break;
                ContentDialog approval;
                approval.Title(box_value(UiText(L"Install WSL2 and Ubuntu", L"WSL2 및 Ubuntu 설치")));
                approval.Content(box_value(UiText(L"Windows may ask for administrator approval and a restart. After installation, launch Ubuntu once to create a Linux user.",
                                                  L"관리자 승인과 재부팅이 필요할 수 있습니다. 설치 후 Ubuntu를 한 번 실행하여 Linux 사용자를 만드세요.")));
                approval.PrimaryButtonText(UiText(L"Install", L"설치"));
                approval.CloseButtonText(UiText(L"Cancel", L"취소"));
                approval.XamlRoot(SettingsDialogRoot());
                if (co_await approval.ShowAsync() != ContentDialogResult::Primary) break;
                wchar_t executable[32768]{};
                const auto length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
                HKEY key = nullptr;
                if (length && length < ARRAYSIZE(executable) &&
                    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\Microsoft\Windows\CurrentVersion\RunOnce",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
                    const std::wstring command = L"\"" + std::wstring(executable, length) + L"\" --resume-setup";
                    if (RegSetValueExW(key, L"SSCOnWindows.SetupResume", 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(command.c_str()), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS) {
                        AppendLog(LogTag::Warn, UiText("Reopen SSCOnWindows after reboot to continue setup.", "재부팅 후 SSCOnWindows를 다시 열어 설정을 이어가세요."));
                    }
                    if (reinterpret_cast<INT_PTR>(ShellExecuteW(trayHwnd_, L"runas", L"wsl.exe",
                        L"--install -d Ubuntu --no-launch", nullptr, SW_SHOWNORMAL)) <= 32) {
                        RegDeleteValueW(key, L"SSCOnWindows.SetupResume");
                        AppendLog(LogTag::Warn, UiText("Could not start WSL installation.", "WSL 설치를 시작하지 못했습니다."));
                    }
                    RegCloseKey(key);
                } else {
                    AppendLog(LogTag::Error, UiText("Windows setup resume could not be registered.", "Windows 설정 재개를 등록하지 못했습니다."));
                }
                break;
            }
            case 4: InstallSscEncoder(); break;
            case 5: InstallSscEncoder(true); break;
            case 6: RunSscCheck(true); break;
            case 7: OnScanClick(nullptr, nullptr); break;
            case 8: settings_.first_run_done = true; settings_.save(); break;
            }
        } catch (...) {
            AppendLog(LogTag::Error, UiText("Setup could not complete this step.", "선택한 설정 단계를 진행하지 못했습니다."));
        }
    }

    void MainWindow::ShowSetupGuide()
    {
        auto dialog = ContentDialog();
        dialog.Title(winrt::box_value(UiText(L"Setup & Help", L"설정 및 도움말")));

        auto scroll = ScrollViewer();
        scroll.MaxHeight(520);
        scroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);

        auto stack = StackPanel();
        stack.Spacing(8);

        auto heading = [](const std::wstring& t) {
            auto tb = TextBlock();
            tb.Text(t);
            tb.FontWeight(winrt::Windows::UI::Text::FontWeight{ 600 });
            return tb;
        };
        auto para = [](const std::wstring& t) {
            auto tb = TextBlock();
            tb.Text(t);
            tb.TextWrapping(winrt::Microsoft::UI::Xaml::TextWrapping::Wrap);
            tb.Margin(winrt::Microsoft::UI::Xaml::Thickness{ 0.0, 0.0, 0.0, 4.0 });
            return tb;
        };

        if (IsKorean()) {
            stack.Children().Append(heading(L"설치 및 페어링"));
            stack.Children().Append(para(L"Secure Boot를 켠 상태에서 지원 동글용 서명된 WinUSB 드라이버를 사용하세요. "
                                         L"A760 감지 및 HCI 진단은 ‘Bluetooth 및 A760 관리’에서 확인할 수 있습니다."));
            stack.Children().Append(para(L"헤드셋을 페어링 모드로 전환한 뒤 ‘장치 검색’을 누르세요. "
                                         L"목록에서 헤드셋과 코덱을 선택하고 ‘연결’을 누르세요."));
            stack.Children().Append(heading(L"Windows Bluetooth 복원"));
            stack.Children().Append(para(L"스트리밍을 중지하고 문제 해결 메뉴에서 ‘Windows Bluetooth 복원 안내’를 여세요. "
                                         L"자세한 절차는 배포 ZIP의 docs/ko/setup.md를 참조하세요."));
        } else {
            stack.Children().Append(heading(L"How streaming works"));
            stack.Children().Append(para(L"SSC On Windows streams Windows audio over a USB Bluetooth dongle "
                                         L"(TP-Link UB500 / Realtek RTL8761B) with BTstack in USB (WinUSB) mode. "
                                         L"This bypasses the Windows Bluetooth stack entirely."));
            stack.Children().Append(para(L"With WinUSB active, this dongle is dedicated to SSC On Windows. "
                                         L"The Troubleshooting panel provides Device Manager instructions."));

            stack.Children().Append(heading(L"First-time setup"));
            stack.Children().Append(para(L"1) Connect the dongle. If Windows shows it as a Bluetooth adapter "
                                         L"(BTHUSB), use a trusted signed WinUSB package for that device."));
            stack.Children().Append(para(L"2) Put the Buds3 FE into pairing mode (hold both earbuds until the LED blinks)."));
            stack.Children().Append(para(L"3) Click 'Scan Devices' (about 8 s), then select your buds in the list."));
            stack.Children().Append(para(L"4) Pick a codec (SSC recommended for Buds3 FE; AAC/SBC fall back if unsupported) and click 'Connect'."));
            stack.Children().Append(para(L"5) Optional: choose an auto-connect mode under General settings."));

            stack.Children().Append(heading(L"Troubleshooting / FAQ"));
            stack.Children().Append(para(L"Q: No sound?  A: Verify the dongle state shows 'WinUSB (Streaming mode)' and a source "
                                         L"is playing. Windows output volume does not change the captured mix."));
            stack.Children().Append(para(L"Q: Reconnect fails?  A: In Bluetooth and A760, 'Reconnect Last' reuses the saved link key."));
            stack.Children().Append(para(L"Q: SSC bitrate?  A: 48 kHz High 229 / Standard 192 / Mobile 128 kbps; "
                                         L"'96k UHQ' upsamples to 96 kHz (250 / 442 / 584 kbps). Note: UHQ needs "
                                         L"the device to advertise the SSC UHQ capability bit - if it does not "
                                         L"(e.g. Buds3 FE), the app falls back to 48 kHz."));
            stack.Children().Append(para(L"Q: Back to normal Windows Bluetooth?  A: Open the restore instructions "
                                         L"under Troubleshooting and follow them in Device Manager."));
        }

        scroll.Content(stack);
        dialog.Content(scroll);
        dialog.PrimaryButtonText(UiText(L"Close", L"닫기"));
        dialog.XamlRoot(SettingsDialogRoot());
        dialog.ShowAsync();
    }

    void MainWindow::ShowDriverInstructions(bool enable_winusb)
    {
        if (isStreaming_) {
            AppendLog(LogTag::Warn, "Stop streaming before switching the dongle driver.");
            return;
        }

        const auto adapter = FindRtl8761Adapter();
        const auto report = adapter
            ? get_dongle_driver_instructions(adapter->vid, adapter->pid, enable_winusb, IsKorean())
            : DongleSwitchReport{DongleSwitchResult::NotPresent,
                  UiText("Connect one supported RTL8761BU adapter to identify the device. For other models, check the hardware ID and driver in Device Manager.",
                         "지원되는 RTL8761BU 동글 한 대를 연결하세요. 다른 모델은 장치 관리자에서 하드웨어 ID와 드라이버를 확인하세요.")};

        ContentDialog dialog;
        dialog.Title(box_value(enable_winusb ? UiText(L"WinUSB Setup", L"WinUSB 설정") : UiText(L"Windows Bluetooth Restore", L"Windows Bluetooth 복원")));
        TextBlock instructions;
        instructions.Text(AToW(report.message));
        instructions.TextWrapping(TextWrapping::Wrap);
        dialog.Content(instructions);
        dialog.CloseButtonText(UiText(L"Close", L"닫기"));
        dialog.XamlRoot(SettingsDialogRoot());
        dialog.ShowAsync();
    }

    void MainWindow::OnEnableStreamingClick(IInspectable const&, RoutedEventArgs const&)
    {
        ShowDriverInstructions(true);
    }

    void MainWindow::OnRestoreBtClick(IInspectable const&, RoutedEventArgs const&)
    {
        ShowDriverInstructions(false);
    }

    void MainWindow::UpdateStats(const A2dpService::StreamStats& stats, bool restoring)
    {
        if (!isStreaming_) return;
        if (!restoring) {
            if (!graphStats_.empty() && stats.bucket_index <= graphStats_.back().bucket_index) return;
            graphStats_.push_back(stats);
            while (graphStats_.front().bucket_index + 240 <= stats.bucket_index) graphStats_.pop_front();
            last_stats_tick_ = GetTickCount64();
        }
        if (trayHidden_) return;
        if (activeLdac_ && selectedCodecIndex_ == 3 && activeEncodedRate_) {
            const auto base = ldac::bitrate_base(activeEncodedRate_);
            const auto target = selectedQualityIndex_ < 3 && selectedQualityIndex_ >= 0
                ? base * (3u - static_cast<unsigned>(selectedQualityIndex_)) : 0u;
            if (ldacQualityPending_ && stats.applied_ldac_request == selectedQualityIndex_ && stats.bitrate_kbps && (!target || stats.bitrate_kbps == target)) {
                const auto quality = ProfileManager::index_to_quality(selectedQualityIndex_);
                workingProfile_.quality = quality;
                startingProfile_.quality = quality;
                SaveDeviceAudio();
                ldacQualityPending_ = false;
                ReconnectSettingsText().Text(UiText(L"LDAC quality applied live.", L"LDAC 품질을 실시간 적용했습니다."));
            }
            // The target label is updated from the selected codec and rate.
        }
        if (stats.applied_buffer_ms && stats.applied_buffer_ms != appliedBufferMs_) {
            appliedBufferMs_ = stats.applied_buffer_ms;
            UpdateBufferState();
        }
        char applied_rate[320];
        snprintf(applied_rate, sizeof(applied_rate),
                 stats.uses_rtp
                     ? UiText("Target %u kbps · encoded %.1f kbps · sent payload %.1f kbps · RTP %.1f kbps",
                              "목표 %u kbps · 인코딩 생성 %.1f kbps · 전송 페이로드 %.1f kbps · RTP %.1f kbps")
                     : UiText("Target %u kbps · encoded %.1f kbps · sent payload %.1f kbps · raw %.1f kbps",
                              "목표 %u kbps · 인코딩 생성 %.1f kbps · 전송 페이로드 %.1f kbps · 원시 전송 %.1f kbps"),
                 stats.bitrate_kbps, stats.produced_kbps, stats.payload_kbps, stats.rtp_kbps);
        BitrateText().Text(AToW(applied_rate));
        char buf[128];
        snprintf(buf, sizeof(buf), UiText("250 ms mean: %.2f ms", "250ms 평균: %.2f ms"), stats.latency_ms);
        LatencyText().Text(AToW(buf));
        char timing[512];
        snprintf(timing, sizeof(timing), UiText(
            "Encode avg %.2f / max %.2f / P95 %.2f / P99 %.2f ms | budget %.2f ms | exceeded %llu | playout stalls %llu | PCM %.1f ms",
            "인코딩 평균 %.2f / 최대 %.2f / P95 %.2f / P99 %.2f ms | 프레임 한도 %.2f ms | 초과 %llu회 | 전송 지연 %llu회 | PCM %.1f ms"),
            stats.encode_mean_ms, stats.encode_max_ms, stats.encode_p95_ms, stats.encode_p99_ms,
            stats.frame_budget_ms, static_cast<unsigned long long>(stats.deadline_exceeded),
            static_cast<unsigned long long>(stats.playout_stalls), stats.pcm_buffer_ms);
        EncodeBudgetText().Text(AToW(timing));
        snprintf(buf, sizeof(buf), UiText("Error Rate: %.2f%%", "오류율: %.2f%%"), stats.error_rate * 100.0);
        ErrorRateText().Text(AToW(buf));
        snprintf(buf, sizeof(buf), UiText("Loss Rate: %.2f%%", "손실률: %.2f%%"), stats.loss_rate * 100.0);
        LossRateText().Text(AToW(buf));
        snprintf(buf, sizeof(buf), UiText("Encoded queue %u packets / %u ms · peak %u · sent %llu",
                                           "인코딩 대기열 %u패킷 / %ums · 최대 %u · 전송 %llu"), stats.queue_depth,
                 stats.queue_ms, stats.peak_queue_depth, (unsigned long long)stats.sent_packets);
        QueueText().Text(AToW(buf));

        /* Severity highlighting, mirroring the CLI health rows (warn latency > 15 ms,
         * error/loss above the sparkline's 1 % visibility threshold are red). */
        LatencyText().Foreground(nullptr);
        ErrorRateText().Foreground(nullptr);
        LossRateText().Foreground(nullptr);
        if (stats.latency_ms > 15.0)
            LatencyText().Foreground(TagBrush(L"TagWarnBrush"));
        if (stats.error_rate >= 0.01f)
            ErrorRateText().Foreground(TagBrush(L"TagErrorBrush"));
        if (stats.loss_rate >= 0.01f)
            LossRateText().Foreground(TagBrush(L"TagErrorBrush"));

        /* Overall verdict from the same real numbers. Thresholds come from the
         * frame budget: an SSC frame is 864 samples, i.e. 18 ms at 48 kHz, so an
         * encode round-trip above that can no longer keep up.
         * docs/dev/PLAN_UX_DESIGN.md Faz 2: a short health word beside the
         * values, never a bare number. */
        const char* verdict = UiText("Good", "양호");
        LogTag tone = LogTag::Ok;
        if ((stats.frame_budget_ms > 0 && stats.encode_mean_ms > stats.frame_budget_ms) || stats.error_rate >= 0.05 ||
            stats.queue_ms >= appliedBufferMs_ + 40u || stats.recent_queue_drops > 1) {
            verdict = UiText("Poor", "불량");
            tone = LogTag::Error;
        } else if (stats.latency_ms > 10.0 || stats.error_rate >= 0.01 ||
                   stats.loss_rate >= 0.005 || stats.queue_ms > appliedBufferMs_ + 10u ||
                   stats.recent_queue_drops || stats.recent_stalls || (!stats.acl_free && stats.queue_depth)) {
            verdict = UiText("Fair", "보통");
            tone = LogTag::Warn;
        }
        std::string health(verdict);
        health += "  -  ";
        std::string why;
        auto why_add = [&why](const char* s) {
            if (!why.empty()) why += " / ";
            why += s;
        };
        if (stats.frame_budget_ms > 0 && stats.encode_mean_ms > stats.frame_budget_ms)
            why_add(UiText("mean encode time exceeds the frame budget", "평균 인코딩 시간이 프레임 시간보다 깁니다"));
        if (stats.error_rate >= 0.01)
            why_add(UiText("send errors", "전송 오류"));
        if (stats.loss_rate >= 0.005)
            why_add(UiText("audio dropped", "오디오 프레임 손실"));
        if (stats.recent_queue_drops)
            why_add(UiText("encoded packets dropped in this interval", "최근 구간 인코딩 패킷 폐기"));
        if (stats.recent_stalls)
            why_add(UiText("playout timing stalled in this interval", "최근 구간 전송 타이밍 지연"));
        if (stats.queue_ms > appliedBufferMs_ + 10u)
            why_add(UiText("encoded packets accumulating", "인코딩된 패킷이 대기열에 쌓입니다"));
        if (!stats.acl_free && stats.queue_depth)
            why_add(UiText("waiting for ACL credits", "ACL 크레딧 반환 대기"));
        health += why.empty() ? UiText("No drops or send errors in the last 250 ms", "최근 250ms에 폐기 또는 전송 오류 없음") : why;
        if (stats.queue_rejections && !stats.recent_queue_drops)
            health += std::string(UiText(" · Session drops ", " · 세션 누적 폐기 ")) + std::to_string(stats.queue_rejections);
        StreamHealthText().Text(AToW(health));
        if (auto brush = TagBrush(tone == LogTag::Ok    ? L"TagOkBrush"
                                 : tone == LogTag::Warn  ? L"TagWarnBrush"
                                                         : L"TagErrorBrush")) {
            StreamHealthText().Foreground(brush);
        }

        /* Mark the block fresh again; UpdateFreshness() ages it from here so a
         * dead stats feed cannot masquerade as live numbers. */
        stats_are_fresh_ = true;
        UpdateFreshness();

        char counters[480];
        snprintf(counters, sizeof(counters), UiText(
            "Total · PCM drops %llu · send errors %llu · encoded packet drops %llu (%.1f ms) · ACL free %s · wait/retry %llu/%llu · HCI completed %llu · playout stalls %llu · PCM gaps %llu · encoder errors %llu",
            "누적 · PCM 손실 %llu · 전송 오류 %llu · 인코딩 패킷 폐기 %llu (%.1f ms) · ACL 가용 %s · 대기/재시도 %llu/%llu · HCI 완료 %llu · 전송 지연 %llu · PCM 공급 중단 %llu · 인코더 오류 %llu"),
            (unsigned long long)stats.dropped_frames, (unsigned long long)stats.send_fails,
            (unsigned long long)stats.queue_rejections, stats.lost_media_ms,
            stats.acl_free < 0 ? "—" : std::to_string(stats.acl_free).c_str(), (unsigned long long)stats.acl_credit_waits,
            (unsigned long long)stats.credit_retries, (unsigned long long)stats.acl_completed,
            (unsigned long long)stats.playout_stalls, (unsigned long long)stats.pcm_gaps, (unsigned long long)stats.encoder_errors);
        TransportCountersText().Text(AToW(counters));
        snprintf(counters, sizeof(counters), UiText(
            "Last 250 ms · send errors %llu · encoded drops %llu · ACL wait/retry %llu/%llu · playout stalls %llu%s",
            "최근 250ms · 전송 오류 %llu · 인코딩 패킷 폐기 %llu · ACL 대기/재시도 %llu/%llu · 전송 지연 %llu%s"),
            (unsigned long long)stats.recent_send_errors, (unsigned long long)stats.recent_queue_drops,
            (unsigned long long)stats.recent_acl_waits, (unsigned long long)stats.recent_credit_retries,
            (unsigned long long)stats.recent_stalls, stats.recent_queue_drops
                ? UiText(" · audio may be missing", " · 오디오 손실 가능") : "");
        RecentTransportText().Text(AToW(counters));
        UpdateSparkline();
    }

    /* Plan Faz 2: dynamic values must not look current when they are not.
     * The core pushes stats ~1 Hz while streaming and nothing at all when
     * stopped, so after a few seconds without a tick the panel is greyed out
     * and the freshness line says so explicitly. */
    void MainWindow::UpdateFreshness()
    {
        if (!StatsFreshnessText()) return;
        if (!stats_are_fresh_) {
            StatsFreshnessText().Text(UiText(L"no stream - statistics are not being collected", L"스트림이 없어 통계를 수집하지 않습니다"));
            for (auto t : { LatencyText(), ErrorRateText(), LossRateText(), QueueText() }) {
                if (t) t.Opacity(0.45);
            }
            return;
        }
        uint64_t age_ms = GetTickCount64() - last_stats_tick_;
        char buf[64];
        snprintf(buf, sizeof(buf), UiText("updated %.1f s ago", "%.1f초 전에 업데이트"), age_ms / 1000.0);
        StatsFreshnessText().Text(AToW(buf));
        const bool stale = age_ms > 2000;
        if (stale) {
            StreamHealthText().Text(UiText(L"No recent measurements", L"최근 측정값 없음"));
            StreamHealthText().Foreground(nullptr);
            UpdateSparkline();
        }
        for (auto t : { LatencyText(), ErrorRateText(), LossRateText(), QueueText() }) {
            if (t) t.Opacity(stale ? 0.45 : 1.0);
        }
        if (stale) StatsFreshnessText().Text(UiText(L"last sample over 2 s ago", L"마지막 측정 후 2초 이상 지났습니다"));
    }

    /* Plan Faz 2: show what the headset really advertises. Nothing is inferred;
     * before the link is up the panel says the capabilities are unknown rather
     * than rendering an all-false list. */
    void MainWindow::UpdateDeviceCaps()
    {
        auto caps = isStreaming_ && service_ ? service_->get_device_caps() : A2dpService::DeviceCaps{};
        const bool officialAdaptive = (isStreaming_ || hasSelectedDevice_) &&
            connection_session::authenticate_before_profile(isStreaming_ ? startingProfile_.device_name : selectedDevice_.name);
        const auto officialNote = officialAdaptive
            ? UiText("\nCVJ lists aptX Adaptive and LHDC for VVT-1.", "\nCVJ 공식 사양 · VVT-1 aptX Adaptive 및 LHDC 지원 표기.")
            : "";
        const bool ssc_options = selectedCodecIndex_ == 0;
        const bool ldac_options = selectedCodecIndex_ == 3;
        const auto codecEnabled = [&](unsigned index, bool available, bool implemented = true) {
            auto item = CodecCombo().Items().GetAt(RowFor(codecRows, index)).as<ComboBoxItem>();
            item.IsEnabled(implemented && (!caps.known || available));
            ToolTipService::SetToolTip(item, box_value(!implemented
                ? UiText(L"Encoder or protocol is not implemented.", L"인코더 또는 프로토콜 미구현")
                : !caps.known ? UiText(L"Capability is checked on connection.", L"연결 후 지원 여부 확인")
                : available ? UiText(L"Advertised by peer. New modes require device testing.", L"상대 기기 지원 확인. 신규 모드는 실물 재생 검증 필요")
                : UiText(L"Peer does not advertise compatible settings.", L"상대 기기가 호환 설정을 광고하지 않음")));
        };
        codecEnabled(0, caps.ssc);
        codecEnabled(1, caps.aac);
        codecEnabled(2, caps.sbc);
        codecEnabled(3, caps.ldac_rates != 0);
        for (unsigned i = 0; i < 4; ++i) codecEnabled(5 + i, (caps.extra_codecs & (1u << i)) != 0);
        if (caps.known && !(caps.extra_codecs & 1))
            ToolTipService::SetToolTip(CodecCombo().Items().GetAt(RowFor(codecRows, 5)).as<ComboBoxItem>(),
                box_value(UiText(L"SBC XQ needs a compatible dual-channel SBC endpoint, 16 blocks, 8 subbands and the required bitpool.",
                                 L"SBC XQ에 필요한 듀얼 채널·16블록·8서브밴드·비트풀 조건을 만족하는 SBC SEP가 없습니다.")));
        codecEnabled(9, (caps.supported_ssc_modes & 4) != 0);
        codecEnabled(10, (caps.supported_ssc_modes & 8) != 0);
        const bool adaptiveLocal = (AdaptiveEncoder::available() || AdaptiveEncoder::r1_available());
        const bool adaptiveCompatible = (caps.extra_codecs & 0x10) != 0;
        codecEnabled(11, adaptiveCompatible, adaptiveLocal);
        ToolTipService::SetToolTip(CodecCombo().Items().GetAt(RowFor(codecRows, 11)).as<ComboBoxItem>(),
            box_value(!adaptiveLocal ? UiText(L"Local Adaptive encoder failed its self-test or is missing.", L"로컬 Adaptive 인코더가 없거나 자체 테스트에 실패했습니다.") :
                      !caps.known ? UiText(L"Local encoder ready. Remote capability is checked on connection.", L"로컬 인코더 준비 완료. 연결 후 상대 기기의 지원 여부를 확인합니다.") :
                      caps.adaptive_busy && !adaptiveCompatible ? UiText(L"The compatible R2 endpoint is already in use.", L"호환 R2 엔드포인트가 이미 사용 중입니다.") :
                      !caps.adaptive_advertised && caps.discovery_incomplete ? UiText(L"Some endpoints could not be queried. See the AVDTP discovery log.", L"일부 SEP 조회에 실패했습니다. AVDTP 검색 로그를 확인하세요.") :
                      !caps.adaptive_advertised ? UiText(L"No 0x000000D7:0x00AD endpoint was advertised in this session.", L"이번 연결에 0x000000D7:0x00AD 엔드포인트가 없습니다.") :
                      !adaptiveCompatible ? UiText(L"The peer's Adaptive profile does not match 48 kHz R1/R2 stereo.", L"기기가 광고한 Adaptive 프로필이 48kHz R1/R2 스테레오와 일치하지 않습니다.") :
                      UiText(L"48 kHz R1/R2 stereo available. Wireless playback requires testing.", L"48kHz R1/R2 스테레오 사용 가능. 실물 재생 검증이 필요합니다.")));
        codecEnabled(12, false, false);
        codecEnabled(13, (caps.extra_codecs & 0x20) != 0);
        RateCombo().Items().GetAt(1).as<ComboBoxItem>().Content(box_value(ldac_options ? L"96 kHz" : L"96 kHz SSC UHQ"));
        RateCombo().Items().GetAt(3).as<ComboBoxItem>().Content(box_value(ssc_options ? L"48 kHz SSC" : L"48 kHz"));
        for (uint32_t index = 1; index <= 5; ++index) {
            const uint8_t flag = index == 1 ? 8 : index == 2 ? 1 : index == 3 ? 2 : 4;
            const uint8_t ldacFlag = index == 1 ? 4 : index == 2 ? 32 : index == 3 ? 16 : index == 5 ? 8 : 0;
            const bool enabled = ldac_options ? ldacFlag && (!caps.known || (caps.ldac_rates & ldacFlag)) :
                                 ssc_options ? index <= 4 && (!caps.known || (caps.supported_ssc_modes & flag)) :
                                 (index == 2 || index == 3) &&
                                 (!caps.known || (caps.rate_options(selectedCodecIndex_) & (index == 2 ? 1u : 2u)));
            RateCombo().Items().GetAt(index).as<ComboBoxItem>().IsEnabled(enabled);
        }
        if (!caps.known) {
            DeviceCapsHintText().Text(L"");
            DeviceCapsText().Text(AToW(std::string(adaptiveLocal
                ? UiText("Adaptive encoder ready. Remote codecs are checked on connection.", "Adaptive 인코더 준비 완료. 연결 시 기기 지원 코덱을 확인합니다.")
                : UiText("Remote codecs are checked on connection.", "연결 시 기기 지원 코덱을 확인합니다.")) + officialNote));
            return;
        }
        std::string list;
        auto add = [&list](const char* name) {
            if (!list.empty()) list += ", ";
            list += name;
        };
        if (caps.sbc) add("SBC");
        if (caps.aac) add("AAC");
        if (caps.ssc) add("SSC");
        if (caps.ldac_rates) add("LDAC");

        if (caps.extra_codecs & 2) add("aptX");
        if (caps.extra_codecs & 4) add("aptX HD");
        if (caps.extra_codecs & 8) add("aptX Low Latency");
        if (caps.adaptive_advertised) add("aptX Adaptive");
        if (caps.lhdc_versions & 1) add("LHDC V2");
        if (caps.lhdc_versions & 2) add("LHDC V3/V4/LLAC");
        if (caps.lhdc_versions & 4) add("LHDC V5");
        if (caps.lhdc_versions & 8) add("LHDC LL");
        if (list.empty()) list = "none advertised";
        std::string text = UiText("Remote codecs: ", "기기 광고 코덱: ") + list;
        if (caps.extra_codecs & 1)
            text += UiText("\nSBC quality mode: XQ (dual channel)", "\nSBC 확장 품질: XQ (듀얼 채널)");
        text += UiText("\nAdaptive · local: ", "\nAdaptive · 로컬: ");
        text += adaptiveLocal ? UiText("48 kHz R1/R2 host", "48kHz R1/R2 호스트") : UiText("unavailable", "사용 불가");
        text += UiText(" · this connection: ", " · 현재 연결: ");
        text += adaptiveCompatible && adaptiveLocal ? UiText("compatible endpoint", "호환 SEP 확인") :
            caps.adaptive_busy ? UiText("R2 endpoint in use", "R2 SEP 사용 중") :
            caps.adaptive_advertised ? UiText("no usable profile", "사용 가능한 프로필 없음") :
            caps.discovery_incomplete ? UiText("incomplete discovery", "일부 SEP 응답 확인 불가") :
            UiText("not advertised", "광고 없음");
        if (caps.ssc) {
            char buf[32];
            snprintf(buf, sizeof(buf), " (cap 0x%02X)", caps.ssc_cap);
            text += buf;
        }
        DeviceCapsText().Text(AToW(text + officialNote));

        DeviceCapsHintText().Text(caps.ssc
            ? UiText(L"Unavailable SSC rates are disabled based on headset capabilities and compatibility.",
                     L"헤드셋의 지원 정보와 호환성에 따라 사용할 수 없는 SSC 항목을 비활성화했습니다.")
            : UiText(L"This headset did not advertise SSC.", L"이 헤드셋은 SSC 지원을 광고하지 않았습니다."));
    }

    void MainWindow::ResetStatistics()
    {
        graphStats_.clear();
        for (auto text : { LatencyText(), ErrorRateText(), LossRateText(), QueueText(), EncodeBudgetText(), RecentTransportText(), TransportCountersText() })
            text.Text(L"—");
        StreamHealthText().Text(UiText(L"No active measurements", L"재생 통계 없음"));
        StreamHealthText().Foreground(nullptr);
        UpdateSparkline();
    }

    void MainWindow::OnGraphSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        UpdateSparkline();
    }

    void MainWindow::UpdateSparkline()
    {
        if (trayHidden_) return;
        if (!StatsGraph() || !GraphMean() || !GraphPeak() || !GraphBudget() || !GraphMidLine() ||
            !GraphTopTick() || !GraphMidTick() || !QueueGraph() || !GraphPcmQueue() ||
            !GraphMediaQueue() || !QueueGraphTopTick()) return;
        const double width = StatsGraph().ActualWidth();
        const double height = StatsGraph().ActualHeight();
        if (width <= 0 || height <= 0) return;
        const uint64_t latest = std::max(GetTickCount64() / 250, graphStats_.empty() ? uint64_t{0} : graphStats_.back().bucket_index + 1);
        while (!graphStats_.empty() && graphStats_.front().bucket_index + 240 <= latest) graphStats_.pop_front();
        const double budget = graphStats_.empty() ? 0 : graphStats_.back().frame_budget_ms;
        double peak = std::max(5.0, budget);
        for (const auto &stats : graphStats_) peak = std::max(peak, stats.bucket_peak_ms);
        const double step = std::pow(10.0, std::floor(std::log10(peak)));
        const double upper = std::ceil(peak / step) * step;
        const auto y = [height, upper](double value) { return height - 2 - value / upper * (height - 4); };
        char label[40];
        snprintf(label, sizeof(label), "%.1f ms", upper);
        GraphTopTick().Text(AToW(label));
        snprintf(label, sizeof(label), "%.1f ms", upper / 2);
        GraphMidTick().Text(AToW(label));
        auto set_line = [&](auto line, double value) {
            line.X1(0); line.X2(width);
            line.Y1(y(value)); line.Y2(y(value));
        };
        set_line(GraphMidLine(), upper / 2);
        set_line(GraphBudget(), budget);
        GraphBudget().Visibility(budget > 0 ? Visibility::Visible : Visibility::Collapsed);
        const auto series = [&](auto value, auto heightFor, double seriesWidth, bool needsEncode) {
            Media::PathGeometry geometry;
            Media::PathFigure figure{nullptr};
            uint64_t previous = 0;
            for (const auto &stats : graphStats_) {
                if (needsEncode && !stats.bucket_samples) continue;
                const auto age = latest - stats.bucket_index;
                const Windows::Foundation::Point point(
                    static_cast<float>(seriesWidth * (1.0 - age / 240.0)),
                    static_cast<float>(heightFor(value(stats))));
                if (!figure || stats.bucket_index != previous + 1) {
                    figure = Media::PathFigure();
                    figure.StartPoint(point);
                    geometry.Figures().Append(figure);
                }
                Media::LineSegment segment;
                segment.Point(point);
                figure.Segments().Append(segment);
                previous = stats.bucket_index;
            }
            return geometry;
        };
        GraphMean().Data(series([](const auto& point) { return point.bucket_mean_ms; }, y, width, true));
        GraphPeak().Data(series([](const auto& point) { return point.bucket_peak_ms; }, y, width, true));

        const auto queueHeight = QueueGraph().ActualHeight();
        const auto queueWidth = QueueGraph().ActualWidth();
        if (queueHeight <= 0 || queueWidth <= 0) return;
        double queuePeak = 10;
        for (const auto& point : graphStats_)
            queuePeak = std::max({queuePeak, point.pcm_buffer_ms, static_cast<double>(point.queue_ms)});
        const auto queueUpper = std::ceil(queuePeak / 10) * 10;
        snprintf(label, sizeof(label), "%.0f ms", queueUpper);
        QueueGraphTopTick().Text(AToW(label));
        const auto queueY = [queueHeight, queueUpper](double value) {
            return queueHeight - 2 - value / queueUpper * (queueHeight - 4);
        };
        GraphPcmQueue().Data(series([](const auto& point) { return point.pcm_buffer_ms; }, queueY, queueWidth, false));
        GraphMediaQueue().Data(series([](const auto& point) { return point.queue_ms; }, queueY, queueWidth, false));
        SparklineCaption().Text(UiText(
            L"Top: encode mean (accent), peak (coral), budget (dashed) · Bottom: PCM buffer (accent), encoded queue (coral)",
            L"위쪽 · 인코딩 평균(강조색), 최대(주황), 프레임 한도(점선) / 아래쪽 · PCM 버퍼(강조색), 인코딩 대기열(주황)"));
    }

    void MainWindow::UpdateUI(const A2dpService::State& state, const std::string& text)
    {
        const bool wasStreaming = isStreaming_;
        trayState_ = state;
        const bool linkEnded = state == A2dpService::State::Idle && text == "status.waiting_saved_device";
        if (state == A2dpService::State::Streaming) {
            releasingSession_ = false;
            autoConnect_.connected(startingProfile_.device_address, GetTickCount64());
            RememberLastDevice(startingProfile_.device_address, startingProfile_.device_name);
        }
        if (linkEnded && !pendingAudioSettings_ && !restoringAudioSettings_ && wasStreaming) {
            const auto now = GetTickCount64();
            autoConnect_.reset_attempts(now);
            autoConnect_.attempted(startingProfile_.device_address, now, true);
        }
        RefreshTray();
        UpdateStatusCard(state, text);

        switch (state) {
        case A2dpService::State::Idle:
            releasingSession_ = false;
            SetStreamingUi(false);
            RefreshDeviceList();
            if (!queuedReconnectAddress_.empty()) {
                const auto address = std::exchange(queuedReconnectAddress_, {});
                const auto name = std::exchange(queuedReconnectName_, {});
                LoadDeviceAudio(address, true);
                StartStream(address, name, UiText("Queued reconnect", "예약된 재연결"));
            }
            break;
        case A2dpService::State::Connecting:
        case A2dpService::State::Reconnecting:
            DirectConnectButton().IsEnabled(false);
            break;
        case A2dpService::State::Streaming:
            SetStreamingUi(true);
            UpdateDeviceCaps();
            break;
        case A2dpService::State::Error:
            releasingSession_ = false;
            if (adaptiveReprobeActive_ && !pendingAudioSettings_) adaptiveReprobeActive_ = false;
            SetStreamingUi(false);
            break;
        }
        RefreshConnectionActions();
        if (state == A2dpService::State::Reconnecting) {
            stats_are_fresh_ = false;
            ResetStatistics();
        }
        if (state == A2dpService::State::Error && text.rfind("error.adaptive_", 0) == 0) {
            const auto message = text == "error.adaptive_busy"
                ? UiText(L"The compatible Adaptive endpoint is already in use.", L"호환 Adaptive SEP가 사용 중입니다.")
                : text == "error.adaptive_incompatible"
                ? UiText(L"The reported Adaptive capability is incompatible with 48 kHz R1/R2 host mode.", L"광고된 Adaptive 설정이 48kHz R1/R2 호스트 모드와 호환되지 않습니다.")
                : text == "error.adaptive_incomplete"
                ? UiText(L"Some endpoints could not be queried. See the diagnosis log.", L"일부 SEP를 조회하지 못했습니다. 진단 로그를 확인하세요.")
                : UiText(L"This session did not report an Adaptive endpoint.", L"이 세션에서 Adaptive 엔드포인트가 확인되지 않았습니다.");
            StatusDetailText().Text(message);
            AppendLog(LogTag::Warn, WToA(message));
        }
        if (state == A2dpService::State::Error && text == "error.encoder_init" && service_) {
            const auto detail = service_->ssc_error();
            if (!detail.empty()) {
                const auto message = settings_.ssc_experimental_native
                    ? std::string(UiText("Native SSC needs the bundled DLL and standard stereo SSC at 44.1/48 kHz, 192 kbps. Select WSL2 to retry.",
                                         "네이티브 SSC에는 배포 DLL과 일반 스테레오 SSC 44.1/48kHz, 192kbps가 필요합니다. WSL2를 선택해 다시 시도하세요.")) + "\n" + detail
                    : ExplainSsc(detail, settings_.ssc_native);
                SscResult().Text(AToW(message));
                StatusDetailText().Text(AToW(message.substr(0, message.find('\n'))));
                AppendLog(LogTag::Error, message);
            }
        }
        if (state == A2dpService::State::Streaming && !startingProfile_.device_address.empty()) {
            RefreshDeviceList(startingProfile_.device_address);
            workingProfile_ = startingProfile_;
            const auto& address = startingProfile_.device_address;
            if (!wasStreaming && !pendingAudioSettings_ && !restoringAudioSettings_ &&
                (settings_.device_audio.contains(address) || settings_.device_equalizers.contains(address) ||
                 settings_.device_playback_volume.contains(address))) {
                AppliedProfileText().Text(UiText(L"Saved device settings applied", L"이 기기의 저장된 설정 적용됨"));
                AppliedProfileText().Visibility(Visibility::Visible);
                appliedProfileUntil_ = GetTickCount64() + 5000;
            }
            if (service_->set_playout_buffer(settings_.audio_buffer_ms)) {
                workingProfile_.audio_buffer_ms = settings_.audio_buffer_ms;
            }
            if (playbackVolumeAddress_ == address && settings_.device_playback_volume.try_emplace(address, playbackVolume_).second)
                settings_.save();
            SaveDeviceAudio();
            if (adaptiveReprobeActive_) {
                adaptiveReprobeActive_ = false;
                LoadDeviceAudio(startingProfile_.device_address);
            }
            if (audioApplyTick_) {
                AppendLog(LogTag::Data, std::string(UiText("Settings interruption (session restart): ", "설정 적용 중 재생 중단 시간(세션 재시작): ")) +
                    std::to_string(GetTickCount64() - audioApplyTick_) + " ms");
                audioApplyTick_ = 0;
            }
            if (pendingAudioSettings_ || restoringAudioSettings_) {
                if (restoringAudioSettings_) {
                    LoadDeviceAudio(startingProfile_.device_address);
                    ReconnectSettingsText().Text(std::wstring(UiText(L"Previous settings restored · ", L"이전 설정 복구 · ")) +
                                                std::wstring(AToW(audioApplyFailure_)));
                } else {
                    ReconnectSettingsText().Text(UiText(L"Audio settings applied.", L"오디오 설정 적용 완료."));
                }
                service_->end_audio_reconfiguration();
                const bool reapply = audioSettingsChangedDuringApply_ && !restoringAudioSettings_;
                pendingAudioSettings_ = false;
                restoringAudioSettings_ = false;
                audioSettingsChangedDuringApply_ = false;
                if (reapply) MarkAudioSettingsChanged();
            }
        } else if ((state == A2dpService::State::Error || linkEnded) && pendingAudioSettings_) {
            adaptiveReprobeActive_ = false;
            pendingAudioSettings_ = false;
            const auto& copy = CopyForKey(text);
            audioApplyFailure_ = startingProfile_.codec + " · " + (copy.headline[0] ? copy.headline : text);
            ReconnectSettingsText().Text(UiText(L"Settings failed. Restoring the previous session…", L"설정 적용 실패. 이전 세션을 복구하는 중…"));
            RestoreAudioSettings(workingProfile_);
        } else if ((state == A2dpService::State::Error || linkEnded) && restoringAudioSettings_ && !applyingAudioSettings_) {
            service_->end_audio_reconfiguration();
            restoringAudioSettings_ = false;
            audioApplyTick_ = 0;
            ReconnectSettingsText().Text(UiText(L"Previous settings could not be restored.", L"이전 설정을 복구할 수 없습니다."));
        }
        if (refreshDeviceControls_) refreshDeviceControls_();
        AppendLog(LogTag::Data, "[State] " + text);
    }

    /* Status card = the one place that answers "is it working, and what do I do
     * next?". Glyph + headline + explanation + explicit next step, so the state
     * never depends on color alone (PLAN_UX_DESIGN.md Faz 1). */
    void MainWindow::UpdateStatusCard(const A2dpService::State& state, const std::string& key)
    {
        StateCopy copy = BaseCopyForState(state);

        /* A known localization key refines (and for errors overrides) the copy.
         * status.connected while streaming should still read as streaming. */
        if (!key.empty()) {
            const StateCopy& byKey = CopyForKey(key);
            const bool isErrorKey = key.rfind("error.", 0) == 0;
            const bool keyDrivesHeadline = isErrorKey || state == A2dpService::State::Idle;
            if (byKey.headline && byKey.headline[0]) {
                if (keyDrivesHeadline || key == "status.waiting_audio" || key == "status.disconnecting") copy.headline = byKey.headline;
                if (byKey.detail && byKey.detail[0]) copy.detail = byKey.detail;
                if (byKey.action && byKey.action[0]) copy.action = byKey.action;
                if (isErrorKey || state != A2dpService::State::Streaming) {
                    copy.glyph = byKey.glyph;
                    copy.tone = byKey.tone;
                }
            } else if (state == A2dpService::State::Error && !isErrorKey) {
                copy.detail = key.c_str();
            }
        }

        StatusHeadlineText().Text(AToW(copy.headline));
        StatusDetailText().Text(AToW(copy.detail));

        if (copy.action && copy.action[0]) {
            StatusActionText().Text(AToW(std::string(UiText("Next: ", "다음 단계: ")) + copy.action));
            StatusActionText().Visibility(Visibility::Visible);
        } else {
            StatusActionText().Text(L"");
            StatusActionText().Visibility(Visibility::Collapsed);
        }

        StatusGlyph().Glyph(hstring(std::wstring(1, copy.glyph)));

        /* Tone drives only the glyph color - the headline text carries the same
         * information, so color is never the sole signal. */
        switch (copy.tone) {
        case Tone::Ok:    StatusGlyph().Foreground(TagBrush(L"TagOkBrush"));    break;
        case Tone::Warn:  StatusGlyph().Foreground(TagBrush(L"TagWarnBrush"));  break;
        case Tone::Error: StatusGlyph().Foreground(TagBrush(L"TagErrorBrush")); break;
        default:          StatusGlyph().Foreground(TagBrush(L"TagDataBrush"));  break;
        }
    }

    void MainWindow::RefreshDeviceList(const std::string& selectAddress)
    {
        const auto selected = !selectAddress.empty() ? selectAddress :
                              hasSelectedDevice_ ? selectedDevice_.addr_str : std::string{};
        const auto devices = service_->get_devices();
        auto list = DeviceListView();
        int selectedIndex = -1;
        const bool previousReady = uiReady_;
        uiReady_ = false;
        list.Items().Clear();
        for (const auto& dev : devices) {
            if (dev.addr_str == selected) {
                selectedIndex = static_cast<int>(list.Items().Size());
                selectedDevice_ = dev;
            }
            const auto name = dev.name.empty() || dev.name == dev.addr_str
                ? std::string(UiText("Unknown device", "알 수 없는 기기")) : dev.name;
            const auto connected = isStreaming_ && dev.addr_str == startingProfile_.device_address;
            const char* badge = connected ? UiText(" · Connected", " · 연결됨") :
                dev.saved ? UiText(" · Saved", " · 등록됨") : "";
            Controls::ListViewItem row;
            row.Tag(box_value(AToW(dev.addr_str)));
            TextBlock label;
            label.Text(AToW(name + badge + "\n(" + dev.addr_str + ")"));
            label.TextWrapping(TextWrapping::Wrap);
            row.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            row.Content(label);
            list.Items().Append(row);
        }
        list.SelectedIndex(selectedIndex);
        hasSelectedDevice_ = selectedIndex >= 0;
        uiReady_ = previousReady;
        RefreshDeviceAutoConnect();
        RefreshConnectionActions();
    }

    void MainWindow::UpdateStatusDevice(const std::string& name, const std::string& mac)
    {
        StatusDeviceText().Text(mac.empty() ? hstring(L"\u2014") : name.empty() || name == mac ? hstring(UiText(L"Unknown device", L"알 수 없는 기기")) : AToW(name));
        StatusDeviceMacText().Text(mac.empty() ? hstring(L"") : AToW(mac));
    }

    void MainWindow::OnToggleLogClick(IInspectable const&, RoutedEventArgs const&)
    {
        /* Collapse by hiding the panel only - the TextBlocks stay in LogLines so
         * history survives (PLAN_UX_DESIGN.md Faz 1: "keeps entries"). */
        auto panel = LogPanel();
        if (!panel) return;
        const bool collapsed = panel.Visibility() == Visibility::Collapsed;
        panel.Visibility(collapsed ? Visibility::Visible : Visibility::Collapsed);
        LogToggleButton().Content(winrt::box_value(collapsed ? UiText(L"Hide log", L"로그 숨기기") : UiText(L"Show log", L"로그 표시")));
        if (collapsed) {
            dispatcher_.TryEnqueue([this] {
                auto scrollable = LogScroller().ScrollableHeight();
                LogScroller().ScrollToVerticalOffset(scrollable);
            });
        }
    }

    void MainWindow::OnAudioBufferPresetChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_) return;
        const int index = AudioBufferPreset().SelectedIndex();
        if (index < 0 || index > 3 || loadingDeviceAudio_) return;
        settings_.audio_buffer_preset = index;
        if (index == 3) {
            settings_.save();
            return;
        }
        applyingBufferPreset_ = true;
        AudioBufferSlider().Value(index == 0 ? 16 : index == 1 ? 40 : 80);
        applyingBufferPreset_ = false;
        settings_.save();
    }

    void MainWindow::OnAudioBufferChanged(IInspectable const&, Controls::Primitives::RangeBaseValueChangedEventArgs const& args)
    {
        if (!uiReady_) return;
        settings_.audio_buffer_ms = static_cast<uint32_t>(args.NewValue());
        if (loadingDeviceAudio_) return;
        if (service_ && trayState_ == A2dpService::State::Streaming && !applyingAudioSettings_) {
            service_->set_playout_buffer(settings_.audio_buffer_ms);
            workingProfile_.audio_buffer_ms = settings_.audio_buffer_ms;
            if (!workingProfile_.device_address.empty())
                settings_.device_buffers[workingProfile_.device_address] = settings_.audio_buffer_ms;
        }
        if (!applyingBufferPreset_) AudioBufferPreset().SelectedIndex(3);
        UpdateBufferState();
        if (!applyingBufferPreset_) settings_.save();
    }

    void MainWindow::UpdateBufferState()
    {
        const std::string applied = appliedBufferMs_ ? std::to_string(appliedBufferMs_) + " ms" : "—";
        BufferStateText().Text(AToW(std::string(UiText("Playout target: ", "재생 버퍼 목표: ")) +
            std::to_string(settings_.audio_buffer_ms) + UiText(" ms · Active: ", " ms · 적용 중: ") + applied +
            UiText("\nLive buffer changes are gradual. PCM queue occupancy appears in live statistics.",
                   "\n재생 버퍼는 점진적으로 조절됩니다. PCM 대기열 점유량은 실시간 통계에 표시됩니다.")));
    }

    void MainWindow::OnApplyAudioSettings(IInspectable const&, RoutedEventArgs const&)
    {
        ApplyPendingSettings();
    }

    winrt::fire_and_forget MainWindow::OnAdaptiveReprobeClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (!service_ || a760Busy_ || sscBusy_ || applyingAudioSettings_ || pendingAudioSettings_ ||
            restoringAudioSettings_ || releasingSession_ || adaptiveReprobeActive_ ||
            !(AdaptiveEncoder::available() || AdaptiveEncoder::r1_available())) co_return;
        const auto mac = isStreaming_ ? startingProfile_.device_address : selectedDevice_.addr_str;
        const auto name = isStreaming_ ? startingProfile_.device_name : selectedDevice_.name;
        const bool restore = isStreaming_;
        if (mac.empty() || (!restore && service_->bluetooth_busy())) co_return;
        adaptiveReprobeActive_ = true;
        if (restore) {
            auto lifetime = get_strong();
            if (audioSettingsTimer_) audioSettingsTimer_.Stop();
            applyingAudioSettings_ = true;
            RefreshConnectionActions();
            service_->begin_audio_reconfiguration();
            winrt::apartment_context ui;
            co_await winrt::resume_background();
            service_->stop_for_audio_reconfiguration();
            co_await ui;
            applyingAudioSettings_ = false;
            if (trayExit_) co_return;
            SetStreamingUi(false);
            pendingAudioSettings_ = true;
            audioApplyFailure_.clear();
            if (!StartStream(mac, name, UiText("Fresh Adaptive discovery", "Adaptive 호환성 재탐색"), false, true)) {
                adaptiveReprobeActive_ = pendingAudioSettings_ = false;
                RestoreAudioSettings(workingProfile_);
            }
        } else if (!StartStream(mac, name, UiText("Fresh Adaptive discovery", "Adaptive 호환성 재탐색"), false, true)) {
            adaptiveReprobeActive_ = false;
        }
    }

    winrt::fire_and_forget MainWindow::ApplyPendingSettings()
    {
        if (!isStreaming_ || trayState_ != A2dpService::State::Streaming || applyingAudioSettings_ ||
            pendingAudioSettings_ || !service_ || settings_.last_device_mac.empty()) co_return;
        auto lifetime = get_strong();
        applyingAudioSettings_ = true;
        RefreshConnectionActions();
        service_->begin_audio_reconfiguration();
        audioApplyTick_ = GetTickCount64();
        const auto mac = settings_.last_device_mac;
        const auto name = settings_.last_device_name;
        ReconnectSettingsText().Text(UiText(L"Reconnecting for audio settings…", L"오디오 설정 적용을 위해 자동 재연결 중…"));
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        service_->stop_for_audio_reconfiguration();
        co_await ui;
        applyingAudioSettings_ = false;
        if (trayExit_) co_return;
        SetStreamingUi(false);
        audioSettingsChangedDuringApply_ = false; // StartStream reads the latest values.
        pendingAudioSettings_ = true;
        audioApplyFailure_.clear();
        if (!StartStream(mac, name, UiText("Apply audio settings", "오디오 설정 적용"))) {
            audioApplyFailure_ = "stream start rejected";
            pendingAudioSettings_ = false;
            RestoreAudioSettings(workingProfile_);
        }
    }

    winrt::fire_and_forget MainWindow::RestoreAudioSettings(ConnectionProfile profile)
    {
        if (restoringAudioSettings_ || trayExit_) co_return;
        if (profile.device_address.empty()) {
            service_->end_audio_reconfiguration();
            co_return;
        }
        auto lifetime = get_strong();
        restoringAudioSettings_ = true;
        applyingAudioSettings_ = true;
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        service_->stop_for_audio_reconfiguration();
        co_await ui;
        applyingAudioSettings_ = false;
        if (trayExit_) co_return;
        startingProfile_ = profile;
        RestorePlaybackVolume(profile.device_address);
        if (!service_->start_streaming(profile)) {
            RestorePlaybackVolume({});
            service_->end_audio_reconfiguration();
            restoringAudioSettings_ = false;
            audioApplyTick_ = 0;
            ReconnectSettingsText().Text(UiText(L"Previous settings could not be restored.", L"이전 설정을 복구할 수 없습니다."));
        }
    }

    void MainWindow::LoadDeviceAudio(const std::string& address, bool useDefaults)
    {
        diagnostic::event(diagnostic::Severity::Debug, "ui", "read_settings", "peer=" + address);
        const auto found = settings_.device_audio.find(address);
        if (const auto buffer = settings_.device_buffers.find(address); buffer != settings_.device_buffers.end() || useDefaults) {
            loadingDeviceAudio_ = true;
            const auto ms = buffer == settings_.device_buffers.end() ? 40u : std::clamp(buffer->second, 10u, 150u);
            AudioBufferPreset().SelectedIndex(ms == 16 ? 0 : ms == 40 ? 1 : ms == 80 ? 2 : 3);
            AudioBufferSlider().Value(ms);
            settings_.audio_buffer_ms = ms;
            UpdateBufferState();
            loadingDeviceAudio_ = false;
        }
        if (found == settings_.device_audio.end() && !useDefaults) return;
        audioSettingsAddress_ = address;
        const AppSettings::DeviceAudioValues defaults{4, 0, 0, 0, 0, 0};
        const auto& values = found == settings_.device_audio.end() ? defaults : found->second;
        loadingDeviceAudio_ = true;
        CodecCombo().SelectedIndex(RowFor(codecRows, std::clamp(values[0], 0, 13)));
        QualityCombo().SelectedIndex(RowFor(qualityRows, std::clamp(values[1], 0, values[0] == 3 ? 3 : 2)));
        const auto rate = values[2];
        const int rateIndex = rate == 96000 ? 1 : rate == 44100 ? 2 : rate == 88200 && values[0] == 3 ? 5 :
            rate == 48000 ? (values[0] == 0 && values[4] == static_cast<int>(Ssc48Mode::HiFi) ? 4 : 3) : 0;
        RateCombo().SelectedIndex(values[0] == 4 ? 0 : rateIndex);
        if (values[0] == 3) BitDepthCombo().SelectedIndex(values[3] == 16 ? 1 : 2);
        if (values[0] == 0) ApplyBitrateSnap(std::clamp(values[5], 0, 886));
        loadingDeviceAudio_ = false;
    }

    void MainWindow::SaveDeviceAudio()
    {
        const auto& profile = workingProfile_;
        if (profile.device_address.empty()) return;
        const AppSettings::DeviceAudioValues values{
            ProfileManager::codec_to_index(profile.codec), ProfileManager::quality_to_index(profile.quality),
            static_cast<int>(profile.sample_rate), static_cast<int>(profile.bit_depth),
            static_cast<int>(profile.ssc_48_mode), static_cast<int>(profile.bitrate_kbps)};
        auto& stored = settings_.device_audio[profile.device_address];
        auto &buffer = settings_.device_buffers[profile.device_address];
        if (stored == values && buffer == profile.audio_buffer_ms) return;
        diagnostic::event(diagnostic::Severity::Debug, "ui", "save_settings", "peer=" + profile.device_address);
        stored = values;
        buffer = profile.audio_buffer_ms;
        settings_.save();
    }

    void MainWindow::OnA760AutoInitChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (!uiReady_) return;
        settings_.a760_auto_init = A760AutoInitCheck().IsChecked().Value();
        settings_.save();
    }

    void MainWindow::OnCopyDiagnosticLog(IInspectable const&, RoutedEventArgs const&)
    {
        Windows::ApplicationModel::DataTransfer::DataPackage data;
        data.SetText(AToW(diagnostic_log_ + "\n" + a760Log_ + "\n" + (service_ ? service_->negotiation_log() : "")));
        Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(data);
        Windows::ApplicationModel::DataTransfer::Clipboard::Flush();
    }

    void MainWindow::OnDiagnosticLevelChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        const auto level = DiagnosticLevelCombo().SelectedIndex();
        if (!uiReady_ || level < 0 || level > 2) return;
        settings_.diagnostic_level = level;
        diagnostic::set_level(static_cast<diagnostic::Level>(level));
        settings_.save();
    }

    void MainWindow::OnOpenDiagnosticFolder(IInspectable const&, RoutedEventArgs const&)
    {
        const auto folder = AToW(get_config_dir());
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    winrt::fire_and_forget MainWindow::OnSaveDiagnosticLog(IInspectable const& sender, RoutedEventArgs const&)
    {
        auto lifetime = get_strong();
        try {
            StackPanel panel;
            panel.Spacing(10);
            ComboBox scope;
            scope.Header(box_value(UiText(L"Export scope", L"내보낼 범위")));
            for (const auto label : {UiText(L"All retained events", L"보관된 전체 이벤트"),
                                     UiText(L"Most recent failure", L"최근 오류"),
                                     UiText(L"Current or most recent session", L"현재 또는 마지막 연결 세션")})
                scope.Items().Append(box_value(label));
            scope.SelectedIndex(0);
            panel.Children().Append(scope);
            CheckBox named;
            named.Content(box_value(UiText(L"Include device names and Bluetooth addresses", L"장치 이름과 Bluetooth 주소 포함")));
            named.IsChecked(false);
            panel.Children().Append(named);
            ContentDialog options;
            const auto source = sender.try_as<FrameworkElement>();
            options.XamlRoot(source ? source.XamlRoot() : Content().XamlRoot());
            options.Title(box_value(UiText(L"Diagnostic ZIP", L"진단 ZIP")));
            options.Content(panel);
            options.PrimaryButtonText(UiText(L"Choose file", L"저장 위치 선택"));
            options.CloseButtonText(UiText(L"Cancel", L"취소"));
            if (co_await options.ShowAsync() != ContentDialogResult::Primary) co_return;
            const auto path = ChooseA760Path(true, false, L"ssconwindows-diagnostics.zip", L"zip");
            if (path.empty()) co_return;
            const auto mode = static_cast<diagnostic::Scope>(scope.SelectedIndex());
            const auto include_names = named.IsChecked().Value();
            const auto safe_settings = "{\"diagnostic_level\":" + std::to_string(settings_.diagnostic_level) +
                ",\"auto_connect_mode\":" + std::to_string(settings_.auto_connect_mode) +
                ",\"audio_buffer_ms\":" + std::to_string(settings_.audio_buffer_ms) +
                ",\"native_ssc\":" + (settings_.ssc_experimental_native ? "true" : "false") + "}\n";
            winrt::apartment_context ui;
            bool saved = false;
            co_await winrt::resume_background();
            try { saved = diagnostic::save_zip(path, mode, include_names, safe_settings); }
            catch (...) {}
            co_await ui;
            if (!trayExit_) AppendLog(saved ? LogTag::Ok : LogTag::Error,
                saved ? UiText("Diagnostic ZIP saved.", "진단 ZIP을 저장했습니다.")
                      : UiText("Could not save diagnostic ZIP.", "진단 ZIP을 저장하지 못했습니다."));
        } catch (...) {
            if (!trayExit_) AppendLog(LogTag::Error, UiText("Could not export diagnostics.", "진단 로그를 내보내지 못했습니다."));
        }
    }

    void MainWindow::OnSscEngineChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!uiReady_) return;
        settings_.ssc_native = SscEngineCombo().SelectedIndex() == 1;
        settings_.ssc_experimental_native = SscEngineCombo().SelectedIndex() == 2;
        SetSscBusy(sscBusy_);
        settings_.save();
        SscResult().Text(L"");
        if (selectedCodecIndex_ == 0 || selectedCodecIndex_ == 4) MarkAudioSettingsChanged();
    }

    void MainWindow::SetSscBusy(bool busy)
    {
        sscBusy_ = busy;
        RefreshConnectionActions();
        SscEngineCombo().IsEnabled(!busy);
        SscInstallButton().IsEnabled(!busy && !settings_.ssc_experimental_native);
        SscDiagnoseButton().IsEnabled(!busy);
        SscTestButton().IsEnabled(!busy);
    }

    void MainWindow::OnSscInstallClick(IInspectable const&, RoutedEventArgs const&)
    {
        InstallSscEncoder();
    }

    winrt::fire_and_forget MainWindow::InstallSscEncoder(bool fromAdb)
    {
        if (sscBusy_ || a760Busy_ || service_->bluetooth_busy()) co_return;
        if (settings_.ssc_experimental_native) {
            SscResult().Text(UiText(L"The native experiment uses the packaged DLL. Select WSL2 to register a Samsung encoder.",
                                   L"네이티브 실험은 배포 DLL을 사용합니다. 삼성 인코더를 등록하려면 WSL2를 선택하세요."));
            co_return;
        }
        auto lifetime = get_strong();
        try {
            const auto blob = fromAdb ? std::filesystem::path{} : ChooseA760Path(false, true);
            if (!fromAdb && blob.empty()) co_return;
            const auto tools = ssc_tools_dir();
            if (tools.empty()) throw std::runtime_error("SSC setup script missing");
            const auto args = L"-NoProfile -NoExit -File " + ssc_quote((tools / L"ssc_setup.ps1").wstring())
                + L" -Engine " + (settings_.ssc_native ? L"Qiling" : L"WSL2")
                + (fromAdb ? std::wstring(L" -ImportFromAdb") : L" -Blob " + ssc_quote(blob.wstring()));
            SHELLEXECUTEINFOW exec{};
            exec.cbSize = sizeof(exec);
            exec.fMask = SEE_MASK_NOCLOSEPROCESS;
            exec.lpFile = L"powershell.exe";
            exec.lpParameters = args.c_str();
            exec.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&exec) || !exec.hProcess) throw std::runtime_error("PowerShell launch failed");
            SetSscBusy(true);
            SscResult().Text(UiText(L"Finish setup and close its PowerShell window, then run the self-test.",
                                   L"설치를 마치고 PowerShell 창을 닫은 뒤 자체 테스트를 실행하세요."));
            winrt::apartment_context ui;
            co_await winrt::resume_background();
            WaitForSingleObject(exec.hProcess, INFINITE);
            CloseHandle(exec.hProcess);
            co_await ui;
            SetSscBusy(false);
        } catch (...) {
            SetSscBusy(false);
            SscResult().Text(UiText(L"Could not open SSC setup. See docs/ko/setup.md.",
                                   L"설치 프로그램을 열지 못했습니다. docs/ko/setup.md를 확인하세요."));
        }
    }

    void MainWindow::OnSscDiagnoseClick(IInspectable const&, RoutedEventArgs const&)
    {
        RunSscCheck(false);
    }

    void MainWindow::OnSscTestClick(IInspectable const&, RoutedEventArgs const&)
    {
        RunSscCheck(true);
    }

    winrt::fire_and_forget MainWindow::RunSscCheck(bool selfTest)
    {
        if (sscBusy_ || a760Busy_) co_return;
        if (service_->bluetooth_busy()) {
            SscResult().Text(UiText(L"Stop discovery and streaming first.", L"검색과 스트리밍을 먼저 중지하세요."));
            co_return;
        }
        auto lifetime = get_strong();
        SetSscBusy(true);
        SscResult().Text(UiText(L"Checking the SSC encoder…", L"SSC 인코더를 확인하고 있습니다…"));
        const bool native = settings_.ssc_native;
        const bool reference = settings_.ssc_experimental_native;
        const uint32_t rate = SelectedSampleRate() == 44100 ? 44100 : 48000;
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        std::string result;
        try {
            if (reference) {
                if (ssc_native_self_test(rate)) {
                    result = UiText("Native SSC DLL encoded a stereo test frame. Headset playback requires hardware testing.",
                                    "네이티브 SSC DLL이 스테레오 테스트 프레임을 인코딩했습니다. 이어폰 재생은 실물 검증이 필요합니다.");
                } else {
                    result = UiText("Native SSC check failed. Check the bundled DLL or select WSL2.",
                                    "네이티브 SSC 검사에 실패했습니다. 배포 DLL을 확인하거나 WSL2를 선택하세요.");
                }
            } else {
                result = selfTest ? ssc_self_test(native, rate) : ssc_diagnose(native);
            }
        } catch (...) {
            result = "SSC_DEP_START";
        }
        co_await ui;
        SscResult().Text(AToW(reference ? result : ExplainSsc(result, native)));
        SetSscBusy(false);
    }

    void MainWindow::OnA760DiagnosticsClick(IInspectable const&, RoutedEventArgs const&)
    {
        RunA760Diagnostics();
    }

    winrt::fire_and_forget MainWindow::RunA760Diagnostics()
    {
        if (a760Busy_ || sscBusy_) co_return;
        auto lifetime = get_strong();
        const bool korean = IsKorean();
        SetA760Busy(true);
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        std::string result;
        try {
            result = diagnose_a760(korean);
        } catch (...) {
            result = korean ? "A760 진단 중 오류가 발생했습니다." : "A760 diagnostics failed.";
        }
        co_await ui;
        ShowA760Result(std::move(result));
        SetA760Busy(false);
    }

    void MainWindow::SetA760Busy(bool busy)
    {
        a760Busy_ = busy;
        RefreshConnectionActions();
        A760DiagnosticsButton().IsEnabled(!busy);
        A760DownloadButton().IsEnabled(!busy);
        A760LocalButton().IsEnabled(!busy);
        A760InitializeButton().IsEnabled(!busy && a760Firmware_.has_value());
        A760SaveLogButton().IsEnabled(!busy && !a760Log_.empty());
    }

    void MainWindow::ShowA760Result(std::string result)
    {
        a760Log_ += result + "\n";
        // The complete trace is saved separately so fragment logs do not stretch the window.
        constexpr size_t maxPreview = 1600;
        if (result.size() > maxPreview) {
            const auto start = result.find('\n', result.size() - maxPreview);
            if (start != std::string::npos)
                result = std::string(UiText("Showing end of log. Save for full trace.\n",
                                            "로그 끝부분을 표시합니다. 전체 기록은 저장할 수 있습니다.\n"))
                       + result.substr(start + 1);
        }
        A760DiagnosticsResult().Text(AToW(result));
        AppendLog(LogTag::Data, "[A760] " + result);
    }

    void MainWindow::OnA760DownloadClick(IInspectable const&, RoutedEventArgs const&)
    {
        VerifyA760Firmware({});
    }

    void MainWindow::OnA760LocalClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (a760Busy_) return;
        try {
            auto directory = ChooseA760Path(false);
            if (!directory.empty()) VerifyA760Firmware(std::move(directory));
        } catch (...) {
            ShowA760Result(UiText("Could not open the firmware folder picker.",
                                 "펌웨어 폴더 선택 창을 열지 못했습니다."));
            SetA760Busy(false);
        }
    }

    winrt::fire_and_forget MainWindow::VerifyA760Firmware(std::filesystem::path directory, bool offerInitialization)
    {
        if (a760Busy_ || sscBusy_) co_return;
        auto lifetime = get_strong();
        a760Firmware_.reset();
        SetA760Busy(true);
        A760DiagnosticsResult().Text(UiText(L"Verifying firmware…", L"펌웨어를 검증하고 있습니다…"));
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        std::string report;
        std::optional<A760Firmware> verified;
        try {
            verified = A760Firmware::prepare(directory, report);
        } catch (const std::exception& e) {
            report += std::string("ABORT: ") + e.what() + "\n";
        } catch (...) {
            report += "ABORT: firmware verification failed\n";
        }
        co_await ui;
        a760Firmware_ = std::move(verified);
        report += a760Firmware_
            ? UiText("File checks passed. RAM initialization requires separate confirmation.",
                     "파일 검증을 통과했습니다. RAM 초기화 시작에는 별도 승인이 필요합니다.")
            : UiText("Verification failed. Try the local folder with matching upstream files.",
                     "검증에 실패했습니다. 공식 원본 파일 두 개가 있는 로컬 폴더로 다시 확인하세요.");
        ShowA760Result(std::move(report));
        SetA760Busy(false);
        if (offerInitialization && a760Firmware_) InitializeA760();
    }

    void MainWindow::OnA760InitializeClick(IInspectable const&, RoutedEventArgs const&)
    {
        InitializeA760();
    }

    winrt::fire_and_forget MainWindow::InitializeA760(bool atStartup)
    {
        if (a760Busy_ || sscBusy_ || !service_ || (!atStartup && !a760Firmware_)) co_return;
        if (service_->bluetooth_busy()) {
            ShowA760Result(UiText("Stop discovery and streaming before starting the experiment.",
                                 "실험을 시작하기 전에 장치 검색과 스트리밍을 중지하세요."));
            co_return;
        }
        auto lifetime = get_strong();
        SetA760Busy(true);
        std::optional<A760Firmware> prepared;
        if (!atStartup) {
            ContentDialog approval;
            approval.Title(box_value(UiText(L"Experimental A760 RAM patch", L"A760 실험용 RAM 패치")));
            TextBlock body;
            body.TextWrapping(TextWrapping::Wrap);
            body.Text(UiText(L"Load the verified Linux patch into RAM on one A760 REV_0200? This Windows path is experimental. If it fails, unplug and reconnect the dongle.",
                             L"검증한 Linux 패치를 A760 REV_0200 한 대의 RAM에 로드하시겠습니까? Windows 실험 경로입니다. 실패하면 동글을 뺐다가 다시 연결하세요."));
            approval.Content(body);
            approval.PrimaryButtonText(UiText(L"Approve RAM load", L"RAM 로드 승인"));
            approval.CloseButtonText(UiText(L"Cancel", L"취소"));
            approval.DefaultButton(ContentDialogButton::Close);
            approval.XamlRoot(SettingsDialogRoot());
            ContentDialogResult result = ContentDialogResult::None;
            try {
                result = co_await approval.ShowAsync();
            } catch (...) {
                SetA760Busy(false);
                co_return;
            }
            if (result != ContentDialogResult::Primary) {
                SetA760Busy(false);
                co_return;
            }
            prepared = std::move(*a760Firmware_);
            a760Firmware_.reset();
        }
        A760DiagnosticsResult().Text(UiText(L"Initializing A760 RAM…", L"A760 RAM을 초기화하고 있습니다…"));
        const bool allowStartupPatch = settings_.a760_auto_init;
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        std::string report;
        bool ready = false;
        try {
            if (atStartup) prepared = A760Firmware::prepare_startup(allowStartupPatch, report, is_portable());
            if (prepared && !prepared->device_path().empty())
                ready = service_->start_a760_experiment(std::move(*prepared), report);
        } catch (const std::exception& error) {
            report += std::string("ABORT: ") + error.what() + "\n";
        } catch (...) {
            report += "ABORT: initialization error\n";
        }
        co_await ui;
        a760Active_ = ready;
        report += ready ? UiText("A760 ready. Scan, select the headset, then press Connect.",
                                 "A760 준비 완료. 장치를 검색하고 헤드셋을 선택한 뒤 연결하세요.")
                        : UiText("A760 startup stopped. See the diagnostic log for the cause.",
                                 "A760 초기화를 중단했습니다. 진단 로그에서 원인을 확인하세요.");
        ShowA760Result(std::move(report));
        SetA760Busy(false);
        RefreshDeviceList();
        RefreshConnectionActions();
        if (ready) {
            autoAdapterReady_ = true;
            autoConnect_.reset_attempts(GetTickCount64());
            if (atStartup) {
                if (settings_.auto_connect_mode != 2 && !service_->bluetooth_busy())
                    UpdateStatusCard(A2dpService::State::Idle, "status.waiting_saved_device");
                TryAutoConnect();
            }
        }
    }

    void MainWindow::OnA760SaveLogClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (a760Busy_ || a760Log_.empty()) return;
        try {
            const auto path = ChooseA760Path(true);
            if (path.empty()) return;
            std::ofstream output(path, std::ios::binary);
            output << a760Log_;
            output.close();
            if (!output) throw std::runtime_error("log write failed");
            AppendLog(LogTag::Ok, UiText("A760 log saved.", "A760 로그를 저장했습니다."));
        } catch (...) {
            AppendLog(LogTag::Error, UiText("Could not save the A760 log.", "A760 로그를 저장하지 못했습니다."));
        }
    }

    void MainWindow::OnRefreshDriverClick(IInspectable const&, RoutedEventArgs const&)
    {
        RefreshDriverMode();
    }

    void MainWindow::RefreshDriverMode()
    {
        const auto adapter = FindRtl8761Adapter();
        const auto st = adapter ? adapter->status : DongleDriverStatus{};

        std::wstring state;
        std::string detail;
        switch (st.mode) {
        case DongleDriverMode::WinUsbStream:
            state = UiText(L"WinUSB (Streaming mode)", L"WinUSB (스트리밍 모드)");
            detail = std::string(UiText("Service: ", "서비스: ")) + st.service + UiText(" | Device: ", " | 장치: ") + st.device_name;
            break;
        case DongleDriverMode::BthUsb:
            state = L"BTHUSB (Windows Bluetooth)";
            detail = std::string(UiText("Service: ", "서비스: ")) + st.service + UiText(" | Device: ", " | 장치: ") + st.device_name;
            break;
        case DongleDriverMode::Other:
            state = UiText(L"Other driver", L"기타 드라이버");
            detail = std::string(UiText("Service: ", "서비스: ")) + st.service + UiText(" | Device: ", " | 장치: ") + st.device_name;
            break;
        case DongleDriverMode::NotPresent:
        default:
            state = UiText(L"No single supported dongle detected", L"지원 동글 한 대를 감지하지 못했습니다");
            detail = UiText("Connect one RTL8761BU (2357:0604 or 0BDA:8771). Check other hardware IDs in Device Manager.", "RTL8761BU(2357:0604 또는 0BDA:8771) 한 대를 연결하세요. 기타 하드웨어 ID는 장치 관리자에서 확인하세요.");
            break;
        }

        const auto a760 = detect_dongle_driver(A760_VID, A760_PID);
        if (a760.mode != DongleDriverMode::NotPresent) {
            detail += UiText("\nA760 detected. Use A760 HCI diagnostics.",
                             "\nA760을 감지했습니다. A760 HCI 진단을 사용하세요.");
        }
        DriverStateText().Text(state);
        DriverDetailText().Text(AToW(detail));
        AppendLog(LogTag::Data, "[DriverMode] " + detail);
    }

    void MainWindow::AppendLog(const std::string& text)
    {
        AppendLog(LogTag::Info, text);
    }

    void MainWindow::AppendLog(LogTag tag, const std::string& text)
    {
        if (a760Active_ && text.rfind("[A760] ", 0) != 0 && a760Log_.size() < 1024 * 1024)
            a760Log_ += text + "\n";
        diagnostic_log_ += text + "\n";
        Microsoft::UI::Xaml::Media::SolidColorBrush brush{ nullptr };
        switch (tag) {
        case LogTag::Ok:    brush = TagBrush(L"TagOkBrush");    break;
        case LogTag::Warn:  brush = TagBrush(L"TagWarnBrush");  break;
        case LogTag::Error: brush = TagBrush(L"TagErrorBrush"); break;
        case LogTag::Data:  brush = TagBrush(L"TagDataBrush");  break;
        default:            break;
        }
        AppendLogLine(std::wstring(AToW(text).c_str()), brush);
    }

    void MainWindow::AppendLogLine(const std::wstring& text,
                                   const Microsoft::UI::Xaml::Media::SolidColorBrush& brush)
    {
        using namespace Microsoft::UI::Xaml::Controls;

        /* One TextBlock per log line. Whole-line severity tint mirrors the CLI tag
         * language; the mono log style comes from App.xaml (MonoLogTextStyle). */
        TextBlock line;
        line.Text(hstring(text));
        if (brush) line.Foreground(brush);
        try {
            auto resources = Application::Current().Resources();
            auto styleValue = resources.TryLookup(winrt::box_value(L"MonoLogTextStyle"));
            if (styleValue) line.Style(styleValue.as<Microsoft::UI::Xaml::Style>());
        } catch (...) {}

        auto children = LogLines().Children();
        children.Append(line);
        while (children.Size() > kMaxLogLines) children.RemoveAt(0);

        /* Mirror the newest line into the collapsed-log summary. */
        if (auto summary = LogSummaryText()) summary.Text(hstring(text));

        /* Scroll after layout settles so the newest line is visible. */
        dispatcher_.TryEnqueue([this] {
            auto scrollable = LogScroller().ScrollableHeight();
            LogScroller().ScrollToVerticalOffset(scrollable);
        });
    }
}
