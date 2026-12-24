#pragma once
/* FlurryModernD3D11Pass.h — the Direct3D 11 half of a modern preset.
 *
 * Everything that decides how a preset behaves lives in FlurryModern::ModernSimulation,
 * shared with the Mac. This class owns the GPU side only: pipelines, render targets
 * and the vertex buffer. Each frame it steps one simulation per monitor viewport, as
 * the Mac runs one per display, and draws them all into one persistent scene, then
 * blooms and composites it onto the back buffer, tone-mapping per display.
 *
 * The counterpart of macos/FlurryModernMetalPass.h, pass for pass: trail fade or
 * clear, instanced smoke, a four-level Kawase bloom, composite. Two things Metal
 * gives for free are set explicitly here: culling is off (D3D11's default culls
 * back faces, which a y-up projection and the mirrored symmetry copies would hit),
 * and the smoke draws use a scissor per monitor.
 */
#ifdef _WIN32
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "FlurryModernSimulation.h"
#include "FlurryModernShaderSource.h"
#include "FlurryLogWin.h"
#include <cstddef>
#include <cstdio>
#include <vector>
#include <cstring>

/* The per-display table PSComposite reads (ModernDisplayCB). Same layout and meaning
 * as PresentCBData in D3D11Renderer.cpp, which fills it for both composites. */
struct ModernDisplayTable {
    float globals[4];   // swap chain is scRGB, HDR boost, monitor count, unused
    struct {
        float rect[4];    // left, top, right, bottom, in client pixels
        float params[4];  // isHDR, sdrScale, maxScale (scRGB units), unused
    } monitors[16];
};

/* The roam's shift per view, for PSComposite (ModernRoamCB; FlurryModernSimulation.h,
 * viewOffset): each roaming view's rectangle in client pixels and how far its picture
 * shifts, in pixels, y down (C12.19.2026a, 2026-12-19). */
struct ModernRoamTable {
    float globals[4];   // how many views follow, unused, unused, unused
    struct {
        float rect[4];    // left, top, right, bottom, in client pixels
        float shift[4];   // x, y in pixels; unused, unused
    } views[16];
};

// One monitor's rectangle in the window, in client pixels.
struct ModernViewport {
    int x, y, width, height;
};

/* How the monitors share a modern preset, from the multi-monitor setting:
 *   Separate: one simulation per monitor, each its own pattern;
 *   Mirror:   one simulation, drawn on every monitor at that monitor's scale;
 *   Span:     one simulation across the whole window, one pattern over all monitors. */
enum class ModernViewLayout { Separate, Mirror, Span };

