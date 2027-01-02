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

#include "EditorFieldCatalog.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

constexpr const char kDefaultLocaleCode[] = "en";

constexpr EditorFieldSpec kDefaultEnglishFields[] = {
    // -------------------------------------------------------------------------
    // Shared Editor Controls
    // -------------------------------------------------------------------------
    { "editor.torch_mode", "Torch Mode",
      "Attach a camera headlight while exploring dark areas." },
    { "editor.level_sky_overrides", "Level Sky Overrides",
      "Save sky settings specifically for this level instead of using global defaults." },
    { "editor.preview_heat_haze", "Preview Heat Haze",
      "Place a preview heat haze emitter 3 m in front of the camera." },

    // -------------------------------------------------------------------------
    // Material Editor: Selector, Textures, UV & Parallax
    // -------------------------------------------------------------------------
    { "material.selector", "Material", "Pick material to inspect or edit." },
    { "material.anim_frame", "Texture Frame",
      "Select which frame of an animated texture is edited and previewed." },
    { "material.enabled", "Enabled",
      "Render and trace this material in the scene (uncheck to hide completely)." },
    { "material.texture_base", "Base Texture", "Override base albedo texture." },
    { "material.texture_normals", "Normal Map", "Override normal or bump map texture." },
    { "material.texture_height", "Height Map",
      "Height or depth map for parallax occlusion mapping." },
    { "material.texture_emissive", "Emissive Map",
      "Override explicit emissive mask texture (disables procedural color emissive blocks)." },
    { "material.texture_overlay", "Overlay Map", "Alpha-stamped overlay decal." },
    { "material.texture_gloss", "Gloss Map", "Gloss or smoothness map texture." },
    { "material.texture_sss", "Subsurface Map",
      "Greyscale luminance subsurface scattering mask texture." },
    { "material.texture_scale_u", "UV Scale U", "Horizontal UV tiling multiplier." },
    { "material.texture_scale_v", "UV Scale V", "Vertical UV tiling multiplier." },
    { "material.texture_offset_u", "UV Offset U", "Horizontal UV shift." },
    { "material.texture_offset_v", "UV Offset V", "Vertical UV shift." },
    { "material.bump_scale", "Bump Scale", "Normal map strength multiplier." },
    { "material.parallax_scale", "Parallax Scale",
      "Parallax occlusion depth scale (requires a Height Map)." },
    { "material.parallax_mode", "Parallax Mode",
      "Emboss protrudes relief outward (default); Bevel recesses relief inward." },
    { "material.stage_frame", "Stage Frame",
      "Inspect individual animation frames of the selected shader stage." },

    // -------------------------------------------------------------------------
    // Material Editor: Surface, Glass & Model
    // -------------------------------------------------------------------------
    { "material.base_factor", "Base Factor",
      "Base albedo tint and brightness multiplier." },
    { "material.mirror", "Mirror", "Mirror-smooth specular reflection." },
    { "material.type", "Material Type",
      "Surface optical model (standard opaque, glass, or water)." },
    { "material.transparency", "Transparency",
      "Light transmission fraction through glass surfaces." },
    { "material.glass_ior", "Glass IOR",
      "Refractive index of glass (0 uses the default 1.52)." },
    { "material.glass_thickness", "Glass Thickness",
      "Virtual glass slab thickness for refraction and absorption." },
    { "material.glass_color", "Glass Tint",
      "Transmission tint color of the glass material." },
    { "material.alpha_matte", "Background Matte",
      "Subtractively cut out a solid black or white background into smooth alpha transparency "
      "(for AI-upscaled decals and sprites)." },
    { "material.alpha_matte_threshold", "Matte Cutoff",
      "Background cutoff threshold below which near-black or near-white pixels become fully "
      "transparent." },
    { "material.alpha_matte_softness", "Matte Softness",
      "Smooth edge transition width that un-premultiplies background color to prevent dark or "
      "white fringes." },
    { "material.exact_normals", "Exact Normals",
      "Use geometric face normals instead of smoothed vertex normals on models." },
    { "material.force_rasterize", "Force Rasterize",
      "Draw models using this material in the rasterized path instead of ray-tracing "
      "(prevents self-shadowing from attached lights)." },
    { "material.subd_mode", "Subdivision",
      "Explicit stencil-based GPU surface subdivision mode (inherit leaves host flag in charge)." },
    { "material.subd_level", "Subd Level",
      "Maximum subdivision iterations for this material (1 = 4x, 2 = 16x triangles)." },
    { "material.subd_crease_angle", "Crease Angle",
      "Hard-edge threshold in degrees (0 inherits global, < 0 smooths all internal edges)." },
    { "material.subd_phong", "Phong Compensation",
      "Shrinkage compensation push-out factor along smooth normals (-0.02 inherits global)." },
    { "material.subd_baked_normals", "Baked Normal Basis",
      "Keep coarse triangle basis for baked tangent-space normal maps." },

    // -------------------------------------------------------------------------
    // Material Editor: Water Optics, Flow & Foam
    // -------------------------------------------------------------------------
    { "material.water_mode", "Water Mode",
      "Auto: vertical surfaces render as thin waterfalls; horizontal surfaces stay volumetric." },
    { "material.water_color", "Water Color",
      "Override per-material water transmittance and tint color." },
    { "material.water_transparency", "Water Transparency",
      "Clarity and light transmission through the water." },
    { "material.water_ior", "Water IOR",
      "Per-material index of refraction (0 inherits frame water IOR)." },
    { "material.water_thickness", "Water Thickness",
      "Thin-sheet waterfall refraction slab thickness in meters." },
    { "material.water_reflection", "Water Reflection",
      "Fresnel surface reflection multiplier." },
    { "material.water_wave_speed", "Wave Speed",
      "Animation speed of procedural water ripples." },
    { "material.water_wave_strength", "Wave Strength",
      "Normal perturbation amplitude of water waves." },
    { "material.water_wave_scale", "Wave Scale",
      "Spatial tiling scale of procedural water waves." },
    { "material.water_flow_stretch", "Flow Stretch",
      "Stretches ripples along falling flow direction." },
    { "material.water_texture_blend", "Texture Blend",
      "Scene-lit blend of the surface's animated base texture." },
    { "material.water_scroll_u", "Scroll Speed U",
      "Horizontal texture scroll speed for flowing water." },
    { "material.water_scroll_v", "Scroll Speed V",
      "Vertical texture scroll speed for flowing water." },
    { "material.water_keep_overlays", "Keep Overlays",
      "Keep original multi-stage overlay passes drawn above traced water." },
    { "material.water_foam_intensity", "Foam Intensity",
      "Shoreline, edge, and waterfall-impact foam intensity." },
    { "material.water_foam_width", "Foam Width",
      "Distance from solid walls and edges where foam forms (meters)." },
    { "material.water_foam_scale", "Foam Scale",
      "Procedural foam cellular pattern scale." },
    { "material.water_foam_color", "Foam Color",
      "Tint color of shoreline and waterfall foam." },

    // -------------------------------------------------------------------------
    // Material Editor: Particle Medium
    // -------------------------------------------------------------------------
    { "material.particle_medium", "Particle Medium",
      "Physical liquid or medium behavior for particles inside this pool material." },
    { "material.medium_density", "Medium Density",
      "Fluid relative density for buoyancy (0 uses medium kind default)." },
    { "material.medium_viscosity", "Medium Viscosity",
      "Fluid velocity damping / drag (-0.1 disables, 0 uses kind default)." },
    { "material.medium_gravity", "Medium Gravity",
      "Ambient gravity multiplier inside this volume (0 uses kind default)." },
    { "material.medium_turbulence", "Medium Turbulence",
      "Curl noise turbulence acceleration in m/s^2 (-0.1 disables, 0 uses default)." },
    { "material.medium_turb_freq", "Turbulence Freq",
      "Turbulence spatial frequency in 1/m (0 uses kind default)." },
    { "material.medium_quench", "Medium Quench",
      "Cooling strength applied to heat and fire particles (-0.1 disables, 0 uses default)." },
    { "material.medium_hazard", "Medium Hazard",
      "Corrosive or thermal hazard decay strength (-0.1 disables, 0 uses default)." },
    { "material.medium_depth", "Medium Depth",
      "Volume depth below the surface in meters (0 uses automatic BSP leaf or floor trace)." },
    { "material.medium_flow", "Medium Flow",
      "Current and convection drift velocity in m/s." },
    { "material.surface_entry", "Surface Entry",
      "Whether particles pierce opaque surface polygons into the pool "
      "(auto enables pass-through for opaque lava and custom pools)." },

    // -------------------------------------------------------------------------
    // Material Editor: Area Light, Heat Haze, Emissive, Gloss, SSS & Brushes
    // -------------------------------------------------------------------------
    { "material.is_light", "Cast Area Light",
      "Treat surfaces using this material as ray-traced area light sources." },
    { "material.light_color_override", "Light Color",
      "Override emitted area-light color manually instead of using texture albedo color." },
    { "material.light_color", "Custom Tint",
      "Manual area-light color tint when Light Color override is enabled." },
    { "material.light_brightness", "Light Power",
      "Emitted area-light power per square meter of surface (also scales glowing surface brightness)." },
    { "material.light_min_area", "Min Light Area",
      "Merge nearby detail light polygons of this material below this area "
      "(clamped to DTAL Min Area)." },
    { "material.light_focus", "Light Focus",
      "Focus cone angle in degrees (defaults to 45 for projector mode)." },
    { "material.light_focus_soft", "Focus Softness",
      "Soft falloff margin in degrees around the focus cone." },
    { "material.light_styles", "Light Styles",
      "Allow animated map light styles to modulate this material's emission." },
    { "material.light_projector", "Light Projector",
      "Gobo light projector mode using the surface texture." },
    { "material.light_shafts", "Light Shafts",
      "Enable volumetric light shafts from this material." },
    { "material.light_shafts_power", "Shafts Power",
      "Strength of volumetric shafts for this light material." },
    { "material.light_shafts_distance", "Shafts Distance",
      "How far the volumetric shafts reach in meters (0.5..25; 0 is automatic)." },
    { "material.light_shafts_falloff", "Shafts Falloff",
      "How quickly the shafts fade with distance (0 = steady until end fade, "
      "1 = smooth default, higher = steeper near-lamp decay)." },
    { "material.heat_haze", "Heat Haze",
      "Emit refractive rising heat haze distortion above surfaces with this material." },
    { "material.heat_haze_strength", "Heat Haze Strength",
      "Strength multiplier of the heat haze distortion." },
    { "material.heat_haze_radius", "Heat Haze Radius",
      "Plume radius in meters (0 derives automatically from surface bounds)." },
    { "material.heat_haze_height", "Heat Haze Height",
      "Height of the rising heat plume in meters." },
    { "material.emissive", "Emissive",
      "Enable emissive glow across the entire texture unless an emissive map or mask blocks are added." },
    { "material.emissive_factor", "Emissive Factor",
      "Emission brightness multiplier for this material or mask block." },
    { "material.luma_blend", "Emissive Blend",
      "How emissive glow composites onto the base albedo texture." },
    { "material.luma_blocks", "Colors & Masks",
      "Select which emissive color, polygon mask, or painted brush block to edit." },
    { "material.luma_color", "Target Color",
      "The texture color this emissive block matches within the threshold distance." },
    { "material.luma_threshold", "Emissive Threshold",
      "Color cube distance within which pixels emit light." },
    { "material.luma_feather", "Emissive Feather",
      "Outward mask edge blur radius in pixels." },
    { "material.gloss", "Gloss",
      "Enable roughness, metalness, gloss texture, and procedural gloss masks." },
    { "material.roughness_override", "Roughness Override",
      "Override surface roughness (-0.02 resets to default)." },
    { "material.metalness_factor", "Metalness Factor",
      "Uniform surface metalness multiplier (0 = dielectric, 1 = metal). Masked by gloss texture when bound." },
    { "material.metalness_from_normal_alpha", "Normal Alpha Metal",
      "Read per-texel metalness from the alpha channel of the normal map." },
    { "material.gloss_blocks", "Colors & Masks",
      "Select which gloss color, polygon mask, or painted brush block to edit." },
    { "material.gloss_color", "Target Color",
      "The texture color this gloss block matches within the threshold distance." },
    { "material.gloss_threshold", "Gloss Threshold",
      "Color cube distance within which pixels receive gloss." },
    { "material.gloss_feather", "Gloss Feather",
      "Outward mask edge blur radius in pixels." },
    { "material.gloss_roughness", "Roughness",
      "Target roughness for matched pixels (0 = mirror, 1 = matte)." },
    { "material.gloss_metalness", "Metalness",
      "Target metalness for matched pixels (0 = dielectric, 1 = metal)." },
    { "material.sss", "Subsurface",
      "Enable subsurface scattering texture, controls, and mask blocks." },
    { "material.sss_strength", "Subsurface Power",
      "Global subsurface scattering intensity (0 disables)." },
    { "material.sss_radius", "Subsurface Radius",
      "Subsurface scatter blur radius in meters." },
    { "material.sss_color", "Subsurface Tint", "Subsurface scattering tint color." },
    { "material.sss_threshold", "Default Threshold",
      "Default color distance threshold for new subsurface blocks." },
    { "material.sss_feather", "Default Feather",
      "Default edge feathering for new subsurface blocks." },
    { "material.sss_blocks", "Colors & Masks",
      "Select which subsurface color, polygon mask, or painted brush block to edit." },
    { "material.sss_block_color", "Target Color",
      "The texture color this subsurface block matches within the threshold distance." },
    { "material.sss_block_threshold", "Scatter Threshold",
      "Color cube distance within which pixels receive subsurface scattering." },
    { "material.sss_block_feather", "Scatter Feather",
      "Outward mask edge blur radius in pixels." },
    { "material.sss_block_factor", "Scatter Factor",
      "Subsurface mask multiplier for this block." },
    { "material.brush_size", "Brush Size", "Brush radius in texels." },
    { "material.brush_hardness", "Brush Hardness",
      "Solid inner core fraction before smooth falloff." },
    { "material.brush_opacity", "Brush Opacity",
      "Maximum stroke opacity applied per drag." },
    { "material.brush_erase", "Erase Mode",
      "Erase painted mask strokes (right mouse button always erases)." },

    // -------------------------------------------------------------------------
    // Material Editor: Model Preview
    // -------------------------------------------------------------------------
    { "model_preview.model", "Model", "Pick model to preview and edit." },
    { "model_preview.skin", "Skin", "Select model skin preset or skin slot." },
    { "model_preview.surface", "Surface", "Select which surface material to edit." },
    { "model_preview.pose", "Pose", "Preview animation frame index." },
    { "model_preview.zoom", "Zoom", "Scale camera distance to the previewed model." },
    { "model_preview.pan_x", "Offset X", "Move previewed model horizontally relative to the camera." },
    { "model_preview.pan_y", "Offset Y", "Move previewed model vertically relative to the camera." },
    { "model_preview.light", "Preview Light",
      "Illuminate the previewed model with a front key light." },
    { "model_preview.auto_rotate", "Auto Rotate",
      "Slowly spin the previewed model on the turntable." },
    { "model_preview.subdivide", "Subdivide Preview",
      "Preview GPU surface subdivision on this model without modifying its material YAML." },
    { "model_preview.isolate", "Isolate Model",
      "Hide level walls and props around the previewed model." },
    { "model_preview.level_entities_only", "Level Entities Only",
      "Browse only entities placed on the current level instead of all asset models." },
    { "model_preview.full_assembly", "Full Assembly",
      "Render attached sibling parts (bulbs, shades, mounts) together with the selected entity." },
    { "model_preview.animate", "Play Animation",
      "Play skeletal or group pose animation in the preview viewport." },
    { "model_preview.subframe", "Sub-Frame",
      "Scrub animation frames inside the selected clip." },
    { "model_preview.show_dynamic_layer", "Show Entities in 3D",
      "Overlay dynamic level entities directly in the 3D scene viewport." },

    // -------------------------------------------------------------------------
    // Light Editor: Map Entity & Custom Lights
    // -------------------------------------------------------------------------
    { "light.selector", "Light",
      "The lights generated in this frame; pick one to inspect or edit." },
    { "light.custom_selector", "Custom Light",
      "Select an authored custom light to inspect or edit." },
    { "light.group_edit", "Group Edit",
      "Edit all map lights sharing this class name at once; uncheck for instance-only edits." },
    { "light.enabled", "Enabled",
      "Include selected light(s) in scene rendering and clusters." },
    { "light.origin", "Origin", "World position of the light source in map units." },
    { "light.has_offset", "Use Offset",
      "Apply an additional position offset relative to the entity origin." },
    { "light.offset", "Offset", "Relative offset from the base origin in map units." },
    { "light.radius", "Radius (m)",
      "Spherical emitter radius in meters for soft shadows." },
    { "light.intensity", "Light Power", "Radiant power of the custom light source." },
    { "light.power", "Light Power", "Radiant power of the light source." },
    { "light.color", "Color",
      "Emitted light tint in Kelvin color temperature or RGB." },
    { "light.style", "Light Style",
      "Animation or flicker pattern applied to this light." },
    { "light.spot", "Spotlight", "Convert light into a directional cone spotlight." },
    { "light.direction", "Direction", "Normalized spotlight emission direction vector." },
    { "light.angle_inner", "Inner Angle",
      "Inner full-brightness spotlight cone half-angle in degrees." },
    { "light.angle_outer", "Outer Angle",
      "Outer spotlight cone cutoff half-angle in degrees." },
    { "light.shafts", "Light Shafts",
      "Enable volumetric light shafts for this light." },
    { "light.shafts_power", "Shafts Power",
      "Volumetric shaft brightness multiplier for this light." },
    { "light.shafts_distance", "Shafts Distance",
      "How far the volumetric shafts reach in meters (0.5..25; 0 is automatic)." },
    { "light.shafts_falloff", "Shafts Falloff",
      "How quickly the shafts fade with distance (0 = steady until end fade, "
      "1 = smooth default, higher = steeper near-lamp decay)." },
    { "light.heat_haze", "Heat Haze",
      "Emit a refractive rising heat haze plume from this light." },
    { "light.heat_haze_strength", "Heat Haze Strength",
      "Strength multiplier of the heat haze distortion." },
    { "light.heat_haze_radius", "Heat Haze Radius",
      "Radius of the heat haze plume in meters." },
    { "light.heat_haze_height", "Heat Haze Height",
      "Height of the rising heat haze plume in meters." },
    { "light.force_rasterize", "Force Rasterize",
      "Draw attached model in the rasterized path so this light does not cast shadows from it." },

    // -------------------------------------------------------------------------
    // Light Editor: Emitter Light Overrides
    // -------------------------------------------------------------------------
    { "emitter_light.group_edit", "Group Edit",
      "Edit all lights sharing this emitter model at once; uncheck for instance-only edits." },
    { "emitter_light.enabled", "Enabled",
      "Include generated emitter light(s) in rendering." },
    { "emitter_light.light_radius", "Light Radius",
      "Size fraction of the model's size, or absolute meters for a proxy." },
    { "emitter_light.light_intensity", "Light Power",
      "Power multiplier applied to the generated emitter light." },
    { "emitter_light.light_offset", "Light Offset",
      "Offset from the emitter's pivot in map units." },
    { "emitter_light.light_color", "Light Color",
      "Explicit color for the emitter light." },
    { "emitter_light.light_style", "Light Style",
      "Animation or flicker style override for the emitter light." },
    { "emitter_light.spot", "Spotlight",
      "Convert the emitter to a directional cone spotlight." },
    { "emitter_light.dir", "Direction",
      "Normalized spotlight direction vector for this emitter instance." },
    { "emitter_light.angle_inner", "Inner Angle",
      "Inner full-brightness spotlight cone half-angle in degrees." },
    { "emitter_light.angle_outer", "Outer Angle",
      "Outer spotlight cone cutoff half-angle in degrees." },
    { "emitter_light.force_rasterize", "Force Rasterize",
      "Draw the emitter model in the rasterized path so this light does not cast shadows from it." },

    // -------------------------------------------------------------------------
    // Light Editor: Local GI Volumes
    // -------------------------------------------------------------------------
    { "local_volume.enabled", "Enabled",
      "Enable this local irradiance volume box for indoor global illumination sampling." },
    { "local_volume.origin", "Origin (u)", "Volume bounding box center in map units." },
    { "local_volume.half_extents", "Half Extents (u)",
      "Half-size along X, Y, and Z in map units (40 u = 1 m)." },

    // -------------------------------------------------------------------------
    // Global Lighting, Sky, Sun, Atmosphere, Fog, Tonemap & HDR (cvars)
    // -------------------------------------------------------------------------
    { "rt_truelight", "Lighting Mode",
      "Select lighting source mode: entity lights, emissive materials, or combined." },
    { "rt_model_lights", "DTAL Models",
      "Light dynamic character models from nearby emissive area geometry." },
    { "rt_level_lights", "DTAL Level Lights",
      "Light static level props and torches from emissive area geometry." },
    { "rt_light_grid", "Light Grid",
      "Cascaded GPU light grid for direct and indirect sampling." },
    { "rt_restir", "Direct ReSTIR",
      "Temporal and spatial direct-light ReSTIR resampling." },
    { "rt_restir_adaptive", "Adaptive ReSTIR",
      "Automatically use multi-sample NEE in simple areas (up to 4 local lights) for softer "
      "penumbrae while keeping Direct ReSTIR in dense multi-light rooms." },
    { "rt_brightness", "Global Brightness",
      "Overall world illumination brightness multiplier." },
    { "rt_globallight_mult", "Global Light Mult",
      "Global multiplier applied to map entity light intensities." },
    { "rt_emis_mapboost", "Emissive Boost",
      "Global radiance boost applied to emissive surface textures." },
    { "rt_emis_light_intensity", "Emissive Intensity",
      "Multiplier for area light intensity emitted by emissive surfaces." },
    { "rt_restir_candidates", "ReSTIR Candidates",
      "Initial candidate sample count for direct ReSTIR." },
    { "rt_physical_sky", "Sky Mode",
      "Select sky rendering: classic sky texture, 6-sided skybox, or procedural sky." },
    { "rt_sky", "Sky Intensity",
      "Overall sky intensity multiplier (visible sky and emitted sky light)." },
    { "rt_sky_brightness", "Sky Brightness",
      "Visible brightness of the sky, skybox, or procedural sky." },
    { "rt_sky_light_mult", "Sky Light Mult",
      "How much light the sky casts on the level, separate from visible sky brightness." },
    { "rt_sky_color", "Sky Tint", "Ambient tint color used for sky illumination." },
    { "rt_sky_atmosphere_density", "Atmosphere Density",
      "Rayleigh and ozone atmosphere optical thickness (0 = space void)." },
    { "rt_sky_mie", "Aerosol Haze (Mie)",
      "Aerosol haze and solar aureole scattering strength." },
    { "rt_sky_ozone", "Ozone Absorption",
      "Chappuis ozone band separating twilight crimson-orange from blue zenith." },
    { "rt_sky_ambient_lod", "Sky Ambient LOD",
      "Mip level used when sampling the sky environment for diffuse ambient light." },
    { "rt_sky_nee", "Sky NEE",
      "Enable explicit next-event sampling of sky illumination." },
    { "rt_sky_time_enable", "Time of Day",
      "Compute sun, moon, and star positions from 24-hour time and enable automatic sky sunlight." },
    { "rt_sky_time", "Hour of Day",
      "Time of day in hours (0 midnight, 6 dawn, 12 noon, 18 sunset)." },
    { "rt_sky_time_speed", "Time Speed",
      "Time-of-day speed in hours per real minute (0 = paused)." },
    { "rt_sky_latitude", "Sky Latitude",
      "Observer latitude in degrees (tilts the solar arc)." },
    { "rt_sky_azimuth", "Sky Azimuth",
      "Compass azimuth offset for sunrise and sunset direction in degrees." },
    { "rt_sky_stars_enable", "Night Stars",
      "Render the procedural 3-tier night starfield." },
    { "rt_sky_stars_density", "Star Density",
      "Count and spatial density of stars across all three magnitude tiers." },
    { "rt_sky_stars", "Star Brightness",
      "Overall star brightness and bright-star glow." },
    { "rt_sky_moon", "Moon Brightness",
      "Moon disc brightness and night cloud illumination." },
    { "rt_sky_moon_color", "Moon Tint", "Tint color of the moon and moonlight." },
    { "rt_sky_moon_size", "Moon Size", "Moon disc angular size multiplier." },
    { "rt_sky_moon_phase", "Moon Phase",
      "Lunar illumination phase (0 new, 0.5 half, 1 full, < 0 auto from sun)." },
    { "rt_physical_sun", "Physical Sun",
      "Enable directional sunlight and sun shadows." },
    { "rt_sky_sun", "Sun Intensity", "Directional sunlight intensity multiplier." },
    { "rt_sky_sun_disc", "Sun Disc Boost",
      "Visual brightness multiplier of the sun disc in the sky." },
    { "rt_sky_sun_color", "Sun Color",
      "Tint color of direct sunlight and the sun disc." },
    { "rt_sky_sun_size", "Sun Disc Size",
      "Visual angular size multiplier of the sun disc." },
    { "rt_sky_sun_pitch", "Sun Pitch", "Sun elevation pitch angle in degrees." },
    { "rt_sky_sun_yaw", "Sun Yaw", "Sun compass yaw angle in degrees." },
    { "rt_sky_clouds", "Volumetric Clouds",
      "Draw volumetric clouds in the procedural sky." },
    { "rt_sky_clouds_color", "Cloud Tint", "Tint color of the volumetric clouds." },
    { "rt_sky_clouds_alpha", "Cloud Opacity", "Cloud layer opacity." },
    { "rt_sky_clouds_coverage", "Cloud Coverage",
      "Fraction of sky covered by clouds." },
    { "rt_sky_clouds_density", "Cloud Density",
      "Optical density of the cloud layer." },
    { "rt_sky_clouds_speed", "Cloud Drift Speed",
      "Cloud wind drift speed multiplier." },
    { "rt_sky_clouds_quality", "Cloud Quality",
      "Volumetric cloud raymarching quality." },
    { "rt_sky_clouds_height", "Cloud Altitude",
      "Cloud layer altitude in world units." },
    { "rt_sky_clouds_thickness", "Cloud Thickness",
      "Cloud layer vertical thickness in world units." },
    { "rt_sky_clouds_scale", "Cloud Scale",
      "Horizontal size of cloud formations, independent of thickness." },
    { "rt_sky_clouds_type", "Cloud Type",
      "Cloud profile: 0 flat stratus, 0.5 cumulus, 1 towering domes." },
    { "rt_sky_clouds_detail", "Cloud Detail",
      "Cauliflower billow detail along cloud edges." },
    { "rt_sky_clouds_softness", "Cloud Softness",
      "Edge crispness (0 sculptural) vs softness (1 velvety)." },
    { "rt_sky_clouds_silver_lining", "Silver Lining",
      "Forward-scatter rim glow around sun and moon." },
    { "rt_sky_cirrus", "Cirrus Clouds",
      "High-altitude ice-crystal cirrus cloud layer." },
    { "rt_sky_cirrus_coverage", "Cirrus Coverage",
      "Cirrus threshold (lower = fuller cover, higher = sparser wisps)." },
    { "rt_sky_cirrus_density", "Cirrus Density",
      "Optical density of the high-altitude cirrus wisps." },
    { "rt_sky_cirrus_height", "Cirrus Altitude",
      "Cirrus layer altitude in world units." },
    { "rt_sky_cirrus_speed", "Cirrus Speed", "Cirrus wind speed multiplier." },
    { "rt_sky_cosmic_preset", "Cosmic Preset",
      "One-click cosmic backdrop and planet system preset (Custom uses manual controls)." },
    { "rt_sky_cosmic_style", "Cosmic Style", "Deep-space cosmic sky backdrop style." },
    { "rt_sky_cosmic_intensity", "Cosmic Intensity",
      "Brightness multiplier for cosmic backdrop." },
    { "rt_sky_cosmic_seed", "Cosmic Seed",
      "Procedural seed for backdrop and planet noise." },
    { "rt_sky_cosmic_scale", "Cosmic Scale",
      "Pattern scale factor for cosmic backdrop." },
    { "rt_sky_space_factor", "Space Factor",
      "Atmosphere blend (0 Earth sky, 1 vacuum space)." },
    { "rt_sky_cosmic_color1", "Cosmic Color 1", "Primary cosmic nebula or galaxy tint." },
    { "rt_sky_cosmic_color2", "Cosmic Color 2", "Secondary cosmic nebula or galaxy tint." },
    { "rt_sky_planet", "Custom Planet",
      "Enable custom 4K planet (overrides slot 0 even when a preset is active)." },
    { "rt_sky_planet_type", "Planet Type", "Analytic planet surface archetype." },
    { "rt_sky_planet_size", "Planet Size", "Planet disc angular size multiplier." },
    { "rt_sky_planet_pitch", "Planet Pitch",
      "Planet vertical pitch in degrees (negative = above horizon)." },
    { "rt_sky_planet_yaw", "Planet Yaw", "Planet compass yaw in degrees." },
    { "rt_sky_planet_rings", "Planet Rings",
      "Render tilted planetary ring system with shadow casting." },
    { "rt_sky_planet_ring_tilt", "Ring Tilt", "Ring plane inclination in degrees." },
    { "rt_sky_godrays", "God Rays",
      "Enable screen-space volumetric sun god rays." },
    { "rt_sky_godrays_intensity", "God Rays Strength",
      "Brightness multiplier for god-ray scattering." },
    { "rt_sky_godrays_sky_threshold", "God Rays Threshold",
      "Sky brightness threshold used to extract ray-casting regions." },
    { "rt_sky_godrays_quality", "God Rays Quality",
      "Sampling quality tier for sun god rays." },
    { "fog", "Volumetric Fog",
      "Enable volumetric level fog scattered by GI, lights, and sun." },
    { "fog_color", "Level Fog Color", "Scattering tint color of volumetric level fog." },
    { "fog_density", "Level Fog Density",
      "Volumetric fog density (0.04 = light mist, 0.12 = dense fog)." },
    { "rt_tonemap", "Tonemapper", "HDR-to-display tone mapping curve." },
    { "rt_auto_exposure", "Auto Exposure",
      "Enable soft automatic eye adaptation." },
    { "rt_exposure_bias", "Exposure Bias", "Manual exposure offset in stops (EV)." },
    { "rt_tonemap_white", "Tonemap White",
      "Reference white luminance level for tone mapping." },
    { "rt_tonemap_chroma", "Tonemap Chroma",
      "Chroma preservation strength in bright highlights." },
    { "rt_tonemap_desat", "Highlight Desat",
      "Desaturation rate as highlights approach white." },
    { "rt_tonemap_max_log", "Max Log Luma",
      "Upper luminance adaptation bound (log2 EV)." },
    { "rt_tonemap_min_log", "Min Log Luma",
      "Lower luminance adaptation bound (log2 EV)." },
    { "rt_hdr_mode", "HDR Output Mode", "Native HDR monitor output format." },
    { "rt_hdr_peak_nits", "HDR Peak Nits",
      "Peak display luminance capability in nits." },
    { "rt_hdr_paper_white", "HDR Paper White",
      "Diffuse SDR white reference brightness in nits for HDR output." },

    // -------------------------------------------------------------------------
    // System, DTAL, GI & Rendering (cvars)
    // -------------------------------------------------------------------------
    { "rt_pause_world", "Pause World",
      "Freeze animated world timers, entities, and particles for inspection." },
    { "rt_dtal_debug", "DTAL Debug View",
      "Visualize direct triangular area lights for world or models." },
    { "rt_dtal_proxy", "DTAL Light Proxies",
      "Build proxy area lights for far or small emissive surfaces." },
    { "rt_dtal_clearance", "DTAL Clearance",
      "Minimum normal offset clearance for emitted area light triangles." },
    { "rt_dtal_minarea", "DTAL Min Area",
      "Minimum triangle area before nearby world emissive faces are merged." },
    { "rt_dtal_proxy_minarea", "DTAL Proxy Min Area",
      "Minimum surface area for generating world area light proxies." },
    { "rt_dtal_proxy_model_minarea", "DTAL Model Proxy Min Area",
      "Minimum surface area for generating dynamic model light proxies." },
    { "rt_dtal_spacing", "DTAL Grid Spacing",
      "Spatial clustering distance for grouping nearby emissive triangles." },
    { "rt_dtal_model_minarea", "DTAL Model Min Area",
      "Minimum emissive triangle area on dynamic models before merging." },
    { "rt_dtal_maxpolys", "DTAL Max Polys",
      "Maximum emissive polygons allowed per world area light group." },
    { "rt_dtal_groups", "DTAL Grouping Mode",
      "Grouping strategy used to cluster world emissive polygons." },
    { "rt_dtal_maxgroups", "DTAL Max Groups",
      "Maximum number of world area light groups built per level." },
    { "rt_level_light_maxpolys", "Level Light Polys",
      "Maximum polygons retained for level flame and torch emitter lights." },
    { "rt_dtal_model_maxpolys", "DTAL Model Max Polys",
      "Maximum emissive polygons retained per dynamic model." },
    { "rt_dtal_model_budget", "DTAL Model Light Budget",
      "Total emissive triangle budget reserved across all dynamic models." },
    { "rt_gi_level", "GI Quality",
      "Global illumination bounce count and spatial resolution." },
    { "rt_sky_sun_bounce_range", "Sun Bounce Range",
      "Maximum ray distance for indirect sunlight bounces." },
    { "rt_sky_sun_bounce_scale", "Sun Bounce Scale",
      "Intensity multiplier for indirect sunlight bounces." },
    { "rt_antifirefly", "Anti-Firefly Clamp",
      "Clamp isolated high-energy indirect GI fireflies." },
    { "rt_emissive_nee", "Emissive NEE",
      "Automatically sample emissive materials and animated shaders as direct and 1-bounce area lights." },
    { "rt_sensit_indir", "GI Sensitivity",
      "Temporal gradient sensitivity for indirect GI (lower gives smoother indirect lighting in dark areas)." },
    { "rt_restir_gi", "ReSTIR GI",
      "Temporal and spatial ReSTIR resampling of 1-bounce indirect GI." },
    { "rt_light_volume", "Light Volume",
      "Cascaded SH4 irradiance volume for diffuse bounce fallback." },
    { "rt_light_volume_rays", "Volume Probe Rays",
      "Probe update ray budget per volume update." },
    { "rt_radiance_cache", "Radiance Cache",
      "World-space hash radiance cache queried by volume probes." },
    { "rt_radiance_cache_split", "Split Cache Passes",
      "Split volume probe updates into visibility and deferred shading passes." },
    { "rt_transparency_froxel", "Transparency Froxel",
      "Frustum-aligned SH4 froxel volume for glass paint, particles, and light shafts." },
    { "rt_transparency_froxel_quality", "Froxel Quality",
      "Transparency froxel grid resolution tier." },
    { "rt_final_gather", "Final Gather",
      "Zero-shading 3-tier Final Gather (screen cache -> radiance cache -> octahedral light volume)." },
    { "rt_final_gather_quality", "Final Gather Quality",
      "Final Gather dispatch resolution divisor." },
    { "rt_ssdo", "Horizon SSDO",
      "Horizon screen-space directional micro-occlusion and bent-normal specular occlusion." },
    { "rt_async_compute", "Async Compute",
      "Overlap Light Volume and Frustum Froxels on the compute queue with primary rays and decals." },
    { "rt_light_volume_weight", "Light Volume Weight",
      "Blend weight of the cascaded irradiance volume in diffuse indirect lighting." },
    { "rt_radiance_cache_cell_size", "Cache Cell Size",
      "World radiance cache cell size in map units (40 u = 1 m)." },
    { "rt_radiance_cache_lod_distance", "Cache LOD Distance",
      "World radiance cache LOD transition distance in map units (40 u = 1 m)." },
    { "rt_radiance_cache_age", "Cache Entry Age",
      "Radiance cache entry lifetime in frames." },
    { "rt_transparency_froxel_blend", "Froxel Blend",
      "Opacity blend factor for the volumetric transparency froxel volume." },
    { "rt_ssdo_strength", "SSDO Strength",
      "Screen-space ambient and specular occlusion crevice strength." },
    { "rt_ssdo_radius", "SSDO Radius",
      "Screen-space micro-occlusion search radius in map units (40 u = 1 m)." },
    { "rt_light_shafts", "Volumetric Shafts",
      "Enable volumetric light shafts across the scene." },
    { "rt_light_shafts_intensity", "Shafts Intensity",
      "Global brightness multiplier for volumetric light shafts." },
    { "rt_light_shafts_resolution", "Shafts Resolution",
      "Raymarching resolution tier for volumetric light shafts." },
    { "rt_upscale_fsr31", "FSR 3.1 Upscaler",
      "FidelityFX Super Resolution 3.1 temporal upscaling mode." },
    { "rt_upscale_fsr4", "FSR 4 ML Upscaler",
      "FidelityFX Super Resolution 4 machine-learning temporal upscaling mode." },
    { "rt_framegen", "Frame Generation",
      "FidelityFX frame interpolation mode: off, ML FSR 4, or analytical FSR 3." },
    { "rt_framegen_async", "FG Async Compute",
      "Allow FidelityFX frame generation workloads to execute asynchronously on compute." },
    { "rt_sharpen", "Sharpening Mode",
      "Select output sharpening filter: off, simple, or AMD CAS." },
    { "rt_renderscale", "Render Scale",
      "Internal ray-tracing resolution percentage." },
    { "rt_denoiser", "Denoiser",
      "Enable spatiotemporal SVGF and ASVGF denoising." },
    { "rt_shadowrays", "Shadow Rays",
      "Shadow rays cast per pixel for direct light evaluation." },
    { "rt_nee_samples", "NEE Samples",
      "Next-event estimation light samples per pixel." },
    { "sensitivity", "Mouse Sensitivity",
      "Camera look speed multiplier in editor fly mode." },
    { "rt_normalmap_stren", "Normal Strength",
      "Global normal-map and bump strength multiplier." },
    { "rt_subd", "GPU Subdivision",
      "Master toggle for explicit stencil-based GPU surface subdivision." },
    { "rt_subd_scheme", "Subd Scheme",
      "Default subdivision scheme for flagged uploads (Loop or auto-quadrangulated Catmull-Clark)." },
    { "rt_subd_level", "Subd Max Level",
      "Global cap on subdivision levels (0 = off, 1 = 4x, 2 = 16x)." },
    { "rt_subd_crease_angle", "Subd Crease Angle",
      "Default hard-edge preservation threshold in degrees." },
    { "rt_subd_phong", "Subd Phong",
      "Default Phong volume-preservation push-out factor (0..1)." },
    { "rt_subd_baked_normals", "Subd Baked Normals",
      "Preserve coarse basis for baked normal maps by default on subdivided meshes." },
    { "rt_subd_lod_near", "Subd LOD2 Distance",
      "Maximum distance in meters for level-2 subdivision." },
    { "rt_subd_lod_far", "Subd LOD1 Distance",
      "Maximum distance in meters for level-1 subdivision." },

    // -------------------------------------------------------------------------
    // Post-Processing (cvars)
    // -------------------------------------------------------------------------
    { "rt_bloom", "Bloom", "Enable screen-space HDR bloom." },
    { "rt_bloom_intensity", "Bloom Intensity",
      "Screen-space HDR bloom halo strength (0 disables bloom)." },
    { "rt_bloom_threshold", "Bloom Threshold",
      "Exposure-normalized HDR luminance threshold where bright elements begin blooming." },
    { "rt_bloom_knee", "Bloom Knee",
      "Soft threshold transition width before full bloom response." },
    { "rt_bloom_scatter", "Bloom Scatter",
      "Mip spread and diffusion falloff across bloom layers." },
    { "rt_bloom_radius", "Bloom Radius",
      "Spatial blur radius of the bloom filter." },
    { "rt_bloom_emis_mult", "Bloom Emissive Mult",
      "Additional bloom boost for emissive surfaces." },
    { "rt_bloom_quality", "Bloom Quality",
      "Sampling quality tier for screen-space bloom." },
    { "rt_distortion", "Screen Distortion",
      "3D heat haze plumes, shockwaves, vortices, and underwater waves." },
    { "rt_distortion_heathaze", "Heat Haze Scale",
      "Refraction multiplier for rising thermal heat haze plumes." },
    { "rt_distortion_shockwave", "Shockwave Scale",
      "Refraction multiplier for radial explosion shockwaves." },
    { "rt_distortion_vortex", "Vortex Scale",
      "Refraction multiplier for swirling vortex fields." },
    { "rt_distortion_chromatic", "Chromatic Spread",
      "Chromatic RGB split inside distortion refraction." },
    { "rt_distortion_max_offset", "Max Offset",
      "Maximum screen-space pixel displacement caused by distortion." },
    { "rt_motionblur", "Motion Blur",
      "Depth-aware velocity blur isolated to moving objects." },
    { "rt_motionblur_intensity", "Blur Intensity",
      "Velocity blur shutter strength." },
    { "rt_motionblur_camera_scale", "Camera Motion Scale",
      "Blend of camera turn blur on top of per-object motion (0 = per-object only)." },
    { "rt_motionblur_max_radius", "Max Blur Radius",
      "Maximum motion blur trail length in pixels." },
    { "rt_motionblur_samples", "Blur Samples",
      "Sample taps evaluated along each motion vector." },
    { "rt_motionblur_weapon", "Blur Weapon",
      "Include the first-person weapon viewmodel in motion blur." },
    { "rt_water_color", "Water Color",
      "Global RGB water absorption tint over 1 meter." },
    { "rt_water_acidcolor", "Acid / Slime Color",
      "Global RGB slime/acid absorption tint over 1 meter." },
    { "rt_water_speed", "Wave Speed",
      "Surface water ripple animation speed in meters per second." },
    { "rt_water_normstren", "Wave Strength",
      "Normal perturbation strength of water surface ripples." },
    { "rt_water_normsharp", "Wave Sharpness",
      "Derivative sharpness multiplier for animated water waves." },
    { "rt_water_scale", "Wave Scale",
      "World-space wave tiling scale in meters." },
    { "rt_underwater", "Underwater Atmosphere",
      "Enable volumetric murk, depth blur, and suspended underwater particles." },
    { "rt_underwater_murk", "Murk Intensity",
      "Brightness and scattering albedo multiplier for water/acid murk." },
    { "rt_underwater_murk_density", "Murk Density",
      "Volumetric extinction density multiplier inside water and acid." },
    { "rt_underwater_murk_softness", "Murk Transition Softness",
      "3D scattering diffusion and cone edge softness inside liquid (0 = crisp, 1 = smooth, 2 = ultra-soft)." },
    { "rt_underwater_blur", "Underwater Blur",
      "Depth-based underwater visual softening strength when submerged." },
    { "rt_underwater_particles", "Suspended Particles",
      "Brightness of ambient floating motes and sediment underwater." },
    { "rt_underwater_particles_density", "Particle Density",
      "Spawn density of suspended underwater motes and particulate." },
    { "rt_caustics", "Water Caustics",
      "Enable refracted underwater and reflected above-water water/acid caustics." },
    { "rt_caustics_intensity", "Caustics Intensity",
      "Primary underwater refracted caustics brightness multiplier." },
    { "rt_caustics_reflected", "Reflected Caustics",
      "Above-water wall and ceiling reflected caustics intensity multiplier." },
    { "rt_caustics_scale", "Caustics Scale",
      "Pattern spatial frequency scale for water and acid caustics." },
    { "rt_caustics_dispersion", "Caustics Dispersion",
      "Chromatic RGB dispersion strength for underwater refracted caustics." },
    { "rt_caustics_max_distance", "Caustics Max Distance",
      "Maximum distance in meters from the liquid surface reached by caustics." },
    { "rt_waterdrops", "Water Droplets",
      "Procedural trickling screen water droplets when surfacing from liquid." },
    { "rt_waterdrops_intensity", "Droplet Intensity",
      "Refractive distortion strength of screen water droplets." },
    { "rt_waterdrops_duration", "Drying Duration",
      "Time in seconds before droplets evaporate from the lens." },
    { "rt_waterdrops_density", "Droplet Density",
      "Number and coverage density of droplets on the screen." },
    { "rt_color_grading", "Color Grading",
      "Filmic white balance, log contrast, vibrance, and lift/gamma/gain." },
    { "rt_grade_temperature", "Temperature", "Warm/cool white balance shift." },
    { "rt_grade_tint", "Tint", "Green/magenta white balance tint shift." },
    { "rt_grade_contrast", "Contrast", "Log-space midtone contrast multiplier." },
    { "rt_grade_contrast_pivot", "Contrast Pivot",
      "Luminance pivot point for log contrast scaling." },
    { "rt_grade_saturation", "Saturation", "Uniform color saturation multiplier." },
    { "rt_grade_vibrance", "Vibrance",
      "Selective saturation boost favoring muted colors." },
    { "rt_grade_lift", "Lift (Shadows)", "RGB shadow offset adjustment." },
    { "rt_grade_gamma", "Gamma (Midtones)", "RGB midtone power adjustment." },
    { "rt_grade_gain", "Gain (Highlights)", "RGB highlight multiplier adjustment." },
    { "rt_chromatic_aberration", "Chromatic Aberr.",
      "Optical lateral chromatic aberration at screen edges." },
    { "rt_local_exposure", "Local Exposure",
      "Edge-preserving bilateral local exposure boost." },
    { "rt_vignette", "Vignette Strength",
      "Peripheral screen edge darkening intensity." },
    { "rt_vignette_start", "Vignette Start",
      "Normalized radius where vignette falloff begins." },
    { "rt_vignette_end", "Vignette End",
      "Normalized radius where vignette reaches full darkening." },
    { "rt_vignette_roundness", "Vignette Roundness",
      "Shape transition between rectangular edges and circular vignette." },
    { "rt_filmgrain", "Film Grain",
      "Photographic perceptual film grain intensity." },
    { "rt_filmgrain_size", "Grain Size",
      "Spatial texel scale of film grain noise." },
    { "rt_sharpen_strength", "Sharpen Strength",
      "Perceptual contrast-adaptive sharpening strength." },

    // -------------------------------------------------------------------------
    // Effects Editor: Heat Haze Volumes
    // -------------------------------------------------------------------------
    { "effect.enabled", "Enabled", "Enable or disable this effect volume." },
    { "effect.name", "Volume Name", "Identifier name of this effect volume." },
    { "effect.shape", "Volume Shape", "3D bounds shape for heat refraction." },
    { "effect.origin", "Origin", "Volume base center in map units." },
    { "effect.size_x", "Size X", "Volume extent along the X axis in meters." },
    { "effect.size_y", "Size Y", "Volume extent along the Y axis in meters." },
    { "effect.size_z", "Size Z", "Volume extent along the Z axis in meters." },
    { "effect.edge_feather", "Edge Feather",
      "Horizontal edge fade width in meters (0 = automatic)." },
    { "effect.radius", "Radius", "Heat plume cylinder radius in meters." },
    { "effect.height", "Height", "Heat plume cylinder height in meters." },
    { "effect.strength", "Strength", "Optical refraction intensity." },
    { "effect.frequency", "Frequency", "Turbulence wave spatial frequency." },
    { "effect.speed", "Speed", "Convection wave drift speed along the cylinder axis." },
    { "effect.dispersion", "Dispersion", "Chromatic shimmer spread." },
    { "effect.group", "Group Tag", "Logical group tag for group editing." },
    { "effect.group_edit", "Group Edit",
      "Edit every effect in the group at once while keeping position, direction, and sprite filters per instance." },
    { "effect.group_by", "Group By", "Which emitters belong to the selected emitter group." },
    { "effect.direction", "Direction", "Emission direction vector." },
    { "effect.preset", "Preset", "Built-in volumetric smoke or GPU particle preset." },
    { "effect.hide_sprites", "Hide Sprites",
      "Suppress matching map sprites spawned inside the suppression radius." },
    { "effect.sync_to_source", "Sync to Source",
      "Only emit in game while the original map sprite or particle entity is active inside the suppression radius." },
    { "effect.suppress_radius", "Suppress Radius",
      "Suppression radius in meters around the effect origin." },
    { "effect.smoke_enabled", "Smoke Enabled",
      "Emit volumetric smoke puffs along the emitter direction." },
    { "effect.smoke_color", "Smoke Color", "Volumetric smoke albedo tint." },
    { "effect.smoke_alpha", "Smoke Alpha", "Volumetric smoke opacity multiplier." },
    { "effect.smoke_density", "Smoke Density", "Volumetric smoke extinction density." },
    { "effect.smoke_spawn_rate", "Smoke Spawn Rate", "Smoke puffs spawned per second." },
    { "effect.smoke_size_start", "Smoke Start Size",
      "Initial radius of spawned smoke puffs in meters." },
    { "effect.smoke_size_end", "Smoke End Size",
      "Final radius of smoke puffs at end of lifetime in meters." },
    { "effect.smoke_speed_min", "Smoke Min Speed", "Minimum initial speed of smoke puffs." },
    { "effect.smoke_speed_max", "Smoke Max Speed", "Maximum initial speed of smoke puffs." },
    { "effect.smoke_cone_angle", "Smoke Cone Angle",
      "Emission cone half-angle spread in radians." },
    { "effect.smoke_life_min", "Smoke Min Life", "Minimum smoke puff lifetime in seconds." },
    { "effect.smoke_life_max", "Smoke Max Life", "Maximum smoke puff lifetime in seconds." },
    { "effect.smoke_drag", "Smoke Drag", "Aerodynamic drag slowing smoke puffs." },
    { "effect.smoke_buoyancy", "Smoke Buoyancy",
      "Vertical buoyancy acceleration applied to smoke puffs." },
    { "effect.smoke_jitter", "Smoke Jitter", "Random spawn position offset radius in meters." },
    { "effect.gpu_curl_noise", "Curl Turbulence",
      "Attach a local curl-noise vector field volume." },
    { "effect.curl_intensity", "Curl Intensity",
      "Acceleration strength of the curl-noise field." },
    { "effect.curl_max_speed", "Curl Max Speed",
      "Maximum particle speed induced by curl turbulence." },
    { "effect.curl_frequency", "Curl Frequency", "Spatial noise frequency of curl turbulence." },
    { "effect.curl_scroll_speed", "Curl Scroll Speed",
      "Scroll speed of curl turbulence over time." },
    { "effect.curl_radius", "Curl Radius",
      "Influence radius of the curl-noise volume in meters." },
    { "effect.layer_enabled", "Layer Enabled", "Enable or mute this GPU particle layer." },
    { "effect.layer_preset", "Layer Preset",
      "Fill this layer from a built-in GPU particle preset." },
    { "effect.render_mode", "Render Mode", "GPU particle rendering shader mode." },
    { "effect.color_start", "Start Color", "Particle tint color at spawn." },
    { "effect.color_end", "End Color", "Particle tint color at end of lifetime." },
    { "effect.alpha_start", "Start Alpha", "Particle opacity at spawn." },
    { "effect.alpha_end", "End Alpha", "Particle opacity at end of lifetime." },
    { "effect.gpu_spawn_rate", "Spawn Rate", "Continuous GPU particles spawned per second." },
    { "effect.gpu_cone_angle", "Cone Angle", "Emission cone half-angle spread in radians." },
    { "effect.gpu_jitter", "Origin Jitter", "Random spawn position offset radius in meters." },
    { "effect.gpu_speed_min", "Min Speed", "Minimum initial particle launch speed." },
    { "effect.gpu_speed_max", "Max Speed", "Maximum initial particle launch speed." },
    { "effect.size_start_min", "Min Start Size",
      "Minimum initial particle radius in meters." },
    { "effect.size_start_max", "Max Start Size",
      "Maximum initial particle radius in meters." },
    { "effect.size_end_scale", "End Size Scale",
      "Particle size multiplier at end of lifetime." },
    { "effect.hdr_emission", "HDR Emission", "Self-emission brightness multiplier." },
    { "effect.core_whiteness", "Core Whiteness",
      "Hot white core blend for bright particles and orbs." },
    { "effect.velocity_stretch", "Velocity Stretch", "Motion-aligned elongation factor." },
    { "effect.gpu_life_min", "Min Lifetime", "Minimum particle lifetime in seconds." },
    { "effect.gpu_life_max", "Max Lifetime", "Maximum particle lifetime in seconds." },
    { "effect.gravity_scale", "Gravity Scale", "Gravity acceleration multiplier." },
    { "effect.gpu_drag", "Drag", "Linear velocity damping factor." },
    { "effect.restitution", "Restitution", "Bounce elasticity on world surfaces." },
    { "effect.friction", "Friction", "Surface sliding friction on collision." },
    { "effect.collide_world", "Collide World",
      "Enable world geometry collisions for particles." },
    { "effect.self_lit", "Self-Lit",
      "Ignore scene lighting and render at full brightness." },
    { "effect.additive_blend", "Additive Blend", "Accumulate particle color additively." },
    { "effect.rest_on_floor", "Rest on Floor",
      "Allow settled particles to rest on horizontal surfaces." },
    { "effect.affected_by_media", "Affected by Media",
      "React to water/slime/lava buoyancy, drag, and liquid exit." },
    { "effect.pop_on_liquid_exit", "Pop on Liquid Exit",
      "Pop bubbles at the water surface with splash droplets." },
    { "effect.keep_sprite_light", "Keep Sprite Light",
      "Keep the original ray-traced light of a hidden sprite." },
    { "effect.heat_haze", "Heat Shimmer",
      "Enable or mute the optical heat-shimmer cylinder aligned along the emitter axis." },
    { "effect.heat_layer_enabled", "Layer Enabled",
      "Enable or mute this Heat Shimmer distortion layer." },
    { "effect.heat_layer_height", "Height",
      "Cylinder length along the effect axis in meters (0 = auto-fit to effect reach)." },
    { "effect.size_scale", "Size Scale",
      "Overall scale multiplier applied to the emitter." },

    // -------------------------------------------------------------------------
    // Entity FX Editor (qray.effects.yaml)
    // -------------------------------------------------------------------------
    { "entity_fx.enabled", "Enabled", "Enable or disable this entity/event binding." },
    { "entity_fx.live_sync", "Live Sync (PlayLevel)", "Keep the editor connected to Play Level and live-save qray.effects.yaml." },
    { "entity_fx.auto_save", "Auto-Save Live", "Automatically write qray.effects.yaml 150ms after an edit during Play Level." },
    { "entity_fx.preview_light", "Preview Light", "Show the viewport preview fill light." },
    { "entity_fx.preview_autorotate", "Auto-Rotate", "Slowly rotate the preview model." },
    { "entity_fx.name", "Binding Name", "Display name of this entity effect binding." },
    { "entity_fx.section", "Section", "YAML section for this binding: entity effects or event bindings." },
    { "entity_fx.match_type", "Match Type", "Key type to match: classname, model, particle declaration, or event." },
    { "entity_fx.match", "Match Pattern", "Target classname, model path, particle decl or event name (supports * wildcards)." },
    { "entity_fx.event_filter", "Event Filter", "Optional sub-event filter (e.g. fly, impact, muzzle)." },
    { "entity_fx.hide_original", "Hide Original Effect", "Suppress the game's original model sprite, particles, or effect." },
    { "entity_fx.keep_original_light", "Keep Original Light", "Keep the original effect light when hiding the original effect." },
    { "entity_fx.scale", "Master Scale", "Global spatial scale multiplier applied to all slots in this binding." },
    { "entity_fx.slot.enabled", "Slot Enabled", "Enable or mute this effect layer." },
    { "entity_fx.slot.name", "Slot Name", "Identifier name of this effect layer." },
    { "entity_fx.slot.type", "Slot Type", "Layer type: GPU particles, volumetric smoke, distortion, or light flash." },
    { "entity_fx.slot.trigger", "Trigger", "When this layer plays: continuous, trail distance, on spawn, on impact, or on death." },
    { "entity_fx.slot.attach_tag", "Attach Tag", "Optional bone or tag name resolved by the host engine." },
    { "entity_fx.slot.offset", "Offset", "Layer offset from the entity origin in meters." },
    { "entity_fx.slot.offset_space", "Offset Space", "Whether offset is local to the entity or world space." },
    { "entity_fx.slot.direction", "Direction", "Layer emission axis vector." },
    { "entity_fx.slot.direction_mode", "Direction Mode", "How the emission axis aligns: local, velocity, reverse velocity, surface normal, or world." },
    { "entity_fx.slot.scale", "Slot Scale", "Per-layer scale multiplier." },
    { "entity_fx.slot.delay", "Delay", "Seconds to delay this layer after its trigger fires." },
    { "entity_fx.slot.duration", "Duration", "Active duration in seconds for timed event layers (0 = single burst)." },
    { "entity_fx.smoke_enabled", "Smoke Enabled", "Emit volumetric smoke from this slot." },
    { "entity_fx.smoke_color", "Smoke Color", "Volumetric smoke albedo tint." },
    { "entity_fx.smoke_alpha", "Smoke Alpha", "Volumetric smoke opacity multiplier." },
    { "entity_fx.smoke_density", "Smoke Density", "Volumetric smoke extinction density." },
    { "entity_fx.smoke_spawn_rate", "Smoke Spawn Rate", "Smoke puffs emitted per second." },
    { "entity_fx.smoke_size_start", "Smoke Start Size", "Initial smoke puff radius in meters." },
    { "entity_fx.smoke_size_end", "Smoke End Size", "Final smoke puff radius in meters." },
    { "entity_fx.smoke_speed_min", "Smoke Min Speed", "Minimum initial smoke puff speed." },
    { "entity_fx.smoke_speed_max", "Smoke Max Speed", "Maximum initial smoke puff speed." },
    { "entity_fx.smoke_cone_angle", "Smoke Cone Angle", "Smoke emission cone half-angle in radians." },
    { "entity_fx.smoke_life_min", "Smoke Min Life", "Minimum smoke puff lifetime in seconds." },
    { "entity_fx.smoke_life_max", "Smoke Max Life", "Maximum smoke puff lifetime in seconds." },
    { "entity_fx.smoke_drag", "Smoke Drag", "Aerodynamic drag slowing smoke puffs." },
    { "entity_fx.smoke_buoyancy", "Smoke Buoyancy", "Vertical buoyancy acceleration for smoke puffs." },
    { "entity_fx.smoke_jitter", "Smoke Jitter", "Random smoke spawn jitter radius in meters." },
    { "entity_fx.smoke_burst_count", "Smoke Burst Count", "Number of puffs emitted per burst/trail step." },
    { "entity_fx.smoke_emit_per_meter", "Smoke Emit / Meter", "Trail emission density per meter traveled." },
    { "entity_fx.gpu_enabled", "GPU Enabled", "Emit GPU particles from this slot." },
    { "entity_fx.gpu_render_mode", "Render Mode", "GPU particle rendering shader mode." },
    { "entity_fx.gpu_color_start", "Start Color", "Particle tint color at spawn." },
    { "entity_fx.gpu_color_end", "End Color", "Particle tint color at end of lifetime." },
    { "entity_fx.gpu_alpha_start", "Start Alpha", "Particle opacity at spawn." },
    { "entity_fx.gpu_alpha_end", "End Alpha", "Particle opacity at end of lifetime." },
    { "entity_fx.gpu_spawn_rate", "Spawn Rate", "Continuous GPU particles spawned per second." },
    { "entity_fx.gpu_cone_angle", "Cone Angle", "GPU emission cone half-angle in radians." },
    { "entity_fx.gpu_jitter", "Origin Jitter", "GPU particle spawn jitter radius in meters." },
    { "entity_fx.gpu_speed_min", "Min Speed", "Minimum initial GPU particle speed." },
    { "entity_fx.gpu_speed_max", "Max Speed", "Maximum initial GPU particle speed." },
    { "entity_fx.gpu_size_start_min", "Min Start Size", "Minimum initial particle size in meters." },
    { "entity_fx.gpu_size_start_max", "Max Start Size", "Maximum initial particle size in meters." },
    { "entity_fx.gpu_size_end_scale", "End Size Scale", "Particle size multiplier at end of lifetime." },
    { "entity_fx.gpu_emission", "HDR Emission", "Self-emission brightness multiplier." },
    { "entity_fx.gpu_core_whiteness", "Core Whiteness", "Hot white core blend for bright particles." },
    { "entity_fx.gpu_velocity_stretch", "Velocity Stretch", "Motion-aligned elongation factor." },
    { "entity_fx.gpu_life_min", "Min Lifetime", "Minimum GPU particle lifetime in seconds." },
    { "entity_fx.gpu_life_max", "Max Lifetime", "Maximum GPU particle lifetime in seconds." },
    { "entity_fx.gpu_gravity_scale", "Gravity Scale", "Gravity acceleration multiplier." },
    { "entity_fx.gpu_drag", "Drag", "Linear velocity damping factor." },
    { "entity_fx.gpu_restitution", "Restitution", "Bounce elasticity on world surfaces." },
    { "entity_fx.gpu_friction", "Friction", "Surface sliding friction on collision." },
    { "entity_fx.gpu_collide_world", "Collide World", "Enable GPU particle collisions with world geometry." },
    { "entity_fx.gpu_self_lit", "Self-Lit", "Ignore scene lighting and render at full brightness." },
    { "entity_fx.gpu_additive_blend", "Additive Blend", "Accumulate particle color additively." },
    { "entity_fx.gpu_burst_count", "Burst Count", "Particles spawned per burst or trail step." },
    { "entity_fx.gpu_emit_per_meter", "Emit / Meter", "Trail burst density per meter traveled." },
    { "entity_fx.gpu_inherit_velocity", "Inherit Velocity", "Fraction of source entity velocity added to particle speed." },
    { "entity_fx.gpu_spin_speed", "Spin Speed", "Particle angular spin speed in radians/second." },
    { "entity_fx.gpu_curl", "Curl Turbulence", "Attach a local curl-noise vector field volume." },
    { "entity_fx.gpu_curl_intensity", "Curl Intensity", "Acceleration strength of the curl-noise field." },
    { "entity_fx.gpu_curl_max_speed", "Curl Max Speed", "Maximum particle speed induced by curl turbulence." },
    { "entity_fx.gpu_curl_frequency", "Curl Frequency", "Spatial noise frequency of curl turbulence." },
    { "entity_fx.gpu_curl_scroll_speed", "Curl Scroll Speed", "Scroll speed of curl turbulence over time." },
    { "entity_fx.gpu_curl_radius", "Curl Radius", "Influence radius of the curl-noise volume in meters." },
    { "entity_fx.dist_type", "Distortion Type", "Optical distortion primitive: heat haze, shockwave, vortex, or heat box." },
    { "entity_fx.dist_radius", "Radius", "Distortion radius in meters." },
    { "entity_fx.dist_radius_end", "End Radius", "Distortion radius at end of duration in meters." },
    { "entity_fx.dist_height", "Height", "Distortion plume height in meters." },
    { "entity_fx.dist_size_x", "Size X", "Heat box extent along X in meters." },
    { "entity_fx.dist_size_y", "Size Y", "Heat box extent along Y in meters." },
    { "entity_fx.dist_size_z", "Size Z", "Heat box extent along Z in meters." },
    { "entity_fx.dist_strength", "Strength", "Optical refraction intensity." },
    { "entity_fx.dist_frequency", "Frequency", "Turbulence wave spatial frequency." },
    { "entity_fx.dist_speed", "Speed", "Rising convection or swirl speed." },
    { "entity_fx.dist_dispersion", "Dispersion", "Chromatic shimmer spread." },
    { "entity_fx.dist_rim_highlight", "Rim Highlight", "Bright ring highlight on shockwave edges." },
    { "entity_fx.dist_fade", "Fade", "Continuous distortion fade multiplier." },
    { "entity_fx.light_color", "Light Color", "Dynamic light flash tint color." },
    { "entity_fx.light_intensity", "Intensity", "Dynamic light radiance in SDK meter units." },
    { "entity_fx.light_radius", "Radius", "Dynamic light source radius in meters." },
    { "entity_fx.light_spot", "Spot Light", "Emit a spot cone light instead of a point light." },
    { "entity_fx.light_angle_inner", "Inner Angle", "Spot light inner cone half-angle in degrees." },
    { "entity_fx.light_angle_outer", "Outer Angle", "Spot light outer cone half-angle in degrees." },
    { "entity_fx.light_flicker_amp", "Flicker Amp", "Continuous light flicker amplitude." },
    { "entity_fx.light_flicker_freq", "Flicker Freq", "Continuous light flicker frequency in Hz." },
    { "entity_fx.light_decay_power", "Decay Power", "Timed light flash intensity decay exponent." },
    { "entity_fx.light_shafts", "Light Shafts", "Enable volumetric light shafts on this light." },
    { "entity_fx.light_shafts_power", "Shafts Power", "Volumetric light shafts power multiplier." },
    { "entity_fx.light_shafts_distance", "Shafts Distance", "Volumetric light shafts emission distance in meters." },
    { "entity_fx.light_shafts_falloff", "Shafts Falloff", "Volumetric light shafts distance falloff." },

    // -------------------------------------------------------------------------
    // Particles & VFX Editor: Burst Tester & Emitters
    // -------------------------------------------------------------------------
    { "particle.gizmo_tool", "Gizmo Tool",
      "Viewport gizmo manipulation mode for emitters and vector fields." },
    { "particle.click_to_burst", "Click to Burst",
      "Trigger the selected burst preset when picking a surface in the viewport." },
    { "particle.burst_preset", "Burst Preset",
      "Preset effect spawned by surface burst tests." },
    { "particle.burst_scale", "Burst Scale",
      "Overall scale multiplier applied to the test burst." },
    { "particle.impact_energy", "Impact Energy",
      "Multiplies splash speed and crown energy." },
    { "particle.hdr_brightness", "HDR Brightness",
      "Scales burst HDR emission into optical Bloom and tonemapping." },
    { "particle.name", "Emitter Name", "Unique display name for this particle emitter." },
    { "particle.apply_preset", "Apply Preset",
      "Overwrite emitter parameters with a built-in particle preset." },
    { "particle.enabled", "Enabled",
      "Enable continuous spawning and bursts from this emitter." },
    { "particle.origin", "Origin",
      "World-space emitter spawn position in map units." },
    { "particle.direction", "Direction", "Primary emission direction vector." },
    { "particle.cone_half_angle", "Cone Half Angle",
      "Emission cone half-angle spread in degrees." },
    { "particle.spawn_rate", "Spawn Rate", "Continuous particles spawned per second." },
    { "particle.burst_count", "Burst Count",
      "Number of particles emitted per instant burst." },
    { "particle.origin_jitter", "Origin Jitter",
      "Random spherical position offset around the origin in map units." },
    { "particle.spawn_box_half_extents", "Spawn Box Extents",
      "Half-extents of the spawn volume box in map units." },
    { "particle.speed_min", "Min Speed",
      "Minimum initial particle launch speed in map units/s." },
    { "particle.speed_max", "Max Speed",
      "Maximum initial particle launch speed in map units/s." },
    { "particle.render_mode", "Render Mode",
      "Geometric representation used to draw spawned particles." },
    { "particle.size_min", "Min Size",
      "Minimum initial particle radius in map units." },
    { "particle.size_max", "Max Size",
      "Maximum initial particle radius in map units." },
    { "particle.size_end_scale", "End Size Scale",
      "Final size multiplier reached at the end of particle lifetime." },
    { "particle.velocity_stretch", "Velocity Stretch",
      "Streak elongation factor proportional to particle velocity." },
    { "particle.lifetime_min", "Min Lifetime",
      "Minimum particle lifetime in seconds." },
    { "particle.lifetime_max", "Max Lifetime",
      "Maximum particle lifetime in seconds." },
    { "particle.gravity_scale", "Gravity Scale",
      "Multiplier applied to world gravity for this emitter's particles." },
    { "particle.drag", "Air Drag", "Aerodynamic velocity damping coefficient." },
    { "particle.restitution", "Restitution",
      "Bounce elasticity when particles collide with world surfaces." },
    { "particle.friction", "Surface Friction",
      "Tangential sliding friction applied on world contact." },
    { "particle.color_start", "Start Color", "Initial particle albedo tint at spawn." },
    { "particle.color_end", "End Color",
      "Target particle tint faded toward at end of life." },
    { "particle.hdr_emission", "HDR Emission",
      "Linear HDR self-emission strength (values above ~10 trigger optical HDR Bloom halos)." },
    { "particle.spin_speed", "Spin Speed",
      "Angular rotation speed around particle axis in rad/s." },
    { "particle.collide_world", "Collide World",
      "Enable GPU depth and world collision testing for spawned particles." },
    { "particle.rest_on_floor", "Rest on Floor",
      "Let settled particles come to rest on horizontal surfaces." },
    { "particle.kill_on_collision", "Kill on Impact",
      "Destroy particles immediately on first world collision." },
    { "particle.kill_on_liquid_entry", "Kill on Liquid",
      "Destroy particles when entering water, slime, or lava." },
    { "particle.shatter_on_collision", "Shatter on Impact",
      "Split particles into secondary fragments upon world impact." },
    { "particle.soft_depth_fade", "Soft Depth Fade",
      "Fade particle edges smoothly against nearby solid geometry." },
    { "particle.affected_by_fields", "Use Vector Fields",
      "Apply forces from 3D vector fields to these particles." },
    { "particle.self_lit", "Self Lit",
      "Bypass scene lighting and shade particles from their own color and emission." },
    { "particle.additive_blend", "Additive Blend",
      "Composite particles additively instead of alpha-blending." },
    { "particle.affected_by_media", "Medium Physics",
      "Enable buoyancy, drag, quench, and turbulence inside liquid media." },
    { "particle.extinguish_in_liquid", "Extinguish Liquid",
      "Suppress glowing sparks and embers upon entering liquid." },
    { "particle.pop_on_liquid_exit", "Pop on Exit",
      "Apply upward pop impulse when buoyant particles break the surface." },
    { "particle.float_on_surface", "Float on Surface",
      "Hold buoyant particles near the liquid free surface." },
    { "particle.no_floor_rest_in_liquid", "No Rest in Liquid",
      "Prevent particles from freezing at rest while submerged." },
    { "particle.buoyancy", "Buoyancy",
      "Upward buoyancy multiplier relative to medium density." },
    { "particle.medium_drag_scale", "Medium Drag Scale",
      "Multiplier on liquid viscosity drag acting on particles." },
    { "particle.quench_rate", "Quench Rate",
      "Rate at which submerged particles cool and lose emission." },
    { "particle.hazard_decay_rate", "Hazard Decay Rate",
      "Rate at which corrosive or thermal hazards erode particle life." },
    { "particle.entry_speed_retention", "Entry Speed Keep",
      "Fraction of velocity retained upon crossing a liquid surface." },
    { "particle.medium_turbulence_scale", "Medium Turbulence",
      "Multiplier on underwater curl turbulence acting on particles." },
    { "particle.leave_surface_stain", "Surface Stains",
      "Leave persistent wet, pigmented, or hot stains where particles hit static geometry." },
    { "particle.stain_kind", "Stain Kind",
      "Physical stain preset (blood, acid, water, lava, scorch, or custom)." },
    { "particle.stain_radius", "Stain Radius",
      "Stain decal radius in map units (0 derives from particle size)." },
    { "particle.stain_opacity", "Stain Opacity",
      "Visibility strength of deposited surface stains." },
    { "particle.stain_wetness", "Stain Wetness",
      "Surface wetness and glossiness added by the stain." },
    { "particle.stain_heat", "Stain Heat",
      "Thermal glow intensity stored in hot stains." },
    { "particle.stain_color", "Stain Color",
      "Custom pigment tint for surface stains." },
    { "particle.light_style_mode", "Light Style Mode",
      "Synchronization mode driving particle bursts or rate from animated light styles." },
    { "particle.auto_nearest_light", "Auto Nearest Light",
      "Automatically follow the nearest animated light on the map (<= 256 u)." },
    { "particle.style_preset", "Style Preset",
      "Animated light style pattern preset to synchronize with." },
    { "particle.style_index", "Style Index",
      "Light style slot index (0..63; 12..63 are custom switchable styles)." },
    { "particle.style_threshold", "Style Threshold",
      "Brightness delta or cutoff threshold controlling light-synced emission or bursts." },
    { "particle.style_cooldown", "Style Cooldown",
      "Minimum seconds between short-circuit spark bursts." },
    { "particle.preview_light_styles", "Preview Styles",
      "Animate light styles in real time inside the editor viewport." },

    // -------------------------------------------------------------------------
    // Particles & VFX Editor: 3D Vector Fields
    // -------------------------------------------------------------------------
    { "vfield.name", "Field Name", "Identifier name of this 3D vector field." },
    { "vfield.enabled", "Enabled",
      "Enable or disable forces from this vector field." },
    { "vfield.kind", "Field Kind",
      "Force evaluation model (3D LUT, curl noise, vortex, point force, or directional)." },
    { "vfield.fga_path", "FGA File Path",
      "Asset path to the 3D fluid grid (.fga) velocity table." },
    { "vfield.center", "Center",
      "World-space center of the vector field volume in map units." },
    { "vfield.half_extents", "Half Extents",
      "Volume half-extents along X, Y, and Z in map units." },
    { "vfield.angles_deg", "Rotation Angles",
      "Local volume orientation angles (pitch, yaw, roll) in degrees." },
    { "vfield.axis", "Force Axis", "Local directional or vortex axis vector." },
    { "vfield.intensity", "Field Intensity",
      "Acceleration strength applied to particles inside the volume." },
    { "vfield.max_speed", "Max Speed",
      "Maximum particle speed limit induced by this vector field in map units/s." },
    { "vfield.tightness", "Tightness",
      "Velocity alignment damping pulling particles toward the field flow." },
    { "vfield.edge_falloff", "Edge Falloff",
      "Normalized boundary falloff width smoothing force near volume edges." },
    { "vfield.curl_frequency", "Curl Frequency",
      "Spatial noise frequency for procedural curl turbulence (1/u)." },
    { "vfield.curl_scroll_speed", "Curl Scroll Speed",
      "Scroll speed of procedural curl turbulence in map units/s." },

    // -------------------------------------------------------------------------
    // Placeable Models (Decorations) Editor
    // -------------------------------------------------------------------------
    { "decoration.align_to_normal", "Align to Normal",
      "Rotate placed model to face out from angled walls." },
    { "decoration.normal_offset", "Normal Offset",
      "Offset along the surface normal when placing on click." },
    { "decoration.enabled", "Enabled", "Show or hide this placed model." },
    { "decoration.name", "Model Name", "Optional identifier name for this placed model." },
    { "decoration.model", "Model Asset", "Relative model asset path inside the mod or game." },
    { "decoration.origin", "Origin", "World position in map units." },
    { "decoration.angles", "Angles", "Pitch, yaw, and roll orientation angles in degrees." },
    { "decoration.scale", "Scale", "Uniform model scale multiplier." },
    { "decoration.skin", "Skin", "Model skin index." },
    { "decoration.frame", "Frame", "Pose or frame-group index." },
    { "decoration.animate", "Animate",
      "Animate pose sequence using native timings or FPS override." },
    { "decoration.fps", "Animation FPS",
      "Playback frame rate override (0 uses native model timing)." },

    // -------------------------------------------------------------------------
    // Physics / Dismemberment Editor
    // -------------------------------------------------------------------------
    { "physics.collision_boxes", "Collision Boxes",
      "Draw semi-transparent colored wireframes of real physics colliders (AABBs, Jolt convex "
      "hulls and destruction chunks, and host map prop collision shells) across the 3D scene and "
      "model preview." },
    { "physics.gib_tier", "Gib Tier",
      "Dismemberment complexity tier for this character model." },
    { "physics.ref_frame", "Reference Frame",
      "Static calm pose frame where cut planes are anchored." },
    { "physics.anim_frame", "Preview Frame",
      "Inspect slices across walk, attack, and death animation poses." },
    { "physics.preview_zone", "Preview Zone",
      "Which dismemberment hit zone to preview on the model." },
    { "physics.explode_amount", "Explode Preview",
      "Separate severed pieces in the 3D preview in map units." },
    { "physics.grey_lighting", "Clay Shading",
      "Neutral matte grey clay shader to inspect cut seams and caps." },
    { "physics.highlight_selected", "Highlight Piece",
      "Warm-tint the piece detached by the selected cut." },
    { "physics.cut_kind", "Cut Kind", "Body part category for this cut plane." },
    { "physics.cut_zone", "Zone Rule", "Hit zone trigger rule for this cut." },
    { "physics.cut_parent", "Parent Piece",
      "Hierarchy parent piece to which this cut attaches." },
    { "physics.cut_pos", "Position", "Local cut plane center in map units." },
    { "physics.cut_rot", "Rotation",
      "Absolute cut plane rotation angles in degrees." },
    { "physics.gizmo_space", "Gizmo Space",
      "Coordinate space used by the viewport transform gizmo." },
    { "physics.card_width", "Card Width", "Lateral cut card width in map units." },
    { "physics.card_height", "Card Height", "Lateral cut card height in map units." },
    { "overlay.category", "Category",
      "Universal overlay classification (Decal, Signage, Fake Shadow, Fake Flare, Sprite / FX)." },
    { "overlay.visibility", "Visibility",
      "Per-instance visibility override relative to category cleanup presets." },
    { "overlay.opacity", "Opacity",
      "Opacity or darken strength multiplier applied to this overlay instance." },
    { "overlay.blend_mode", "Blend Mode",
      "Compositing blend mode override (Default, Alpha, Darken, Additive, Cutout, Black Matte, "
      "White Matte, Screen)." },
    { "overlay.normal_offset", "Normal Offset",
      "Surface-normal push in map units to eliminate Z-fighting." },
    { "overlay.promote_traced", "Traced PBR",
      "Promote this overlay into ray-traced static BVH geometry with full PBR material support." },
    { "overlay.decal_name", "Name", "Identifier for this authored decal instance." },
    { "overlay.decal_texture", "Texture", "Texture or shader path used for this authored decal." },
    { "overlay.decal_origin", "Origin", "World-space center position in map units." },
    { "overlay.decal_normal", "Normal", "Surface projection normal direction." },
    { "overlay.decal_width", "Width", "Projected decal width in map units." },
    { "overlay.decal_height", "Height", "Projected decal height in map units." },
    { "overlay.decal_depth", "Depth", "Projection clipping depth along the normal in map units." },
    { "overlay.decal_rotation", "Rotation", "In-plane rotation angle around the normal in degrees." },
    { "overlay.decal_clip", "Clip to Surface",
      "Clip decal geometry to underlying static world triangles using a projection prism." },
    { "overlay.decal_two_sided", "Two-Sided",
      "Generate front and back faces so the decal renders from both sides." },
    { "overlay.decal_enabled", "Enabled", "Toggle rendering of this authored decal." },
    { "overlay.show_bounds", "Show Bounds",
      "Draw category-colored 3D bounding boxes for overlays in the viewport." },
    { "overlay.show_hidden", "Show Hidden / Deleted",
      "Keep hidden and deleted overlay instances listed for one-click restore." },
    { "overlay.modified_only", "Modified Only",
      "Show only overlay instances that carry per-instance edits." },
    { "overlay.instance_enabled", "Instance Enabled",
      "Enable or disable this decal/overlay instance independently of its global material." },
    { "overlay.group", "Decal Group",
      "Level decal group controlling shared visibility, emission and tint color." },
    { "overlay.tint_color", "Glow / Tint Color",
      "Per-instance color tint/glow override (overrides group and host instance color)." },
    { "overlay.emissive_scale", "Emissive Scale",
      "Emissive brightness multiplier applied to this decal/overlay instance." },
    { "overlay.allow_emissive", "Allow Emissive",
      "Allow or suppress emissive radiance and glow for this decal/overlay instance." },
    { "overlay.group_enabled", "Group Enabled",
      "Enable or disable all decals/overlays assigned to this decal group." },
    { "overlay.group_emissive", "Group Emissive",
      "Allow or suppress light emission for all decals/overlays in this decal group." },
    { "overlay.group_color", "Group Color",
      "Shared RGB tint/glow color override for group members without a per-instance color." },
    { "overlay.group_emissive_scale", "Group Glow Scale",
      "Emissive intensity multiplier applied to all members of this decal group." },
    { "surface.instance_enabled", "Surface Enabled",
      "Enable or disable only the selected surface island(s)/face(s) in BVH render and DTAL without altering the global material." },
    { "surface.allow_dtal", "Generate DTAL",
      "Allow or suppress DTAL area-light generation for the selected surface island(s)/face(s)." },
    { "surface.generate_as", "Generate as",
      "Emit lighting for the selected surface island(s)/face(s) as DTAL area lights (default), merged centroid DLIGHT(s), or None." },
    { "surface.dlight_radius", "DLIGHT Min Radius",
      "Merge nearby DLIGHT surfaces of this type within <= radius (level units) into 1 centroid DLIGHT." },
    { "surface.group", "Surface Group",
      "Assign the selected surface island(s)/face(s) to a level surface group (e.g. hidden)." },
    { "surface.pick_granularity", "Pick Granularity",
      "Choose whether viewport clicks and marquee boxes select connected spatial islands or individual polygons." },
    { "surface.show_disabled", "Show & Pick Disabled Surfaces",
      "Draw outlines for disabled surfaces in the viewport and allow raycasts to pick them." },
    { "surface.group_enabled", "Group Enabled",
      "Enable or disable all surfaces assigned to this surface group in render and DTAL." },
    { "surface.group_dtal", "Group DTAL",
      "Allow or suppress DTAL area-light generation for all surfaces in this group." },
    { "surface.group_generate_as", "Group Generate as",
      "Emit lighting for surfaces in this group as DTAL area lights (default), merged centroid DLIGHT(s), or None." },
    { "surface.group_dlight_radius", "Group DLIGHT Min Radius",
      "Merge nearby DLIGHT surfaces in this group within <= radius (level units) into 1 centroid DLIGHT." },
    { "surface.group_emissive", "Group Emissive",
      "Override surface self-illumination for this group (Inherit follows global material; Force Off also disables inherited DTAL unless explicitly forced on)." },
    { "surface.group_emissive_factor", "Group Emissive Factor",
      "Override emissive glow intensity multiplier for surfaces in this group." },
    { "surface.group_emissive_color", "Group Emissive Color",
      "Recolor glowing emissive pixels on surfaces in this group (also tints area light unless Light Color is set separately)." },
    { "surface.group_is_light", "Group Cast Area Light",
      "Override DTAL area-light emission for surfaces in this group independently of the global material." },
    { "surface.group_light_color", "Group Light Color",
      "Override DTAL area-light color for this group (also tints surface glow unless Emissive Color is set separately)." },
    { "surface.group_light_brightness", "Group Light Brightness",
      "Override DTAL area-light brightness multiplier for surfaces in this group." },
    { "surface.group_light_min_area", "Group Min Area",
      "Override DTAL minimum quad/polygon area threshold for surfaces in this group." },
    { "surface.group_light_focus", "Group Light Focus",
      "Override DTAL spotlight cone half-angle in degrees (0-90) for surfaces in this group." },
    { "surface.group_light_focus_soft", "Group Focus Soft",
      "Override DTAL spotlight soft penumbra angle in degrees for surfaces in this group." },
    { "surface.group_light_projector", "Group Projector",
      "Treat surfaces in this group as crisp projector area lights." },
    { "surface.group_light_shafts", "Group Light Shafts",
      "Enable volumetric light shafts from area lights belonging to this group." },
    { "surface.group_light_shafts_power", "Group Shafts Power",
      "Override volumetric light shaft intensity for surfaces in this group." },
    { "surface.group_light_shafts_distance", "Group Shafts Distance",
      "Override maximum light shaft trace distance (0 = auto) for surfaces in this group." },
    { "surface.group_light_shafts_falloff", "Group Shafts Falloff",
      "Override light shaft distance attenuation curve for surfaces in this group." },
    { "surface.group_base_tint", "Group Surface Tint",
      "Multiply the entire surface albedo tint (useful for non-emissive surfaces as well as lamps)." },
    { "surface.group_base_factor", "Group Base Factor",
      "Override base albedo brightness multiplier for surfaces in this group." },
    { "surface.group_gloss", "Group Gloss",
      "Override specular gloss/roughness evaluation for surfaces in this group." },
    { "surface.group_roughness", "Group Roughness",
      "Override scalar surface roughness for surfaces in this group." },
    { "surface.group_metalness", "Group Metalness",
      "Override metallic factor for surfaces in this group." },
};

