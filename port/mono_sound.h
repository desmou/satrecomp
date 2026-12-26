// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp.
//
// The menu's Mono sound (mono_sound): a stereo sound's two sides made one, the same in both ears, so that with one
// earbud in (or one good ear) nothing sent to a single side is missed. Their average, so nothing clips and a sound in the
// middle stays as loud. Only what is heard: the game, recordings and online play are as they were.
#pragma once

#include <cstddef>
#include <cstdint>

static inline void MixToMono(int16_t *samples, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        samples[2 * i] = samples[2 * i + 1] = static_cast<int16_t>((samples[2 * i] + samples[2 * i + 1]) / 2);
    }
}
static inline void MixToMono(float *samples, size_t frames) {
    for (size_t i = 0; i < frames; i++) {
        samples[2 * i] = samples[2 * i + 1] = (samples[2 * i] + samples[2 * i + 1]) * 0.5f;
    }
}
