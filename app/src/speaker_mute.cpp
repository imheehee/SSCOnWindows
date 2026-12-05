// SPDX-License-Identifier: MIT
#include "speaker_mute.h"

#include <windows.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <cstdio>

namespace {
using Microsoft::WRL::ComPtr;

class EndpointVolume {
public:
    explicit EndpointVolume(const std::wstring &id) {
        const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        uninitialize_ = SUCCEEDED(com);
        result = com;
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) return;

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(enumerator.GetAddressOf()));
        if (SUCCEEDED(result)) result = enumerator->GetDevice(id.c_str(), device.GetAddressOf());
        if (SUCCEEDED(result))
            result = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr,
                                      reinterpret_cast<void **>(volume.GetAddressOf()));
    }

    ~EndpointVolume() {
        volume.Reset();
        if (uninitialize_) CoUninitialize();
    }

    ComPtr<IAudioEndpointVolume> volume;
    HRESULT result = E_FAIL;

private:
    bool uninitialize_ = false;
};

std::optional<bool> read_mute(const std::wstring &id) {
    EndpointVolume endpoint(id);
    BOOL muted = FALSE;
    const auto hr = endpoint.volume ? endpoint.volume->GetMute(&muted) : endpoint.result;
    if (FAILED(hr)) {
        fprintf(stderr, "Speaker mute: GetMute failed (0x%08lx)\n", static_cast<unsigned long>(hr));
        return std::nullopt;
    }
    return muted != FALSE;
}

bool write_mute(const std::wstring &id, bool mute) {
    EndpointVolume endpoint(id);
    const auto hr = endpoint.volume ? endpoint.volume->SetMute(mute ? TRUE : FALSE, nullptr) : endpoint.result;
    fprintf(stderr, "Speaker mute: SetMute(%d) endpoint=%ls tick=%llu hr=0x%08lx\n",
            mute, id.c_str(), static_cast<unsigned long long>(GetTickCount64()), static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
} // namespace

SpeakerMute::SpeakerMute()
    : SpeakerMute(read_mute, write_mute) {}
