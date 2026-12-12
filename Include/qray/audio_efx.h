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
// 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
//

#ifndef QRAY_AUDIO_EFX_H_
#define QRAY_AUDIO_EFX_H_

#include "qray/audio_acoustics.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/efx.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum QrAudioEfxMode
{
	QR_AUDIO_EFX_OFF = 0,
	QR_AUDIO_EFX_SUBTLE = 1,
	QR_AUDIO_EFX_NORMAL = 2
} QrAudioEfxMode;

typedef struct QrAudioSourceAcoustic
{
	float occlusion;
	int   across_water;
	int   is_first_person;
	int   is_ui;
	int   is_ambient;
	float dry_atten;
	float reverb_weight;
	float dry_scale;
	float wet_scale;
	int   is_explosive;
} QrAudioSourceAcoustic;

typedef struct QrAudioEfxConfig
{
	int   mode;
	float reverb_gain;
	int   enable_occlusion;
	int   enable_underwater;
} QrAudioEfxConfig;

typedef struct QrAudioEfxStatus
{
	int   available;
	int   active;
	int   mode;
	float wet_gain;
	float decay_time;
	float room_size_m;
	float sky_fraction;
	int   underwater;
} QrAudioEfxStatus;

typedef struct QrAudioEfx
{
	LPALGENEFFECTS                 alGenEffects;
	LPALDELETEEFFECTS              alDeleteEffects;
	LPALEFFECTI                    alEffecti;
	LPALEFFECTF                    alEffectf;
	LPALGENAUXILIARYEFFECTSLOTS    alGenAuxiliaryEffectSlots;
	LPALDELETEAUXILIARYEFFECTSLOTS alDeleteAuxiliaryEffectSlots;
	LPALAUXILIARYEFFECTSLOTI       alAuxiliaryEffectSloti;
	LPALAUXILIARYEFFECTSLOTF       alAuxiliaryEffectSlotf;
	LPALGENFILTERS                 alGenFilters;
	LPALDELETEFILTERS              alDeleteFilters;
	LPALFILTERI                    alFilteri;
	LPALFILTERF                    alFilterf;

	ALuint  aux_slot;
	ALuint  effect;
	ALuint *direct_filters;
	ALuint *send_filters;
	int     max_slots;

	int available;
	int has_eax_reverb;
	int active;
	int smooth_valid;
	int last_mode;

	float room_size_m;
	float sky_fraction;
	float water_blend;
	float wet_gain;
	float decay_time;
	float reflections_gain;
	float reflections_delay;
	float late_reverb_gain;
	float late_reverb_delay;
	float density;
	float diffusion;
	float gain_hf;
	float gain_lf;
	float decay_hf_ratio;
	float decay_lf_ratio;
	float struct_cooldown;
	int   last_underwater;
	int   effect_dirty;
} QrAudioEfx;

int   qrAudioEfxInit (QrAudioEfx *efx, ALCdevice *device, int max_slots);
void  qrAudioEfxShutdown (QrAudioEfx *efx);
void  qrAudioEfxReset (QrAudioEfx *efx);
void  qrAudioEfxConfigureSourceDefaults (const QrAudioEfx *efx, ALuint source);
void  qrAudioEfxUpdateRoom (QrAudioEfx *efx, const QrAudioRoomProbe *probe, const QrAudioEfxConfig *cfg, float dt);
float qrAudioEfxComputeSourceGain (const QrAudioEfx *efx, const QrAudioSourceAcoustic *ac, const QrAudioEfxConfig *cfg,
                                   float base_gain, float *out_dry_scale, float *out_wet_scale);
void  qrAudioEfxApplySource (QrAudioEfx *efx, int slot, ALuint source, const QrAudioSourceAcoustic *ac,
                             const QrAudioEfxConfig *cfg);
void  qrAudioEfxDetachSource (const QrAudioEfx *efx, ALuint source);
void  qrAudioEfxGetStatus (const QrAudioEfx *efx, QrAudioEfxStatus *out);

#ifdef __cplusplus
}
#endif

#endif /* QRAY_AUDIO_EFX_H_ */
