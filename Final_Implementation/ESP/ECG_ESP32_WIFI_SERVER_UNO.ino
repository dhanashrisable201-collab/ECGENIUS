/*
  ECG PROJECT - FINAL ESP32 CORE
  500 Hz acquisition + ECG filtering + QRS/BPM + UART + optional Wi-Fi

  AD8232 -> ESP32
    GND    -> GND
    3.3V   -> 3V3
    OUTPUT -> GPIO32
    LO+    -> GPIO34
    LO-    -> GPIO35
    SDN    -> GPIO33

  ESP32 GPIO17/UART1-TX -> Arduino Uno D0/RX (one-way UART, 115200 baud)
  Common GND; do not connect Uno TX back to ESP32 RX

  No push button. Measurement starts automatically.

  Processing:
    RAW
      -> 50 Hz notch
      -> 0.5-40 Hz ECG band-pass
      -> 5-20 Hz QRS band-pass
      -> derivative
      -> squaring
      -> 76 ms moving integration
      -> startup learning
      -> adaptive threshold
      -> local maximum + prominence
      -> refractory/RR validation
      -> multi-beat BPM confirmation

  Wi-Fi TCP server streams every acquired sample to the existing Python launcher.
  The launcher then forwards data to FastAPI /ws/producer; FastAPI broadcasts
  to browsers on /ws/ecg. Sampling remains best-effort polling at 500 Hz.

  Engineering/educational prototype; not a clinically validated
  diagnostic device.
*/

#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// ================= USER CONFIGURATION =================
#define USE_WIFI 1

#if USE_WIFI
// Set these to the same Wi-Fi network used by the computer running launch_live.py.
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
const uint16_t PYTHON_SERVER_PORT = 8080; // ESP32 hosts this TCP port; Python connects to ESP32.
const char* DEVICE_HOSTNAME = "ecg-esp32";
WiFiServer ecgServer(PYTHON_SERVER_PORT);
WiFiClient streamClient;

// The sampling loop only enqueues fixed-size records. All Wi-Fi work happens
// in a separate FreeRTOS task so socket operations cannot block ECG sampling.
struct TelemetryPacket {
  char line[128];
};
static QueueHandle_t telemetryQueue = nullptr;
static volatile uint32_t telemetryDropped = 0;
#endif

// ================= PINS =================
static const int ECG_PIN  = 32;
static const int LO_PLUS  = 34;
static const int LO_MINUS = 35;
static const int SDN_PIN  = 33;

static const int UART_RX = 16;
static const int UART_TX = 17;

// ================= SAMPLING =================
static const uint32_t SAMPLE_PERIOD_US = 2000UL;
static const uint32_t STATUS_PERIOD_MS = 1000UL;

// Keep ECG acquisition/processing at 500 Hz.
// The UNO/TFT receives only 5 packets per second so its serial buffer
// cannot interfere with the real-time ECG loop.
static const uint32_t DISPLAY_DECIMATION = 100UL;

// TCP connection attempts are NOT allowed on every ECG sample.
// A failed TCP connect can block and make the ECG appear very slow.


// ================= BIQUAD =================
struct Biquad {
  float b0, b1, b2, a1, a2;
  float x1, x2, y1, y2;

  float process(float x) {
    float y = b0*x + b1*x1 + b2*x2 - a1*y1 - a2*y2;
    x2 = x1; x1 = x;
    y2 = y1; y1 = y;
    return y;
  }

  void reset() {
    x1 = x2 = y1 = y2 = 0.0f;
  }
};

// 50 Hz notch, fs=500 Hz
Biquad notch50 = {
  0.98963618f, -1.60126497f, 0.98963618f,
 -1.60126497f, 0.97927235f,
  0,0,0,0
};

// 4th-order 0.5-40 Hz ECG band-pass, fs=500 Hz
Biquad ecgBP[4] = {
  {0.00213880f, 0.00427760f, 0.00213880f,
   -1.22787588f, 0.39352306f, 0,0,0,0},

  {1.0f, 2.0f, 1.0f,
   -1.48666367f, 0.69496756f, 0,0,0,0},

  {1.0f, -2.0f, 1.0f,
   -1.98821547f, 0.98825642f, 0,0,0,0},

  {1.0f, -2.0f, 1.0f,
   -1.99524675f, 0.99528641f, 0,0,0,0}
};

