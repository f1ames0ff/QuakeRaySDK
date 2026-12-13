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

#include "qray/audio_efx.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define QR_EFX_METERS_PER_UNIT (1.0f / 32.0f)

typedef struct QrAudioRoomTargets
{
	float decay_time;
	float reflections_delay;
	float late_reverb_delay;
	float reflections_gain;
	float late_reverb_gain;
	float density;
	float diffusion;
	float gain_lf;
	float decay_lf_ratio;
	float gain_hf;
	float decay_hf_ratio;
	float wet_target;
	int   underwater_now;
	float alpha_water;
	float alpha_wet_air;
	int   was_valid;
	float water_target;
} QrAudioRoomTargets;

static float QrEfxClampf (float x, float lo, float hi)
{
	if (!isfinite (x) || x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static float QrEfxLerpf (float a, float b, float t)
{
	return a + (b - a) * t;
}

static void QrEfxUploadEaxReverb (const QrAudioEfx *efx)
{
	efx->alEffectf (efx->effect, AL_EAXREVERB_DENSITY, efx->density);
	efx->alEffectf (efx->effect, AL_EAXREVERB_DIFFUSION, efx->diffusion);
	efx->alEffectf (efx->effect, AL_EAXREVERB_GAIN, 0.85f);
	efx->alEffectf (efx->effect, AL_EAXREVERB_GAINHF, efx->gain_hf);
	efx->alEffectf (efx->effect, AL_EAXREVERB_GAINLF, efx->gain_lf);
	efx->alEffectf (efx->effect, AL_EAXREVERB_DECAY_TIME, efx->decay_time);
	efx->alEffectf (efx->effect, AL_EAXREVERB_DECAY_HFRATIO, efx->decay_hf_ratio);
	efx->alEffectf (efx->effect, AL_EAXREVERB_DECAY_LFRATIO, efx->decay_lf_ratio);
	efx->alEffectf (efx->effect, AL_EAXREVERB_REFLECTIONS_GAIN, efx->reflections_gain);
	efx->alEffectf (efx->effect, AL_EAXREVERB_REFLECTIONS_DELAY, efx->reflections_delay);
	efx->alEffectf (efx->effect, AL_EAXREVERB_LATE_REVERB_GAIN, efx->late_reverb_gain);
	efx->alEffectf (efx->effect, AL_EAXREVERB_LATE_REVERB_DELAY, efx->late_reverb_delay);
	efx->alEffectf (efx->effect, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, 0.994f);
	efx->alEffectf (efx->effect, AL_EAXREVERB_HFREFERENCE, 4500.0f);
	efx->alEffectf (efx->effect, AL_EAXREVERB_LFREFERENCE, 250.0f);
	efx->alEffectf (efx->effect, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, 0.0f);
	efx->alEffecti (efx->effect, AL_EAXREVERB_DECAY_HFLIMIT, AL_TRUE);
}

static void QrEfxUploadStandardReverb (const QrAudioEfx *efx)
{
	efx->alEffectf (efx->effect, AL_REVERB_DENSITY, efx->density);
	efx->alEffectf (efx->effect, AL_REVERB_DIFFUSION, efx->diffusion);
	efx->alEffectf (efx->effect, AL_REVERB_GAIN, 0.85f);
	efx->alEffectf (efx->effect, AL_REVERB_GAINHF, efx->gain_hf);
	efx->alEffectf (efx->effect, AL_REVERB_DECAY_TIME, efx->decay_time);
	efx->alEffectf (efx->effect, AL_REVERB_DECAY_HFRATIO, efx->decay_hf_ratio);
	efx->alEffectf (efx->effect, AL_REVERB_REFLECTIONS_GAIN, efx->reflections_gain);
	efx->alEffectf (efx->effect, AL_REVERB_REFLECTIONS_DELAY, efx->reflections_delay);
	efx->alEffectf (efx->effect, AL_REVERB_LATE_REVERB_GAIN, efx->late_reverb_gain);
	efx->alEffectf (efx->effect, AL_REVERB_LATE_REVERB_DELAY, efx->late_reverb_delay);
	efx->alEffectf (efx->effect, AL_REVERB_AIR_ABSORPTION_GAINHF, 0.994f);
	efx->alEffectf (efx->effect, AL_REVERB_ROOM_ROLLOFF_FACTOR, 0.0f);
	efx->alEffecti (efx->effect, AL_REVERB_DECAY_HFLIMIT, AL_TRUE);
}

static void QrEfxUploadEffect (const QrAudioEfx *efx)
{
	if (efx->has_eax_reverb)
		QrEfxUploadEaxReverb (efx);
	else
		QrEfxUploadStandardReverb (efx);

	/* Commit updated effect state into the mixer slot. */
	efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_EFFECT, (ALint)efx->effect);
}

static int QrEfxLoadProcs (QrAudioEfx *efx)
{
	efx->alGenEffects = (LPALGENEFFECTS)alGetProcAddress ("alGenEffects");
	efx->alDeleteEffects = (LPALDELETEEFFECTS)alGetProcAddress ("alDeleteEffects");
	efx->alEffecti = (LPALEFFECTI)alGetProcAddress ("alEffecti");
	efx->alEffectf = (LPALEFFECTF)alGetProcAddress ("alEffectf");
	efx->alGenAuxiliaryEffectSlots = (LPALGENAUXILIARYEFFECTSLOTS)alGetProcAddress ("alGenAuxiliaryEffectSlots");
	efx->alDeleteAuxiliaryEffectSlots =
		(LPALDELETEAUXILIARYEFFECTSLOTS)alGetProcAddress ("alDeleteAuxiliaryEffectSlots");
	efx->alAuxiliaryEffectSloti = (LPALAUXILIARYEFFECTSLOTI)alGetProcAddress ("alAuxiliaryEffectSloti");
	efx->alAuxiliaryEffectSlotf = (LPALAUXILIARYEFFECTSLOTF)alGetProcAddress ("alAuxiliaryEffectSlotf");
	efx->alGenFilters = (LPALGENFILTERS)alGetProcAddress ("alGenFilters");
	efx->alDeleteFilters = (LPALDELETEFILTERS)alGetProcAddress ("alDeleteFilters");
	efx->alFilteri = (LPALFILTERI)alGetProcAddress ("alFilteri");
	efx->alFilterf = (LPALFILTERF)alGetProcAddress ("alFilterf");

	if (!efx->alGenEffects || !efx->alDeleteEffects || !efx->alEffecti || !efx->alEffectf)
		return 0;
	if (!efx->alGenAuxiliaryEffectSlots || !efx->alDeleteAuxiliaryEffectSlots ||
	    !efx->alAuxiliaryEffectSloti || !efx->alAuxiliaryEffectSlotf)
		return 0;
	if (!efx->alGenFilters || !efx->alDeleteFilters || !efx->alFilteri || !efx->alFilterf)
		return 0;
	return 1;
}

static int QrEfxCreateObjects (QrAudioEfx *efx)
{
	alGetError ();
	alListenerf (AL_METERS_PER_UNIT, QR_EFX_METERS_PER_UNIT);

	efx->alGenEffects (1, &efx->effect);
	if (alGetError () != AL_NO_ERROR || !efx->effect)
		return 0;

	efx->alEffecti (efx->effect, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
	if (alGetError () == AL_NO_ERROR)
	{
		efx->has_eax_reverb = 1;
	}
	else
	{
		efx->alEffecti (efx->effect, AL_EFFECT_TYPE, AL_EFFECT_REVERB);
		if (alGetError () != AL_NO_ERROR)
			return 0;
		efx->has_eax_reverb = 0;
	}

	efx->alGenAuxiliaryEffectSlots (1, &efx->aux_slot);
	if (alGetError () != AL_NO_ERROR || !efx->aux_slot)
		return 0;

	efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_AUXILIARY_SEND_AUTO, AL_FALSE);
	efx->alAuxiliaryEffectSlotf (efx->aux_slot, AL_EFFECTSLOT_GAIN, 0.0f);
	efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_EFFECT, (ALint)efx->effect);
	return (alGetError () == AL_NO_ERROR) ? 1 : 0;
}

