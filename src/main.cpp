#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#include <TFT_eSPI.h>
#include <qrcode.h>
#include <HX711.h>

// ==================== KONFIGURASI WIFI & BACKEND ====================

// TODO: ganti sesuai jaringanmu
const char* WIFI_SSID = "Arista-Network";
const char* WIFI_PASS = "1mei1945";

// TODO: ganti ke IP / domain backend kamu
// contoh: backend di laptop 192.168.0.56:3000
const char* BACKEND_HOST = "192.168.0.56";
const int   BACKEND_PORT = 3000;

// ID locker ini (harus sama dengan di MongoDB / server)
const char* LOCKER_ID = "esp32locker01";

// Interval polling ke server (ms)
const unsigned long TOKEN_POLL_INTERVAL    = 10000; // 10 detik
const unsigned long COMMAND_POLL_INTERVAL  = 1000;  // 1 detik
const unsigned long WEIGHT_PUSH_INTERVAL   = 10000; // 10 detik (monitor)

// ===================================================================

// --- Pengaturan LCD 2.8" ILI9341 & Pin ---
#define SCREEN_WIDTH  240
#define SCREEN_HEIGHT 320

// Pin sudah dikonfigurasi via platformio.ini build_flags
// MOSI -> GPIO 23, SCK -> GPIO 18
// CS -> GPIO 5, DC -> GPIO 2, RST -> GPIO 4

#define RELAY_PIN        16     // Relay connected to GPIO16
#define SCAN_BUTTON_PIN  15     // Pin untuk tombol scan/access

// ESP32-CAM UART communication
#define CAM_RX_PIN 34  // RX dari ESP32-CAM TX (GPIO1) - input only OK
#define CAM_TX_PIN 26  // TX ke ESP32-CAM RX (GPIO3)

// Load Cell + HX711 settings (4 Load Cells)
#define LOADCELL1_DOUT_PIN 32
#define LOADCELL1_SCK_PIN  33
#define LOADCELL2_DOUT_PIN 12
#define LOADCELL2_SCK_PIN  13
#define LOADCELL3_DOUT_PIN 14
#define LOADCELL3_SCK_PIN  27
#define LOADCELL4_DOUT_PIN 21
#define LOADCELL4_SCK_PIN  22

// Battery Monitoring (Li-ion 2S = 7.4V)
#define BATTERY_PIN 35
#define VOLTAGE_DIVIDER_RATIO 4.0
#define BATTERY_MIN_VOLTAGE 6.0
#define BATTERY_MAX_VOLTAGE 8.4
#define BATTERY_LOW_THRESHOLD 6.6

TFT_eSPI tft = TFT_eSPI();

// 4 HX711 instances
HX711 scale1;
HX711 scale2;
HX711 scale3;
HX711 scale4;

// --- State mesin loker ---
enum State { STATE_QR_DISPLAY, STATE_ACCESS_GRANTED };
State currentState = STATE_QR_DISPLAY;
unsigned long stateStartTime = 0;
const unsigned long AUTO_SCAN_DELAY = 30000; // 30 detik (boleh kamu matikan nanti)
const unsigned long ACCESS_DURATION  = 5000; // 5 detik relay ON

// Load cell variables
float calibration_factor = 7050;
bool objectDetected = false;
float threshold_weight = 20.0;  // 20 gram
float current_weight = 0;
float weight1 = 0, weight2 = 0, weight3 = 0, weight4 = 0;

// ESP32-CAM
bool photoTaken = false;

// Battery
float batteryVoltage = 0.0;
int   batteryPercentage = 0;
bool  lowBatteryWarning = false;
unsigned long lastBatteryCheck = 0;
const unsigned long BATTERY_CHECK_INTERVAL = 5000;

// ---- Integrasi Server ----
String lockerToken = "";          // token dari server (QR)
unsigned long lastTokenPoll = 0;
unsigned long lastCommandPoll = 0;
unsigned long lastWeightPush  = 0;

