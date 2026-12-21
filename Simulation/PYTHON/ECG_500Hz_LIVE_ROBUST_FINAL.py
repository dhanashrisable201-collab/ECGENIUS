import socket
import csv
import time
import os
import sys
from collections import deque

import numpy as np
import matplotlib.pyplot as plt
from scipy.signal import butter, iirnotch, tf2sos, sosfilt, sosfilt_zi

# ============================================================
# ECG 500 Hz — ROBUST LIVE MONITOR / RECORDER
# ============================================================
# Designed to prevent the previous failure mode:
#   Python starts -> waits forever -> window disappears
#
# Features:
#   - IP + mDNS connection attempts
#   - bounded connection attempts with clear diagnostics
#   - automatic reconnect after connection loss
#   - no silent exit
#   - raw CSV recording
#   - live raw + filtered ECG
#   - missing-sample detection
#   - measured receive rate
#   - graceful stop
# ============================================================

# -------------------- Connection --------------------

ESP32_IP = "10.193.212.108"
ESP32_HOSTNAME = "ecg-esp32.local"
PORT = 8080

# If the ESP32 gets a new IP, the hostname is tried automatically.
# The IP above is retained as a fast first attempt.

SAMPLE_RATE = 500

CONNECT_TIMEOUT = 4
RETRY_DELAY = 2
MAX_CONNECTION_ATTEMPTS = 30

# Reconnect automatically if an established TCP connection is lost.
MAX_RECONNECT_ATTEMPTS = 30

# -------------------- Recording --------------------

CSV_NAME = "ECG_500Hz_RAW_RECORDING.csv"
DISPLAY_SECONDS = 10

# -------------------- Display filtering --------------------

NOTCH_FREQUENCY = 50.0
NOTCH_Q = 30.0

LOW_CUTOFF = 0.5
HIGH_CUTOFF = 40.0
FILTER_ORDER = 4

# ============================================================
# FILTER DESIGN
# ============================================================

sos_bp = butter(
    FILTER_ORDER,
    [LOW_CUTOFF, HIGH_CUTOFF],
    btype="bandpass",
    fs=SAMPLE_RATE,
    output="sos"
)

b_notch, a_notch = iirnotch(
    w0=NOTCH_FREQUENCY,
    Q=NOTCH_Q,
    fs=SAMPLE_RATE
)

sos_notch = tf2sos(b_notch, a_notch)

zi_notch = None
zi_bp = None


def reset_filters():
    global zi_notch, zi_bp
    zi_notch = None
    zi_bp = None


def initialize_filters(first_value):
    global zi_notch, zi_bp

    zi_notch = (
        sosfilt_zi(sos_notch) *
        float(first_value)
    )

    zi_bp = (
        sosfilt_zi(sos_bp) *
        float(first_value)
    )


def filter_one_sample(value):

    global zi_notch, zi_bp

    if zi_notch is None:
        initialize_filters(value)

    x = np.array(
        [float(value)],
        dtype=np.float64
    )

    y, zi_notch = sosfilt(
        sos_notch,
        x,
        zi=zi_notch
    )

    y, zi_bp = sosfilt(
        sos_bp,
        y,
        zi=zi_bp
    )

    return float(y[0])


# ============================================================
# NETWORK HELPERS
# ============================================================

def resolve_hostnames():
    """Return usable addresses for the ESP32."""

    addresses = []

    # 1. Current configured IP.
    if ESP32_IP:
        addresses.append(ESP32_IP)

    # 2. mDNS hostname.
    try:
        info = socket.getaddrinfo(
            ESP32_HOSTNAME,
            PORT,
            socket.AF_INET,
            socket.SOCK_STREAM
        )

        for item in info:
            ip = item[4][0]

            if ip not in addresses:
                addresses.append(ip)

    except socket.gaierror:
        pass

    return addresses


def try_connection(address):
    """Try one TCP connection with a bounded timeout."""

    sock = socket.socket(
        socket.AF_INET,
        socket.SOCK_STREAM
    )

    sock.setsockopt(
        socket.IPPROTO_TCP,
        socket.TCP_NODELAY,
        1
    )

    sock.settimeout(CONNECT_TIMEOUT)

    try:

        print(
            f"Trying ESP32 at {address}:{PORT} ..."
        )

        sock.connect(
            (address, PORT)
        )

        # Normal blocking receive after connection.
        sock.settimeout(None)

        print(
            f"CONNECTED to ESP32 at {address}:{PORT}"
        )

        return sock

    except Exception as exc:

        print(
            f"  Failed: {type(exc).__name__}: {exc}"
        )

        try:
            sock.close()
        except Exception:
            pass

        return None


