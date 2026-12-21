import csv
import numpy as np
import matplotlib.pyplot as plt
from scipy.signal import (
    butter, iirnotch, sosfiltfilt, filtfilt, find_peaks
)

try:
    import pywt
    PYWT_AVAILABLE = True
except ImportError:
    PYWT_AVAILABLE = False

INPUT_CSV = "ECG_500Hz_RAW_RECORDING.csv"
SAMPLE_RATE = 500.0

LOW_CUTOFF = 0.5
HIGH_CUTOFF = 40.0
FILTER_ORDER = 4

NOTCH_FREQUENCY = 50.0
NOTCH_Q = 30.0

USE_50HZ_NOTCH = True
USE_SWT_DENOISING = True

WAVELET = "sym4"
SWT_LEVEL = 5

USE_LIGHT_SG = False
SG_WINDOW = 15
SG_POLYORDER = 2

QRS_LOW = 7.0
QRS_HIGH = 25.0
QRS_FILTER_ORDER = 3
INTEGRATION_MS = 150
MIN_HR = 40
MAX_HR = 200

OUTPUT_CSV = "ECG_500Hz_ANALYSIS.csv"

print("==============================================")
print("       ECG 500 Hz OFFLINE ANALYSIS")
print("==============================================")

sample_numbers = []
timestamps = []
raw = []
lead_status = []

with open(INPUT_CSV, "r", newline="") as f:
    reader = csv.DictReader(f)

    required = {
        "sample_number", "timestamp_us", "raw_ecg", "lead_status"
    }

    if not required.issubset(set(reader.fieldnames or [])):
        raise SystemExit("CSV does not contain the expected columns.")

    for row in reader:
        try:
            sample_numbers.append(int(row["sample_number"]))
            timestamps.append(int(row["timestamp_us"]))
            raw.append(float(row["raw_ecg"]))
            lead_status.append(int(row["lead_status"]))
        except ValueError:
            continue

if len(raw) < 1000:
    raise SystemExit("Not enough ECG data.")

sample_numbers = np.asarray(sample_numbers, dtype=np.int64)
timestamps = np.asarray(timestamps, dtype=np.int64)
raw = np.asarray(raw, dtype=np.float64)
lead_status = np.asarray(lead_status, dtype=np.int8)

dt = np.diff(timestamps) / 1_000_000.0

if len(dt):
    measured_fs = 1.0 / np.median(dt)
    timing_jitter_us = np.std(np.diff(timestamps))
else:
    measured_fs = SAMPLE_RATE
    timing_jitter_us = 0.0

print("Samples:", len(raw))
print("Measured sample rate:", round(measured_fs, 3), "Hz")
print("Timing jitter:", round(timing_jitter_us, 3), "us")
print("Lead-off samples:", int(np.sum(lead_status)))

fs = SAMPLE_RATE

# ---------- MAIN ECG FILTER ----------
x = raw - np.median(raw)

if USE_50HZ_NOTCH:
    b_notch, a_notch = iirnotch(
        w0=NOTCH_FREQUENCY, Q=NOTCH_Q, fs=fs
    )
    x_notch = filtfilt(b_notch, a_notch, x)
else:
    x_notch = x.copy()

sos_main = butter(
    FILTER_ORDER,
    [LOW_CUTOFF, HIGH_CUTOFF],
    btype="bandpass",
    fs=fs,
    output="sos"
)

clean_ecg = sosfiltfilt(sos_main, x_notch)

# ---------- SWT HIGH-QUALITY OFFLINE DENOISING ----------
def swt_denoise(signal, wavelet_name="sym4", level=5):
    if not PYWT_AVAILABLE:
        print()
        print("PyWavelets is not installed; SWT stage is skipped.")
        print("Install with: python -m pip install PyWavelets")
        return signal.copy()

    original_length = len(signal)
    block = 2 ** level
    padded_length = int(np.ceil(original_length / block) * block)

    if padded_length > original_length:
        padded = np.pad(
            signal,
            (0, padded_length - original_length),
            mode="reflect"
        )
    else:
        padded = signal.copy()

    coeffs = pywt.swt(padded, wavelet_name, level=level)

    finest_detail = coeffs[-1][1]
    sigma = np.median(np.abs(finest_detail)) / 0.6745
    sigma = max(float(sigma), 1e-12)

    threshold = sigma * np.sqrt(2.0 * np.log(len(padded)))

    new_coeffs = []

    for cA, cD in coeffs:
        cD_new = pywt.threshold(cD, threshold, mode="soft")
        new_coeffs.append((cA, cD_new))

    reconstructed = pywt.iswt(new_coeffs, wavelet_name)

    return reconstructed[:original_length]

if USE_SWT_DENOISING:
    high_quality_ecg = swt_denoise(
        clean_ecg, WAVELET, SWT_LEVEL
    )
else:
    high_quality_ecg = clean_ecg.copy()

if USE_LIGHT_SG:
    from scipy.signal import savgol_filter

    if SG_WINDOW % 2 == 0:
        raise ValueError("SG_WINDOW must be odd.")

    high_quality_ecg = savgol_filter(
        high_quality_ecg, SG_WINDOW, SG_POLYORDER
    )

