// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
// arcade_screen.h: Switchres's exact-rate modes (Windows), the screen's refresh clock (Windows, macOS, Linux), and the
// frames synced to the screen with a frame delay.
#include "arcade_screen.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define SR_WIN32_STATIC
#include <windows.h>
#include <switchres_wrapper.h> // (downloaded at build time: switchres.cmake)
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#elif defined(__linux__)
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace recomp::sdl {

#ifdef _WIN32

namespace {
    bool switchresUp = false;   // (sr_init done)
    bool switchresMade = false; // (the desktop in a mode it made)
    // (the geometry the next mode has: SwitchresGeometry; and the mode made, to make again: SwitchresAdjust)
    double geometrySize = 1.0;
    int geometryAcross = 0, geometryDown = 0;
    int madeWidth = 0, madeHeight = 0;
    double madeRate = 0;
    void SetGeometryOptions() {
        char value[32];
        snprintf(value, sizeof value, "%.4f", geometrySize);
        sr_set_option("h_size", value);
        snprintf(value, sizeof value, "%d", geometryAcross);
        sr_set_option("h_shift", value);
        snprintf(value, sizeof value, "%d", geometryDown);
        sr_set_option("v_shift", value);
    }

    // (Switchres's own lines, in the game's log)
    void SwitchresSays(const char *format, ...) {
        va_list args;
        va_start(args, format);
        fputs("switchres: ", stderr);
        vfprintf(stderr, format, args);
        va_end(args);
    }
} // namespace

bool SwitchresBuilt() {
    return true;
}

bool SwitchresMake(int screen, const char *monitor, int width, int height, double rate, MadeMode &made, std::string &error,
                   bool interlaced) {
    SwitchresRestore();
    sr_init();
    switchresUp = true;
    sr_set_log_level(2);
    sr_set_log_callback_info(reinterpret_cast<void *>(&SwitchresSays));
    sr_set_log_callback_error(reinterpret_cast<void *>(&SwitchresSays));
    sr_set_log_callback_debug(reinterpret_cast<void *>(&SwitchresSays));
    sr_set_disp(-1); // (the settings every screen it adds starts from)
    sr_set_monitor(monitor);
    // (the board's picture is never doubled, nor interlaced unless it is sent so (480i, more lines than 15 kHz has
    // room for at once): a mode of its own lines, or none)
    sr_set_option("interlace", interlaced ? "1" : "0");
    sr_set_option("doublescan", "0");
    // (the mode added to the driver's list when the game starts and taken out at the end, as GroovyMAME can: no modes
    // installed beforehand with VMMaker; CRT Emudriver, or a stock AMD driver for 31 kHz)
    sr_set_option("allow_hardware_refresh", "1");
    SetGeometryOptions();
    // (the screen chosen, by its Windows name (\\.\DISPLAY2, say): the same screen the window goes to, as SDL has it)
    char which[CCHDEVICENAME] = "auto";
    SDL_Rect bounds{};
    if (SDL_GetDisplayBounds(ChosenDisplay(screen), &bounds)) {
        MONITORINFOEXA info{};
        info.cbSize = sizeof info;
        const POINT middle{bounds.x + bounds.w / 2, bounds.y + bounds.h / 2};
        if (GetMonitorInfoA(MonitorFromPoint(middle, MONITOR_DEFAULTTOPRIMARY), &info)) {
            snprintf(which, sizeof which, "%s", info.szDevice);
        }
    }
    fprintf(stderr, "full screen: switchres on %s\n", which);
    if (sr_init_disp(which, nullptr) < 0) {
        error = "Switchres could not open the screen";
        SwitchresRestore();
        return false;
    }
    sr_mode mode{};
    if (!sr_switch_to_mode(width, height, rate, 0, &mode)) {
        error = "Switchres could not make or switch to the mode";
        SwitchresRestore();
        return false;
    }
    switchresMade = true;
    madeWidth = width;
    madeHeight = height;
    madeRate = rate;
    made.width = mode.width;
    made.height = mode.height;
    made.vfreq = mode.vfreq;
    made.hfreq = mode.hfreq;
    made.exact = !mode.is_refresh_off && std::fabs(mode.vfreq - rate) < 0.01;
    return true;
}

void SwitchresGeometry(const CrtGeometry &geometry, int columns, int boardWidth) {
    geometrySize = CrtHSize(geometry);
    geometryAcross = CrtHShift(geometry, columns, boardWidth);
    geometryDown = geometry.down;
}

bool SwitchresAdjust(MadeMode &made, std::string &error) {
    if (!switchresMade) {
        error = "no mode made";
        return false;
    }
    const uint64_t start = SDL_GetTicksNS();
    sr_set_disp(0); // (the screen it opened: the options from now are its own)
    SetGeometryOptions();
    sr_mode mode{};
    if (!sr_switch_to_mode(madeWidth, madeHeight, madeRate, 0, &mode)) {
        error = "Switchres could not make the mode again";
        return false;
    }
    made.width = mode.width;
    made.height = mode.height;
    made.vfreq = mode.vfreq;
    made.hfreq = mode.hfreq;
    made.exact = !mode.is_refresh_off && std::fabs(mode.vfreq - madeRate) < 0.01;
    fprintf(stderr, "full screen: switchres made the mode again (h_size %.2f, h_shift %d, v_shift %d) in %.0f ms\n", geometrySize,
            geometryAcross, geometryDown, (SDL_GetTicksNS() - start) / 1e6);
    return true;
}

bool SwitchresActive() {
    return switchresMade;
}

void SwitchresRestore() {
    if (switchresUp) {
        sr_deinit(); // (the desktop's mode, and the modes it changed, as they were)
    }
    switchresUp = switchresMade = false;
}

#else

bool SwitchresBuilt() {
    return false;
}
bool SwitchresMake(int, const char *, int, int, double, MadeMode &, std::string &error, bool) {
    error = "this build has no Switchres (Windows only)";
    return false;
}
void SwitchresGeometry(const CrtGeometry &, int, int) {}
bool SwitchresAdjust(MadeMode &, std::string &error) {
    error = "this build has no Switchres (Windows only)";
    return false;
}
bool SwitchresActive() {
    return false;
}
void SwitchresRestore() {}

#endif

// The refresh clock (arcade_screen.h): a thread of the system's that is woken at each refresh of the window's screen,
// on every desktop system that can say when one happens. Windows: D3DKMTWaitForVerticalBlankEvent. macOS: a CVDisplayLink
// of the window's display (its refresh's time, on the host clock). Linux: the DRM device's vertical blank
// (DRM_IOCTL_WAIT_VBLANK, which needs no DRM master: a desktop's compositor or gamescope may hold it). Elsewhere (Android,
// the web), never valid. Where the system's compositor takes the picture before the refresh (macOS, always; Linux, in a
// window or under a compositor such as gamescope), each refresh is counted that much earlier (the lead): the time a
// picture has to be handed over by to go up at it. RECOMP_SCREEN_LEAD_MS in the environment sets the lead, to measure it.
namespace {
    // (shared with the thread, which may be waiting on a refresh still when the clock is stopped: it lets go of it)
    struct Refreshes {
        std::atomic<bool> stop{false};
        std::mutex lock;
        uint64_t last = 0; // (SDL_GetTicksNS of the last refresh, less the lead)
        double period = 0;
        int seen = 0;
        double lead = 0; // ns
    };
    // A refresh at `at` (SDL_GetTicksNS), as the system says
    void Record(Refreshes &r, uint64_t at) {
        at = at > static_cast<uint64_t>(r.lead) ? at - static_cast<uint64_t>(r.lead) : at;
        std::lock_guard<std::mutex> hold(r.lock);
        if (r.last && at > r.last) {
            const double between = static_cast<double>(at - r.last);
            // (a refresh not waited for, the thread held up: not a period; the period an average of many)
            if (r.period == 0) {
                r.period = between;
            } else if (between < r.period * 1.5) {
                r.period += (between - r.period) / 64;
            }
        } else if (r.last && at <= r.last) {
            return; // (the same refresh said twice)
        }
        r.last = at;
        r.seen++;
    }
    // The lead before each refresh: the environment's, or `otherwise` (ms)
    double LeadNs(double otherwise) {
        const char *e = SDL_getenv("RECOMP_SCREEN_LEAD_MS");
        const double ms = e && *e ? SDL_atof(e) : otherwise;
        return std::clamp(ms, 0.0, 12.0) * 1e6;
    }
} // namespace

struct RefreshClock::Impl {
    std::shared_ptr<Refreshes> refreshes;
    void *source = nullptr; // (macOS: the display link)
};

RefreshClock::~RefreshClock() {
    Stop();
}

bool RefreshClock::Next(uint64_t when, uint64_t &next, double &period) const {
    if (!m_impl) {
        return false;
    }
    std::lock_guard<std::mutex> hold(m_impl->refreshes->lock);
    const Refreshes &r = *m_impl->refreshes;
    // (some refreshes seen, and the last not long ago: the thread is keeping up)
    if (r.seen < 30 || r.period <= 0 || when > r.last + static_cast<uint64_t>(r.period * 4)) {
        return false;
    }
    period = r.period;
    // (the first refresh after `when`, on the grid through the last one said, which may be still to come: macOS says
    // the refresh its picture goes up at)
    const double after = static_cast<double>(static_cast<int64_t>(when - r.last));
    next = r.last + static_cast<uint64_t>(static_cast<int64_t>((std::floor(after / period) + 1) * period));
    return true;
}

bool RefreshClock::FollowsWindows() {
#if (defined(__APPLE__) && TARGET_OS_OSX) || (defined(__linux__) && !defined(__ANDROID__))
    return true;
#else
    return false;
#endif
}

double RefreshClock::Lead() const {
    return m_impl ? m_impl->refreshes->lead : 0;
}

#if defined(_WIN32)

namespace {
    using D3dkmtHandle = UINT;
    struct OpenAdapterFromHdc {
        HDC hdc;
        D3dkmtHandle adapter;
        LUID luid;
        UINT source;
    };
    struct WaitForVerticalBlank {
        D3dkmtHandle adapter;
        D3dkmtHandle device;
        UINT source;
    };
    struct CloseAdapter {
        D3dkmtHandle adapter;
    };
    using OpenFn = LONG(APIENTRY *)(OpenAdapterFromHdc *);
    using WaitFn = LONG(APIENTRY *)(const WaitForVerticalBlank *);
    using CloseFn = LONG(APIENTRY *)(const CloseAdapter *);
} // namespace

void RefreshClock::Start(SDL_Window *window) {
    Stop();
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    if (!gdi) {
        gdi = LoadLibraryA("gdi32.dll");
    }
    const auto open = gdi ? reinterpret_cast<OpenFn>(reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc"))) : nullptr;
    const auto wait = gdi ? reinterpret_cast<WaitFn>(reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTWaitForVerticalBlankEvent"))) : nullptr;
    const auto close = gdi ? reinterpret_cast<CloseFn>(reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTCloseAdapter"))) : nullptr;
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!open || !wait || !close || !hwnd) {
        return;
    }
    MONITORINFOEXA info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) {
        return;
    }
    HDC dc = CreateDCA(nullptr, info.szDevice, nullptr, nullptr);
    if (!dc) {
        return;
    }
    OpenAdapterFromHdc adapter{};
    adapter.hdc = dc;
    const LONG opened = open(&adapter);
    DeleteDC(dc);
    if (opened != 0) {
        fprintf(stderr, "sync to the screen: the screen's refreshes can't be followed (D3DKMT %ld)\n", opened);
        return;
    }
    m_impl = new Impl;
    m_impl->refreshes = std::make_shared<Refreshes>();
    // (full screen only: in a window, DWM composes the picture at a time of its own before the refresh, not measured yet)
    m_impl->refreshes->lead = LeadNs(0);
    std::thread([refreshes = m_impl->refreshes, adapter, wait, close] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        WaitForVerticalBlank each{adapter.adapter, 0, adapter.source};
        while (!refreshes->stop) {
            if (wait(&each) != 0) {
                break;
            }
            Record(*refreshes, SDL_GetTicksNS());
        }
        CloseAdapter done{adapter.adapter};
        close(&done);
    }).detach();
}

void RefreshClock::Stop() {
    if (m_impl) {
        m_impl->refreshes->stop = true;
        delete m_impl;
        m_impl = nullptr;
    }
}

#elif defined(__APPLE__) && TARGET_OS_OSX

// CoreVideo and CoreGraphics are opened as the program runs (as Windows's gdi32 above), so no port links more for it
namespace {
    using CVDisplayLinkRef = struct __CVDisplayLink *;
    using CGDirectDisplayID = uint32_t;
    struct CVSMPTETime {
        int16_t subframes, subframeDivisor;
        uint32_t counter, type, flags;
        int16_t hours, minutes, seconds, frames;
    };
    struct CVTimeStamp {
        uint32_t version;
        int32_t videoTimeScale;
        int64_t videoTime;
        uint64_t hostTime;
        double rateScalar;
        int64_t videoRefreshPeriod;
        CVSMPTETime smpteTime;
        uint64_t flags;
        uint64_t reserved;
    };
    using CVOutputFn = int32_t (*)(CVDisplayLinkRef, const CVTimeStamp *, const CVTimeStamp *, uint64_t, uint64_t *, void *);
    using CreateFn = int32_t (*)(CGDirectDisplayID, CVDisplayLinkRef *);
    using SetOutputFn = int32_t (*)(CVDisplayLinkRef, CVOutputFn, void *);
    using LinkFn = int32_t (*)(CVDisplayLinkRef);
    using ReleaseFn = void (*)(CVDisplayLinkRef);
    struct CGPointValue {
        double x, y;
    };
    using DisplaysAtFn = int32_t (*)(CGPointValue, uint32_t, CGDirectDisplayID *, uint32_t *);
    using MainDisplayFn = CGDirectDisplayID (*)();

    struct CoreVideo {
        CreateFn create = nullptr;
        SetOutputFn setOutput = nullptr;
        LinkFn start = nullptr, stop = nullptr;
        ReleaseFn release = nullptr;
        DisplaysAtFn displaysAt = nullptr;
        MainDisplayFn mainDisplay = nullptr;
        bool Ok() const { return create && setOutput && start && stop && release && displaysAt && mainDisplay; }
    };
    const CoreVideo &Cv() {
        static const CoreVideo cv = [] {
            CoreVideo c;
            void *video = dlopen("/System/Library/Frameworks/CoreVideo.framework/CoreVideo", RTLD_LAZY | RTLD_LOCAL);
            void *graphics = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY | RTLD_LOCAL);
            if (video) {
                c.create = reinterpret_cast<CreateFn>(dlsym(video, "CVDisplayLinkCreateWithCGDisplay"));
                c.setOutput = reinterpret_cast<SetOutputFn>(dlsym(video, "CVDisplayLinkSetOutputCallback"));
                c.start = reinterpret_cast<LinkFn>(dlsym(video, "CVDisplayLinkStart"));
                c.stop = reinterpret_cast<LinkFn>(dlsym(video, "CVDisplayLinkStop"));
                c.release = reinterpret_cast<ReleaseFn>(dlsym(video, "CVDisplayLinkRelease"));
            }
            if (graphics) {
                c.displaysAt = reinterpret_cast<DisplaysAtFn>(dlsym(graphics, "CGGetDisplaysWithPoint"));
                c.mainDisplay = reinterpret_cast<MainDisplayFn>(dlsym(graphics, "CGMainDisplayID"));
            }
            return c;
        }();
        return cv;
    }
    // (the host clock's ticks in nanoseconds)
    double MachNs() {
        static const double scale = [] {
            mach_timebase_info_data_t base{};
            mach_timebase_info(&base);
            return base.denom ? static_cast<double>(base.numer) / base.denom : 1.0;
        }();
        return scale;
    }
    // (on the display link's thread once a refresh: `output` the refresh its picture goes up at, on the host clock, a
    // refresh or two to come; the refreshes are a grid, so any one of them places it)
    int32_t OnRefresh(CVDisplayLinkRef, const CVTimeStamp *, const CVTimeStamp *output, uint64_t, uint64_t *, void *context) {
        if (!output || !output->hostTime) {
            return 0;
        }
        auto *refreshes = static_cast<std::shared_ptr<Refreshes> *>(context);
        const uint64_t host = mach_absolute_time();
        const uint64_t ticks = SDL_GetTicksNS();
        const double from = (static_cast<double>(output->hostTime) - static_cast<double>(host)) * MachNs(); // (ns, ahead of now)
        const double at = static_cast<double>(ticks) + from;
        if (at > 0) {
            Record(**refreshes, static_cast<uint64_t>(at));
        }
        return 0;
    }
} // namespace