// 3rd-order 5-20 Hz QRS branch, fs=500 Hz
Biquad qrsBP[3] = {
  {0.00069934965f, 0.00139869930f, 0.00069934965f,
   -1.81282056f, 0.827271946f, 0,0,0,0},

  {1.0f, 0.0f, -1.0f,
   -1.81090272f, 0.863500732f, 0,0,0,0},

  {1.0f, -2.0f, 1.0f,
   -1.95535341f, 0.959664091f, 0,0,0,0}
};

// ================= QRS INTEGRATION =================
static const int INTEGRATION_SAMPLES = 38;
float integrationBuffer[INTEGRATION_SAMPLES];
int integrationIndex = 0;
float integrationSum = 0.0f;

float qrsPrevious = 0.0f;
float peakPrevious = 0.0f;
float peakPrevious2 = 0.0f;

// Short ECG history used to refine the integrated-QRS detection time to the
// strongest nearby deflection on the filtered ECG waveform.
static const int ECG_HISTORY_SIZE = 128;
float ecgHistory[ECG_HISTORY_SIZE];
uint32_t ecgTimeHistory[ECG_HISTORY_SIZE];
int ecgHistoryWrite = 0;
int ecgHistoryCount = 0;

// ================= DETECTOR =================
static const uint32_t LEARNING_SAMPLES = 1000UL; // 2 s
static const uint32_t MIN_RR_US = 300000UL;      // 200 BPM
static const uint32_t MAX_RR_US = 2000000UL;     // 30 BPM
static const uint32_t REFRACTORY_US = 280000UL;
static const uint32_t STALE_BEAT_TIMEOUT_US = 2500000UL; // clear stale BPM after 2.5 s

static const float PROMINENCE_FACTOR = 0.30f;

uint32_t learningSamples = 0;
float learningSum = 0.0f;
float learningSqSum = 0.0f;
bool detectorReady = false;

float signalLevel = 0.0f;
float noiseLevel = 0.0f;
float threshold = 0.0f;

bool havePeak = false;
uint32_t lastPeakUs = 0;

// ================= RR =================
static const int RR_HISTORY_SIZE = 9;
float rrHistory[RR_HISTORY_SIZE];
int rrCount = 0;

// Allows a real rate change to replace old RR history after two consistent
// outlier intervals, instead of rejecting the new rate indefinitely.
float pendingOutlierRR = 0.0f;
uint8_t pendingOutlierCount = 0;

// ================= OUTPUT =================
float latestRaw = 0.0f;
float latestFiltered = 0.0f;
float latestQRS = 0.0f;
float latestBPM = 0.0f;
float latestRR = 0.0f;
float latestQuality = 0.0f;

// ================= QUALITY =================
float qualityAbsSum = 0.0f;
float qualityDiffSum = 0.0f;
uint32_t qualitySamples = 0;
float previousFiltered = 0.0f;

// ================= STATE =================
enum RhythmState {
  RHYTHM_LEARNING,
  RHYTHM_STABLE,
  RHYTHM_VARIABLE
};

RhythmState rhythmState = RHYTHM_LEARNING;

uint32_t sampleCounter = 0;
uint32_t nextSampleUs = 0;
uint32_t lastStatusMs = 0;
uint32_t timingOverruns = 0;

// IMPORTANT: persistent lead-off state.
// This fixes the earlier implementation defect.
bool wasLeadOff = false;

// ================= HELPERS =================
bool leadOff() {
  return digitalRead(LO_PLUS) == HIGH ||
         digitalRead(LO_MINUS) == HIGH;
}

void resetFilters() {
  notch50.reset();

  for (int i = 0; i < 4; i++) {
    ecgBP[i].reset();
  }

  for (int i = 0; i < 3; i++) {
    qrsBP[i].reset();
  }

  for (int i = 0; i < INTEGRATION_SAMPLES; i++) {
    integrationBuffer[i] = 0.0f;
  }

  integrationIndex = 0;
  integrationSum = 0.0f;

  qrsPrevious = 0.0f;
  peakPrevious = 0.0f;
  peakPrevious2 = 0.0f;
  previousFiltered = 0.0f;
  ecgHistoryWrite = 0;
  ecgHistoryCount = 0;
  for (int i = 0; i < ECG_HISTORY_SIZE; i++) {
    ecgHistory[i] = 0.0f;
    ecgTimeHistory[i] = 0;
  }
}

