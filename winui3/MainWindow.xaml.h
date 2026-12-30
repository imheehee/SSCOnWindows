#pragma once
#include <functional>

#include "MainWindow.g.h"
#include "app_settings.h"
#include "a760_firmware.h"

#include <deque>
#include <optional>

namespace winrt::A2DPWBWinUI::implementation
{
    /* Severity tags matching the CLI tag language (INFO/OK/WARN/ERROR/DATA,
     * docs/dev/PLAN_DESIGN_CONSISTENCY.md Faz A/C). Drove the log-pane colors. */
    enum class LogTag { Info, Ok, Warn, Error, Data };

    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();
        void ShowAtLaunch(HWND hwnd, bool startInTray, bool resumeSetup);
        static const wchar_t *InstanceWindowProperty() { return L"SSCOnWindows.MainWindow"; }
        static UINT RestoreMessage() { return RegisterWindowMessageW(L"SSCOnWindows.Restore"); }
        void OnBackgroundSettings(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);

        // Event handlers
        void OnScanClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnConnectClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnDirectConnectClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnClearLogClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnDeviceSelectionChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnCodecChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnQualityChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnPageSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        uint32_t SelectedSampleRate() const;
        void OnRateChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnBitDepthChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnSscBitrateModeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnSscExperimentalBitrate(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnBitrateChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnVolumeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnAutoMuteChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnDeviceAutoConnectChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        winrt::fire_and_forget OnAdaptiveReprobeClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnAutoConnectChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnAppearanceChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnThemeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void ApplyBackdrop();
        void OnReconnectLastClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void SetEqualizerCapturePath(std::wstring path) { equalizerCapturePath_ = std::move(path); }
        void OnEqLogsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::fire_and_forget OnEqualizerClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void ApplyDeviceEqualizer(const std::string& address);
        void OnSetupClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSetupGuideClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnEnableStreamingClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnRestoreBtClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnAudioBufferPresetChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnGraphSizeChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::SizeChangedEventArgs const&);
        void OnApplyAudioSettings(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnAudioBufferChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnA760AutoInitChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnCopyDiagnosticLog(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnDiagnosticLevelChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnOpenDiagnosticFolder(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::fire_and_forget OnSaveDiagnosticLog(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSscEngineChanged(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnSscInstallClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSscDiagnoseClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSscTestClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnA760DiagnosticsClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnA760DownloadClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnA760LocalClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnA760InitializeClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnA760SaveLogClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        winrt::fire_and_forget RunA760Diagnostics();
        void OnRefreshDriverClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnToggleLogClick(Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);

    private:
        std::unique_ptr<A2dpService> service_;
        AppSettings settings_;
        Microsoft::UI::Dispatching::DispatcherQueue dispatcher_{ nullptr };

        void UpdateUI(const A2dpService::State& state, const std::string& text);
        void UpdateStatusCard(const A2dpService::State& state, const std::string& key);
        void RefreshDeviceList(const std::string& selectAddress = {});
        void UpdateIncomingPermission();
        void UpdateStatusDevice(const std::string& name, const std::string& mac);
        void AppendLog(const std::string& text);
        void AppendLog(LogTag tag, const std::string& text);
        void AppendLogLine(const std::wstring& text,
                           const Microsoft::UI::Xaml::Media::SolidColorBrush& brush);
        static constexpr size_t kMaxLogLines = 500;
        void RefreshDriverMode();
        void UpdateBitDepthForCodec();
        void ApplyBitrateSnap(int requestedKbps);
        void UpdateBufferState();
        void ResetStatistics();
        uint32_t appliedBufferMs_ = 0;
        bool applyingBufferPreset_ = false;
        bool applyingAudioSettings_ = false;
        bool StartStream(const std::string& mac, const std::string& name,
                         const std::string& logText, bool automatic = false, bool reprobe = false);
        void StopStream();
        void SetStreamingUi(bool streaming);
        void RememberLastDevice(const std::string& mac, const std::string& name);
        winrt::fire_and_forget ShowFirstRun();
        bool firstRunShowing_ = false;
        void ShowSetupGuide();
        Microsoft::UI::Xaml::XamlRoot SettingsDialogRoot();
        void ShowDriverInstructions(bool enable_winusb);

        winrt::fire_and_forget RunSscCheck(bool selfTest);
        winrt::fire_and_forget InstallSscEncoder(bool fromAdb = false);
        void SetSscBusy(bool busy);
        bool sscBusy_{ false };
        winrt::fire_and_forget VerifyA760Firmware(std::filesystem::path directory, bool offerInitialization = false);
        winrt::fire_and_forget InitializeA760(bool atStartup = false);
        std::string diagnostic_log_;
        void SetA760Busy(bool busy);
        void ShowA760Result(std::string result);
        bool a760Busy_{ false };
        bool a760Active_{ false };
        std::optional<A760Firmware> a760Firmware_;
        std::string a760Log_;

        A2dpService::DeviceEntry selectedDevice_{};
        bool hasSelectedDevice_{ false };
        bool uiReady_{ false };
        int selectedCodecIndex_{ 0 };
        int selectedQualityIndex_{ 0 };
        bool updatingQualityLabels_ = false;
        uint32_t activeBitrateKbps_ = 0;
        std::string activeCodecName_;
        uint32_t activeRequestRate_ = 0;
        uint32_t activeEncodedRate_ = 0;
        void MarkAudioSettingsChanged();
        int selectedRateIndex_{ 0 };
        int ldacBitDepthIndex_ = 2;
        int selectedBitDepthIndex_{ 0 };
        int selectedBitrateKbps_{ 0 };
        bool isStreaming_{ false };

        void UpdateStats(const A2dpService::StreamStats& stats, bool restoring = false);
        void RefreshTray();
        bool HideToTray();
        void RestoreFromTray();
        void ShowTrayMenu();
        void ApplyPlaybackVolume(uint32_t percent);
        std::vector<auto_connect::Device> AutoConnectDevices() const;
        winrt::fire_and_forget PrepareBluetoothStandby();
        void TryAutoConnect();
        void RefreshDeviceAutoConnect();
        void RefreshConnectionActions();
        void RestorePlaybackVolume(const std::string& address);
        void PrepareDevicePlayback(const std::string& address);
        void UpdateDeviceCompatibility();
        static LRESULT CALLBACK TrayWindowProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
        std::wstring equalizerCapturePath_;
        std::function<void()> refreshDeviceControls_;
        Microsoft::UI::Xaml::Window settingsWindow_{nullptr};
        Microsoft::UI::Xaml::Window equalizerWindow_{nullptr};
        HWND trayHwnd_ = nullptr;
        bool trayRegistered_ = false;
        bool trayHidden_ = false;
        bool trayExit_ = false;
        uint32_t muteRestore_ = 100;
        uint32_t playbackVolume_ = 100;
        std::string playbackVolumeAddress_;
        uint64_t appliedProfileUntil_ = 0;
        auto_connect::Policy autoConnect_;
        bool autoAdapterReady_ = false;
        bool updatingAutoConnect_ = false;
        bool adaptiveReprobeActive_ = false;
        bool releasingSession_ = false;
        std::string queuedReconnectAddress_, queuedReconnectName_;
        uint64_t adapterProbeAt_ = 0;
        bool a760ReplugPending_ = false;
        std::string trayFormat_;
        A2dpService::State trayState_ = A2dpService::State::Idle;
        void UpdateFreshness();
        void UpdateDeviceCaps();
        void UpdateQualityLabels();
        void UpdateSparkline();
        winrt::fire_and_forget ApplyPendingSettings();
        winrt::fire_and_forget RestoreAudioSettings(ConnectionProfile profile);
        Microsoft::UI::Dispatching::DispatcherQueueTimer audioSettingsTimer_{nullptr};
        std::string audioSettingsAddress_;
        ConnectionProfile startingProfile_;
        std::string audioApplyFailure_;
        ConnectionProfile workingProfile_;
        void LoadDeviceAudio(const std::string& address, bool useDefaults = false);
        void SaveDeviceAudio();
        bool loadingDeviceAudio_ = false;
        uint64_t audioApplyTick_ = 0;
        bool ldacQualityPending_ = false;
        bool pendingAudioSettings_ = false;
        bool restoringAudioSettings_ = false;
        bool audioSettingsChangedDuringApply_ = false;
        bool activeLdac_ = false;

        /* Plan Faz 2: a stale number must not look live. The core pushes stats
         * ~1 Hz while streaming and nothing when stopped, so this timer ages
         * the freshness label and greys the values out. */
        Microsoft::UI::Dispatching::DispatcherQueueTimer freshness_timer_{ nullptr };
        uint64_t last_stats_tick_ = 0;
        bool stats_are_fresh_{ false };

        std::deque<A2dpService::StreamStats> graphStats_;
    };
}

namespace winrt::A2DPWBWinUI::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