struct TransparentStringHash
{
    using is_transparent = void;

    size_t operator()(std::string_view sv) const noexcept
    {
        return std::hash<std::string_view>{}(sv);
    }
};

using SpecLookupMap =
    std::unordered_map<std::string, EditorFieldSpec, TransparentStringHash, std::equal_to<>>;

struct RegisteredLocale
{
    std::string code;
    std::string displayName;
    std::vector<EditorFieldSpec> entries;
};

struct FieldCatalogState
{
    bool initialized = false;
    std::string activeCode = kDefaultLocaleCode;
    SpecLookupMap defaultMap;
    SpecLookupMap activeMap;
    std::vector<RegisteredLocale> locales;
};

FieldCatalogState &CatalogState()
{
    static FieldCatalogState s_state;
    return s_state;
}

void BuildLookupMap(const EditorFieldSpec *entries, size_t count, SpecLookupMap &outMap)
{
    outMap.clear();
    if (entries == nullptr || count == 0u)
    {
        return;
    }

    outMap.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        const EditorFieldSpec &spec = entries[i];
        if (spec.id != nullptr && spec.id[0] != '\0')
        {
            outMap.insert_or_assign(std::string(spec.id), spec);
        }
    }
}

void EnsureCatalogInitialized()
{
    FieldCatalogState &state = CatalogState();
    if (state.initialized)
    {
        return;
    }

    BuildLookupMap(kDefaultEnglishFields, std::size(kDefaultEnglishFields), state.defaultMap);
    state.initialized = true;
}

