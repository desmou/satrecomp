// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
#include "gpu.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace satrecomp::video {

namespace {
#include "shaders.inc"

    // The VDP1's framebuffers as drawn here: red, the 16-bit value the VDP1's framebuffer holds; green, with mesh
    // as transparency (Gpu::SetMeshBlend), a mesh polygon's value over it (0: none), which the picture shows
    // half and half with red. Without it green stays 0.
    constexpr SDL_GPUTextureFormat kSpriteFormat = SDL_GPU_TEXTUREFORMAT_R16G16_UINT;
    constexpr uint16_t kModeMesh = 0x0100; // (CMDPMOD)

    struct Vertex {
        float position[2];
        float ab[4], cd[4];
        float clip[4], clipOut[4];
        uint32_t tex[4];
        uint32_t gouraud[4];
    };

    struct ComposeUniforms {
        float size[4];
        int32_t sprite[4];
        int32_t priLow[4], priHigh[4];
        int32_t misc[4];
        float colorOffset[7][4];
        int32_t floor[4];       // lines of a field, dots a line, flags, priority
        int32_t floorMore[4];   // colour offset, more character number bits, more palette bits, access
        uint32_t floorPlanes[16];
        float between[4];       // of the way from the frame before: to go, done
        int32_t calc[4];        // colour calculation: flags, the sprites' condition and value, the back screen's ratio
        int32_t calcLayers[4];  // the ratios of NBG0..NBG3
        int32_t calcSprite[8];  // ... and the sprites' eight
        int32_t calcMore[4];    // RBG0's ratio
    };

    constexpr uint32_t kVramWidth = 1024, kVramHeight = 512;
} // namespace

SDL_GPUShader *Gpu::Shader(SDL_GPUShaderStage stage, const unsigned char *spirv, size_t spirvSize, const char *msl,
                           uint32_t samplers, uint32_t uniforms) {
    SDL_GPUShaderCreateInfo info{};
    info.stage = stage;
    info.num_samplers = samplers;
    info.num_uniform_buffers = uniforms;
    if (SDL_GetGPUShaderFormats(m_device) & SDL_GPU_SHADERFORMAT_MSL) {
        info.format = SDL_GPU_SHADERFORMAT_MSL;
        info.code = reinterpret_cast<const Uint8 *>(msl);
        info.code_size = strlen(msl);
        info.entrypoint = "main0";
    } else {
        info.format = SDL_GPU_SHADERFORMAT_SPIRV;
        info.code = spirv;
        info.code_size = spirvSize;
        info.entrypoint = "main";
    }
    SDL_GPUShader *shader = SDL_CreateGPUShader(m_device, &info);
    if (!shader) {
        fprintf(stderr, "video: shader: %s\n", SDL_GetError());
    }
    return shader;
}

SDL_GPUTexture *Gpu::Texture(SDL_GPUTextureFormat format, uint32_t width, uint32_t height, bool target) {
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = format;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (target ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0);
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    SDL_GPUTexture *texture = SDL_CreateGPUTexture(m_device, &info);
    if (!texture) {
        fprintf(stderr, "video: texture %ux%u: %s\n", width, height, SDL_GetError());
    }
    return texture;
}

void Gpu::Release(SDL_GPUTexture *&texture) {
    if (texture) {
        SDL_ReleaseGPUTexture(m_device, texture);
        texture = nullptr;
    }
}

#define SATRECOMP_SHADER(stage, name, samplers, uniforms) \
    Shader(stage, k_##name##_spirv, sizeof(k_##name##_spirv), k_##name##_msl, samplers, uniforms)

bool Gpu::Init(SDL_GPUDevice *device) {
    m_device = device;
    SDL_GPUShader *quadVertex = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_VERTEX, quad_vert, 0, 1);
    SDL_GPUShader *quadFragment = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_FRAGMENT, quad_frag, 1, 1);
    SDL_GPUShader *screenVertex = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_VERTEX, screen_vert, 0, 0);
    SDL_GPUShader *composeFragment = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_FRAGMENT, compose_frag, 16, 1);
    SDL_GPUShader *hudFragment = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_FRAGMENT, hud_frag, 1, 0);
    if (!quadVertex || !quadFragment || !screenVertex || !composeFragment) {
        return false;
    }
    if (hudFragment) {
        // The readout: a picture blended over the output by its alpha
        SDL_GPUColorTargetDescription target{};
        target.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        target.blend_state.enable_blend = true;
        target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = screenVertex;
        info.fragment_shader = hudFragment;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.enable_depth_clip = true; // (no depth clamping: CreateDevice)
        info.target_info.color_target_descriptions = &target;
        info.target_info.num_color_targets = 1;
        m_hudPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
        SDL_ReleaseGPUShader(m_device, hudFragment);
        SDL_GPUSamplerCreateInfo sampler{};
        sampler.min_filter = sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
        sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        m_linear = SDL_CreateGPUSampler(m_device, &sampler);
    }

    {
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(Vertex);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        const SDL_GPUVertexAttribute attributes[] = {
            {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Vertex, position)},
            {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, ab)},
            {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, cd)},
            {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, clip)},
            {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, clipOut)},
            {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, offsetof(Vertex, tex)},
            {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT4, offsetof(Vertex, gouraud)},
        };
        SDL_GPUColorTargetDescription target{};
        target.format = kSpriteFormat;
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = quadVertex;
        info.fragment_shader = quadFragment;
        info.vertex_input_state.vertex_buffer_descriptions = &buffer;
        info.vertex_input_state.num_vertex_buffers = 1;
        info.vertex_input_state.vertex_attributes = attributes;
        info.vertex_input_state.num_vertex_attributes = static_cast<Uint32>(SDL_arraysize(attributes));
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.enable_depth_clip = true; // (no depth clamping: CreateDevice)
        info.target_info.color_target_descriptions = &target;
        info.target_info.num_color_targets = 1;
        m_quadPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
        // (a mesh polygon with mesh as transparency: into green alone, what is under it left in red)
        target.blend_state.enable_color_write_mask = true;
        target.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_G;
        m_meshPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
    }
    {
        SDL_GPUColorTargetDescription target{};
        target.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = screenVertex;
        info.fragment_shader = composeFragment;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.enable_depth_clip = true; // (no depth clamping: CreateDevice)
        info.target_info.color_target_descriptions = &target;
        info.target_info.num_color_targets = 1;
        m_composePipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
    }
    SDL_ReleaseGPUShader(m_device, quadVertex);
    SDL_ReleaseGPUShader(m_device, quadFragment);
    SDL_ReleaseGPUShader(m_device, screenVertex);
    SDL_ReleaseGPUShader(m_device, composeFragment);
    if (!m_quadPipeline || !m_meshPipeline || !m_composePipeline) {
        fprintf(stderr, "video: pipeline: %s\n", SDL_GetError());
        return false;
    }

    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = sampler.address_mode_v = sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    m_nearest = SDL_CreateGPUSampler(m_device, &sampler);

    m_vram = Texture(SDL_GPU_TEXTUREFORMAT_R8_UINT, kVramWidth, kVramHeight, false);
    m_colors = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 2048, 1, false);
    m_back = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, 2, 512, false);
    m_vram2 = Texture(SDL_GPU_TEXTUREFORMAT_R8_UINT, kVramWidth, kVramHeight, false);
    m_floorLines = Texture(SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT, 2, 512, false);
    m_motion = Texture(SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT, 8, 512, false);
    return m_nearest && m_vram && m_colors && m_back && m_vram2 && m_floorLines && m_motion;
}