class FlurryModernD3D11Pass {
public:
    bool Initialize(ID3D11Device* device) {
        device_ = device;
        Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob;
        const size_t srcLen = std::strlen(FlurryModernShaders::kHLSLSource);

        /* The shaders compile at runtime, so a mistake in them is a runtime failure, and
         * the saver then shows Classic instead. The compiler's message goes to the
         * debugger, and on failure also to the log (FlurryLogWin.h), which can
         * be read without a debugger attached. */
        auto compile = [&](const char* entry, const char* target, ID3DBlob** out) {
            Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
            const HRESULT hr = D3DCompile(
                FlurryModernShaders::kHLSLSource, srcLen, "FlurryModernShaders.hlsl",
                nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errBlob);
            const char* msg = errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "";
            if (errBlob) {
                OutputDebugStringA("ModernFlurry: modern shader ");
                OutputDebugStringA(entry);
                OutputDebugStringA(": ");
                OutputDebugStringA(msg);
                OutputDebugStringA("\n");
            }
            if (FAILED(hr)) {
                FlurryLogWin("%s (%s) failed, 0x%08lx: %s", entry, target, static_cast<unsigned long>(hr), msg);
            }
            return SUCCEEDED(hr);
        };

        if (!compile("VSMain", "vs_5_0", &vsBlob)) return false;
        if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &smokeVS_))) return false;

        D3D11_INPUT_ELEMENT_DESC layout[] = {
            { "POSITION",  0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(ModernSmokeGPUVertex, centerPos),  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",  0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(ModernSmokeGPUVertex, cornerUV),   D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",  1, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(ModernSmokeGPUVertex, tangentDir), D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",     0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ModernSmokeGPUVertex, colorHDR),   D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",  2, DXGI_FORMAT_R32_FLOAT,          0, offsetof(ModernSmokeGPUVertex, radius),     D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",  3, DXGI_FORMAT_R32_FLOAT,          0, offsetof(ModernSmokeGPUVertex, aspect),     D3D11_INPUT_PER_VERTEX_DATA, 0 }
        };
        if (FAILED(device_->CreateInputLayout(layout, 6, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &inputLayout_))) return false;

        if (!compile("PSSmoke",      "ps_5_0", &psBlob) || FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &smokePS_)))      return false;
        if (!compile("VSFullscreen", "vs_5_0", &vsBlob) || FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &fullscreenVS_))) return false;
        if (!compile("PSKawaseDown", "ps_5_0", &psBlob) || FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &kawaseDownPS_))) return false;
        if (!compile("PSKawaseUp",   "ps_5_0", &psBlob) || FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &kawaseUpPS_)))   return false;
        if (!compile("PSComposite",  "ps_5_0", &psBlob) || FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &compositePS_)))  return false;
        if (!compile("PSTrailFade",  "ps_5_0", &psBlob) || FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &trailFadePS_)))  return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.Usage          = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        cbd.ByteWidth      = sizeof(ModernGPUUniforms);
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &uniformCB_))) return false;
        cbd.ByteWidth      = sizeof(ModernDisplayTable);
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &displayCB_))) return false;
        cbd.ByteWidth      = 16;   // ModernTrailCB: one float, padded to a register
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &trailCB_))) return false;
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &eclipseCB_))) return false;   // ModernEclipseCB: two floats, padded
        cbd.ByteWidth      = sizeof(ModernRoamTable);
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &roamCB_))) return false;

        // Smoke: additive, as Metal's. The pixel shader premultiplies by alpha.
        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable           = TRUE;
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device_->CreateBlendState(&bd, &additiveBlend_))) return false;

        // Trail fade: dst = dst * (1 - fade), as the classic fadeBlend.
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ZERO;
        if (FAILED(device_->CreateBlendState(&bd, &fadeBlend_))) return false;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode        = D3D11_FILL_SOLID;
        rd.CullMode        = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(device_->CreateRasterizerState(&rd, &rasterFull_))) return false;
        rd.ScissorEnable   = TRUE;
        if (FAILED(device_->CreateRasterizerState(&rd, &rasterScissor_))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(device_->CreateSamplerState(&sd, &linearSampler_))) return false;

        return true;
    }

    // Starts the preset from the beginning on every monitor.
    void SetPreset(const FlurryPresetConfig& cfg) {
        cfg_ = cfg;
        for (auto& sim : sims_) sim.SetPreset(cfg_);
    }

    bool IsModern() const { return cfg_.useModernPipeline; }

    static constexpr int kPaletteMax = 16;

    /* The streams' colours from the last Render, taken from the first monitor's
     * simulation: {r, g, b, weight}, brightest channel 1. Returns the number copied. */
    int Palette(float out[][4], int maxCount) const {
        const int n = (paletteCount_ < maxCount) ? paletteCount_ : maxCount;
        if (n > 0) std::memcpy(out, palette_, sizeof(float) * 4 * static_cast<size_t>(n));
        return n;
    }

    /* Draws one frame into backbufferRTV (width x height, the whole window). views are
     * the monitors' rectangles; none means the whole window is one. layout says how
     * they share the preset. Returns false, drawing nothing, when the preset is not a
     * modern one or its render targets cannot be created; the caller then draws the
     * classic path for this frame, and the next frame tries the targets again. */
    bool Render(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* backbufferRTV, UINT width, UINT height,
                float dt, const AudioReactiveFrame& audio, const ModernViewport* views, int viewCount,
                ModernViewLayout layout, const ModernDisplayTable& display) {
        if (!cfg_.useModernPipeline || width == 0 || height == 0) return false;

        bool recreated = false;
        if (!EnsureTargets(width, height, recreated)) return false;
        if (recreated) {
            for (auto& sim : sims_) sim.InvalidateScene();
        }

        const ModernViewport whole = { 0, 0, static_cast<int>(width), static_cast<int>(height) };
        if (viewCount < 1 || !views || layout == ModernViewLayout::Span) { views = &whole; viewCount = 1; }
        /* Separate: one simulation per monitor. Mirror: one, drawn on all of them. Span:
         * one, across the whole window. A simulation that appears later starts fresh, and
         * clears the trail. */
        const int simCount = (layout == ModernViewLayout::Mirror) ? 1 : viewCount;
        while (static_cast<int>(sims_.size()) < simCount) {
            sims_.emplace_back();
            sims_.back().SetPreset(cfg_);
        }
        if (static_cast<int>(sims_.size()) > simCount) sims_.resize(static_cast<size_t>(simCount));
        frames_.assign(static_cast<size_t>(simCount), FlurryModern::ModernFrame{});
        stepped_.assign(static_cast<size_t>(simCount), false);

        /* Mirror on monitors of different shapes (C12.18.2026a, 2026-12-18). The one
         * simulation is stepped at a size that covers every monitor, measured at the scale of
         * the first monitor's shorter side, and each monitor shows its own centre of it (the
         * projection in the drawing loop below). Every screen is filled with the same flurry;
         * a narrower one sees less of the sides. It used to step at the first monitor's size,
         * so a wider monitor beside it (Luke's 3440 x 1440 by his laptop) showed the empty
         * edges of a layout made for the narrower one, as two dark bars. Monitors that are
         * all one size step exactly as before. With portrait and landscape mixed the covering
         * size is nearly square, so its worldRadius, and everything sized from it, grows. */
        int mirrorW = 0, mirrorH = 0, mirrorShort = 0;
        if (layout == ModernViewLayout::Mirror && views[0].width > 0 && views[0].height > 0) {
            mirrorShort = (std::min)(views[0].width, views[0].height);
            for (int i = 0; i < viewCount; ++i) {
                const ModernViewport& v = views[i];
                if (v.width <= 0 || v.height <= 0) continue;
                const double k = static_cast<double>(mirrorShort) / (std::min)(v.width, v.height);
                mirrorW = (std::max)(mirrorW, static_cast<int>(v.width  * k + 0.5));
                mirrorH = (std::max)(mirrorH, static_cast<int>(v.height * k + 0.5));
            }
        }
        /* Mirrored, the simulation keeps the first monitor's scale (Step's worldRadiusOverride,
         * C12.19.2026b, 2026-12-19). With portrait and landscape mixed, the covering size is
         * nearly square and its shorter side longer than any monitor's, so everything sized
         * from it drew larger, too large for the landscape monitors. With monitors all one way
         * round this is the radius the covering size gives anyway, so they step as before. */
        const float mirrorRadius = (mirrorShort > 0) ? 0.5f * static_cast<float>(mirrorShort) : 0.0f;

        /* Every simulation steps by the same dt, so they share one trail fade. Any one of
         * them that must clear (a new texture, a new monitor) clears the whole scene. */
        bool keepTrail = true;
        float trailFade = 0.0f;
        ModernGPUUniforms base{};
        float baseEclipse[2] = { 0.0f, 0.0f };   // the composite's eclipseLo and eclipseHi, as bloom: the preset's
        bool haveBase = false;
        size_t maxBytes = 0;
        for (int i = 0; i < simCount; ++i) {
            const ModernViewport& v = views[i];
            if (v.width <= 0 || v.height <= 0) continue;
            const int stepW = (mirrorW > 0) ? mirrorW : v.width;
            const int stepH = (mirrorH > 0) ? mirrorH : v.height;
            FlurryModern::ModernFrame& f = frames_[static_cast<size_t>(i)];
            if (!sims_[static_cast<size_t>(i)].Step(dt, audio, static_cast<uint32_t>(stepW),
                                                    static_cast<uint32_t>(stepH), f, mirrorRadius)) continue;
            stepped_[static_cast<size_t>(i)] = true;
            keepTrail = keepTrail && f.keepTrail;
            trailFade = f.trailFade;
            if (!haveBase) {
                base = f.uniforms;
                baseEclipse[0] = f.eclipseLo;
                baseEclipse[1] = f.eclipseHi;
                haveBase = true;
            }
            maxBytes = (std::max)(maxBytes, f.vertexCount * sizeof(ModernSmokeGPUVertex));
        }
        if (!haveBase) keepTrail = false;

        // The first monitor's stream colours, for Dynamic Lighting (Palette).
        paletteCount_ = 0;
        for (int i = 0; i < simCount; ++i) {
            if (!stepped_[static_cast<size_t>(i)]) continue;
            paletteCount_ = sims_[static_cast<size_t>(i)].StreamColors(palette_, kPaletteMax);
            break;
        }

        // ---- Scene: fade or clear, then each monitor's smoke ----
        ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(0, 2, nullSRVs);
        ID3D11RenderTargetView* sceneRTV = sceneRTV_.Get();
        ctx->OMSetRenderTargets(1, &sceneRTV, nullptr);
        SetViewport(ctx, 0, 0, width, height);
        ctx->RSSetState(rasterFull_.Get());

        if (!keepTrail) {
            const float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            ctx->ClearRenderTargetView(sceneRTV, clearColor);
        } else {
            const float fade[4] = { trailFade, 0.0f, 0.0f, 0.0f };
            Upload(ctx, trailCB_.Get(), fade, sizeof(fade));
            ID3D11Buffer* tcb = trailCB_.Get();
            ctx->OMSetBlendState(fadeBlend_.Get(), nullptr, 0xFFFFFFFF);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fullscreenVS_.Get(), nullptr, 0);
            ctx->PSSetShader(trailFadePS_.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(2, 1, &tcb);
            ctx->Draw(3, 0);
        }

        /* No vertex buffer (its creation failed) means this frame draws no new smoke:
         * the trail still fades and the frame still composites, and the next frame
         * tries the buffer again. */
        if (maxBytes > 0 && EnsureVertexBuffer(maxBytes)) {
            UINT stride = sizeof(ModernSmokeGPUVertex), offset = 0;
            ID3D11Buffer* vb = vertexBuf_.Get();
            ID3D11Buffer* cb = uniformCB_.Get();
            ctx->RSSetState(rasterScissor_.Get());
            ctx->OMSetBlendState(additiveBlend_.Get(), nullptr, 0xFFFFFFFF);
            ctx->IASetInputLayout(inputLayout_.Get());
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            ctx->VSSetShader(smokeVS_.Get(), nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &cb);
            ctx->PSSetShader(smokePS_.Get(), nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cb);
            for (int i = 0; i < viewCount; ++i) {
                const int s = (layout == ModernViewLayout::Mirror) ? 0 : i;   // the simulation this monitor shows
                const FlurryModern::ModernFrame& f = frames_[static_cast<size_t>(s)];
                if (!stepped_[static_cast<size_t>(s)] || f.vertexCount == 0) continue;
                const ModernViewport& v = views[i];
                SetViewport(ctx, v.x, v.y, static_cast<UINT>(v.width), static_cast<UINT>(v.height));
                const D3D11_RECT scissor = { v.x, v.y, v.x + v.width, v.y + v.height };
                ctx->RSSetScissorRects(1, &scissor);

                ModernGPUUniforms u = f.uniforms;
                const ModernViewport& simView = views[s];
                const int simW = (mirrorW > 0) ? mirrorW : simView.width;    // the size it was stepped at
                const int simH = (mirrorH > 0) ? mirrorH : simView.height;
                if (v.width != simW || v.height != simH) {
                    /* Mirrored: this monitor's own centre of the shared simulation, scaled by
                     * the ratio of its shorter side to the first monitor's, never stretched. */
                    const float k = static_cast<float>((std::min)(v.width, v.height)) /
                                    static_cast<float>((std::min)(simView.width, simView.height));
                    const float vw = static_cast<float>(v.width) / k;
                    const float vh = static_cast<float>(v.height) / k;
                    FlurryModern::BuildModernOrthoProjection(vw, vh, u.projectionMatrix);   // the roam is the composite's (below)
                }
                // WRITE_DISCARD for each monitor: the driver hands back fresh memory each time.
                Upload(ctx, vertexBuf_.Get(), f.vertices, f.vertexCount * sizeof(ModernSmokeGPUVertex));
                Upload(ctx, uniformCB_.Get(), &u, sizeof(ModernGPUUniforms));
                ctx->DrawInstanced(static_cast<UINT>(f.vertexCount), static_cast<UINT>(u.symmetryAxes), 0, 0);
            }
        }

        // ---- Bloom, then the composite, over the whole window ----
        ctx->RSSetState(rasterFull_.Get());
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ID3D11SamplerState* samp = linearSampler_.Get();
        ctx->PSSetSamplers(0, 1, &samp);

        ModernGPUUniforms u = base;   // the preset's bloom settings, the same on every monitor
        ID3D11ShaderResourceView* srcSRV = sceneSRV_.Get();
        for (int i = 0; i < kBloomMips; ++i) {
            u.passIdx      = i;
            u.texelSize[0] = 1.0f / static_cast<float>(mipW_[i]);
            u.texelSize[1] = 1.0f / static_cast<float>(mipH_[i]);
            DrawFullscreenPass(ctx, kawaseDownPS_.Get(), srcSRV, nullptr, bloomRTV_[i].Get(), mipW_[i], mipH_[i], u);
            srcSRV = bloomSRV_[i].Get();
        }
        for (int i = kBloomMips - 2; i >= 0; --i) {
            u.texelSize[0] = 1.0f / static_cast<float>(mipW_[i]);
            u.texelSize[1] = 1.0f / static_cast<float>(mipH_[i]);
            DrawFullscreenPass(ctx, kawaseUpPS_.Get(), bloomSRV_[i + 1].Get(), nullptr, bloomRTV_[i].Get(), mipW_[i], mipH_[i], u);
        }

        Upload(ctx, displayCB_.Get(), &display, sizeof(display));
        ID3D11Buffer* dcb = displayCB_.Get();
        ctx->PSSetConstantBuffers(1, 1, &dcb);
        const float eclipse[4] = { baseEclipse[0], baseEclipse[1], 0.0f, 0.0f };
        Upload(ctx, eclipseCB_.Get(), eclipse, sizeof(eclipse));
        ID3D11Buffer* ecb = eclipseCB_.Get();
        ctx->PSSetConstantBuffers(3, 1, &ecb);

        /* The roam (FlurryModernSimulation.h, viewOffset): each roaming monitor's picture is
         * shifted in the composite by its simulation's offset, at the scale the monitor draws
         * it: 1 pixel per world unit, or for a mirrored monitor of another size the ratio its
         * projection above uses. A mirrored monitor of another shape roams by its own shape
         * (RoamOffsetFor, C12.19.2026b, 2026-12-19), so a figure on a narrower one never passes
         * out of its view, as it could when every monitor took the covering size's offset; the
         * monitor the simulation was stepped for roams as Step said. Filled for every stepped
         * view, so a frame with no new smoke still shows its trail where it belongs. */
        ModernRoamTable roam{};
        int roamCount = 0;
        for (int i = 0; i < viewCount && roamCount < 16; ++i) {
            const int s = (layout == ModernViewLayout::Mirror) ? 0 : i;
            if (!stepped_[static_cast<size_t>(s)]) continue;
            const FlurryModern::ModernFrame& f = frames_[static_cast<size_t>(s)];
            const ModernViewport& v = views[i];
            if (v.width <= 0 || v.height <= 0) continue;
            const ModernViewport& simView = views[s];
            const int simW = (mirrorW > 0) ? mirrorW : simView.width;
            const int simH = (mirrorH > 0) ? mirrorH : simView.height;
            const bool mirrored = (v.width != simW || v.height != simH);
            const float k = mirrored
                ? static_cast<float>((std::min)(v.width, v.height)) /
                  static_cast<float>((std::min)(simView.width, simView.height))
                : 1.0f;
            float offset[2] = { f.viewOffset[0], f.viewOffset[1] };
            if (mirrored && mirrorRadius > 0.0f) {
                // This monitor's own centre of the simulation, in world units, as its projection shows it.
                sims_[static_cast<size_t>(s)].RoamOffsetFor(static_cast<float>(v.width) / k,
                                                            static_cast<float>(v.height) / k, mirrorRadius, offset);
            }
            if (offset[0] == 0.0f && offset[1] == 0.0f) continue;
            auto& e = roam.views[roamCount++];
            e.rect[0]  = static_cast<float>(v.x);
            e.rect[1]  = static_cast<float>(v.y);
            e.rect[2]  = static_cast<float>(v.x + v.width);
            e.rect[3]  = static_cast<float>(v.y + v.height);
            e.shift[0] =  offset[0] * k;
            e.shift[1] = -offset[1] * k;   // world y is up; pixels run down
        }
        roam.globals[0] = static_cast<float>(roamCount);
        Upload(ctx, roamCB_.Get(), &roam, sizeof(roam));
        ID3D11Buffer* rcb = roamCB_.Get();
        ctx->PSSetConstantBuffers(4, 1, &rcb);

        u.texelSize[0] = 1.0f / static_cast<float>(width);
        u.texelSize[1] = 1.0f / static_cast<float>(height);
        DrawFullscreenPass(ctx, compositePS_.Get(), sceneSRV_.Get(), bloomSRV_[0].Get(), backbufferRTV, width, height, u);
        return true;
    }