void RefreshClock::Start(SDL_Window *window) {
    Stop();
    const CoreVideo &cv = Cv();
    if (!cv.Ok() || !window) {
        return;
    }
    // (the display under the window's middle; SDL's window place is the desktop's, top left, as CoreGraphics's)
    int x = 0, y = 0, w = 0, h = 0;
    SDL_GetWindowPosition(window, &x, &y);
    SDL_GetWindowSize(window, &w, &h);
    CGDirectDisplayID display = 0;
    uint32_t found = 0;
    if (cv.displaysAt({x + w / 2.0, y + h / 2.0}, 1, &display, &found) != 0 || found == 0) {
        display = cv.mainDisplay();
    }
    CVDisplayLinkRef link = nullptr;
    if (cv.create(display, &link) != 0 || !link) {
        fprintf(stderr, "sync to the screen: the screen's refreshes can't be followed (no display link)\n");
        return;
    }
    m_impl = new Impl;
    m_impl->refreshes = std::make_shared<Refreshes>();
    // (the window server takes the picture about 5 ms before the display link's refresh, measured; full screen too)
    m_impl->refreshes->lead = LeadNs(5);
    m_impl->source = link;
    // (the display link's own hold on the refreshes; never let go, as its thread may still be in a refresh as it stops:
    // a few bytes each time the clock starts, which is when the window's mode or screen changes)
    cv.setOutput(link, OnRefresh, new std::shared_ptr<Refreshes>(m_impl->refreshes));
    if (cv.start(link) != 0) {
        Stop();
    }
}