void Gpu::Shutdown() {
    if (!m_device) {
        return;
    }
    SDL_WaitForGPUIdle(m_device);
    for (auto *&texture : m_sprites) {
        Release(texture);
    }
    for (auto *&texture : m_keptSprites) {
        Release(texture);
    }
    for (auto *&texture : m_layers) {
        Release(texture);
    }
    for (auto *&texture : m_layersBefore) {
        Release(texture);
    }
    for (uint32_t i = 0; i < kMostBetween; i++) {
        Release(m_betweenSprites[i][0]);
        Release(m_betweenSprites[i][1]);
        Release(m_keptBetween[i][0]);
        Release(m_keptBetween[i][1]);
        Release(m_betweenOutput[i]);
    }
    Release(m_motion);
    Release(m_vram);
    Release(m_colors);
    Release(m_back);
    Release(m_window);
    Release(m_vram2);
    Release(m_floorLines);
    for (auto *&texture : m_betweenFloorLines) {
        Release(texture);
    }
    if (m_floorTransfer) {
        SDL_ReleaseGPUTransferBuffer(m_device, m_floorTransfer);
        m_floorTransfer = nullptr;
    }
    Release(m_output);
    Release(m_hud);
    Release(m_plain);
    Release(m_windowLayer);
    if (m_windowLayerPipeline) {
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_windowLayerPipeline);
        m_windowLayerPipeline = nullptr;
    }
    if (m_hudPipeline) {
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_hudPipeline);
        m_hudPipeline = nullptr;
    }
    if (m_linear) {
        SDL_ReleaseGPUSampler(m_device, m_linear);
        m_linear = nullptr;
    }
    if (m_vertices) {
        SDL_ReleaseGPUBuffer(m_device, m_vertices);
    }
    if (m_transfer) {
        SDL_ReleaseGPUTransferBuffer(m_device, m_transfer);
    }
    if (m_download) {
        SDL_ReleaseGPUTransferBuffer(m_device, m_download);
    }
    for (SDL_GPUTransferBuffer *&reading : m_readings) {
        if (reading) {
            SDL_ReleaseGPUTransferBuffer(m_device, reading);
            reading = nullptr;
        }
    }
    if (m_nearest) {
        SDL_ReleaseGPUSampler(m_device, m_nearest);
    }
    if (m_meshPipeline) {
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_meshPipeline);
    }
    if (m_quadPipeline) {
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_quadPipeline);
    }
    if (m_composePipeline) {
        SDL_ReleaseGPUGraphicsPipeline(m_device, m_composePipeline);
    }
    m_device = nullptr;
}

void Gpu::SetOutputSize(uint32_t width, uint32_t height) {
    m_wantedWidth = std::max<uint32_t>(width, 16);
    m_wantedHeight = std::max<uint32_t>(height, 16);
}

void Gpu::CopySprites(SDL_GPUTexture *const from[2], SDL_GPUTexture *const to[2]) {
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
    for (int i = 0; i < 2; i++) {
        SDL_GPUTextureLocation source{}, destination{};
        source.texture = from[i];
        destination.texture = to[i];
        SDL_CopyGPUTextureToTexture(pass, &source, &destination, m_spriteWidth * m_scale, m_spriteHeight * m_scale, 1, false);
    }
    SDL_EndGPUCopyPass(pass);
    SDL_SubmitGPUCommandBuffer(cmd);
}

void Gpu::KeepSprites() {
    if (!m_device || !m_sprites[0]) {
        return;
    }
    const bool resized = m_keptWidth != m_spriteWidth || m_keptHeight != m_spriteHeight || m_keptScale != m_scale;
    if (!m_keptSprites[0] || resized) {
        for (auto *&texture : m_keptSprites) {
            Release(texture);
            texture = Texture(kSpriteFormat, m_spriteWidth * m_scale, m_spriteHeight * m_scale, true);
        }
        if (!m_keptSprites[0] || !m_keptSprites[1]) {
            return;
        }
    }
    m_keptWidth = m_spriteWidth;
    m_keptHeight = m_spriteHeight;
    m_keptScale = m_scale;
    CopySprites(m_sprites, m_keptSprites);
    // (the in-between pictures' framebuffers too, which get all the VDP1 does)
    m_keptBetweenBack = m_betweenBack;
    m_keptBetweenShown = m_betweenShown;
    for (uint32_t i = 0; i < kMostBetween; i++) {
        m_keptBetweenHeld[i] = false;
        if (resized) { // (of another size: made again when next wanted)
            Release(m_keptBetween[i][0]);
            Release(m_keptBetween[i][1]);
        }
        if (!m_betweenSprites[i][0] || i >= std::max(m_betweenBack, m_betweenShown)) {
            continue;
        }
        for (auto *&texture : m_keptBetween[i]) {
            if (!texture) {
                texture = Texture(kSpriteFormat, m_spriteWidth * m_scale, m_spriteHeight * m_scale, true);
            }
        }
        if (m_keptBetween[i][0] && m_keptBetween[i][1]) {
            CopySprites(m_betweenSprites[i], m_keptBetween[i]);
            m_keptBetweenHeld[i] = true;
        }
    }
}

void Gpu::PutSpritesBack() {
    // (not when the frames run ahead changed the framebuffers' size: those are new, and what is drawn next
    // fills them)
    if (!m_device || !m_sprites[0] || !m_keptSprites[0] || m_keptWidth != m_spriteWidth || m_keptHeight != m_spriteHeight ||
        m_keptScale != m_scale) {
        return;
    }
    CopySprites(m_keptSprites, m_sprites);
    m_betweenBack = m_betweenShown = 0;
    for (uint32_t i = 0; i < kMostBetween; i++) {
        if (m_keptBetweenHeld[i] && m_betweenSprites[i][0]) {
            CopySprites(m_keptBetween[i], m_betweenSprites[i]);
            m_betweenBack = std::max(m_betweenBack, std::min(m_keptBetweenBack, i + 1));
            m_betweenShown = std::max(m_betweenShown, std::min(m_keptBetweenShown, i + 1));
        }
    }
}

// Textures and buffers of the sizes this frame needs
bool Gpu::Prepare(const Frame &frame) {
    // The VDP1's targets: enough resolution for the output (twice over, so edges can be smoothed), at most 8x
    uint32_t scale = m_fixedScale;
    if (scale == 0) {
        scale = (m_wantedHeight * 2 + frame.spriteHeight - 1) / frame.spriteHeight;
    }
    scale = std::clamp<uint32_t>(scale, 1, 8);
    if (!m_sprites[0] || frame.spriteWidth != m_spriteWidth || frame.spriteHeight != m_spriteHeight || scale != m_scale) {
        m_spriteWidth = frame.spriteWidth;
        m_spriteHeight = frame.spriteHeight;
        m_scale = scale;
        for (auto &pair : m_betweenSprites) { // (made again below, at this size, if wanted)
            Release(pair[0]);
            Release(pair[1]);
        }
        m_betweenBack = m_betweenShown = 0;
        m_drawnBack = m_drawnShown = 0;
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
        for (auto *&texture : m_sprites) {
            Release(texture);
            texture = Texture(kSpriteFormat, m_spriteWidth * scale, m_spriteHeight * scale, true);
            if (!texture) {
                return false;
            }
            SDL_GPUColorTargetInfo target{};
            target.texture = texture;
            target.load_op = SDL_GPU_LOADOP_CLEAR;
            target.store_op = SDL_GPU_STOREOP_STORE;
            SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
        }
        SDL_SubmitGPUCommandBuffer(cmd);
    }
    if (!m_layers[0] || frame.width != m_layerWidth || frame.height != m_layerHeight) {
        m_layerWidth = frame.width;
        m_layerHeight = frame.height;
        for (auto *&texture : m_layers) {
            Release(texture);
            texture = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, m_layerWidth, m_layerHeight, false);
        }
        for (auto *&texture : m_layersBefore) {
            Release(texture);
        }
        m_layersHeld = false;
        Release(m_window);
        m_window = Texture(SDL_GPU_TEXTUREFORMAT_R8_UNORM, m_layerWidth, m_layerHeight, false);
        if (!m_layers[4] || !m_window) {
            return false;
        }
    }
    if (!m_output || m_outputWidth != m_wantedWidth || m_outputHeight != m_wantedHeight) {
        Release(m_output);
        m_outputWidth = m_wantedWidth;
        m_outputHeight = m_wantedHeight;
        m_output = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, m_outputWidth, m_outputHeight, true);
        if (!m_output) {
            return false;
        }
        for (auto *&texture : m_betweenOutput) {
            Release(texture);
        }
    }
    // In-between pictures: what they need, of the sizes above (the game's own: a pair for each drawing, an output
    // for each shown before a frame's own picture)
    const uint32_t between = std::min(frame.between, kMostBetween);
    const uint32_t pairs = m_gameDrawn ? std::min(static_cast<uint32_t>(m_drawings.size()), kMostBetween) : between;
    const uint32_t outputs = m_gameDrawn ? m_drawnPerFrame : between;
    if (between && !m_layersBefore[0]) {
        for (auto *&texture : m_layersBefore) {
            texture = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, m_layerWidth, m_layerHeight, false);
            if (!texture) {
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < std::max(pairs, outputs); i++) {
        if (i < outputs && !m_betweenOutput[i]) {
            m_betweenOutput[i] = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, m_outputWidth, m_outputHeight, true);
        }
        if (i < pairs && !m_betweenSprites[i][0]) {
            SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
            for (auto *&texture : m_betweenSprites[i]) {
                texture = Texture(kSpriteFormat, m_spriteWidth * m_scale, m_spriteHeight * m_scale, true);
                if (!texture) {
                    SDL_SubmitGPUCommandBuffer(cmd);
                    return false;
                }
                SDL_GPUColorTargetInfo target{};
                target.texture = texture;
                target.load_op = SDL_GPU_LOADOP_CLEAR;
                target.store_op = SDL_GPU_STOREOP_STORE;
                SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
            }
            SDL_SubmitGPUCommandBuffer(cmd);
            m_betweenBack = std::min(m_betweenBack, i);
            m_betweenShown = std::min(m_betweenShown, i);
            m_drawnBack = std::min(m_drawnBack, i);
            m_drawnShown = std::min(m_drawnShown, i);
        }
        if (i < outputs && !m_betweenOutput[i]) {
            return false;
        }
    }
    return true;
}