void resetDetector() {
  learningSamples = 0;
  learningSum = 0.0f;
  learningSqSum = 0.0f;
  detectorReady = false;

  signalLevel = 0.0f;
  noiseLevel = 0.0f;
  threshold = 0.0f;

  havePeak = false;
  lastPeakUs = 0;

  rrCount = 0;
  pendingOutlierRR = 0.0f;
  pendingOutlierCount = 0;

  latestBPM = 0.0f;
  latestRR = 0.0f;

  rhythmState = RHYTHM_LEARNING;
}

void resetProcessing() {
  resetFilters();
  resetDetector();

  latestRaw = 0.0f;
  latestFiltered = 0.0f;
  latestQRS = 0.0f;
  latestQuality = 0.0f;

  qualityAbsSum = 0.0f;
  qualityDiffSum = 0.0f;
  qualitySamples = 0;
}

float processMainECG(float raw) {
  float x = notch50.process(raw);

  for (int i = 0; i < 4; i++) {
    x = ecgBP[i].process(x);
  }

  return x;
}

float processQRS(float filtered) {
  float x = filtered;

  for (int i = 0; i < 3; i++) {
    x = qrsBP[i].process(x);
  }

  float derivative = x - qrsPrevious;
  qrsPrevious = x;

  float squared = derivative * derivative;

  integrationSum -= integrationBuffer[integrationIndex];
  integrationBuffer[integrationIndex] = squared;
  integrationSum += squared;

  integrationIndex++;
  if (integrationIndex >= INTEGRATION_SAMPLES) {
    integrationIndex = 0;
  }

  return integrationSum / (float)INTEGRATION_SAMPLES;
}

void updateLearning(float qrs) {
  if (detectorReady) return;

  learningSamples++;
  learningSum += qrs;
  learningSqSum += qrs * qrs;

  if (learningSamples >= LEARNING_SAMPLES) {
    float mean = learningSum / (float)learningSamples;

    float variance =
      (learningSqSum / (float)learningSamples) -
      (mean * mean);

    if (variance < 0.0f) variance = 0.0f;

    float stddev = sqrtf(variance);

    noiseLevel = mean + 0.5f * stddev;
    signalLevel = mean + 2.0f * stddev;

    if (signalLevel <= noiseLevel) {
      signalLevel = noiseLevel + 1e-6f;
    }

    threshold =
      noiseLevel +
      0.25f * (signalLevel - noiseLevel);

    detectorReady = true;
    rhythmState = RHYTHM_LEARNING;
  }
}

void updateAdaptiveThreshold(float qrs) {
  if (!detectorReady) return;

  if (qrs > threshold) {
    signalLevel =
      0.995f * signalLevel +
      0.005f * qrs;
  } else {
    noiseLevel =
      0.995f * noiseLevel +
      0.005f * qrs;
  }

  if (signalLevel < noiseLevel) {
    signalLevel = noiseLevel + 1e-9f;
  }

  threshold =
    noiseLevel +
    0.25f * (signalLevel - noiseLevel);

  if (threshold < 1e-12f) {
    threshold = 1e-12f;
  }
}

float medianRR() {
  if (rrCount <= 0) return 0.0f;

  float temp[RR_HISTORY_SIZE];

  for (int i = 0; i < rrCount; i++) {
    temp[i] = rrHistory[i];
  }

  for (int i = 0; i < rrCount - 1; i++) {
    for (int j = i + 1; j < rrCount; j++) {
      if (temp[j] < temp[i]) {
        float t = temp[i];
        temp[i] = temp[j];
        temp[j] = t;
      }
    }
  }

  if (rrCount & 1) {
    return temp[rrCount / 2];
  }

  return 0.5f *
         (temp[rrCount / 2 - 1] +
          temp[rrCount / 2]);
}

