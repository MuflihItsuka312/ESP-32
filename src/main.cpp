#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ArduinoJson.h>

// ===== WIFI =====
const char* WIFI_SSID = "H3C-INDONESIA";
const char* WIFI_PASS = "root123456";

// ===== Backend Node.js (HOST:PORT yang diakses ESP32) =====
const char* BACKEND_HOST = "172.16.69.127"; // IP server kamu
const int   BACKEND_PORT = 3000;           // host port (bukan 3000)

// Locker ID yang diwakili ESP32 ini
const char* LOCKER_ID = "lol";

// Interval polling
const unsigned long TOKEN_POLL_INTERVAL = 10000; // 10 detik
const unsigned long CMD_POLL_INTERVAL   = 2000;  // 2 detik
const unsigned long DUMMY_WEIGHT_INTERVAL = 3000; // ganti dummy berat tiap 3 detik

WebServer server(80);

// State
String lockerToken = "";
String lastCommand = "none";
bool lockerOpen = false;

float dummyWeight = 0.0;
unsigned long lastTokenPoll  = 0;
unsigned long lastCmdPoll    = 0;
unsigned long lastWeightTick = 0;

// ================= Helper URL & WiFi =================
String backendBaseUrl() {
  return String("http://") + BACKEND_HOST + ":" + BACKEND_PORT;
}

void connectWiFi() {
  WiFi.mode(WIFI_STA);

  // Kalau mau static IP, boleh diaktifkan ini (opsional):
  /*
  IPAddress local_IP(172, 16, 10, 180);
  IPAddress gateway(172, 16, 10, 1);
  IPAddress subnet(255, 255, 254, 0); // /23
  WiFi.config(local_IP, gateway, subnet);
  */

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("Menghubungkan ke WiFi: %s", WIFI_SSID);

  int retry = 0;
  while (WiFi.status() != WL_CONNECTED && retry < 40) {
    delay(250);
    Serial.print(".");
    retry++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("WiFi connected. IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("Gagal connect WiFi, akan coba lagi di loop...");
  }
}

// ================= Dummy Loadcell =================
void updateDummyWeight() {
  unsigned long now = millis();
  if (now - lastWeightTick >= DUMMY_WEIGHT_INTERVAL) {
    lastWeightTick = now;
    // Berat dummy random antara 0 - 5000 gram
    dummyWeight = random(0, 5000) / 1.0;
    Serial.print("[DUMMY] Berat: ");
    Serial.print(dummyWeight);
    Serial.println(" g");
  }
}

// ================= HTTP ke Backend =================
void pollLockerToken() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  String url = backendBaseUrl() + "/api/locker/" + LOCKER_ID + "/token";

  http.begin(url);
  int code = http.GET();

  if (code == 200) {
    String payload = http.getString();
    Serial.println("[TOKEN] Response: " + payload);

    StaticJsonDocument<256> doc;
    if (deserializeJson(doc, payload) == DeserializationError::Ok) {
      const char* t = doc["lockerToken"];
      if (t) {
        String newToken = String(t);
        if (newToken != lockerToken) {
          lockerToken = newToken;
          Serial.println("[TOKEN] Updated lockerToken: " + lockerToken);
        }
      }
    } else {
      Serial.println("[TOKEN] JSON parse error");
    }
  } else {
    Serial.printf("[TOKEN] GET %s -> %d\n", url.c_str(), code);
  }
  http.end();
}

void pollLockerCommand() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  String url = backendBaseUrl() + "/api/locker/" + LOCKER_ID + "/command";

  http.begin(url);
  int code = http.GET();

  if (code == 200) {
    String payload = http.getString();
    Serial.println("[CMD] Response: " + payload);

    StaticJsonDocument<256> doc;
    if (deserializeJson(doc, payload) == DeserializationError::Ok) {
      String command = doc["command"] | "none";
      String resi    = doc["resi"]    | "";

      lastCommand = command;
      if (command == "open") {
        lockerOpen = true;
        Serial.printf("[CMD] OPEN locker for resi=%s\n", resi.c_str());
      } else if (command == "none") {
        // tidak ada perintah baru
      }
    }
  } else {
    Serial.printf("[CMD] GET %s -> %d\n", url.c_str(), code);
  }
  http.end();
}

