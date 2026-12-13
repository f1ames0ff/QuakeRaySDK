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

#ifndef QRAY_AUDIO_DEVICE_H_
#define QRAY_AUDIO_DEVICE_H_

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ALC_HRTF_SOFT
#define ALC_HRTF_SOFT                     0x1992
#define ALC_DONT_CARE_SOFT                0x0002
#define ALC_HRTF_STATUS_SOFT              0x1993
#define ALC_HRTF_DISABLED_SOFT            0x0000
#define ALC_HRTF_ENABLED_SOFT             0x0001
#define ALC_HRTF_DENIED_SOFT              0x0002
#define ALC_HRTF_REQUIRED_SOFT            0x0003
#define ALC_HRTF_HEADPHONES_DETECTED_SOFT 0x0004
#define ALC_HRTF_UNSUPPORTED_FORMAT_SOFT  0x0005
#endif

#ifndef ALC_NUM_HRTF_SPECIFIERS_SOFT
#define ALC_NUM_HRTF_SPECIFIERS_SOFT 0x1994
#define ALC_HRTF_SPECIFIER_SOFT      0x1995
#define ALC_HRTF_ID_SOFT             0x1996
#endif

#ifndef ALC_SOFT_HRTF
typedef const ALCchar *(ALC_APIENTRY *LPALCGETSTRINGISOFT) (ALCdevice *device, ALCenum paramName, ALCsizei index);
#endif

#ifndef ALC_OUTPUT_LIMITER_SOFT
#define ALC_OUTPUT_LIMITER_SOFT 0x199A
#endif

#ifndef AL_DIRECT_CHANNELS_SOFT
#define AL_DIRECT_CHANNELS_SOFT 0x1033
#endif

#ifndef AL_REMIX_UNMATCHED_SOFT
#define AL_REMIX_UNMATCHED_SOFT 0x0002
#endif

#ifndef AL_SOFT_source_resampler
#define AL_NUM_RESAMPLERS_SOFT    0x1210
#define AL_DEFAULT_RESAMPLER_SOFT 0x1211
#define AL_SOURCE_RESAMPLER_SOFT  0x1212
#define AL_RESAMPLER_NAME_SOFT    0x1213
typedef const ALchar *(AL_APIENTRY *LPALGETSTRINGISOFT) (ALenum pname, ALsizei index);
#endif

typedef struct QrAudioContextConfig
{
	int         hrtf_mode;
	const char *hrtf_profile;
	int         sample_rate;
	int         request_efx;
	int         max_aux_sends;
	int         enable_limiter;
} QrAudioContextConfig;

const char *qrAudioHrtfStatusName (int status);
void        qrAudioConfigureLocalHrtfPath (void);
int         qrAudioSelectHrtfProfile (ALCdevice *device, int hrtf_mode, const char *profile,
                                      char *out_fallback_msg, int out_fallback_cap);
int         qrAudioBuildContextAttrs (ALCdevice *device, const QrAudioContextConfig *cfg,
                                      ALCint *out_attrs, int max_attrs,
                                      char *out_notice, int out_notice_cap);
int         qrAudioSelectBestResampler (char *out_name, int out_name_cap);

#ifdef __cplusplus
}
#endif

#endif /* QRAY_AUDIO_DEVICE_H_ */
