// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// The picture drawn by the GPU (SDL_GPU: Metal, Vulkan, Direct3D 12) from a frame as the renderer hands it
// over (frame.h): the VDP1's quads into a target several times the original's resolution, then that and the
// VDP2's layers put together by priority.
#pragma once

#include "frame.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <vector>

namespace satrecomp::video {

// Where in a `width` x `height` window a picture `columns` x `lines` goes (the Display page, Gpu::SetFit):
// `aspect` its own shape (4:3, or wider in widescreen); `scaling` 0 as large as fits, 1 as tall as a whole
// number of its lines (a field's, for an interlaced picture), 2 as 0; `shape` 0 its own, 1 square pixels, 2 the
// whole window; kShapeCrt, on a CRT in its own mode (port/frontend_sdl.cpp): the screen filled, but a picture of fewer
// lines than the mode's in its middle, its lines (a field's, for an interlaced picture) one for one
SDL_FRect FitPicture(int width, int height, float columns, float lines, float aspect, int scaling, int shape);
constexpr int kShapeCrt = 3;

// The GPU device (Vulkan or Metal), without the optional features SDL asks for unless told not to, none of which the
// renderer uses: many phones' GPUs lack one (Mali: drawIndirectFirstInstance), and SDL then gives no device at all,
// which leaves the game drawing in software (no high resolution, no widescreen)
SDL_GPUDevice *CreateDevice(bool debug);

class Gpu {
public:
    bool Init(SDL_GPUDevice *device);
    void Shutdown();

    // The size in pixels the picture will be shown at; the VDP1's target is sized to match
    void SetOutputSize(uint32_t width, uint32_t height);
    // How many times the original's resolution the VDP1's quads are drawn at (0: as the output size needs)
    // The picture's shape, width / height (4:3 unless widescreen)
    void SetAspect(float aspect) {
        m_aspect = aspect;
    }
    float Aspect() const {
        return m_aspect;
    }
    void SetScale(uint32_t scale) {
        m_fixedScale = scale;
    }
    // Mesh as transparency (the Display page): a mesh polygon, which the VDP1 draws on every other pixel, drawn
    // whole at half strength over what is under it, from the next frame drawn. Off: as the VDP1 draws it.
    void SetMeshBlend(bool on) {
        m_meshBlend = on;
    }

