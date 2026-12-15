// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
#include "renderer.h"

#include "../runtime/state.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace satrecomp::video {

Renderer::Renderer(const Memory &memory)
    : m_mem(memory) {}

void Renderer::Reset(bool hard) {
    if (hard) {
        std::fill(m_framebuffer.begin(), m_framebuffer.end(), 0xFF000000);
    }
    m_commands.clear();
    m_lastCommands.clear();
    std::fill(std::begin(m_raw2), std::end(m_raw2), 0);
    const bool odd = m_regs2.TVSTAT.ODD;
    m_regs2 = {};
    m_regs2.TVSTAT.ODD = odd;
    m_regs2.Decode(m_raw2);
    m_calc.Decode(m_raw2);
    m_regs1 = {};
    m_ctx = {};
    m_displayFB = 1;
}

void Renderer::SetMode(Mode mode, FrameCallback onFrame, Reference *reference) {
    m_compose = mode != Mode::Reference;
    m_check = mode == Mode::Check;
    m_gpu = mode == Mode::Gpu;
    m_onFrame = std::move(onFrame);
    m_ref = reference;
    if (m_compose) {
        m_framebuffer.assign(704 * 512, 0xFF000000);
    }
}

void Renderer::Serialize(Archive &ar) {
    ar.Mark(0x56494445);
    ar.Pod(m_raw2);
    ar.Pod(m_regs1);
    ar.Pod(m_regs2);
    ar.Pod(m_ctx);
    ar.Pod(m_displayFB);
    ar.Pod(m_width);
    ar.Pod(m_height);
    ar.Pod(m_exclusive);
    ar.Pod(m_backColor);
    ar.Pod(m_scroll);
    for (Rotation &rot : m_rot) {
        ar.Pod(rot.Xst);
        ar.Pod(rot.Yst);
        ar.Pod(rot.KA);
    }
    if (!ar.Saving()) {
        m_calc.Decode(m_raw2);
        // (a GPU backend's copy of the VDP1's framebuffers is of before: it starts them empty)
        m_commands.clear();
        m_frame.events.clear();
        m_frame.quads.clear();
        m_frame.vram.clear();
        m_frame.resetSprites = true;
        m_drawFirstQuad = 0;
        m_drawing = false;
        m_spriteWindowImage.clear(); // (the layer images are made anew at the size the state has)
        if (m_compose) {
            m_framebuffer.resize(std::max<size_t>(m_framebuffer.size(), static_cast<size_t>(m_width) * m_height));
        }
    }
}

// --- registers ---

void Renderer::WriteVdp1Reg(uint32 address, uint16 value) {
    m_regs1.Write(address, value);
}

void Renderer::WriteVdp2Reg(uint32 address, uint16 value) {
    const uint32 index = (address & 0x1FE) >> 1;
    m_raw2[index] = value;
    m_regs2.Decode(m_raw2);
    m_calc.Decode(m_raw2);
    if (index == 0x000 / 2) {
        // (a display turned off takes effect at once, one turned on with the next frame)
        m_regs2.displayEnabledLatch = m_regs2.displayEnabledLatch && m_regs2.TVMD.DISP;
    } else if (index == 0x0B2 / 2) {
        // RPRCTL: the game asks for a rotation parameter set's start values to be read again
        for (uint32 i = 0; i < 2; i++) {
            RotationParams &params = m_regs2.rotParams[i];
            params.readXst = Bit(value, i * 8);
            params.readYst = Bit(value, i * 8 + 1);
            params.readKAst = Bit(value, i * 8 + 2);
        }
    }
}

void Renderer::SetField(bool odd) {
    m_regs2.TVSTAT.ODD = odd;
}

void Renderer::LatchDisplayMode() {
    m_regs2.displayEnabledLatch = m_regs2.TVMD.DISP;
    m_regs2.borderColorModeLatch = m_regs2.TVMD.BDCLMD;
}

// --- VDP1 ---

void Renderer::EraseFramebuffer(uint64 cycles) {
    if (m_gpu) {
        Vdp1Erase();
    } else if (m_compose) {
        RasterErase(cycles);
    }
}

void Renderer::SwapFramebuffer() {
    m_regs1.LatchEraseParameters();
    if (m_gpu) {
        Vdp1Swap();
    }
    m_displayFB ^= 1;
}

void Renderer::BeginDrawing() {
    m_commands.clear();
    m_drawing = true;
    if (m_gpu) {
        Vdp1BeginDraw();
    }
}

void Renderer::DrawCommand(uint32 address) {
    Command &cmd = m_commands.emplace_back();
    cmd.address = address;
    for (uint32 i = 0; i < 16; i++) {
        cmd.words[i] = Be16(&m_mem.vram1[(address + i * 2) & 0x7FFFE]);
    }
    if (m_gpu) {
        Vdp1Command(cmd);
    } else if (m_compose) {
        RasterCommand(cmd);
    }
}

