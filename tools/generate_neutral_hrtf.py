#!/usr/bin/env python3
# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
#

"""Generate and verify a neutral, bass-flat 128-tap MinPHR03 HRTF dataset."""

from __future__ import annotations

import argparse
import cmath
import math
import struct
from pathlib import Path

MAGIC_V3 = b"MinPHR03"
TARGET_IR_SIZE = 128
FFT_SIZE = 512
FADE_SAMPLES = 16
UNITY_CENTER_AMP = 1.0 / math.sqrt(2.0)  # -3.0103 dB per channel
MAX_PEAK_LIMIT = 0.98
INT24_SCALE = 8388608.0


def _default_input_path(sdk_root: Path) -> Path:
    host_vendored = sdk_root.parent / "third_party/openal-soft/hrtf/Default HRTF.mhr"
    if host_vendored.is_file():
        return host_vendored
    system_path = Path("/usr/share/openal/hrtf/Default HRTF.mhr")
    if system_path.is_file():
        return system_path
    return host_vendored


def _bit_reverse_permute(buf: list[complex]) -> None:
    n = len(buf)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j ^= bit
        if i < j:
            buf[i], buf[j] = buf[j], buf[i]


def fft_radix2(samples: list[complex] | list[float], inverse: bool = False) -> list[complex]:
    buf = [complex(x) for x in samples]
    n = len(buf)
    if n == 0 or (n & (n - 1)) != 0:
        raise ValueError(f"FFT size must be a power of 2, got {n}")
    _bit_reverse_permute(buf)

    sign = 1.0 if inverse else -1.0
    length = 2
    while length <= n:
        half = length >> 1
        w_step = cmath.rect(1.0, sign * 2.0 * math.pi / length)
        for start in range(0, n, length):
            w = 1.0 + 0.0j
            for k in range(half):
                u = buf[start + k]
                t = w * buf[start + k + half]
                buf[start + k] = u + t
                buf[start + k + half] = u - t
                w *= w_step
        length <<= 1

    if inverse:
        inv_n = 1.0 / n
        buf = [v * inv_n for v in buf]
    return buf


def read_mhr_v3(path: Path) -> dict:
    data = path.read_bytes()
    if len(data) < 16 or data[:8] != MAGIC_V3:
        raise ValueError(f"{path} is not a valid MinPHR03 dataset")

    sample_rate, channel_type, ir_size, fd_count = struct.unpack_from("<IBBB", data, 8)
    if channel_type != 0:
        raise ValueError(f"Expected ChanType_LeftOnly (0), got {channel_type}")
    if fd_count != 1:
        raise ValueError(f"Expected fd_count == 1, got {fd_count}")

    ofs = 15
    distance_mm, ev_count = struct.unpack_from("<HB", data, ofs)
    ofs += 3
    az_counts = list(struct.unpack_from(f"<{ev_count}B", data, ofs))
    ofs += ev_count

    total_irs = sum(az_counts)
    expected_size = ofs + total_irs * ir_size * 3 + total_irs
    if len(data) != expected_size:
        raise ValueError(
            f"Size mismatch in {path}: got {len(data)}, expected {expected_size}"
        )

    irs: list[list[float]] = []
    for i in range(total_irs):
        base = ofs + i * ir_size * 3
        ir: list[float] = []
        for n in range(ir_size):
            p = base + n * 3
            val = data[p] | (data[p + 1] << 8) | (data[p + 2] << 16)
            if val & 0x800000:
                val -= 0x1000000
            ir.append(val / INT24_SCALE)
        irs.append(ir)

    delay_ofs = ofs + total_irs * ir_size * 3
    delays = list(data[delay_ofs : delay_ofs + total_irs])

    return {
        "sample_rate": sample_rate,
        "channel_type": channel_type,
        "ir_size": ir_size,
        "fd_count": fd_count,
        "distance_mm": distance_mm,
        "ev_count": ev_count,
        "az_counts": az_counts,
        "irs": irs,
        "delays": delays,
    }


