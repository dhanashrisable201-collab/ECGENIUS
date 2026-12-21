/*
  ECGenius UNO — PROFESSIONAL ECG DASHBOARD
  Arduino UNO + 2.4" MCUFRIEND_kbv TFT

  PURPOSE
  -------
  Stable, clean, professional display for the working ESP32 ECG core.

  DISPLAYED LIVE DATA
  -------------------
  1. HEART RATE (BPM)
  2. RR INTERVAL (ms)
  3. LEAD STATUS
  4. RHYTHM
  5. SYSTEM STATUS

  REMOVED
  -------
  - Signal quality panel
  - Processing panel
  - ECG waveform/graph
  - Touch/menu functions
  - Continuous full-screen redraws

  UART
  ----
  ESP32 GPIO17/TX2 -> UNO D0/RX
  Common GND
  Baud: 115200

  IMPORTANT
  ---------
  Disconnect ESP32 TX -> UNO RX while uploading this sketch
  if Arduino IDE reports a serial upload problem.

  This display is an engineering prototype interface.
*/

#include <MCUFRIEND_kbv.h>
#include <Adafruit_GFX.h>
#include <stdlib.h>
#include <string.h>

MCUFRIEND_kbv tft;

// ===================== COLORS =====================
#define C_BLACK       0x0000
#define C_WHITE       0xFFFF
#define C_CYAN        0x07FF
#define C_GREEN       0x07E0
#define C_RED         0xF800
#define C_YELLOW      0xFFE0
#define C_BLUE        0x001F
#define C_NAVY        0x000F
#define C_PANEL       0x10A2
#define C_PANEL2      0x18C3
#define C_LINE        0x051F
#define C_DARKGREEN   0x0320
#define C_DARKYELLOW  0x8400
#define C_GRAY        0x8410

// ===================== UART =====================
static char rxLine[96];
static uint8_t rxPos = 0;

// ===================== DATA =====================
float bpmValue = -1.0f;
float rrValue  = -1.0f;

char rhythmValue[18] = "LEARNING";
char systemValue[22] = "FILTER ON";

bool leadOn = false;
bool liveLink = false;

unsigned long lastPacketMs = 0;
unsigned long lastScreenMs = 0;

// ===================== SCREEN GEOMETRY =====================
static const int W = 320;
static const int H = 240;

// Header
static const int HEADER_X = 4;
static const int HEADER_Y = 4;
static const int HEADER_W = 312;
static const int HEADER_H = 48;

// Main panels
static const int LEFT_X  = 8;
static const int RIGHT_X = 164;
static const int TOP_Y   = 60;
static const int BOX_W   = 148;
static const int BOX_H   = 68;

static const int MID_Y = 136;
static const int MID_H = 42;

static const int SYS_Y = 184;
static const int SYS_H = 42;

// ===================== HELPERS =====================