const EditorFieldSpec *FindDefaultFieldSpec(std::string_view id)
{
    EnsureCatalogInitialized();
    const FieldCatalogState &state = CatalogState();
    const auto defaultIt = state.defaultMap.find(id);
    return defaultIt != state.defaultMap.end() ? &defaultIt->second : nullptr;
}

RegisteredLocale *FindLocaleMutable(std::string_view code)
{
    FieldCatalogState &state = CatalogState();
    for (RegisteredLocale &loc : state.locales)
    {
        if (loc.code == code)
        {
            return &loc;
        }
    }
    return nullptr;
}

} // namespace

const EditorFieldSpec *EditorFindFieldSpec(std::string_view id)
{
    if (id.empty())
    {
        return nullptr;
    }

    EnsureCatalogInitialized();
    const FieldCatalogState &state = CatalogState();
    if (state.activeCode != kDefaultLocaleCode)
    {
        const auto activeIt = state.activeMap.find(id);
        if (activeIt != state.activeMap.end())
        {
            return &activeIt->second;
        }
    }

    return FindDefaultFieldSpec(id);
}

const char *EditorFieldDisplayName(const char *id)
{
    if (id == nullptr)
    {
        return "";
    }

    const EditorFieldSpec *spec = EditorFindFieldSpec(id);
    if (spec != nullptr && spec->name != nullptr && spec->name[0] != '\0')
    {
        return spec->name;
    }

    const EditorFieldSpec *fallbackSpec = FindDefaultFieldSpec(id);
    if (fallbackSpec != nullptr && fallbackSpec->name != nullptr && fallbackSpec->name[0] != '\0')
    {
        return fallbackSpec->name;
    }
    return id;
}

