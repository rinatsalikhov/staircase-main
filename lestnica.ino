#include <WiFi.h>
#include <ESPmDNS.h>
#include <NetworkUdp.h>
#include <ArduinoOTA.h>
#include <FastLED.h>
#include <Wire.h>
#include <Adafruit_AHTX0.h>
#include "secrets.h"
Adafruit_AHTX0 aht;

// pins
#define PIN_SENSOR1 26
// #define PIN_SENSOR2 35
#define PIN_LED 2

#define LED_STEP_LENGTH 4        // addressable pixels (WS2811 chips) per staircase step
#define STEP_COUNT 15
#define NUM_LEDS LED_STEP_LENGTH * STEP_COUNT // 60 pixels -> 180 physical LEDs (3 per WS2811 chip, 126 LEDs/m strip)
// #define NUM_LEDS 4
#define DEFAULT_TIME_TO_SHINE 25000
#define STEP_INTERVAL_MS 100
#define HTTP_CLIENT_TIMEOUT_MS 2000
#define CLIMATE_UPDATE_INTERVAL_MS 1000
#define LOG_CAPACITY 100
#define LOG_ENTRY_MAX_LEN 160
#define SENSOR_COOLDOWN_MS 5000

CRGB leds[NUM_LEDS];

static bool isSleepMode = false;
static bool isAnimationOn = false;
static bool isMovingUp = true;
static bool lightsOn = false;
static uint32_t triggeredOn = 0;
static uint32_t curIteration = 0;
static uint32_t nextStepAt = 0;
static byte maxBrightness = 50;
static int lastSensor1 = LOW;
static uint32_t sensorIgnoreUntil = 0;

static bool isFadeOffActive = false;
static bool fadeOffMovingUp = true;
static uint32_t fadeOffIndex = 0;
static uint32_t nextFadeOffStepAt = 0;

static bool ahtOk = false;
static bool hasClimate = false;
static float cachedTempC = 0.0f;
static float cachedHumidity = 0.0f;

static bool wifiOk = false;
static uint32_t lastWifiCheckAt = 0;
static uint32_t wifiRetryCount = 0;
static bool wifiReinitPending = false;
static uint32_t lastClimateReadAt = 0;

static char logStore[LOG_CAPACITY][LOG_ENTRY_MAX_LEN + 1];
static uint16_t logHead = 0;
static uint16_t logCount = 0;

const char *ssid = WIFI_SSID;
const char *password = WIFI_PASSWORD;
uint32_t last_ota_time = 0;

NetworkServer server(80);

void logln(const String &message);
String getLogText();
String htmlEscape(const String &input);
void triggerAnimation(bool up);
void clearAll();
void startFadeOff(bool up);
void lightStep(uint32_t iteration, bool up);
void readClimate();
void handleWifiState();
void handleWebClient();
void sendResponse(NetworkClient &client, const char *statusLine, const char *contentType, const String &body, const char *location);
void sendRedirect(NetworkClient &client);
void sendHealth(NetworkClient &client);
void sendError(NetworkClient &client, int code, const char *message);
void sendPage(NetworkClient &client);

void logln(const String &message)
{
  String stamped = "[" + String(millis() / 1000) + "s] " + message;
  Serial.println(stamped);

  size_t copyLen = stamped.length();
  if (copyLen > LOG_ENTRY_MAX_LEN) { copyLen = LOG_ENTRY_MAX_LEN; }
  char *slot = logStore[logHead];
  memcpy(slot, stamped.c_str(), copyLen);
  slot[copyLen] = '\0';
  logHead = (logHead + 1) % LOG_CAPACITY;
  if (logCount < LOG_CAPACITY) { logCount++; }
}

String getLogText()
{
  String out;
  out.reserve((size_t)logCount * (LOG_ENTRY_MAX_LEN + 1));
  for (uint16_t i = 0; i < logCount; i++)
  {
    if (i > 0) { out += '\n'; }
    out += logStore[(logHead + LOG_CAPACITY - 1 - i) % LOG_CAPACITY];
  }
  return out;
}

String htmlEscape(const String &input)
{
  String out;
  out.reserve(input.length() + 16);
  for (unsigned int i = 0; i < input.length(); i++)
  {
    char c = input.charAt(i);
    if (c == '<') { out += "&lt;"; }
    else if (c == '>') { out += "&gt;"; }
    else if (c == '&') { out += "&amp;"; }
    else { out += c; }
  }
  return out;
}