void Renderer::EndDrawing() {
    static const bool info = getenv("SATRECOMP_VDP1_INFO") != nullptr;
    static unsigned frames = 0;
    if (info && (++frames % 500) == 0) {
        const Vdp1Regs &r = m_regs1;
        const auto &c = m_ctx;
        uint64_t texBytes = 0, maxW = 0, maxH = 0;
        int minX = 9999, maxX = -9999, minY = 9999, maxY = -9999;
        for (const Command &cmd : m_commands) {
            const unsigned type = cmd.words[0] & 0xF;
            if (type < 4) {
                const unsigned w = ((cmd.words[5] >> 8) & 0x3F) * 8, h = cmd.words[5] & 0xFF;
                texBytes += w * h;
                maxW = std::max<uint64_t>(maxW, w);
                maxH = std::max<uint64_t>(maxH, h);
            }
            if (type < 8) {
                for (int i = 0; i < (type == 0 ? 1 : 4); i++) {
                    const int x = bit::sign_extend<13>(cmd.words[6 + i * 2]), y = bit::sign_extend<13>(cmd.words[7 + i * 2]);
                    minX = std::min(minX, x); maxX = std::max(maxX, x); minY = std::min(minY, y); maxY = std::max(maxY, y);
                }
            }
        }
        fprintf(stderr, "vdp1: fb %ux%u 8bit %d rot %d hdtv %d DIE %d DIL %d swapmode %d vbe %d erase (%u,%u)-(%u,%u)=%04X sysclip %d,%d userclip %d,%d-%d,%d local %d,%d | %zu cmds, texels %llu, max %llux%llu, coords x %d..%d y %d..%d, vram writes while drawing %llu, vdp2 %ux%u\n",
                r.fbSizeH, r.fbSizeV, r.pixel8Bits, r.fbRotEnable, r.hdtvEnable, r.dblInterlaceEnable, r.dblInterlaceDrawLine, r.fbSwapMode,
                r.vblankErase, r.eraseX1, r.eraseY1, r.eraseX3, r.eraseY3, r.eraseWriteValue, (int)c.sysClipH, (int)c.sysClipV,
                (int)c.userClipX0, (int)c.userClipY0, (int)c.userClipX1, (int)c.userClipY1, (int)c.localCoordX, (int)c.localCoordY,
                m_commands.size(), (unsigned long long)texBytes, (unsigned long long)maxW, (unsigned long long)maxH, minX, maxX, minY, maxY,
                (unsigned long long)m_vramWritesWhileDrawing, m_width, m_height);
    }
    // (debugging aid, SATRECOMP_VDP1_DUMP=n: the nth drawing's commands that are not 3D ones)
    static const uint64_t dumpAt = getenv("SATRECOMP_VDP1_DUMP") ? strtoull(getenv("SATRECOMP_VDP1_DUMP"), nullptr, 10) : ~0ull;
    if (m_drawings == dumpAt) {
        for (const Command &cmd : m_commands) {
            const unsigned type = cmd.words[0] & 0xF;
            if (type == 2 || type == 4 || type > 7) {
                if (type > 7) {
                    fprintf(stderr, "cmd %05X type %X: %d,%d %d,%d\n", cmd.address, type, (int16_t)cmd.words[6], (int16_t)cmd.words[7], (int16_t)cmd.words[10], (int16_t)cmd.words[11]);
                }
                continue;
            }
            fprintf(stderr, "cmd %05X type %X mode %04X colr %04X src %05X size %ux%u A %d,%d B %d,%d C %d,%d D %d,%d\n", cmd.address, type, cmd.words[2],
                    cmd.words[3], cmd.words[4] * 8, ((cmd.words[5] >> 8) & 0x3F) * 8, cmd.words[5] & 0xFF, (int16_t)cmd.words[6], (int16_t)cmd.words[7],
                    (int16_t)cmd.words[8], (int16_t)cmd.words[9], (int16_t)cmd.words[10], (int16_t)cmd.words[11], (int16_t)cmd.words[12], (int16_t)cmd.words[13]);
        }
    }
    m_drawing = false;
    m_drawings++;
    m_lastCommands.swap(m_commands);
    if (m_gpu) {
        Vdp1EndDraw();
    } else if (m_check) {
        // The framebuffer drawn here against the reference's
        const uint8 *theirs = m_mem.fb[m_displayFB ^ 1u];
        const auto &mine = m_shadowFB[m_displayFB ^ 1u];
        uint64_t different = 0;
        for (size_t i = 0; i < mine.size(); i++) {
            different += mine[i] != theirs[i];
        }
        m_rasterFrames++;
        m_rasterFramesDifferent += different != 0;
        m_rasterBytesDifferent += different;
    }
}

// --- VDP2 ---

void Renderer::SetResolution(uint32 h, uint32 v, bool exclusive) {
    m_width = h;
    m_height = v;
    m_exclusive = exclusive;
    if (m_compose) {
        m_framebuffer.resize(std::max<size_t>(m_framebuffer.size(), static_cast<size_t>(h) * v));
        // A new picture size starts from an empty picture (the border colour, if that is the back screen's)
        uint32 color = 0xFF000000;
        if (m_regs2.TVMD.BDCLMD) {
            color |= m_backColor;
        }
        std::fill_n(m_framebuffer.begin(), static_cast<size_t>(h) * v, color);
    }
}

void Renderer::BeginFrame() {
    LayersBeginFrame();
}

void Renderer::RenderLine(uint32 y) {
    if (!m_compose || m_drawingOnly) {
        return;
    }
    LayersBeforeLine();
    LayersPrepareLine(y);
    if (m_gpu) {
        GpuLine(y);
    } else {
        ComposeLine(y);
    }
    LayersFinishLine();
}

namespace {
    enum : uint32 { kSprites = 0, kRBG0 = 1, kBack = 6 }; // layers, in the order they win ties

    // How each of the 16 sprite data formats packs colour, priority and the shadow/window bit into a
    // framebuffer value: number of colour bits, priority field (lowest bit, number of bits), whether bit 15
    // is the shadow/window bit
    // ... and the bits that choose the colour calculation ratio (lowest bit, number of bits)
    struct SpriteFormat {
        uint8 colorBits, priorityShift, priorityBits;
        bool shadowBit;
        uint8 calcShift, calcBits;
    };
    constexpr SpriteFormat kSpriteFormats[16] = {
        {11, 14, 2, false, 11, 3}, {11, 13, 3, false, 11, 2}, {11, 14, 1, true, 11, 3}, {11, 13, 2, true, 11, 2},
        {10, 13, 2, true, 10, 3},  {11, 12, 3, true, 11, 1},  {10, 12, 3, true, 10, 2}, {9, 12, 3, true, 9, 3},
        {7, 7, 1, false, 0, 0},    {6, 7, 1, false, 6, 1},    {6, 6, 2, false, 0, 0},   {6, 0, 0, false, 6, 2},
        {8, 7, 1, false, 0, 0},    {8, 7, 1, false, 6, 1},    {8, 6, 2, false, 0, 0},   {8, 0, 0, false, 6, 2},
    };
} // namespace