void RefreshClock::Stop() {
    if (m_impl) {
        m_impl->refreshes->stop = true;
        if (auto *link = static_cast<CVDisplayLinkRef>(m_impl->source)) {
            Cv().stop(link);
            Cv().release(link);
        }
        delete m_impl;
        m_impl = nullptr;
    }
}

#elif defined(__linux__) && !defined(__ANDROID__)

// DRM_IOCTL_WAIT_VBLANK, as the kernel's drm.h has it (no libdrm, no header of its)
namespace {
    struct DrmVblankRequest {
        uint32_t type;
        uint32_t sequence;
        unsigned long signal;
    };
    struct DrmVblankReply {
        uint32_t type;
        uint32_t sequence;
        long tvalSec;
        long tvalUsec;
    };
    union DrmWaitVblank {
        DrmVblankRequest request;
        DrmVblankReply reply;
    };
    constexpr uint32_t kVblankRelative = 0x1, kVblankSecondary = 0x20000000, kHighCrtcShift = 1, kHighCrtcMask = 0x3e;
    constexpr unsigned long kWaitVblank = _IOWR('d', 0x3a, union DrmWaitVblank);

    uint32_t CrtcBits(int crtc) {
        if (crtc == 0) {
            return 0;
        }
        if (crtc == 1) {
            return kVblankSecondary;
        }
        return (static_cast<uint32_t>(crtc) << kHighCrtcShift) & kHighCrtcMask;
    }
    // (waits for `refreshes` refreshes of `crtc` on `fd`; the last one's time on CLOCK_MONOTONIC, in ns; false if it
    // can't be waited for: the CRTC off, or none)
    bool WaitVblank(int fd, int crtc, uint32_t refreshes, uint64_t &at) {
        DrmWaitVblank wait{};
        wait.request.type = kVblankRelative | CrtcBits(crtc);
        wait.request.sequence = refreshes;
        int got;
        do {
            got = ioctl(fd, kWaitVblank, &wait);
        } while (got != 0 && (errno == EINTR || errno == EAGAIN));
        if (got != 0) {
            return false;
        }
        at = static_cast<uint64_t>(wait.reply.tvalSec) * 1000000000ull + static_cast<uint64_t>(wait.reply.tvalUsec) * 1000ull;
        return true;
    }
    uint64_t MonotonicNs() {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        return static_cast<uint64_t>(now.tv_sec) * 1000000000ull + static_cast<uint64_t>(now.tv_nsec);
    }
    // (the window's screen's refresh rate, to tell its CRTC from another screen's)
    double WindowRate(SDL_Window *window) {
#ifdef SDL_DisplayMode // (SDL 2 under src/sdl2's SDL 3 calls: the desktop's mode only)
        const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(window));
#else
        const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
#endif
        return mode ? mode->refresh_rate : 0;
    }
} // namespace