void setup()
{  
  Serial.begin(115200);
  logln("Booting");
  WiFi.setHostname("esp32-lestnica");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  logln("Connecting to WiFi");
  uint32_t wifiDeadline = millis() + 10000;
  while (WiFi.status() != WL_CONNECTED && millis() < wifiDeadline)
  {
    delay(250);
    Serial.print(".");
  }
  Serial.println();
  wifiOk = (WiFi.status() == WL_CONNECTED);
  if (wifiOk)
  {
    logln("WiFi connected");
  }
  else
  {
    logln("WiFi not available, standalone mode");
  }
  
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_SENSOR1, INPUT_PULLDOWN);
  // pinMode(PIN_SENSOR2, INPUT);
  // Serial.println("LED_BUILTIN=" + String(LED_BUILTIN)); // pin #8
  Serial.println("BOOT_PIN=" + String(BOOT_PIN)); // pin #9
  Serial.println("LOW=" + String(LOW));
  Serial.println("HIGH=" + String(HIGH));

  Serial.println("SDA=" + String(SDA));
  Serial.println("SCL=" + String(SCL));
  logln("BOOT_PIN=" + String(BOOT_PIN) + " LOW=" + String(LOW) + " HIGH=" + String(HIGH));
  logln("SDA=" + String(SDA) + " SCL=" + String(SCL));

  FastLED.addLeds<NEOPIXEL, PIN_LED>(leds, NUM_LEDS);
  FastLED.setBrightness(maxBrightness);
  clearAll();

  // --------------------------------- WiFi OTA update part start -----------------------------------
  ArduinoOTA
    .onStart([]() {
      String type;
      if (ArduinoOTA.getCommand() == U_FLASH) {
        type = "sketch";
      } else {  // U_SPIFFS
        type = "filesystem";
      }

      // NOTE: if updating SPIFFS this would be the place to unmount SPIFFS using SPIFFS.end()
      logln("Start updating " + type);
    })
    .onEnd([]() {
      logln("OTA end");
    })
    .onProgress([](unsigned int progress, unsigned int total) {
      if (millis() - last_ota_time > 2000) {
        logln("OTA progress " + String(progress / (total / 100)) + "%");
        last_ota_time = millis();
      }
    })
    .onError([](ota_error_t error) {
      String errorName;
      if (error == OTA_AUTH_ERROR) { errorName = "Auth Failed"; }
      else if (error == OTA_BEGIN_ERROR) { errorName = "Begin Failed"; }
      else if (error == OTA_CONNECT_ERROR) { errorName = "Connect Failed"; }
      else if (error == OTA_RECEIVE_ERROR) { errorName = "Receive Failed"; }
      else if (error == OTA_END_ERROR) { errorName = "End Failed"; }
      logln("OTA error[" + String(error) + "]: " + errorName);
    });

  // Port defaults to 3232
  ArduinoOTA.setPort(3232);
  // Hostname defaults to esp3232-[MAC]
  ArduinoOTA.setHostname("esp32-lestnica");
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();

  logln("Ready");
  if (wifiOk) { logln("IP address: " + WiFi.localIP().toString()); } else { logln("IP address: none (standalone)"); }
  // --------------------------------- WiFi OTA update part end -----------------------------------

  if (wifiOk) { server.begin(); }

  // initial one time animation
  triggerAnimation(false);

 // ++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++==
  // DHT ------------------------------------------
  Wire.begin(); //Join I2C bus
  ahtOk = aht.begin();
  if (!ahtOk)
  {
    logln("Failed to find AHT10/AHT20 chip, continue without climate sensor");
  }
  else
  {
    logln("AHT10/AHT20 Found!");
    readClimate();
    if (hasClimate)
    {
      logln("Temperature: " + String(cachedTempC, 1) + " deg C");
      logln("Humidity: " + String(cachedHumidity, 1) + " % rH");
    }
  }
}