void Gpu::Draw(const Frame &frame) {
    if (!m_device || !frame.width || !frame.height || !Prepare(frame)) {
        return;
    }
    m_hudApplied = false;
    if (frame.resetSprites) {
        SDL_GPUCommandBuffer *clear = SDL_AcquireGPUCommandBuffer(m_device);
        for (SDL_GPUTexture *texture : m_sprites) {
            SDL_GPUColorTargetInfo target{};
            target.texture = texture;
            target.load_op = SDL_GPU_LOADOP_CLEAR;
            target.store_op = SDL_GPU_STOREOP_STORE;
            SDL_EndGPURenderPass(SDL_BeginGPURenderPass(clear, &target, 1, nullptr));
        }
        SDL_SubmitGPUCommandBuffer(clear);
        m_drawnBack = m_drawnShown = 0; // (the pairs hold another moment's too)
        m_drawnBackPerFrame.clear();
        m_drawnShownPerFrame.clear();
        m_drawnBackAge = 0;
        m_floorBefore.clear();
    }
    // In-between pictures: `between` of them, each with a set of the quads of its own, moved; they can be made
    // when there are the layers of a frame before to go by
    const uint32_t between = std::min(frame.between, kMostBetween);
    const bool tween = between && m_layersHeld && frame.layerMotion;
    const uint32_t quadCount = static_cast<uint32_t>(frame.quads.size());
    const uint32_t layerBytes = frame.width * frame.height * 4;
    // ... or those the game drew itself, of the picture the VDP1 drew last (SetDrawings): a set of quads each,
    // after those (each with a pair of its own: as many as there are)
    std::vector<Drawing> drawings;
    std::vector<uint32_t> drawingsPerFrame = std::move(m_drawingsPerFrame);
    m_drawingsPerFrame.clear();
    if (m_gameDrawn) {
        drawings = std::move(m_drawings);
        for (uint32_t i = 0; i < drawings.size(); i++) {
            if (i >= kMostBetween || !m_betweenSprites[i][0]) {
                drawings.resize(i);
                break;
            }
        }
    }
    m_drawings.clear();
    std::vector<uint32_t> drawnFirst; // (where each drawing's quads start among the vertices, in quads)
    uint32_t allQuads = quadCount * (1 + between);
    for (const Drawing &drawing : drawings) {
        drawnFirst.push_back(allQuads);
        allQuads += static_cast<uint32_t>(drawing.quads.size());
    }
    const uint32_t vertexBytes = static_cast<uint32_t>(allQuads * 6 * sizeof(Vertex));
    const uint32_t vramBytes = kVramWidth * kVramHeight;
    const uint32_t backRows = std::min<uint32_t>(frame.height, 512);

    // Everything to upload goes through one transfer buffer: [vertices][VRAM snapshots][layers][window][back][colours]
    uint32_t offset = 0;
    auto reserve = [&](uint32_t size) {
        const uint32_t at = offset;
        offset += (size + 15) & ~15u;
        return at;
    };
    const uint32_t vertexAt = reserve(vertexBytes);
    std::vector<uint32_t> vramAt;
    for (size_t i = 0; i < frame.vram.size(); i++) {
        vramAt.push_back(reserve(vramBytes));
    }
    std::vector<uint32_t> drawnVramAt;
    for (size_t i = 0; i < drawings.size(); i++) {
        drawnVramAt.push_back(reserve(vramBytes));
    }
    uint32_t layerAt[5];
    for (uint32_t &at : layerAt) {
        at = reserve(layerBytes);
    }
    const uint32_t windowAt = reserve(frame.width * frame.height);
    const uint32_t backAt = reserve(512 * 2 * 4);
    const uint32_t colorsAt = reserve(2048 * 4);
    const uint32_t vram2At = reserve(vramBytes);
    const uint32_t floorAt = reserve(512 * 8 * sizeof(float));
    const uint32_t motionAt = reserve(512 * 32 * sizeof(float));
    if (offset > m_transferCapacity) {
        if (m_transfer) {
            SDL_ReleaseGPUTransferBuffer(m_device, m_transfer);
        }
        m_transferCapacity = offset + offset / 2;
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        info.size = m_transferCapacity;
        m_transfer = SDL_CreateGPUTransferBuffer(m_device, &info);
    }
    if (vertexBytes > m_vertexCapacity) {
        if (m_vertices) {
            SDL_ReleaseGPUBuffer(m_device, m_vertices);
        }
        m_vertexCapacity = std::max<uint32_t>(vertexBytes * 2, 1024 * 6 * sizeof(Vertex));
        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        info.size = m_vertexCapacity;
        m_vertices = SDL_CreateGPUBuffer(m_device, &info);
    }
    auto *bytes = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(m_device, m_transfer, true));
    if (!bytes) {
        return;
    }

    // Each quad as the rectangle around it (two triangles), no further than its clipping rectangle. Then the
    // quads again for each in-between picture, with that much of their motion still to go.
    auto *vertex = reinterpret_cast<Vertex *>(bytes + vertexAt);
    std::vector<uint8_t> mesh; // (each quad's, in the same order: whether it is drawn as mesh)
    const auto vertices = [&](const Quad &original, float toGo) {
        mesh.push_back((original.mode & kModeMesh) != 0 && (original.flags & kQuadErase) == 0);
        {
            Quad quad = original;
            for (auto &corner : quad.corner) {
                corner[0] += quad.offset[0] - toGo * quad.motion[0];
                corner[1] += quad.offset[1] - toGo * quad.motion[1];
            }
            float x0 = quad.corner[0][0], x1 = x0, y0 = quad.corner[0][1], y1 = y0;
            for (int i = 1; i < 4; i++) {
                x0 = std::min(x0, quad.corner[i][0]);
                x1 = std::max(x1, quad.corner[i][0]);
                y0 = std::min(y0, quad.corner[i][1]);
                y1 = std::max(y1, quad.corner[i][1]);
            }
            x0 = std::max(x0, quad.clip[0]);
            y0 = std::max(y0, quad.clip[1]);
            x1 = std::max(x0, std::min(x1, quad.clip[2]));
            y1 = std::max(y0, std::min(y1, quad.clip[3]));
            Vertex v{};
            memcpy(v.ab, quad.corner[0], sizeof(float) * 4);
            memcpy(v.cd, quad.corner[2], sizeof(float) * 4);
            memcpy(v.clip, quad.clip, sizeof(v.clip));
            memcpy(v.clipOut, quad.clipOut, sizeof(v.clipOut));
            v.tex[0] = quad.texture;
            v.tex[1] = quad.width | (static_cast<uint32_t>(quad.height) << 10) | (static_cast<uint32_t>(quad.lines) << 18);
            v.tex[2] = quad.mode | (static_cast<uint32_t>(quad.flags) << 16);
            v.tex[3] = quad.color;
            for (int i = 0; i < 4; i++) {
                v.gouraud[i] = quad.gouraud[i];
            }
            const float rect[6][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
            for (const auto &corner : rect) {
                v.position[0] = corner[0];
                v.position[1] = corner[1];
                *vertex++ = v;
            }
        }
    };
    for (uint32_t set = 0; set <= between; set++) {
        const float toGo = set == 0 ? 0.0f : 1.0f - static_cast<float>(set) / static_cast<float>(between + 1);
        for (const Quad &original : frame.quads) {
            vertices(original, toGo);
        }
    }
    for (const Drawing &drawing : drawings) {
        for (const Quad &quad : drawing.quads) {
            vertices(quad, 0.0f);
        }
    }
    for (size_t i = 0; i < frame.vram.size(); i++) {
        memcpy(bytes + vramAt[i], frame.vram[i].data(), std::min<size_t>(vramBytes, frame.vram[i].size()));
    }
    for (size_t i = 0; i < drawings.size(); i++) {
        memcpy(bytes + drawnVramAt[i], drawings[i].vram.data(), std::min<size_t>(vramBytes, drawings[i].vram.size()));
    }
    for (int i = 0; i < 5; i++) {
        memcpy(bytes + layerAt[i], frame.layers[i], layerBytes);
    }
    for (uint32_t i = 0; i < frame.width * frame.height; i++) {
        bytes[windowAt + i] = frame.spriteWindow[i] ? 255 : 0;
    }
    memcpy(bytes + backAt, frame.back, backRows * 2 * 4);
    memcpy(bytes + colorsAt, frame.colors, 2048 * 4);
    memcpy(bytes + vram2At, frame.floor.vram, vramBytes);
    memcpy(bytes + floorAt, frame.floor.lines, 512 * 8 * sizeof(float));
    {
        // (per row 8 texels: for NBG0..NBG3 the movement as shown and in whole dots, then for each how far
        // from its picture's place it is shown)
        auto *rows = reinterpret_cast<float *>(bytes + motionAt);
        std::fill_n(rows, 512 * 32, 0.0f);
        for (uint32_t row = 0; tween && row < std::min<uint32_t>(frame.height, 512); row++) {
            for (uint32_t screen = 0; screen < 4; screen++) {
                const float *from = frame.layerMotion + static_cast<size_t>(row) * 30 + (screen + 1) * 6;
                memcpy(rows + row * 32 + screen * 4, from, 4 * sizeof(float));
                memcpy(rows + row * 32 + (4 + screen) * 4, from + 4, 2 * sizeof(float));
            }
        }
    }
    SDL_UnmapGPUTransferBuffer(m_device, m_transfer);
    // (the layers as they are become those of the frame before)
    if (tween) {
        for (int i = 0; i < 5; i++) {
            std::swap(m_layers[i], m_layersBefore[i]);
        }
    }
    m_layersHeld = true;

    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    auto uploadTexture = [&](SDL_GPUCopyPass *pass, SDL_GPUTexture *texture, uint32_t at, uint32_t width, uint32_t height) {
        SDL_GPUTextureTransferInfo source{};
        source.transfer_buffer = m_transfer;
        source.offset = at;
        source.pixels_per_row = width;
        source.rows_per_layer = height;
        SDL_GPUTextureRegion region{};
        region.texture = texture;
        region.w = width;
        region.h = height;
        region.d = 1;
        SDL_UploadToGPUTexture(pass, &source, &region, true);
    };
    {
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
        if (vertexBytes) {
            SDL_GPUTransferBufferLocation source{m_transfer, vertexAt};
            SDL_GPUBufferRegion region{m_vertices, 0, vertexBytes};
            SDL_UploadToGPUBuffer(pass, &source, &region, true);
        }
        for (int i = 0; i < 5; i++) {
            uploadTexture(pass, m_layers[i], layerAt[i], frame.width, frame.height);
        }
        uploadTexture(pass, m_window, windowAt, frame.width, frame.height);
        uploadTexture(pass, m_back, backAt, 2, 512);
        uploadTexture(pass, m_colors, colorsAt, 2048, 1);
        uploadTexture(pass, m_vram2, vram2At, kVramWidth, kVramHeight);
        uploadTexture(pass, m_floorLines, floorAt, 2, 512);
        uploadTexture(pass, m_motion, motionAt, 8, 512);
        SDL_EndGPUCopyPass(pass);
    }

    // The VDP1's work, in the order it happened
    const float vertexUniforms[4] = {static_cast<float>(m_spriteWidth), static_cast<float>(m_spriteHeight), 0, 0};
    const float fragmentUniforms[4] = {static_cast<float>(m_scale), m_meshBlend ? 1.0f : 0.0f, 0, 0};
    // (the in-between pictures' framebuffers get all of it too, from their sets of the quads; with none
    // wanted they are left, and no longer hold what the VDP1's own do)
    const auto drawQuads = [&](SDL_GPUTexture *texture, uint32_t first, uint32_t count) {
        SDL_GPUColorTargetInfo target{};
        target.texture = texture;
        target.load_op = SDL_GPU_LOADOP_LOAD;
        target.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
        // (with mesh as transparency, the quads in runs of mesh and not, each with its pipeline, in order)
        for (uint32_t at = first, end = first + count; at < end;) {
            const bool meshRun = m_meshBlend && mesh[at];
            uint32_t to = at + 1;
            while (to < end && m_meshBlend && mesh[to] == mesh[at]) {
                to++;
            }
            if (!m_meshBlend) {
                to = end;
            }
            SDL_BindGPUGraphicsPipeline(pass, meshRun ? m_meshPipeline : m_quadPipeline);
            const SDL_GPUBufferBinding binding{m_vertices, 0};
            SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
            const SDL_GPUTextureSamplerBinding sampler{m_vram, m_nearest};
            SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
            SDL_PushGPUVertexUniformData(cmd, 0, vertexUniforms, sizeof(vertexUniforms));
            SDL_PushGPUFragmentUniformData(cmd, 0, fragmentUniforms, sizeof(fragmentUniforms));
            SDL_DrawGPUPrimitives(pass, (to - at) * 6, 1, at * 6, 0);
            at = to;
        }
        SDL_EndGPURenderPass(pass);
    };
    // (the pictures the game drew itself: each in its pair's back framebuffer, before anything else of the frame
    // as the swap that shows the VDP1's picture is still to come)
    for (uint32_t i = 0; i < drawings.size(); i++) {
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
        uploadTexture(pass, m_vram, drawnVramAt[i], kVramWidth, kVramHeight);
        SDL_EndGPUCopyPass(pass);
        drawQuads(m_betweenSprites[i][1], drawnFirst[i], static_cast<uint32_t>(drawings[i].quads.size()));
    }
    if (!drawings.empty()) {
        m_drawnBack = static_cast<uint32_t>(drawings.size()); // (none: what the swap left, none)
        for (uint32_t i = 0; i < drawings.size(); i++) {
            m_backFraction[i] = drawings[i].fraction;
        }
        m_drawnBackPerFrame = std::move(drawingsPerFrame);
        m_drawnBackAge = 1;
    } else if (m_drawnBackAge) {
        m_drawnBackAge++;
    }
    bool swapped = false;
    for (const Vdp1Event &event : frame.events) {
        if (event.kind == Vdp1Event::Kind::Swap) {
            std::swap(m_sprites[0], m_sprites[1]);
            for (auto &pair : m_betweenSprites) {
                std::swap(pair[0], pair[1]);
            }
            m_betweenShown = m_betweenBack;
            m_drawnShown = m_drawnBack;
            std::copy(std::begin(m_backFraction), std::end(m_backFraction), std::begin(m_shownFraction));
            m_drawnBack = 0;
            m_drawnShownPerFrame = std::move(m_drawnBackPerFrame);
            m_drawnBackPerFrame.clear();
            if (m_drawnBackAge) {
                m_drawnSwapDelay = m_drawnBackAge;
                m_drawnBackAge = 0;
            }
            m_drawnFrames = 0;
            m_floorFrom = m_floorBefore; // (SetBetweenFloor: the floor of the frame before, the picture before's)
            m_ownPending = true;
            swapped = true;
            continue;
        }
        const bool erase = event.kind == Vdp1Event::Kind::Erase;
        if (!erase) {
            SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
            uploadTexture(pass, m_vram, vramAt[event.vram], kVramWidth, kVramHeight);
            SDL_EndGPUCopyPass(pass);
            m_betweenBack = between;
        }
        if (event.quadCount) {
            for (uint32_t set = 0; set <= between; set++) {
                drawQuads(set == 0 ? m_sprites[erase ? 0 : 1] : m_betweenSprites[set - 1][erase ? 0 : 1], set * quadCount + event.firstQuad,
                          event.quadCount);
            }
        }
        if (!m_gameDrawn) {
            continue;
        }
        // (the pictures the game drew itself: an erase in every pair there is)
        if (erase && event.quadCount) {
            for (uint32_t i = 0; i < kMostBetween && m_betweenSprites[i][0]; i++) {
                drawQuads(m_betweenSprites[i][0], event.firstQuad, event.quadCount);
            }
        }
    }
    if (!swapped && m_drawnFrames < 1000) {
        m_drawnFrames++;
    }
    // (Those the game drew itself: which of the drawings on display each of this frame's pictures shows. At a rate's
    // ticks: as many as this frame's ticks, the next of the drawings, none after them, and the frame's own picture
    // the VDP1's; otherwise `m_drawnPerFrame` a frame, then the next.)
    uint32_t drawnFrom = 0, drawnMade = m_drawnPerFrame;
    if (m_drawnByTicks) {
        drawnMade = 0;
        if (m_drawnFrames < m_drawnShownPerFrame.size()) {
            drawnMade = std::min(m_drawnShownPerFrame[m_drawnFrames], m_drawnPerFrame);
            for (uint32_t i = 0; i < m_drawnFrames; i++) {
                drawnFrom += m_drawnShownPerFrame[i];
            }
        }
    }
    auto drawnOf = [&](uint32_t picture) -> uint32_t { // (UINT32_MAX: none, the VDP1's own picture)
        if (m_drawnByTicks && picture == drawnMade) {
            return UINT32_MAX;
        }
        return m_drawnByTicks ? drawnFrom + picture : m_drawnFrames * (m_drawnPerFrame + 1) + picture;
    };
    // (SetBetweenFloor: the lines each picture of the frame that shows a drawing of the game's is drawn with)
    SDL_GPUTexture *floorOf[kMostBetween + 1] = {};
    const uint32_t floorFloats = 512 * 8;
    if (m_gameDrawn && m_betweenFloor && frame.floor.lines && m_floorFrom.size() == floorFloats) {
        const uint32_t floorBytes = floorFloats * sizeof(float);
        if (!m_floorTransfer) {
            SDL_GPUTransferBufferCreateInfo info{};
            info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            info.size = floorBytes * (kMostBetween + 1);
            m_floorTransfer = SDL_CreateGPUTransferBuffer(m_device, &info);
        }
        auto *lines = m_floorTransfer ? static_cast<float *>(SDL_MapGPUTransferBuffer(m_device, m_floorTransfer, true)) : nullptr;
        if (lines) {
            for (uint32_t picture = 0; picture <= drawnMade; picture++) {
                const uint32_t drawn = drawnOf(picture);
                if (drawn >= m_drawnShown || drawn >= kMostBetween) {
                    continue;
                }
                if (!m_betweenFloorLines[picture]) {
                    m_betweenFloorLines[picture] = Texture(SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT, 2, 512, false);
                    if (!m_betweenFloorLines[picture]) {
                        continue;
                    }
                }
                const float done = m_shownFraction[drawn];
                float *out = lines + picture * floorFloats;
                for (uint32_t line = 0; line < 512; line++) {
                    const float *now = frame.floor.lines + line * 8, *from = m_floorFrom.data() + line * 8;
                    float *to = out + line * 8;
                    std::copy_n(now, 8, to);
                    if (now[4] == 1.0f && from[4] == 1.0f) {
                        for (int i = 0; i < 4; i++) {
                            to[i] = from[i] + (now[i] - from[i]) * done;
                        }
                    }
                }
                floorOf[picture] = m_betweenFloorLines[picture];
            }
            SDL_UnmapGPUTransferBuffer(m_device, m_floorTransfer);
            SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
            for (uint32_t picture = 0; picture <= drawnMade; picture++) {
                if (floorOf[picture]) {
                    SDL_GPUTextureTransferInfo source{};
                    source.transfer_buffer = m_floorTransfer;
                    source.offset = picture * floorBytes;
                    source.pixels_per_row = 2;
                    source.rows_per_layer = 512;
                    SDL_GPUTextureRegion region{};
                    region.texture = floorOf[picture];
                    region.w = 2;
                    region.h = 512;
                    region.d = 1;
                    SDL_UploadToGPUTexture(pass, &source, &region, true);
                }
            }
            SDL_EndGPUCopyPass(pass);
        }
    }
    if (m_betweenFloor && frame.floor.lines) {
        m_floorBefore.assign(frame.floor.lines, frame.floor.lines + floorFloats);
    }

    // The picture
    {
        ComposeUniforms uniforms{};
        uniforms.size[0] = static_cast<float>(frame.width);
        uniforms.size[1] = static_cast<float>(frame.height);
        uniforms.size[2] = static_cast<float>(m_spriteWidth * m_scale);
        uniforms.size[3] = static_cast<float>(m_spriteHeight * m_scale);
        uniforms.sprite[0] = static_cast<int32_t>(frame.spriteType);
        uniforms.sprite[1] = frame.spriteMixed;
        uniforms.sprite[2] = (frame.spriteWindowUsed ? 1 : 0) | (frame.spriteWindowEnabled ? 2 : 0) |
                             (frame.spriteWindowInverted ? 4 : 0) | (frame.spritesEnabled ? 8 : 0);
        uniforms.sprite[3] = static_cast<int32_t>(frame.spriteColorOffset);
        for (int i = 0; i < 4; i++) {
            uniforms.priLow[i] = frame.spritePriorities[i];
            uniforms.priHigh[i] = frame.spritePriorities[i + 4];
        }
        for (int i = 0; i < 7; i++) {
            uniforms.misc[0] |= frame.shadow[i] ? 1 << i : 0;
        }
        for (int i = 0; i < 7; i++) {
            for (int c = 0; c < 3; c++) {
                uniforms.colorOffset[i][c] = frame.colorOffset[i][c] / 255.0f;
            }
        }
        const Frame::Floor &floor = frame.floor;
        uniforms.floor[0] = static_cast<int32_t>(floor.lineCount);
        uniforms.floor[1] = static_cast<int32_t>(floor.dots);
        uniforms.floor[2] = (floor.fourCell ? 1 : 0) | (floor.twoWord ? 2 : 0) | (floor.extended ? 4 : 0) | (floor.colors256 ? 8 : 0) |
                            (floor.transparency ? 16 : 0) | (floor.priorityPerCharacter ? 32 : 0) | (floor.specialPriority ? 64 : 0) |
                            (floor.over << 8) | (floor.pageShiftH << 12) | (floor.pageShiftV << 13) | (floor.calcAll ? 1 << 16 : 0) |
                            (floor.calcPerCharacter ? 1 << 17 : 0) | (floor.specialColorCalc ? 1 << 18 : 0);
        uniforms.calc[0] = (frame.calc.additive ? 1 : 0) | (frame.calc.secondScreenRatio ? 2 : 0) | (frame.calc.sprites ? 4 : 0);
        uniforms.calc[1] = frame.calc.spriteCondition;
        uniforms.calc[2] = frame.calc.spriteValue;
        uniforms.calc[3] = frame.calc.ratios[6];
        for (int i = 0; i < 4; i++) {
            uniforms.calcLayers[i] = frame.calc.ratios[2 + i];
        }
        for (int i = 0; i < 8; i++) {
            uniforms.calcSprite[i] = frame.calc.spriteRatios[i];
        }
        uniforms.calcMore[0] = frame.calc.ratios[1];
        for (int i = 0; i < 6; i++) {
            uniforms.calcMore[1] |= frame.calc.lineColor[i] ? 1 << i : 0;
        }
        uniforms.calcMore[2] = frame.calc.lineColorRatio;
        uniforms.floor[3] = floor.priority;
        uniforms.floorMore[0] = static_cast<int32_t>(floor.colorOffset);
        uniforms.floorMore[1] = static_cast<int32_t>(floor.moreNumber);
        uniforms.floorMore[2] = static_cast<int32_t>(floor.morePalette);
        uniforms.floorMore[3] = floor.access;
        memcpy(uniforms.floorPlanes, floor.planes, sizeof(uniforms.floorPlanes));
        // (several samples a pixel when the VDP1's target has more pixels than the output shows)
        const uint32_t samples = std::clamp<uint32_t>((m_spriteHeight * m_scale + m_outputHeight / 2) / m_outputHeight, 1, 4);
        uniforms.misc[1] = static_cast<int32_t>(samples);
        uniforms.misc[2] = static_cast<int32_t>(frame.blankSides);

        // The in-between pictures, then the frame's own. An in-between picture has the sprite layer from its
        // own framebuffer if that holds what the VDP1's does and came on display this frame: a framebuffer
        // that stays on display has not moved.
        // (Those the game drew itself: the frame's pictures are the next of those on display, after the last the
        // VDP1's own; nothing else of them has moved.)
        // (at a rate's ticks: as many as this frame's ticks, the next of the drawings; none after them: drawnOf)
        m_betweenMade = m_gameDrawn ? drawnMade : tween ? between : 0;
        for (uint32_t picture = 0; picture <= m_betweenMade; picture++) {
            const bool own = picture == m_betweenMade;
            const float done = own || m_gameDrawn ? 1.0f : static_cast<float>(picture + 1) / static_cast<float>(between + 1);
            uniforms.between[0] = 1.0f - done;
            uniforms.between[1] = done;
            SDL_GPUTexture *sprites = !own && swapped && picture < m_betweenShown ? m_betweenSprites[picture][0] : m_sprites[0];
            // (a new picture: one in between, or the first to show the VDP1's picture since the swap)
            bool fresh = !own;
            if (m_gameDrawn && drawnOf(picture) != UINT32_MAX) { // (at the ticks, the frame's own picture is the VDP1's)
                const uint32_t drawn = drawnOf(picture);
                sprites = drawn < m_drawnShown ? m_betweenSprites[drawn][0] : m_sprites[0];
                fresh = drawn < m_drawnShown;
            }
            if (sprites == m_sprites[0] && (own || m_gameDrawn)) {
                fresh = m_ownPending;
                m_ownPending = false;
            }
            if (own) {
                m_ownNew = fresh;
            } else {
                m_betweenNew[picture] = fresh;
                m_betweenHud[picture] = false;
            }
            // (the scroll screens of the frame before: NBG0..NBG3)
            SDL_GPUTexture *const *before = m_layersBefore[0] ? m_layersBefore : m_layers;
            SDL_GPUColorTargetInfo target{};
            target.texture = own ? m_output : m_betweenOutput[picture];
            target.load_op = SDL_GPU_LOADOP_DONT_CARE;
            target.store_op = SDL_GPU_STOREOP_STORE;
            SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
            SDL_BindGPUGraphicsPipeline(pass, m_composePipeline);
            const SDL_GPUTextureSamplerBinding samplers[16] = {
                {sprites, m_nearest},     {m_colors, m_nearest},    {m_layers[0], m_nearest},  {m_layers[1], m_nearest},
                {m_layers[2], m_nearest}, {m_layers[3], m_nearest}, {m_layers[4], m_nearest},  {m_window, m_nearest},
                {m_back, m_nearest},      {m_vram2, m_nearest},     {floorOf[picture] ? floorOf[picture] : m_floorLines, m_nearest}, {before[1], m_nearest},
                {before[2], m_nearest},   {before[3], m_nearest},   {before[4], m_nearest},    {m_motion, m_nearest},
            };
            SDL_BindGPUFragmentSamplers(pass, 0, samplers, 16);
            SDL_PushGPUFragmentUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
            SDL_EndGPURenderPass(pass);
        }
    }
    SDL_SubmitGPUCommandBuffer(cmd);
}

