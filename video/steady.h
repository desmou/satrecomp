// SPDX-License-Identifier: GPL-3.0-only
// Where to show a thing that moves at a steady speed, when its places come in whole dots.
//
// A game keeps a place in fractions of a dot and draws at the whole dot, so a thing that goes a dot and a half
// a frame is drawn going one dot, then two. Shown in more pictures a second than the game makes (in-between
// pictures: renderer.h, SetBetween) those steps are halved and still uneven. But from its last places the speed
// can be told, where there is a steady one: any two of them say the speed is within a dot of how far apart
// they are, over the frames between them. Where the last few all agree, there is a speed, and the simplest
// fraction they allow is taken for it (a game's speeds are simple fractions: 3/2, 3/4, 3/8). The thing is then
// shown on the line of that speed that comes up to its whole-dot places from behind and passes none: less than
// a dot short of where the game has it, and going in even steps.
//
// Where the places allow no steady speed (it has just changed, or changes all the time as in a jump, or the
// thing is still) the thing is shown where the game has it.
#pragma once

#include <cstddef>
#include <cstdint>

namespace satrecomp::video {

struct SteadySample {
    int32_t place; // in whole dots
    int32_t age;   // how many frames ago (the samples newest first, the first of age 0)
};
constexpr size_t kSteadyMost = 17; // samples gone by: a speed of so many sixteenths of a dot shows in them

// How far from its newest place to show the thing: more than -1 and less than 1, and 0 where no steady speed
// is to be seen.
inline float SteadyOffset(const SteadySample *samples, size_t count) {
    struct Fraction {
        int64_t n, d; // (d > 0)
    };
    const auto less = [](const Fraction &a, const Fraction &b) { return a.n * b.d < b.n * a.d; };
    if (count < 3 || samples[0].age != 0) {
        return 0;
    }
    // The speeds every pair of the samples allows, going back while there is one they all allow
    Fraction lo{-1000000, 1}, hi{1000000, 1};
    size_t used = 1, changes = 0;
    for (size_t k = 1; k < count && k < kSteadyMost; k++) {
        Fraction newLo = lo, newHi = hi;
        for (size_t i = 0; i < k; i++) {
            const int64_t apart = samples[i].place - samples[k].place, frames = samples[k].age - samples[i].age;
            if (frames <= 0) {
                return 0;
            }
            if (less(newLo, {apart - 1, frames})) {
                newLo = {apart - 1, frames};
            }
            if (less({apart + 1, frames}, newHi)) {
                newHi = {apart + 1, frames};
            }
        }
        if (!less(newLo, newHi)) {
            break;
        }
        lo = newLo;
        hi = newHi;
        used = k + 1;
        changes += samples[k].place != samples[k - 1].place;
    }
    // (one step among them says nothing of a speed; and a thing that may be still is)
    if (used < 3 || changes < 2 || (lo.n < 0 && hi.n > 0)) {
        return 0;
    }
    // The simplest fraction between the two bounds (the smallest denominator: down the Stern-Brocot tree), for
    // a thing going back the bounds turned round
    const bool back = hi.n <= 0;
    const Fraction least = back ? Fraction{-hi.n, hi.d} : lo, most = back ? Fraction{-lo.n, lo.d} : hi;
    Fraction left{0, 1}, right{1, 0}, speed{1, 1};
    for (int turn = 0; turn < 4096; turn++) {
        speed = {left.n + right.n, left.d + right.d};
        if (!less(least, speed)) {
            left = speed;
        } else if (!less(speed, most)) {
            right = speed;
        } else {
            break;
        }
    }
    // The line of that speed that reaches the places from behind: over the samples, the least there is of
    // (place then, and the way gone since at that speed) beyond the newest place
    int64_t offset = 0; // (in dots times speed.d; the newest sample gives 0)
    for (size_t k = 1; k < used; k++) {
        const int64_t apart = samples[k].place - samples[0].place, frames = samples[k].age;
        const int64_t here = back ? apart * speed.d - speed.n * frames : apart * speed.d + speed.n * frames;
        offset = back ? (here > offset ? here : offset) : (here < offset ? here : offset);
    }
    return static_cast<float>(static_cast<double>(offset) / static_cast<double>(speed.d));
}

} // namespace satrecomp::video