bool rrPlausible(float rrMs) {
  return rrMs >= 300.0f &&
         rrMs <= 2000.0f;
}

bool acceptRR(float rrMs) {
  if (!rrPlausible(rrMs)) return false;

  if (rrCount >= 3) {
    const float med = medianRR();
    const float deviation = fabsf(rrMs - med) / (med + 1e-6f);

    if (deviation > 0.35f) {
      // Require two consecutive intervals that agree with each other before
      // treating a large change as a new rate. This rejects isolated errors
      // while allowing genuine rate changes to recover.
      if (pendingOutlierCount == 0) {
        pendingOutlierRR = rrMs;
        pendingOutlierCount = 1;
      } else {
        const float pendingDeviation =
          fabsf(rrMs - pendingOutlierRR) / (pendingOutlierRR + 1e-6f);
        if (pendingDeviation <= 0.20f) {
          pendingOutlierRR = 0.5f * (pendingOutlierRR + rrMs);
          if (pendingOutlierCount < 2) pendingOutlierCount++;
        } else {
          pendingOutlierRR = rrMs;
          pendingOutlierCount = 1;
        }
      }

      if (pendingOutlierCount < 2) return false;

      // A repeated, internally consistent new interval is more likely to be
      // a real rate change than a single false/missed peak.
      rrCount = 0;
      latestBPM = 0.0f;
      latestRR = 0.0f;
      rhythmState = RHYTHM_LEARNING;
      pendingOutlierCount = 0;
      pendingOutlierRR = 0.0f;
    }
  }

  pendingOutlierCount = 0;
  pendingOutlierRR = 0.0f;

  if (rrCount < RR_HISTORY_SIZE) {
    rrHistory[rrCount++] = rrMs;
  } else {
    for (int i = 1; i < RR_HISTORY_SIZE; i++) rrHistory[i - 1] = rrHistory[i];
    rrHistory[RR_HISTORY_SIZE - 1] = rrMs;
  }

  if (rrCount < 3) {
    latestRR = rrMs;
    latestBPM = 0.0f;
    rhythmState = RHYTHM_LEARNING;
    return true;
  }

  const float med = medianRR();
  latestRR = med;
  latestBPM = 60000.0f / med;

  float mean = 0.0f;
  for (int i = 0; i < rrCount; i++) mean += rrHistory[i];
  mean /= (float)rrCount;

  float variance = 0.0f;
  for (int i = 0; i < rrCount; i++) {
    const float d = rrHistory[i] - mean;
    variance += d * d;
  }
  variance /= (float)rrCount;
  const float cv = sqrtf(variance) / (mean + 1e-6f);
  rhythmState = (cv < 0.12f) ? RHYTHM_STABLE : RHYTHM_VARIABLE;
  return true;
}

void clearRRState() {
  rrCount = 0;
  pendingOutlierRR = 0.0f;
  pendingOutlierCount = 0;
  latestBPM = 0.0f;
  latestRR = 0.0f;
  rhythmState = RHYTHM_LEARNING;
}

void confirmPeak(uint32_t peakUs) {
  if (!havePeak) {
    havePeak = true;
    lastPeakUs = peakUs;
    return;
  }

  // Unsigned subtraction is safe across micros() rollover.
  uint32_t rrUs = peakUs - lastPeakUs;
  if (rrUs < REFRACTORY_US) return;
  if (rrUs < MIN_RR_US) return; // likely a false/noise peak; keep old reference

  // A long gap means one or more beats were missed. Resynchronise at this
  // candidate so the detector can recover rather than staying stuck forever.
  if (rrUs > MAX_RR_US) {
    lastPeakUs = peakUs;
    clearRRState();
    return;
  }

  float rrMs = rrUs / 1000.0f;
  const bool rrAccepted = acceptRR(rrMs);
  lastPeakUs = peakUs;  // keep detector timing moving even if RR history rejects an interval
  Serial.printf("BEAT t_us=%lu RR_raw=%.1f RR_used=%.1f BPM=%.1f RR_ACCEPT=%u\n",
                (unsigned long)peakUs, rrMs, latestRR, latestBPM,
                rrAccepted ? 1U : 0U);
}

