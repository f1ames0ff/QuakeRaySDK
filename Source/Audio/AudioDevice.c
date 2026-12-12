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

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "qray/audio_device.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static void QrAudioCopyStr (char *dst, int cap, const char *src)
{
	int i = 0;

	if (!dst || cap <= 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	while (i + 1 < cap && src[i] != '\0')
	{
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static int QrAudioAppendStr (char *dst, int cap, int *pos, const char *src)
{
	int i = 0;

	if (!dst || !pos || !src || cap <= 0 || *pos >= cap)
		return 0;
	while (*pos + 1 < cap && src[i] != '\0')
		dst[(*pos)++] = src[i++];
	dst[*pos] = '\0';
	return src[i] == '\0';
}

static int QrAudioAsciiLower (int c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A' + 'a';
	return c;
}

static int QrAudioStrcasecmp (const char *a, const char *b)
{
	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	while (*a && *b)
	{
		int da = QrAudioAsciiLower ((unsigned char)*a);
		int db = QrAudioAsciiLower ((unsigned char)*b);
		if (da != db)
			return da - db;
		a++;
		b++;
	}
	return QrAudioAsciiLower ((unsigned char)*a) - QrAudioAsciiLower ((unsigned char)*b);
}

static int QrAudioStrncasecmp (const char *a, const char *b, size_t n)
{
	size_t i;

	if (!n)
		return 0;
	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	for (i = 0; i < n; i++)
	{
		int da = QrAudioAsciiLower ((unsigned char)a[i]);
		int db = QrAudioAsciiLower ((unsigned char)b[i]);
		if (da != db || !a[i] || !b[i])
			return da - db;
	}
	return 0;
}

static const char *QrAudioStrcasestr (const char *haystack, const char *needle)
{
	size_t needle_len;

	if (!haystack || !needle)
		return NULL;
	needle_len = strlen (needle);
	if (!needle_len)
		return haystack;
	while (*haystack)
	{
		if (QrAudioStrncasecmp (haystack, needle, needle_len) == 0)
			return haystack;
		haystack++;
	}
	return NULL;
}

const char *qrAudioHrtfStatusName (int status)
{
	switch (status)
	{
	case ALC_HRTF_DISABLED_SOFT:
		return "disabled";
	case ALC_HRTF_ENABLED_SOFT:
		return "enabled";
	case ALC_HRTF_DENIED_SOFT:
		return "denied";
	case ALC_HRTF_REQUIRED_SOFT:
		return "required";
	case ALC_HRTF_HEADPHONES_DETECTED_SOFT:
		return "enabled (headphones detected)";
	case ALC_HRTF_UNSUPPORTED_FORMAT_SOFT:
		return "unsupported format";
	default:
		return "not supported";
	}
}

static int QrAudioHasLocalHrtfEnv (void)
{
#ifdef _WIN32
	char  buf[8];
	DWORD len = GetEnvironmentVariableA ("ALSOFT_LOCAL_PATH", buf, (DWORD)sizeof (buf));
	return (len > 0) ? 1 : 0;
#else
	const char *existing = getenv ("ALSOFT_LOCAL_PATH");
	return (existing && existing[0]) ? 1 : 0;
#endif
}

static int QrAudioGetExeDir (char *out_dir, int cap)
{
	char  exe_path[1024];
	char *slash;

#ifdef _WIN32
	DWORD len = GetModuleFileNameA (NULL, exe_path, (DWORD)sizeof (exe_path));
	char *bslash;

	if (len == 0 || len >= (DWORD)sizeof (exe_path))
		return 0;
	slash = strrchr (exe_path, '/');
	bslash = strrchr (exe_path, '\\');
	if (bslash && (!slash || bslash > slash))
		slash = bslash;
#elif defined(__APPLE__)
	uint32_t size = (uint32_t)sizeof (exe_path);

	if (_NSGetExecutablePath (exe_path, &size) != 0)
		return 0;
	exe_path[sizeof (exe_path) - 1] = '\0';
	slash = strrchr (exe_path, '/');
#else
	ssize_t len = readlink ("/proc/self/exe", exe_path, sizeof (exe_path) - 1);

	if (len <= 0 || (size_t)len >= sizeof (exe_path))
		return 0;
	exe_path[len] = '\0';
	slash = strrchr (exe_path, '/');
#endif
	if (!slash)
		return 0;
	*slash = '\0';
	QrAudioCopyStr (out_dir, cap, exe_path);
	return 1;
}

static int QrAudioIsDirectory (const char *path)
{
#ifdef _WIN32
	DWORD attrib = GetFileAttributesA (path);
	return (attrib != INVALID_FILE_ATTRIBUTES && (attrib & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
	struct stat st;
	return (stat (path, &st) == 0 && S_ISDIR (st.st_mode)) ? 1 : 0;
#endif
}

void qrAudioConfigureLocalHrtfPath (void)
{
	char exe_dir[1024];
	char hrtf_dir[1024];
	int  pos = 0;

	if (QrAudioHasLocalHrtfEnv ())
		return;
	if (!QrAudioGetExeDir (exe_dir, (int)sizeof (exe_dir)))
		return;

#ifdef _WIN32
	if (!QrAudioAppendStr (hrtf_dir, (int)sizeof (hrtf_dir), &pos, exe_dir) ||
	    !QrAudioAppendStr (hrtf_dir, (int)sizeof (hrtf_dir), &pos, "\\hrtf"))
		return;
#else
	if (!QrAudioAppendStr (hrtf_dir, (int)sizeof (hrtf_dir), &pos, exe_dir) ||
	    !QrAudioAppendStr (hrtf_dir, (int)sizeof (hrtf_dir), &pos, "/hrtf"))
		return;
#endif
	if (!QrAudioIsDirectory (hrtf_dir))
		return;

#ifdef _WIN32
	_putenv_s ("ALSOFT_LOCAL_PATH", hrtf_dir);
#else
	setenv ("ALSOFT_LOCAL_PATH", hrtf_dir, 0);
#endif
}

static void QrAudioScanKnownHrtfs (ALCdevice *device, LPALCGETSTRINGISOFT get_string, ALCint count,
                                   int *out_builtin, int *out_neutral)
{
	ALCint i;

	*out_builtin = -1;
	*out_neutral = -1;
	for (i = 0; get_string && i < count; i++)
	{
		const char *name = get_string (device, ALC_HRTF_SPECIFIER_SOFT, i);

		if (!name)
			continue;
		if (QrAudioStrcasecmp (name, "Built-In HRTF") == 0)
			*out_builtin = (int)i;
		if (QrAudioStrcasecmp (name, "quakeray-neutral") == 0)
			*out_neutral = (int)i;
	}
}

static int QrAudioFindCustomHrtf (ALCdevice *device, LPALCGETSTRINGISOFT get_string, ALCint count, const char *profile)
{
	size_t profile_len = strlen (profile);
	ALCint i;

	for (i = 0; get_string && i < count; i++)
	{
		const char *name = get_string (device, ALC_HRTF_SPECIFIER_SOFT, i);
		if (name && QrAudioStrcasecmp (name, profile) == 0)
			return (int)i;
	}
	if (profile_len == 0)
		return -1;
	for (i = 0; get_string && i < count; i++)
	{
		const char *name = get_string (device, ALC_HRTF_SPECIFIER_SOFT, i);
		if (name && QrAudioStrncasecmp (name, profile, profile_len) == 0)
			return (int)i;
	}
	return -1;
}

static int QrAudioResolveCustomHrtf (ALCdevice *device, LPALCGETSTRINGISOFT get_string, ALCint count,
                                    const char *profile, int builtin_id,
                                    char *out_fallback_msg, int out_fallback_cap)
{
	int hrtf_id = QrAudioFindCustomHrtf (device, get_string, count, profile);

	if (hrtf_id >= 0)
		return hrtf_id;

	hrtf_id = (builtin_id >= 0) ? builtin_id : ((count > 0) ? 0 : -1);
	if (hrtf_id >= 0 && out_fallback_msg && out_fallback_cap > 0)
	{
		int pos = 0;

		QrAudioAppendStr (out_fallback_msg, out_fallback_cap, &pos, "OpenAL: HRTF profile \"");
		QrAudioAppendStr (out_fallback_msg, out_fallback_cap, &pos, profile);
		QrAudioAppendStr (out_fallback_msg, out_fallback_cap, &pos, "\" not found, falling back to ");
		QrAudioAppendStr (out_fallback_msg, out_fallback_cap, &pos, (builtin_id >= 0) ? "Built-In HRTF" : "default");
	}
	return hrtf_id;
}

static int QrAudioSelectNamedHrtf (ALCdevice *device, LPALCGETSTRINGISOFT get_string, ALCint count,
                                   const char *profile, char *out_fallback_msg, int out_fallback_cap)
{
	int builtin_id = -1;
	int neutral_id = -1;
	int hrtf_id = -1;

	QrAudioScanKnownHrtfs (device, get_string, count, &builtin_id, &neutral_id);
	if (QrAudioStrcasecmp (profile, "neutral") == 0)
	{
		hrtf_id = neutral_id;
		if (hrtf_id < 0 && builtin_id >= 0)
		{
			QrAudioCopyStr (out_fallback_msg, out_fallback_cap,
			                "OpenAL: HRTF profile \"quakeray-neutral\" not found, falling back to Built-In HRTF");
			return builtin_id;
		}
		return hrtf_id;
	}
	if (QrAudioStrcasecmp (profile, "kemar") == 0)
		return builtin_id;
	return QrAudioResolveCustomHrtf (device, get_string, count, profile, builtin_id, out_fallback_msg, out_fallback_cap);
}

int qrAudioSelectHrtfProfile (ALCdevice *device, int hrtf_mode, const char *profile,
                              char *out_fallback_msg, int out_fallback_cap)
{
	LPALCGETSTRINGISOFT get_string;
	ALCint              count = 0;
	int                 hrtf_id;
	const char         *effective_profile = (profile && profile[0]) ? profile : "neutral";

	if (out_fallback_msg && out_fallback_cap > 0)
		out_fallback_msg[0] = '\0';
	if (!device || hrtf_mode <= 0)
		return -1;
	if (alcIsExtensionPresent (device, "ALC_SOFT_HRTF") != ALC_TRUE)
		return -1;

	get_string = (LPALCGETSTRINGISOFT)alcGetProcAddress (device, "alcGetStringiSOFT");
	alcGetIntegerv (device, ALC_NUM_HRTF_SPECIFIERS_SOFT, 1, &count);
	if (hrtf_mode == 1 && count <= 0)
		return -2;

	hrtf_id = QrAudioSelectNamedHrtf (device, get_string, count, effective_profile, out_fallback_msg, out_fallback_cap);
	if (hrtf_id < 0 && count > 0)
		hrtf_id = 0;
	return hrtf_id;
}

static int QrAudioPushAttrPair (ALCint *attrs, int max_attrs, int *count, ALCint key, ALCint val)
{
	if (*count + 3 > max_attrs)
		return 0;
	attrs[(*count)++] = key;
	attrs[(*count)++] = val;
	return 1;
}

static int QrAudioAppendHrtfAttrs (ALCdevice *device, const QrAudioContextConfig *cfg, ALCint *out_attrs,
                                   int max_attrs, int *count, char *out_notice, int out_notice_cap)
{
	int    hrtf_id;
	ALCint mode_val;

	if (alcIsExtensionPresent (device, "ALC_SOFT_HRTF") != ALC_TRUE)
		return 1;

	hrtf_id = qrAudioSelectHrtfProfile (device, cfg->hrtf_mode, cfg->hrtf_profile, out_notice, out_notice_cap);
	if (hrtf_id == -2)
	{
		QrAudioCopyStr (out_notice, out_notice_cap, "OpenAL: no HRTF datasets available");
		return 0;
	}
	mode_val = (cfg->hrtf_mode <= 0) ? ALC_FALSE : ((cfg->hrtf_mode == 1) ? ALC_TRUE : ALC_DONT_CARE_SOFT);
	if (!QrAudioPushAttrPair (out_attrs, max_attrs, count, ALC_HRTF_SOFT, mode_val))
		return 0;
	if (hrtf_id >= 0 && !QrAudioPushAttrPair (out_attrs, max_attrs, count, ALC_HRTF_ID_SOFT, hrtf_id))
		return 0;
	return 1;
}

static int QrAudioExtEnabled (ALCdevice *device, const char *ext_name, int enabled)
{
	return enabled && alcIsExtensionPresent (device, ext_name) == ALC_TRUE;
}

int qrAudioBuildContextAttrs (ALCdevice *device, const QrAudioContextConfig *cfg,
                              ALCint *out_attrs, int max_attrs,
                              char *out_notice, int out_notice_cap)
{
	int n = 0;

	if (out_notice && out_notice_cap > 0)
		out_notice[0] = '\0';
	if (!device || !cfg || !out_attrs || max_attrs < 2)
		return -1;
	if (!QrAudioAppendHrtfAttrs (device, cfg, out_attrs, max_attrs, &n, out_notice, out_notice_cap))
		return -1;
	if (QrAudioExtEnabled (device, "ALC_SOFT_output_limiter", cfg->enable_limiter) &&
	    !QrAudioPushAttrPair (out_attrs, max_attrs, &n, ALC_OUTPUT_LIMITER_SOFT, ALC_TRUE))
		return -1;
	if (QrAudioExtEnabled (device, "ALC_EXT_EFX", cfg->request_efx))
	{
		ALCint sends = (cfg->max_aux_sends > 0) ? cfg->max_aux_sends : 2;
		if (!QrAudioPushAttrPair (out_attrs, max_attrs, &n, ALC_MAX_AUXILIARY_SENDS, sends))
			return -1;
	}
	if (cfg->sample_rate > 0 &&
	    !QrAudioPushAttrPair (out_attrs, max_attrs, &n, ALC_FREQUENCY, (ALCint)cfg->sample_rate))
		return -1;

	out_attrs[n] = 0;
	return n;
}

static int QrAudioRankResamplerName (const char *name)
{
	if (!name)
		return 99;
	if (QrAudioStrcasecmp (name, "BSinc24") == 0 || QrAudioStrcasecmp (name, "23rd order Sinc") == 0)
		return 0;
	if (QrAudioStrcasecmp (name, "23rd order Sinc (fast)") == 0 || QrAudioStrcasecmp (name, "FastBSinc24") == 0)
		return 1;
	if (QrAudioStrcasecmp (name, "BSinc12") == 0 || QrAudioStrcasecmp (name, "11th order Sinc") == 0)
		return 2;
	if (QrAudioStrcasecmp (name, "11th order Sinc (fast)") == 0 || QrAudioStrcasecmp (name, "FastBSinc12") == 0)
		return 3;
	if (QrAudioStrcasestr (name, "Cubic") != NULL)
		return 4;
	return 99;
}

int qrAudioSelectBestResampler (char *out_name, int out_name_cap)
{
	LPALGETSTRINGISOFT get_string;
	ALint              num_resamplers = 0;
	int                best_idx = -1;
	int                best_rank = 99;
	int                i;

	QrAudioCopyStr (out_name, out_name_cap, "default");
	if (alIsExtensionPresent ("AL_SOFT_source_resampler") != AL_TRUE)
		return -1;

	get_string = (LPALGETSTRINGISOFT)alGetProcAddress ("alGetStringiSOFT");
	alGetIntegerv (AL_NUM_RESAMPLERS_SOFT, &num_resamplers);
	if (!get_string || num_resamplers <= 0)
		return -1;

	for (i = 0; i < (int)num_resamplers; i++)
	{
		const char *name = get_string (AL_RESAMPLER_NAME_SOFT, i);
		int         rank = QrAudioRankResamplerName (name);

		if (rank < best_rank)
		{
			best_rank = rank;
			best_idx = i;
		}
	}

	if (best_idx < 0)
		best_idx = (int)alGetInteger (AL_DEFAULT_RESAMPLER_SOFT);
	if (best_idx >= 0 && best_idx < (int)num_resamplers)
	{
		const char *chosen = get_string (AL_RESAMPLER_NAME_SOFT, best_idx);
		if (chosen && chosen[0])
			QrAudioCopyStr (out_name, out_name_cap, chosen);
		return best_idx;
	}
	return -1;
}
