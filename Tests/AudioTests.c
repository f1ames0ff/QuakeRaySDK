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

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#undef NDEBUG

#include "qray/audio_acoustics.h"
#include "qray/audio_device.h"
#include "qray/audio_efx.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) && defined(_MSC_VER)
#include <crtdbg.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifndef ALC_FORMAT_CHANNELS_SOFT
#define ALC_FORMAT_CHANNELS_SOFT 0x1990
#define ALC_FORMAT_TYPE_SOFT     0x1991
#define ALC_STEREO_SOFT          0x1501
#define ALC_FLOAT_SOFT           0x1406
typedef ALCdevice *(ALC_APIENTRY *LPALCLOOPBACKOPENDEVICESOFT) (const ALCchar *deviceName);
typedef void (ALC_APIENTRY *LPALCRENDERSAMPLESSOFT) (ALCdevice *device, ALCvoid *buffer, ALCsizei samples);
#endif

typedef struct QrTestLoopback
{
	ALCdevice              *device;
	ALCcontext             *context;
	LPALCRENDERSAMPLESSOFT  render_samples;
} QrTestLoopback;

typedef struct QrTestSourceSpec
{
	ALenum      format;
	const void *pcm;
	ALsizei     bytes;
	ALsizei     rate;
	ALfloat     pos[3];
	ALint       relative;
	ALfloat     gain;
	ALint       direct_mode;
	ALint       resampler_id;
	int         frames;
} QrTestSourceSpec;

typedef struct QrTestEfxSpec
{
	QrTestSourceSpec            src;
	const QrAudioRoomProbe     *probe;
	const QrAudioSourceAcoustic *ac;
	const QrAudioEfxConfig      *cfg;
} QrTestEfxSpec;

static void *TestAlloc (size_t bytes)
{
	void *p = calloc (1, bytes);

	assert (p != NULL);
	return p;
}

static void OpenLoopback (QrTestLoopback *lb, int hrtf_mode, const char *profile, int use_limiter)
{
	LPALCLOOPBACKOPENDEVICESOFT open_lb;
	ALCint                      attrs[24];
	ALCint                      extra_attrs[16];
	QrAudioContextConfig        cfg = {hrtf_mode, profile, 48000, 1, 2, use_limiter};
	QrTestLoopback              zero = {0};
	int                         extra_count;
	int                         i;
	char                        notice[256];

	qrAudioConfigureLocalHrtfPath ();
	*lb = zero;
	open_lb = (LPALCLOOPBACKOPENDEVICESOFT)alcGetProcAddress (NULL, "alcLoopbackOpenDeviceSOFT");
	lb->render_samples = (LPALCRENDERSAMPLESSOFT)alcGetProcAddress (NULL, "alcRenderSamplesSOFT");
	assert (open_lb && lb->render_samples);

	lb->device = open_lb (NULL);
	assert (lb->device != NULL);

	extra_count = qrAudioBuildContextAttrs (lb->device, &cfg, extra_attrs, 16, notice, (int)sizeof (notice));
	assert (extra_count >= 0);

	attrs[0] = ALC_FORMAT_CHANNELS_SOFT;
	attrs[1] = ALC_STEREO_SOFT;
	attrs[2] = ALC_FORMAT_TYPE_SOFT;
	attrs[3] = ALC_FLOAT_SOFT;
	for (i = 0; i <= extra_count; i++)
		attrs[4 + i] = extra_attrs[i];

	lb->context = alcCreateContext (lb->device, attrs);
	assert (lb->context != NULL);
	assert (alcMakeContextCurrent (lb->context) == ALC_TRUE);
	alDopplerFactor (0.0f);
	alGetError ();

	if (hrtf_mode)
	{
		ALCint status = -1;

		alcGetIntegerv (lb->device, ALC_HRTF_STATUS_SOFT, 1, &status);
		assert (status == ALC_HRTF_ENABLED_SOFT || status == ALC_HRTF_HEADPHONES_DETECTED_SOFT ||
		        status == ALC_HRTF_REQUIRED_SOFT);
		if (profile && !strcmp (profile, "neutral"))
			assert (!strcmp (alcGetString (lb->device, ALC_HRTF_SPECIFIER_SOFT), "quakeray-neutral"));
		else if (profile && !strcmp (profile, "kemar"))
			assert (!strcmp (alcGetString (lb->device, ALC_HRTF_SPECIFIER_SOFT), "Built-In HRTF"));
	}
}

static void CloseLoopback (QrTestLoopback *lb)
{
	QrTestLoopback zero = {0};

	alcMakeContextCurrent (NULL);
	if (lb->context)
		alcDestroyContext (lb->context);
	if (lb->device)
		alcCloseDevice (lb->device);
	*lb = zero;
}

static double ComputeDftAmp (const float *stereo, int channel, int start_frame, int num_frames, double freq)
{
	double re = 0.0;
	double im = 0.0;
	double step = 2.0 * M_PI * freq / 48000.0;
	int    n;

	for (n = 0; n < num_frames; n++)
	{
		double s = stereo[(start_frame + n) * 2 + channel];
		double ang = step * n;

		re += s * cos (ang);
		im -= s * sin (ang);
	}
	return 2.0 * sqrt (re * re + im * im) / num_frames;
}

static double AmpToDb (double amp)
{
	return 20.0 * log10 (amp > 1e-12 ? amp : 1e-12);
}

static double ComputeRmsDb (const float *stereo, int channel, int start_frame, int num_frames)
{
	double sum = 0.0;
	int    n;

	for (n = 0; n < num_frames; n++)
	{
		double s = stereo[(start_frame + n) * 2 + channel];
		sum += s * s;
	}
	return AmpToDb (sqrt (sum / num_frames));
}