bool Renderer::SpriteLine(uint32 y) {
    const Vdp1Regs &regs1 = m_regs1;
    const Vdp2Regs &regs2 = m_regs2;
    const SpriteParams &params = regs2.spriteParams;
    if (regs1.fbRotEnable) { // (framebuffer rotation: not handled here yet)
        if (m_check) {
            return false;
        }
        m_approximateLines[0]++;
    }
    const uint32 width = m_width;
    m_sprite.color.resize(width);
    m_sprite.priority.resize(width);
    m_sprite.special.resize(width);
    m_sprite.shadowOrWindow.resize(width);
    m_sprite.calc.resize(width);

    // The framebuffer is narrower than a high resolution picture (each pixel shows twice), or twice as wide
    // as a normal one when it holds 8-bit pixels
    const bool exclusive = (regs2.TVMD.HRESOn & 0b100) != 0;
    const bool doubleWidth = !regs1.hdtvEnable && !regs1.pixel8Bits && (regs2.TVMD.HRESOn & 0b110) == 0b010;
    const bool halfWidth = !regs1.hdtvEnable && regs1.pixel8Bits && (regs2.TVMD.HRESOn & 0b110) == 0b000;
    const uint32 outputShift = doubleWidth || exclusive ? 1 : 0;
    const uint32 readShift = halfWidth ? 1 : 0;
    const uint8 *fb = m_mem.fb[m_displayFB];
    const std::vector<uint8> &window = m_spriteWindow;
    const SpriteFormat format = kSpriteFormats[params.type & 15];
    const uint32 colorMode = regs2.vramControl.colorRAMMode;
    const auto transparent = static_cast<uint8>(SpriteSpecial::Transparent);
    const auto normal = static_cast<uint8>(SpriteSpecial::Normal);
    const auto shadow = static_cast<uint8>(SpriteSpecial::Shadow);

    for (uint32 x = 0; x < (width >> outputShift); x++) {
        const uint32 xx = x << outputShift;
        const uint32 offset = (x << readShift) + y * regs1.fbSizeH;
        uint32 color = 0;
        uint8 priority = 0, special = transparent, sow = 0;
        uint32 calcIndex = 0;
        bool msb = false;
        const uint16 word = static_cast<uint16>((fb[(offset * 2) & 0x3FFFE] << 8) | fb[((offset * 2) & 0x3FFFE) + 1]);
        if (window[xx]) {
            // (outside the sprite window: nothing)
        } else if (params.mixedFormat && (word & 0x8000) &&
                   !(params.type >= 8 ? (word & 0xFF) == 0 : params.type >= 2 && params.useSpriteWindow && (word & 0x7FFF) == 0)) {
            // An RGB pixel: its colour as it is, the first priority
            color = ConvertRGB555to888(Color555{word}).u32;
            priority = params.priorities[0];
            special = normal;
            msb = true;
        } else if (params.mixedFormat && (word & 0x8000)) {
            // (an RGB value that stands for no pixel)
        } else {
            uint16 raw = word;
            if (regs1.pixel8Bits) {
                raw = fb[offset & 0x3FFFF];
                if (params.type < 8) {
                    raw |= 0xFF00;
                }
            }
            const uint32 colorData = raw & ((1u << format.colorBits) - 1);
            const uint32 priorityIndex = (raw >> format.priorityShift) & ((1u << format.priorityBits) - 1);
            sow = format.shadowBit && (raw & 0x8000);
            // No pixel if everything but bit 15 is zero; a shadow if the colour is all ones but the lowest bit
            special = (raw & 0x7FFF) == 0                                ? transparent
                      : colorData == (1u << format.colorBits) - 2u ? shadow
                                                                   : normal;
            if (params.useSpriteWindow && params.spriteWindowEnabled && static_cast<bool>(sow) != params.spriteWindowInverted) {
                sow = 1;
                special = transparent;
            } else {
                const uint32 index = params.colorDataOffset + colorData;
                calcIndex = (raw >> format.calcShift) & ((1u << format.calcBits) - 1);
                msb = ColorMsb(index);
                if (colorMode == 2) {
                    color = CramLong((index * 4) & 0xFFC);
                } else {
                    color = ConvertRGB555to888(Color555{CramWord((index * 2) & (colorMode == 0 ? 0x7FE : 0xFFE))}).u32;
                }
                priority = special == transparent && !sow ? 0 : params.priorities[priorityIndex];
            }
        }
        // Colour calculation: the pixel's ratio, and whether it is mixed with what is below when on top
        uint8 calc = m_calc.spriteRatios[calcIndex];
        if (params.colorCalcEnable && special == normal) {
            const bool on = m_calc.spriteCondition == 0   ? priority <= m_calc.spriteValue
                            : m_calc.spriteCondition == 1 ? priority == m_calc.spriteValue
                            : m_calc.spriteCondition == 2 ? priority >= m_calc.spriteValue
                                                             : msb;
            calc |= on ? 0x80 : 0;
            m_calcPixels[0] += on;
        }
        for (uint32 i = 0; i <= (doubleWidth ? 1u : 0u); i++) {
            m_sprite.calc[xx + i] = calc;
            m_sprite.color[xx + i] = color;
            m_sprite.priority[xx + i] = priority;
            m_sprite.special[xx + i] = special;
            m_sprite.shadowOrWindow[xx + i] = sow;
        }
    }

    if (m_check) {
        m_ref->LayerLine(kSprites, width, m_refColor.data(), m_refPriority.data());
        m_ref->SpriteLine(width, m_refSpecial.data(), m_refShadowOrWindow.data());
        for (uint32 x = 0; x < width; x++) {
            const bool same = m_sprite.priority[x] == m_refPriority[x] && m_sprite.special[x] == m_refSpecial[x] &&
                              static_cast<bool>(m_sprite.shadowOrWindow[x]) == static_cast<bool>(m_refShadowOrWindow[x]) &&
                              (m_sprite.priority[x] == 0 || ((m_sprite.color[x] ^ m_refColor[x]) & 0xFFFFFF) == 0);
            m_spritePixelsDifferent += !same;
            if (!same && m_debugLeft) {
                m_debugLeft--;
                fprintf(stderr, "sprite y=%u x=%u word=%04X type=%X mixed=%d win=%d mine: pri %u special %u sow %u color %06X  ref: pri %u special %u sow %u color %06X\n",
                        y, x, static_cast<unsigned>((fb[((((x >> outputShift) << readShift) + y * regs1.fbSizeH) * 2) & 0x3FFFE] << 8) | fb[(((((x >> outputShift) << readShift) + y * regs1.fbSizeH) * 2) & 0x3FFFE) + 1]),
                        params.type, params.mixedFormat, window[x], m_sprite.priority[x], m_sprite.special[x], m_sprite.shadowOrWindow[x], m_sprite.color[x] & 0xFFFFFF,
                        m_refPriority[x], m_refSpecial[x], m_refShadowOrWindow[x], m_refColor[x] & 0xFFFFFF);
            }
        }
    }
    return true;
}