def connect_to_esp32():
    """Keep trying known IP and mDNS until successful or user stops."""

    print()
    print("==============================================")
    print("       ECG 500 Hz ROBUST LIVE RECORDER")
    print("==============================================")
    print("Configured IP :", ESP32_IP)
    print("mDNS hostname :", ESP32_HOSTNAME)
    print("TCP port      :", PORT)
    print("Sample rate   :", SAMPLE_RATE, "Hz")
    print()
    print("Starting connection manager...")
    print()

    for attempt in range(1, MAX_CONNECTION_ATTEMPTS + 1):

        addresses = resolve_hostnames()

        if not addresses:
            print(
                f"Attempt {attempt}/{MAX_CONNECTION_ATTEMPTS}: "
                "No ESP32 address resolved."
            )
        else:
            print(
                f"Attempt {attempt}/{MAX_CONNECTION_ATTEMPTS}"
            )

        for address in addresses:

            sock = try_connection(address)

            if sock is not None:
                return sock, address

        if attempt < MAX_CONNECTION_ATTEMPTS:

            print(
                f"No connection. Retrying in "
                f"{RETRY_DELAY} seconds..."
            )

            time.sleep(RETRY_DELAY)

    print()
    print("================================================")
    print("ESP32 CONNECTION COULD NOT BE ESTABLISHED.")
    print("================================================")
    print()
    print("Verify:")
    print("  1. ESP32 is powered.")
    print("  2. Arduino says 'Waiting for Python...'.")
    print("  3. PC and ESP32 use the same Wi-Fi/hotspot.")
    print("  4. ESP32 IP shown in Arduino matches this program.")
    print()
    print("The program will remain open long enough to show")
    print("the real network error instead of silently closing.")
    print()

    raise SystemExit(1)


# ============================================================
# GRAPH
# ============================================================

max_points = SAMPLE_RATE * DISPLAY_SECONDS

times = deque(maxlen=max_points)
raw_buffer = deque(maxlen=max_points)
filtered_buffer = deque(maxlen=max_points)

fig = None
ax = None
raw_line = None
filtered_line = None


def create_graph():

    global fig, ax
    global raw_line, filtered_line

    plt.ion()

    fig, ax = plt.subplots(
        figsize=(13, 6)
    )

    raw_line, = ax.plot(
        [],
        [],
        linewidth=0.7,
        label="Raw ECG"
    )

    filtered_line, = ax.plot(
        [],
        [],
        linewidth=1.1,
        label="Live filtered ECG"
    )

    ax.set_title(
        "LIVE ECG — 500 Hz"
    )

    ax.set_xlabel(
        "Time (seconds)"
    )

    ax.set_ylabel(
        "ADC value"
    )

    ax.grid(True)
    ax.legend()

    fig.tight_layout()


def redraw():

    if fig is None:
        return

    if len(times) < 2:
        return

    t = np.asarray(times)
    r = np.asarray(raw_buffer)
    f = np.asarray(filtered_buffer)

    raw_line.set_data(
        t,
        r
    )

    filtered_line.set_data(
        t,
        f
    )

    ax.set_xlim(
        t[0],
        t[-1]
    )

    combined = np.concatenate(
        (r, f)
    )

    low = np.percentile(
        combined,
        1
    )

    high = np.percentile(
        combined,
        99
    )

    if high <= low:
        high = low + 1

    margin = 0.10 * (
        high - low
    )

    ax.set_ylim(
        low - margin,
        high + margin
    )

    fig.canvas.draw_idle()
    fig.canvas.flush_events()


# ============================================================
# RECORDING
# ============================================================

def open_recording_file():

    file_exists = os.path.exists(
        CSV_NAME
    )

    csv_file = open(
        CSV_NAME,
        "a",
        newline="",
        buffering=1
    )

    writer = csv.writer(
        csv_file
    )

    # Add header only to a new/empty file.
    if not file_exists or os.path.getsize(CSV_NAME) == 0:

        writer.writerow([
            "sample_number",
            "timestamp_us",
            "raw_ecg",
            "lead_status"
        ])

    return csv_file, writer


# ============================================================
# MAIN ACQUISITION
# ============================================================