static void FillTaperedToneMono (short *pcm, int frames, double freq, double amp, int rate)
{
	int fade = rate / 200;
	int i;

	for (i = 0; i < frames; i++)
	{
		double w = 1.0;

		if (i < fade)
			w = 0.5 - 0.5 * cos (M_PI * i / fade);
		else if (i >= frames - fade)
			w = 0.5 - 0.5 * cos (M_PI * (frames - 1 - i) / fade);
		pcm[i] = (short)(amp * w * sin (2.0 * M_PI * freq * i / rate));
	}
}

static void FillDualToneStereo (short *pcm, int frames, const double *freqs, int count, double amp)
{
	int i, t;

	for (i = 0; i < frames; i++)
	{
		double s = 0.0;
		for (t = 0; t < count; t++)
			s += amp * sin (2.0 * M_PI * freqs[t] * i / 48000.0);
		pcm[i * 2] = (short)s;
		pcm[i * 2 + 1] = (short)s;
	}
}

static void RenderOneSource (QrTestLoopback *lb, const QrTestSourceSpec *spec, float *out_stereo)
{
	ALuint buf = 0;
	ALuint src = 0;

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, spec->format, spec->pcm, spec->bytes, spec->rate);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_SOURCE_RELATIVE, spec->relative);
	alSource3f (src, AL_POSITION, spec->pos[0], spec->pos[1], spec->pos[2]);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, spec->gain);
	if (spec->direct_mode != 0 && alIsExtensionPresent ("AL_SOFT_direct_channels") == AL_TRUE)
		alSourcei (src, AL_DIRECT_CHANNELS_SOFT, spec->direct_mode);
	if (spec->resampler_id >= 0 && alIsExtensionPresent ("AL_SOFT_source_resampler") == AL_TRUE)
		alSourcei (src, AL_SOURCE_RESAMPLER_SOFT, spec->resampler_id);
	assert (alGetError () == AL_NO_ERROR);

	alSourcePlay (src);
	lb->render_samples (lb->device, out_stereo, spec->frames);
	alSourceStop (src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
}

static void RenderBurstWithEfx (QrTestLoopback *lb, QrAudioEfx *efx, const QrTestEfxSpec *spec, float *out_stereo)
{
	ALuint buf = 0;
	ALuint src = 0;
	float  prime[256 * 2];
	float  flush[1024 * 2];

	qrAudioEfxReset (efx);
	qrAudioEfxUpdateRoom (efx, spec->probe, spec->cfg, 0.0f);
	lb->render_samples (lb->device, prime, 256);

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, spec->src.format, spec->src.pcm, spec->src.bytes, spec->src.rate);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_SOURCE_RELATIVE, spec->src.relative);
	alSource3f (src, AL_POSITION, spec->src.pos[0], spec->src.pos[1], spec->src.pos[2]);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, spec->src.gain);
	if (spec->src.direct_mode != 0 && alIsExtensionPresent ("AL_SOFT_direct_channels") == AL_TRUE)
		alSourcei (src, AL_DIRECT_CHANNELS_SOFT, spec->src.direct_mode);
	qrAudioEfxConfigureSourceDefaults (efx, src);
	qrAudioEfxApplySource (efx, 0, src, spec->ac, spec->cfg);
	assert (alGetError () == AL_NO_ERROR);

	alSourcePlay (src);
	lb->render_samples (lb->device, out_stereo, spec->src.frames);

	alSourceStop (src);
	qrAudioEfxDetachSource (efx, src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
	if (efx->available && efx->alAuxiliaryEffectSloti)
		efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
	lb->render_samples (lb->device, flush, 1024);
}

static void TestDeviceAndProfileSelection (void)
{
	QrTestLoopback lb;
	char           notice[256];
	int            fallback_id;

	assert (!strcmp (qrAudioHrtfStatusName (ALC_HRTF_ENABLED_SOFT), "enabled"));
	assert (!strcmp (qrAudioHrtfStatusName (ALC_HRTF_DISABLED_SOFT), "disabled"));
	assert (!strcmp (qrAudioHrtfStatusName (-1), "not supported"));

	OpenLoopback (&lb, 1, "neutral", 1);
	fallback_id = qrAudioSelectHrtfProfile (lb.device, 1, "nonexistent-hrtf-dataset", notice, (int)sizeof (notice));
	assert (fallback_id >= 0 && strstr (notice, "falling back") != NULL);
	assert (qrAudioSelectHrtfProfile (lb.device, 0, "neutral", notice, (int)sizeof (notice)) == -1);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 1, "kemar", 0);
	CloseLoopback (&lb);
	puts ("SDK Audio: neutral/kemar/fallback selection and status helpers passed");
}