void RefreshClock::Start(SDL_Window *window) {
    Stop();
    if (!window) {
        return;
    }
    const double rate = WindowRate(window);
    m_impl = new Impl;
    m_impl->refreshes = std::make_shared<Refreshes>();
    // (a compositor, or gamescope, takes the picture a little before the refresh: not measured yet)
    m_impl->refreshes->lead = LeadNs(3);
    // (on its own thread: finding the CRTC waits a few refreshes of each)
    std::thread([refreshes = m_impl->refreshes, rate] {
        int fd = -1, crtc = -1;
        double best = 1e9;
        for (int card = 0; card < 4 && !refreshes->stop; card++) {
            const std::string path = "/dev/dri/card" + std::to_string(card);
            const int open = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
            if (open < 0) {
                continue;
            }
            bool kept = false;
            for (int c = 0; c < 8; c++) {
                uint64_t first = 0, second = 0;
                if (!WaitVblank(open, c, 1, first) || !WaitVblank(open, c, 2, second) || second <= first) {
                    continue;
                }
                // (the CRTC whose refreshes come at the window's screen's rate; the first lit one if not known)
                const double hz = 2e9 / static_cast<double>(second - first);
                const double off = rate > 0 ? std::fabs(hz - rate) / rate : 0.5;
                if (off < best) {
                    if (fd >= 0 && fd != open) {
                        ::close(fd);
                    }
                    best = off;
                    fd = open;
                    crtc = c;
                    kept = true;
                }
            }
            if (!kept) {
                ::close(open);
            }
            if (best < 0.01) {
                break;
            }
        }
        if (fd < 0) {
            fprintf(stderr, "sync to the screen: the screen's refreshes can't be followed (no DRM device's vertical blank)\n");
            return;
        }
        if (rate > 0 && best >= 0.01) {
            fprintf(stderr, "sync to the screen: no DRM CRTC at the screen's %.3f Hz; following CRTC %d\n", rate, crtc);
        }
        while (!refreshes->stop) {
            uint64_t at = 0;
            if (!WaitVblank(fd, crtc, 1, at)) {
                break;
            }
            // (the refresh's time on CLOCK_MONOTONIC, as SDL's ticks: how long ago it was)
            const uint64_t mono = MonotonicNs(), ticks = SDL_GetTicksNS();
            const uint64_t ago = mono > at ? mono - at : 0;
            Record(*refreshes, ticks > ago ? ticks - ago : ticks);
        }
        ::close(fd);
    }).detach();
}