// One line of the picture from the layers' lines: for every pixel, the layer with the highest priority that
// has a pixel there (priority 0: none); between equals, sprites before RBG0 before NBG0..NBG3; the back screen
// where there is none. A pixel that asks for colour calculation is mixed with the one below it (the layer
// next in that order). Then sprite shadows and colour offset. Lines that ask for the parts of colour
// calculation not done here (a third screen, the line colour screen, blur, its window) are left to the
// reference, or drawn without them.
void Renderer::ComposeLine(uint32 y) {
    const Vdp2Regs &regs2 = m_regs2;
    const Vdp2Regs &state2 = m_regs2;
    const uint32 width = m_width;
    const uint32 line = y; // (the line of this field; y becomes the row of the picture)
    if (regs2.TVMD.IsInterlaced() && !m_exclusive) {
        y = (y << 1) | regs2.TVSTAT.ODD;
    }
    uint32 *out = &m_framebuffer[y * width];
    m_lines++;

    bool anyCalc = regs2.spriteParams.colorCalcEnable;
    for (uint32 i = 0; i < 5; i++) {
        anyCalc = anyCalc || regs2.bgParams[i].colorCalcEnable;
    }
    const ColorCalcRegs &calcParams = m_calc;
    const bool supported = !anyCalc || !(calcParams.extended || calcParams.lineColor || calcParams.gradation || calcParams.window);
    if (!supported) {
        if (m_check) {
            std::copy_n(&m_ref->Picture()[y * width], width, out);
            m_linesLeftToReference++;
            return;
        }
        m_approximateLines[6]++; // (drawn without the effect)
    }

    const Color888 back{.u32 = m_backColor};
    if (!regs2.TVMD.DISP) {
        std::fill_n(out, width, 0xFF000000 | (regs2.borderColorModeLatch ? back.u32 : 0));
        return;
    }

    SpriteWindowLine(y);
    if (!SpriteLine(line)) {
        m_sprite.color.resize(width);
        m_sprite.priority.resize(width);
        m_sprite.special.resize(width);
        m_sprite.shadowOrWindow.resize(width);
        m_sprite.calc.assign(width, 0);
        m_ref->LayerLine(kSprites, width, m_sprite.color.data(), m_sprite.priority.data());
        m_ref->SpriteLine(width, m_sprite.special.data(), m_sprite.shadowOrWindow.data());
        m_spriteLinesLeftToReference++;
    }
    // The scroll screens' lines
    WindowLines(y);
    for (uint32 layer = kRBG0; layer <= 5u; layer++) {
        const bool rbg1 = regs2.bgEnabled[5]; // (RBG1 takes NBG0's place; not drawn here)
        if (!state2.layerEnabled[layer] || (layer == 2u && rbg1)) {
            continue;
        }
        LayerLine &mine = m_layer[layer];
        if (rbg1 && !m_check) {
            m_approximateLines[1]++;
        }
        const bool drawn = (!rbg1 || !m_check) && (layer == kRBG0 ? RotationLine() : NormalLine(layer - 2u));
        m_layerLines[layer]++;
        if (!drawn) {
            m_ref->LayerLine(layer, width, mine.color.data(), mine.priority.data());
            m_layerLinesLeftToReference[layer]++;
        } else if (m_check) {
            m_ref->LayerLine(layer, width, m_refColor.data(), m_refPriority.data());
            for (uint32 x = 0; x < width; x++) {
                const uint8 priority = m_refPriority[x];
                const bool same = mine.priority[x] == priority && (priority == 0 || ((mine.color[x] ^ m_refColor[x]) & 0xFFFFFF) == 0);
                m_layerPixelsDifferent[layer] += !same;
                if (!same && m_debugLeft) {
                    m_debugLeft--;
                    fprintf(stderr, "layer %u line %u x=%u: mine pri %u color %06X, ref pri %u color %06X\n", layer, line, x,
                            mine.priority[x], mine.color[x] & 0xFFFFFF, priority, m_refColor[x] & 0xFFFFFF);
                }
            }
        }
    }
    const LayerLine *layers = m_layer;
    const bool spriteWindow = regs2.spriteParams.useSpriteWindow;
    const auto normal = static_cast<uint8>(SpriteSpecial::Normal);
    for (uint32 x = 0; x < width; x++) {
        uint32 top = kBack, second = kBack;
        uint32 topPriority = 0, secondPriority = 0;
        if (state2.layerEnabled[kSprites] && m_sprite.special[x] == normal) {
            // (a shadow pixel is not shown itself: it darkens what is below)
            top = m_sprite.priority[x] ? static_cast<uint32>(kSprites) : top;
            topPriority = m_sprite.priority[x];
        }
        for (uint32 layer = kRBG0; layer <= 5u; layer++) {
            if (!state2.layerEnabled[layer]) {
                continue;
            }
            const uint8 priority = layers[layer].priority[x];
            if (priority > topPriority) { // (earlier layers win ties)
                second = top;
                secondPriority = topPriority;
                top = layer;
                topPriority = priority;
            } else if (priority > secondPriority) {
                second = layer;
                secondPriority = priority;
            }
        }
        auto colorOf = [&](uint32 layer) {
            return layer == kBack ? back : layer == kSprites ? Color888{.u32 = m_sprite.color[x]} : Color888{.u32 = layers[layer].color[x]};
        };
        Color888 color = colorOf(top);

        // Colour calculation: the pixel on top mixed with the one below it
        const bool calc = top == kSprites ? (m_sprite.calc[x] & 0x80) != 0 : top != kBack && (color.u32 & kCalcBit) != 0;
        if (calc) {
            // (with the line colour screen's, where the screen on top has that put in below it)
            const bool lineColor = top != kBack && calcParams.lineColorInsert[top];
            const Color888 below = lineColor ? Color888{.u32 = m_lineColor} : colorOf(second);
            if (calcParams.additive) {
                color.u32 = std::min<uint32>(color.r + below.r, 255) | (std::min<uint32>(color.g + below.g, 255) << 8) |
                            (std::min<uint32>(color.b + below.b, 255) << 16);
            } else {
                const uint32 of = calcParams.secondScreenRatio ? second : top;
                const uint32 ratio = calcParams.secondScreenRatio && lineColor ? calcParams.lineColorRatio
                                     : of == kSprites                          ? m_sprite.calc[x] & 0x1Fu
                                     : of == kBack                             ? calcParams.backRatio
                                                                               : m_calc.screens[of - kRBG0].ratio;
                const uint32 upper = 31 - ratio, lower = ratio + 1;
                color.u32 = ((color.r * upper + below.r * lower) >> 5) | (((color.g * upper + below.g * lower) >> 5) << 8) |
                            (((color.b * upper + below.b * lower) >> 5) << 16);
            }
        }

        // Sprite shadow: a shadow pixel of the sprite layer halves the brightness of the layer shown, if
        // that layer takes shadows
        const bool normalShadow = m_sprite.special[x] == static_cast<uint8>(SpriteSpecial::Shadow);
        const bool msbShadow = !spriteWindow && m_sprite.shadowOrWindow[x];
        if (normalShadow || msbShadow) {
            const bool takesShadow = top == kSprites  ? static_cast<bool>(m_sprite.shadowOrWindow[x])
                                     : top == kBack ? regs2.backScreenParams.shadowEnable
                                                            : regs2.bgParams[top - kRBG0].shadowEnable;
            if (takesShadow) {
                color.u32 = (color.u32 >> 1) & 0x7F7F7F7F;
            }
        }
        // Colour offset: an amount added to (or taken from) each channel of the layer shown, for fades
        if (regs2.colorOffsetEnable[top]) {
            const auto &offset = regs2.colorOffset[regs2.colorOffsetSelect[top]];
            if (offset.nonZero) {
                auto shift = [](uint32 channel, uint32 by) { return static_cast<uint32>(std::clamp<sint32>(static_cast<sint32>(channel) + bit::sign_extend<9>(by), 0, 255)); };
                color.u32 = shift(color.r, offset.r) | (shift(color.g, offset.g) << 8) | (shift(color.b, offset.b) << 16);
            }
        }
        out[x] = color.u32;
    }
}

void Renderer::EndFrame() {
    if (!m_compose) {
        return;
    }
    if (m_gpu) {
        m_frames++;
        if (m_drawingOnly) {
            m_frame.events.clear();
            m_frame.quads.clear();
            m_frame.vram.clear();
            return;
        }
        GpuEndFrame();
        return;
    }
    const uint32 width = m_width, height = m_height;
    m_frames++;
    if (m_check) {
        const uint32 *reference = m_ref->Picture();
        uint64_t different = 0;
        for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
            different += ((m_framebuffer[i] ^ reference[i]) & 0xFFFFFF) != 0;
        }
        m_pixelsDifferent += different;
        m_framesDifferent += different != 0;
        if (different && m_framesDifferent <= 8) {
            // (the first few differing frames: where, and what)
            size_t first = 0;
            while (((m_framebuffer[first] ^ reference[first]) & 0xFFFFFF) == 0) {
                first++;
            }
            fprintf(stderr, "video: frame %llu differs in %llu pixels (%ux%u), first at x=%zu y=%zu: %06X, reference %06X; display %d\n",
                    static_cast<unsigned long long>(m_frames), static_cast<unsigned long long>(different), width, height,
                    first % width, first / width, m_framebuffer[first] & 0xFFFFFF, reference[first] & 0xFFFFFF,
                    static_cast<int>(m_regs2.TVMD.DISP));
        }
    }
    for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
        m_framebuffer[i] |= 0xFF000000;
    }
    if (m_onFrame) {
        m_onFrame(m_framebuffer.data(), width, height);
    }
}