static int QrEfxInitFilterArray (const QrAudioEfx *efx, ALuint *filters, int count)
{
	int i;

	efx->alGenFilters (count, filters);
	if (alGetError () != AL_NO_ERROR)
		return 0;

	for (i = 0; i < count; i++)
	{
		if (!filters[i])
			return 0;
		efx->alFilteri (filters[i], AL_FILTER_TYPE, AL_FILTER_LOWPASS);
		efx->alFilterf (filters[i], AL_LOWPASS_GAIN, 1.0f);
		efx->alFilterf (filters[i], AL_LOWPASS_GAINHF, 1.0f);
	}
	return (alGetError () == AL_NO_ERROR) ? 1 : 0;
}

static void QrEfxDeleteFilterArray (LPALDELETEFILTERS del_fn, ALuint *filters, int count)
{
	int i;

	if (!filters || !del_fn)
		return;
	for (i = 0; i < count; i++)
	{
		if (filters[i])
			del_fn (1, &filters[i]);
	}
}

int qrAudioEfxInit (QrAudioEfx *efx, ALCdevice *device, int max_slots)
{
	ALCint     max_sends = 0;
	QrAudioEfx zero = {0};

	if (!efx)
		return 0;
	*efx = zero;
	if (!device || max_slots <= 0)
		return 0;
	if (alcIsExtensionPresent (device, "ALC_EXT_EFX") != ALC_TRUE)
		return 0;

	alcGetIntegerv (device, ALC_MAX_AUXILIARY_SENDS, 1, &max_sends);
	if (max_sends < 1)
		return 0;

	if (!QrEfxLoadProcs (efx))
	{
		*efx = zero;
		return 0;
	}

	if (!QrEfxCreateObjects (efx))
	{
		qrAudioEfxShutdown (efx);
		return 0;
	}

	efx->direct_filters = (ALuint *)calloc ((size_t)max_slots, sizeof (ALuint));
	efx->send_filters = (ALuint *)calloc ((size_t)max_slots, sizeof (ALuint));
	efx->max_slots = max_slots;
	if (!efx->direct_filters || !efx->send_filters ||
	    !QrEfxInitFilterArray (efx, efx->direct_filters, max_slots) ||
	    !QrEfxInitFilterArray (efx, efx->send_filters, max_slots))
	{
		qrAudioEfxShutdown (efx);
		return 0;
	}

	efx->available = 1;
	efx->smooth_valid = 0;
	efx->effect_dirty = 1;
	return 1;
}

