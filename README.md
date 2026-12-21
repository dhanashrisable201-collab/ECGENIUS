# ECGENIUS
# ECG Signal Acquisition, Processing and Monitoring System

## 1. Project Overview

ECGENIUS is an ECG signal monitoring project developed using ESP32, Arduino UNO, AD8232 ECG sensor and Python.

The main purpose of this project is to collect ECG signals, remove unwanted noise, detect heartbeats and calculate heart rate information such as BPM (Beats Per Minute) and RR interval.

The project has two parts:

- **Simulation:** ESP32 collects ECG data and Python performs visualization and analysis.
- **Final Implementation:** ESP32 processes ECG signals and sends information to Arduino UNO, which displays the results on a TFT LCD.

## 2. Project Architecture

### A. Simulation

1. The AD8232 sensor provides the ECG signal.
2. ESP32 collects ECG samples at a nominal rate of 500 Hz.
3. ESP32 sends the data to Python through Wi-Fi.
4. Python displays the raw and filtered ECG signals and records the data in a CSV file.
5. Another Python program reads the recorded data and performs offline analysis.
6. The program detects R-peaks and calculates BPM and RR intervals.

### B. Final Implementation

1. The AD8232 sensor provides the ECG signal.
2. ESP32 collects and processes the ECG signal.
3. Digital filters are used to reduce unwanted noise.
4. The ESP32 detects R-peaks and calculates BPM and RR intervals.
5. Processed information is sent to Arduino UNO through UART communication.
6. Arduino UNO displays the information on a TFT LCD dashboard.

## 3. Hardware Connections

### A. AD8232 ECG Sensor to ESP32

| AD8232 Pin | ESP32 Pin |
|------------|-----------|
| GND        | GND       |
| 3.3V       | 3V3       |
| OUTPUT     | GPIO 32   |
| LO+        | GPIO 34   |
| LO-        | GPIO 35   |
| SDN        | GPIO 33   |

**Purpose of connections:**
- OUTPUT carries the ECG signal to ESP32.
- LO+ and LO- are used to detect electrode lead-off conditions.
- SDN controls the shutdown function of the AD8232 module.
- GND and 3.3V provide power connections.

### B. ESP32 to Arduino UNO
| ESP32 Pin | Arduino UNO Pin |
|-----------|-----------------|
| GPIO 17 (TX) | D0 (RX) |
| GND | GND |
- Communication is done using UART serial communication.
- Baud rate: 115200.
- ESP32 sends processed ECG information to Arduino UNO.
- Arduino UNO receives and displays the information.

**Note:** The communication is one-way in this implementation. Arduino UNO does not send data back to ESP32.

### C. Arduino UNO to TFT LCD

The TFT LCD is connected to Arduino UNO through its display interface and is controlled using the MCUFRIEND_kbv library.

The LCD displays:
- BPM
- RR interval
- Lead status
- Rhythm status
- ECG core status
- Filter status

## 4. File Descriptions

### Simulation – Python

**1. ECG_500Hz_LIVE_ROBUST_FINAL.py**

This program receives ECG data from ESP32 through Wi-Fi.

Main functions:
- Displays raw and filtered ECG signals in real time.
- Reduces noise using digital filters.
- Saves raw ECG data in a CSV file.
- Detects missing samples.
- Handles connection interruptions and reconnection attempts.

**2. ECG_500Hz_ANALYZER-1.py**

This program performs offline ECG analysis using the saved CSV file.

Main functions:
- Reads recorded ECG data.
- Removes noise using digital filters and wavelet denoising.
- Detects R-peaks.
- Calculates BPM and RR intervals.
- Generates graphs of ECG signals and detected peaks.
- Saves analysis results in a CSV file.

### Simulation – ESP32

This code collects ECG samples using ESP32 ADC Continuous Mode with DMA.

Main functions:
- Collects ECG samples at a nominal rate of 500 Hz.
- Reads electrode lead-off signals.
- Stores samples in a circular buffer.
- Sends ECG data to Python through Wi-Fi using TCP communication.
- Monitors sampling errors and buffer overruns.

### Final Implementation – ESP32

This is the main processing unit of the final implementation.

Main functions:
- Collects ECG signals at a target rate of 500 Hz.
- Reduces noise using digital filters.
- Detects R-peaks.
- Calculates BPM and RR intervals.
- Checks lead-off status and estimates signal quality.
- Determines basic rhythm status.
- Sends processed information to Arduino UNO through UART.
- Supports optional Wi-Fi data streaming.

### Final Implementation – Arduino UNO

Arduino UNO works as the display unit.

Main functions:
- Receives processed information from ESP32.
- Displays BPM and RR interval.
- Displays lead and rhythm status.
- Shows system and filter status.
- Updates the TFT LCD dashboard.

**Note:** Arduino UNO only displays the information. ECG processing and BPM calculation are performed by ESP32.

## 5. Technologies Used

- ESP32
- Arduino UNO
- AD8232 ECG Sensor
- Python
- Wi-Fi and TCP Communication
- UART Serial Communication
- TFT LCD
- Digital Signal Processing
- NumPy, SciPy, Matplotlib and PyWavelets

## 6. Main Features

- ECG signal acquisition.
- Real-time ECG visualization.
- ECG data recording in CSV format.
- Digital noise filtering.
- R-peak detection.
- BPM and RR interval calculation.
- Basic rhythm status estimation.
- TFT LCD dashboard.
- Wi-Fi and serial communication.

## 7. Future Improvements

- Improve ECG signal processing and heartbeat detection.
- Add a web-based dashboard for ECG visualization.
- Add more ECG analysis features.
- Improve signal quality and monitoring capabilities.


## 8. Project Gallery

### 1. Hardware Prototype

![ECGENIUS Prototype 1](./WhatsApp%20Image%202026-12-21%20at%207.58.41%20PM%20%281%29.jpeg)

![ECGENIUS Prototype 2](./WhatsApp%20Image%202026-12-21%20at%207.58.41%20PM%20%282%29.jpeg)

![ECGENIUS Prototype 3](./WhatsApp%20Image%202026-12-21%20at%207.58.41%20PM.jpeg)

### 2. TFT Display Dashboard

![ECGENIUS TFT Display](./WhatsApp%20Image%202026-12-21%20at%207.58.42%20PM.jpeg)

### 3. ECG Simulation Results

**1. Raw ECG Waveform**

Original ECG signal captured from the input.

![Raw ECG](./WhatsApp%20Image%202026-12-21%20at%207.59.41%20PM.jpeg)

**2. R-Peak Detection**

Identifying R-peaks for heart rate calculation.

![R Peak Detection](./WhatsApp%20Image%202026-12-21%20at%207.59.42%20PM%20%281%29.jpeg)

**3. Filtered ECG**

ECG signal after noise filtering using bandpass and 50 Hz notch filters.

![Filtered ECG](./WhatsApp%20Image%202026-12-21%20at%207.59.42%20PM%20%282%29.jpeg)

**4. QRS Energy Detection**

QRS complex detection using energy calculation and an adaptive threshold.

![QRS Detection](./WhatsApp%20Image%202026-12-21%20at%207.59.42%20PM.jpeg)

**5. Morphology-Preserving Processing**

Noise reduction while maintaining the important ECG waveform shape.

![Morphology Processing](./WhatsApp%20Image%202026-12-21%20at%207.59.44%20PM.jpeg)


## 9. Important Note

ECGENIUS is an engineering and educational ECG monitoring project. Its output is intended for experimentation and learning and is not a clinically validated medical diagnosis.

---

**ECGENIUS – ECG Signal Acquisition, Processing and Monitoring System**