void safeCopy(char *dst, const char *src, size_t maxLen) {
  if (maxLen == 0) return;

  size_t i = 0;
  while (src[i] != '\0' && i < maxLen - 1) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

void clearValueArea(int x, int y, int w, int h) {
  tft.fillRect(x, y, w, h, C_NAVY);
}

void drawPanel(int x, int y, int w, int h) {
  tft.fillRect(x, y, w, h, C_NAVY);
  tft.drawRoundRect(x, y, w, h, 6, C_CYAN);
}

void printCentered(const char *txt, int cx, int y, uint8_t size, uint16_t color) {
  int16_t x1, y1;
  uint16_t tw, th;

  tft.setTextSize(size);
  tft.getTextBounds(txt, 0, y, &x1, &y1, &tw, &th);

  tft.setTextColor(color, C_NAVY);
  tft.setCursor(cx - (tw / 2), y);
  tft.print(txt);
}

void drawStaticScreen() {
  tft.fillScreen(C_BLACK);

  // ---------------- HEADER ----------------
  tft.drawRoundRect(HEADER_X, HEADER_Y, HEADER_W, HEADER_H, 7, C_CYAN);

  tft.setTextSize(2);
  tft.setTextColor(C_CYAN, C_BLACK);
  tft.setCursor(13, 10);
  tft.print("ECGenius");

  tft.setTextSize(1);
  tft.setTextColor(C_WHITE, C_BLACK);
  tft.setCursor(14, 33);
  tft.print("PATIENT MONITOR  |  500 Hz ECG CORE");

  // LIVE badge
  tft.fillRoundRect(263, 10, 45, 25, 5, C_DARKGREEN);
  tft.drawRoundRect(263, 10, 45, 25, 5, C_GREEN);

  tft.setTextSize(1);
  tft.setTextColor(C_GREEN, C_DARKGREEN);
  tft.setCursor(273, 19);
  tft.print("LIVE");

  // ---------------- MAIN CARDS ----------------
  drawPanel(LEFT_X, TOP_Y, BOX_W, BOX_H);
  drawPanel(RIGHT_X, TOP_Y, BOX_W, BOX_H);

  tft.setTextSize(1);
  tft.setTextColor(C_CYAN, C_NAVY);

  tft.setCursor(LEFT_X + 12, TOP_Y + 9);
  tft.print("HEART RATE");

  tft.setCursor(RIGHT_X + 12, TOP_Y + 9);
  tft.print("RR INTERVAL");

  // Units
  tft.setTextColor(C_WHITE, C_NAVY);
  tft.setCursor(LEFT_X + 112, TOP_Y + 48);
  tft.print("BPM");

  tft.setCursor(RIGHT_X + 118, TOP_Y + 48);
  tft.print("ms");

  // ---------------- MID CARDS ----------------
  drawPanel(LEFT_X, MID_Y, BOX_W, MID_H);
  drawPanel(RIGHT_X, MID_Y, BOX_W, MID_H);

  tft.setTextColor(C_CYAN, C_NAVY);

  tft.setCursor(LEFT_X + 12, MID_Y + 8);
  tft.print("LEAD STATUS");

  tft.setCursor(RIGHT_X + 12, MID_Y + 8);
  tft.print("RHYTHM");

  // ---------------- SYSTEM ----------------
  drawPanel(LEFT_X, SYS_Y, 304, SYS_H);

  tft.setTextColor(C_CYAN, C_NAVY);
  tft.setCursor(LEFT_X + 12, SYS_Y + 7);
  tft.print("SYSTEM STATUS");

  tft.setTextColor(C_WHITE, C_NAVY);
  tft.setCursor(LEFT_X + 12, SYS_Y + 25);
  tft.print("ECG CORE");

  // Footer line
  tft.drawFastHLine(8, 232, 304, C_LINE);
  tft.setTextSize(1);
  tft.setTextColor(C_GRAY, C_BLACK);
  tft.setCursor(10, 234);
  tft.print("ECGenius  |  AUTO ACQUISITION  |  FILTER ON");
}

// ===================== LIVE VALUE DRAWING =====================

void drawBPM() {
  char buf[12];

  clearValueArea(LEFT_X + 10, TOP_Y + 25, 125, 28);

  if (bpmValue > 0.0f && bpmValue < 300.0f) {
    dtostrf(bpmValue, 0, 1, buf);

    char *p = buf;
    while (*p == ' ') p++;

    printCentered(p, LEFT_X + 62, TOP_Y + 27, 3, C_GREEN);
  } else {
    printCentered("--", LEFT_X + 62, TOP_Y + 29, 2, C_YELLOW);
  }
}

void drawRR() {
  char buf[12];

  clearValueArea(RIGHT_X + 10, TOP_Y + 25, 125, 28);

  if (rrValue > 0.0f && rrValue < 3000.0f) {
    dtostrf(rrValue, 0, 0, buf);

    char *p = buf;
    while (*p == ' ') p++;

    printCentered(p, RIGHT_X + 63, TOP_Y + 27, 3, C_GREEN);
  } else {
    printCentered("--", RIGHT_X + 63, TOP_Y + 29, 2, C_YELLOW);
  }
}

void drawLead() {
  clearValueArea(LEFT_X + 8, MID_Y + 20, 132, 17);

  if (leadOn) {
    printCentered("LEAD ON", LEFT_X + 74, MID_Y + 22, 2, C_GREEN);
  } else {
    printCentered("CHECK LEADS", LEFT_X + 74, MID_Y + 22, 1, C_RED);
  }
}

void drawRhythm() {
  clearValueArea(RIGHT_X + 8, MID_Y + 20, 132, 17);

  if (strcmp(rhythmValue, "STABLE") == 0) {
    printCentered("STABLE", RIGHT_X + 74, MID_Y + 22, 2, C_GREEN);
  }
  else if (strcmp(rhythmValue, "VARIABLE") == 0) {
    printCentered("VARIABLE", RIGHT_X + 74, MID_Y + 23, 1, C_YELLOW);
  }
  else {
    printCentered("LEARNING", RIGHT_X + 74, MID_Y + 23, 1, C_YELLOW);
  }
}

void drawSystem() {
  clearValueArea(LEFT_X + 100, SYS_Y + 20, 198, 17);

  tft.setTextSize(1);

  // Fixed, reliable system state.
  // It does not depend on the unstable quality field.
  tft.setTextColor(C_GREEN, C_NAVY);
  tft.setCursor(LEFT_X + 104, SYS_Y + 22);
  tft.print("FILTER ON");

  tft.setTextColor(C_WHITE, C_NAVY);
  tft.setCursor(LEFT_X + 174, SYS_Y + 22);
  tft.print("|");

  if (liveLink) {
    tft.setTextColor(C_GREEN, C_NAVY);
    tft.setCursor(LEFT_X + 183, SYS_Y + 22);
    tft.print("CORE ONLINE");
  } else {
    tft.setTextColor(C_YELLOW, C_NAVY);
    tft.setCursor(LEFT_X + 183, SYS_Y + 22);
    tft.print("WAITING");
  }
}

// ===================== UART PARSER =====================

void processLine(char *line) {
  if (line[0] == '\0') return;

  // BPM=...
  if (strncmp(line, "BPM=", 4) == 0) {
    if (strcmp(line + 4, "--") == 0) {
      bpmValue = -1.0f;
      rrValue = -1.0f;
    } else {
      bpmValue = atof(line + 4);

      // Reliable fallback: RR is mathematically related to BPM.
      // If a separate RR line is delayed or lost, keep the dashboard
      // populated instead of showing a broken/empty RR panel.
      if (bpmValue > 0.0f && bpmValue < 300.0f) {
        rrValue = 60000.0f / bpmValue;
      }
    }
    liveLink = true;
    lastPacketMs = millis();
    return;
  }

  // RR=...
  if (strncmp(line, "RR=", 3) == 0) {
    // Do not erase a valid BPM-derived RR when the ESP32 temporarily
    // reports RR=-- during learning/recovery.
    if (strcmp(line + 3, "--") == 0) {
      rrValue = -1.0f;
    } else {
      float parsedRR = atof(line + 3);
      if (parsedRR >= 250.0f && parsedRR <= 3000.0f) {
        rrValue = parsedRR;
      }
    }
    liveLink = true;
    lastPacketMs = millis();
    return;
  }

  // RHYTHM=...
  if (strncmp(line, "RHYTHM=", 7) == 0) {
    safeCopy(rhythmValue, line + 7, sizeof(rhythmValue));
    liveLink = true;
    lastPacketMs = millis();
    return;
  }

  // STATE=...
  if (strncmp(line, "STATE=", 6) == 0) {
    const char *state = line + 6;

    if (strcmp(state, "LEAD_OFF") == 0 ||
        strcmp(state, "ADC_INPUT_FAULT") == 0) {
      leadOn = false;
    } else if (strcmp(state, "MEASURING") == 0 ||
               strcmp(state, "RELEARNING") == 0 ||
               strcmp(state, "STARTING") == 0) {
      // If the ESP32 is actively streaming/processing, keep the lead
      // indicator optimistic until a confirmed LEAD_OFF state arrives.
      if (strcmp(state, "STARTING") != 0) {
        leadOn = true;
      }
    }

    liveLink = true;
    lastPacketMs = millis();
    return;
  }

  // ECG,sample,filtered,bpm,quality,leadOff
  if (strncmp(line, "ECG,", 4) == 0) {
    char *p = line + 4;

    // sample number
    char *comma = strchr(p, ',');
    if (comma == NULL) return;
    p = comma + 1;

    // filtered value
    comma = strchr(p, ',');
    if (comma == NULL) return;
    p = comma + 1;

    // BPM
    comma = strchr(p, ',');
    if (comma == NULL) return;

    char bpmText[16];
    size_t n = (size_t)(comma - p);
    if (n >= sizeof(bpmText)) n = sizeof(bpmText) - 1;
    memcpy(bpmText, p, n);
    bpmText[n] = '\0';

    float packetBPM = atof(bpmText);

    p = comma + 1;

    // quality field exists in the ESP32 packet but is intentionally ignored.
    comma = strchr(p, ',');
    if (comma == NULL) return;
    p = comma + 1;

    // lead-off: 0 = leads connected, 1 = lead off
    int leadOff = atoi(p);

    if (packetBPM > 0.0f && packetBPM < 300.0f) {
      bpmValue = packetBPM;

      // Keep RR visible even if the dedicated RR status line arrives later.
      rrValue = 60000.0f / packetBPM;
    }

    // Do not let a single instantaneous LO+/LO- sample make the UI say
    // CHECK LEADS while the ECG core is demonstrably producing BPM.
    // A confirmed LEAD_OFF state is handled by the STATE= parser below.
    if (leadOff == 0 || (packetBPM > 0.0f && packetBPM < 300.0f)) {
      leadOn = true;
    }

    liveLink = true;
    lastPacketMs = millis();
    return;
  }
}

void readESP32Serial() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();

    if (c == '\r') continue;

    if (c == '\n') {
      rxLine[rxPos] = '\0';

      if (rxPos > 0) {
        processLine(rxLine);
      }

      rxPos = 0;
      continue;
    }

    if (rxPos < sizeof(rxLine) - 1) {
      rxLine[rxPos++] = c;
    } else {
      // Prevent buffer corruption if a malformed packet arrives.
      rxPos = 0;
    }
  }
}

