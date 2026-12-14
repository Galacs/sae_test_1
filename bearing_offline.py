#!/usr/bin/env python3
"""Offline two-microphone bearing, matching main/bearing.c.

Usage:
    python3 bearing_offline.py recording.wav          # stereo: ch0, ch1
    python3 bearing_offline.py mic0.wav mic1.wav      # two mono files
    python3 bearing_offline.py recording.wav --spacing 0.20

The two microphones are a linear array.  theta = 0 points from mic0 to mic1,
theta = 90 is broadside.  A two-mic array cannot distinguish theta from
360 - theta.
"""

import argparse

import numpy as np
from scipy import signal
from scipy.io import wavfile

SPEED_OF_SOUND = 343.0
LOW_HZ = 800.0
HIGH_HZ = 2000.0
NFFT = 4096


def load_audio(paths):
    if len(paths) == 1:
        fs, data = wavfile.read(paths[0])
        if data.ndim != 2 or data.shape[1] < 2:
            raise SystemExit("stereo WAV expected (mic0 = left, mic1 = right)")
        return fs, data[:, 0].astype(float), data[:, 1].astype(float)

    if len(paths) != 2:
        raise SystemExit("give one stereo WAV or two mono WAV files")

    fs0, a = wavfile.read(paths[0])
    fs1, b = wavfile.read(paths[1])
    if fs0 != fs1:
        raise SystemExit("the two files must have the same sample rate")
    if a.ndim > 1:
        a = a[:, 0]
    if b.ndim > 1:
        b = b[:, 0]
    n = min(len(a), len(b))
    return fs0, a[:n].astype(float), b[:n].astype(float)


def gcc_phat_delay(x0, x1, fs):
    n = len(x0)
    w = np.hanning(n)
    x0f = np.fft.rfft(x0 * w)
    x1f = np.fft.rfft(x1 * w)
    cross = x0f * np.conj(x1f)
    mag = np.abs(cross)
    cross = cross / np.maximum(mag, 0.01 * mag.max() + 1e-12)
    corr = np.fft.irfft(cross, n)
    corr = np.concatenate((corr[-n // 2:], corr[:n // 2]))

    peak = int(np.argmax(corr))
    left, centre, right = corr[peak - 1], corr[peak], corr[peak + 1]
    offset = 0.5 * (left - right) / (left - 2.0 * centre + right + 1e-30)
    lag = peak - n // 2 + offset
    tau = -lag / fs

    std = np.std(corr)
    ratio = centre / std if std > 0 else 0.0
    return tau, ratio


def bearing(tau, spacing, offset_us):
    tau = tau - offset_us * 1e-6
    c = -tau * SPEED_OF_SOUND / spacing
    c = np.clip(c, -1.0, 1.0)
    return np.degrees(np.arccos(c))


def main():
    parser = argparse.ArgumentParser(description="Two-microphone GCC-PHAT bearing")
    parser.add_argument("files", nargs="+", help="one stereo WAV or two mono WAVs")
    parser.add_argument("--spacing", type=float, default=0.20, help="mic spacing in metres (default 0.20)")
    parser.add_argument("--offset-us", type=float, default=0.0, help="TDOA calibration offset in microseconds")
    parser.add_argument("--start", type=float, default=0.0, help="start time in seconds")
    parser.add_argument("--duration", type=float, default=None, help="duration in seconds")
    args = parser.parse_args()

    fs, x0, x1 = load_audio(args.files)
    if args.start > 0:
        x0 = x0[int(args.start * fs):]
        x1 = x1[int(args.start * fs):]
    if args.duration:
        x0 = x0[:int(args.duration * fs)]
        x1 = x1[:int(args.duration * fs)]

    high = min(HIGH_HZ, 0.45 * fs)
    sos = signal.butter(4, [LOW_HZ, high], btype="band", fs=fs, output="sos")
    x0 = signal.sosfiltfilt(sos, x0)
    x1 = signal.sosfiltfilt(sos, x1)

    if len(x0) < NFFT:
        raise SystemExit(f"need at least {NFFT} samples")

    print(f"fs={fs} Hz  spacing={args.spacing * 100:.0f} cm  band={LOW_HZ:.0f}-{high:.0f} Hz")
    for start in range(0, len(x0) - NFFT + 1, NFFT // 2):
        tau, ratio = gcc_phat_delay(x0[start:start + NFFT], x1[start:start + NFFT], fs)
        theta = bearing(tau, args.spacing, args.offset_us)
        print(f"t={start / fs:7.3f} s  theta={theta:6.1f} deg  "
              f"tau={tau * 1e6:+8.1f} us  peak={ratio:5.1f}")


if __name__ == "__main__":
    main()
