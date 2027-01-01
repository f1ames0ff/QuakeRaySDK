// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#include "EditorFxWidgets.h"
#include "EditorGui.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{

bool DrawFxSliderValue(const char *id, float &value, float baseValue, bool hasBase, float minV,
                       float maxV, const char *fmt)
{
    bool reset = false;
    const bool changed = hasBase && std::fabs(value - baseValue) > 1e-4f;
    bool edited = EditorGuiSliderFloat(id, &value, minV, maxV,
                                       { changed, true, nullptr, fmt, &reset });
    if (reset && hasBase)
    {
        value = baseValue;
        edited = true;
    }
    return edited;
}

struct FxSliderRange
{
    float minV = 0.0f;
    float maxV = 1.0f;
    const char *fmt = "%.2f";
};

template <typename Outer, typename Inner>
bool DrawFxNestedSlider(const char *id, Outer &obj, const Outer *base, Inner Outer::*outerMem,
                        float Inner::*member, const FxSliderRange &range)
{
    float &value = (obj.*outerMem).*member;
    const bool hasBase = base != nullptr;
    const float baseVal = hasBase ? (base->*outerMem).*member : value;
    return DrawFxSliderValue(id, value, baseVal, hasBase, range.minV, range.maxV, range.fmt);
}

template <typename T>
bool DrawFxFlatSlider(const char *id, T &obj, const T *base, float T::*member, float minV,
                      float maxV, const char *fmt)
{
    float &value = obj.*member;
    const bool hasBase = base != nullptr;
    const float baseVal = hasBase ? base->*member : value;
    return DrawFxSliderValue(id, value, baseVal, hasBase, minV, maxV, fmt);
}

template <typename T>
bool DrawFxFlatUIntSlider(const char *id, T &obj, const T *base, uint32_t T::*member, float minV,
                          float maxV, const char *fmt)
{
    float value = float(obj.*member);
    const bool hasBase = base != nullptr;
    const float baseVal = hasBase ? float(base->*member) : value;
    const bool edited = DrawFxSliderValue(id, value, baseVal, hasBase, minV, maxV, fmt);
    if (edited)
    {
        obj.*member = uint32_t(std::max(0.0f, std::round(value)));
    }
    return edited;
}

bool DrawFxCheckbox(const char *id, bool &value, bool baseValue, bool hasBase)
{
    bool reset = false;
    bool edited = EditorGuiCheckbox(id, &value,
                                    { hasBase && value != baseValue, true, nullptr, nullptr,
                                      &reset });
    if (reset && hasBase)
    {
        value = baseValue;
        edited = true;
    }
    return edited;
}

bool DrawFxColor3(const char *id, float rgb[3], const float baseRgb[3], bool hasBase)
{
    bool reset = false;
    const bool changed = hasBase && (std::fabs(rgb[0] - baseRgb[0]) > 1e-4f ||
                                     std::fabs(rgb[1] - baseRgb[1]) > 1e-4f ||
                                     std::fabs(rgb[2] - baseRgb[2]) > 1e-4f);
    bool edited = EditorGuiColorHex(id, rgb, { changed, true, nullptr, nullptr, &reset });
    if (reset && hasBase)
    {
        std::copy_n(baseRgb, 3, rgb);
        edited = true;
    }
    return edited;
}

bool DrawFxFlags(const qray::fx::GpuEmitterSpec &em, const qray::fx::GpuEmitterSpec *base,
                 qray::fx::GpuEmitterSpec &dst)
{
    struct FlagSpec
    {
        const char *id;
        uint32_t bit;
    };
    static constexpr FlagSpec kFlags[] = {
        { "entity_fx.gpu_collide_world", QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT },
        { "entity_fx.gpu_self_lit", QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT },
        { "entity_fx.gpu_additive_blend", QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT },
    };
    bool edited = false;
    for (const FlagSpec &f : kFlags)
    {
        bool checked = (em.flags & f.bit) != 0u;
        const bool baseChecked = base ? ((base->flags & f.bit) != 0u) : checked;
        bool reset = false;
        if (EditorGuiCheckbox(f.id, &checked,
                              { base && checked != baseChecked, true, nullptr, nullptr, &reset }))
        {
            dst.flags = checked ? (dst.flags | f.bit) : (dst.flags & ~f.bit);
            edited = true;
        }
        if (reset && base)
        {
            dst.flags = baseChecked ? (dst.flags | f.bit) : (dst.flags & ~f.bit);
            edited = true;
        }
    }
    return edited;
}

