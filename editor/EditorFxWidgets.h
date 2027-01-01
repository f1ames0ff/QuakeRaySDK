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

#pragma once

#include <qray/entity_effects.h>

// Reusable inspector widgets for Entity FX slot layers (GPU particles, volumetric smoke,
// distortion, light flash). Returns true when any field changed.
bool DrawFxSmokeSpecFields(qray::fx::SmokeSlotSpec &smoke,
                           const qray::fx::SmokeSlotSpec *base, bool timedEvent);

bool DrawFxGpuSpecFields(qray::fx::GpuParticleSlotSpec &gpu,
                         const qray::fx::GpuParticleSlotSpec *base, bool timedEvent,
                         bool *outBrowseTexture = nullptr);

bool DrawFxDistortionSpecFields(qray::fx::DistortionSlotSpec &dist,
                                const qray::fx::DistortionSlotSpec *base, bool timedEvent);

bool DrawFxLightSpecFields(qray::fx::LightFlashSlotSpec &light,
                           const qray::fx::LightFlashSlotSpec *base, bool timedEvent);