void loop()
{
  ArduinoOTA.handle();
  handleWifiState();
  handleWebClient();
  readClimate();

  int sensor1 = digitalRead(PIN_SENSOR1);
  bool sensor1Changed = (sensor1 != lastSensor1);
  bool sensor1Rising = (sensor1 == HIGH && lastSensor1 == LOW);
  lastSensor1 = sensor1;
  bool sensorIgnored = (millis() < sensorIgnoreUntil);
  if (sensor1Changed)
  {
    String sensorState = String("sensor 1 ") + (sensor1 == HIGH ? "HIGH" : "LOW");
    if (isAnimationOn) { sensorState += " (anim active)"; }
    else if (isFadeOffActive) { sensorState += " (fadeoff active)"; }
    if (sensorIgnored) { sensorState += " (cooldown)"; }
    logln(sensorState);
  }
  if (sensor1Rising && !sensorIgnored && !isAnimationOn && !isFadeOffActive)
  {
    triggerAnimation(true);
  }

  if (!isAnimationOn && !isFadeOffActive)
  {
    if (lightsOn && millis() - triggeredOn > DEFAULT_TIME_TO_SHINE)
    {
      startFadeOff(isMovingUp);
    }
    else if (!lightsOn)
    {
      triggeredOn = millis();
    }
  }

  if (isAnimationOn && millis() >= nextStepAt)
  {
    lightStep(curIteration, isMovingUp);
    logln("anim step " + String(curIteration) + "/" + String(STEP_COUNT) + " up:" + String(isMovingUp));
    curIteration++;
    nextStepAt = millis() + STEP_INTERVAL_MS;
    if (curIteration >= STEP_COUNT)
    {
      isAnimationOn = false;
      triggeredOn = millis();
      sensorIgnoreUntil = millis() + SENSOR_COOLDOWN_MS;
      logln("anim end, cooldown " + String(SENSOR_COOLDOWN_MS / 1000) + "s");
    }
  }

  if (isFadeOffActive && millis() >= nextFadeOffStepAt)
  {
    lightStep(fadeOffIndex, fadeOffMovingUp);
    logln("fadeoff step " + String(fadeOffIndex) + "/" + String(STEP_COUNT) + " up:" + String(fadeOffMovingUp));
    fadeOffIndex++;
    nextFadeOffStepAt = millis() + STEP_INTERVAL_MS;
    if (fadeOffIndex >= STEP_COUNT)
    {
      isFadeOffActive = false;
      lightsOn = false;
      sensorIgnoreUntil = millis() + SENSOR_COOLDOWN_MS;
      logln("fadeoff end, cooldown " + String(SENSOR_COOLDOWN_MS / 1000) + "s");
    }
  }
}

void triggerAnimation(bool up)
{
  if (isSleepMode) { return; }

  isFadeOffActive = false;
  triggeredOn = millis();
  isAnimationOn = true;
  isMovingUp = up;
  lightsOn = true;
  curIteration = 0;
  nextStepAt = millis();

  logln("anim start, up:" + String(up));
}

void clearAll()
{
  for (int i = 0; i < NUM_LEDS; i++) { leds[i] = CRGB::Black; }
  FastLED.show();
  isAnimationOn = false;
  isFadeOffActive = false;
  lightsOn = false;
  triggeredOn = millis();
}

void startFadeOff(bool up)
{
  logln("fade off, up:" + String(up));
  isFadeOffActive = true;
  fadeOffMovingUp = up;
  fadeOffIndex = 0;
  nextFadeOffStepAt = millis();
  lightsOn = false;
}

void lightStep(uint32_t iteration, bool up)
{
  uint32_t step = up ? iteration : (STEP_COUNT - 1 - iteration);
  if (step >= STEP_COUNT) { return; }

  CRGB color = isFadeOffActive ? CRGB::Black : CRGB::White;
  for (int j = 0; j < LED_STEP_LENGTH; j++)
  {
    leds[step * LED_STEP_LENGTH + j] = color;
  }
  FastLED.show();
}

void handleWifiState()
{
  uint32_t now = millis();
  bool connected = (WiFi.status() == WL_CONNECTED) && (WiFi.localIP() != IPAddress(0, 0, 0, 0));

  if (connected)
  {
    wifiRetryCount = 0;
    wifiReinitPending = false;
    if (!wifiOk)
    {
      wifiOk = true;
      server.begin();
      logln("WiFi connected, IP " + WiFi.localIP().toString());
    }
    lastWifiCheckAt = now;
    return;
  }

  if (wifiOk)
  {
    wifiOk = false;
    logln("WiFi lost, standalone mode");
  }

  uint32_t retryInterval = wifiReinitPending ? 30000 : 5000;
  if (now - lastWifiCheckAt < retryInterval) { return; }
  lastWifiCheckAt = now;

  wifiRetryCount++;
  if (wifiReinitPending)
  {
    logln("WiFi reinit attempt " + String(wifiRetryCount));
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("esp32-lestnica");
    WiFi.setAutoReconnect(true);
    WiFi.disconnect(true);
    delay(100);
    WiFi.begin(ssid, password);
    wifiReinitPending = false;
    return;
  }

  if (wifiRetryCount >= 10)
  {
    wifiReinitPending = true;
    logln("WiFi " + String(wifiRetryCount) + " failed attempts, will reinit");
    return;
  }

  logln("WiFi reconnect attempt " + String(wifiRetryCount));
  WiFi.disconnect();
  WiFi.begin(ssid, password);
}

