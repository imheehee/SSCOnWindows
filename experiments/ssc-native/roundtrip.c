/* SPDX-License-Identifier: MIT */
#include "ssc_decoder.h"
#include "ssc_encoder.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

#define FRAME SSC_ENC_FRAME_SAMPLES
#define CHANNELS 2
#define FRAMES 128
#define BITRATE 192000
#define PI 3.14159265358979323846

static int roundtrip(int rate) {
    ssc_encoder *encoder = ssc_encoder_create(rate);
    ssc_decoder *decoder = ssc_decoder_create(rate);
    if (!encoder || !decoder) {
        ssc_encoder_destroy(encoder);
        ssc_decoder_destroy(decoder);
        return 0;
    }

    const double tones[] = {1000.0, 650.0};
    const double levels[] = {0.25, 0.001};
    double energy[CHANNELS] = {0};
    double projection[CHANNELS][CHANNELS][2] = {0};
    int samples = 0;
    int ok = 1;
    double encode_ms = 0;
    double peak_ms = 0;
    for (int frame = 0; frame < FRAMES; ++frame) {
        float pcm[FRAME * CHANNELS];
        float decoded[FRAME * CHANNELS];
        uint8_t packet[496];
        const int media_header = 12;
        for (int i = 0; i < FRAME; ++i) {
            for (int ch = 0; ch < CHANNELS; ++ch) {
                const double phase = 2 * PI * tones[ch] * (frame * FRAME + i) / rate;
                pcm[i * CHANNELS + ch] = (float)(levels[ch] * sin(phase));
            }
        }
        const clock_t start = clock();
        const int bytes = ssc_encode_float(encoder, pcm, BITRATE, 0,
                                           packet + media_header, sizeof(packet) - media_header);
        const double ms = (clock() - start) * 1000.0 / CLOCKS_PER_SEC;
        encode_ms += ms;
        if (ms > peak_ms) peak_ms = ms;
        ssc_frame_info header;
        if (bytes != 484 || ssc_parse_frame_info(packet + media_header, bytes, &header) != 0 ||
            header.bitrate != BITRATE || header.seq != (frame & 15) ||
            ssc_decode_float(decoder, packet + media_header, bytes, decoded) != FRAME) {
            ok = 0;
            break;
        }
        samples += FRAME;
        if (frame < 2) continue;
        for (int i = 0; i < FRAME; ++i) {
            for (int ch = 0; ch < CHANNELS; ++ch) {
                const double value = decoded[i * CHANNELS + ch];
                energy[ch] += value * value;
                for (int tone = 0; tone < CHANNELS; ++tone) {
                    const double phase = 2 * PI * tones[tone] * (frame * FRAME + i) / rate;
                    projection[ch][tone][0] += value * cos(phase);
                    projection[ch][tone][1] += value * sin(phase);
                }
            }
        }
    }
    for (int ch = 0; ch < CHANNELS; ++ch) {
        const double n = (FRAMES - 2) * FRAME;
        const double *wanted = projection[ch][ch];
        const double *other = projection[ch][1 - ch];
        const double amplitude = 2 * hypot(wanted[0], wanted[1]) / n;
        const double crosstalk = 2 * hypot(other[0], other[1]) / n;
        double residual_power = energy[ch] / n - amplitude * amplitude / 2;
        if (residual_power < 0) residual_power = 0;
        printf("%d Hz channel %d %.0f Hz amplitude %.6f crosstalk %.6f residual RMS %.6f\n",
               rate, ch, tones[ch], amplitude, crosstalk, sqrt(residual_power));
        if (amplitude < levels[ch] / 2 || amplitude > levels[ch] * 2 ||
            crosstalk > amplitude / 4 || sqrt(residual_power) > amplitude / 2) ok = 0;
    }
    printf("%d Hz: %d decoded samples (%.6f s), 484+12 bytes, encode mean %.3f ms peak %.3f ms\n",
           rate, samples, (double)samples / rate, encode_ms / FRAMES, peak_ms);
    ssc_encoder_destroy(encoder);
    ssc_decoder_destroy(decoder);
    return ok && samples == FRAMES * FRAME;
}

int main(void) {
    const int first = roundtrip(44100);
    const int second = roundtrip(48000);
    return first && second ? 0 : 1;
}
