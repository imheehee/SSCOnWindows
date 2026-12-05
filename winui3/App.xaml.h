#pragma once

#include "App.xaml.g.h"

namespace winrt::A2DPWBWinUI::implementation
{
    struct App : AppT<App>
    {
        App();
        ~App();

        void OnLaunched(Microsoft::UI::Xaml::LaunchActivatedEventArgs const&);

    private:
        HANDLE instanceMutex_ = nullptr;
        winrt::Microsoft::UI::Xaml::Window window{ nullptr };
    };
}