void RefreshClock::Stop() {
    if (m_impl) {
        m_impl->refreshes->stop = true;
        delete m_impl;
        m_impl = nullptr;
    }
}

#else

void RefreshClock::Start(SDL_Window *) {}
void RefreshClock::Stop() {
    delete m_impl;
    m_impl = nullptr;
}

#endif


// The CRT's geometry

namespace {
    std::string CrtIniPath() {
        char *folder = SDL_GetPrefPath("recomp", "CRT");
        std::string path = folder ? std::string(folder) + "crt.ini" : std::string();
        SDL_free(folder);
        return path;
    }
} // namespace

CrtGeometry LoadCrtGeometry() {
    CrtGeometry geometry;
    const std::string path = CrtIniPath();
    FILE *file = path.empty() ? nullptr : fopen(path.c_str(), "r");
    if (!file) {
        return geometry;
    }
    char line[128];
    while (fgets(line, sizeof line, file)) {
        int value = 0;
        if (sscanf(line, " width = %d", &value) == 1) {
            geometry.width = value;
        } else if (sscanf(line, " across = %d", &value) == 1) {
            geometry.across = value;
        } else if (sscanf(line, " down = %d", &value) == 1) {
            geometry.down = value;
        }
    }
    fclose(file);
    geometry.width = std::clamp(geometry.width, -kCrtGeometrySteps, kCrtGeometrySteps);
    geometry.across = std::clamp(geometry.across, -kCrtGeometrySteps, kCrtGeometrySteps);
    geometry.down = std::clamp(geometry.down, -kCrtGeometrySteps, kCrtGeometrySteps);
    return geometry;
}