void Renderer::Report() const {
    if (!m_compose) {
        return;
    }
    if (!m_check) {
        fprintf(stderr, "video: %llu frames, the VDP1 drew %llu times\n", static_cast<unsigned long long>(m_frames),
                static_cast<unsigned long long>(m_drawings));
    }
    {
        static const char *const kLayer[6] = {"sprites", "RBG0", "NBG0", "NBG1", "NBG2", "NBG3"};
        for (uint32 i = 0; i < 6; i++) {
            if (m_calcPixels[i]) {
                fprintf(stderr, "video: %s: %llu pixels that asked to be mixed with what is below (colour calculation)\n", kLayer[i],
                        static_cast<unsigned long long>(m_calcPixels[i]));
            }
        }
    }
    if (m_gpu) {
        if (m_gpuPixels) {
            auto percent = [&](uint64_t n) { return 100.0 * static_cast<double>(n) / static_cast<double>(m_gpuPixels); };
            fprintf(stderr, "video: GPU's VDP1 framebuffer against the reference's, of the pixels either drew: %.2f%% the same, "
                            "%.2f%% close, %.2f%% different, %.2f%% drawn only here, %.2f%% only by the reference\n",
                    percent(m_gpuSame), percent(m_gpuClose), percent(m_gpuOther), percent(m_gpuOnlyHere), percent(m_gpuOnlyReference));
        }
        if (m_gpuNotDone) {
            fprintf(stderr, "video: %llu VDP1 commands in a drawing mode not done on the GPU (shadow, half transparency, MSB on)\n",
                    static_cast<unsigned long long>(m_gpuNotDone));
        }
        return;
    }
    if (!m_check) {
        // (nothing to compare with: only what was drawn without something it asked for)
        static const char *const kWhat[7] = {"sprites (framebuffer rotation)", "RBG0", "NBG0", "NBG1", "NBG2", "NBG3",
                                             "composition (colour calculation with a third screen, the line colour screen, blur or a window)"};
        for (uint32 i = 0; i < 7; i++) {
            if (m_approximateLines[i]) {
                fprintf(stderr, "video: %s: %llu lines drawn without something they ask for\n", kWhat[i],
                        static_cast<unsigned long long>(m_approximateLines[i]));
            }
        }
        return;
    }
    fprintf(stderr, "video: composition: %llu frames, %llu lines, %llu left to the reference (%.2f%%)\n",
            static_cast<unsigned long long>(m_frames), static_cast<unsigned long long>(m_lines),
            static_cast<unsigned long long>(m_linesLeftToReference),
            m_lines ? 100.0 * m_linesLeftToReference / m_lines : 0.0);
    fprintf(stderr, "video: sprite layer: %llu lines left to the reference\n",
            static_cast<unsigned long long>(m_spriteLinesLeftToReference));
    static const char *const kLayerNames[6] = {"sprites", "RBG0", "NBG0", "NBG1", "NBG2", "NBG3"};
    for (uint32 layer = 1; layer < 6; layer++) {
        if (m_layerLines[layer]) {
            fprintf(stderr, "video: %s: %llu lines, %llu left to the reference, %llu pixels differ from its\n", kLayerNames[layer],
                    static_cast<unsigned long long>(m_layerLines[layer]),
                    static_cast<unsigned long long>(m_layerLinesLeftToReference[layer]),
                    static_cast<unsigned long long>(m_layerPixelsDifferent[layer]));
        }
    }
    static const char *const kParts[7] = {"sprites (framebuffer rotation)", "RBG0", "NBG0", "NBG1", "NBG2", "NBG3",
                                          "composition (colour calculation)"};
    for (uint32 i = 0; i < 7; i++) {
        if (m_approximateLines[i]) {
            fprintf(stderr, "video: %s: %llu lines drawn without something they ask for\n", kParts[i],
                    static_cast<unsigned long long>(m_approximateLines[i]));
        }
    }
    if (m_check) {
        fprintf(stderr, "video: VDP1 framebuffer against the reference's: %llu of %llu frames differ, %llu bytes in all\n",
                static_cast<unsigned long long>(m_rasterFramesDifferent), static_cast<unsigned long long>(m_rasterFrames),
                static_cast<unsigned long long>(m_rasterBytesDifferent));
        fprintf(stderr, "video: sprite layer against the reference's: %llu pixels differ\n",
                static_cast<unsigned long long>(m_spritePixelsDifferent));
        fprintf(stderr, "video: against the reference: %llu frames differ, %llu pixels in all\n",
                static_cast<unsigned long long>(m_framesDifferent), static_cast<unsigned long long>(m_pixelsDifferent));
    }
}

} // namespace satrecomp::video