// ================= Web UI (QR + Info) =================
String htmlPage() {
  String tokenEsc = lockerToken.length() ? lockerToken : String("BELUM ADA TOKEN");
  String lockerStatus = lockerOpen ? "OPEN" : "CLOSED";

  // kita embed token ke JS
  String html = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta charset="UTF-8" />
  <title>Smart Locker - Simulasi ESP32</title>
  <style>
    body {
      font-family: system-ui, -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
      background: #0f172a;
      color: #e5e7eb;
      margin: 0;
      padding: 0;
      display: flex;
      justify-content: center;
      align-items: center;
      min-height: 100vh;
    }
    .card {
      background: #020617;
      border-radius: 16px;
      padding: 20px 24px;
      box-shadow: 0 20px 40px rgba(15,23,42,0.7);
      max-width: 360px;
      text-align: center;
    }
    h1 {
      font-size: 20px;
      margin-bottom: 4px;
    }
    .sub {
      font-size: 12px;
      color: #9ca3af;
      margin-bottom: 16px;
    }
    #qrcode {
      margin: 12px auto;
      background: #ffffff;
      padding: 12px;
      border-radius: 12px;
    }
    .info {
      font-size: 14px;
      margin-top: 8px;
      line-height: 1.4;
    }
    .badge {
      display: inline-block;
      margin: 4px;
      padding: 3px 8px;
      border-radius: 999px;
      font-size: 11px;
      background: #1e293b;
      color: #e5e7eb;
    }
    .status-open {
      color: #22c55e;
    }
    .status-closed {
      color: #f97316;
    }
    .small {
      font-size: 11px;
      color: #64748b;
      margin-top: 10px;
    }
    button {
      margin-top: 12px;
      padding: 6px 12px;
      border-radius: 999px;
      border: none;
      background: #2563eb;
      color: white;
      font-size: 13px;
      cursor: pointer;
    }
  </style>
</head>
<body>
  <div class="card">
    <h1>Smart Locker – ESP32 Demo</h1>
    <div class="sub">Scan QR di bawah (token dari server)</div>
    <div id="qrcode"></div>
    <div class="info">
      <div>Locker ID: <b>)rawliteral";

  html += LOCKER_ID;
  html += R"rawliteral(</b></div>
      <div>Status Locker:
        <span class=")rawliteral";

  html += lockerOpen ? "status-open" : "status-closed";
  html += R"rawliteral("><b>)rawliteral";
  html += lockerStatus;
  html += R"rawliteral(</b></span>
      </div>
      <div>Dummy berat paket: <b>)rawliteral";
  html += String(dummyWeight, 1);
  html += R"rawliteral( g</b></div>
      <div class="badge">Token saat ini:</div>
      <div style="font-size: 11px; word-wrap: break-word; color:#cbd5f5;">)rawliteral";
  html += tokenEsc;
  html += R"rawliteral(</div>
    </div>
    <button onclick="location.reload()">Refresh Halaman</button>
    <div class="small">
      Halaman ini di-host langsung dari ESP32.<br/>
      QR akan berubah kalau token berubah di server.
    </div>
  </div>

  <script src="https://cdnjs.cloudflare.com/ajax/libs/qrcodejs/1.0.0/qrcode.min.js"></script>
  <script>
    var token = ")rawliteral";
  html += lockerToken;
  html += R"rawliteral(";
    var qrelem = document.getElementById("qrcode");
    if (!token || token === "BELUM ADA TOKEN") {
      qrelem.innerHTML = "<p style='padding:10px;color:#111827;'>Token belum tersedia. Pastikan server sudah mengirim token.</p>";
    } else {
      new QRCode(qrelem, {
        text: token,
        width: 200,
        height: 200
      });
    }
  </script>
</body>
</html>
)rawliteral";

  return html;
}

void handleRoot() {
  String page = htmlPage();
  server.send(200, "text/html", page);
}

// ================= Setup & Loop =================
void setup() {
  Serial.begin(115200);
  delay(1000);

  connectWiFi();

  // HTTP server
  server.on("/", handleRoot);
  server.begin();
  Serial.println("HTTP server started on port 80");

  // Seed random untuk dummy weight
  randomSeed(analogRead(0));

  // Paksa polling awal
  lastTokenPoll = millis() - TOKEN_POLL_INTERVAL;
  lastCmdPoll   = millis() - CMD_POLL_INTERVAL;
}

void loop() {
  server.handleClient();

  // WiFi auto-reconnect
  static unsigned long lastRetry = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastRetry > 5000) {
      Serial.println("[WIFI] Lost connection, retrying...");
      connectWiFi();
      lastRetry = millis();
    }
  } else {
    unsigned long now = millis();

    if (now - lastTokenPoll >= TOKEN_POLL_INTERVAL) {
      pollLockerToken();
      lastTokenPoll = now;
    }

    if (now - lastCmdPoll >= CMD_POLL_INTERVAL) {
      pollLockerCommand();
      lastCmdPoll = now;
    }

    updateDummyWeight();
  }
}