    // Does a frame's VDP1 work and makes the picture, in Output()
    void Draw(const Frame &frame);
    // Run-ahead (port/main.cpp): the VDP1's two framebuffers as drawn here are kept before frames that will
    // be taken back, and put back after them (so the next frame draws on what it would have without them).
    // The picture made meanwhile stays: it is the one shown.
    void KeepSprites();
    void PutSpritesBack();
    SDL_GPUTexture *Output() const {
        return m_output;
    }
    uint32_t OutputWidth() const {
        return m_outputWidth;
    }
    uint32_t OutputHeight() const {
        return m_outputHeight;
    }
    // The picture's pixels (RGBA), for screenshots and tests
    bool Read(std::vector<uint32_t> &pixels);
    // The VDP1 framebuffer on display as drawn here (its 16-bit values), for tests
    bool ReadSprites(std::vector<uint16_t> &words, uint32_t &width, uint32_t &height);
    // How Present fits the picture to the window (the Display page, port/present.h): `scaling` 0 sharp (as large
    // as fits, drawn at that size), 1 whole pixels (as tall as a whole number of the picture's lines fits), 2
    // smooth (with a fixed resolution: drawn at it and softened up to the size); `shape` 0 the picture's own
    // (4:3, or wider in widescreen), 1 square pixels, 2 the whole window, kShapeCrt a CRT's mode (with it, a picture
    // shown in place of the drawn one, SetOverlay, is placed by its own lines)
    void SetFit(int scaling, int shape) {
        m_scaling = scaling;
        m_shape = shape;
    }
    // Zoom (Game::zoomView): the part of the picture to show in its place, as fractions of its width and height, at
    // the picture's shape (w 1: the whole picture). The output is then drawn that much larger and only the part of it
    // shown, so the zoomed picture is as sharp as an unzoomed one. Not on a CRT's mode, nor for the menu's picture.
    void SetZoom(float x, float y, float w, float h) {
        const bool sized = Zoomed();
        m_zoom = {x, y, w, h};
        if (Zoomed() != sized || (sized && m_zoom.w != m_zoomSized)) {
            SizeFor(m_sizedWidth, m_sizedHeight); // (the next frame drawn at the size it is shown at)
        }
    }
    bool Zoomed() const {
        return m_zoom.w < 1.0f && m_zoom.h < 1.0f && m_shape != kShapeCrt;
    }
    // The picture drawn at the Saturn's own size (its lines and columns, wider in widescreen), whatever the
    // window: for a shader, which draws it up to the window itself (port/shading.h)
    void SetNative(bool native) {
        m_native = native;
    }
    // The picture's own size: the frame's columns and lines (0 before the first frame)
    uint32_t PictureWidth() const {
        return m_layerWidth;
    }
    uint32_t PictureHeight() const {
        return m_layerHeight;
    }
    // Where in a window of that size the picture goes, as SetFit says
    SDL_FRect Fit(int width, int height) const;
    // Sizes the output for the next frame as Present will show it in a window of that size (SetFit, SetNative)
    void SizeFor(int width, int height);
    // Shows the picture in a window, as SetFit says. `between`: one of the in-between pictures of the frame drawn
    // last in its place (0 the first, up to Betweens() less one; they come before the frame's own picture).
    void Present(SDL_Window *window, int between = -1);
    // In-between pictures (Frame::between): how many there are of the frame drawn last. None while a picture is
    // shown in place of the drawn one (SetOverlay: the menu), nor of a frame with nothing to go by before it. (A
    // readout goes onto each as it is shown, as onto the frame's own.)
    uint32_t Betweens() const {
        return m_overlayShown && m_overlay ? 0 : m_betweenMade;
    }
    // How many of the pictures shown were new ones: an in-between picture, or the VDP1's picture the first time
    // it is shown after the swap that put it on display (what the VDP2 alone changes is not counted). Counted
    // up from the start; for the FPS counter (port/frontend_sdl.cpp). Present counts each picture it shows; one
    // shown another way (read back and drawn through a shader) is counted by CountShown.
    uint64_t NewPicturesShown() const {
        return m_newShown;
    }
    void CountShown(int between = -1);
    // In-between pictures the game drew itself (runtime/game.h, Game::betweenRuns; Port::BetweenRunsAfter): `on`
    // before each frame while that is how they are made, with how many in-between pictures go before each
    // frame's own (`perFrame`; the renderer then gives the frames none of its own, Frame::between 0). And after
    // a frame in which the VDP1 drew a picture: the drawings of the pictures between the one before and that
    // one, in order. Each goes to the back framebuffer of a pair of its own as the next frame starts (before the
    // swap that shows the picture), and the pairs get the erases and swaps the VDP1's do. Once the swap has put
    // that picture on display, the nth picture shown counting from that frame (a frame's in-between pictures
    // before its own) is the nth of them; after the last, the VDP1's own picture.
    // `byTicks` (smooth motion at a rate's ticks, Port::SmoothTicksPerFrame): `perFrame` is the most a frame shows,
    // and how many each frame from the swap on shows (and so has as its in-between pictures, Betweens) is given
    // with the drawings (`shownPerFrame`); after those frames, or with no drawings, none.
    void SetGameDrawn(bool on, uint32_t perFrame, bool byTicks = false) {
        m_gameDrawn = on;
        m_drawnPerFrame = on ? std::min(perFrame, kMostBetween) : 0;
        m_drawnByTicks = on && byTicks;
    }
    void SetDrawings(std::vector<Drawing> drawings, std::vector<uint32_t> shownPerFrame = {}) {
        m_drawings = std::move(drawings);
        m_drawingsPerFrame = std::move(shownPerFrame);
    }
    // How many frames from SetDrawings the swap that shows them came, the last time (1: in the next frame; a game
    // whose VDP1 changes framebuffers a frame after it has drawn, 2)
    uint32_t DrawnSwapDelay() const {
        return m_drawnSwapDelay;
    }
    // ... of a game whose rotation screen (its floor) changes with the swap that shows a picture (Game::betweenFloor):
    // each of them shows the floor as far from the one shown with the picture before as its drawing is
    // (Drawing::fraction), each line's ends that much of the way from where they were. A line shown in only one of
    // the two, or drawn in the layer's image, is as the frame has it.
    void SetBetweenFloor(bool on) {
        m_betweenFloor = on;
    }
    // One's pixels (RGBA), for tests: the game's picture alone, or once it has been shown, with the readout
    bool ReadBetween(uint32_t index, std::vector<uint32_t> &pixels);
    // A picture to show in place of the one drawn (the game's with a menu over it, while the game stands
    // still): 32-bit pixels, red in the low byte. ClearOverlay: the drawn picture again.
    void SetOverlay(const uint32_t *pixels, uint32_t width, uint32_t height);
    void ClearOverlay() {
        m_overlayShown = false;
    }
    // A picture with alpha shown over the drawn one, stretched to it (the readout, port/hud.h): 32-bit pixels,
    // red in the low byte. It is blended into the output when the output is shown (Present) or read with it
    // (ReadShown), so Read gives the game's picture alone.
    void SetHudLayer(const uint32_t *pixels, uint32_t width, uint32_t height);
    void ClearHudLayer() {
        m_hudChanged = m_hudChanged || m_hudShown;
        m_hudShown = false;
    }
    bool ReadShown(std::vector<uint32_t> &pixels);
    // ReadShown in two halves, so that the wait for the GPU need not hold up the game (a shader's picture drawn on
    // another thread: port/frontend_sdl.cpp): StartRead asks for the picture as it is now, with the readout, and
    // returns at once; FinishRead, on any thread, waits for it and gives its pixels. Two reads may be under way at
    // once (one finishing while the next starts), each finished once.
    struct Reading {
        SDL_GPUFence *fence = nullptr;
        int slot = 0;
        uint32_t width = 0, height = 0;
    };
    bool StartRead(Reading &reading);
    bool FinishRead(Reading &reading, std::vector<uint32_t> &pixels);
    // What is drawn over the whole window after the picture (a touch screen's controls, port/touch.h): 32-bit
    // pixels, red in the low byte, their alpha premultiplied, stretched to the window; nullptr: nothing
    void SetWindowLayer(const uint32_t *pixels, uint32_t width, uint32_t height);

private:
    // (the window's layer: its texture, and the pipeline that blends it over the swapchain, made for the
    // swapchain's format the first time it is drawn)
    SDL_GPUTexture *m_windowLayer = nullptr;
    uint32_t m_windowLayerWidth = 0, m_windowLayerHeight = 0;
    bool m_windowLayerShown = false;
    SDL_GPUGraphicsPipeline *m_windowLayerPipeline = nullptr;
    SDL_GPUTextureFormat m_windowLayerFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
    void DrawWindowLayer(SDL_GPUCommandBuffer *cmd, SDL_Window *window, SDL_GPUTexture *swapchain);
    // Puts pixels into a texture (made again at that size if it is not)
    bool Upload(SDL_GPUTexture *&texture, uint32_t &textureWidth, uint32_t &textureHeight, const uint32_t *pixels, uint32_t width, uint32_t height);
    void ApplyHud();
    // (the readout onto an in-between picture, once each time it is made: m_betweenHud)
    void ApplyHudBetween(uint32_t index);
    SDL_GPUGraphicsPipeline *m_hudPipeline = nullptr;
    SDL_GPUSampler *m_linear = nullptr;
    SDL_GPUTexture *m_hud = nullptr;
    uint32_t m_hudWidth = 0, m_hudHeight = 0;
    bool m_hudShown = false, m_hudApplied = false; // (applied: to the output as it is now)
    // The output as it was before the readout went onto it, kept while a readout shows: when the readout
    // changes and the picture does not (the game stands still: a note says it is stopped), the picture is
    // put back and the new readout goes on
    SDL_GPUTexture *m_plain = nullptr;
    uint32_t m_plainWidth = 0, m_plainHeight = 0;
    bool m_hudChanged = false;
    SDL_GPUDevice *m_device = nullptr;
    SDL_GPUGraphicsPipeline *m_quadPipeline = nullptr, *m_meshPipeline = nullptr, *m_composePipeline = nullptr;
    bool m_meshBlend = false;
    SDL_GPUSampler *m_nearest = nullptr;
    SDL_GPUTexture *m_sprites[2] = {}; // the VDP1's two framebuffers: [0] on display, [1] drawn to
    SDL_GPUTexture *m_keptSprites[2] = {}; // (run-ahead's copy of them, and the size it is of)
    uint32_t m_keptWidth = 0, m_keptHeight = 0, m_keptScale = 0;
    void CopySprites(SDL_GPUTexture *const from[2], SDL_GPUTexture *const to[2]);
    SDL_GPUTexture *m_vram = nullptr, *m_colors = nullptr, *m_back = nullptr, *m_window = nullptr;
    SDL_GPUTexture *m_vram2 = nullptr, *m_floorLines = nullptr; // for the rotation screen drawn here
    SDL_GPUTexture *m_layers[5] = {};
    SDL_GPUTexture *m_output = nullptr;
    // In-between pictures. For each, a pair of framebuffers that get all of the VDP1's work the real pair gets,
    // its quads that much of their motion back, and an output; the layers of the frame before (and whether
    // m_layers holds a frame's, to become them); how far each layer has moved, per row.
    // (up to 3 a frame; the pictures a game draws itself are up to 7 of each picture of its own, one every other
    // frame at 240 a second)
    static constexpr uint32_t kMostBetween = 7;
    SDL_GPUTexture *m_betweenSprites[kMostBetween][2] = {};
    SDL_GPUTexture *m_betweenOutput[kMostBetween] = {};
    SDL_GPUTexture *m_layersBefore[5] = {};
    SDL_GPUTexture *m_motion = nullptr;
    bool m_layersHeld = false;
    // (how many of the pairs hold what the VDP1's own pair does: in the framebuffer drawn to, in the one on display)
    uint32_t m_betweenBack = 0, m_betweenShown = 0;
    uint32_t m_betweenMade = 0; // in-between pictures of the frame drawn last
    bool m_betweenHud[kMostBetween] = {}; // (the readout is on it)
    // (NewPicturesShown: whether each picture of the frame drawn last is a new one not yet shown; whether the
    // VDP1's picture on display is still to be shown for the first time; the count)
    bool m_betweenNew[kMostBetween] = {}, m_ownNew = false, m_ownPending = false;
    uint64_t m_newShown = 0;
    // (KeepSprites)
    SDL_GPUTexture *m_keptBetween[kMostBetween][2] = {};
    bool m_keptBetweenHeld[kMostBetween] = {};
    uint32_t m_keptBetweenBack = 0, m_keptBetweenShown = 0;
    // (SetGameDrawn, SetDrawings: the drawings for the next frame; how many of the pairs hold drawings of the
    // picture in the framebuffer drawn to and in the one on display; how many frames that one has been on
    // display, less one)
    bool m_gameDrawn = false, m_drawnByTicks = false;
    uint32_t m_drawnPerFrame = 0;
    std::vector<Drawing> m_drawings;
    uint32_t m_drawnBack = 0, m_drawnShown = 0, m_drawnFrames = 0;
    // (byTicks: how many of the drawings each frame shows, of those to come and those in the pairs drawn to and on
    // display)
    std::vector<uint32_t> m_drawingsPerFrame, m_drawnBackPerFrame, m_drawnShownPerFrame;
    // (DrawnSwapDelay, and the frames the drawings in the pairs drawn to have waited for their swap)
    uint32_t m_drawnSwapDelay = 1, m_drawnBackAge = 0;
    // (SetBetweenFloor: the drawings' fractions, in the framebuffers drawn to and on display; the floor's lines of the
    // frame before, and those shown with the picture before the one on display; for each picture of a frame, the
    // lines it is drawn with, and the buffer they go up in)
    bool m_betweenFloor = false;
    float m_backFraction[kMostBetween] = {}, m_shownFraction[kMostBetween] = {};
    std::vector<float> m_floorBefore, m_floorFrom;
    SDL_GPUTexture *m_betweenFloorLines[kMostBetween + 1] = {};
    SDL_GPUTransferBuffer *m_floorTransfer = nullptr;
    SDL_GPUBuffer *m_vertices = nullptr;
    SDL_GPUTransferBuffer *m_transfer = nullptr, *m_download = nullptr;
    uint32_t m_vertexCapacity = 0, m_transferCapacity = 0, m_downloadCapacity = 0;
    // (StartRead's: a buffer for each of the two reads that may be under way, and the next to use)
    SDL_GPUTransferBuffer *m_readings[2] = {};
    uint32_t m_readingCapacity[2] = {};
    int m_nextReading = 0;
    uint32_t m_spriteWidth = 0, m_spriteHeight = 0, m_scale = 0, m_fixedScale = 0;
    uint32_t m_layerWidth = 0, m_layerHeight = 0;
    uint32_t m_outputWidth = 0, m_outputHeight = 0, m_wantedWidth = 640, m_wantedHeight = 480;
    float m_aspect = 4.0f / 3.0f;
    int m_scaling = 0, m_shape = 0;
    bool m_native = false;
    SDL_FRect m_zoom{0.0f, 0.0f, 1.0f, 1.0f};
    float m_zoomSized = 1.0f;                    // (the zoom's width when SizeFor last sized the output)
    int m_sizedWidth = 640, m_sizedHeight = 480; // (the window SizeFor last sized the output for)
    SDL_GPUTexture *m_overlay = nullptr;
    uint32_t m_overlayWidth = 0, m_overlayHeight = 0;
    bool m_overlayShown = false;

    SDL_GPUShader *Shader(SDL_GPUShaderStage stage, const unsigned char *spirv, size_t spirvSize, const char *msl,
                          uint32_t samplers, uint32_t uniforms);
    SDL_GPUTexture *Texture(SDL_GPUTextureFormat format, uint32_t width, uint32_t height, bool target);
    void Release(SDL_GPUTexture *&texture);
    bool Prepare(const Frame &frame);
    bool Download(SDL_GPUTexture *texture, uint32_t width, uint32_t height, uint32_t bytesPerPixel, void *out);
};

} // namespace satrecomp::video