def write_mhr_v3(path: Path, dataset: dict) -> None:
    out = bytearray()
    out += MAGIC_V3
    out += struct.pack(
        "<IBBB",
        dataset["sample_rate"],
        dataset["channel_type"],
        dataset["ir_size"],
        dataset["fd_count"],
    )
    out += struct.pack("<HB", dataset["distance_mm"], dataset["ev_count"])
    out += bytes(dataset["az_counts"])

    for ir in dataset["irs"]:
        for sample in ir:
            q = max(-8388608, min(8388607, round(sample * INT24_SCALE)))
            u = q & 0xFFFFFF
            out.append(u & 0xFF)
            out.append((u >> 8) & 0xFF)
            out.append((u >> 16) & 0xFF)

    out += bytes(dataset["delays"])
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(out))


def _solid_angle_weights(az_counts: list[int]) -> list[float]:
    ev_count = len(az_counts)
    thetas = [(-0.5 * math.pi) + math.pi * e / (ev_count - 1) for e in range(ev_count)]
    weights: list[float] = []
    for e, az_count in enumerate(az_counts):
        lo = -0.5 * math.pi if e == 0 else 0.5 * (thetas[e - 1] + thetas[e])
        hi = 0.5 * math.pi if e == ev_count - 1 else 0.5 * (thetas[e] + thetas[e + 1])
        ring_area = max(math.sin(hi) - math.sin(lo), 1e-12)
        weights.extend([ring_area / az_count] * az_count)
    return weights


def _smooth_log_spectrum(log_vals: list[float], sample_rate: int, fft_size: int) -> list[float]:
    num_bins = fft_size // 2 + 1
    out = [0.0] * num_bins
    # Log-frequency Gaussian smoothing (~1/6 octave FWHM) for bins > 0.
    sigma_oct = (1.0 / 6.0) / 2.354820045
    inv_2sig2 = 0.5 / (sigma_oct * sigma_oct)
    for k in range(1, num_bins):
        log2_fk = math.log2(k * sample_rate / fft_size)
        w_sum = 0.0
        v_sum = 0.0
        for m in range(1, num_bins):
            diff = math.log2(m * sample_rate / fft_size) - log2_fk
            if abs(diff) > 3.5 * sigma_oct:
                continue
            w = math.exp(-(diff * diff) * inv_2sig2)
            w_sum += w
            v_sum += w * log_vals[m]
        out[k] = v_sum / w_sum if w_sum > 0.0 else log_vals[k]
    out[0] = out[1]
    return out


def _soft_clamp_log(val: float, lo: float, hi: float) -> float:
    if val < lo:
        return lo - 0.25 * math.tanh((lo - val) * 2.0)
    if val > hi:
        return hi + 0.25 * math.tanh((val - hi) * 2.0)
    return val