bool Gpu::Download(SDL_GPUTexture *texture, uint32_t width, uint32_t height, uint32_t bytesPerPixel, void *out) {
    const uint32_t size = width * height * bytesPerPixel;
    if (size > m_downloadCapacity) {
        if (m_download) {
            SDL_ReleaseGPUTransferBuffer(m_device, m_download);
        }
        m_downloadCapacity = size;
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        info.size = size;
        m_download = SDL_CreateGPUTransferBuffer(m_device, &info);
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion region{};
    region.texture = texture;
    region.w = width;
    region.h = height;
    region.d = 1;
    SDL_GPUTextureTransferInfo destination{};
    destination.transfer_buffer = m_download;
    destination.pixels_per_row = width;
    destination.rows_per_layer = height;
    SDL_DownloadFromGPUTexture(pass, &region, &destination);
    SDL_EndGPUCopyPass(pass);
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (!fence) {
        return false;
    }
    SDL_WaitForGPUFences(m_device, true, &fence, 1);
    SDL_ReleaseGPUFence(m_device, fence);
    const void *data = SDL_MapGPUTransferBuffer(m_device, m_download, false);
    if (!data) {
        return false;
    }
    memcpy(out, data, size);
    SDL_UnmapGPUTransferBuffer(m_device, m_download);
    return true;
}

bool Gpu::ReadBetween(uint32_t index, std::vector<uint32_t> &pixels) {
    if (index >= m_betweenMade || !m_betweenOutput[index]) {
        return false;
    }
    pixels.resize(static_cast<size_t>(m_outputWidth) * m_outputHeight);
    return Download(m_betweenOutput[index], m_outputWidth, m_outputHeight, 4, pixels.data());
}

bool Gpu::Read(std::vector<uint32_t> &pixels) {
    if (!m_output) {
        return false;
    }
    pixels.resize(static_cast<size_t>(m_outputWidth) * m_outputHeight);
    return Download(m_output, m_outputWidth, m_outputHeight, 4, pixels.data());
}

bool Gpu::ReadSprites(std::vector<uint16_t> &words, uint32_t &width, uint32_t &height) {
    if (!m_sprites[0]) {
        return false;
    }
    width = m_spriteWidth * m_scale;
    height = m_spriteHeight * m_scale;
    std::vector<uint32_t> both(static_cast<size_t>(width) * height);
    if (!Download(m_sprites[0], width, height, 4, both.data())) {
        return false;
    }
    words.resize(both.size());
    for (size_t i = 0; i < both.size(); i++) {
        words[i] = static_cast<uint16_t>(both[i]); // (red: what the VDP1's framebuffer holds)
    }
    return true;
}

void Gpu::SetOverlay(const uint32_t *pixels, uint32_t width, uint32_t height) {
    if (!m_device || !width || !height) {
        return;
    }
    if (!m_overlay || width != m_overlayWidth || height != m_overlayHeight) {
        Release(m_overlay);
        m_overlay = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height, false);
        m_overlayWidth = width;
        m_overlayHeight = height;
        if (!m_overlay) {
            return;
        }
    }
    const uint32_t size = width * height * 4;
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    info.size = size;
    SDL_GPUTransferBuffer *transfer = SDL_CreateGPUTransferBuffer(m_device, &info);
    if (!transfer) {
        return;
    }
    if (void *bytes = SDL_MapGPUTransferBuffer(m_device, transfer, false)) {
        memcpy(bytes, pixels, size);
        SDL_UnmapGPUTransferBuffer(m_device, transfer);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo source{};
        source.transfer_buffer = transfer;
        source.pixels_per_row = width;
        source.rows_per_layer = height;
        SDL_GPUTextureRegion region{};
        region.texture = m_overlay;
        region.w = width;
        region.h = height;
        region.d = 1;
        SDL_UploadToGPUTexture(pass, &source, &region, false);
        SDL_EndGPUCopyPass(pass);
        SDL_SubmitGPUCommandBuffer(cmd);
        m_overlayShown = true;
    }
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);
}