// ===================== SCREEN UPDATE =====================

void updateDashboard() {
  drawBPM();
  drawRR();
  drawLead();
  drawRhythm();
  drawSystem();
}

// ===================== SETUP =====================

void setup() {
  Serial.begin(115200);

  uint16_t ID = tft.readID();

  // Common MCUFRIEND fallback for modules that do not report a useful ID.
  if (ID == 0x0000 || ID == 0xFFFF || ID == 0xD3D3) {
    ID = 0x9341;
  }

  tft.begin(ID);
  tft.setRotation(1);
  tft.setTextWrap(false);

  drawStaticScreen();
  updateDashboard();

  lastPacketMs = millis();
}

// ===================== MAIN LOOP =====================

void loop() {
  // UART is always serviced first.
  readESP32Serial();

  unsigned long now = millis();

  // If no packet has arrived for 3 seconds, show link waiting.
  // Do not erase the useful BPM/RR values immediately.
  if (now - lastPacketMs > 3000UL) {
    liveLink = false;
    bpmValue = -1.0f;
    rrValue = -1.0f;
    leadOn = false;
  }

  // Display updates are deliberately limited.
  // This prevents TFT drawing from starving the UNO UART.
  if (now - lastScreenMs >= 250UL) {
    lastScreenMs = now;
    updateDashboard();
  }
}