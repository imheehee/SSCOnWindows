/*
 * WASAPI Loopback Audio Capture - Implementation
 *
 * Uses WASAPI in shared loopback mode to capture system audio output.
 * The captured PCM data is delivered via callback from a dedicated thread.
 *
 * SPDX-License-Identifier: MIT
 */

#include "wasapi_capture.h"
#include "audio_timing.h"
#include <cstdio>
#include <cstring>
#include <avrt.h>
#include <timeapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <endpointvolume.h>

/* WASAPI CLSID/IID - defined here to avoid linking issues */
static const CLSID CLSID_MMDeviceEnumerator_ = __uuidof(MMDeviceEnumerator);
static const IID IID_IMMDeviceEnumerator_ = __uuidof(IMMDeviceEnumerator);
static const IID IID_IAudioClient_ = __uuidof(IAudioClient);
static const IID IID_IAudioCaptureClient_ = __uuidof(IAudioCaptureClient);
static const IID IID_IAudioEndpointVolume_ = __uuidof(IAudioEndpointVolume);

WasapiCapture::WasapiCapture() {
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    buffer_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); /* auto-reset */
}

WasapiCapture::~WasapiCapture() {
    stop();

    if (capture_client_) {
        capture_client_->Release();
        capture_client_ = nullptr;
    }
    if (audio_client_) {
        audio_client_->Release();
        audio_client_ = nullptr;
    }
    if (device_) {
        device_->Release();
        device_ = nullptr;
    }
    if (enumerator_) {
        enumerator_->Release();
        enumerator_ = nullptr;
    }
    if (buffer_event_) {
        CloseHandle(buffer_event_);
        buffer_event_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
}

bool WasapiCapture::mute_output(bool mute) {
    if (!enumerator_) return false;

    /* Get the current default render endpoint (speakers / headphone jack).
     * Note: loopback capture grabs data pre-volume-mix, so muting the
     * speaker output via IAudioEndpointVolume does NOT silence the loopback
     * stream — the headphones keep playing. */
    IMMDevice *render_dev = nullptr;
    HRESULT hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &render_dev);
    if (FAILED(hr) || !render_dev) {
        fprintf(stderr, "WasapiCapture: mute_output: no default render endpoint (hr=0x%08lx)\n", hr);
        return false;
    }

    IAudioEndpointVolume *vol = nullptr;
    hr = render_dev->Activate(IID_IAudioEndpointVolume_, CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(&vol));
    if (FAILED(hr) || !vol) {
        fprintf(stderr, "WasapiCapture: mute_output: IAudioEndpointVolume activate failed (hr=0x%08lx)\n", hr);
        render_dev->Release();
        return false;
    }

    BOOL bMute = mute ? TRUE : FALSE;
    hr = vol->SetMute(bMute, nullptr);
    if (SUCCEEDED(hr))
        fprintf(stderr, "WasapiCapture: output %s\n", mute ? "MUTED" : "UNMUTED");
    else
        fprintf(stderr, "WasapiCapture: SetMute failed (hr=0x%08lx)\n", hr);

    vol->Release();
    render_dev->Release();
    return SUCCEEDED(hr);
}