bool DrawFxGpuCurlFields(qray::fx::GpuParticleSlotSpec &gpu,
                         const qray::fx::GpuParticleSlotSpec *base)
{
    using namespace qray::fx;
    bool edited = DrawFxCheckbox("entity_fx.gpu_curl", gpu.emitter.curl,
                                 base ? base->emitter.curl : gpu.emitter.curl, base != nullptr);
    if (!gpu.emitter.curl)
    {
        return edited;
    }
    const GpuEmitterSpec *b = base ? &base->emitter : nullptr;
    edited |= DrawFxFlatSlider("entity_fx.gpu_curl_intensity", gpu.emitter, b,
                               &GpuEmitterSpec::curlIntensity, 0.0f, 20.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.gpu_curl_max_speed", gpu.emitter, b,
                               &GpuEmitterSpec::curlMaxSpeed, 0.0f, 25.0f, "%.2f m/s");
    edited |= DrawFxFlatSlider("entity_fx.gpu_curl_frequency", gpu.emitter, b,
                               &GpuEmitterSpec::curlFrequency, 0.05f, 10.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.gpu_curl_scroll_speed", gpu.emitter, b,
                               &GpuEmitterSpec::curlScrollSpeed, 0.0f, 10.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.gpu_curl_radius", gpu.emitter, b,
                               &GpuEmitterSpec::curlRadius, 0.1f, 12.0f, "%.2f m");
    return edited;
}