void Gpu::SetHudLayer(const uint32_t *pixels, uint32_t width, uint32_t height) {
    if (!m_device || !m_hudPipeline || !width || !height) {
        return;
    }
    if (!m_hud || width != m_hudWidth || height != m_hudHeight) {
        Release(m_hud);
        m_hud = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height, false);
        m_hudWidth = width;
        m_hudHeight = height;
        if (!m_hud) {
            m_hudShown = false;
            return;
        }
    }
    const uint32_t size = width * height * 4;
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    info.size = size;
    SDL_GPUTransferBuffer *transfer = SDL_CreateGPUTransferBuffer(m_device, &info);
    if (!transfer) {
        return;
    }
    if (void *bytes = SDL_MapGPUTransferBuffer(m_device, transfer, false)) {
        memcpy(bytes, pixels, size);
        SDL_UnmapGPUTransferBuffer(m_device, transfer);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo source{};
        source.transfer_buffer = transfer;
        source.pixels_per_row = width;
        source.rows_per_layer = height;
        SDL_GPUTextureRegion region{};
        region.texture = m_hud;
        region.w = width;
        region.h = height;
        region.d = 1;
        SDL_UploadToGPUTexture(pass, &source, &region, false);
        SDL_EndGPUCopyPass(pass);
        SDL_SubmitGPUCommandBuffer(cmd);
        m_hudShown = true;
        m_hudChanged = true;
    }
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);
}