void checkStaleBPM(uint32_t nowUs) {
  if (havePeak && (uint32_t)(nowUs - lastPeakUs) > STALE_BEAT_TIMEOUT_US) {
    havePeak = false;
    lastPeakUs = 0;
    clearRRState();
  }
}

void storeECGHistory(float filtered, uint32_t sampleUs) {
  ecgHistory[ecgHistoryWrite] = filtered;
  ecgTimeHistory[ecgHistoryWrite] = sampleUs;
  ecgHistoryWrite = (ecgHistoryWrite + 1) % ECG_HISTORY_SIZE;
  if (ecgHistoryCount < ECG_HISTORY_SIZE) ecgHistoryCount++;
}

// The moving integrator's maximum is an energy-envelope timestamp, not the
// R-wave timestamp. Search the nearby filtered ECG samples and use the largest
// absolute deflection as a more useful beat timestamp.
uint32_t refineRWaveTime(uint32_t envelopeUs) {
  bool found = false;
  float bestMagnitude = -1.0f;
  uint32_t bestTime = envelopeUs;
  for (int n = 0; n < ecgHistoryCount; n++) {
    int idx = ecgHistoryWrite - 1 - n;
    while (idx < 0) idx += ECG_HISTORY_SIZE;
    const uint32_t t = ecgTimeHistory[idx];
    const int32_t relativeUs = (int32_t)(t - envelopeUs);
    // QRS energy is delayed by the trailing integration window. Search
    // primarily before the envelope maximum, with a small allowance after it.
    if (relativeUs < -100000 || relativeUs > 10000) continue;
    const float magnitude = fabsf(ecgHistory[idx]);
    if (!found || magnitude > bestMagnitude) {
      found = true;
      bestMagnitude = magnitude;
      bestTime = t;
    }
  }
  return bestTime;
}

void detectRPeak(float integrated, uint32_t nowUs) {
  // IMPORTANT: keep peak history separate from the derivative history.
  // qrsPrevious belongs to processQRS(); peakPrevious/peakPrevious2
  // are the 3-point history used by the R-peak detector.
  bool localMaximum =
    (peakPrevious > peakPrevious2) &&
    (peakPrevious >= integrated);

  float candidateValue = peakPrevious;

  // Advance peak history every sample.
  peakPrevious2 = peakPrevious;
  peakPrevious = integrated;

  if (!detectorReady) return;
  if (!localMaximum) return;
  if (candidateValue <= threshold) return;

  float requiredLevel =
    noiseLevel +
    PROMINENCE_FACTOR *
    (signalLevel - noiseLevel);

  if (candidateValue < requiredLevel) return;

  // The candidate is one sample behind the current sample.
  uint32_t envelopeUs = nowUs - SAMPLE_PERIOD_US;
  uint32_t candidateUs = refineRWaveTime(envelopeUs);

  if (havePeak) {
    uint32_t rrUs = candidateUs - lastPeakUs;
    if (rrUs < REFRACTORY_US) return;
  }

  confirmPeak(candidateUs);
}

void updateQuality(float filtered) {
  float absSignal = fabsf(filtered);

  float diff =
    filtered - previousFiltered;

  previousFiltered = filtered;

  qualityAbsSum += absSignal;
  qualityDiffSum += fabsf(diff);
  qualitySamples++;

  if (qualitySamples >= 250) {
    float signalMean =
      qualityAbsSum /
      (float)qualitySamples;

    float noiseMean =
      qualityDiffSum /
      (float)qualitySamples;

    float ratio =
      signalMean /
      (noiseMean + 1e-6f);

    float score =
      100.0f *
      ratio /
      (ratio + 1.0f);

    latestQuality =
      constrain(score, 0.0f, 100.0f);

    qualityAbsSum = 0.0f;
    qualityDiffSum = 0.0f;
    qualitySamples = 0;
  }
}

const char* rhythmText() {
  if (rhythmState == RHYTHM_STABLE) return "STABLE";
  if (rhythmState == RHYTHM_VARIABLE) return "VARIABLE";
  return "LEARNING";
}

// ================= UNO UART (UART1) =================

