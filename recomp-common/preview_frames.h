// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// A game's picture, live, for the launcher's Big Picture (launcher/src/big_picture.cpp): the launcher starts the game's
// program with Collection::preview_argument ("--preview"), unseen and unheard, from a new board in its attract show with
// no controls and nothing saved, and the program sends its frames down its standard output as it runs them. When the
// launcher has done with it (another game chosen, a game played, Big Picture left) it closes the pipe or ends the
// program; the next frame written fails, and the program ends.
//
// Each frame: "RCPV", its width and its height (32-bit, little-endian), then width x height pixels of 32 bits, as a
// port's picture keeps them: red in the low byte, then green, then blue (the high byte not used).
//
// Writer::Open first, before the program prints anything: what it prints to its standard output goes to its standard
// error from then on, so that only frames go down the pipe.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace recomp::preview {

inline constexpr char kMagic[4] = {'R', 'C', 'P', 'V'};
inline constexpr uint32_t kMaxSide = 4096;  // (a frame larger than this is taken as a broken stream)

class Writer {
public:
    ~Writer() {
        if (out_) {
            fclose(out_);
        }
    }
    // The program's standard output kept for the frames, its printing sent to standard error; false: it could not be
    bool Open() {
        fflush(stdout);
#ifdef _WIN32
        const int frames = _dup(_fileno(stdout));
        if (frames < 0 || _dup2(_fileno(stderr), _fileno(stdout)) != 0) {
            return false;
        }
        _setmode(frames, _O_BINARY);
        out_ = _fdopen(frames, "wb");
#else
        signal(SIGPIPE, SIG_IGN);  // (the launcher gone: the write fails, rather than the program being killed)
        const int frames = dup(fileno(stdout));
        if (frames < 0 || dup2(fileno(stderr), fileno(stdout)) < 0) {
            return false;
        }
        out_ = fdopen(frames, "wb");
#endif
        return out_ != nullptr;
    }
    // One frame; false once the launcher is no longer reading (the program then ends)
    bool Write(const uint32_t *pixels, uint32_t width, uint32_t height) {
        if (!out_) {
            return false;
        }
        uint8_t head[12];
        std::memcpy(head, kMagic, 4);
        for (int i = 0; i < 4; i++) {
            head[4 + i] = static_cast<uint8_t>(width >> (8 * i));
            head[8 + i] = static_cast<uint8_t>(height >> (8 * i));
        }
        const size_t count = static_cast<size_t>(width) * height;
        bool ok = fwrite(head, 1, sizeof head, out_) == sizeof head;
        ok = ok && fwrite(pixels, sizeof(uint32_t), count, out_) == count;
        return ok && fflush(out_) == 0;
    }

private:
    FILE *out_ = nullptr;
};

}  // namespace recomp::preview