bool WasapiCapture::init(uint32_t preferred_sample_rate, const wchar_t *device_id, bool exact_sample_rate) {
    HRESULT hr;

    /* Initialize COM on this thread if not already done */
    hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE && hr != S_FALSE) {
        fprintf(stderr, "WasapiCapture: CoInitializeEx failed: 0x%08lx\n", hr);
        return false;
    }

    /* Create device enumerator */
    hr = CoCreateInstance(
        CLSID_MMDeviceEnumerator_, nullptr, CLSCTX_ALL,
        IID_IMMDeviceEnumerator_, reinterpret_cast<void **>(&enumerator_));
    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to create device enumerator: 0x%08lx\n", hr);
        return false;
    }

    /* Get audio output device — either by explicit ID or system default */
    if (device_id) {
        hr = enumerator_->GetDevice(device_id, &device_);
        if (FAILED(hr)) {
            fprintf(stderr, "WasapiCapture: Failed to get device by ID: 0x%08lx\n", hr);
            return false;
        }
    } else {
        hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device_);
        if (FAILED(hr)) {
            fprintf(stderr, "WasapiCapture: No default audio output device: 0x%08lx\n", hr);
            return false;
        }
    }

    /* Print device name */
    IPropertyStore *props = nullptr;
    hr = device_->OpenPropertyStore(STGM_READ, &props);
    if (SUCCEEDED(hr)) {
        PROPVARIANT varName;
        PropVariantInit(&varName);
        hr = props->GetValue(PKEY_Device_FriendlyName, &varName);
        if (SUCCEEDED(hr) && varName.vt == VT_LPWSTR) {
            fprintf(stderr, "WasapiCapture: Using device: %ls\n", varName.pwszVal);
        }
        PropVariantClear(&varName);
        props->Release();
    }

    /* Activate IAudioClient */
    hr = device_->Activate(
        IID_IAudioClient_, CLSCTX_ALL, nullptr,
        reinterpret_cast<void **>(&audio_client_));
    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to activate audio client: 0x%08lx\n", hr);
        return false;
    }

    /* Get the mix format (system output format) */
    WAVEFORMATEX *mix_format = nullptr;
    hr = audio_client_->GetMixFormat(&mix_format);
    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to get mix format: 0x%08lx\n", hr);
        return false;
    }

    mix_sample_rate_ = mix_format->nSamplesPerSec;
    channels_ = mix_format->nChannels;

    /* Use container size (wBitsPerSample) for buffer calculations and callback.
     * The audio callback dispatches on 32 (float) vs 16 (int) — using valid bits
     * instead of container bits would cause 24-in-32 formats to be dropped. */
    capture_container_bits_ = mix_format->wBitsPerSample;
    const bool extensible = mix_format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                            mix_format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    // Inspect the subtype, not just the container width. PCM32 and float32
    // have different representations even though both occupy four bytes.
    const GUID pcm_guid{1, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
    const GUID float_guid{3, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
    const auto *extensible_format = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(mix_format);
    integer_pcm_ = mix_format->wFormatTag == WAVE_FORMAT_PCM ||
                   (extensible && extensible_format->SubFormat == pcm_guid);
    const bool ieee_float = mix_format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                            (extensible && extensible_format->SubFormat == float_guid);
    if (!(ieee_float && capture_container_bits_ == 32) &&
        !(integer_pcm_ && (capture_container_bits_ == 16 || capture_container_bits_ == 24 || capture_container_bits_ == 32))) {
        CoTaskMemFree(mix_format);
        fprintf(stderr, "WasapiCapture: Unsupported PCM subtype or container\n");
        return false;
    }
    bits_per_sample_ = capture_container_bits_ == 24 ? 32 : capture_container_bits_;
    if (extensible) {
        WAVEFORMATEXTENSIBLE *ext = reinterpret_cast<WAVEFORMATEXTENSIBLE *>(mix_format);
        uint32_t valid_bits = ext->Samples.wValidBitsPerSample;
        if (valid_bits != 0 && valid_bits != bits_per_sample_) {
            fprintf(stderr, "WasapiCapture: Note: valid bits (%u) != container bits (%u)\n",
                    valid_bits, bits_per_sample_);
        }
    }

    WAVEFORMATEX *init_format = mix_format;
    DWORD stream_flags = AUDCLNT_STREAMFLAGS_LOOPBACK;
    WAVEFORMATEXTENSIBLE custom_format{};
    if (preferred_sample_rate > 0 && preferred_sample_rate != mix_format->nSamplesPerSec &&
        mix_format->cbSize <= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        // Preserve the extensible PCM/float subtype and channel mask.
        memcpy(&custom_format, mix_format, sizeof(WAVEFORMATEX) + mix_format->cbSize);
        auto &format = custom_format.Format;
        format.nSamplesPerSec = preferred_sample_rate;
        format.nAvgBytesPerSec = preferred_sample_rate * format.nBlockAlign;
        if (exact_sample_rate) {
            init_format = &format;
            stream_flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        } else {
            WAVEFORMATEX *closest = nullptr;
            hr = audio_client_->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, &format, &closest);
            if (hr == S_OK) init_format = &format;
            if (closest) CoTaskMemFree(closest);
        }
    }
    if (exact_sample_rate && init_format->nSamplesPerSec != preferred_sample_rate) {
        fprintf(stderr, "WasapiCapture: Cannot prepare required %u Hz capture format\n", preferred_sample_rate);
        CoTaskMemFree(mix_format);
        return false;
    }

    sample_rate_ = init_format->nSamplesPerSec;
    fprintf(stderr, "WasapiCapture: mix=%u Hz capture=%u Hz ratio=%.8f type=%s\n", mix_sample_rate_,
            sample_rate_, double(sample_rate_) / mix_sample_rate_, integer_pcm_ ? "PCM" : "float");

    fprintf(stderr, "WasapiCapture: Format: %u Hz, %u ch, %u bit (container: %u bit) tag=0x%04x\n",
            sample_rate_, channels_, bits_per_sample_, init_format->wBitsPerSample,
            mix_format->wFormatTag);
    if (mix_format->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE *ext = reinterpret_cast<WAVEFORMATEXTENSIBLE *>(mix_format);
        fprintf(stderr, "WasapiCapture: Extensible subtype=%08x-... valid_bits=%u\n",
                ext->SubFormat.Data1, ext->Samples.wValidBitsPerSample);
    }

    // Windows 11 supports shared loopback event notification. Poll only for
    // endpoints that reject event-driven initialization.
    event_mode_ = false;
    hr = audio_client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                   stream_flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, init_format, nullptr);
    if (SUCCEEDED(hr)) {
        hr = audio_client_->SetEventHandle(buffer_event_);
        event_mode_ = SUCCEEDED(hr);
    } else {
        hr = audio_client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                       stream_flags, 400000, 0, init_format, nullptr);
    }
    fprintf(stderr, "WasapiCapture: %s capture, init=0x%08lx\n",
            event_mode_ ? "event-driven" : "polling", hr);

    CoTaskMemFree(mix_format);

    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to initialize audio client: 0x%08lx\n", hr);
        return false;
    }

    /* Get capture client */
    hr = audio_client_->GetService(
        IID_IAudioCaptureClient_,
        reinterpret_cast<void **>(&capture_client_));
    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to get capture client: 0x%08lx\n", hr);
        return false;
    }

    fprintf(stderr, "WasapiCapture: Initialized successfully\n");
    return true;
}