static void TestFirstPersonDirectBypass (void)
{
	const double   tones[4] = {60.0, 120.0, 1000.0, 4000.0};
	const int      frames = 9600;
	short         *stereo_pcm = (short *)TestAlloc ((size_t)frames * 2u * sizeof (short));
	float         *out_on = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	float         *out_off = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	QrTestLoopback lb;
	QrTestSourceSpec spec = {AL_FORMAT_STEREO16, stereo_pcm, frames * 4, 48000, {0, 0, 0}, AL_TRUE, 0.5f, AL_TRUE, -1, frames};
	double         max_lr = 0.0;
	int            i, t;

	FillDualToneStereo (stereo_pcm, frames, tones, 4, 4000.0);

	OpenLoopback (&lb, 1, "neutral", 0);
	if (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE)
		spec.direct_mode = AL_REMIX_UNMATCHED_SOFT;
	RenderOneSource (&lb, &spec, out_on);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 0, NULL, 0);
	RenderOneSource (&lb, &spec, out_off);
	CloseLoopback (&lb);

	for (i = 2400; i < 7200; i++)
	{
		double d = fabs ((double)out_on[i * 2] - (double)out_on[i * 2 + 1]);
		if (d > max_lr)
			max_lr = d;
	}
	assert (max_lr < 1e-5);

	for (t = 0; t < 4; t++)
	{
		double d_l = fabs (AmpToDb (ComputeDftAmp (out_on, 0, 2400, 4800, tones[t])) -
		                   AmpToDb (ComputeDftAmp (out_off, 0, 2400, 4800, tones[t])));
		double d_r = fabs (AmpToDb (ComputeDftAmp (out_on, 1, 2400, 4800, tones[t])) -
		                   AmpToDb (ComputeDftAmp (out_off, 1, 2400, 4800, tones[t])));
		assert (d_l < 0.1 && d_r < 0.1);
	}

	free (stereo_pcm);
	free (out_on);
	free (out_off);
	puts ("SDK Audio: 1st-person stereo direct bypass passed");
}

static int ComputeItdLag (const float *stereo, int frames)
{
	double best_corr = -1.0;
	int    best_lag = 0;
	int    lag, i;

	for (lag = -48; lag <= 48; lag++)
	{
		double corr = 0.0;
		for (i = 200; i < frames - 200; i++)
			corr += (double)stereo[i * 2] * (double)stereo[(i + lag) * 2 + 1];
		if (corr > best_corr)
		{
			best_corr = corr;
			best_lag = lag;
		}
	}
	return best_lag;
}

static void TestNeutralHrtfBassAndSpatial (void)
{
	const double   freqs[4] = {60.0, 1000.0, 2000.0, 4000.0};
	const int      frames = 9600;
	const int      imp_frames = 4096;
	short         *mono_pcm = (short *)TestAlloc ((size_t)frames * sizeof (short));
	short         *impulse = (short *)TestAlloc ((size_t)imp_frames * sizeof (short));
	float         *out_n = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	float         *out_k = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	float         *out_l = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	float         *out_r = (float *)TestAlloc ((size_t)frames * 2u * sizeof (float));
	float         *out_imp = (float *)TestAlloc ((size_t)imp_frames * 2u * sizeof (float));
	QrTestLoopback lb;
	QrTestSourceSpec s_front = {AL_FORMAT_MONO16, mono_pcm, frames * 2, 48000, {0, 0, -2.0f}, AL_TRUE, 0.5f, 0, -1, frames};
	QrTestSourceSpec s_left = {AL_FORMAT_MONO16, mono_pcm, frames * 2, 48000, {-2.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, frames};
	QrTestSourceSpec s_right = {AL_FORMAT_MONO16, mono_pcm, frames * 2, 48000, {2.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, frames};
	QrTestSourceSpec s_imp = {AL_FORMAT_MONO16, impulse, imp_frames * 2, 48000, {-2.0f, 0, 0}, AL_TRUE, 0.8f, 0, -1, imp_frames};
	double         n_60, k_60, n_1k, ild, l_left, l_right, r_left, r_right;
	int            i, t;

	for (i = 0; i < frames; i++)
	{
		double s = 0.0;
		for (t = 0; t < 4; t++)
			s += 4000.0 * sin (2.0 * M_PI * freqs[t] * i / 48000.0);
		mono_pcm[i] = (short)s;
	}
	impulse[1000] = 28000;

	OpenLoopback (&lb, 1, "neutral", 0);
	RenderOneSource (&lb, &s_front, out_n);
	RenderOneSource (&lb, &s_left, out_l);
	RenderOneSource (&lb, &s_right, out_r);
	RenderOneSource (&lb, &s_imp, out_imp);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 1, "kemar", 0);
	RenderOneSource (&lb, &s_front, out_k);
	CloseLoopback (&lb);

	n_60 = AmpToDb (ComputeDftAmp (out_n, 0, 2400, 4800, 60.0));
	n_1k = AmpToDb (ComputeDftAmp (out_n, 0, 2400, 4800, 1000.0));
	k_60 = AmpToDb (ComputeDftAmp (out_k, 0, 2400, 4800, 60.0));
	assert (n_60 > k_60 + 8.0 && fabs (n_60 - n_1k) < 3.0);

	ild = 0.5 * ((AmpToDb (ComputeDftAmp (out_l, 0, 2400, 4800, 2000.0)) -
	              AmpToDb (ComputeDftAmp (out_l, 1, 2400, 4800, 2000.0))) +
	             (AmpToDb (ComputeDftAmp (out_l, 0, 2400, 4800, 4000.0)) -
	              AmpToDb (ComputeDftAmp (out_l, 1, 2400, 4800, 4000.0))));
	assert (ild >= 2.5);

	l_left = ComputeRmsDb (out_l, 0, 2400, 4800);
	l_right = ComputeRmsDb (out_l, 1, 2400, 4800);
	r_left = ComputeRmsDb (out_r, 0, 2400, 4800);
	r_right = ComputeRmsDb (out_r, 1, 2400, 4800);
	assert (fabs (l_left - r_right) < 0.3 && fabs (l_right - r_left) < 0.3);
	assert (ComputeItdLag (out_imp, imp_frames) > 14);

	free (mono_pcm);
	free (impulse);
	free (out_n);
	free (out_k);
	free (out_l);
	free (out_r);
	free (out_imp);
	printf ("SDK Audio: neutral HRTF bass (60Hz %+.1f vs KEMAR %+.1f dB, ILD +%.1f dB) passed\n", n_60 - n_1k, k_60 - n_1k, ild);
}

static void TestResamplerAndLimiter (void)
{
	const int      frames_11k = 2205;
	const int      frames_48k = 9600;
	short         *pcm_11k = (short *)TestAlloc ((size_t)frames_11k * sizeof (short));
	short         *pcm_lim = (short *)TestAlloc ((size_t)frames_48k * 2u * sizeof (short));
	float         *out_sinc = (float *)TestAlloc ((size_t)frames_48k * 2u * sizeof (float));
	float         *out_lim_off = (float *)TestAlloc ((size_t)frames_48k * 2u * sizeof (float));
	float         *out_lim_on = (float *)TestAlloc ((size_t)frames_48k * 2u * sizeof (float));
	QrTestLoopback lb;
	char           res_name[64];
	int            res_id;
	double         sig, alias, d_off, d_on;
	int            i;

	for (i = 0; i < frames_11k; i++)
		pcm_11k[i] = (short)(16000.0 * sin (2.0 * M_PI * 1000.0 * i / 11025.0));
	for (i = 0; i < frames_48k; i++)
	{
		short s = (short)(16000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0));
		pcm_lim[i * 2] = s;
		pcm_lim[i * 2 + 1] = s;
	}

	OpenLoopback (&lb, 1, "neutral", 0);
	res_id = qrAudioSelectBestResampler (res_name, (int)sizeof (res_name));
	assert (res_id >= 0 && strstr (res_name, "Sinc") != NULL);
	{
		QrTestSourceSpec s_res = {AL_FORMAT_MONO16, pcm_11k, frames_11k * 2, 11025, {0, 0, -2.0f}, AL_TRUE, 0.5f, 0, res_id, frames_48k};
		QrTestSourceSpec s_lim = {AL_FORMAT_STEREO16, pcm_lim, frames_48k * 4, 48000, {0, 0, 0}, AL_TRUE, 1.0f, AL_TRUE, -1, frames_48k};

		RenderOneSource (&lb, &s_res, out_sinc);
		RenderOneSource (&lb, &s_lim, out_lim_off);
	}
	CloseLoopback (&lb);

	OpenLoopback (&lb, 1, "neutral", 1);
	{
		QrTestSourceSpec s_lim = {AL_FORMAT_STEREO16, pcm_lim, frames_48k * 4, 48000, {0, 0, 0}, AL_TRUE, 1.0f, AL_TRUE, -1, frames_48k};
		RenderOneSource (&lb, &s_lim, out_lim_on);
	}
	CloseLoopback (&lb);

	sig = AmpToDb (ComputeDftAmp (out_sinc, 0, 2400, 4800, 1000.0));
	alias = AmpToDb (ComputeDftAmp (out_sinc, 0, 2400, 4800, 10025.0));
	assert (sig - alias >= 60.0);

	d_off = AmpToDb (ComputeDftAmp (out_lim_off, 0, 2400, 4800, 60.0));
	d_on = AmpToDb (ComputeDftAmp (out_lim_on, 0, 2400, 4800, 60.0));
	assert (fabs (d_on - d_off) < 0.2);
	for (i = 0; i < frames_48k * 2; i++)
		assert (fabsf (out_lim_on[i]) <= 1.0f);

	free (pcm_11k);
	free (pcm_lim);
	free (out_sinc);
	free (out_lim_off);
	free (out_lim_on);
	printf ("SDK Audio: %s anti-aliasing (-%.1f dB) and output limiter transparency passed\n", res_name, sig - alias);
}

