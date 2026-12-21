#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>

// ============================================================
// ECG ESP32 — 500 Hz HARDWARE ADC CONTINUOUS MODE
// ============================================================
// AD8232 -> GPIO32 (ADC1) -> ESP32 ADC Continuous/DMA
//        -> TCP/Wi-Fi -> Python
//
// IMPORTANT:
// This version replaces timer ISR + analogRead() sampling.
// The ESP32 ADC peripheral performs the sampling in hardware.
// This is the acquisition architecture to use for the 500 Hz
// validation because the previous recording showed that the
// timer/analogRead ISR did NOT maintain a real 500 Hz timestamp.
//
// Arduino-ESP32 Core 3.x.
// GPIO32 is an ADC1 input on the classic ESP32.
// ============================================================

const char* ssid = "YOUR_WIFI_NAME";
const char* password = "YOUR_WIFI_PASSWORD";

WiFiServer server(8080);

#define ECG_PIN   32
#define LO_PLUS   34
#define LO_MINUS  35
#define SDN_PIN   33

const uint32_t SAMPLE_RATE = 500;
const uint32_t SAMPLE_PERIOD_US = 2000;

// ADC continuous configuration.
// One ADC1 channel, one conversion per cycle.
const uint8_t ADC_PINS[] = { ECG_PIN };
const size_t ADC_PIN_COUNT = 1;
const uint32_t CONVERSIONS_PER_PIN = 1;

// Internal sample queue between ADC reader and TCP sender.
struct Sample {
  uint32_t number;
  uint32_t timestamp_us;
  uint16_t ecg;
  uint8_t lead;
};

const uint16_t BUFFER_SIZE = 1024;
Sample sampleBuffer[BUFFER_SIZE];

volatile uint16_t writeIndex = 0;
volatile uint16_t readIndex = 0;

uint32_t nextSampleNumber = 0;
uint32_t acquisitionOverruns = 0;

uint32_t adcReadErrors = 0;
uint32_t adcSamplesRead = 0;

adc_continuous_result_t* adcResult = nullptr;

// Nominal acquisition-grid timestamp.
// Hardware ADC is configured for 500 Hz, so each sample is
// assigned a 2 ms position on the acquisition time grid.
uint32_t acquisitionStartUs = 0;

// ------------------------------------------------------------
// Queue one acquired ADC sample
// ------------------------------------------------------------

bool queueSample(uint16_t ecgValue) {

  uint16_t nextWrite =
      (uint16_t)((writeIndex + 1) % BUFFER_SIZE);

  if (nextWrite == readIndex) {
    acquisitionOverruns++;
    return false;
  }

  Sample s;

  s.number = nextSampleNumber;

  s.timestamp_us =
      acquisitionStartUs +
      (uint32_t)((uint64_t)nextSampleNumber *
                 SAMPLE_PERIOD_US);

  s.ecg = ecgValue;

  uint8_t lead = 0;

  if (digitalRead(LO_PLUS) == HIGH ||
      digitalRead(LO_MINUS) == HIGH) {
    lead = 1;
  }

  s.lead = lead;

  sampleBuffer[writeIndex] = s;

  writeIndex = nextWrite;

  nextSampleNumber++;

  return true;
}

// ------------------------------------------------------------
// Drain ADC continuous data
// ------------------------------------------------------------

void processADC() {

  // Poll the ADC continuous DMA buffer without blocking.
  // This avoids depending on a software ISR flag and lets the
  // hardware ADC continue sampling independently.
  while (analogContinuousRead(&adcResult, 0)) {

    if (adcResult == nullptr) {
      adcReadErrors++;
      continue;
    }

    // One ADC1 pin + one conversion per cycle.
    uint16_t value =
        (uint16_t)constrain(
            adcResult[0].avg_read_raw,
            0,
            4095
        );

    adcSamplesRead++;

    queueSample(value);
  }
}

// ------------------------------------------------------------
// Wi-Fi
// ------------------------------------------------------------

bool connectWiFi() {

  if (WiFi.status() == WL_CONNECTED) {
    return true;
  }

  Serial.println();
  Serial.println("Connecting to Wi-Fi...");

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setHostname("ecg-esp32");

  WiFi.begin(ssid, password);

  uint32_t start = millis();

  while (WiFi.status() != WL_CONNECTED &&
         millis() - start < 20000) {

    delay(250);
    Serial.print(".");
  }

  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Wi-Fi connection failed.");
    return false;
  }

  Serial.println("Wi-Fi connected!");

  Serial.print("ESP32 IP address: ");
  Serial.println(WiFi.localIP());

  Serial.print("Wi-Fi RSSI: ");
  Serial.print(WiFi.RSSI());
  Serial.println(" dBm");

  return true;
}

// ------------------------------------------------------------
// Setup
// ------------------------------------------------------------