bool WasapiCapture::start(AudioCallback callback) {
    if (running_.load()) {
        fprintf(stderr, "WasapiCapture: Already running\n");
        return false;
    }
    if (!audio_client_ || !capture_client_) {
        fprintf(stderr, "WasapiCapture: Not initialized\n");
        return false;
    }

    callback_ = callback;
    ResetEvent(stop_event_);
    running_.store(true);

    /* Start the audio client */
    HRESULT hr = audio_client_->Start();
    if (FAILED(hr)) {
        fprintf(stderr, "WasapiCapture: Failed to start capture: 0x%08lx\n", hr);
        running_.store(false);
        return false;
    }

    /* Create capture thread */
    thread_handle_ = CreateThread(
        nullptr, 0, capture_thread_proc, this, 0, nullptr);
    if (!thread_handle_) {
        fprintf(stderr, "WasapiCapture: Failed to create capture thread\n");
        audio_client_->Stop();
        running_.store(false);
        return false;
    }

    fprintf(stderr, "WasapiCapture: Capture started\n");
    return true;
}

void WasapiCapture::stop() {
    if (!running_.load()) return;

    running_.store(false);
    SetEvent(stop_event_);

    if (thread_handle_) {
        WaitForSingleObject(thread_handle_, 5000);
        CloseHandle(thread_handle_);
        thread_handle_ = nullptr;
    }

    if (audio_client_) {
        audio_client_->Stop();
    }

    fprintf(stderr, "WasapiCapture: Capture stopped\n");
}

DWORD WINAPI WasapiCapture::capture_thread_proc(LPVOID param) {
    /* Initialize COM for this thread */
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    auto *self = static_cast<WasapiCapture *>(param);
    self->capture_loop();

    CoUninitialize();
    return 0;
}