// Blends the readout into the output: once for each picture drawn, and again when the readout changes
// while the picture stays (the game stopped, a note)
void Gpu::ApplyHud() {
    if (!m_output || !m_hudPipeline || (m_hudApplied && !m_hudChanged) || (!m_hudApplied && !m_hudShown)) {
        m_hudChanged = false;
        return;
    }
    const bool again = m_hudApplied; // (the readout that is on the picture is not the one to show any more)
    m_hudApplied = true;
    m_hudChanged = false;
    if (!m_plain || m_plainWidth != m_outputWidth || m_plainHeight != m_outputHeight) {
        if (again) {
            return; // (no picture without the readout was kept: the next one drawn will be right)
        }
        Release(m_plain);
        m_plain = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, m_outputWidth, m_outputHeight, true);
        m_plainWidth = m_outputWidth;
        m_plainHeight = m_outputHeight;
        if (!m_plain) {
            return;
        }
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    {
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{}, to{};
        from.texture = again ? m_plain : m_output;
        to.texture = again ? m_output : m_plain;
        SDL_CopyGPUTextureToTexture(copy, &from, &to, m_outputWidth, m_outputHeight, 1, false);
        SDL_EndGPUCopyPass(copy);
    }
    if (m_hudShown && m_hud) {
        SDL_GPUColorTargetInfo target{};
        target.texture = m_output;
        target.load_op = SDL_GPU_LOADOP_LOAD;
        target.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, m_hudPipeline);
        const SDL_GPUTextureSamplerBinding sampler{m_hud, m_linear};
        SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
        SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
}