bool DrawFxGpuPhysicsSliders(qray::fx::GpuParticleSlotSpec &gpu,
                             const qray::fx::GpuParticleSlotSpec *base)
{
    using namespace qray::fx;
    using Spec = GpuEmitterSpec;
    const Spec *b = base ? &base->emitter : nullptr;
    bool edited = false;
    edited |= DrawFxNestedSlider("entity_fx.gpu_spawn_rate", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::spawnRate,
                               { 0.0f, 500.0f, "%.1f /s" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_cone_angle", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::coneHalfAngle,
                               { 0.0f, 3.14f, "%.2f rad" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_jitter", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::originJitter,
                               { 0.0f, 2.0f, "%.2f m" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_speed_min", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::speedMin,
                               { 0.0f, 30.0f, "%.2f m/s" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_speed_max", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::speedMax,
                               { 0.0f, 30.0f, "%.2f m/s" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_size_start_min", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::sizeStartMin,
                               { 0.002f, 0.5f, "%.3f m" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_size_start_max", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::sizeStartMax,
                               { 0.002f, 0.5f, "%.3f m" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_size_end_scale", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::sizeEndScale,
                               { 0.0f, 4.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_emission", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::emission,
                               { 0.0f, 60.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_core_whiteness", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::coreWhiteness,
                               { 0.0f, 1.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_velocity_stretch", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::velocityStretch,
                               { 0.0f, 0.5f, "%.3f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_life_min", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::lifetimeMin,
                               { 0.02f, 12.0f, "%.2f s" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_life_max", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::lifetimeMax,
                               { 0.02f, 12.0f, "%.2f s" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_gravity_scale", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::gravityScale,
                               { -4.0f, 4.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_drag", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::drag,
                               { 0.0f, 10.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_restitution", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::restitution,
                               { 0.0f, 1.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.gpu_friction", gpu, base, &GpuParticleSlotSpec::emitter, &Spec::friction,
                               { 0.0f, 2.0f, "%.2f" });
    edited |= DrawFxFlags(gpu.emitter, b, gpu.emitter);
    return edited;
}

} // namespace

bool DrawFxSmokeSpecFields(qray::fx::SmokeSlotSpec &smoke,
                           const qray::fx::SmokeSlotSpec *base, bool timedEvent)
{
    using namespace qray::fx;
    using Spec = SmokeEmitterSpec;
    bool edited = DrawFxCheckbox("entity_fx.smoke_enabled", smoke.emitter.enabled,
                                 base ? base->emitter.enabled : smoke.emitter.enabled,
                                 base != nullptr);
    if (!smoke.emitter.enabled)
    {
        return edited;
    }
    edited |= DrawFxColor3("entity_fx.smoke_color", smoke.emitter.color,
                           base ? base->emitter.color : smoke.emitter.color, base != nullptr);
    edited |= DrawFxNestedSlider("entity_fx.smoke_alpha", smoke, base, &SmokeSlotSpec::emitter, &Spec::alpha,
                               { 0.0f, 2.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_density", smoke, base, &SmokeSlotSpec::emitter, &Spec::density,
                               { 0.0f, 8.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_spawn_rate", smoke, base, &SmokeSlotSpec::emitter, &Spec::spawnRate,
                               { 0.0f, 150.0f, "%.1f /s" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_size_start", smoke, base, &SmokeSlotSpec::emitter, &Spec::sizeStart,
                               { 0.02f, 4.0f, "%.2f m" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_size_end", smoke, base, &SmokeSlotSpec::emitter, &Spec::sizeEnd,
                               { 0.05f, 8.0f, "%.2f m" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_speed_min", smoke, base, &SmokeSlotSpec::emitter, &Spec::speedMin,
                               { 0.0f, 20.0f, "%.2f m/s" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_speed_max", smoke, base, &SmokeSlotSpec::emitter, &Spec::speedMax,
                               { 0.0f, 20.0f, "%.2f m/s" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_cone_angle", smoke, base, &SmokeSlotSpec::emitter, &Spec::coneHalfAngle,
                               { 0.0f, 3.14f, "%.2f rad" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_life_min", smoke, base, &SmokeSlotSpec::emitter, &Spec::lifetimeMin,
                               { 0.05f, 12.0f, "%.2f s" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_life_max", smoke, base, &SmokeSlotSpec::emitter, &Spec::lifetimeMax,
                               { 0.05f, 12.0f, "%.2f s" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_drag", smoke, base, &SmokeSlotSpec::emitter, &Spec::drag,
                               { 0.0f, 10.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_buoyancy", smoke, base, &SmokeSlotSpec::emitter, &Spec::buoyancy,
                               { -10.0f, 10.0f, "%.2f" });
    edited |= DrawFxNestedSlider("entity_fx.smoke_jitter", smoke, base, &SmokeSlotSpec::emitter, &Spec::originJitter,
                               { 0.0f, 2.0f, "%.2f m" });
    edited |= DrawFxFlatSlider("entity_fx.smoke_burst_count", smoke, base,
                               &SmokeSlotSpec::burstCount, 1.0f, 64.0f, "%.0f");
    edited |= DrawFxFlatSlider("entity_fx.smoke_emit_per_meter", smoke, base,
                               &SmokeSlotSpec::emitPerMeter, 0.0f, 100.0f, "%.1f /m");
    (void)timedEvent;
    return edited;
}

bool DrawFxGpuSpecFields(qray::fx::GpuParticleSlotSpec &gpu,
                         const qray::fx::GpuParticleSlotSpec *base, bool timedEvent,
                         bool *outBrowseTexture)
{
    using namespace qray::fx;
    if (outBrowseTexture != nullptr)
    {
        *outBrowseTexture = false;
    }
    GpuEmitterSpec &em = gpu.emitter;
    static constexpr const char *kModes[] = {
        "Spark", "Billboard", "Retro Square", "Debris 3D", "Liquid", "Nail 3D", "Glow Orb"
    };
    bool edited = DrawFxCheckbox("entity_fx.gpu_enabled", em.enabled,
                                 base ? base->emitter.enabled : em.enabled, base != nullptr);
    if (!em.enabled)
    {
        return edited;
    }

    int32_t mode = std::clamp(int32_t(em.renderMode), 0, 6);
    const int32_t baseMode = base ? std::clamp(int32_t(base->emitter.renderMode), 0, 6) : mode;
    bool resetMode = false;
    if (EditorGuiCombo("entity_fx.gpu_render_mode", &mode, kModes, 7,
                       { base && mode != baseMode, true, nullptr, nullptr, &resetMode }))
    {
        em.renderMode = uint32_t(mode);
        edited = true;
    }
    if (resetMode && base)
    {
        em.renderMode = base->emitter.renderMode;
        edited = true;
    }

    const bool texChanged = base ? (gpu.texture != base->texture) : !gpu.texture.empty();
    bool resetTex = false;
    const EditorGuiRowOpts texOpts{ texChanged, true, nullptr, nullptr, &resetTex };
    if (outBrowseTexture != nullptr)
    {
        bool browseTex = false;
        edited |= EditorGuiTexturePath("entity_fx.gpu_texture", gpu.texture, &browseTex, texOpts);
        if (browseTex)
        {
            *outBrowseTexture = true;
        }
    }
    else
    {
        edited |= EditorGuiTextInput("entity_fx.gpu_texture", gpu.texture, 256u, texOpts);
    }
    if (resetTex)
    {
        gpu.texture = base ? base->texture : std::string{};
        edited = true;
    }

    edited |= DrawFxColor3("entity_fx.gpu_color_start", em.colorStart,
                           base ? base->emitter.colorStart : em.colorStart, base != nullptr);
    edited |= DrawFxSliderValue("entity_fx.gpu_alpha_start", em.colorStart[3],
                                base ? base->emitter.colorStart[3] : em.colorStart[3],
                                base != nullptr, 0.0f, 1.0f, "%.2f");
    edited |= DrawFxColor3("entity_fx.gpu_color_end", em.colorEnd,
                           base ? base->emitter.colorEnd : em.colorEnd, base != nullptr);
    edited |= DrawFxSliderValue("entity_fx.gpu_alpha_end", em.colorEnd[3],
                                base ? base->emitter.colorEnd[3] : em.colorEnd[3],
                                base != nullptr, 0.0f, 1.0f, "%.2f");
    edited |= DrawFxGpuPhysicsSliders(gpu, base);
    edited |= DrawFxFlatUIntSlider("entity_fx.gpu_burst_count", gpu, base,
                                   &GpuParticleSlotSpec::burstCount, 1.0f, 256.0f, "%.0f");
    edited |= DrawFxFlatSlider("entity_fx.gpu_emit_per_meter", gpu, base,
                               &GpuParticleSlotSpec::emitPerMeter, 0.0f, 100.0f, "%.1f /m");
    edited |= DrawFxFlatSlider("entity_fx.gpu_inherit_velocity", gpu, base,
                               &GpuParticleSlotSpec::inheritVelocity, -1.0f, 2.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.gpu_spin_speed", gpu, base,
                               &GpuParticleSlotSpec::spinSpeed, -20.0f, 20.0f, "%.2f");
    edited |= DrawFxGpuCurlFields(gpu, base);
    (void)timedEvent;
    return edited;
}

bool DrawFxDistortionSpecFields(qray::fx::DistortionSlotSpec &dist,
                                const qray::fx::DistortionSlotSpec *base, bool timedEvent)
{
    using namespace qray::fx;
    static constexpr const char *kTypes[] = { "Heat Haze", "Shockwave", "Vortex", "Heat Box" };
    int32_t typeIdx = std::clamp(int32_t(dist.type), 0, 3);
    const int32_t baseType = base ? std::clamp(int32_t(base->type), 0, 3) : typeIdx;
    bool resetType = false;
    bool edited = false;
    if (EditorGuiCombo("entity_fx.dist_type", &typeIdx, kTypes, 4,
                       { base && typeIdx != baseType, true, nullptr, nullptr, &resetType }))
    {
        dist.type = static_cast<EffectDistortionType>(typeIdx);
        edited = true;
    }
    if (resetType && base)
    {
        dist.type = base->type;
        edited = true;
    }

    if (dist.type == EffectDistortionType::HeatBox)
    {
        edited |= DrawFxSliderValue("entity_fx.dist_size_x", dist.boxSize[0],
                                    base ? base->boxSize[0] : dist.boxSize[0], base != nullptr,
                                    0.1f, 20.0f, "%.2f m");
        edited |= DrawFxSliderValue("entity_fx.dist_size_y", dist.boxSize[1],
                                    base ? base->boxSize[1] : dist.boxSize[1], base != nullptr,
                                    0.1f, 20.0f, "%.2f m");
        edited |= DrawFxSliderValue("entity_fx.dist_size_z", dist.boxSize[2],
                                    base ? base->boxSize[2] : dist.boxSize[2], base != nullptr,
                                    0.1f, 20.0f, "%.2f m");
    }
    else
    {
        edited |= DrawFxFlatSlider("entity_fx.dist_radius", dist, base,
                                   &DistortionSlotSpec::radius, 0.02f, 15.0f, "%.2f m");
        if (timedEvent || dist.type == EffectDistortionType::Shockwave ||
            std::fabs(dist.radiusEnd - dist.radius) > 1e-4f)
        {
            edited |= DrawFxFlatSlider("entity_fx.dist_radius_end", dist, base,
                                       &DistortionSlotSpec::radiusEnd, 0.02f, 30.0f, "%.2f m");
        }
        edited |= DrawFxFlatSlider("entity_fx.dist_height", dist, base,
                                   &DistortionSlotSpec::height, 0.02f, 15.0f, "%.2f m");
    }
    edited |= DrawFxFlatSlider("entity_fx.dist_strength", dist, base,
                               &DistortionSlotSpec::strength, 0.0f, 4.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.dist_frequency", dist, base,
                               &DistortionSlotSpec::frequency, 0.05f, 10.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.dist_speed", dist, base,
                               &DistortionSlotSpec::speed, 0.0f, 10.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.dist_dispersion", dist, base,
                               &DistortionSlotSpec::dispersion, 0.0f, 1.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.dist_rim_highlight", dist, base,
                               &DistortionSlotSpec::rimHighlight, 0.0f, 2.0f, "%.2f");
    if (!timedEvent)
    {
        edited |= DrawFxFlatSlider("entity_fx.dist_fade", dist, base,
                                   &DistortionSlotSpec::fade, 0.0f, 1.0f, "%.2f");
    }
    return edited;
}

bool DrawFxLightSpecFields(qray::fx::LightFlashSlotSpec &light,
                           const qray::fx::LightFlashSlotSpec *base, bool timedEvent)
{
    using namespace qray::fx;
    bool edited = DrawFxColor3("entity_fx.light_color", light.color,
                               base ? base->color : light.color, base != nullptr);
    edited |= DrawFxFlatSlider("entity_fx.light_intensity", light, base,
                               &LightFlashSlotSpec::intensity, 0.0f, 50.0f, "%.2f");
    edited |= DrawFxFlatSlider("entity_fx.light_radius", light, base,
                               &LightFlashSlotSpec::radius, 0.02f, 5.0f, "%.2f m");
    edited |= DrawFxCheckbox("entity_fx.light_spot", light.spot,
                             base ? base->spot : light.spot, base != nullptr);
    if (light.spot)
    {
        edited |= DrawFxFlatSlider("entity_fx.light_angle_inner", light, base,
                                   &LightFlashSlotSpec::angleInnerDeg, 0.0f, 90.0f, "%.1f deg");
        edited |= DrawFxFlatSlider("entity_fx.light_angle_outer", light, base,
                                   &LightFlashSlotSpec::angleOuterDeg, 1.0f, 90.0f, "%.1f deg");
        light.angleOuterDeg = std::max(light.angleOuterDeg, light.angleInnerDeg);
    }
    if (!timedEvent)
    {
        edited |= DrawFxFlatSlider("entity_fx.light_flicker_amp", light, base,
                                   &LightFlashSlotSpec::flickerAmplitude, 0.0f, 1.0f, "%.2f");
        edited |= DrawFxFlatSlider("entity_fx.light_flicker_freq", light, base,
                                   &LightFlashSlotSpec::flickerFrequency, 0.0f, 60.0f, "%.1f Hz");
    }
    else
    {
        edited |= DrawFxFlatSlider("entity_fx.light_decay_power", light, base,
                                   &LightFlashSlotSpec::decayPower, 0.2f, 6.0f, "%.2f");
    }
    edited |= DrawFxCheckbox("entity_fx.light_shafts", light.lightShafts,
                             base ? base->lightShafts : light.lightShafts, base != nullptr);
    if (light.lightShafts)
    {
        edited |= DrawFxFlatSlider("entity_fx.light_shafts_power", light, base,
                                   &LightFlashSlotSpec::lightShaftsPower, 0.0f, 10.0f, "%.2f");
        edited |= DrawFxFlatSlider("entity_fx.light_shafts_distance", light, base,
                                   &LightFlashSlotSpec::lightShaftsDistance, 0.0f, 50.0f,
                                   "%.2f m");
        edited |= DrawFxFlatSlider("entity_fx.light_shafts_falloff", light, base,
                                   &LightFlashSlotSpec::lightShaftsFalloff, 0.05f, 6.0f, "%.2f");
    }
    return edited;
}
