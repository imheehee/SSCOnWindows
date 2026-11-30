// SPDX-License-Identifier: MIT
#pragma once
#include <array>

namespace pcm_eq {
struct Preset {
    const wchar_t *english;
    const wchar_t *korean;
    // Existing persisted format: enabled, requested preamp, 10 band gains.
    std::array<int, 12> values;
};
inline constexpr Preset presets[] = {
    {L"Flat", L"일반", {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {L"Bass boost", L"저음 강조", {1, -4, 2, 4, 4, 2, 0, 0, 0, 0, 0, 0}},
    {L"Sub-bass", L"초저음 강조", {1, -6, 6, 5, 2, 0, 0, 0, 0, 0, 0, 0}},
    {L"Soft", L"부드러운", {1, -2, 1, 2, 1, 0, 0, 0, -1, -2, -3, -3}},
    {L"Full", L"풍성한", {1, -3, 1, 3, 3, 2, 1, 0, 0, 1, 1, 0}},
    {L"Clear", L"선명한", {1, -3, -1, -1, -2, -2, 0, 1, 3, 3, 2, 1}},
    {L"Treble boost", L"고음 강조", {1, -5, 0, 0, 0, 0, 0, 0, 1, 3, 5, 4}},
    {L"Vocals", L"보컬 강조", {1, -4, -2, -2, -1, 0, 1, 3, 4, 2, 0, -1}},
    {L"Rock / Band", L"록 / 밴드", {1, -4, 2, 4, 3, 0, -1, 0, 2, 3, 2, 1}},
    {L"K-POP", L"K-POP", {1, -4, 3, 4, 2, -1, 0, 1, 3, 2, 2, 1}},
    {L"Pop", L"팝", {1, -3, 1, 2, 1, 0, 1, 2, 3, 2, 1, 0}},
    {L"Classical", L"클래식", {1, -3, 2, 2, 1, 0, -1, 0, 1, 1, 2, 2}},
    {L"Jazz", L"재즈", {1, -3, 2, 3, 2, 1, 0, 1, 2, 0, 1, 2}},
};
inline constexpr int preset_count = sizeof(presets) / sizeof(presets[0]);
} // namespace pcm_eq