namespace satrecomp::video {

// A line's layers into the images a GPU backend puts together: per layer colour and priority, the sprite
// layer's window, the back screen's colour.
//
// An interlaced picture has twice the lines, and the hardware draws every other one each frame. Here the
// lines between are drawn too (as they would be drawn the frame after, if nothing moved), so that a moving
// background is whole in every frame instead of two half pictures a frame apart.
void Renderer::GpuLine(uint32 y) {
    const Vdp2Regs &regs2 = m_regs2;
    const size_t pixels = static_cast<size_t>(LineWidth()) * m_height;
    if (m_spriteWindowImage.size() != pixels) {
        for (auto &image : m_layerImage) {
            image.assign(pixels, 0);
        }
        m_spriteWindowImage.assign(pixels, 0);
    }
    m_backImage.resize(512 * 2); // (a row: the back screen's colour, the line colour screen's)
    m_lines++;
    if (regs2.TVMD.IsInterlaced() && !m_exclusive) {
        const uint32 row = (y << 1) | regs2.TVSTAT.ODD;
        if (m_bothFields) {
            GpuRow(row ^ 1, y, true);
        }
        GpuRow(row, y, false);
    } else {
        GpuRow(y, y, false);
    }
}

void Renderer::GpuRow(uint32 row, uint32 y, bool otherField) {
    const Vdp2Regs &regs2 = m_regs2;
    const Vdp2Regs &state2 = m_regs2;
    const uint32 width = LineWidth();
    if (row >= m_height || row >= 512) {
        return;
    }
    uint32 *out[5];
    for (uint32 i = 0; i < 5; i++) {
        out[i] = &m_layerImage[i][static_cast<size_t>(row) * width];
    }
    if (!regs2.TVMD.DISP) {
        // (display off: the border colour, or black)
        m_backImage[row * 2] = regs2.borderColorModeLatch ? (m_backColor & 0xFFFFFF) : 0;
        return;
    }
    m_backImage[row * 2] = m_backColor | 0xFF000000;
    m_backImage[row * 2 + 1] = m_lineColor | 0xFF000000;

    SpriteWindowLine(row);
    std::copy_n(m_spriteWindow.begin(), width, m_spriteWindowImage.begin() + static_cast<size_t>(row) * width);
    WindowLines(row);
    const bool rbg1 = regs2.bgEnabled[5];
    for (uint32 layer = 1; layer <= 5; layer++) {
        uint32 *line = out[layer - 1];
        if (layer == 1 && !otherField) {
            m_floorLines.resize(512 * 8);
            float *floor = &m_floorLines[(y & 511) * 8];
            std::fill_n(floor, 8, 0.0f);
            if (state2.layerEnabled[1]) {
                floor[4] = 2;
                if (m_gpuFloor && FloorLine(floor)) {
                    // (the backend draws this line of the rotation screen from the map itself)
                    m_layerLines[1]++;
                }
            }
        }
        // (debugging aid, SATRECOMP_HIDE_LAYERS=mask: bit 2 NBG0 .. bit 5 NBG3 not shown)
        static const uint32 hidden = getenv("SATRECOMP_HIDE_LAYERS") ? static_cast<uint32>(strtoul(getenv("SATRECOMP_HIDE_LAYERS"), nullptr, 0)) : 0;
        if (!state2.layerEnabled[layer] || (layer == 2 && rbg1) || (layer == 1 && m_floorLines[(y & 511) * 8 + 4] != 2) || ((hidden >> layer) & 1)) {
            std::fill_n(line, width, 0);
            continue;
        }
        if (layer == 1) {
            // (the rotation screen has one set of parameters per line of a field: the same line twice)
            RotationLine();
        } else if (otherField) {
            // The other field's line is half a line (of a field) above or below in the map
            const sint32 step = static_cast<sint32>(regs2.bgParams[layer - 1].scrollIncV);
            m_fetch[layer - 2].lastChar = 0xFFFFFFFF;
            NormalLine(layer - 2, (row & 1) ? step : -step);
            m_fetch[layer - 2].lastChar = 0xFFFFFFFF;
        } else {
            m_layerLines[layer]++;
            NormalLine(layer - 2);
        }
        if (layer >= 2 && m_between) {
            // (in-between pictures: where the row starts in the screen's map, for how far it has moved since
            // the frame before; a row drawn zoomed is left as not moved)
            const Scroll &scroll = m_scroll[layer - 2];
            const BGParams &bg = regs2.bgParams[layer - 1];
            RowStart &start = m_rowStart[(layer - 2) * 512 + row];
            start.x = scroll.fracX + bg.scrollAmountH;
            start.y = scroll.fracY + bg.scrollAmountV;
            start.on = scroll.incH == 0x100;
        }
        const LayerLine &mine = m_layer[layer];
        uint32 mixed = 0;
        for (uint32 x = 0; x < width; x++) {
            // (bit 31: the pixel is mixed with what is below it)
            const uint32 priority = mine.priority[x];
            const uint32 calc = priority ? (mine.color[x] & kCalcBit) << 7 : 0;
            line[x] = (mine.color[x] & 0xFFFFFF) | (priority << 24) | calc;
            mixed += calc >> 31;
        }
        if (!otherField) {
            m_calcPixels[layer] += mixed;
        }
        if (layer >= 2 && WideDots()) {
            SplitLine(layer - 2, row, line);
        }
    }
}

// Widescreen: a line of a scroll screen whose left and right parts belong at the picture's edges
void Renderer::SplitLine(uint32 layer, uint32 row, uint32 *line) const {
    const uint32 extra = WideDots(), width = LineWidth();
    if (!m_wideSplitsOn) {
        return;
    }
    for (const WideSplit &split : m_wideSplits) {
        if (split.layer != layer || row < split.rowFrom || row >= split.rowTo) {
            continue;
        }
        // (as drawn, the hardware picture's column x is at x + extra)
        for (uint32 x = 0; x < split.leftEnd; x++) {
            line[x] = line[x + extra];
        }
        std::fill(line + split.leftEnd, line + split.leftEnd + extra, 0u);
        for (uint32 x = width; x-- > split.rightStart + 2 * extra;) {
            line[x] = line[x - extra];
        }
        std::fill(line + split.rightStart + extra, line + split.rightStart + 2 * extra, 0u);
        return;
    }
}

void Renderer::GpuEndFrame() {
    const Vdp1Regs &regs1 = m_regs1;
    const Vdp2Regs &regs2 = m_regs2;
    const SpriteParams &params = regs2.spriteParams;
    Frame &frame = m_frame;
    if (m_spriteWindowImage.size() == static_cast<size_t>(LineWidth()) * m_height && m_onGpuFrame) {
        // The VDP1's framebuffer is narrower than a high resolution picture, and has a field's lines
        const bool exclusive = (regs2.TVMD.HRESOn & 0b100) != 0;
        const bool doubleWidth = !regs1.hdtvEnable && !regs1.pixel8Bits && (regs2.TVMD.HRESOn & 0b110) == 0b010;
        const bool interlaced = regs2.TVMD.IsInterlaced() && !m_exclusive;
        frame.spriteWidth = (m_width >> (doubleWidth || exclusive ? 1 : 0)) + 2 * WideExtra();
        frame.spriteHeight = m_height >> (interlaced ? 1 : 0);
        frame.width = LineWidth();
        // (only a scene with the 3D floor or the game's 3D view (Game::wideViewClip), or one the game says is wide,
        // is shown beyond the hardware's picture, and not one the game keeps to it)
        frame.blankSides = (m_regs2.layerEnabled[1] || m_wideScene || (m_wideViewClip > 0 && m_viewShown)) && !m_pillarbox
                               ? std::min(m_wideScene ? m_wideBlank << (m_width > 352 ? 1 : 0) : 0u, WideDots())
                               : WideDots();
        frame.height = m_height;
        frame.interlaced = interlaced;
        for (uint32 i = 0; i < 5; i++) {
            frame.layers[i] = m_layerImage[i].data();
        }
        frame.spriteWindow = m_spriteWindowImage.data();
        frame.back = m_backImage.data();
        m_colorImage.resize(2048);
        Colors(m_colorImage.data());
        frame.colors = m_colorImage.data();
        frame.spriteType = params.type;
        frame.spriteMixed = params.mixedFormat;
        frame.spriteWindowUsed = params.useSpriteWindow;
        frame.spriteWindowEnabled = params.spriteWindowEnabled;
        frame.spriteWindowInverted = params.spriteWindowInverted;
        frame.spritesEnabled = m_regs2.layerEnabled[0];
        frame.spriteColorOffset = params.colorDataOffset;
        for (uint32 i = 0; i < 8; i++) {
            frame.spritePriorities[i] = params.priorities[i];
        }
        frame.shadow[0] = false;
        for (uint32 i = 0; i < 5; i++) {
            frame.shadow[i + 1] = regs2.bgParams[i].shadowEnable;
        }
        frame.shadow[6] = regs2.backScreenParams.shadowEnable;
        frame.calc.additive = m_calc.additive;
        frame.calc.secondScreenRatio = m_calc.secondScreenRatio;
        frame.calc.sprites = params.colorCalcEnable;
        frame.calc.spriteCondition = m_calc.spriteCondition;
        frame.calc.spriteValue = m_calc.spriteValue;
        for (uint32 i = 0; i < 8; i++) {
            frame.calc.spriteRatios[i] = m_calc.spriteRatios[i];
        }
        for (uint32 i = 0; i < 5; i++) {
            frame.calc.ratios[i + 1] = m_calc.screens[i].ratio;
        }
        frame.calc.ratios[6] = m_calc.backRatio;
        frame.calc.lineColorRatio = m_calc.lineColorRatio;
        for (uint32 i = 0; i < 6; i++) {
            frame.calc.lineColor[i] = m_calc.lineColorInsert[i];
        }
        m_floorLines.resize(512 * 8);
        m_vram2Image.assign(m_mem.vram2, m_mem.vram2 + 0x80000);
        frame.floor.lines = m_floorLines.data();
        frame.floor.lineCount = frame.spriteHeight;
        frame.floor.dots = (m_width > 352 ? m_width >> 1 : m_width) + 2 * WideExtra();
        frame.floor.vram = m_vram2Image.data();
        FloorSettings(frame);
        for (uint32 i = 0; i < 7; i++) {
            const auto &offset = regs2.colorOffset[regs2.colorOffsetSelect[i]];
            const bool on = regs2.colorOffsetEnable[i] && offset.nonZero;
            frame.colorOffset[i][0] = on ? static_cast<int16_t>(bit::sign_extend<9>(offset.r)) : 0;
            frame.colorOffset[i][1] = on ? static_cast<int16_t>(bit::sign_extend<9>(offset.g)) : 0;
            frame.colorOffset[i][2] = on ? static_cast<int16_t>(bit::sign_extend<9>(offset.b)) : 0;
        }
        frame.between = m_between;
        frame.layerMotion = nullptr;
        if (m_between) {
            LayerMotion();
            frame.layerMotion = m_layerMotion.data();
        }
        m_onGpuFrame(frame);
    }
    frame.events.clear();
    frame.quads.clear();
    frame.vram.clear();
    frame.resetSprites = false;
}

// In-between pictures: how far each row of each scroll screen has moved since the frame before.
//
// Its map has moved under the picture by the difference of where the row starts in it (a map goes round every
// 2048 dots at most: the shorter way), so what the row shows has moved the other way. But a game may keep a
// small map and write it anew as it scrolls: every 8 or 16 dots the map is written one cell on and the scroll
// set a cell back, and then the difference says 14 dots one way when the picture went 2 the other. So the
// screen's own picture has the last word: where the difference does not carry the frame before's picture onto
// this one's, the movements a few cells either side of it are tried, and the one that does is taken. Where
// none does (the picture is another one), and for a movement further than kMotionMost, nothing has moved.
// The rows as they are now are the next frame's "before".
void Renderer::LayerMotion() {
    const uint32 width = LineWidth(), height = std::min<uint32>(m_height, 512);
    m_layerMotion.assign(static_cast<size_t>(m_height) * 30, 0.0f);
    for (uint32 layer = 0; layer < 4; layer++) {
        const std::vector<uint32> &image = m_layerImage[layer + 1];
        std::vector<uint32> &imageBefore = m_layerImageBefore[layer];
        const bool pictures = image.size() == static_cast<size_t>(width) * m_height && imageBefore.size() == image.size();
        // The rows by their difference: each lot of rows with one difference is a piece of picture that has
        // moved as one (a screen without line scroll: one lot)
        struct Lot {
            sint32 dx, dy;
            std::vector<uint16> rows;
            float motion[2];
            bool known; // (the motion is one found, not one given up on)
        };
        std::vector<Lot> lots;
        std::vector<sint16> lotOf(height, -1);
        for (uint32 row = 0; row < height; row++) {
            const RowStart &now = m_rowStart[layer * 512 + row];
            const RowStart &before = m_rowStartBefore[layer * 512 + row];
            if (!now.on || !before.on) {
                continue;
            }
            const sint32 dx = bit::sign_extend<19>(now.x - before.x), dy = bit::sign_extend<19>(now.y - before.y);
            size_t lot = 0;
            while (lot < lots.size() && (lots[lot].dx != dx || lots[lot].dy != dy)) {
                lot++;
            }
            if (lot == lots.size()) {
                if (lots.size() == 64) {
                    continue; // (more kinds of rows than is worth going into: these have not moved)
                }
                lots.push_back({dx, dy, {}, {0, 0}, false});
            }
            lots[lot].rows.push_back(static_cast<uint16>(row));
            lotOf[row] = static_cast<sint16>(lot);
        }
        for (size_t index = 0; index < lots.size(); index++) {
            Lot &lot = lots[index];
            const float dx = -static_cast<float>(lot.dx) / 256.0f, dy = -static_cast<float>(lot.dy) / 256.0f;
            const bool near = std::fabs(dx) <= kMotionMost && std::fabs(dy) <= kMotionMost;
            if (!pictures || index >= 8) {
                // (nothing to check it by, or too many lots to check each: the difference, if it is a movement)
                if (near) {
                    lot.motion[0] = dx;
                    lot.motion[1] = dy;
                    lot.known = true;
                }
                continue;
            }
            // How much of the lot's picture (some of its rows) a movement carries over from the frame before:
            // the dots that are as the dot they came from was, of those that came from inside the picture
            const auto carried = [&](float mx, float my) {
                const sint32 sx = static_cast<sint32>(std::lround(mx)), sy = static_cast<sint32>(std::lround(my));
                const size_t step = std::max<size_t>(lot.rows.size() / 8, 1);
                uint32 same = 0, all = 0;
                for (size_t i = step / 2; i < lot.rows.size(); i += step) {
                    const sint32 y = lot.rows[i], fromY = y - sy;
                    if (fromY < 0 || fromY >= static_cast<sint32>(height)) {
                        continue;
                    }
                    const uint32 *now = &image[static_cast<size_t>(y) * width];
                    const uint32 *before = &imageBefore[static_cast<size_t>(fromY) * width];
                    const sint32 first = std::max(sx, 0), last = static_cast<sint32>(width) + std::min(sx, 0);
                    for (sint32 x = first; x < last; x++) {
                        same += now[x] == before[x - sx];
                    }
                    all += static_cast<uint32>(std::max(last - first, 0));
                }
                return all ? static_cast<float>(same) / static_cast<float>(all) : -1.0f;
            };
            // (a difference of less than half a cell that carries the picture is the movement; a larger one is
            // tried against the others even so, for a picture that repeats every cell or two is carried as
            // well by the difference as by the movement)
            float best = near ? carried(dx, dy) : -1.0f;
            float bestX = dx, bestY = dy;
            if (best < 0.98f || std::fabs(dx) >= 4 || std::fabs(dy) >= 4) {
                for (int j = -4; j <= 4; j++) {
                    for (int i = -4; i <= 4; i++) {
                        const float mx = dx + static_cast<float>(i * 8), my = dy + static_cast<float>(j * 8);
                        if ((i == 0 && j == 0) || std::fabs(mx) > kMotionMost || std::fabs(my) > kMotionMost) {
                            continue;
                        }
                        // (of two that carry it as well, the smaller movement)
                        const float score = carried(mx, my);
                        if (score > best + 0.002f ||
                            (score > best - 0.002f && score >= 0 && std::fabs(mx) + std::fabs(my) < std::fabs(bestX) + std::fabs(bestY))) {
                            best = score;
                            bestX = mx;
                            bestY = my;
                        }
                    }
                }
            }
            if (best >= 0.5f) {
                lot.motion[0] = bestX;
                lot.motion[1] = bestY;
                lot.known = true;
            }
        }
        // Each row's movement goes to its last ones, and where those show a steady speed the row is shown on
        // the line of that speed (steady.h; rows that have moved alike are worked out once). A movement that is
        // not known, or not of whole dots (the game scrolls by parts of a dot itself), starts the row anew.
        const RowHistory *worked = nullptr;
        float workedOffset[2] = {};
        for (uint32 row = 0; row < height; row++) {
            RowHistory &history = m_rowHistory[layer * 512 + row];
            const Lot *lot = lotOf[row] >= 0 && lots[lotOf[row]].known ? &lots[lotOf[row]] : nullptr;
            const float was[2] = {history.offset[0], history.offset[1]};
            float moved[2] = {0, 0}, offset[2] = {0, 0};
            if (lot) {
                moved[0] = lot->motion[0];
                moved[1] = lot->motion[1];
            }
            if (!lot || moved[0] != std::round(moved[0]) || moved[1] != std::round(moved[1])) {
                history.count = 0;
            } else {
                const uint32 kept = std::min<uint32>(history.count, kSteadyMost - 2);
                memmove(history.dx + 1, history.dx, kept);
                memmove(history.dy + 1, history.dy, kept);
                history.dx[0] = static_cast<sint8>(moved[0]);
                history.dy[0] = static_cast<sint8>(moved[1]);
                history.count = static_cast<uint8>(kept + 1);
                if (worked && worked->count == history.count && !memcmp(worked->dx, history.dx, history.count) &&
                    !memcmp(worked->dy, history.dy, history.count)) {
                    offset[0] = workedOffset[0];
                    offset[1] = workedOffset[1];
                } else {
                    SteadySample xs[kSteadyMost], ys[kSteadyMost];
                    xs[0] = ys[0] = {0, 0};
                    for (uint32 i = 0; i < history.count; i++) {
                        xs[i + 1] = {xs[i].place - history.dx[i], static_cast<int32_t>(i + 1)};
                        ys[i + 1] = {ys[i].place - history.dy[i], static_cast<int32_t>(i + 1)};
                    }
                    offset[0] = workedOffset[0] = SteadyOffset(xs, history.count + 1);
                    offset[1] = workedOffset[1] = SteadyOffset(ys, history.count + 1);
                    worked = &history;
                }
            }
            history.offset[0] = offset[0];
            history.offset[1] = offset[1];
            float *out = &m_layerMotion[static_cast<size_t>(row) * 30 + (layer + 1) * 6];
            if (lot) {
                out[0] = moved[0] + offset[0] - was[0];
                out[1] = moved[1] + offset[1] - was[1];
                out[2] = moved[0];
                out[3] = moved[1];
                out[4] = offset[0];
                out[5] = offset[1];
            }
        }
        imageBefore = image;
    }
    m_rowStartBefore.swap(m_rowStart);
    for (RowStart &start : m_rowStart) {
        start.on = false;
    }
    // (SATRECOMP_MOTION_LOG=1: what was found to have moved, every frame. The scroll screens at the middle row:
    // the movement in whole dots, and as shown. Of the VDP1's quads: how many, how many things named, how many
    // quads moved and by how much as shown, and how many are of no named thing, with the box round those.)
    static const bool log = getenv("SATRECOMP_MOTION_LOG") != nullptr;
    if (log) {
        std::string line;
        char text[96];
        for (uint32 layer = 1; layer <= 4; layer++) {
            const float *row = &m_layerMotion[static_cast<size_t>(m_height / 2) * 30 + layer * 6];
            snprintf(text, sizeof(text), " %g,%g shown %.3f,%.3f%s", row[2], row[3], row[0], row[1], layer < 4 ? " |" : "");
            line += text;
        }
        size_t moved = 0;
        float least[2] = {0, 0}, most[2] = {0, 0};
        for (const Quad &quad : m_frame.quads) {
            moved += quad.motion[0] != 0 || quad.motion[1] != 0;
            for (int i = 0; i < 2; i++) {
                least[i] = std::min(least[i], quad.motion[i]);
                most[i] = std::max(most[i], quad.motion[i]);
            }
        }
        fprintf(stderr, "motion: NBG0..3%s; %zu quads, %zu things named, %zu quads moved (x %g to %g, y %g to %g), %u of no thing", line.c_str(),
                m_frame.quads.size(), m_seen.size(), moved, least[0], most[0], least[1], most[1], m_unnamed);
        if (m_unnamed) {
            fprintf(stderr, " (%g,%g to %g,%g)", m_unnamedBox[0], m_unnamedBox[1], m_unnamedBox[2], m_unnamedBox[3]);
        }
        fprintf(stderr, "\n");
    }
    m_unnamed = 0;
    m_unnamedBox[0] = m_unnamedBox[1] = 1e9f;
    m_unnamedBox[2] = m_unnamedBox[3] = -1e9f;
}

// A GPU backend's VDP1 framebuffer (the one on display, at the original resolution) against the reference's
void Renderer::CompareSprites(const uint16_t *words, uint32_t width, uint32_t height) {
    const uint8 *fb = m_mem.fb[m_displayFB];
    const uint32 pitch = m_regs1.fbSizeH;
    static const char *dump = getenv("SATRECOMP_GPU_DUMP"); // FRAME:PREFIX: both framebuffers of that frame, as raw 16-bit
    const bool dumping = dump && static_cast<uint64_t>(atoll(dump)) == m_frames && strchr(dump, ':');
    std::vector<uint16_t> reference;
    for (uint32 y = 0; y < height; y++) {
        for (uint32 x = 0; x < width; x++) {
            const uint32 at = ((y * pitch + x) * 2) & 0x3FFFE;
            const uint16_t theirs = static_cast<uint16_t>((fb[at] << 8) | fb[at + 1]);
            const uint16_t mine = words[y * width + x];
            if (dumping) {
                reference.push_back(theirs);
            }
            if (!mine && !theirs) {
                continue;
            }
            m_gpuPixels++;
            if (mine == theirs) {
                m_gpuSame++;
            } else if (!theirs) {
                m_gpuOnlyHere++;
            } else if (!mine) {
                m_gpuOnlyReference++;
            } else {
                // (close: RGB colours no more than 2 of 31 apart in any channel)
                bool close = (mine & 0x8000) && (theirs & 0x8000);
                for (int shift = 0; shift < 15 && close; shift += 5) {
                    close = std::abs(((mine >> shift) & 31) - ((theirs >> shift) & 31)) <= 2;
                }
                (close ? m_gpuClose : m_gpuOther)++;
            }
        }
    }
    if (dumping) {
        const std::string prefix = strchr(dump, ':') + 1;
        for (int i = 0; i < 2; i++) {
            if (FILE *f = fopen((prefix + (i ? "reference.raw" : "gpu.raw")).c_str(), "wb")) {
                fwrite(i ? reference.data() : words, 2, static_cast<size_t>(width) * height, f);
                fclose(f);
            }
        }
        fprintf(stderr, "video: frame %llu's VDP1 framebuffers written, %ux%u\n", static_cast<unsigned long long>(m_frames), width, height);
    }
}

} // namespace satrecomp::video