static void TestEfxDirectBassAndSky (void)
{
	const double        tones[3] = {60.0, 120.0, 1000.0};
	const int           burst = 4800;
	const int           total = 28800;
	short              *stereo_pcm = (short *)TestAlloc ((size_t)burst * 2u * sizeof (short));
	short              *mono_pcm = (short *)TestAlloc ((size_t)burst * sizeof (short));
	float              *out_off = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_sub = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_norm = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_sky = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_ui = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_3d_off = (float *)TestAlloc ((size_t)burst * 2u * sizeof (float));
	float              *out_3d_open = (float *)TestAlloc ((size_t)burst * 2u * sizeof (float));
	QrTestLoopback      lb;
	QrAudioEfx          efx;
	QrAudioRoomProbe    probe_hall = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe    probe_sky = {18.0f, 18.0f, 1.0f, 0, 1};
	QrAudioSourceAcoustic ac_fp = {0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
	QrAudioSourceAcoustic ac_ui = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
	QrAudioSourceAcoustic ac_world = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig    cfg_off = {QR_AUDIO_EFX_OFF, 0.35f, 1, 1};
	QrAudioEfxConfig    cfg_sub = {QR_AUDIO_EFX_SUBTLE, 0.35f, 1, 1};
	QrAudioEfxConfig    cfg_norm = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioEfxConfig    cfg_dry3d = {QR_AUDIO_EFX_NORMAL, 0.0f, 1, 1};
	ALint               direct_mode = AL_TRUE;
	double              off_60, off_1k, atk_off, atk_sub, atk_norm, sub_tail, norm_tail;

	FillDualToneStereo (stereo_pcm, burst, tones, 3, 4000.0);
	for (int i = 0; i < burst; i++)
		mono_pcm[i] = stereo_pcm[i * 2];

	OpenLoopback (&lb, 1, "neutral", 0);
	if (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE)
		direct_mode = AL_REMIX_UNMATCHED_SOFT;
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		QrTestSourceSpec sp_fp = {AL_FORMAT_STEREO16, stereo_pcm, burst * 4, 48000, {0, 0, 0}, AL_TRUE, 0.5f, direct_mode, -1, total};
		QrTestSourceSpec sp_3d = {AL_FORMAT_MONO16, mono_pcm, burst * 2, 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, burst};
		QrTestEfxSpec    e1 = {sp_fp, &probe_hall, &ac_fp, &cfg_off};
		QrTestEfxSpec    e2 = {sp_fp, &probe_hall, &ac_fp, &cfg_sub};
		QrTestEfxSpec    e3 = {sp_fp, &probe_hall, &ac_fp, &cfg_norm};
		QrTestEfxSpec    e4 = {sp_fp, &probe_sky, &ac_fp, &cfg_norm};
		QrTestEfxSpec    e5 = {sp_fp, &probe_hall, &ac_ui, &cfg_norm};
		QrTestEfxSpec    e6 = {sp_3d, &probe_hall, &ac_world, &cfg_off};
		QrTestEfxSpec    e7 = {sp_3d, &probe_hall, &ac_world, &cfg_dry3d};

		RenderBurstWithEfx (&lb, &efx, &e1, out_off);
		RenderBurstWithEfx (&lb, &efx, &e2, out_sub);
		RenderBurstWithEfx (&lb, &efx, &e3, out_norm);
		RenderBurstWithEfx (&lb, &efx, &e4, out_sky);
		RenderBurstWithEfx (&lb, &efx, &e5, out_ui);
		RenderBurstWithEfx (&lb, &efx, &e6, out_3d_off);
		RenderBurstWithEfx (&lb, &efx, &e7, out_3d_open);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	off_60 = AmpToDb (ComputeDftAmp (out_off, 0, 1200, 2400, 60.0));
	off_1k = AmpToDb (ComputeDftAmp (out_off, 0, 1200, 2400, 1000.0));
	atk_off = AmpToDb (ComputeDftAmp (out_off, 0, 0, 960, 1000.0));
	atk_sub = AmpToDb (ComputeDftAmp (out_sub, 0, 0, 960, 1000.0));
	atk_norm = AmpToDb (ComputeDftAmp (out_norm, 0, 0, 960, 1000.0));
	assert (fabs (atk_sub - atk_off) < 0.05 && fabs (atk_norm - atk_off) < 0.05);
	assert (fabs (AmpToDb (ComputeDftAmp (out_norm, 0, 1200, 2400, 60.0)) - off_60) <= 1.5);
	assert (fabs (AmpToDb (ComputeDftAmp (out_3d_open, 0, 1200, 2400, 1000.0)) -
	              AmpToDb (ComputeDftAmp (out_3d_off, 0, 1200, 2400, 1000.0))) < 0.05);

	sub_tail = ComputeRmsDb (out_sub, 0, 9600, 14400) - off_1k;
	norm_tail = ComputeRmsDb (out_norm, 0, 9600, 14400) - off_1k;
	assert (sub_tail > -28.0 && sub_tail < -12.0);
	assert (norm_tail > -20.0 && norm_tail < -8.5 && norm_tail > sub_tail + 3.0);
	assert (ComputeRmsDb (out_sky, 0, 9600, 14400) < off_1k - 80.0);
	assert (ComputeRmsDb (out_ui, 0, 9600, 14400) < off_1k - 80.0);

	free (stereo_pcm);
	free (mono_pcm);
	free (out_off);
	free (out_sub);
	free (out_norm);
	free (out_sky);
	free (out_ui);
	free (out_3d_off);
	free (out_3d_open);
	printf ("SDK EFX: 1st-person dry bass/punch and subtle/normal tails (%.1f/%.1f dB) passed\n", sub_tail, norm_tail);
}

static void BuildCourtyardProbe (int mode, QrAudioRoomProbe *out)
{
	static const int sky_masks[4][QR_AUDIO_PROBE_RAYS] = {
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1},
		{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0},
		{0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0},
	};
	float dists[QR_AUDIO_PROBE_RAYS];
	int   is_sky[QR_AUDIO_PROBE_RAYS];
	int   i;

	for (i = 0; i < QR_AUDIO_PROBE_RAYS; i++)
	{
		float base = (i < 4) ? 12.0f : 10.0f;

		if (mode == 0)
			base = 12.0f;
		else if (mode == 3 && i == 8)
			base = 6.0f;
		is_sky[i] = sky_masks[mode][i];
		dists[i] = is_sky[i] ? 24.0f : base;
	}
	qrAudioCombineRoomHits (dists, is_sky, QR_AUDIO_PROBE_RAYS, out);
}