void qrAudioEfxShutdown (QrAudioEfx *efx)
{
	QrAudioEfx zero = {0};

	if (!efx)
		return;

	if (efx->aux_slot && efx->alAuxiliaryEffectSloti)
		efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);

	QrEfxDeleteFilterArray (efx->alDeleteFilters, efx->direct_filters, efx->max_slots);
	QrEfxDeleteFilterArray (efx->alDeleteFilters, efx->send_filters, efx->max_slots);
	free (efx->direct_filters);
	free (efx->send_filters);

	if (efx->aux_slot && efx->alDeleteAuxiliaryEffectSlots)
		efx->alDeleteAuxiliaryEffectSlots (1, &efx->aux_slot);
	if (efx->effect && efx->alDeleteEffects)
		efx->alDeleteEffects (1, &efx->effect);

	alGetError ();
	*efx = zero;
}

void qrAudioEfxReset (QrAudioEfx *efx)
{
	if (!efx)
		return;

	efx->smooth_valid = 0;
	efx->active = 0;
	efx->wet_gain = 0.0f;
	efx->water_blend = 0.0f;
	efx->room_size_m = 0.0f;
	efx->sky_fraction = 0.0f;
	efx->struct_cooldown = 0.0f;
	efx->last_underwater = 0;
	efx->effect_dirty = 1;
	if (efx->available && efx->aux_slot && efx->alAuxiliaryEffectSlotf)
		efx->alAuxiliaryEffectSlotf (efx->aux_slot, AL_EFFECTSLOT_GAIN, 0.0f);
}