void setup() {

  Serial.begin(115200);
  delay(1000);

  Serial.println();
  Serial.println("================================================");
  Serial.println("      ECG ESP32 — HARDWARE ADC — 500 Hz");
  Serial.println("================================================");

  pinMode(ECG_PIN, INPUT);
  pinMode(LO_PLUS, INPUT);
  pinMode(LO_MINUS, INPUT);
  pinMode(SDN_PIN, OUTPUT);

  // AD8232: HIGH = normal operation.
  digitalWrite(SDN_PIN, HIGH);

  if (!connectWiFi()) {

    Serial.println();
    Serial.println("Wi-Fi unavailable.");
    Serial.println("Restarting in 5 seconds...");

    delay(5000);
    ESP.restart();
  }

  if (MDNS.begin("ecg-esp32")) {

    MDNS.addService(
        "ecg",
        "tcp",
        8080
    );

    Serial.println(
        "mDNS hostname: ecg-esp32.local"
    );

  } else {

    Serial.println(
        "mDNS startup failed; IP remains available."
    );
  }

  // ----------------------------------------------------------
  // Hardware ADC continuous mode
  // ----------------------------------------------------------

  analogContinuousSetWidth(12);
  analogContinuousSetAtten(ADC_11db);

  bool adcConfigured = analogContinuous(
      ADC_PINS,
      ADC_PIN_COUNT,
      CONVERSIONS_PER_PIN,
      SAMPLE_RATE,
      nullptr
  );

  if (!adcConfigured) {

    Serial.println();
    Serial.println(
        "ERROR: ADC continuous configuration failed."
    );

    while (true) {
      delay(1000);
    }
  }

  // ADC continuous mode is configured here, but NOT started yet.
  // It starts only when Python connects so the DMA/result buffer cannot
  // overrun while the ESP32 is waiting for the PC.

  server.begin();

  Serial.println();
  Serial.println(
      "ADC continuous mode: CONFIGURED (waiting to start)"
  );

  Serial.print(
      "Configured sampling rate: "
  );

  Serial.print(SAMPLE_RATE);
  Serial.println(" Hz");

  Serial.println(
      "Sampling period: 2.000 ms"
  );

  Serial.println(
      "TCP server started on port 8080."
  );

  Serial.println(
      "Waiting for Python..."
  );
}

// ------------------------------------------------------------
// Main loop
// ------------------------------------------------------------

void loop() {

  // ADC hardware keeps acquiring independently.
  processADC();

  // Keep Wi-Fi alive.
  if (WiFi.status() != WL_CONNECTED) {

    Serial.println();
    Serial.println(
        "Wi-Fi connection lost."
    );

    WiFi.disconnect();

    delay(100);

    connectWiFi();

    delay(10);

    return;
  }

  WiFiClient client = server.available();

  if (!client) {

    delay(0);
    return;
  }

  client.setNoDelay(true);
  client.setTimeout(1000);

  // Start a completely fresh acquisition for this Python session.
  // No ADC samples are collected while waiting for Python.
  writeIndex = 0;
  readIndex = 0;
  nextSampleNumber = 0;
  acquisitionOverruns = 0;
  adcReadErrors = 0;
  adcSamplesRead = 0;

  if (!analogContinuousStart()) {
    Serial.println();
    Serial.println("ERROR: ADC continuous start failed.");
    client.stop();
    delay(1000);
    return;
  }

  acquisitionStartUs = micros();

  Serial.println();
  Serial.println("================================================");
  Serial.println("Python connected!");
  Serial.println("ADC continuous mode: STARTED");
  Serial.println("Streaming hardware-sampled 500 Hz ECG...");
  Serial.println("================================================");

  uint32_t sentSamples = 0;
  uint32_t lastReport = millis();
  uint32_t acquisitionStartMs = millis();

  while (client.connected()) {

    // Keep ADC data moving even while TCP is active.
    processADC();

    bool haveSample = false;
    Sample s;

    if (readIndex != writeIndex) {

      s = sampleBuffer[readIndex];

      readIndex =
          (uint16_t)(
              (readIndex + 1) %
              BUFFER_SIZE
          );

      haveSample = true;
    }

    if (haveSample) {

      client.print(s.number);
      client.print(",");
      client.print(s.timestamp_us);
      client.print(",");
      client.print(s.ecg);
      client.print(",");
      client.println(s.lead);

      sentSamples++;

    } else {

      delay(0);
    }

    if (millis() - lastReport >= 5000) {

      Serial.print(
          "Samples sent: "
      );
      Serial.print(sentSamples);

      Serial.print(
          " | Acquisition overruns: "
      );
      Serial.print(acquisitionOverruns);

      Serial.print(
          " | ADC samples read: "
      );
      Serial.print(adcSamplesRead);

      Serial.print(
          " | ADC read errors: "
      );
      Serial.println(adcReadErrors);

      uint32_t reportElapsedMs = millis() - acquisitionStartMs;
      if (reportElapsedMs > 0) {
        Serial.print("Measured acquisition rate: ");
        Serial.print(
            (double)adcSamplesRead * 1000.0 /
            (double)reportElapsedMs,
            2
        );
        Serial.println(" samples/sec");
      }

      lastReport = millis();
    }
  }

  analogContinuousStop();

  client.stop();

  Serial.println();
  Serial.println(
      "Python disconnected."
  );

  Serial.print(
      "Samples sent this connection: "
  );

  Serial.println(sentSamples);

  Serial.print(
      "Acquisition overruns: "
  );

  Serial.println(acquisitionOverruns);

  Serial.print(
      "ADC samples read: "
  );

  Serial.println(adcSamplesRead);

  Serial.print(
      "ADC read errors: "
  );

  Serial.println(adcReadErrors);

  uint32_t finalElapsedMs = millis() - acquisitionStartMs;
  if (finalElapsedMs > 0) {
    Serial.print("Measured acquisition rate: ");
    Serial.print(
        (double)adcSamplesRead * 1000.0 /
        (double)finalElapsedMs,
        2
    );
    Serial.println(" samples/sec");
  }

  Serial.print(
      "Acquisition sample counter now: "
  );

  Serial.println(
      nextSampleNumber
  );

  Serial.println(
      "Waiting for next Python connection..."
  );
}