void WasapiCapture::capture_loop() {
    /* Set this thread to multimedia priority for low-latency audio */
    DWORD task_index = 0;
    HANDLE avrt_handle = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);
    if (!avrt_handle) {
        fprintf(stderr, "WasapiCapture: MMCSS registration failed, using timeBeginPeriod\n");
    }
    /* Ensure 1ms timer resolution as safety net */
    timeBeginPeriod(1);

    /* Wait on buffer_event (event-driven) + stop_event, or poll as fallback */
    HANDLE wait_handles[2] = {stop_event_, buffer_event_};
    int handle_count = event_mode_ ? 2 : 1;

    while (running_.load()) {
        DWORD wait_result;
        if (handle_count == 2) {
            /* Event-driven: WASAPI signals buffer_event_ when data is ready */
            wait_result = WaitForMultipleObjects(2, wait_handles, FALSE, 100);
        } else {
            /* Polling fallback */
            wait_result = WaitForSingleObject(stop_event_, 5);
        }
        if (wait_result == WAIT_OBJECT_0) {
            break; /* stop_event_ signaled */
        }

        /* Get available captured data */
        UINT32 packet_length = 0;
        HRESULT hr = capture_client_->GetNextPacketSize(&packet_length);
        if (FAILED(hr)) {
            fprintf(stderr, "WasapiCapture: GetNextPacketSize failed: 0x%08lx\n", hr);
            break;
        }

        while (packet_length > 0) {
            BYTE *data = nullptr;
            UINT32 num_frames = 0;
            DWORD flags = 0;
            UINT64 device_position = 0;
            UINT64 qpc_position = 0;

            hr = capture_client_->GetBuffer(
                &data, &num_frames, &flags,
                &device_position, &qpc_position);
            if (FAILED(hr)) {
                fprintf(stderr, "WasapiCapture: GetBuffer failed: 0x%08lx\n", hr);
                break;
            }

            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
                static uint32_t disc_count = 0;
                static DWORD disc_tick = 0;
                disc_count++;
                DWORD now = GetTickCount();
                if (now - disc_tick >= 2000 || disc_count == 1) {
                    fprintf(stderr, "WasapiCapture: Data discontinuity (count=%u)\n", disc_count);
                    disc_tick = now;
                }
            }

            static uint64_t last_device_pos = 0;
            static uint64_t last_qpc_pos = 0;
            static DWORD last_clock_tick = 0;
            static uint64_t dbg_silent_frames = 0;
            static uint64_t dbg_total_frames = 0;
            dbg_total_frames += num_frames;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                dbg_silent_frames += num_frames;
            }
            DWORD now = GetTickCount();
            if (now - last_clock_tick >= 2000) {
                double dev_hz = 0.0;
                double dur_ms = (double)(now - last_clock_tick);
                if (last_clock_tick != 0 && dur_ms > 0 && (uint64_t)device_position >= last_device_pos) {
                    dev_hz = (double)(device_position - last_device_pos) * 1000.0 / dur_ms;
                }
                double silent_pct = dbg_total_frames
                                        ? (100.0 * (double)dbg_silent_frames / (double)dbg_total_frames)
                                        : 0.0;
                fprintf(stderr, "WasapiCapture: CLK dev=%llu qpc=%llu dev_hz=%.0f silent=%.1f%% frames=%llu\n",
                        (unsigned long long)device_position, (unsigned long long)qpc_position,
                        dev_hz, silent_pct, (unsigned long long)dbg_total_frames);
                last_device_pos = device_position;
                last_qpc_pos = qpc_position;
                last_clock_tick = now;
                dbg_silent_frames = 0;
                dbg_total_frames = 0;
            }

            if (num_frames > 0 && callback_) {
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    /* Buffer contains silence — use thread-local zero buffer
                     * to avoid heap allocation in the hot path. */
                    uint32_t bytes = num_frames * channels_ *
                                     (bits_per_sample_ / 8);
                    static thread_local std::vector<uint8_t> silence;
                    if (silence.size() < bytes) silence.resize(bytes, 0);
                    callback_(silence.data(), num_frames,
                              channels_, sample_rate_, bits_per_sample_);
                } else if (integer_pcm_ && capture_container_bits_ > 16) {
                    static thread_local std::vector<float> converted;
                    converted.resize(static_cast<size_t>(num_frames) * channels_);
                    const auto bytes = capture_container_bits_ / 8;
                    for (size_t i = 0; i < converted.size(); ++i)
                        converted[i] = audio_timing::pcm_integer_to_float(data + i * bytes, bytes);
                    callback_(reinterpret_cast<const uint8_t *>(converted.data()), num_frames,
                              channels_, sample_rate_, bits_per_sample_);
                } else {
                    callback_(data, num_frames,
                              channels_, sample_rate_, bits_per_sample_);
                }
            }

            capture_client_->ReleaseBuffer(num_frames);

            hr = capture_client_->GetNextPacketSize(&packet_length);
            if (FAILED(hr)) break;
        }
    }

    timeEndPeriod(1);
    if (avrt_handle) {
        AvRevertMmThreadCharacteristics(avrt_handle);
    }
}