const char *EditorFieldDescription(const char *id, const char *overrideTooltip)
{
    if (overrideTooltip != nullptr && overrideTooltip[0] != '\0')
    {
        return overrideTooltip;
    }

    if (id == nullptr || id[0] == '\0')
    {
        return nullptr;
    }

    const EditorFieldSpec *spec = EditorFindFieldSpec(id);
    if (spec != nullptr && spec->description != nullptr && spec->description[0] != '\0')
    {
        return spec->description;
    }

    const EditorFieldSpec *fallbackSpec = FindDefaultFieldSpec(id);
    if (fallbackSpec != nullptr && fallbackSpec->description != nullptr &&
        fallbackSpec->description[0] != '\0')
    {
        return fallbackSpec->description;
    }
    return nullptr;
}

bool EditorRegisterFieldLocale(const EditorFieldLocaleTable &table)
{
    EnsureCatalogInitialized();
    if (table.localeCode == nullptr || table.localeCode[0] == '\0' ||
        std::string_view(table.localeCode) == kDefaultLocaleCode ||
        (table.count > 0u && table.entries == nullptr))
    {
        return false;
    }

    FieldCatalogState &state = CatalogState();
    RegisteredLocale *existing = FindLocaleMutable(table.localeCode);
    RegisteredLocale &dst =
        existing != nullptr ? *existing : state.locales.emplace_back();
    dst.code = table.localeCode;
    dst.displayName = table.displayName != nullptr ? table.displayName : table.localeCode;
    dst.entries.assign(table.entries, table.entries + table.count);

    if (state.activeCode == dst.code)
    {
        BuildLookupMap(dst.entries.data(), dst.entries.size(), state.activeMap);
    }
    return true;
}

bool EditorSetActiveFieldLocale(std::string_view localeCode)
{
    EnsureCatalogInitialized();
    FieldCatalogState &state = CatalogState();

    if (localeCode == kDefaultLocaleCode)
    {
        state.activeCode = kDefaultLocaleCode;
        state.activeMap.clear();
        return true;
    }

    const RegisteredLocale *found = FindLocaleMutable(localeCode);
    if (found == nullptr)
    {
        return false;
    }

    state.activeCode = found->code;
    BuildLookupMap(found->entries.data(), found->entries.size(), state.activeMap);
    return true;
}

std::string_view EditorActiveFieldLocale()
{
    EnsureCatalogInitialized();
    return CatalogState().activeCode;
}

const EditorFieldSpec *EditorDefaultFieldSpecs(size_t &outCount)
{
    outCount = std::size(kDefaultEnglishFields);
    return kDefaultEnglishFields;
}