void readClimate()
{
  if (!ahtOk) { return; }
  if (millis() - lastClimateReadAt < CLIMATE_UPDATE_INTERVAL_MS) { return; }
  lastClimateReadAt = millis();

  sensors_event_t humidity;
  sensors_event_t temp;
  if (!aht.getEvent(&humidity, &temp)) { return; }
  if (isnan(humidity.relative_humidity) || isnan(temp.temperature)) { return; }

  cachedTempC = temp.temperature;
  cachedHumidity = humidity.relative_humidity;
  hasClimate = true;
}

void handleWebClient()
{
  if (!wifiOk) { return; }
  NetworkClient client = server.accept();
  if (!client) { return; }

  // logln("New Client.");

  String requestLine = "";
  String method = "";
  String path = "";
  uint32_t startedAt = millis();
  bool requestCaptured = false;

  while (client.connected())
  {
    if (millis() - startedAt > HTTP_CLIENT_TIMEOUT_MS)
    {
      logln("Client timeout.");
      sendError(client, 408, "Request Timeout");
      break;
    }

    if (!client.available())
    {
      delay(1);
      continue;
    }

    char c = client.read();
    if (c == '\n')
    {
      if (requestLine.length() == 0)
      {
        break;
      }
      if (!requestCaptured)
      {
        int sp1 = requestLine.indexOf(' ');
        int sp2 = requestLine.indexOf(' ', sp1 + 1);
        if (sp1 > 0 && sp2 > sp1)
        {
          method = requestLine.substring(0, sp1);
          path = requestLine.substring(sp1 + 1, sp2);
          int q = path.indexOf('?');
          if (q >= 0) { path = path.substring(0, q); }
          requestCaptured = true;
        }
        requestLine = "";
      }
      else
      {
        requestLine = "";
      }
    }
    else if (c != '\r')
    {
      if (requestLine.length() < 256) { requestLine += c; }
    }
  }

  if (!requestCaptured || method != "GET")
  {
    client.stop();
    // logln("Client Disconnected (no request).");
    return;
  }

  if (path != "/") { logln("GET " + path); }

  if (path == "/")
  {
    sendPage(client);
  }
  else if (path == "/health")
  {
    sendHealth(client);
  }
  else if (path == "/on_go_up")
  {
    clearAll();
    triggerAnimation(true);
    sendRedirect(client);
  }
  else if (path == "/on_go_down")
  {
    clearAll();
    triggerAnimation(false);
    sendRedirect(client);
  }
  else if (path == "/off")
  {
    isAnimationOn = false;
    startFadeOff(true);
    sendRedirect(client);
  }
  else if (path == "/sleep0")
  {
    isSleepMode = false;
    clearAll();
    triggerAnimation(true);
    sendRedirect(client);
  }
  else if (path == "/sleep1")
  {
    isSleepMode = true;
    clearAll();
    sendRedirect(client);
  }
  else if (path == "/top_sensor")
  {
    if (isAnimationOn || isFadeOffActive || lightsOn)
    {
      logln("top sensor ignored, lights on");
    }
    else
    {
      logln("top sensor");
      clearAll();
      triggerAnimation(false);
    }
    sendRedirect(client);
  }
  else
  {
    sendError(client, 404, "Not Found");
  }

  client.flush();
  client.stop();
  // logln("Client Disconnected.");
}

void sendResponse(NetworkClient &client, const char *statusLine, const char *contentType, const String &body, const char *location)
{
  client.println(statusLine);
  client.println("Content-type: " + String(contentType));
  client.println("Content-length: " + String(body.length()));
  client.println("Connection: close");
  if (location != nullptr && strlen(location) > 0)
  {
    client.println("Location: " + String(location));
  }
  client.println("Cache-Control: no-store");
  client.println();
  if (body.length() > 0)
  {
    client.print(body);
  }
}

void sendRedirect(NetworkClient &client)
{
  sendResponse(client, "HTTP/1.1 303 See Other", "text/plain", "", "/");
}