void Gpu::CountShown(int between) {
    bool &isNew = between >= 0 && static_cast<uint32_t>(between) < Betweens() ? m_betweenNew[between] : m_ownNew;
    m_newShown += isNew ? 1 : 0;
    isNew = false; // (the same picture shown again is not new)
}

void Gpu::ApplyHudBetween(uint32_t index) {
    if (index >= kMostBetween || !m_betweenOutput[index] || !m_hudPipeline || !m_hudShown || !m_hud || m_betweenHud[index]) {
        return;
    }
    m_betweenHud[index] = true;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUColorTargetInfo target{};
    target.texture = m_betweenOutput[index];
    target.load_op = SDL_GPU_LOADOP_LOAD;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(pass, m_hudPipeline);
    const SDL_GPUTextureSamplerBinding sampler{m_hud, m_linear};
    SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    SDL_SubmitGPUCommandBuffer(cmd);
}

bool Gpu::Upload(SDL_GPUTexture *&texture, uint32_t &textureWidth, uint32_t &textureHeight, const uint32_t *pixels, uint32_t width,
                 uint32_t height) {
    if (!texture || width != textureWidth || height != textureHeight) {
        Release(texture);
        texture = Texture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, width, height, false);
        textureWidth = width;
        textureHeight = height;
        if (!texture) {
            return false;
        }
    }
    const uint32_t size = width * height * 4;
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    info.size = size;
    SDL_GPUTransferBuffer *transfer = SDL_CreateGPUTransferBuffer(m_device, &info);
    if (!transfer) {
        return false;
    }
    bool done = false;
    if (void *bytes = SDL_MapGPUTransferBuffer(m_device, transfer, false)) {
        memcpy(bytes, pixels, size);
        SDL_UnmapGPUTransferBuffer(m_device, transfer);
        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
        SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo source{};
        source.transfer_buffer = transfer;
        source.pixels_per_row = width;
        source.rows_per_layer = height;
        SDL_GPUTextureRegion region{};
        region.texture = texture;
        region.w = width;
        region.h = height;
        region.d = 1;
        SDL_UploadToGPUTexture(pass, &source, &region, false);
        SDL_EndGPUCopyPass(pass);
        SDL_SubmitGPUCommandBuffer(cmd);
        done = true;
    }
    SDL_ReleaseGPUTransferBuffer(m_device, transfer);
    return done;
}

void Gpu::SetWindowLayer(const uint32_t *pixels, uint32_t width, uint32_t height) {
    m_windowLayerShown = m_device && pixels && width && height &&
                         Upload(m_windowLayer, m_windowLayerWidth, m_windowLayerHeight, pixels, width, height);
}

void Gpu::DrawWindowLayer(SDL_GPUCommandBuffer *cmd, SDL_Window *window, SDL_GPUTexture *swapchain) {
    if (!m_windowLayerShown || !m_windowLayer || !m_linear) {
        return;
    }
    const SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(m_device, window);
    if (!m_windowLayerPipeline || format != m_windowLayerFormat) {
        if (m_windowLayerPipeline) {
            SDL_ReleaseGPUGraphicsPipeline(m_device, m_windowLayerPipeline);
            m_windowLayerPipeline = nullptr;
        }
        m_windowLayerFormat = format;
        SDL_GPUShader *vertex = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_VERTEX, screen_vert, 0, 0);
        SDL_GPUShader *fragment = SATRECOMP_SHADER(SDL_GPU_SHADERSTAGE_FRAGMENT, hud_frag, 1, 0);
        if (vertex && fragment) {
            // (premultiplied: the layer's colour as it is, over what is left of the window's)
            SDL_GPUColorTargetDescription target{};
            target.format = format;
            target.blend_state.enable_blend = true;
            target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
            target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
            SDL_GPUGraphicsPipelineCreateInfo info{};
            info.vertex_shader = vertex;
            info.fragment_shader = fragment;
            info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
            info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.enable_depth_clip = true; // (no depth clamping: CreateDevice)
            info.target_info.color_target_descriptions = &target;
            info.target_info.num_color_targets = 1;
            m_windowLayerPipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
            if (!m_windowLayerPipeline) {
                fprintf(stderr, "video: window layer: %s\n", SDL_GetError());
            }
        }
        if (vertex) {
            SDL_ReleaseGPUShader(m_device, vertex);
        }
        if (fragment) {
            SDL_ReleaseGPUShader(m_device, fragment);
        }
    }
    if (!m_windowLayerPipeline) {
        return;
    }
    SDL_GPUColorTargetInfo target{};
    target.texture = swapchain;
    target.load_op = SDL_GPU_LOADOP_LOAD;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(pass, m_windowLayerPipeline);
    const SDL_GPUTextureSamplerBinding sampler{m_windowLayer, m_linear};
    SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
}

bool Gpu::ReadShown(std::vector<uint32_t> &pixels) {
    ApplyHud();
    return Read(pixels);
}

bool Gpu::StartRead(Reading &reading) {
    reading = {};
    if (!m_output) {
        return false;
    }
    ApplyHud();
    const int slot = m_nextReading;
    m_nextReading ^= 1;
    const uint32_t size = m_outputWidth * m_outputHeight * 4;
    if (size > m_readingCapacity[slot]) {
        if (m_readings[slot]) {
            SDL_ReleaseGPUTransferBuffer(m_device, m_readings[slot]);
        }
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        info.size = size;
        m_readings[slot] = SDL_CreateGPUTransferBuffer(m_device, &info);
        m_readingCapacity[slot] = m_readings[slot] ? size : 0;
        if (!m_readings[slot]) {
            return false;
        }
    }
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion region{};
    region.texture = m_output;
    region.w = m_outputWidth;
    region.h = m_outputHeight;
    region.d = 1;
    SDL_GPUTextureTransferInfo destination{};
    destination.transfer_buffer = m_readings[slot];
    destination.pixels_per_row = m_outputWidth;
    destination.rows_per_layer = m_outputHeight;
    SDL_DownloadFromGPUTexture(pass, &region, &destination);
    SDL_EndGPUCopyPass(pass);
    reading.fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    reading.slot = slot;
    reading.width = m_outputWidth;
    reading.height = m_outputHeight;
    return reading.fence != nullptr;
}