// helper URL
String backendBaseUrl() {
  return String("http://") + BACKEND_HOST + ":" + BACKEND_PORT;
}

// ===================================================================
//                       FUNGSI-FUNGSI UTIL
// ===================================================================

// ---------- WIFI ----------
void connectWiFi() {
  Serial.printf("Menghubungkan ke WiFi: %s", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  int retry = 0;
  while (WiFi.status() != WL_CONNECTED && retry < 60) {
    delay(500);
    Serial.print(".");
    retry++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("WiFi tersambung, IP ESP32: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("Gagal konek WiFi, akan dicoba ulang di loop.");
  }
}

// ---------- Battery ----------
float readBatteryVoltage() {
  int adcValue = analogRead(BATTERY_PIN);
  float adcVoltage = (adcValue / 4095.0) * 3.3;
  float voltage = adcVoltage * VOLTAGE_DIVIDER_RATIO;
  return voltage;
}

int calculateBatteryPercentage(float voltage) {
  if (voltage >= BATTERY_MAX_VOLTAGE) return 100;
  if (voltage <= BATTERY_MIN_VOLTAGE) return 0;
  float percentage = ((voltage - BATTERY_MIN_VOLTAGE) /
                     (BATTERY_MAX_VOLTAGE - BATTERY_MIN_VOLTAGE)) * 100.0;
  return (int)percentage;
}

void drawBatteryIcon(int x, int y, int percentage) {
  int width = 30;
  int height = 15;

  tft.drawRect(x, y, width, height, TFT_WHITE);
  tft.fillRect(x + width, y + 4, 3, 7, TFT_WHITE);

  int fillWidth = (width - 4) * percentage / 100;
  uint16_t fillColor;
  if (percentage > 50)      fillColor = TFT_GREEN;
  else if (percentage >20)  fillColor = TFT_YELLOW;
  else                      fillColor = TFT_RED;

  if (fillWidth > 0) {
    tft.fillRect(x + 2, y + 2, fillWidth, height - 4, fillColor);
  }

  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextSize(1);
  tft.setCursor(x + width + 8, y + 4);
  tft.print(percentage);
  tft.print("%");
}

void showLowBatteryWarning() {
  tft.fillRect(20, 140, 200, 40, TFT_RED);
  tft.setTextColor(TFT_WHITE, TFT_RED);
  tft.setTextSize(2);
  tft.setCursor(30, 150);
  tft.println("LOW BATTERY!");
}

void updateBatteryStatus() {
  batteryVoltage    = readBatteryVoltage();
  batteryPercentage = calculateBatteryPercentage(batteryVoltage);
  lowBatteryWarning = (batteryVoltage < BATTERY_LOW_THRESHOLD && batteryVoltage > 3.0);

  static unsigned long lastDebugPrint = 0;
  if (millis() - lastDebugPrint > 10000) {
    lastDebugPrint = millis();
    Serial.print("Battery: ");
    Serial.print(batteryVoltage, 2);
    Serial.print("V (");
    Serial.print(batteryPercentage);
    Serial.print("%)");
    if (lowBatteryWarning) Serial.print(" [LOW!]");
    Serial.println();
  }
}

// ===================================================================
//                       QR + TAMPILAN LCD
// ===================================================================

void drawQRCode() {
  tft.fillScreen(TFT_BLACK);

  // Jika token kosong → tampilkan teks info
  if (lockerToken.length() == 0) {
    tft.setTextColor(TFT_YELLOW, TFT_BLACK);
    tft.setTextSize(2);
    tft.setCursor(20, 120);
    tft.println("Token belum ada");
    tft.setCursor(10, 150);
    tft.println("Tunggu server...");
    drawBatteryIcon(180, 5, batteryPercentage);
    if (lowBatteryWarning) showLowBatteryWarning();
    return;
  }

  const char* text = lockerToken.c_str();

  QRCode qrcode;
  uint8_t qrcodeData[qrcode_getBufferSize(5)];
  qrcode_initText(&qrcode, qrcodeData, 5, ECC_LOW, text);

  int pixelSize = 4;
  int qrSizePixels = qrcode.size * pixelSize;
  int offsetX = (SCREEN_WIDTH - qrSizePixels) / 2;
  int offsetY = (SCREEN_HEIGHT - qrSizePixels) / 2 - 30;

  for (int y = 0; y < qrcode.size; y++) {
    for (int x = 0; x < qrcode.size; x++) {
      uint16_t color = qrcode_getModule(&qrcode, x, y) ? TFT_WHITE : TFT_BLACK;
      tft.fillRect(offsetX + x * pixelSize, offsetY + y * pixelSize,
                   pixelSize, pixelSize, color);
    }
  }

  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.setTextSize(2);
  tft.setCursor(60, 10);
  tft.println("SCAN QR");

  drawBatteryIcon(180, 5, batteryPercentage);
  if (lowBatteryWarning) showLowBatteryWarning();

  // Token text kecil di bawah
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.setTextSize(1);
  tft.setCursor(10, SCREEN_HEIGHT - 20);
  tft.println(lockerToken);
}

void showWatchingMessage() {
  tft.fillScreen(TFT_BLACK);

  tft.setTextColor(TFT_GREEN, TFT_BLACK);
  tft.setTextSize(4);
  tft.setCursor(30, 120);
  tft.println("AKSES");
  tft.setCursor(10, 160);
  tft.println("DIBERIKAN");

  drawBatteryIcon(180, 5, batteryPercentage);
}

// ===================================================================
//                       LOAD CELL
// ===================================================================

void initLoadCell() {
  Serial.println("\n=== Inisialisasi 4 Load Cell ===");
  delay(5000);

  scale1.begin(LOADCELL1_DOUT_PIN, LOADCELL1_SCK_PIN);
  scale1.set_scale();
  scale1.tare();
  delay(500);
  scale1.tare();
  scale1.set_scale(calibration_factor);

  scale2.begin(LOADCELL2_DOUT_PIN, LOADCELL2_SCK_PIN);
  scale2.set_scale();
  scale2.tare();
  delay(500);
  scale2.tare();
  scale2.set_scale(calibration_factor);

  scale3.begin(LOADCELL3_DOUT_PIN, LOADCELL3_SCK_PIN);
  scale3.set_scale();
  scale3.tare();
  delay(500);
  scale3.tare();
  scale3.set_scale(calibration_factor);

  scale4.begin(LOADCELL4_DOUT_PIN, LOADCELL4_SCK_PIN);
  scale4.set_scale();
  scale4.tare();
  delay(500);
  scale4.tare();
  scale4.set_scale(calibration_factor);

  Serial.println("Semua load cell siap.");
}

float readWeight() {
  if (scale1.is_ready()) {
    weight1 = scale1.get_units(3);
    if (weight1 < -50.0) weight1 = -weight1;
  }
  if (scale2.is_ready()) {
    weight2 = scale2.get_units(3);
    if (weight2 < -50.0) weight2 = -weight2;
  }
  if (scale3.is_ready()) {
    weight3 = scale3.get_units(3);
    if (weight3 < -50.0) weight3 = -weight3;
  }
  if (scale4.is_ready()) {
    weight4 = scale4.get_units(3);
    if (weight4 < -50.0) weight4 = -weight4;
  }

  float total_raw = weight1 + weight2 + weight3 + weight4;
  current_weight = total_raw;

  float filtered_weight;
  if (abs(current_weight) < 10.0) {
    filtered_weight = 0;
    current_weight = 0;
  } else {
    filtered_weight = abs(current_weight);
  }

  objectDetected = (filtered_weight > threshold_weight);

  static float last_weight = 0;
  static unsigned long lastWeightChange = 0;

  if (abs(filtered_weight - last_weight) > 10.0 ||
      (millis() - lastWeightChange > 2000)) {

    lastWeightChange = millis();
    last_weight = filtered_weight;

    Serial.print("\n4x Load Cell | Total: ");
    Serial.print(filtered_weight, 1);
    Serial.print(" g");
    Serial.print(" [LC1:");
    Serial.print(abs(weight1), 0);
    Serial.print("g LC2:");
    Serial.print(abs(weight2), 0);
    Serial.print("g LC3:");
    Serial.print(abs(weight3), 0);
    Serial.print("g LC4:");
    Serial.print(abs(weight4), 0);
    Serial.print("g] ");
    Serial.println(objectDetected ? "- Objek terdeteksi" : "- Kosong");
  }

  return current_weight;
}

// ===================================================================
//                   KOMUNIKASI DENGAN ESP32-CAM
// ===================================================================

void triggerCamera() {
  Serial.println("Mengirim perintah CAPTURE ke ESP32-CAM...");
  Serial2.println("CAPTURE");
  photoTaken = true;

  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.setTextSize(2);
  tft.setCursor(10, 280);
  tft.println("Foto diambil!");
}

void checkCameraResponse() {
  if (Serial2.available()) {
    String response = Serial2.readStringUntil('\n');
    response.trim();
    Serial.print("ESP32-CAM response: ");
    Serial.println(response);
  }
}

// ===================================================================
//                 INTEGRASI KE BACKEND (TOKEN / CMD / WEIGHT)
// ===================================================================

// Ambil token dari server -> /api/locker/:id/token
void pollLockerToken() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  String url = backendBaseUrl() + "/api/locker/" + LOCKER_ID + "/token";

  Serial.println("[TOKEN] GET " + url);
  http.begin(url);
  int code = http.GET();

  if (code == 200) {
    String payload = http.getString();
    Serial.println("[TOKEN] Response: " + payload);

    StaticJsonDocument<256> doc;
    auto err = deserializeJson(doc, payload);
    if (!err) {
      const char* t = doc["lockerToken"];
      if (t && strlen(t) > 0) {
        String newToken = String(t);
        if (newToken != lockerToken) {
          lockerToken = newToken;
          Serial.println("[TOKEN] Updated = " + lockerToken);
          if (currentState == STATE_QR_DISPLAY) {
            drawQRCode();
          }
        }
      }
    } else {
      Serial.print("[TOKEN] JSON error: ");
      Serial.println(err.c_str());
    }
  } else {
    Serial.printf("[TOKEN] HTTP code: %d\n", code);
  }

  http.end();
}

// Poll command -> /api/locker/:id/command
void pollLockerCommand() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  String url = backendBaseUrl() + "/api/locker/" + LOCKER_ID + "/command";

  http.begin(url);
  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<256> doc;
    auto err = deserializeJson(doc, payload);
    if (!err) {
      const char* cmd = doc["command"];
      const char* resi = doc["resi"];
      if (cmd && String(cmd) == "open" && currentState == STATE_QR_DISPLAY) {
        Serial.println("[CMD] Server minta OPEN, resi=" + String(resi ? resi : ""));
        stateStartTime = millis();
        currentState = STATE_ACCESS_GRANTED;
        digitalWrite(RELAY_PIN, LOW);  // ON
        showWatchingMessage();
        triggerCamera();
      }
    }
  }
  http.end();
}

