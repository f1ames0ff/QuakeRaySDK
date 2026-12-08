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

#include "qray/audio_acoustics.h"

#include <math.h>
#include <stddef.h>

#define QR_AUDIO_INV_SQRT3 0.57735027f
#define QR_AUDIO_COS65     0.42261826f
#define QR_AUDIO_SIN65     0.90630779f

static const float qr_probe_dirs[QR_AUDIO_PROBE_RAYS][3] = {
	{ 1.0f,  0.0f,  0.0f},
	{-1.0f,  0.0f,  0.0f},
	{ 0.0f,  1.0f,  0.0f},
	{ 0.0f, -1.0f,  0.0f},
	{ QR_AUDIO_INV_SQRT3,  QR_AUDIO_INV_SQRT3, QR_AUDIO_INV_SQRT3},
	{-QR_AUDIO_INV_SQRT3,  QR_AUDIO_INV_SQRT3, QR_AUDIO_INV_SQRT3},
	{ QR_AUDIO_INV_SQRT3, -QR_AUDIO_INV_SQRT3, QR_AUDIO_INV_SQRT3},
	{-QR_AUDIO_INV_SQRT3, -QR_AUDIO_INV_SQRT3, QR_AUDIO_INV_SQRT3},
	{ 0.0f,  0.0f,  1.0f},
	{ QR_AUDIO_COS65,  0.0f, QR_AUDIO_SIN65},
	{-QR_AUDIO_COS65,  0.0f, QR_AUDIO_SIN65},
	{ 0.0f,  QR_AUDIO_COS65, QR_AUDIO_SIN65},
	{ 0.0f, -QR_AUDIO_COS65, QR_AUDIO_SIN65}
};

static const float qr_probe_sky_weights[QR_AUDIO_PROBE_RAYS] = {
	0.0f, 0.0f, 0.0f, 0.0f,
	0.025f, 0.025f, 0.025f, 0.025f,
	0.45f,
	0.1125f, 0.1125f, 0.1125f, 0.1125f
};

static float QrAudioAcousticsClampf (float x, float lo, float hi)
{
	if (!isfinite (x) || x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static void QrAudioSortFloats (float *values, int count)
{
	int i;

	for (i = 1; i < count; i++)
	{
		float key = values[i];
		int   j = i - 1;

		while (j >= 0 && values[j] > key)
		{
			values[j + 1] = values[j];
			j--;
		}
		values[j + 1] = key;
	}
}

void qrAudioGetProbeRayDir (int ray_index, float out_dir[3])
{
	if (!out_dir)
		return;
	if (ray_index < 0 || ray_index >= QR_AUDIO_PROBE_RAYS)
	{
		out_dir[0] = 0.0f;
		out_dir[1] = 0.0f;
		out_dir[2] = 0.0f;
		return;
	}
	out_dir[0] = qr_probe_dirs[ray_index][0];
	out_dir[1] = qr_probe_dirs[ray_index][1];
	out_dir[2] = qr_probe_dirs[ray_index][2];
}

float qrAudioGetProbeSkyWeight (int ray_index)
{
	if (ray_index < 0 || ray_index >= QR_AUDIO_PROBE_RAYS)
		return 0.0f;
	return qr_probe_sky_weights[ray_index];
}

void qrAudioCombineRoomHits (const float *ray_dist_m, const int *ray_is_sky, int ray_count,
                             QrAudioRoomProbe *out_probe)
{
	float solid_dists[QR_AUDIO_PROBE_RAYS];
	float solid_sum = 0.0f;
	float sky_sum = 0.0f;
	int   solid_count = 0;
	int   n;
	int   i;

	if (!out_probe)
		return;

	n = (ray_count < 0) ? 0 : ((ray_count > QR_AUDIO_PROBE_RAYS) ? QR_AUDIO_PROBE_RAYS : ray_count);
	for (i = 0; i < n; i++)
	{
		if (ray_is_sky && ray_is_sky[i])
		{
			sky_sum += qr_probe_sky_weights[i];
		}
		else if (ray_dist_m)
		{
			float d = QrAudioAcousticsClampf (ray_dist_m[i], 0.5f, 24.0f);

			solid_dists[solid_count++] = d;
			solid_sum += d;
		}
	}

	if (solid_count > 0)
	{
		QrAudioSortFloats (solid_dists, solid_count);
		out_probe->mean_dist_m = solid_sum / (float)solid_count;
		out_probe->median_dist_m = solid_dists[solid_count / 2];
	}
	else
	{
		out_probe->mean_dist_m = 24.0f;
		out_probe->median_dist_m = 24.0f;
	}

	out_probe->sky_fraction = QrAudioAcousticsClampf (sky_sum, 0.0f, 1.0f);
	out_probe->underwater = 0;
	out_probe->valid = 1;
}

float qrAudioDistanceAttenuation (float dist_norm)
{
	float g;

	if (!isfinite (dist_norm))
		return 0.0f;
	if (dist_norm <= 0.0f)
		return 1.0f;
	g = expf (-QR_AUDIO_DIST_EXP_RATE * dist_norm);
	if (g <= QR_AUDIO_DIST_MIN_GAIN)
		return 0.0f;
	return (g - QR_AUDIO_DIST_MIN_GAIN) / (1.0f - QR_AUDIO_DIST_MIN_GAIN);
}

float qrAudioClassAttenuationScale (QrAudioSourceClass cls)
{
	switch (cls)
	{
	case QR_AUDIO_CLASS_EXPLOSION:
		return 0.30f;
	case QR_AUDIO_CLASS_HEAVY_WEAPON:
		return 0.62f;
	default:
		return 1.0f;
	}
}

float qrAudioClassGainBoost (QrAudioSourceClass cls)
{
	switch (cls)
	{
	case QR_AUDIO_CLASS_EXPLOSION:
		return 1.45f;
	case QR_AUDIO_CLASS_HEAVY_WEAPON:
		return 1.15f;
	default:
		return 1.0f;
	}
}

float qrAudioClassReverbWeight (QrAudioSourceClass cls)
{
	switch (cls)
	{
	case QR_AUDIO_CLASS_EXPLOSION:
		return 1.55f;
	case QR_AUDIO_CLASS_HEAVY_WEAPON:
		return 1.25f;
	default:
		return 1.0f;
	}
}