def _min_phase_ir(mag_half: list[float], target_ir_size: int) -> list[float]:
    fft_size = (len(mag_half) - 1) * 2
    full_mag = mag_half + mag_half[-2:0:-1]
    cep = fft_radix2([math.log(max(m, 1e-6)) for m in full_mag], inverse=True)

    windowed = [0.0 + 0.0j] * fft_size
    windowed[0] = cep[0]
    for k in range(1, fft_size // 2):
        windowed[k] = 2.0 * cep[k]
    windowed[fft_size // 2] = cep[fft_size // 2]

    spec = [cmath.exp(v) for v in fft_radix2(windowed, inverse=False)]
    ir = [v.real for v in fft_radix2(spec, inverse=True)][:target_ir_size]

    fade_start = target_ir_size - FADE_SAMPLES
    for i in range(FADE_SAMPLES):
        gain = 0.5 * (1.0 + math.cos(math.pi * (i + 1) / FADE_SAMPLES))
        ir[fade_start + i] *= gain
    return ir


def _dtft_mag(ir: list[float], freq: float, sample_rate: int) -> float:
    w = 2.0 * math.pi * freq / sample_rate
    acc = 0.0j
    for n, h in enumerate(ir):
        acc += h * cmath.rect(1.0, -w * n)
    return abs(acc)


def _ev_az_index(az_counts: list[int], ev_idx: int, az_idx: int) -> int:
    return sum(az_counts[:ev_idx]) + (az_idx % az_counts[ev_idx])


def _compute_magnitude_spectra(irs: list[list[float]], num_bins: int) -> list[list[float]]:
    mags: list[list[float]] = []
    for ir in irs:
        padded = list(ir) + [0.0] * (FFT_SIZE - len(ir))
        spec = fft_radix2(padded, inverse=False)
        mags.append([abs(spec[k]) for k in range(num_bins)])
    return mags


def _compute_diffuse_spectrum(mags: list[list[float]], az_counts: list[int], num_bins: int) -> list[float]:
    weights = _solid_angle_weights(az_counts)
    w_total = sum(weights)
    num_irs = len(mags)
    diffuse = [0.0] * num_bins
    for k in range(num_bins):
        acc = sum(weights[i] * (mags[i][k] ** 2) for i in range(num_irs))
        diffuse[k] = max(math.sqrt(acc / w_total), 1e-5)
    return diffuse


def _build_target_spectrum(
    mag: list[float],
    diffuse: list[float],
    sample_rate: int,
    low_ref_bins: list[int],
) -> list[float]:
    num_bins = len(diffuse)
    lo_db_lim = math.log(10.0 ** (-10.0 / 20.0))
    hi_db_lim = math.log(10.0 ** (6.0 / 20.0))
    contrast = 0.55

    rel = [mag[k] / diffuse[k] for k in range(num_bins)]
    smooth_log = _smooth_log_spectrum(
        [math.log(max(val, 1e-4)) for val in rel],
        sample_rate,
        FFT_SIZE,
    )
    l_avg = sum(rel[k] for k in low_ref_bins) / len(low_ref_bins)
    log_l = math.log(max(0.78, min(1.22, 1.0 + 0.45 * (l_avg - 1.0))))

    t_mag = [0.0] * num_bins
    for k in range(num_bins):
        fk = k * sample_rate / FFT_SIZE
        hi_log = _soft_clamp_log(smooth_log[k] * contrast, lo_db_lim, hi_db_lim)
        if fk <= 180.0:
            log_m = log_l
        elif fk >= 350.0:
            log_m = hi_log
        else:
            t = (fk - 180.0) / (350.0 - 180.0)
            w_blend = 0.5 - 0.5 * math.cos(math.pi * t)
            log_m = (1.0 - w_blend) * log_l + w_blend * hi_log
        t_mag[k] = math.exp(log_m)
    return t_mag


def _synthesize_scaled_irs(target_mags: list[list[float]], global_scale: float) -> list[list[float]]:
    new_irs: list[list[float]] = []
    max_abs = 0.0
    for target in target_mags:
        ir = _min_phase_ir([m * global_scale for m in target], TARGET_IR_SIZE)
        peak = max(abs(x) for x in ir)
        max_abs = max(max_abs, peak)
        new_irs.append(ir)

    if max_abs >= MAX_PEAK_LIMIT:
        limiter_scale = 0.97 / max_abs
        return [[x * limiter_scale for x in ir] for ir in new_irs]
    return new_irs


def synthesize_neutral_dataset(src: dict) -> dict:
    sample_rate = src["sample_rate"]
    az_counts = src["az_counts"]
    ev_count = src["ev_count"]
    num_bins = FFT_SIZE // 2 + 1

    mags = _compute_magnitude_spectra(src["irs"], num_bins)
    diffuse = _compute_diffuse_spectrum(mags, az_counts, num_bins)
    low_ref_bins = [
        k for k in range(1, num_bins) if 250.0 <= (k * sample_rate / FFT_SIZE) <= 420.0
    ]
    target_mags = [
        _build_target_spectrum(mag, diffuse, sample_rate, low_ref_bins) for mag in mags
    ]

    front_idx = _ev_az_index(az_counts, ev_count // 2, 0)
    prelim_front_ir = _min_phase_ir(target_mags[front_idx], TARGET_IR_SIZE)
    ref_freqs = [60.0, 100.0, 150.0, 200.0, 300.0, 500.0, 1000.0, 2000.0]
    avg_front = sum(_dtft_mag(prelim_front_ir, f, sample_rate) for f in ref_freqs) / len(ref_freqs)
    global_scale = UNITY_CENTER_AMP / max(avg_front, 1e-6)

    return {
        "sample_rate": sample_rate,
        "channel_type": src["channel_type"],
        "ir_size": TARGET_IR_SIZE,
        "fd_count": src["fd_count"],
        "distance_mm": src["distance_mm"],
        "ev_count": ev_count,
        "az_counts": az_counts,
        "irs": _synthesize_scaled_irs(target_mags, global_scale),
        "delays": list(src["delays"]),
    }


def _to_db(mag: float) -> float:
    return 20.0 * math.log10(max(mag, 1e-9))


def _check_dataset_metadata(src: dict, dst: dict, dst_path: Path) -> float:
    expected_bytes = 15 + 3 + dst["ev_count"] + len(dst["irs"]) * TARGET_IR_SIZE * 3 + len(dst["irs"])
    actual_bytes = dst_path.stat().st_size
    if actual_bytes != expected_bytes:
        raise AssertionError(f"Expected {expected_bytes} bytes, got {actual_bytes}")
    if dst["ir_size"] != TARGET_IR_SIZE:
        raise AssertionError(f"Expected ir_size={TARGET_IR_SIZE}, got {dst['ir_size']}")
    if dst["delays"] != src["delays"]:
        raise AssertionError("ITD delays were altered")

    peak = max(abs(x) for ir in dst["irs"] for x in ir)
    if not math.isfinite(peak) or peak >= MAX_PEAK_LIMIT:
        raise AssertionError(f"Peak magnitude {peak:.4f} exceeds {MAX_PEAK_LIMIT}")
    return peak


def _collect_band_tables(src: dict, dst: dict) -> dict[str, dict[int, float]]:
    az_counts = dst["az_counts"]
    ev_mid = dst["ev_count"] // 2
    az_n = az_counts[ev_mid]
    idx_front = _ev_az_index(az_counts, ev_mid, 0)
    idx_far90 = _ev_az_index(az_counts, ev_mid, az_n // 4)
    idx_back = _ev_az_index(az_counts, ev_mid, az_n // 2)
    idx_near90 = _ev_az_index(az_counts, ev_mid, (3 * az_n) // 4)

    sr = dst["sample_rate"]
    freqs = [40, 60, 100, 150, 200, 300, 500, 1000, 2000, 4000, 8000]
    print("Freq(Hz) | KEMAR 0° | Neutral 0° | Near -90° | Far +90° | Back 180°")
    print("---------+----------+------------+-----------+----------+----------")
    bands: dict[str, dict[int, float]] = {"front": {}, "near": {}, "far": {}, "back": {}}
    for f in freqs:
        k_db = _to_db(_dtft_mag(src["irs"][idx_front], float(f), sr))
        f_db = _to_db(_dtft_mag(dst["irs"][idx_front], float(f), sr))
        n_db = _to_db(_dtft_mag(dst["irs"][idx_near90], float(f), sr))
        r_db = _to_db(_dtft_mag(dst["irs"][idx_far90], float(f), sr))
        b_db = _to_db(_dtft_mag(dst["irs"][idx_back], float(f), sr))
        bands["front"][f] = f_db
        bands["near"][f] = n_db
        bands["far"][f] = r_db
        bands["back"][f] = b_db
        print(f"{f:8d} | {k_db:+7.2f}  | {f_db:+9.2f}  | {n_db:+8.2f}  | {r_db:+7.2f}  | {b_db:+8.2f}")
    return bands


def _assert_spectral_targets(
    front_db: dict[int, float],
    near_db: dict[int, float],
    far_db: dict[int, float],
) -> float:
    for f in (40, 60, 100, 150, 200):
        if not (-4.0 <= front_db[f] <= -2.0):
            raise AssertionError(f"Front bass at {f} Hz = {front_db[f]:+.2f} dB outside [-4.0, -2.0]")
    for f in (500, 1000, 2000, 4000):
        if not (-5.5 <= front_db[f] <= -1.0):
            raise AssertionError(f"Front mid at {f} Hz = {front_db[f]:+.2f} dB outside [-5.5, -1.0]")
    if front_db[8000] < -14.0:
        raise AssertionError(f"Front 8000 Hz = {front_db[8000]:+.2f} dB too attenuated (< -14.0)")

    ild_2_4k = 0.5 * ((near_db[2000] - far_db[2000]) + (near_db[4000] - far_db[4000]))
    if ild_2_4k < 3.0:
        raise AssertionError(f"90 deg ILD (2-4 kHz) = {ild_2_4k:.2f} dB < 3.0 dB")
    return ild_2_4k


def _compute_front_back_rms(dst: dict) -> float:
    az_counts = dst["az_counts"]
    ev_mid = dst["ev_count"] // 2
    az_n = az_counts[ev_mid]
    idx_front = _ev_az_index(az_counts, ev_mid, 0)
    idx_back = _ev_az_index(az_counts, ev_mid, az_n // 2)
    sr = dst["sample_rate"]
    fb_bins = [2000 + 250 * i for i in range(33)]
    fb_rms = math.sqrt(
        sum(
            (
                _to_db(_dtft_mag(dst["irs"][idx_front], float(f), sr))
                - _to_db(_dtft_mag(dst["irs"][idx_back], float(f), sr))
            )
            ** 2
            for f in fb_bins
        )
        / len(fb_bins)
    )
    if fb_rms < 1.5:
        raise AssertionError(f"Front vs back RMS diff (2-10 kHz) = {fb_rms:.2f} dB < 1.5 dB")
    return fb_rms


def verify_datasets(src: dict, dst_path: Path) -> None:
    dst = read_mhr_v3(dst_path)
    peak = _check_dataset_metadata(src, dst, dst_path)
    bands = _collect_band_tables(src, dst)
    ild_2_4k = _assert_spectral_targets(bands["front"], bands["near"], bands["far"])
    fb_rms = _compute_front_back_rms(dst)
    actual_bytes = dst_path.stat().st_size
    print(
        f"Verification PASSED: bytes={actual_bytes}, peak={peak:.4f}, "
        f"ILD(2-4kHz)={ild_2_4k:.2f} dB, F/B_RMS={fb_rms:.2f} dB, delays=exact"
    )


def main(argv: list[str] | None = None) -> int:
    sdk_root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description="Generate neutral 128-tap MinPHR03 HRTF dataset.")
    parser.add_argument("--input", type=Path, default=_default_input_path(sdk_root))
    parser.add_argument(
        "--output",
        type=Path,
        default=sdk_root / "Assets/audio/quakeray-neutral.mhr",
    )
    parser.add_argument("--verify", action="store_true", help="Run spectral/ITD/ILD/peak checks.")
    parser.add_argument(
        "--verify-only",
        action="store_true",
        help="Verify existing output without regenerating.",
    )
    args = parser.parse_args(argv)

    src = read_mhr_v3(args.input)
    if not args.verify_only:
        neutral = synthesize_neutral_dataset(src)
        write_mhr_v3(args.output, neutral)
        print(f"Wrote {args.output} ({args.output.stat().st_size} bytes)")

    if args.verify or args.verify_only:
        verify_datasets(src, args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