private:
    static constexpr int kBloomMips = 4;
    static constexpr size_t kMinVertexBytes = 64 * 1024;   // the smallest vertex buffer worth allocating

    static void Upload(ID3D11DeviceContext* ctx, ID3D11Buffer* buf, const void* data, size_t bytes) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, data, bytes);
            ctx->Unmap(buf, 0);
        }
    }

    void DrawFullscreenPass(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps,
                            ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                            ID3D11RenderTargetView* dstRTV, UINT w, UINT h,
                            const ModernGPUUniforms& u) {
        ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(0, 2, nullSRVs);
        ctx->OMSetRenderTargets(1, &dstRTV, nullptr);
        SetViewport(ctx, 0, 0, w, h);
        Upload(ctx, uniformCB_.Get(), &u, sizeof(u));
        ID3D11Buffer* cb = uniformCB_.Get();
        ID3D11ShaderResourceView* srvs[2] = { srv0, srv1 };
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(fullscreenVS_.Get(), nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ctx->PSSetShaderResources(0, 2, srvs);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 2, nullSRVs);
    }

    static void SetViewport(ID3D11DeviceContext* ctx, int x, int y, UINT w, UINT h) {
        D3D11_VIEWPORT vp{ static_cast<float>(x), static_cast<float>(y),
                           static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
    }

    /* Returns false when the targets could not be created: none is then kept, so the
     * next call tries again. recreated is set when they were (re)created, so their
     * contents are undefined. */
    bool EnsureTargets(UINT w, UINT h, bool& recreated) {
        recreated = false;
        if (sceneTex_ && width_ == w && height_ == h) return true;
        recreated = true;

        auto makeRT = [&](UINT tw, UINT th,
                          Microsoft::WRL::ComPtr<ID3D11Texture2D>& tex,
                          Microsoft::WRL::ComPtr<ID3D11RenderTargetView>& rtv,
                          Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width     = (std::max<UINT>)(tw, 1);
            td.Height    = (std::max<UINT>)(th, 1);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage     = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            tex.Reset(); rtv.Reset(); srv.Reset();
            return SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &tex)) &&
                   SUCCEEDED(device_->CreateRenderTargetView(tex.Get(), nullptr, &rtv)) &&
                   SUCCEEDED(device_->CreateShaderResourceView(tex.Get(), nullptr, &srv));
        };

        bool ok = makeRT(w, h, sceneTex_, sceneRTV_, sceneSRV_);
        UINT mw = w / 2, mh = h / 2;
        for (int i = 0; i < kBloomMips && ok; ++i) {
            mipW_[i] = (std::max<UINT>)(mw, 1);
            mipH_[i] = (std::max<UINT>)(mh, 1);
            ok = makeRT(mipW_[i], mipH_[i], bloomTex_[i], bloomRTV_[i], bloomSRV_[i]);
            mw /= 2; mh /= 2;
        }
        if (!ok) {
            // A device that is out of memory or removed: keep nothing half-built.
            sceneTex_.Reset(); sceneRTV_.Reset(); sceneSRV_.Reset();
            for (int i = 0; i < kBloomMips; ++i) {
                bloomTex_[i].Reset(); bloomRTV_[i].Reset(); bloomSRV_[i].Reset();
            }
            width_ = height_ = 0;
            return false;
        }
        width_ = w; height_ = h;
        return true;
    }

    /* Returns false, keeping no buffer, when the buffer could not be created. Grown
     * geometrically, so a particle count that rises frame by frame (a preset starting,
     * an audio burst) reallocates a few times rather than on every frame. */
    bool EnsureVertexBuffer(size_t byteSize) {
        if (vertexBuf_ && vertexBufBytes_ >= byteSize) return true;
        const size_t grown = (std::max)(byteSize, (std::max)(vertexBufBytes_ * 2, kMinVertexBytes));
        vertexBuf_.Reset();
        vertexBufBytes_ = 0;
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth      = static_cast<UINT>(grown);
        vbd.Usage          = D3D11_USAGE_DYNAMIC;
        vbd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&vbd, nullptr, &vertexBuf_))) {
            vertexBuf_.Reset();
            return false;
        }
        vertexBufBytes_ = grown;
        return true;
    }

    ID3D11Device* device_ = nullptr;
    UINT width_ = 0, height_ = 0;
    UINT mipW_[kBloomMips] = {}, mipH_[kBloomMips] = {};
    size_t vertexBufBytes_ = 0;

    Microsoft::WRL::ComPtr<ID3D11VertexShader>       smokeVS_, fullscreenVS_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader>        smokePS_, kawaseDownPS_, kawaseUpPS_, compositePS_, trailFadePS_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout>        inputLayout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer>             uniformCB_, displayCB_, trailCB_, eclipseCB_, roamCB_, vertexBuf_;
    Microsoft::WRL::ComPtr<ID3D11BlendState>         additiveBlend_, fadeBlend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>    rasterFull_, rasterScissor_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>       linearSampler_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>          sceneTex_, bloomTex_[kBloomMips];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView>   sceneRTV_, bloomRTV_[kBloomMips];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> sceneSRV_, bloomSRV_[kBloomMips];

    FlurryPresetConfig cfg_{};
    std::vector<FlurryModern::ModernSimulation> sims_;   // one per monitor
    std::vector<FlurryModern::ModernFrame> frames_;
    std::vector<bool> stepped_;
    float palette_[kPaletteMax][4] = {};
    int   paletteCount_ = 0;
};
#endif