void qrAudioEfxConfigureSourceDefaults (const QrAudioEfx *efx, ALuint source)
{
	if (!efx || !efx->available || !source)
		return;

	/* Disable automatic gain/HF scaling so caller distance curves and filters remain exact. */
	alSourcei (source, AL_DIRECT_FILTER_GAINHF_AUTO, AL_FALSE);
	alSourcei (source, AL_AUXILIARY_SEND_FILTER_GAIN_AUTO, AL_FALSE);
	alSourcei (source, AL_AUXILIARY_SEND_FILTER_GAINHF_AUTO, AL_FALSE);
}

static void QrEfxSmoothRoomState (QrAudioEfx *efx, const QrAudioRoomProbe *probe, const QrAudioEfxConfig *cfg,
                                  float dt, QrAudioRoomTargets *tgt)
{
	float sky = QrEfxClampf (probe->sky_fraction, 0.0f, 1.0f);
	float dist = QrEfxClampf (0.6f * probe->median_dist_m + 0.4f * probe->mean_dist_m, 1.5f, 24.0f);
	float alpha_air = 0.0f;
	float alpha_sky = 0.0f;

	tgt->water_target = (cfg->enable_underwater && probe->underwater) ? 1.0f : 0.0f;
	tgt->underwater_now = (tgt->water_target > 0.5f) ? 1 : 0;
	tgt->was_valid = efx->smooth_valid;

	if (!tgt->was_valid)
	{
		alpha_air = 1.0f;
		alpha_sky = 1.0f;
		tgt->alpha_water = 1.0f;
		tgt->alpha_wet_air = 1.0f;
		efx->smooth_valid = 1;
	}
	else if (dt > 0.0f)
	{
		alpha_air = 1.0f - expf (-dt / 0.25f);
		alpha_sky = 1.0f - expf (-dt / 0.12f);
		tgt->alpha_water = 1.0f - expf (-dt / 0.08f);
		tgt->alpha_wet_air = 1.0f - expf (-dt / 0.18f);
	}
	else
	{
		tgt->alpha_water = 0.0f;
		tgt->alpha_wet_air = 0.0f;
	}

	if (efx->struct_cooldown > 0.0f)
		efx->struct_cooldown = fmaxf (0.0f, efx->struct_cooldown - dt);

	efx->room_size_m += (dist - efx->room_size_m) * alpha_air;
	efx->sky_fraction += (sky - efx->sky_fraction) * alpha_sky;
	efx->water_blend += (tgt->water_target - efx->water_blend) * tgt->alpha_water;
}