// Kirim berat ke server -> /api/locker/:id/weight
void sendWeightToServer(float weight, bool hasPackage) {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  String url = backendBaseUrl() + "/api/locker/" + LOCKER_ID + "/weight";

  StaticJsonDocument<256> doc;
  doc["lockerId"]    = LOCKER_ID;
  doc["weight"]      = weight;
  doc["hasPackage"]  = hasPackage;
  doc["timestamp"]   = millis();

  String body;
  serializeJson(doc, body);

  Serial.println("[WEIGHT] POST " + url + " body=" + body);

  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  Serial.printf("[WEIGHT] HTTP code: %d\n", code);
  http.end();
}

// ===================================================================
//                          STATE MACHINE
// ===================================================================

void enterState(State newState) {
  currentState = newState;
  stateStartTime = millis();

  if (currentState == STATE_QR_DISPLAY) {
    digitalWrite(RELAY_PIN, HIGH); // Relay OFF
    drawQRCode();
    Serial.println("--- STATE: QR DISPLAY ---");
  } else if (currentState == STATE_ACCESS_GRANTED) {
    digitalWrite(RELAY_PIN, LOW);  // Relay ON
    showWatchingMessage();
    Serial.println("--- STATE: ACCESS GRANTED ---");
    photoTaken = false;
    triggerCamera();
  }
}