def main():

    global total_samples
    global missing_samples
    global lead_off_samples
    global last_sample_number

    total_samples = 0
    missing_samples = 0
    lead_off_samples = 0
    last_sample_number = None

    reset_filters()

    create_graph()

    csv_file, writer = open_recording_file()

    client = None
    connected_address = None

    start_time = time.time()

    try:

        client, connected_address = (
            connect_to_esp32()
        )

        print()
        print(
            "Recording continuously from:",
            connected_address
        )
        print(
            "Close the graph or press Ctrl+C to stop."
        )
        print()

        buffer = b""

        while True:

            try:

                data = client.recv(
                    16384
                )

            except (
                ConnectionResetError,
                ConnectionAbortedError,
                BrokenPipeError,
                OSError
            ) as exc:

                print()
                print(
                    "TCP connection lost:",
                    type(exc).__name__,
                    exc
                )

                print(
                    "Attempting automatic reconnect..."
                )

                try:
                    client.close()
                except Exception:
                    pass

                client = None

                # Reconnect without destroying the
                # existing CSV or analysis counters.
                reconnected = False

                for retry in range(
                    1,
                    MAX_RECONNECT_ATTEMPTS + 1
                ):

                    print(
                        f"Reconnect attempt "
                        f"{retry}/{MAX_RECONNECT_ATTEMPTS}"
                    )

                    try:

                        client, connected_address = (
                            connect_to_esp32()
                        )

                        # TCP reconnect starts a new stream.
                        # Clear partial text only.
                        buffer = b""

                        # Reset causal filter state to avoid
                        # carrying an invalid transient across
                        # a connection interruption.
                        reset_filters()

                        reconnected = True

                        print(
                            "Reconnected successfully."
                        )

                        break

                    except SystemExit:
                        time.sleep(
                            RETRY_DELAY
                        )

                    except Exception as reconnect_error:

                        print(
                            "Reconnect error:",
                            type(reconnect_error).__name__,
                            reconnect_error
                        )

                        time.sleep(
                            RETRY_DELAY
                        )

                if not reconnected:

                    print(
                        "Automatic reconnect failed."
                    )

                    break

                continue

            if not data:

                print()
                print(
                    "ESP32 closed the TCP connection."
                )

                print(
                    "Attempting automatic reconnect..."
                )

                try:
                    client.close()
                except Exception:
                    pass

                client = None

                # Force the same reconnect mechanism.
                # This avoids silently ending the recording.
                while client is None:

                    try:

                        client, connected_address = (
                            connect_to_esp32()
                        )

                        buffer = b""
                        reset_filters()

                        print(
                            "Reconnected successfully."
                        )

                    except SystemExit:

                        time.sleep(
                            RETRY_DELAY
                        )

                continue

            buffer += data

            while b"\n" in buffer:

                line, buffer = (
                    buffer.split(
                        b"\n",
                        1
                    )
                )

                line = line.strip()

                if not line:
                    continue

                try:

                    parts = line.decode(
                        "utf-8"
                    ).split(",")

                    if len(parts) != 4:
                        continue

                    sample_number = int(
                        parts[0]
                    )

                    timestamp_us = int(
                        parts[1]
                    )

                    raw_ecg = int(
                        parts[2]
                    )

                    lead_status = int(
                        parts[3]
                    )

                except (
                    ValueError,
                    UnicodeDecodeError
                ):

                    continue

                # ------------------------------
                # Sequence validation
                # ------------------------------

                if last_sample_number is not None:

                    expected = (
                        last_sample_number + 1
                    )

                    if sample_number > expected:

                        missing_samples += (
                            sample_number - expected
                        )

                last_sample_number = (
                    sample_number
                )

                total_samples += 1

                lead_off_samples += int(
                    lead_status
                )

                # ------------------------------
                # Filtering
                # ------------------------------

                filtered_ecg = (
                    filter_one_sample(
                        raw_ecg
                    )
                )

                # ------------------------------
                # Save RAW data
                # ------------------------------

                writer.writerow([
                    sample_number,
                    timestamp_us,
                    raw_ecg,
                    lead_status
                ])

                # ------------------------------
                # Display
                # ------------------------------

                t = (
                    timestamp_us /
                    1_000_000.0
                )

                times.append(t)
                raw_buffer.append(raw_ecg)
                filtered_buffer.append(
                    filtered_ecg
                )

                if total_samples % 25 == 0:

                    redraw()

                if not plt.fignum_exists(
                    fig.number
                ):

                    raise KeyboardInterrupt

    except KeyboardInterrupt:

        print()
        print(
            "Stopping recording..."
        )

    except Exception as exc:

        print()
        print(
            "UNEXPECTED ERROR:"
        )
        print(
            type(exc).__name__,
            ":",
            exc
        )

        print(
            "The error has been displayed instead of"
            " silently closing the program."
        )

    finally:

        if client is not None:

            try:
                client.close()
            except Exception:
                pass

        try:
            csv_file.flush()
            csv_file.close()
        except Exception:
            pass

    elapsed = (
        time.time() - start_time
    )

    print()
    print("==============================================")
    print("              RECORDING SUMMARY")
    print("==============================================")

    print(
        "Samples received :",
        total_samples
    )

    print(
        "Missing samples  :",
        missing_samples
    )

    print(
        "Lead-off samples :",
        lead_off_samples
    )

    print(
        "Elapsed time     :",
        round(elapsed, 2),
        "seconds"
    )

    if elapsed > 0:

        print(
            "Receive rate     :",
            round(
                total_samples / elapsed,
                2
            ),
            "samples/sec"
        )

    print(
        "CSV saved as     :",
        CSV_NAME
    )

    print("==============================================")

    plt.ioff()

    try:
        plt.show()
    except Exception:
        pass


if __name__ == "__main__":

    try:
        main()

    except Exception as final_error:

        print()
        print("FATAL ERROR:")
        print(
            type(final_error).__name__,
            ":",
            final_error
        )
        print()
        input(
            "Press ENTER to close this window..."
        )