static void QrEfxComputeRoomTargets (const QrAudioEfx *efx, const QrAudioEfxConfig *cfg, QrAudioRoomTargets *tgt)
{
	float user_gain = QrEfxClampf (cfg->reverb_gain, 0.0f, 1.0f);
	float gain_scale = QrEfxClampf (user_gain / 0.35f, 0.0f, 2.5f);
	float wb = QrEfxClampf (efx->water_blend, 0.0f, 1.0f);
	float sz = QrEfxClampf ((efx->room_size_m - 2.0f) / 10.0f, 0.0f, 1.0f);
	float enc = QrEfxClampf (1.0f - efx->sky_fraction * 1.25f, 0.0f, 1.0f);
	float base_wet = (cfg->mode >= QR_AUDIO_EFX_NORMAL) ? 0.85f : 0.52f;
	float t_decay_closed = (cfg->mode >= QR_AUDIO_EFX_NORMAL)
		? QrEfxClampf ((0.90f + sz * 1.45f) * 1.05f, 0.85f, 2.45f)
		: QrEfxClampf ((0.75f + sz * 1.15f) * 0.90f, 0.65f, 1.75f);
	float t_decay_air = QrEfxLerpf (0.28f, t_decay_closed, enc);
	float t_ref_air = QrEfxClampf (1.10f + (1.0f - sz) * 0.70f, 0.90f, 1.80f) * (0.45f + 0.55f * enc);
	float t_late_air = QrEfxClampf (1.25f + sz * 0.95f, 1.10f, 2.20f) * (0.20f + 0.80f * enc);
	float wet_air = QrEfxClampf (base_wet * gain_scale * (enc * enc) * (0.78f + 0.22f * sz), 0.0f, 1.0f);
	float wet_water = QrEfxClampf (base_wet * gain_scale * 1.15f, 0.35f, 1.0f);

	tgt->decay_time = QrEfxLerpf (t_decay_air, 1.50f, wb);
	tgt->reflections_delay = QrEfxClampf (0.006f + sz * 0.022f, 0.006f, 0.032f);
	tgt->late_reverb_delay = QrEfxClampf (0.012f + sz * 0.028f, 0.012f, 0.044f);
	tgt->reflections_gain = QrEfxLerpf (t_ref_air, 0.70f, wb);
	tgt->late_reverb_gain = QrEfxLerpf (t_late_air, 2.80f, wb);
	tgt->density = QrEfxClampf (0.65f + sz * 0.30f, 0.5f, 1.0f);
	tgt->diffusion = QrEfxClampf (0.75f + sz * 0.20f, 0.5f, 1.0f);

	/* Keep reverb wet tails bass-safe so low frequencies stay tight on the dry path. */
	tgt->gain_lf = QrEfxLerpf (0.26f, 0.36f, wb);
	tgt->decay_lf_ratio = QrEfxLerpf (0.58f, 0.66f, wb);
	tgt->gain_hf = QrEfxLerpf (0.82f, 0.14f, wb);
	tgt->decay_hf_ratio = QrEfxLerpf (0.74f, 0.18f, wb);
	tgt->wet_target = QrEfxLerpf (wet_air, wet_water, wb);
}

static int QrEfxWantStructUpdate (const QrAudioEfx *efx, const QrAudioRoomTargets *tgt)
{
	if (!efx->active || efx->effect_dirty || (tgt->underwater_now != efx->last_underwater))
		return 1;
	if (efx->struct_cooldown > 0.0f)
		return 0;
	if (fabsf (efx->decay_time - tgt->decay_time) > 0.15f ||
	    fabsf (efx->density - tgt->density) > 0.08f ||
	    fabsf (efx->diffusion - tgt->diffusion) > 0.08f)
		return 1;
	return (fabsf (efx->decay_hf_ratio - tgt->decay_hf_ratio) > 0.08f ||
	        fabsf (efx->decay_lf_ratio - tgt->decay_lf_ratio) > 0.08f) ? 1 : 0;
}

static int QrEfxWantLightUpdate (const QrAudioEfx *efx, const QrAudioRoomTargets *tgt)
{
	if (fabsf (efx->reflections_gain - tgt->reflections_gain) > 5e-4f ||
	    fabsf (efx->reflections_delay - tgt->reflections_delay) > 5e-4f ||
	    fabsf (efx->late_reverb_gain - tgt->late_reverb_gain) > 5e-4f)
		return 1;
	return (fabsf (efx->late_reverb_delay - tgt->late_reverb_delay) > 5e-4f ||
	        fabsf (efx->gain_hf - tgt->gain_hf) > 5e-4f ||
	        fabsf (efx->gain_lf - tgt->gain_lf) > 5e-4f) ? 1 : 0;
}

