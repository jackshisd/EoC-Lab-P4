
"""
Clean up a throat / neck contact-mic voice recording.

Usage:
    python clean_throat_mic.py input.wav output.wav [--channel 0] [--no-exciter]

Dependencies:
    pip install numpy scipy soundfile noisereduce
"""
import argparse
import numpy as np
import scipy.signal as sig
import soundfile as sf
import noisereduce as nr


# ---------- filters ----------
def butter(x, sr, kind, freq, order=4):
    sos = sig.butter(order, freq, btype=kind, fs=sr, output="sos")
    return sig.sosfiltfilt(sos, x)


def peaking_eq(x, sr, f0, gain_db, q):
    """RBJ biquad peaking EQ."""
    A = 10 ** (gain_db / 40)
    w0 = 2 * np.pi * f0 / sr
    alpha = np.sin(w0) / (2 * q)
    b = [1 + alpha * A, -2 * np.cos(w0), 1 - alpha * A]
    a = [1 + alpha / A, -2 * np.cos(w0), 1 - alpha / A]
    return sig.filtfilt(np.array(b) / a[0], np.array(a) / a[0], x)


def high_shelf(x, sr, f0, gain_db, s=1.0):
    """RBJ biquad high shelf."""
    A = 10 ** (gain_db / 40)
    w0 = 2 * np.pi * f0 / sr
    alpha = np.sin(w0) / 2 * np.sqrt((A + 1 / A) * (1 / s - 1) + 2)
    c = np.cos(w0)
    b = [A * ((A + 1) + (A - 1) * c + 2 * np.sqrt(A) * alpha),
         -2 * A * ((A - 1) + (A + 1) * c),
         A * ((A + 1) + (A - 1) * c - 2 * np.sqrt(A) * alpha)]
    a = [(A + 1) - (A - 1) * c + 2 * np.sqrt(A) * alpha,
         2 * ((A - 1) - (A + 1) * c),
         (A + 1) - (A - 1) * c - 2 * np.sqrt(A) * alpha]
    return sig.filtfilt(np.array(b) / a[0], np.array(a) / a[0], x)


# ---------- processing stages ----------
def exciter(x, sr, band=(500, 2000), drive=3.0, mix=0.15):
    """Generate upper harmonics from the midrange the throat mic did capture.
    Throat mics lose most real content above ~2 kHz, so EQ alone just boosts noise;
    soft saturation of the mid band creates plausible 'brightness' instead."""
    mid = butter(x, sr, "bandpass", band, order=2)
    sat = np.tanh(drive * mid / (np.abs(mid).max() + 1e-12))
    harm = butter(sat, sr, "highpass", band[1], order=4)  # keep only new harmonics
    harm *= np.sqrt(np.mean(mid ** 2)) / (np.sqrt(np.mean(harm ** 2)) + 1e-12)
    return x + mix * harm


def compress(x, sr, thresh_db=-24, ratio=3.0, attack=0.005, release=0.08):
    """Simple feed-forward RMS compressor."""
    a_att = np.exp(-1 / (attack * sr))
    a_rel = np.exp(-1 / (release * sr))
    env = np.zeros_like(x)
    level = 0.0
    sq = x ** 2
    for i in range(len(x)):
        c = a_att if sq[i] > level else a_rel
        level = c * level + (1 - c) * sq[i]
        env[i] = level
    lvl_db = 10 * np.log10(env + 1e-12)
    over = np.maximum(lvl_db - thresh_db, 0)
    gain_db = -over * (1 - 1 / ratio)
    return x * 10 ** (gain_db / 20)


def normalize(x, peak_db=-1.0):
    return x * (10 ** (peak_db / 20) / (np.abs(x).max() + 1e-12))


def process(x, sr, use_exciter=True):
    # 1. Remove DC, heartbeat/handling rumble
    x = x - x.mean()
    x = butter(x, sr, "highpass", 90, order=4)

    # 2. Noise reduction (stationary spectral gating, gentle so voice isn't watery)
    x = nr.reduce_noise(y=x, sr=sr, stationary=True, prop_decrease=0.8)

    # 3. EQ: tame the boomy chest/throat resonance, bring out intelligibility range
    x = peaking_eq(x, sr, 180, -4.0, 1.0)    # boom
    x = peaking_eq(x, sr, 350, -3.0, 1.2)    # mud
    x = peaking_eq(x, sr, 1200, +6.0, 0.9)   # vowel definition
    x = peaking_eq(x, sr, 2500, +8.0, 1.0)   # presence / consonants
    x = high_shelf(x, sr, 3500, +6.0)        # air (limited by what's there)

    # 4. Synthesize some missing upper harmonics
    if use_exciter:
        x = exciter(x, sr)

    # 5. Second, lighter noise pass to catch hiss raised by the boost
    x = nr.reduce_noise(y=x, sr=sr, stationary=True, prop_decrease=0.5)

    # 6. Even out the level, then normalize
    x = compress(x, sr)
    return normalize(x, -1.0)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--channel", type=int, default=0,
                   help="channel to use for stereo files (default 0 = left)")
    p.add_argument("--no-exciter", action="store_true")
    a = p.parse_args()

    x, sr = sf.read(a.input)
    if x.ndim > 1:
        x = x[:, a.channel]
    y = process(x.astype(np.float64), sr, use_exciter=not a.no_exciter)
    sf.write(a.output, y, sr, subtype="PCM_16")
    print(f"wrote {a.output} ({len(y)/sr:.1f}s @ {sr} Hz)")


if __name__ == "__main__":
    main()