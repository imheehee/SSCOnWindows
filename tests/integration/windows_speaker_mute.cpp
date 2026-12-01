// SPDX-License-Identifier: MIT
#include "speaker_mute.h"
#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <memory>

namespace {
class Notification final : public IAudioEndpointVolumeCallback {
public:
    STDMETHODIMP QueryInterface(REFIID id, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown) && id != __uuidof(IAudioEndpointVolumeCallback)) return E_NOINTERFACE;
        *out = static_cast<IAudioEndpointVolumeCallback *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto references = --references_;
        if (!references) delete this;
        return references;
    }
    STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override {
        if (data) {
            if (data->bMuted) ++muted;
            else ++unmuted;
            printf("Endpoint notification: muted=%d tick=%llu\n", data->bMuted,
                   static_cast<unsigned long long>(GetTickCount64()));
        }
        return S_OK;
    }
    std::atomic<unsigned> muted{0}, unmuted{0};

private:
    std::atomic<ULONG> references_{1};
};

int test() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioEndpointVolume> volume;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(enumerator.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
    if (FAILED(hr)) {
        printf("SKIPPED: no usable default render endpoint (0x%08lx)\n", static_cast<unsigned long>(hr));
        return 77;
    }
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr,
                                reinterpret_cast<void **>(volume.GetAddressOf())))) return 1;
    BOOL original = FALSE;
    wchar_t *endpoint = nullptr;
    if (FAILED(volume->GetMute(&original)) || FAILED(device->GetId(&endpoint))) return 1;
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(endpoint, CoTaskMemFree);
    ComPtr<Notification> observer;
    observer.Attach(new Notification);
    if (FAILED(volume->RegisterControlChangeNotify(observer.Get()))) return 1;
    bool ok = true;
    {
        SpeakerMute mute;
        ok = mute.start_loopback(owned.get());
        for (unsigned i = 0; i < 25 && ok; ++i) {
            mute.begin_reconfiguration();
            mute.worker_finished();
            mute.worker_finished();
            BOOL gap = FALSE;
            ok = SUCCEEDED(volume->GetMute(&gap)) && gap && mute.start_loopback(owned.get());
            mute.end_reconfiguration();
        }
        // Allow Windows to deliver notifications from the protected interval.
        Sleep(250);
        ok = ok && observer->unmuted == 0 && (original || observer->muted > 0);
        mute.worker_finished();
    }
    Sleep(250);
    BOOL restored = FALSE;
    ok = ok && SUCCEEDED(volume->GetMute(&restored)) && restored == original;
    ok = ok && (original ? observer->unmuted == 0 : observer->unmuted == 1);
    volume->UnregisterControlChangeNotify(observer.Get());
    printf("Windows endpoint test: preserved=%d original=%d restored=%d\n", ok, original, restored);
    return ok ? 0 : 1;
}
}

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
    const int result = test();
    CoUninitialize();
    return result;
}