static void QrEfxCommitRoomChanges (QrAudioEfx *efx, const QrAudioRoomTargets *tgt)
{
	/* Gate OpenAL Soft fullUpdate structural properties so moving frames never reset delay lines. */
	int update_struct = QrEfxWantStructUpdate (efx, tgt);
	int update_light = QrEfxWantLightUpdate (efx, tgt);

	if (update_struct)
	{
		efx->decay_time = tgt->decay_time;
		efx->density = tgt->density;
		efx->diffusion = tgt->diffusion;
		efx->decay_hf_ratio = tgt->decay_hf_ratio;
		efx->decay_lf_ratio = tgt->decay_lf_ratio;
		efx->last_underwater = tgt->underwater_now;
		efx->struct_cooldown = 0.25f;
	}

	if (update_struct || update_light)
	{
		efx->reflections_gain = tgt->reflections_gain;
		efx->reflections_delay = tgt->reflections_delay;
		efx->late_reverb_gain = tgt->late_reverb_gain;
		efx->late_reverb_delay = tgt->late_reverb_delay;
		efx->gain_hf = tgt->gain_hf;
		efx->gain_lf = tgt->gain_lf;
		QrEfxUploadEffect (efx);
		efx->effect_dirty = 0;
	}
}

void qrAudioEfxUpdateRoom (QrAudioEfx *efx, const QrAudioRoomProbe *probe, const QrAudioEfxConfig *cfg, float dt)
{
	QrAudioRoomTargets tgt;
	float              wb;
	float              alpha_wet;

	if (!efx || !efx->available || !cfg)
		return;

	efx->last_mode = cfg->mode;
	if (cfg->mode <= QR_AUDIO_EFX_OFF || !probe || !probe->valid)
	{
		efx->active = 0;
		efx->wet_gain = 0.0f;
		efx->water_blend = 0.0f;
		efx->room_size_m = 0.0f;
		efx->sky_fraction = 0.0f;
		efx->smooth_valid = 0;
		efx->struct_cooldown = 0.0f;
		efx->last_underwater = 0;
		efx->alAuxiliaryEffectSlotf (efx->aux_slot, AL_EFFECTSLOT_GAIN, 0.0f);
		return;
	}

	dt = QrEfxClampf (dt, 0.0f, 0.1f);
	QrEfxSmoothRoomState (efx, probe, cfg, dt, &tgt);
	QrEfxComputeRoomTargets (efx, cfg, &tgt);

	wb = QrEfxClampf (efx->water_blend, 0.0f, 1.0f);
	if (!tgt.was_valid)
		alpha_wet = 1.0f;
	else if (wb > 0.01f || tgt.water_target > 0.5f)
		alpha_wet = tgt.alpha_water;
	else
		alpha_wet = tgt.alpha_wet_air;

	efx->wet_gain += (tgt.wet_target - efx->wet_gain) * alpha_wet;
	QrEfxCommitRoomChanges (efx, &tgt);
	efx->alAuxiliaryEffectSlotf (efx->aux_slot, AL_EFFECTSLOT_GAIN, efx->wet_gain);
	efx->active = 1;
}

static int QrEfxShouldDecoupleGain (const QrAudioEfx *efx, const QrAudioSourceAcoustic *ac,
                                    const QrAudioEfxConfig *cfg)
{
	if (!efx || !efx->available || !efx->active || !cfg || !ac)
		return 0;
	if (cfg->mode <= QR_AUDIO_EFX_OFF || efx->wet_gain <= 0.001f)
		return 0;
	if (ac->is_ui || ac->is_ambient || ac->is_first_person || ac->dry_atten <= 0.0f)
		return 0;
	return 1;
}