bool Gpu::FinishRead(Reading &reading, std::vector<uint32_t> &pixels) {
    if (!reading.fence) {
        return false;
    }
    // (a fence may be waited for on any thread: SDL_gpu.h)
    SDL_WaitForGPUFences(m_device, true, &reading.fence, 1);
    SDL_ReleaseGPUFence(m_device, reading.fence);
    reading.fence = nullptr;
    const void *data = SDL_MapGPUTransferBuffer(m_device, m_readings[reading.slot], false);
    if (!data) {
        return false;
    }
    pixels.resize(static_cast<size_t>(reading.width) * reading.height);
    memcpy(pixels.data(), data, pixels.size() * 4);
    SDL_UnmapGPUTransferBuffer(m_device, m_readings[reading.slot]);
    return true;
}

SDL_GPUDevice *CreateDevice(bool debug) {
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, debug);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_CLIP_DISTANCE_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_DEPTH_CLAMPING_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_INDIRECT_DRAW_FIRST_INSTANCE_BOOLEAN, false);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_FEATURE_ANISOTROPY_BOOLEAN, false);
    SDL_GPUDevice *device = SDL_CreateGPUDeviceWithProperties(props);
    SDL_DestroyProperties(props);
    return device;
}

SDL_FRect FitPicture(int width, int height, float columns, float lines, float aspect, int scaling, int shape) {
    // The picture's shape: its own; with square pixels, as many times wider than tall as it has columns for
    // lines (352 x 224 is 11:7; interlaced 704 x 448 the same); or the window's
    if (shape == kShapeCrt) {
        // (the mode's columns all the picture's, the monitor giving it its shape; its lines one for one, in the middle of
        // a mode of more: a picture of 224 lines in one of 240, as a Saturn's signal has it)
        const float rows = lines > 300.0f ? lines / 2.0f : lines;
        SDL_FRect where{0, 0, static_cast<float>(width), static_cast<float>(height)};
        if (static_cast<float>(height) > rows && static_cast<float>(height) < 2.0f * rows) {
            where.h = rows;
            where.y = std::floor((static_cast<float>(height) - rows) / 2.0f);
        }
        return where;
    }
    const float window = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : aspect;
    const float ratio = shape == 1 ? columns / lines : shape == 2 ? window : aspect;
    SDL_FRect where{};
    if (scaling == 1) {
        // (as many of the window's rows to one of the picture's as fits with the picture's width too)
        const int rows = static_cast<int>(lines > 300.0f ? lines / 2.0f : lines);
        for (int by = height / std::max(rows, 1); by >= 1; by--) {
            where.h = static_cast<float>(by * rows);
            where.w = shape == 2 ? static_cast<float>(width) : std::round(where.h * ratio);
            if (where.w <= static_cast<float>(width)) {
                where.x = std::floor((static_cast<float>(width) - where.w) / 2.0f);
                where.y = std::floor((static_cast<float>(height) - where.h) / 2.0f);
                return where;
            }
        }
    }
    where.w = std::min(static_cast<float>(width), std::round(static_cast<float>(height) * ratio));
    where.h = shape == 2 ? static_cast<float>(height) : std::round(where.w / ratio);
    where.x = std::floor((static_cast<float>(width) - where.w) / 2.0f);
    where.y = std::floor((static_cast<float>(height) - where.h) / 2.0f);
    return where;
}

SDL_FRect Gpu::Fit(int width, int height) const {
    if (m_shape == kShapeCrt && m_overlayShown && m_overlay) {
        // (on a CRT, a picture in place of the drawn one by its own lines: the menu's, or the CRT picture's test grid of the
        // mode's whole height)
        return FitPicture(width, height, static_cast<float>(m_overlayWidth), static_cast<float>(m_overlayHeight), m_aspect, m_scaling, m_shape);
    }
    return FitPicture(width, height, m_layerWidth ? static_cast<float>(m_layerWidth) : 352.0f,
                      m_layerHeight ? static_cast<float>(m_layerHeight) : 224.0f, m_aspect, m_scaling, m_shape);
}

void Gpu::SizeFor(int width, int height) {
    m_sizedWidth = width;
    m_sizedHeight = height;
    m_zoomSized = Zoomed() ? m_zoom.w : 1.0f;
    if (m_native || (m_scaling == 2 && m_fixedScale)) {
        // (the Saturn's own size, times the fixed resolution's when smoothed up: a shader takes it as it is)
        const uint32_t times = m_native ? 1 : m_fixedScale;
        const uint32_t lines = m_layerHeight ? m_layerHeight : 224;
        SetOutputSize(static_cast<uint32_t>(static_cast<float>(lines) * m_aspect + 0.5f) * times, lines * times);
        return;
    }
    const SDL_FRect where = Fit(width, height);
    if (Zoomed()) {
        // (zoomed: the whole picture drawn as large as the part shown needs, at most 8192 across)
        const float times = std::min(1.0f / m_zoom.w, 8192.0f / std::max(where.w, 1.0f));
        SetOutputSize(static_cast<uint32_t>(where.w * times + 0.5f), static_cast<uint32_t>(where.h * times + 0.5f));
        return;
    }
    SetOutputSize(static_cast<uint32_t>(where.w), static_cast<uint32_t>(where.h));
}

void Gpu::Present(SDL_Window *window, int between) {
    const bool inBetween = between >= 0 && static_cast<uint32_t>(between) < Betweens() && m_betweenOutput[between];
    if (!(m_overlayShown && m_overlay)) {
        ApplyHud();
        if (inBetween) {
            ApplyHudBetween(static_cast<uint32_t>(between));
        }
        CountShown(inBetween ? between : -1);
    }
    SDL_GPUTexture *const picture = inBetween ? m_betweenOutput[between] : m_output;
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(m_device);
    SDL_GPUTexture *swapchain = nullptr;
    Uint32 width = 0, height = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swapchain, &width, &height) || !swapchain) {
        SDL_SubmitGPUCommandBuffer(cmd);
        return;
    }
    // As SetFit says (as large as fits at the picture's shape, by default), black around it
    const SDL_FRect where = Fit(static_cast<int>(width), static_cast<int>(height));
    SizeFor(static_cast<int>(width), static_cast<int>(height));
    {
        SDL_GPUColorTargetInfo target{};
        target.texture = swapchain;
        target.clear_color = {0, 0, 0, 1};
        target.load_op = SDL_GPU_LOADOP_CLEAR;
        target.store_op = SDL_GPU_STOREOP_STORE;
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &target, 1, nullptr));
    }
    if (m_output) {
        const bool overlay = m_overlayShown && m_overlay;
        SDL_GPUBlitInfo blit{};
        blit.source.texture = overlay ? m_overlay : picture;
        blit.source.w = overlay ? m_overlayWidth : m_outputWidth;
        blit.source.h = overlay ? m_overlayHeight : m_outputHeight;
        if (!overlay && Zoomed()) {
            // (zoomed: the part of the picture SetZoom says, in its place)
            blit.source.x = static_cast<Uint32>(m_zoom.x * static_cast<float>(m_outputWidth) + 0.5f);
            blit.source.y = static_cast<Uint32>(m_zoom.y * static_cast<float>(m_outputHeight) + 0.5f);
            blit.source.w = std::max<Uint32>(static_cast<Uint32>(m_zoom.w * static_cast<float>(m_outputWidth) + 0.5f), 1);
            blit.source.h = std::max<Uint32>(static_cast<Uint32>(m_zoom.h * static_cast<float>(m_outputHeight) + 0.5f), 1);
        }
        blit.destination.texture = swapchain;
        blit.destination.x = static_cast<Uint32>(where.x);
        blit.destination.y = static_cast<Uint32>(where.y);
        blit.destination.w = static_cast<Uint32>(where.w);
        blit.destination.h = static_cast<Uint32>(where.h);
        blit.load_op = SDL_GPU_LOADOP_LOAD;
        blit.filter = SDL_GPU_FILTER_LINEAR;
        SDL_BlitGPUTexture(cmd, &blit);
    }
    DrawWindowLayer(cmd, window, swapchain);
    SDL_SubmitGPUCommandBuffer(cmd);
}

} // namespace satrecomp::video