// ===================================================================
//                               SETUP
// ===================================================================

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\nSmart Locker ESP32 Integrated");

  // Serial2 ke ESP32-CAM
  Serial2.begin(9600, SERIAL_8N1, CAM_RX_PIN, CAM_TX_PIN);
  Serial.println("Serial2 (ESP32-CAM) siap");

  // I/O
  pinMode(RELAY_PIN, OUTPUT);
  pinMode(SCAN_BUTTON_PIN, INPUT_PULLUP);
  digitalWrite(RELAY_PIN, HIGH);

  // Battery ADC
  pinMode(BATTERY_PIN, INPUT);
  analogSetAttenuation(ADC_11db);

  // LCD
  tft.init();
  tft.setRotation(0);
  tft.fillScreen(TFT_BLACK);
  Serial.println("LCD siap");

  // Load cell
  initLoadCell();

  // WiFi
  connectWiFi();

  // State awal
  enterState(STATE_QR_DISPLAY);

  // Paksa polling token pertama
  lastTokenPoll = millis() - TOKEN_POLL_INTERVAL;
}

// ===================================================================
//                               LOOP
// ===================================================================

void loop() {
  unsigned long now = millis();

  // Reconnect WiFi jika perlu
  static unsigned long lastRetry = 0;
  if (WiFi.status() != WL_CONNECTED && now - lastRetry > 5000) {
    lastRetry = now;
    connectWiFi();
  }

  // Baca berat
  readWeight();

  // Update battery
  if (now - lastBatteryCheck >= BATTERY_CHECK_INTERVAL) {
    lastBatteryCheck = now;
    updateBatteryStatus();

    if (currentState == STATE_QR_DISPLAY || currentState == STATE_ACCESS_GRANTED) {
      drawBatteryIcon(180, 5, batteryPercentage);
      if (lowBatteryWarning && currentState == STATE_QR_DISPLAY) {
        showLowBatteryWarning();
      }
    }
  }

  // Poll token dari server
  if (now - lastTokenPoll >= TOKEN_POLL_INTERVAL) {
    lastTokenPoll = now;
    pollLockerToken();
  }

  // Poll command dari server
  if (now - lastCommandPoll >= COMMAND_POLL_INTERVAL) {
    lastCommandPoll = now;
    pollLockerCommand();
  }

  // Push berat berkala (misal untuk monitoring customer)
  if (now - lastWeightPush >= WEIGHT_PUSH_INTERVAL) {
    lastWeightPush = now;
    sendWeightToServer(abs(current_weight), objectDetected);
  }

  // Cek response ESP32-CAM
  checkCameraResponse();

  // Tombol manual (opsional)
  static bool lastButton = HIGH;
  bool curButton = digitalRead(SCAN_BUTTON_PIN);
  if (lastButton == HIGH && curButton == LOW) {
    Serial.println("Button scan ditekan (manual test)");
    enterState(STATE_ACCESS_GRANTED);
  }
  lastButton = curButton;

  // State machine timeout akses
  switch (currentState) {
    case STATE_QR_DISPLAY:
      // kalau mau: matikan AUTO_SCAN_DELAY (tidak dipakai lagi)
      break;

    case STATE_ACCESS_GRANTED:
      if (now - stateStartTime >= ACCESS_DURATION) {
        // saat pintu mau ditutup, kirim berat final (lebih penting)
        sendWeightToServer(abs(current_weight), objectDetected);
        enterState(STATE_QR_DISPLAY);
      }
      break;
  }
}