float qrAudioEfxComputeSourceGain (const QrAudioEfx *efx, const QrAudioSourceAcoustic *ac, const QrAudioEfxConfig *cfg,
                                   float base_gain, float *out_dry_scale, float *out_wet_scale)
{
	float base = QrEfxClampf (base_gain, 0.0f, 4.0f);
	float dry_atten = ac ? QrEfxClampf (ac->dry_atten, 0.0f, 1.0f) : 1.0f;
	float desired_dry = QrEfxClampf (base * dry_atten, 0.0f, 1.0f);

	if (out_dry_scale)
		*out_dry_scale = 1.0f;
	if (out_wet_scale)
		*out_wet_scale = 1.0f;

	if (!QrEfxShouldDecoupleGain (efx, ac, cfg) || desired_dry <= 1e-6f)
		return desired_dry;

	{
		float rev_weight = (ac->reverb_weight > 0.0f) ? QrEfxClampf (ac->reverb_weight, 0.1f, 3.0f) : 1.0f;
		float wet_atten = powf (dry_atten, 0.55f);
		float desired_wet = QrEfxClampf (base * wet_atten * rev_weight, 0.0f, 1.0f);
		float source_gain = fmaxf (desired_dry, desired_wet);

		if (source_gain > 1e-6f)
		{
			if (out_dry_scale)
				*out_dry_scale = QrEfxClampf (desired_dry / source_gain, 0.0f, 1.0f);
			if (out_wet_scale)
				*out_wet_scale = QrEfxClampf (desired_wet / source_gain, 0.0f, 1.0f);
		}
		return source_gain;
	}
}

