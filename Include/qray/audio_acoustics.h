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

#ifndef QRAY_AUDIO_ACOUSTICS_H_
#define QRAY_AUDIO_ACOUSTICS_H_

#ifdef __cplusplus
extern "C" {
#endif

#define QR_AUDIO_PROBE_RAYS    13
#define QR_AUDIO_DIST_EXP_RATE 2.4f
#define QR_AUDIO_DIST_MIN_GAIN 0.005f

typedef enum QrAudioSourceClass
{
	QR_AUDIO_CLASS_DEFAULT = 0,
	QR_AUDIO_CLASS_HEAVY_WEAPON = 1,
	QR_AUDIO_CLASS_EXPLOSION = 2
} QrAudioSourceClass;

typedef struct QrAudioRoomProbe
{
	float mean_dist_m;
	float median_dist_m;
	float sky_fraction;
	int   underwater;
	int   valid;
} QrAudioRoomProbe;

void  qrAudioGetProbeRayDir (int ray_index, float out_dir[3]);
float qrAudioGetProbeSkyWeight (int ray_index);
void  qrAudioCombineRoomHits (const float *ray_dist_m, const int *ray_is_sky, int ray_count,
                              QrAudioRoomProbe *out_probe);
float qrAudioDistanceAttenuation (float dist_norm);
float qrAudioClassAttenuationScale (QrAudioSourceClass cls);
float qrAudioClassGainBoost (QrAudioSourceClass cls);
float qrAudioClassReverbWeight (QrAudioSourceClass cls);

#ifdef __cplusplus
}
#endif

#endif /* QRAY_AUDIO_ACOUSTICS_H_ */