void SaveCrtGeometry(const CrtGeometry &geometry) {
    const std::string path = CrtIniPath();
    FILE *file = path.empty() ? nullptr : fopen(path.c_str(), "w");
    if (!file) {
        fprintf(stderr, "crt picture: %s could not be written\n", path.c_str());
        return;
    }
    fprintf(file, "# The CRT picture's size and place, for every recomp port on this machine (steps of %d either way)\n"
                  "width = %d\nacross = %d\ndown = %d\n",
            kCrtGeometrySteps, geometry.width, geometry.across, geometry.down);
    fclose(file);
}

double CrtHSize(const CrtGeometry &geometry) {
    return 1.0 + 0.02 * geometry.width;
}

int CrtHShift(const CrtGeometry &geometry, int columns, int boardWidth) {
    return static_cast<int>(std::lround(2.0 * geometry.across * columns / (boardWidth > 0 ? boardWidth : columns)));
}

bool ArcadeScreen::SetGeometry(const CrtGeometry &geometry) {
    m_geometry = geometry;
    if (!SwitchresActive() || m_columns <= 0) {
        return false;
    }
    SwitchresGeometry(m_geometry, m_columns, m_board.width);
    MadeMode made;
    std::string error;
    if (!SwitchresAdjust(made, error)) {
        fprintf(stderr, "crt picture: %s\n", error.c_str());
        return false;
    }
    return true;
}

// The arcade screen

void ArcadeScreen::SetFullscreen(SDL_Window *window, const ArcadeChoices &choices, bool full) {
    m_chosen = choices;
    if (choices.mode != ArcadeMode::Off && full && choices.switchres && SwitchresBuilt()) {
        const char *monitor = kMonitorPresets[std::clamp(choices.monitor, 0, kMonitorPresetCount - 1)];
        const int columns = choices.mode == ArcadeMode::Super ? kSuperColumns : m_board.width;
        MadeMode made;
        std::string error;
        // (a super resolution; where the card can't make one, the board's own columns)
        SwitchresGeometry(m_geometry, columns, m_board.width);
        bool madeIt = SwitchresMake(choices.screen, monitor, columns, m_board.lines, m_board.rate, made, error, m_board.interlaced);
        m_columns = columns;
        if (!madeIt && columns != m_board.width) {
            fprintf(stderr, "full screen: switchres: %s at %dx%d; %dx%d instead\n", error.c_str(), columns, m_board.lines, m_board.width, m_board.lines);
            SwitchresGeometry(m_geometry, m_board.width, m_board.width);
            madeIt = SwitchresMake(choices.screen, monitor, m_board.width, m_board.lines, m_board.rate, made, error, m_board.interlaced);
            m_columns = m_board.width;
        }
        if (madeIt) {
            fprintf(stderr, "full screen: switchres made %dx%d at %.3f Hz (%.3f kHz)%s for monitor %s\n", made.width, made.height,
                    made.vfreq, made.hfreq / 1000, made.exact ? "" : ", not the board's rate: the monitor's ranges allow no nearer",
                    monitor);
            SDL_PumpEvents(); // (the system's word that the desktop changed)
            SDL_SetWindowFullscreenMode(window, nullptr);
            return;
        }
        fprintf(stderr, "full screen: switchres: %s; a mode the system lists instead\n", error.c_str());
    } else if (SwitchresActive()) {
        SwitchresRestore(); // (the Arcade monitor page back to off, or the window out of full screen)
    }
    SetFullscreenMode(window, choices.mode, choices.screen, m_board);
}

bool ArcadeScreen::SetBoard(SDL_Window *window, const ArcadeBoard &board) {
    const bool outdated = ArcadeModeOutdated(m_chosen.mode, m_board, board);
    m_board = board;
    if (!outdated || !OnArcade(window)) {
        return false;
    }
    fprintf(stderr, "full screen: the picture is now %dx%d at %.3f Hz; its mode made again\n", board.width, board.lines, board.rate);
    SDL_SetWindowFullscreen(window, false);
    SDL_SyncWindow(window);
    SetFullscreen(window, m_chosen, true);
    SDL_SetWindowFullscreen(window, true);
    SDL_SyncWindow(window);
    Menu(); // (the rates measured, and the frame delay's last frame, start again)
    return true;
}