static void TestEfxRoomsAndOpenSky (void)
{
	const int           burst = 4800;
	const int           total = 33600;
	short              *pcm_60 = (short *)TestAlloc ((size_t)burst * sizeof (short));
	short              *pcm_1k = (short *)TestAlloc ((size_t)burst * sizeof (short));
	float              *out_60 = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_corr = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_closed = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_sky = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_edge = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float              *out_door = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	QrTestLoopback      lb;
	QrAudioEfx          efx;
	QrAudioRoomProbe    p_corr = {2.5f, 2.5f, 0.0f, 0, 1};
	QrAudioRoomProbe    p_closed, p_sky, p_edge, p_door;
	QrAudioSourceAcoustic ac = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig    cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	double              t_60, t_corr, t_closed, t_sky, t_edge, t_door;

	BuildCourtyardProbe (0, &p_closed);
	BuildCourtyardProbe (1, &p_sky);
	BuildCourtyardProbe (2, &p_edge);
	BuildCourtyardProbe (3, &p_door);
	assert (p_sky.sky_fraction >= 0.85f && p_sky.mean_dist_m <= 12.1f);

	FillTaperedToneMono (pcm_60, burst, 60.0, 12000.0, 48000);
	FillTaperedToneMono (pcm_1k, burst, 1000.0, 12000.0, 48000);

	OpenLoopback (&lb, 1, "neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);
	{
		QrTestSourceSpec s60 = {AL_FORMAT_MONO16, pcm_60, burst * 2, 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, total};
		QrTestSourceSpec s1k = {AL_FORMAT_MONO16, pcm_1k, burst * 2, 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, total};
		QrTestEfxSpec    es[] = {
			{s60, &p_closed, &ac, &cfg},
			{s1k, &p_corr, &ac, &cfg},
			{s1k, &p_closed, &ac, &cfg},
			{s1k, &p_sky, &ac, &cfg},
			{s1k, &p_edge, &ac, &cfg},
			{s1k, &p_door, &ac, &cfg},
		};
		float           *outs[] = {out_60, out_corr, out_closed, out_sky, out_edge, out_door};
		int              k;

		for (k = 0; k < 6; k++)
			RenderBurstWithEfx (&lb, &efx, &es[k], outs[k]);
	}
	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	t_60 = ComputeRmsDb (out_60, 0, 9600, 16800) - ComputeRmsDb (out_60, 0, 288, 672);
	t_corr = ComputeRmsDb (out_corr, 0, 16800, 9600) - ComputeRmsDb (out_corr, 0, 288, 672);
	t_closed = ComputeRmsDb (out_closed, 0, 9600, 14400) - ComputeRmsDb (out_closed, 0, 288, 672);
	t_sky = ComputeRmsDb (out_sky, 0, 9600, 14400) - ComputeRmsDb (out_sky, 0, 288, 672);
	t_edge = ComputeRmsDb (out_edge, 0, 9600, 14400) - ComputeRmsDb (out_edge, 0, 288, 672);
	t_door = ComputeRmsDb (out_door, 0, 9600, 14400) - ComputeRmsDb (out_door, 0, 288, 672);

	assert (t_closed > -20.0 && t_60 <= t_closed - 8.0);
	assert (ComputeRmsDb (out_closed, 0, 16800, 9600) - ComputeRmsDb (out_closed, 0, 288, 672) > t_corr + 4.0);
	assert (t_sky < -80.0 && t_edge <= t_closed - 18.0 && t_door >= t_closed - 12.0 && t_door >= t_edge + 20.0);

	free (pcm_60);
	free (pcm_1k);
	free (out_60);
	free (out_corr);
	free (out_closed);
	free (out_sky);
	free (out_edge);
	free (out_door);
	printf ("SDK EFX: rooms & sky courtyard (hall %+.1f, door %+.1f, edge %+.1f, sky %+.1f dB) passed\n",
	        t_closed, t_door, t_edge, t_sky);
}

static void TestEfxMovingRoomStability (void)
{
	const int      burst = 4800;
	const int      block = 288;
	const int      nblocks = 100;
	const int      total = block * nblocks;
	short         *pcm_1k = (short *)TestAlloc ((size_t)burst * sizeof (short));
	float         *out_stat = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float         *out_move = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	QrTestLoopback lb;
	QrAudioEfx     efx;
	QrAudioEfxConfig cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioSourceAcoustic ac = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	double         tail_stat, tail_move;
	int            run, b;

	FillTaperedToneMono (pcm_1k, burst, 1000.0, 12000.0, 48000);
	OpenLoopback (&lb, 1, "neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	for (run = 0; run < 2; run++)
	{
		ALuint           buf = 0;
		ALuint           src = 0;
		float           *out = (run == 0) ? out_stat : out_move;
		QrAudioRoomProbe p0 = {5.0f, 5.0f, 0.0f, 0, 1};
		float            flush[1024 * 2];

		qrAudioEfxReset (&efx);
		qrAudioEfxUpdateRoom (&efx, &p0, &cfg, 0.0f);

		alGenBuffers (1, &buf);
		alGenSources (1, &src);
		alBufferData (buf, AL_FORMAT_MONO16, pcm_1k, burst * 2, 48000);
		alSourcei (src, AL_BUFFER, (ALint)buf);
		alSourcei (src, AL_SOURCE_RELATIVE, AL_TRUE);
		alSource3f (src, AL_POSITION, 0, 0, -4.0f);
		alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
		alSourcef (src, AL_GAIN, 0.5f);
		qrAudioEfxConfigureSourceDefaults (&efx, src);
		qrAudioEfxApplySource (&efx, 0, src, &ac, &cfg);
		alSourcePlay (src);

		for (b = 0; b < nblocks; b++)
		{
			float            d = (run == 0) ? 5.0f : (5.0f + 0.15f * sinf ((float)b * 0.4f));
			QrAudioRoomProbe probe = {d, d, 0.0f, 0, 1};

			qrAudioEfxUpdateRoom (&efx, &probe, &cfg, 0.006f);
			lb.render_samples (lb.device, out + b * block * 2, block);
		}

		alSourceStop (src);
		qrAudioEfxDetachSource (&efx, src);
		alDeleteSources (1, &src);
		alDeleteBuffers (1, &buf);
		if (efx.available && efx.alAuxiliaryEffectSloti)
			efx.alAuxiliaryEffectSloti (efx.aux_slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
		lb.render_samples (lb.device, flush, 1024);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	tail_stat = ComputeRmsDb (out_stat, 0, 9600, 16800) - ComputeRmsDb (out_stat, 0, 1200, 2400);
	tail_move = ComputeRmsDb (out_move, 0, 9600, 16800) - ComputeRmsDb (out_move, 0, 1200, 2400);
	assert (tail_stat > -38.0 && fabs (tail_move - tail_stat) < 2.5);

	free (pcm_1k);
	free (out_stat);
	free (out_move);
	printf ("SDK EFX: 165Hz walking room stability (%+.1f vs %+.1f dB) passed\n", tail_stat, tail_move);
}

typedef struct QrClassShotSpec
{
	QrAudioSourceClass      cls;
	float                   dist_m;
	float                   occ;
	const QrAudioRoomProbe *probe;
	const QrAudioEfxConfig *cfg;
	const short            *pcm;
	int                     burst;
	int                     total;
} QrClassShotSpec;

static void RenderClassShot (QrTestLoopback *lb, QrAudioEfx *efx, const QrClassShotSpec *shot, float *out)
{
	float                 dist_norm = (shot->dist_m * 32.0f) * qrAudioClassAttenuationScale (shot->cls) / 1000.0f;
	float                 base_gain = 0.35f * qrAudioClassGainBoost (shot->cls);
	QrAudioSourceAcoustic ac = {0};
	float                 source_gain;
	QrTestSourceSpec      src = {AL_FORMAT_MONO16, shot->pcm, shot->burst * 2, 48000,
	                             {0, 0, -4.0f},    AL_TRUE,   0.0f,            0,
	                             -1,               shot->total};
	QrTestEfxSpec         spec;

	ac.occlusion = shot->occ;
	ac.dry_atten = qrAudioDistanceAttenuation (dist_norm);
	ac.reverb_weight = qrAudioClassReverbWeight (shot->cls);
	ac.is_explosive = (shot->cls == QR_AUDIO_CLASS_EXPLOSION) ? 1 : 0;

	qrAudioEfxReset (efx);
	qrAudioEfxUpdateRoom (efx, shot->probe, shot->cfg, 0.0f);
	source_gain = qrAudioEfxComputeSourceGain (efx, &ac, shot->cfg, base_gain, &ac.dry_scale, &ac.wet_scale);
	src.gain = source_gain;
	spec.src = src;
	spec.probe = shot->probe;
	spec.ac = &ac;
	spec.cfg = shot->cfg;
	RenderBurstWithEfx (lb, efx, &spec, out);
}

static void TestEfxDistanceClassesAndOcclusion (void)
{
	const int        burst = 4800;
	const int        total = 28800;
	const int        occ_n = 9600;
	short           *pcm_1k = (short *)TestAlloc ((size_t)burst * sizeof (short));
	short           *pcm_dual = (short *)TestAlloc ((size_t)occ_n * sizeof (short));
	float           *out_def = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float           *out_exp = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float           *out_sky = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	float           *out_open = (float *)TestAlloc ((size_t)occ_n * 2u * sizeof (float));
	float           *out_occ = (float *)TestAlloc ((size_t)occ_n * 2u * sizeof (float));
	float           *out_wat = (float *)TestAlloc ((size_t)occ_n * 2u * sizeof (float));
	QrAudioRoomProbe p_hall = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe p_sky = {12.0f, 12.0f, 0.90f, 0, 1};
	QrAudioRoomProbe p_wat = {10.0f, 10.0f, 0.0f, 1, 1};
	QrAudioEfxConfig cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioEfxConfig cfg_dry = {QR_AUDIO_EFX_NORMAL, 0.0f, 1, 1};
	QrTestLoopback   lb;
	QrAudioEfx       efx;
	double           def_dry, def_tail, exp_dry, exp_tail, sky_dry;
	QrClassShotSpec  s_def = {QR_AUDIO_CLASS_DEFAULT, 30.0f, 0.0f, &p_hall, &cfg, pcm_1k, burst, total};
	QrClassShotSpec  s_exp = {QR_AUDIO_CLASS_EXPLOSION, 30.0f, 0.0f, &p_hall, &cfg, pcm_1k, burst, total};
	QrClassShotSpec  s_sky = {QR_AUDIO_CLASS_EXPLOSION, 30.0f, 0.0f, &p_sky, &cfg, pcm_1k, burst, total};
	QrClassShotSpec  s_open = {QR_AUDIO_CLASS_EXPLOSION, 10.0f, 0.0f, &p_hall, &cfg_dry, pcm_dual, occ_n, occ_n};
	QrClassShotSpec  s_occ = {QR_AUDIO_CLASS_EXPLOSION, 10.0f, 1.0f, &p_hall, &cfg_dry, pcm_dual, occ_n, occ_n};
	QrClassShotSpec  s_wat = {QR_AUDIO_CLASS_DEFAULT, 10.0f, 0.0f, &p_wat, &cfg_dry, pcm_dual, occ_n, occ_n};

	assert (qrAudioDistanceAttenuation (0.0f) == 1.0f);
	assert (qrAudioDistanceAttenuation (1.0f) > 0.05f && qrAudioDistanceAttenuation (2.5f) == 0.0f);

	FillTaperedToneMono (pcm_1k, burst, 1000.0, 12000.0, 48000);
	for (int i = 0; i < occ_n; i++)
		pcm_dual[i] = (short)(4000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0) +
		                      4000.0 * sin (2.0 * M_PI * 4000.0 * i / 48000.0));

	OpenLoopback (&lb, 1, "neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	RenderClassShot (&lb, &efx, &s_def, out_def);
	RenderClassShot (&lb, &efx, &s_exp, out_exp);
	RenderClassShot (&lb, &efx, &s_sky, out_sky);
	RenderClassShot (&lb, &efx, &s_open, out_open);
	RenderClassShot (&lb, &efx, &s_occ, out_occ);
	RenderClassShot (&lb, &efx, &s_wat, out_wat);

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	def_dry = ComputeRmsDb (out_def, 0, 288, 672);
	def_tail = ComputeRmsDb (out_def, 0, 9600, 14400);
	exp_dry = ComputeRmsDb (out_exp, 0, 288, 672);
	exp_tail = ComputeRmsDb (out_exp, 0, 9600, 14400);
	sky_dry = ComputeRmsDb (out_sky, 0, 288, 672);

	assert (exp_dry >= def_dry + 14.0 && exp_tail >= def_tail + 11.0);
	assert (exp_tail > exp_dry - 12.0 && fabs (sky_dry - exp_dry) < 1.5);
	assert (ComputeRmsDb (out_sky, 0, 9600, 14400) < sky_dry - 80.0);
	assert (AmpToDb (ComputeDftAmp (out_open, 0, 2400, 4800, 4000.0)) -
	        AmpToDb (ComputeDftAmp (out_occ, 0, 2400, 4800, 4000.0)) >= 10.0);
	assert (AmpToDb (ComputeDftAmp (out_occ, 0, 2400, 4800, 60.0)) -
	        AmpToDb (ComputeDftAmp (out_open, 0, 2400, 4800, 60.0)) >= -4.5);
	assert (AmpToDb (ComputeDftAmp (out_wat, 0, 2400, 4800, 4000.0)) <
	        AmpToDb (ComputeDftAmp (out_wat, 0, 2400, 4800, 60.0)) - 10.0);

	free (pcm_1k);
	free (pcm_dual);
	free (out_def);
	free (out_exp);
	free (out_sky);
	free (out_open);
	free (out_occ);
	free (out_wat);
	printf ("SDK EFX: 30m distance explosion vs default (dry %.1f vs %.1f dB, tail %.1f vs %.1f dB) passed\n",
	        exp_dry, def_dry, exp_tail, def_tail);
}

static void RenderSmoothSequence (QrTestLoopback *lb, QrAudioEfx *efx, const QrAudioEfxConfig *cfg,
                                  const short *pcm, float *out, float *out_wet_in, float *out_wet_sky)
{
	const int block = 480;
	const int nblocks = 110;
	ALuint    buf = 0;
	ALuint    src = 0;
	int       b;

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, AL_FORMAT_MONO16, pcm, 48000 * 2, 48000);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_LOOPING, AL_TRUE);
	alSourcei (src, AL_SOURCE_RELATIVE, AL_TRUE);
	alSource3f (src, AL_POSITION, 0, 0, -4.0f);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, 0.5f);
	qrAudioEfxConfigureSourceDefaults (efx, src);
	alSourcePlay (src);

	for (b = 0; b < nblocks; b++)
	{
		int                   in_water = (b >= 30 && b < 60) ? 1 : 0;
		int                   in_sky = (b >= 60) ? 1 : 0;
		QrAudioRoomProbe      probe = {in_sky ? 18.0f : 10.0f, in_sky ? 18.0f : 10.0f, in_sky ? 1.0f : 0.0f, in_water, 1};
		QrAudioSourceAcoustic ac = {in_water ? 1.0f : 0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};

		qrAudioEfxUpdateRoom (efx, &probe, cfg, 0.01f);
		qrAudioEfxApplySource (efx, 0, src, &ac, cfg);
		if (b == 29)
			*out_wet_in = efx->wet_gain;
		if (b == nblocks - 1)
			*out_wet_sky = efx->wet_gain;
		lb->render_samples (lb->device, out + b * block * 2, block);
	}

	alSourceStop (src);
	qrAudioEfxDetachSource (efx, src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
}

static double ComputeMaxSampleJump (const float *out, int total_frames)
{
	double max_jump = 0.0;
	int    i;

	for (i = 0; i < total_frames * 2; i++)
		assert (isfinite (out[i]) && fabsf (out[i]) < 1.0f);
	for (i = 481; i < total_frames; i++)
	{
		double dl = fabs ((double)out[i * 2] - (double)out[(i - 1) * 2]);
		double dr = fabs ((double)out[i * 2 + 1] - (double)out[(i - 1) * 2 + 1]);
		if (dl > max_jump)
			max_jump = dl;
		if (dr > max_jump)
			max_jump = dr;
	}
	return max_jump;
}

static void TestEfxSmoothTransitions (void)
{
	const int        total = 480 * 110;
	short           *pcm = (short *)TestAlloc (48000u * sizeof (short));
	float           *out = (float *)TestAlloc ((size_t)total * 2u * sizeof (float));
	QrTestLoopback   lb;
	QrAudioEfx       efx;
	QrAudioEfxConfig cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	double           max_jump;
	float            wet_in = 0.0f;
	float            wet_sky = 0.0f;
	int              i;

	for (i = 0; i < 48000; i++)
		pcm[i] = (short)(4000.0 * sin (2.0 * M_PI * 440.0 * i / 48000.0));

	OpenLoopback (&lb, 1, "neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);
	RenderSmoothSequence (&lb, &efx, &cfg, pcm, out, &wet_in, &wet_sky);
	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	max_jump = ComputeMaxSampleJump (out, total);
	assert (max_jump < 0.15 && wet_in > 0.50f && wet_sky < wet_in * 0.50f);

	free (pcm);
	free (out);
	printf ("SDK EFX: smooth transitions (max delta %.4f, wet %.2f -> %.2f) passed\n", max_jump, wet_in, wet_sky);
}

int main (void)
{
#if defined(_WIN32) && defined(_MSC_VER)
	_set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
	_CrtSetReportMode (_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile (_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
#endif
	TestDeviceAndProfileSelection ();
	TestFirstPersonDirectBypass ();
	TestNeutralHrtfBassAndSpatial ();
	TestResamplerAndLimiter ();
	TestEfxDirectBassAndSky ();
	TestEfxRoomsAndOpenSky ();
	TestEfxMovingRoomStability ();
	TestEfxDistanceClassesAndOcclusion ();
	TestEfxSmoothTransitions ();
	return 0;
}