void sendStatusToUno(const char* state) {
  Serial1.print("STATE=");
  Serial1.println(state);

  if (latestBPM > 0.0f) {
    Serial1.print("BPM=");
    Serial1.println(latestBPM, 1);
  } else {
    Serial1.println("BPM=--");
  }

  if (latestRR > 0.0f) {
    Serial1.print("RR=");
    Serial1.println(latestRR, 1);
  } else {
    Serial1.println("RR=--");
  }

  Serial1.print("QUALITY=");
  Serial1.println(latestQuality, 0);

  Serial1.print("RHYTHM=");
  Serial1.println(rhythmText());
}

void sendSampleToUno() {
  Serial1.print("ECG,");
  Serial1.print(sampleCounter);
  Serial1.print(",");
  Serial1.print(latestFiltered, 2);
  Serial1.print(",");
  Serial1.print(latestBPM, 1);
  Serial1.print(",");
  Serial1.print(latestQuality, 0);
  Serial1.print(",");
  Serial1.println(leadOff() ? 1 : 0);
}

// ================= ESP32 TCP SERVER FOR EXISTING PYTHON LAUNCHER =================
#if USE_WIFI

// Extend the ESP32 32-bit micros() counter to 64 bits for long-running sessions.
// Called once per acquired sample, so wrap detection cannot be missed at 500 Hz.
uint64_t extendedMicros() {
  static uint32_t previous = 0;
  static uint64_t highWord = 0;
  const uint32_t current = micros();
  if (current < previous) highWord += (1ULL << 32);
  previous = current;
  return highWord | current;
}