static void QrEfxApplyFirstPerson (const QrAudioEfx *efx, int slot, ALuint source, float wb, int mode)
{
	if (wb < 0.01f)
	{
		alSourcei (source, AL_DIRECT_FILTER, AL_FILTER_NULL);
	}
	else
	{
		ALuint df = efx->direct_filters[slot];

		efx->alFilterf (df, AL_LOWPASS_GAIN, QrEfxLerpf (1.0f, 0.85f, wb));
		efx->alFilterf (df, AL_LOWPASS_GAINHF, QrEfxLerpf (1.0f, 0.14f, wb));
		alSourcei (source, AL_DIRECT_FILTER, (ALint)df);
	}

	if (efx->wet_gain > 0.001f)
	{
		ALuint sf = efx->send_filters[slot];
		float  fp_base = (mode >= QR_AUDIO_EFX_NORMAL) ? 0.40f : 0.36f;
		float  fp_water = (mode >= QR_AUDIO_EFX_NORMAL) ? 0.65f : 0.55f;

		efx->alFilterf (sf, AL_LOWPASS_GAIN, QrEfxLerpf (fp_base, fp_water, wb));
		efx->alFilterf (sf, AL_LOWPASS_GAINHF, QrEfxLerpf (0.88f, 0.18f, wb));
		alSource3i (source, AL_AUXILIARY_SEND_FILTER, (ALint)efx->aux_slot, 0, (ALint)sf);
	}
	else
	{
		alSource3i (source, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
	}
}

static void QrEfxApplyWorldDirect (const QrAudioEfx *efx, int slot, ALuint source, const QrAudioSourceAcoustic *ac,
                                    float occ, float wm)
{
	float dry_scale = (ac->dry_scale > 0.0f) ? QrEfxClampf (ac->dry_scale, 0.0f, 1.0f) : 1.0f;

	if (occ < 0.005f && wm < 0.005f && dry_scale > 0.995f)
	{
		alSourcei (source, AL_DIRECT_FILTER, AL_FILTER_NULL);
		return;
	}

	{
		ALuint df = efx->direct_filters[slot];
		float  occ_gain = ac->is_explosive ? (1.0f - 0.28f * occ) : (1.0f - 0.60f * occ);
		float  occ_gainhf = ac->is_explosive ? (1.0f - 0.88f * occ) : (1.0f - 0.90f * occ);
		float  water_gain = 1.0f - 0.20f * wm;
		float  water_gainhf = 1.0f - 0.88f * wm;

		efx->alFilterf (df, AL_LOWPASS_GAIN, QrEfxClampf (dry_scale * occ_gain * water_gain, 0.01f, 1.0f));
		efx->alFilterf (df, AL_LOWPASS_GAINHF, QrEfxClampf (occ_gainhf * water_gainhf, 0.05f, 1.0f));
		alSourcei (source, AL_DIRECT_FILTER, (ALint)df);
	}
}

static void QrEfxApplyWorldSend (const QrAudioEfx *efx, int slot, ALuint source, const QrAudioSourceAcoustic *ac,
                                  float occ, float wm)
{
	if (efx->wet_gain <= 0.001f)
	{
		alSource3i (source, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
		return;
	}

	{
		ALuint sf = efx->send_filters[slot];
		float  wet_scale = (ac->wet_scale > 0.0f) ? QrEfxClampf (ac->wet_scale, 0.0f, 1.0f) : 1.0f;
		float  send_occ = ac->is_explosive ? (1.0f - 0.10f * occ) : (1.0f - 0.20f * occ);
		float  send_gain = wet_scale * send_occ * (1.0f - 0.10f * wm);
		float  send_gainhf = (1.0f - 0.55f * occ) * (1.0f - 0.78f * wm);

		efx->alFilterf (sf, AL_LOWPASS_GAIN, QrEfxClampf (send_gain, 0.05f, 1.0f));
		efx->alFilterf (sf, AL_LOWPASS_GAINHF, QrEfxClampf (send_gainhf, 0.08f, 1.0f));
		alSource3i (source, AL_AUXILIARY_SEND_FILTER, (ALint)efx->aux_slot, 0, (ALint)sf);
	}
}

static int QrEfxCanProcessSource (const QrAudioEfx *efx, const QrAudioSourceAcoustic *ac,
                                 const QrAudioEfxConfig *cfg)
{
	if (!cfg || !ac || cfg->mode <= QR_AUDIO_EFX_OFF || !efx->active)
		return 0;
	return (!ac->is_ui && !ac->is_ambient) ? 1 : 0;
}

void qrAudioEfxApplySource (QrAudioEfx *efx, int slot, ALuint source, const QrAudioSourceAcoustic *ac,
                            const QrAudioEfxConfig *cfg)
{
	float wb = 0.0f;
	float occ = 0.0f;
	float wm = 0.0f;

	if (!efx || !efx->available || !source || slot < 0 || slot >= efx->max_slots)
		return;

	if (!QrEfxCanProcessSource (efx, ac, cfg))
	{
		qrAudioEfxDetachSource (efx, source);
		return;
	}

	if (cfg->enable_underwater)
		wb = QrEfxClampf (efx->water_blend, 0.0f, 1.0f);
	if (ac->is_first_person)
	{
		QrEfxApplyFirstPerson (efx, slot, source, wb, cfg->mode);
		return;
	}

	if (cfg->enable_occlusion)
		occ = QrEfxClampf (ac->occlusion, 0.0f, 1.0f);
	if (cfg->enable_underwater)
		wm = fmaxf (wb, ac->across_water ? 0.75f : 0.0f);
	QrEfxApplyWorldDirect (efx, slot, source, ac, occ, wm);
	QrEfxApplyWorldSend (efx, slot, source, ac, occ, wm);
}

void qrAudioEfxDetachSource (const QrAudioEfx *efx, ALuint source)
{
	if (!efx || !efx->available || !source)
		return;

	alSourcei (source, AL_DIRECT_FILTER, AL_FILTER_NULL);
	alSource3i (source, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
}

void qrAudioEfxGetStatus (const QrAudioEfx *efx, QrAudioEfxStatus *out)
{
	QrAudioEfxStatus zero = {0};

	if (!out)
		return;

	*out = zero;
	if (!efx)
		return;

	out->available = efx->available;
	out->active = efx->active;
	out->mode = efx->last_mode;
	out->wet_gain = efx->wet_gain;
	out->decay_time = efx->decay_time;
	out->room_size_m = efx->room_size_m;
	out->sky_fraction = efx->sky_fraction;
	out->underwater = (efx->water_blend >= 0.5f) ? 1 : 0;
}