# ---------- QRS DETECTION PATH ----------
sos_qrs = butter(
    QRS_FILTER_ORDER,
    [QRS_LOW, QRS_HIGH],
    btype="bandpass",
    fs=fs,
    output="sos"
)

qrs_band = sosfiltfilt(sos_qrs, clean_ecg)
derivative = np.gradient(qrs_band)
squared = derivative ** 2

integration_samples = max(
    1, int(round((INTEGRATION_MS / 1000.0) * fs))
)

kernel = np.ones(integration_samples) / integration_samples

qrs_energy = np.convolve(
    squared, kernel, mode="same"
)

median_energy = np.median(qrs_energy)
mad_energy = np.median(
    np.abs(qrs_energy - median_energy)
)

robust_sigma = 1.4826 * mad_energy

threshold = median_energy + 4.0 * max(
    robust_sigma, 1e-12
)

min_distance = int(fs * 60.0 / MAX_HR)

candidate_peaks, _ = find_peaks(
    qrs_energy,
    distance=min_distance,
    height=threshold
)

# ---------- R-PEAK REFINEMENT ----------
search_radius = int(round(0.08 * fs))
r_peaks = []

for candidate in candidate_peaks:

    start = max(0, candidate - search_radius)
    end = min(len(clean_ecg), candidate + search_radius + 1)

    local = clean_ecg[start:end]

    if len(local) == 0:
        continue

    refined = start + int(np.argmax(np.abs(local)))

    if not r_peaks or refined - r_peaks[-1] >= min_distance:
        r_peaks.append(refined)

r_peaks = np.asarray(r_peaks, dtype=np.int64)

time = np.arange(len(raw)) / fs
peak_times = r_peaks / fs

if len(r_peaks) >= 2:
    rr = np.diff(peak_times)
    bpm = 60.0 / rr
    valid = (bpm >= MIN_HR) & (bpm <= MAX_HR)
    valid_rr = rr[valid]
    valid_bpm = bpm[valid]
else:
    valid_rr = np.array([])
    valid_bpm = np.array([])

median_bpm = (
    float(np.median(valid_bpm))
    if len(valid_bpm) else None
)

print()
print("==============================================")
print("                 RESULTS")
print("==============================================")
print("Duration:", round(len(raw) / fs, 2), "seconds")
print("R-peaks:", len(r_peaks))
print(
    "Median BPM:",
    round(median_bpm, 1) if median_bpm is not None else "unavailable"
)
print(
    "Median RR:",
    round(float(np.median(valid_rr)), 4)
    if len(valid_rr) else "unavailable"
)
print("QRS candidates:", len(candidate_peaks))
print("50 Hz notch:", USE_50HZ_NOTCH)
print("SWT denoising:", USE_SWT_DENOISING)
print("==============================================")

# ---------- SAVE ANALYSIS ----------
peak_set = set(r_peaks.tolist())

with open(OUTPUT_CSV, "w", newline="") as f:
    writer = csv.writer(f)

    writer.writerow([
        "time_s", "sample_number", "raw_ecg",
        "clean_ecg", "high_quality_ecg",
        "qrs_energy", "r_peak", "lead_status"
    ])

    for i in range(len(raw)):
        writer.writerow([
            time[i],
            int(sample_numbers[i]),
            raw[i],
            clean_ecg[i],
            high_quality_ecg[i],
            qrs_energy[i],
            1 if i in peak_set else 0,
            int(lead_status[i])
        ])

print("Saved:", OUTPUT_CSV)

# ---------- GRAPHS ----------
plt.figure(figsize=(14, 5))
plt.plot(time, raw, linewidth=0.7)
plt.title("500 Hz RAW AD8232 ECG")
plt.xlabel("Time (seconds)")
plt.ylabel("ADC value")
plt.grid(True)
plt.tight_layout()

plt.figure(figsize=(14, 5))
plt.plot(time, clean_ecg, linewidth=1.0)
plt.title("500 Hz FILTERED ECG — 0.5–40 Hz")
plt.xlabel("Time (seconds)")
plt.ylabel("Amplitude")
plt.grid(True)
plt.tight_layout()

plt.figure(figsize=(14, 5))
plt.plot(time, high_quality_ecg, linewidth=1.1, label="High-quality ECG")

if len(r_peaks):
    plt.scatter(
        peak_times,
        high_quality_ecg[r_peaks],
        s=35,
        label="R-peaks",
        zorder=3
    )

plt.title("HIGH-QUALITY 500 Hz ECG + R-PEAKS")
plt.xlabel("Time (seconds)")
plt.ylabel("Amplitude")
plt.grid(True)
plt.legend()
plt.tight_layout()

plt.figure(figsize=(14, 5))
plt.plot(time, qrs_energy, linewidth=1.0, label="QRS integrated energy")
plt.axhline(threshold, linestyle="--", label="Adaptive threshold")

if len(candidate_peaks):
    plt.scatter(
        candidate_peaks / fs,
        qrs_energy[candidate_peaks],
        s=30,
        label="QRS candidates"
    )

plt.title("QRS DETECTION — 500 Hz")
plt.xlabel("Time (seconds)")
plt.ylabel("Energy")
plt.grid(True)
plt.legend()
plt.tight_layout()

plt.show()