void sendHealth(NetworkClient &client)
{
  String body = "{";
  body += "\"wifi\":" + String(wifiOk ? "true" : "false");
  body += ",\"ip\":\"" + (wifiOk ? WiFi.localIP().toString() : String("")) + "\"";
  body += ",\"sleep\":" + String(isSleepMode ? "true" : "false");
  body += ",\"animation\":" + String(isAnimationOn ? "true" : "false");
  body += ",\"lights\":" + String(lightsOn ? "true" : "false");
  body += ",\"aht\":" + String(ahtOk ? "true" : "false");
  body += ",\"temp\":" + String(hasClimate ? String(cachedTempC, 1) : "null");
  body += ",\"humidity\":" + String(hasClimate ? String(cachedHumidity, 1) : "null");
  body += ",\"uptime_ms\":" + String(millis());
  body += "}";
  sendResponse(client, "HTTP/1.1 200 OK", "application/json", body, nullptr);
}

void sendError(NetworkClient &client, int code, const char *message)
{
  String status = String(code) + " " + message;
  String body = "<html><body><h1>" + String(code) + " " + message + "</h1><p><a href=\"/\">back</a></p></body></html>";
  sendResponse(client, ("HTTP/1.1 " + status).c_str(), "text/html; charset=utf-8", body, nullptr);
}