void wifiNetworkTask(void* parameter) {
  (void)parameter;
  uint32_t lastWiFiAttempt = 0;
  uint32_t lastStatusLog = 0;
  bool serverStarted = false;

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  for (;;) {
    const uint32_t nowMs = millis();

    if (WiFi.status() != WL_CONNECTED) {
      serverStarted = false;
      if (streamClient) streamClient.stop();
      // Discard stale samples. Never replay an old waveform as live data.
      TelemetryPacket stalePacket;
      while (telemetryQueue != nullptr &&
             xQueueReceive(telemetryQueue, &stalePacket, 0) == pdTRUE) {
        telemetryDropped++;
      }
      if ((uint32_t)(nowMs - lastWiFiAttempt) >= 5000UL) {
        lastWiFiAttempt = nowMs;
        WiFi.disconnect(false, false);
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        Serial.println("WIFI_RECONNECTING");
      }
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    if (!serverStarted) {
      ecgServer.begin();
      ecgServer.setNoDelay(true);
      serverStarted = true;
      if (MDNS.begin(DEVICE_HOSTNAME)) {
        MDNS.addService("ecg", "tcp", PYTHON_SERVER_PORT);
        Serial.printf("MDNS_READY %s.local\n", DEVICE_HOSTNAME);
      }
      Serial.printf("WIFI_CONNECTED IP=%s TCP_SERVER_PORT=%u\n",
                    WiFi.localIP().toString().c_str(),
                    (unsigned)PYTHON_SERVER_PORT);
    }

    // Accept/reaccept the Python acquisition client.
    WiFiClient incoming = ecgServer.available();
    if (incoming) {
      if (streamClient) streamClient.stop();
      streamClient = incoming;
      streamClient.setNoDelay(true);
      Serial.println("PYTHON_TCP_CLIENT_CONNECTED");
    }

    if (streamClient && !streamClient.connected()) {
      streamClient.stop();
      Serial.println("PYTHON_TCP_CLIENT_DISCONNECTED");
    }

    TelemetryPacket packet;
    if (telemetryQueue != nullptr &&
        xQueueReceive(telemetryQueue, &packet, pdMS_TO_TICKS(2)) == pdTRUE) {
      if (streamClient && streamClient.connected()) {
        const size_t length = strnlen(packet.line, sizeof(packet.line));
        const size_t written = length ? streamClient.write(
          (const uint8_t*)packet.line, length) : 0;
        if (written != length) telemetryDropped++;
      } else {
        telemetryDropped++;
      }
    } else {
      vTaskDelay(pdMS_TO_TICKS(1));
    }

    if ((uint32_t)(nowMs - lastStatusLog) >= 10000UL) {
      lastStatusLog = nowMs;
      Serial.printf("NET wifi=ON tcp=%s queued_drop=%lu ip=%s\n",
        (streamClient && streamClient.connected()) ? "ON" : "WAIT",
        (unsigned long)telemetryDropped,
        WiFi.localIP().toString().c_str());
    }
  }
}

// CSV protocol consumed by launch_live.py:
// sample_index,timestamp_us,raw_adc,filtered_adc,bpm,rr_ms,lead_off

void queuePythonPacket(float raw, float filtered, uint64_t timestampUs) {
  if (telemetryQueue == nullptr) return;
  TelemetryPacket packet;
  const float bpmOut = latestBPM > 0.0f ? latestBPM : -1.0f;
  const float rrOut = latestRR > 0.0f ? latestRR : -1.0f;
  const int n = snprintf(
    packet.line, sizeof(packet.line),
    "%lu,%llu,%.0f,%.4f,%.1f,%.1f,%d\n",
    (unsigned long)sampleCounter,
    (unsigned long long)timestampUs,
    raw, filtered, bpmOut, rrOut, leadOff() ? 1 : 0);
  if (n <= 0 || n >= (int)sizeof(packet.line) ||
      xQueueSend(telemetryQueue, &packet, 0) != pdTRUE) {
    telemetryDropped++;
  }
}
#endif

// ================= SETUP =================

void setup() {
  Serial.begin(115200);

  Serial1.begin(
    115200,
    SERIAL_8N1,
    UART_RX,
    UART_TX
  );

  pinMode(LO_PLUS, INPUT);
  pinMode(LO_MINUS, INPUT);

  pinMode(SDN_PIN, OUTPUT);
  digitalWrite(SDN_PIN, HIGH);

  analogReadResolution(12);

  analogSetPinAttenuation(
    ECG_PIN,
    ADC_11db
  );

  resetProcessing();

#if USE_WIFI
  telemetryQueue = xQueueCreate(128, sizeof(TelemetryPacket));
  if (telemetryQueue == nullptr) {
    Serial.println("ERROR: telemetry queue allocation failed; Wi-Fi disabled");
  } else {
    const BaseType_t taskCreated = xTaskCreatePinnedToCore(
      wifiNetworkTask, "ecg_wifi", 6144, nullptr, 1, nullptr, 0);
    if (taskCreated != pdPASS) {
      Serial.println("ERROR: Wi-Fi task creation failed; Wi-Fi streaming unavailable");
      vQueueDelete(telemetryQueue);
      telemetryQueue = nullptr;
    }
  }
#endif

  nextSampleUs =
    micros() +
    SAMPLE_PERIOD_US;

  lastStatusMs = millis();

  Serial.println();
  Serial.println("================================");
  Serial.println("ECG ESP32 CORE - R-WAVE REFINEMENT BUILD");
  Serial.println("================================");
  Serial.println("Sampling: 500 Hz");
  Serial.println("Uno/TFT updates: 5 Hz");
  Serial.println("Wi-Fi TCP stream: 500 Hz sample records via Python launcher");
  Serial.println("Notch: 50 Hz");
  Serial.println("ECG band: 0.5-40 Hz");
  Serial.println("QRS band: 5-20 Hz");
  Serial.println("Automatic start");
  Serial.println("No push button");
  Serial.println("AD8232 OUT -> GPIO32");
  Serial.println("LO+ -> GPIO34");
  Serial.println("LO- -> GPIO35");
  Serial.println("SDN -> GPIO33");

#if USE_WIFI
  Serial.println("WiFi: ENABLED (configure local credentials at top of sketch)");
  Serial.print("SSID: ");
  Serial.println(WIFI_SSID);
  Serial.print("ESP32 TCP server port: ");
  Serial.println(PYTHON_SERVER_PORT);
#else
  Serial.println("WiFi: OFF");
#endif

  Serial1.println("STATE=STARTING");
}

// ================= LOOP =================

void loop() {

  uint32_t nowUs = micros();

  if ((int32_t)(nowUs - nextSampleUs) < 0) {
    return;
  }

  // Avoid processing multiple samples back-to-back after a Wi-Fi/serial stall.
  // Such catch-up bursts do not represent real 500-Hz samples and corrupt RR timing.
  int32_t latenessUs = (int32_t)(nowUs - nextSampleUs);
  if (latenessUs > (int32_t)SAMPLE_PERIOD_US) {
    timingOverruns++;
    nextSampleUs = nowUs + SAMPLE_PERIOD_US;
  } else {
    nextSampleUs += SAMPLE_PERIOD_US;
  }

  sampleCounter++;

  bool currentLeadOff = leadOff();

  // ---------- LEAD OFF ----------
  if (currentLeadOff) {

    latestBPM = 0.0f;
    latestRR = 0.0f;
    latestQuality = 0.0f;

    if (!wasLeadOff) {
      resetProcessing();
      wasLeadOff = true;
    }

    latestRaw = (float)analogRead(ECG_PIN);
#if USE_WIFI
    const uint64_t leadOffTimestampUs = extendedMicros();
    queuePythonPacket(latestRaw, 0.0f, leadOffTimestampUs);
#endif

    if (millis() - lastStatusMs >= STATUS_PERIOD_MS) {
      lastStatusMs = millis();

      Serial.println("LEAD_OFF");

      sendStatusToUno("LEAD_OFF");
    }

    return;
  }

  // ---------- RECONNECTED ----------
  if (wasLeadOff) {
    resetProcessing();
    wasLeadOff = false;

    Serial1.println("STATE=RELEARNING");
  }

  // ---------- RAW ----------
  float raw =
    (float)analogRead(ECG_PIN);
  // Timestamp as close as possible to the actual ADC read. The acquisition
  // loop is still best-effort polling, so this does not guarantee 500 Hz.
  const uint32_t sampleUs = micros();
#if USE_WIFI
  const uint64_t streamTimestampUs = extendedMicros();
#endif

  latestRaw = raw;

  // ---------- MAIN ECG ----------
  float filtered =
    processMainECG(raw);

  latestFiltered = filtered;

  // ---------- QRS ----------
  float qrs =
    processQRS(filtered);

  latestQRS = qrs;

  // ---------- LEARNING ----------
  updateLearning(qrs);

  // Detect with the threshold learned from previous samples first. Updating
  // the threshold before detection lets the current candidate influence the
  // threshold used to judge itself.
  storeECGHistory(filtered, sampleUs);
  detectRPeak(qrs, sampleUs);
  checkStaleBPM(sampleUs);

  // Update adaptive signal/noise estimates only after this sample's decision.
  updateAdaptiveThreshold(qrs);

  // ---------- QUALITY ----------
  updateQuality(filtered);

  // ---------- UNO / TFT ----------
  // ECG acquisition and processing remain at 500 Hz.
  // Only the display link is decimated to 5 Hz.
  if ((sampleCounter % DISPLAY_DECIMATION) == 0UL) {
    sendSampleToUno();
  }

#if USE_WIFI
  // Enqueue every real ADC sample (500 Hz target). No socket operation occurs
  // in this acquisition loop; queue overflow increments telemetryDropped.
  queuePythonPacket(raw, filtered, streamTimestampUs);
#endif

  // ---------- STATUS ----------
  if (millis() - lastStatusMs >= STATUS_PERIOD_MS) {

    lastStatusMs = millis();

    Serial.print("BPM=");
    Serial.print(latestBPM, 1);

    Serial.print(" RR=");
    Serial.print(latestRR, 1);

    Serial.print(" QUALITY=");
    Serial.print(latestQuality, 0);

    Serial.print(" LEARNING=");
    Serial.print(detectorReady ? 0 : 1);

    Serial.print(" SAMPLES=");
    Serial.print(sampleCounter);
    Serial.print(" OVERRUNS=");
    Serial.print(timingOverruns);
    Serial.print(" THR=");
    Serial.print(threshold, 6);
    Serial.print(" SIG=");
    Serial.print(signalLevel, 6);
    Serial.print(" NOISE=");
    Serial.print(noiseLevel, 6);
    Serial.print(" WIFI_DROP=");
#if USE_WIFI
    Serial.println((unsigned long)telemetryDropped);
#else
    Serial.println(0);
#endif

    sendStatusToUno("MEASURING");
  }
}