void ArcadeScreen::Follow(SDL_Window *window, const ArcadeChoices &choices) {
    if (!m_started) {
        m_started = true;
        m_followed = choices;
        return;
    }
    const ArcadeChoices &was = m_followed;
    if (!window || (choices.screen == was.screen && choices.mode == was.mode && choices.switchres == was.switchres &&
                    choices.monitor == was.monitor)) {
        m_followed.boardPace = choices.boardPace;
        return;
    }
    const bool full = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
    if (full) {
        SDL_SetWindowFullscreen(window, false);
        SDL_SyncWindow(window);
    }
    if (choices.screen != was.screen) {
        CentreOnScreen(window, choices.screen);
    }
    SetFullscreen(window, choices, full);
    if (full) {
        SDL_SetWindowFullscreen(window, true);
    }
    SDL_SyncWindow(window);
    m_followed = choices;
}

bool ArcadeScreen::OnArcade(SDL_Window *window) const {
    return window && (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) && (SDL_GetWindowFullscreenMode(window) || SwitchresActive());
}

bool ArcadeScreen::Paced(SDL_Window *window, const ArcadeChoices &choices, bool online, bool vsync) {
    const bool synced = OnArcade(window) && !choices.boardPace && !online;
    // (or on the board's clock with VSync on: the frame delay on the board's clock. In full screen; in a window only where
    // the clock counts the compositor's lead (RefreshClock::FollowsWindows), as a compositor takes a window's picture at a
    // time of its own before the refresh)
    m_boardClock = !synced && vsync && window &&
                   ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) || RefreshClock::FollowsWindows());
    // (the screen's refreshes followed while either, for its frame delay: started again when the window's size, so its
    // mode, or its screen changes)
    const bool clock = synced || m_boardClock;
    int w = 0, h = 0;
    SDL_DisplayID display = 0;
    if (window) {
        SDL_GetWindowSizeInPixels(window, &w, &h);
        display = SDL_GetDisplayForWindow(window);
    }
    if (clock && (!m_clockOn || w != m_clockWidth || h != m_clockHeight || display != m_clockDisplay)) {
        m_clock.Start(window);
        m_clockOn = true;
        m_clockWidth = w;
        m_clockHeight = h;
        m_clockDisplay = display;
        m_boardDelay.Reset();
    } else if (!clock && m_clockOn) {
        m_clock.Stop();
        m_clockOn = false;
    }
    if (!synced) {
        m_syncLast = m_syncSince = 0;
        m_aimed = 0;
    }
    if (!m_boardClock) {
        m_boardDelay.Reset();
        m_boardSince = 0;
    }
    return synced;
}

uint64_t ArcadeScreen::BoardStart(uint64_t due, uint64_t now) {
    static const bool off = [] {
        const char *e = SDL_getenv("RECOMP_FRAME_DELAY");
        return e && !SDL_strcmp(e, "0");
    }();
    uint64_t refresh = 0;
    double period = 0;
    if (!m_boardClock || off || !m_clock.Next(now, refresh, period)) {
        m_boardDelay.Reset();
        return due;
    }
    const uint64_t start = m_boardDelay.Start(due, now, refresh, period, 1e9 / m_board.rate);
    m_boardDelaySum += static_cast<double>(start - std::max(due, now));
    return start;
}

uint64_t ArcadeScreen::Handed() {
    if (!m_boardClock) {
        return 0;
    }
    const uint64_t at = SDL_GetTicksNS();
    uint64_t refresh = 0;
    double period = 0;
    if (!m_clock.Next(at, refresh, period)) {
        refresh = 0;
        period = 0;
    }
    const uint64_t up = m_boardDelay.Handed(at, refresh, period);
    // (the screen's refresh and the frame delay, in the log every ten seconds or so)
    if (!m_boardSince) {
        m_boardSince = at;
        m_boardFrames = 0;
        m_boardDelaySum = 0;
        m_boardDelay.TakeMissed();
    } else if (++m_boardFrames == 600) {
        fprintf(stderr,
                "vsync: the screen at %.3f Hz%s, %.3f frames a second (the board's: %.3f), frame delay %.1f ms (work %.1f ms, margin %.1f ms, lead %.1f ms), %d refreshes missed\n",
                period > 0 ? 1e9 / period : 0.0, period > 0 ? "" : " (its refreshes not followed: no frame delay)",
                m_boardFrames * 1e9 / static_cast<double>(at - m_boardSince), m_board.rate, m_boardDelaySum / m_boardFrames / 1e6,
                m_boardDelay.Work() / 1e6, m_boardDelay.Margin() / 1e6, m_clock.Lead() / 1e6, m_boardDelay.TakeMissed());
        m_boardSince = at;
        m_boardFrames = 0;
        m_boardDelaySum = 0;
    }
    return up;
}