void sendPage(NetworkClient &client)
{
  client.println("HTTP/1.1 200 OK");
  client.println("Content-type: text/html; charset=utf-8");
  client.println("Connection: close");
  client.println("Cache-Control: no-store");
  client.println();

client.println("<!DOCTYPE html>");
client.println("<html lang=\"ru\">");
client.println("<head><meta charset=\"UTF-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>Лестница</title>");
client.println("<meta http-equiv=\"Cache-Control\" content=\"no-cache, no-store, must-revalidate\">");
client.println("<meta http-equiv=\"Pragma\" content=\"no-cache\">");
client.println("<meta http-equiv=\"Expires\" content=\"0\">");
client.println("<style>body{margin:20px;font-family:Arial,sans-serif;background:#f5f5f5;color:#333}.container{max-width:400px;margin:0 auto}.header{display:flex;justify-content:space-between;align-items:center;margin:20px 0 30px 0;width:100%}.temp{display:flex;align-items:center;gap:5px;font-size:1.5rem;background:#fff;padding:8px 15px;border-radius:30px;box-shadow:0 2px 10px rgba(0,0,0,0.05)}.humidity{display:flex;align-items:center;gap:5px;font-size:1.5rem;background:#fff;padding:8px 15px;border-radius:30px;box-shadow:0 2px 10px rgba(0,0,0,0.05)}h1{font-size:3rem;text-align:center;margin:2rem 0;font-weight:400}.links{display:flex;flex-direction:column;align-items:center;gap:30px}.animation-row{display:flex;flex-direction:row;justify-content:center;gap:20px;flex-wrap:wrap;width:100%}.animation-row a{flex:1;min-width:140px;height:140px;background:#fff;border-radius:20px;text-decoration:none;font-size:4.2rem;box-shadow:0 10px 25px rgba(0,0,0,0.08);transition:all 0.3s;display:flex;align-items:center;justify-content:center}a{display:flex;align-items:center;justify-content:center;width:100%;height:120px;background:#fff;border-radius:20px;text-decoration:none;font-size:5rem;box-shadow:0 10px 25px rgba(0,0,0,0.08);transition:all 0.3s}a:hover,.animation-row a:hover{background:#f8f9ff;transform:scale(1.02);box-shadow:0 15px 30px rgba(0,0,0,0.12)}.mode{font-size:3rem;gap:30px}.stop-container{width:100%;height:120px;background:#fff;border-radius:20px;text-decoration:none;box-shadow:0 10px 25px rgba(0,0,0,0.08);transition:all 0.3s;display:flex;align-items:center;justify-content:center}.stop-container:hover{background:#f8f9ff;transform:scale(1.02);box-shadow:0 15px 30px rgba(0,0,0,0.12)}.stop-sign{width:80px;height:80px;background:#e74c3c;color:white;font-size:1.6rem;font-family:Arial,sans-serif;font-weight:900;letter-spacing:-0.5px;text-transform:uppercase;display:flex;align-items:center;justify-content:center;clip-path:polygon(30% 0%,70% 0%,100% 30%,100% 70%,70% 100%,30% 100%,0% 70%,0% 30%);line-height:1;padding:0 2px;box-sizing:border-box}.stop-container:hover .stop-sign{background:#c0392b}.layout{display:flex;flex-direction:row;gap:30px;align-items:flex-start;justify-content:center;max-width:900px;margin:0 auto;width:100%}.logbox{flex:1;min-width:0;max-width:420px;margin:0}.logtitle{text-align:center;font-weight:400;margin:0 0 1rem 0}.log{height:300px;background:#1e1e1e;color:#d4d4d4;padding:12px;border-radius:10px;font-size:0.75rem;line-height:1.4;overflow-y:auto;text-align:left;white-space:pre-wrap;word-break:break-word;margin:0;width:100%;box-sizing:border-box}@media (max-width:880px){.layout{flex-direction:column;align-items:center}.logbox{max-width:400px}}</style>");
client.println("<script>");
client.println("// Редирект на корневую страницу при загрузке");
client.println("if (window.location.pathname !== '/') {");
client.println("  window.location.replace('/');");
client.println("}");
client.println("</script>");
client.println("</head>");
client.println("<body>");
client.println("<div class=\"layout\">");
client.println("<div class=\"container\" style=\"margin:0\">");

// Верхняя панель с датчиками (динамические значения)
client.println("<div class=\"header\">");
client.print("<div class=\"temp\">🌡️ ");
client.print(hasClimate ? String(cachedTempC, 1) : String("--"));
client.println("°C</div>");
client.print("<div class=\"humidity\">💧 ");
client.print(hasClimate ? String(cachedHumidity, 1) : String("--"));
client.println("%</div>");
client.println("</div>");

client.println("<h1>Лестница</h1>");
client.println("<div class=\"links\">");

// Кнопка режима сна (первая)
if (isSleepMode) {
    client.println("<a href=\"/sleep0\" class=\"mode\">💤&nbsp;&nbsp;&nbsp;→&nbsp;&nbsp;&nbsp;👣</a>");
} else {
    client.println("<a href=\"/sleep1\" class=\"mode\">👣&nbsp;&nbsp;&nbsp;→&nbsp;&nbsp;&nbsp;💤</a>");
}

// Две кнопки анимации в ряд
client.println("<div class=\"animation-row\">");
client.println("<a href=\"/on_go_up\">📽️↑</a>");
client.println("<a href=\"/on_go_down\">📽️↓</a>");
client.println("</div>");

// Кнопка STOP
client.println("<a href=\"/off\" class=\"stop-container\">");
client.println("<div class=\"stop-sign\">STOP</div>");
client.println("</a>");

client.println("</div>"); // закрываем links
client.println("</div>"); // закрываем container

// Журнал (последние записи) справа от основного интерфейса
client.println("<div class=\"logbox\">");
client.println("<h2 class=\"logtitle\">Журнал</h2>");
client.print("<pre class=\"log\">");
client.print(htmlEscape(getLogText()));
client.println("</pre>");
client.println("</div>");
client.println("</div>"); // закрываем layout
client.println("<script>");
client.println("// Предотвращение кеширования страницы");
client.println("if (window.performance && window.performance.navigation.type === 2) {");
client.println("  window.location.reload();");
client.println("}");
client.println("// Добавляем timestamp к URL при загрузке");
client.println("document.addEventListener('DOMContentLoaded', function() {");
client.println("  var links = document.querySelectorAll('a');");
client.println("  var timestamp = new Date().getTime();");
client.println("  links.forEach(function(link) {");
client.println("    var href = link.getAttribute('href');");
client.println("    if (href && !href.includes('?')) {");
client.println("      link.setAttribute('href', href + '?_=' + timestamp);");
client.println("    }");
client.println("  });");
client.println("});");
client.println("// Подгонка высоты журнала под нижнюю грань основного блока");
client.println("function fitLogHeight() {");
client.println("  var container = document.querySelector('.layout > .container');");
client.println("  var log = document.querySelector('.log');");
client.println("  var title = document.querySelector('.logtitle');");
client.println("  if (!container || !log || !title) return;");
client.println("  var ts = window.getComputedStyle(title);");
client.println("  var titleH = title.getBoundingClientRect().height + parseFloat(ts.marginTop) + parseFloat(ts.marginBottom);");
client.println("  var h = container.getBoundingClientRect().height - titleH;");
client.println("  if (h < 100) h = 100;");
client.println("  log.style.height = h + 'px';");
client.println("}");
client.println("window.addEventListener('resize', fitLogHeight);");
client.println("window.addEventListener('load', fitLogHeight);");
client.println("fitLogHeight();");
client.println("</script>");
client.println("</body>");
client.println("</html>");
}