void ArcadeScreen::WorkDone() {
    m_workEnd = SDL_GetTicksNS();
}

uint64_t ArcadeScreen::Shown() {
    // (paced by the screen: the picture just shown waited for its refresh)
    const double frameNs = 1e9 / m_board.rate;
    const uint64_t now = SDL_GetTicksNS();
    uint64_t refresh = 0;
    double period = 0;
    double delay = 0;
    // The frame delay (GroovyMAME's frame_delay, worked out by itself): each frame's controls read and its picture made
    // as late before the refresh it goes up at as it can be, instead of just after the one before, which takes most of
    // the wait for the refresh out of the controls' lag. Its work the longest of late (decaying), a margin for the
    // system's own (more after a refresh missed, less again in time)
    if (m_syncLast && m_clock.Next(now, refresh, period)) {
        // (this frame's work: from the end of the last delay to its picture handed over, never the wait for the screen in
        // showing it, which would make the work a whole refresh and the delay nothing. A frame held up, once, kept for a
        // second or two at most: the longest decays by 2% a frame)
        const double work = m_workEnd > m_syncLast ? std::min(static_cast<double>(m_workEnd - m_syncLast), period) : 0.0;
        m_work = std::max(work, m_work * 0.98);
        // (the refresh after the one aimed at already come: missed, and a frame stays up twice; a wider margin)
        if (m_aimed && refresh > m_aimed + static_cast<uint64_t>(period * 1.5)) {
            m_missed++;
            m_margin = std::min(m_margin + 500000.0, 6e6);
            m_calm = 0;
        } else if (++m_calm >= 600 && m_margin > 1.5e6) {
            m_margin = std::max(m_margin - 250000.0, 1.5e6);
            m_calm = 0;
        }
        // (the next frame for the next refresh; never the one aimed at last, where showing a picture did not wait for it:
        // one frame for each refresh)
        if (m_aimed && refresh < m_aimed + static_cast<uint64_t>(period * 0.5)) {
            refresh = m_aimed + static_cast<uint64_t>(period);
        }
        m_aimed = refresh;
        const double start = static_cast<double>(m_aimed) - m_work - m_margin;
        delay = std::clamp(start - static_cast<double>(now), 0.0, period);
        if (delay > 0) {
            SDL_DelayPrecise(static_cast<uint64_t>(delay));
        }
    } else {
        // (the refreshes not known: a frame never sooner than nine tenths of the board's after the last, in case the
        // system shows it without waiting)
        m_aimed = 0;
        const uint64_t soonest = m_syncLast + static_cast<uint64_t>(frameNs * 0.9);
        if (m_syncLast && now < soonest) {
            SDL_DelayPrecise(soonest - now);
        }
    }
    m_delaySum += delay;
    m_syncLast = SDL_GetTicksNS();
    // (the screen's refresh as measured, in the log every ten seconds or so: the mode's real rate; and the frame delay)
    if (!m_syncSince) {
        m_syncSince = m_syncLast;
        m_syncFrames = 0;
        m_delaySum = 0;
    } else if (++m_syncFrames == 600) {
        fprintf(stderr, "sync to the screen: %.3f frames a second (the board's: %.3f), frame delay %.1f ms%s (work %.1f ms, margin %.1f ms), %d refreshes missed\n",
                m_syncFrames * 1e9 / static_cast<double>(m_syncLast - m_syncSince), m_board.rate, m_delaySum / m_syncFrames / 1e6,
                period > 0 ? "" : " (the screen's refreshes not followed: none)", m_work / 1e6, m_margin / 1e6, m_missed);
        m_syncSince = m_syncLast;
        m_syncFrames = 0;
        m_delaySum = 0;
        m_missed = 0;
    }
    return m_syncLast;
}

void ArcadeScreen::BoardPace(bool arcade) {
    m_syncLast = m_syncSince = 0;
    m_aimed = 0;
    if (!arcade) {
        m_paceSince = 0;
        return;
    }
    // (in an arcade mode on the board's pace: the rate as measured, in the log every ten seconds or so)
    const uint64_t at = SDL_GetTicksNS();
    if (!m_paceSince) {
        m_paceSince = at;
        m_paceFrames = 0;
    } else if (++m_paceFrames == 600) {
        fprintf(stderr, "board's pace: %.3f frames a second (the board's: %.3f)\n", m_paceFrames * 1e9 / static_cast<double>(at - m_paceSince),
                m_board.rate);
        m_paceSince = at;
        m_paceFrames = 0;
    }
}

void ArcadeScreen::Menu() {
    m_syncLast = m_syncSince = m_paceSince = m_boardSince = 0;
    m_aimed = 0;
    m_boardDelay.Reset();
}

void ArcadeScreen::Close() {
    m_clock.Stop();
    m_clockOn = false;
    SwitchresRestore();
}

} // namespace recomp::sdl
