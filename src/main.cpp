#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WebSocketsServer.h>
#include <ESP8266mDNS.h>
#include <ArduinoOTA.h>
#include <Updater.h>
#include <FS.h>
#include <TFT_eSPI.h>
#include <ArduinoJson.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <time.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BMP280.h>

// ==================== ПИНЫ ====================
#define TFT_BL 12
#define BUZZER_PIN 16
#define BMP280_SDA 4
#define BMP280_SCL 5
#define TFT_CS   15
#define TFT_DC   0
#define TFT_RST  2
#define TFT_SCLK 14
#define TFT_MOSI 13

// ==================== ОБЪЕКТЫ ====================
TFT_eSPI tft = TFT_eSPI();
ESP8266WebServer server(80);
WebSocketsServer webSocket = WebSocketsServer(81);
WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 0, 60000);
Adafruit_BMP280 bmp;

// ==================== НАСТРОЙКИ ====================
struct Settings {
  String background = "";
  uint32_t timeOffset = 0;
  uint8_t font = 4;
  uint16_t posX = 20;
  uint16_t posY = 40;
  bool screenOn = true;
  bool ntpEnabled = true;
  String textColorHex = "FFFFFF";
  String textBgColorHex = "000000";
  bool textBgTransparent = false;
  String displayBgColorHex = "000000";
  uint8_t rotation = 0;
  uint16_t updateInterval = 3000;
  uint8_t brightness = 200;
  uint8_t nightBrightness = 50;
  uint8_t nightStartHour = 22;
  uint8_t nightEndHour = 7;
  bool nightModeEnabled = true;
  bool scheduleEnabled = false;
  String morningBg = "/images/morning.bmp";
  String dayBg = "/images/day.bmp";
  String eveningBg = "/images/evening.bmp";
  String nightBg = "/images/night.bmp";
  uint8_t morningHour = 6;
  uint8_t eveningHour = 18;
  uint8_t nightHour = 22;
  bool showTemperature = true;
  bool showText = true;
} settings;

struct Alarm {
  bool enabled = false;
  uint8_t hour = 8;
  uint8_t minute = 0;
  bool repeat = false;
  bool triggered = false;
} alarm;

struct WiFiSettings {
  String ssid = "";
  String password = "";
  bool useStaticIP = false;
  IPAddress localIP;
  IPAddress gateway;
  IPAddress subnet;
} wifiSettings;

unsigned long lastTimeUpdate = 0;
unsigned long lastBrightnessCheck = 0;
unsigned long lastBgCheck = 0;
bool isOTA = false;

String lastBackground = "";
String lastDisplayBgColorHex = "000000";
uint8_t lastRotation = 0;
bool needRedraw = false;

// ==================== КОНВЕРТЕР HEX в RGB565 ====================
uint16_t hexToRGB565(String hexStr) {
  if (hexStr.length() != 6) return 0;
  uint32_t hexVal = strtol(hexStr.c_str(), NULL, 16);
  uint8_t r = (hexVal >> 16) & 0xFF;
  uint8_t g = (hexVal >> 8) & 0xFF;
  uint8_t b = hexVal & 0xFF;
  return tft.color565(r, g, b);
}

// ==================== ФУНКЦИЯ ВЫВОДА ТЕКСТА С ЗЕРКАЛИРОВАНИЕМ ====================
void drawMirroredText(int x, int y, const char* text, uint16_t color, uint16_t bgColor, bool transparent, uint8_t fontSize, bool mirrorX, bool mirrorY) {
    tft.setFreeFont(nullptr);
    tft.setTextFont(1);
    tft.setTextSize(fontSize);
    uint16_t tw = tft.textWidth(text);
    uint16_t th = tft.fontHeight();

    if (tw == 0 || th == 0) return;

    TFT_eSprite spr = TFT_eSprite(&tft);
    spr.createSprite(tw, th);

    if (transparent) spr.fillSprite(TFT_TRANSPARENT);
    else spr.fillSprite(bgColor);

    spr.setFreeFont(nullptr);
    spr.setTextFont(1);
    spr.setTextSize(fontSize);
    spr.setTextColor(color, transparent ? TFT_TRANSPARENT : bgColor);
    spr.drawString(text, 0, 0);

    uint16_t* lineBuffer = (uint16_t*)malloc(tw * sizeof(uint16_t));
    if (!lineBuffer) { spr.deleteSprite(); return; }

    for (int row = 0; row < th; row++) {
        for (int col = 0; col < tw; col++) {
            lineBuffer[col] = spr.readPixel(col, row);
        }

        int srcRow = mirrorY ? (th - 1 - row) : row;

        uint16_t* outLine = (uint16_t*)malloc(tw * sizeof(uint16_t));
        if (!outLine) {
            free(lineBuffer);
            spr.deleteSprite();
            return;
        }

        for (int col = 0; col < tw; col++) {
            int srcCol = mirrorX ? (tw - 1 - col) : col;
            outLine[col] = spr.readPixel(srcCol, srcRow);
        }

        tft.pushImage(x, y + row, tw, 1, outLine);
        free(outLine);
    }

    free(lineBuffer);
    spr.deleteSprite();
}

// ==================== РАБОТА С ФАЙЛАМИ ====================
bool loadWiFiSettings() {
  if (!SPIFFS.exists("/wifi.json")) return false;
  File file = SPIFFS.open("/wifi.json", "r");
  if (!file) return false;
  StaticJsonDocument<512> doc;
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error) return false;
  wifiSettings.ssid = doc["ssid"] | "";
  wifiSettings.password = doc["password"] | "";
  wifiSettings.useStaticIP = doc["useStaticIP"] | false;
  if (wifiSettings.useStaticIP) {
    wifiSettings.localIP.fromString(doc["localIP"] | "192.168.1.200");
    wifiSettings.gateway.fromString(doc["gateway"] | "192.168.1.1");
    wifiSettings.subnet.fromString(doc["subnet"] | "255.255.255.0");
  }
  return true;
}

void saveWiFiSettings() {
  StaticJsonDocument<512> doc;
  doc["ssid"] = wifiSettings.ssid;
  doc["password"] = wifiSettings.password;
  doc["useStaticIP"] = wifiSettings.useStaticIP;
  if (wifiSettings.useStaticIP) {
    doc["localIP"] = wifiSettings.localIP.toString();
    doc["gateway"] = wifiSettings.gateway.toString();
    doc["subnet"] = wifiSettings.subnet.toString();
  }
  File file = SPIFFS.open("/wifi.json", "w");
  if (!file) return;
  serializeJson(doc, file);
  file.close();
}

bool loadSettings() {
  if (!SPIFFS.exists("/settings.json")) return false;
  File file = SPIFFS.open("/settings.json", "r");
  if (!file) return false;
  StaticJsonDocument<1024> doc;
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error) return false;
  settings.background = doc["background"] | "";
  settings.timeOffset = doc["timeOffset"] | 0;
  settings.font = doc["font"] | 4;
  settings.posX = doc["posX"] | 20;
  settings.posY = doc["posY"] | 40;
  settings.screenOn = doc["screenOn"] | true;
  settings.ntpEnabled = doc["ntpEnabled"] | true;
  settings.textColorHex = doc["textColorHex"] | "FFFFFF";
  settings.textBgColorHex = doc["textBgColorHex"] | "000000";
  settings.textBgTransparent = doc["textBgTransparent"] | false;
  settings.displayBgColorHex = doc["displayBgColorHex"] | "000000";
  settings.rotation = doc["rotation"] | 0;
  settings.updateInterval = doc["updateInterval"] | 3000;
  settings.brightness = doc["brightness"] | 200;
  settings.nightBrightness = doc["nightBrightness"] | 50;
  settings.nightStartHour = doc["nightStartHour"] | 22;
  settings.nightEndHour = doc["nightEndHour"] | 7;
  settings.nightModeEnabled = doc["nightModeEnabled"] | true;
  settings.scheduleEnabled = doc["scheduleEnabled"] | false;
  settings.morningBg = doc["morningBg"] | "/images/morning.bmp";
  settings.dayBg = doc["dayBg"] | "/images/day.bmp";
  settings.eveningBg = doc["eveningBg"] | "/images/evening.bmp";
  settings.nightBg = doc["nightBg"] | "/images/night.bmp";
  settings.morningHour = doc["morningHour"] | 6;
  settings.eveningHour = doc["eveningHour"] | 18;
  settings.nightHour = doc["nightHour"] | 22;
  settings.showTemperature = doc["showTemperature"] | true;
  settings.showText = doc["showText"] | true;
  return true;
}

void saveSettings() {
  StaticJsonDocument<1024> doc;
  doc["background"] = settings.background;
  doc["timeOffset"] = settings.timeOffset;
  doc["font"] = settings.font;
  doc["posX"] = settings.posX;
  doc["posY"] = settings.posY;
  doc["screenOn"] = settings.screenOn;
  doc["ntpEnabled"] = settings.ntpEnabled;
  doc["textColorHex"] = settings.textColorHex;
  doc["textBgColorHex"] = settings.textBgColorHex;
  doc["textBgTransparent"] = settings.textBgTransparent;
  doc["displayBgColorHex"] = settings.displayBgColorHex;
  doc["rotation"] = settings.rotation;
  doc["updateInterval"] = settings.updateInterval;
  doc["brightness"] = settings.brightness;
  doc["nightBrightness"] = settings.nightBrightness;
  doc["nightStartHour"] = settings.nightStartHour;
  doc["nightEndHour"] = settings.nightEndHour;
  doc["nightModeEnabled"] = settings.nightModeEnabled;
  doc["scheduleEnabled"] = settings.scheduleEnabled;
  doc["morningBg"] = settings.morningBg;
  doc["dayBg"] = settings.dayBg;
  doc["eveningBg"] = settings.eveningBg;
  doc["nightBg"] = settings.nightBg;
  doc["morningHour"] = settings.morningHour;
  doc["eveningHour"] = settings.eveningHour;
  doc["nightHour"] = settings.nightHour;
  doc["showTemperature"] = settings.showTemperature;
  doc["showText"] = settings.showText;
  File file = SPIFFS.open("/settings.json", "w");
  if (!file) return;
  serializeJson(doc, file);
  file.close();
}

void loadAlarm() {
  if (!SPIFFS.exists("/alarm.json")) return;
  File file = SPIFFS.open("/alarm.json", "r");
  if (!file) return;
  StaticJsonDocument<256> doc;
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error) return;
  alarm.enabled = doc["enabled"] | false;
  alarm.hour = doc["hour"] | 8;
  alarm.minute = doc["minute"] | 0;
  alarm.repeat = doc["repeat"] | false;
  alarm.triggered = doc["triggered"] | false;
}

void saveAlarm() {
  StaticJsonDocument<256> doc;
  doc["enabled"] = alarm.enabled;
  doc["hour"] = alarm.hour;
  doc["minute"] = alarm.minute;
  doc["repeat"] = alarm.repeat;
  doc["triggered"] = alarm.triggered;
  File file = SPIFFS.open("/alarm.json", "w");
  if (!file) return;
  serializeJson(doc, file);
  file.close();
}

// ==================== BMP-РИДЕР ====================
void drawBmpFromFile(String filename) {
  tft.fillScreen(hexToRGB565(settings.displayBgColorHex));
  if (!SPIFFS.exists(filename)) return;
  
  File bmpFile = SPIFFS.open(filename, "r");
  if (!bmpFile) return;

  uint16_t magic;
  bmpFile.read((uint8_t*)&magic, 2);
  if (magic != 0x4D42) { bmpFile.close(); return; }

  bmpFile.seek(10);
  uint32_t dataOffset;
  bmpFile.read((uint8_t*)&dataOffset, 4);

  bmpFile.seek(18);
  uint32_t width, height;
  bmpFile.read((uint8_t*)&width, 4);
  bmpFile.read((uint8_t*)&height, 4);

  bmpFile.seek(28);
  uint16_t bitsPerPixel;
  bmpFile.read((uint8_t*)&bitsPerPixel, 2);

  if (bitsPerPixel != 24) { bmpFile.close(); return; }

  int rowSize = width * 3;
  int rowPadding = (4 - (rowSize % 4)) % 4;

  uint8_t* srcRow = (uint8_t*)malloc(rowSize);
  uint16_t* lineBuffer = (uint16_t*)malloc(width * sizeof(uint16_t));
  if (!srcRow || !lineBuffer) { bmpFile.close(); return; }

  tft.setAddrWindow(0, 0, width, height);

  for (int y = 0; y < height; y++) {
    bmpFile.read(srcRow, rowSize);
    bmpFile.seek(bmpFile.position() + rowPadding);

    for (int x = 0; x < width; x++) {
      uint8_t b = srcRow[x * 3];
      uint8_t g = srcRow[x * 3 + 1];
      uint8_t r = srcRow[x * 3 + 2];
      lineBuffer[x] = tft.color565(r, g, b);
    }
    tft.pushColors(lineBuffer, width, true);
  }

  free(srcRow);
  free(lineBuffer);
  bmpFile.close();

  tft.setAddrWindow(0, 0, width - 1, height - 1);
}

// ==================== BMP280 ====================
void initBMP280() {
  Wire.begin(BMP280_SDA, BMP280_SCL);
  if (!bmp.begin(0x76)) {
    Serial.println("BMP280 not found!");
  } else {
    bmp.setSampling(Adafruit_BMP280::MODE_NORMAL,
                    Adafruit_BMP280::SAMPLING_X2,
                    Adafruit_BMP280::SAMPLING_X16,
                    Adafruit_BMP280::FILTER_X16,
                    Adafruit_BMP280::STANDBY_MS_500);
  }
}

float getTemperature() { 
  if (!settings.showTemperature) return 0.0;
  return bmp.readTemperature(); 
}
float getPressure() { 
  if (!settings.showTemperature) return 0.0;
  return bmp.readPressure() / 100.0F; 
}

// ==================== ЯРКОСТЬ ====================
void setBrightness(uint8_t value) { analogWrite(TFT_BL, value); }

bool isNightTime() {
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  int hour = timeinfo->tm_hour;
  if (settings.nightStartHour < settings.nightEndHour) {
    return (hour >= settings.nightStartHour && hour < settings.nightEndHour);
  } else {
    return (hour >= settings.nightStartHour || hour < settings.nightEndHour);
  }
}

void updateBrightness() {
  if (!settings.screenOn) {
    setBrightness(0);
    return;
  }
  if (settings.nightModeEnabled && isNightTime()) {
    setBrightness(settings.nightBrightness);
  } else {
    setBrightness(settings.brightness);
  }
}

// ==================== БУДИЛЬНИК ====================
void checkAlarm() {
  if (!alarm.enabled || alarm.triggered) return;
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  if (timeinfo->tm_hour == alarm.hour && timeinfo->tm_min == alarm.minute) {
    for (int i = 0; i < 10; i++) {
      digitalWrite(BUZZER_PIN, HIGH);
      delay(300);
      digitalWrite(BUZZER_PIN, LOW);
      delay(300);
    }
    alarm.triggered = true;
    saveAlarm();
  }
  if (alarm.triggered && !alarm.repeat) {
    alarm.enabled = false;
    saveAlarm();
  }
}

// ==================== СМЕНА ФОНА ====================
void updateBackgroundByTime() {
  if (!settings.scheduleEnabled) return;
  time_t now = time(nullptr);
  struct tm* timeinfo = localtime(&now);
  int hour = timeinfo->tm_hour;
  
  String newBg;
  if (hour >= settings.nightHour || hour < settings.morningHour) {
    newBg = settings.nightBg;
  } else if (hour >= settings.morningHour && hour < settings.eveningHour) {
    newBg = settings.dayBg;
  } else {
    newBg = settings.eveningBg;
  }
  
  if (newBg != settings.background && SPIFFS.exists(newBg)) {
    settings.background = newBg;
    saveSettings();
  }
}

// ==================== НОВАЯ ФУНКЦИЯ ОТРИСОВКИ ТЕКСТА (С ЗЕРКАЛИРОВАНИЕМ ПО Y) ====================
void drawTimeAndData() {
    if (!settings.showText) return;

    time_t now = time(nullptr);
    if (settings.ntpEnabled && WiFi.status() == WL_CONNECTED) {
        now += settings.timeOffset;
    } else {
        now += settings.timeOffset;
    }
    struct tm* timeinfo = localtime(&now);

    char timeStr[20];
    strftime(timeStr, sizeof(timeStr), "%H:%M:%S", timeinfo);
    char dateStr[20];
    strftime(dateStr, sizeof(dateStr), "%d.%m.%Y", timeinfo);

    char tempStr[20] = "";
    char pressStr[20] = "";
    if (settings.showTemperature) {
        float temp = getTemperature();
        float press = getPressure();
        sprintf(tempStr, "%.1f°C", temp);
        sprintf(pressStr, "%.0f hPa", press);
    }

    uint16_t textColor = hexToRGB565(settings.textColorHex);
    uint16_t textBgColor = hexToRGB565(settings.textBgColorHex);
    bool transparent = settings.textBgTransparent;

    // Вычисляем высоту шрифта для отступов
    tft.setFreeFont(nullptr);
    tft.setTextFont(1);
    tft.setTextSize(settings.font);
    int th = tft.fontHeight();

    // Параметры зеркалирования: вариант 3 (mirrorX=false, mirrorY=true)
    const bool mirrorX = false;
    const bool mirrorY = true;

    // Вывод времени
    drawMirroredText(settings.posX, settings.posY, timeStr, textColor, textBgColor, transparent, settings.font, mirrorX, mirrorY);

    // Вывод даты
    int yOffset = settings.posY + th + 4;
    drawMirroredText(settings.posX, yOffset, dateStr, textColor, textBgColor, transparent, settings.font, mirrorX, mirrorY);

    // Вывод температуры и давления
    if (settings.showTemperature) {
        int yOffset2 = yOffset + th + 4;
        drawMirroredText(settings.posX, yOffset2, tempStr, textColor, textBgColor, transparent, settings.font, mirrorX, mirrorY);
        int yOffset3 = yOffset2 + th + 4;
        drawMirroredText(settings.posX, yOffset3, pressStr, textColor, textBgColor, transparent, settings.font, mirrorX, mirrorY);
    }
}

// ==================== ОТРИСОВКА ЭКРАНА ====================
void drawScreen(bool forceRedraw = false) {
  if (!settings.screenOn) {
    tft.fillScreen(TFT_BLACK);
    return;
  }
  
  bool bgChanged = forceRedraw ||
                   settings.background != lastBackground ||
                   settings.displayBgColorHex != lastDisplayBgColorHex ||
                   settings.rotation != lastRotation;
  
  if (bgChanged) {
    drawBmpFromFile(settings.background);
    lastBackground = settings.background;
    lastDisplayBgColorHex = settings.displayBgColorHex;
    lastRotation = settings.rotation;
    needRedraw = false;
  }
  
  drawTimeAndData();
}

// ==================== ВЕБ-СОКЕТ ====================
void handleWebSocketMessage(uint8_t num, uint8_t *payload, size_t length) {
  String message = String((char*)payload).substring(0, length);
  Serial.println("WS: " + message);

  if (message == "get_settings") {
    FSInfo fs_info;
    SPIFFS.info(fs_info);
    String json = "{";
    json += "\"background\":\"" + settings.background + "\",";
    json += "\"font\":" + String(settings.font) + ",";
    json += "\"posX\":" + String(settings.posX) + ",";
    json += "\"posY\":" + String(settings.posY) + ",";
    json += "\"screenOn\":" + String(settings.screenOn ? "true" : "false") + ",";
    json += "\"timeOffset\":" + String(settings.timeOffset) + ",";
    json += "\"ntpEnabled\":" + String(settings.ntpEnabled ? "true" : "false") + ",";
    json += "\"freeHeap\":" + String(ESP.getFreeHeap()) + ",";
    json += "\"sketchSize\":" + String(ESP.getSketchSize()) + ",";
    json += "\"flashSize\":" + String(ESP.getFlashChipSize()) + ",";
    json += "\"textColorHex\":\"" + settings.textColorHex + "\",";
    json += "\"textBgColorHex\":\"" + settings.textBgColorHex + "\",";
    json += "\"textBgTransparent\":" + String(settings.textBgTransparent ? "true" : "false") + ",";
    json += "\"displayBgColorHex\":\"" + settings.displayBgColorHex + "\",";
    json += "\"rotation\":" + String(settings.rotation) + ",";
    json += "\"fsTotal\":" + String(fs_info.totalBytes) + ",";
    json += "\"fsUsed\":" + String(fs_info.usedBytes) + ",";
    json += "\"updateInterval\":" + String(settings.updateInterval) + ",";
    json += "\"brightness\":" + String(settings.brightness) + ",";
    json += "\"nightBrightness\":" + String(settings.nightBrightness) + ",";
    json += "\"nightStartHour\":" + String(settings.nightStartHour) + ",";
    json += "\"nightEndHour\":" + String(settings.nightEndHour) + ",";
    json += "\"nightModeEnabled\":" + String(settings.nightModeEnabled ? "true" : "false") + ",";
    json += "\"scheduleEnabled\":" + String(settings.scheduleEnabled ? "true" : "false") + ",";
    json += "\"morningBg\":\"" + settings.morningBg + "\",";
    json += "\"dayBg\":\"" + settings.dayBg + "\",";
    json += "\"eveningBg\":\"" + settings.eveningBg + "\",";
    json += "\"nightBg\":\"" + settings.nightBg + "\",";
    json += "\"morningHour\":" + String(settings.morningHour) + ",";
    json += "\"eveningHour\":" + String(settings.eveningHour) + ",";
    json += "\"nightHour\":" + String(settings.nightHour) + ",";
    json += "\"showTemperature\":" + String(settings.showTemperature ? "true" : "false") + ",";
    json += "\"showText\":" + String(settings.showText ? "true" : "false") + ",";
    json += "\"alarmEnabled\":" + String(alarm.enabled ? "true" : "false") + ",";
    json += "\"alarmHour\":" + String(alarm.hour) + ",";
    json += "\"alarmMinute\":" + String(alarm.minute) + ",";
    json += "\"alarmRepeat\":" + String(alarm.repeat ? "true" : "false");
    json += "}";
    webSocket.sendTXT(num, json);
    return;
  }

  if (message.startsWith("set_background:")) {
    String name = message.substring(15);
    String path = "/images/" + name;
    if (SPIFFS.exists(path)) {
      settings.background = path;
      saveSettings();
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message.startsWith("delete_image:")) {
    String name = message.substring(13);
    String path = "/images/" + name;
    if (SPIFFS.exists(path)) {
      SPIFFS.remove(path);
      if (settings.background == path) {
        settings.background = "";
        saveSettings();
      }
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message.startsWith("set_time:")) {
    uint32_t ts = message.substring(9).toInt();
    struct timeval tv = { .tv_sec = ts, .tv_usec = 0 };
    settimeofday(&tv, nullptr);
    settings.timeOffset = ts - time(nullptr);
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message.startsWith("set_font:")) {
    uint8_t font = message.substring(9).toInt();
    if (font >= 1 && font <= 8) {
      settings.font = font;
      saveSettings();
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message.startsWith("set_position:")) {
    int comma = message.indexOf(',');
    if (comma > 0) {
      settings.posX = message.substring(13, comma).toInt();
      settings.posY = message.substring(comma + 1).toInt();
      saveSettings();
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message.startsWith("set_colors:")) {
    int comma1 = message.indexOf(',');
    int comma2 = message.indexOf(',', comma1 + 1);
    int comma3 = message.indexOf(',', comma2 + 1);
    if (comma1 > 0 && comma2 > 0 && comma3 > 0) {
      settings.textColorHex = message.substring(11, comma1);
      settings.textBgColorHex = message.substring(comma1 + 1, comma2);
      settings.textBgTransparent = message.substring(comma2 + 1, comma3).toInt() == 1;
      settings.displayBgColorHex = message.substring(comma3 + 1);
      saveSettings();
      needRedraw = true;
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message.startsWith("set_rotation:")) {
    settings.rotation = message.substring(13).toInt();
    saveSettings();
    tft.setRotation(settings.rotation);
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message.startsWith("set_update_interval:")) {
    uint16_t interval = message.substring(20).toInt();
    if (interval >= 100 && interval <= 5000) {
      settings.updateInterval = interval;
      saveSettings();
      webSocket.sendTXT(num, "ok");
    }
    return;
  }

  if (message == "show_text_on") {
    settings.showText = true;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }
  if (message == "show_text_off") {
    settings.showText = false;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message == "screen_on") {
    settings.screenOn = true;
    saveSettings();
    updateBrightness();
    webSocket.sendTXT(num, "ok");
    return;
  }
  if (message == "screen_off") {
    settings.screenOn = false;
    saveSettings();
    setBrightness(0);
    webSocket.sendTXT(num, "ok");
    return;
  }
  if (message == "reset_screen") {
    tft.fillScreen(TFT_BLACK);
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message == "force_redraw") {
    needRedraw = true;
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message == "ntp_on") {
    settings.ntpEnabled = true;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }
  if (message == "ntp_off") {
    settings.ntpEnabled = false;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }

  if (message == "show_temp_on") {
    settings.showTemperature = true;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }
  if (message == "show_temp_off") {
    settings.showTemperature = false;
    saveSettings();
    webSocket.sendTXT(num, "ok");
    return;
  }
}

// ==================== HTTP ====================
void handleRoot() {
  if (SPIFFS.exists("/index.html")) {
    File file = SPIFFS.open("/index.html", "r");
    if (file) {
      server.streamFile(file, "text/html");
      file.close();
      return;
    }
  }
  server.send(200, "text/html", "<h1>Загрузите index.html</h1>");
}

void handleUpload() {
  HTTPUpload &upload = server.upload();
  static File file;
  if (upload.status == UPLOAD_FILE_START) {
    String filename = upload.filename;
    if (filename.endsWith(".bin")) {
      isOTA = true;
      Update.begin(0);
    } else {
      if (!SPIFFS.exists("/images")) SPIFFS.mkdir("/images");
      String path = "/images/" + filename;
      file = SPIFFS.open(path, "w");
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (isOTA) {
      Update.write(upload.buf, upload.currentSize);
    } else if (file) {
      file.write(upload.buf, upload.currentSize);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (isOTA) {
      if (Update.end(true)) {
        server.send(200, "text/plain", "Update OK, restarting...");
        delay(1000);
        ESP.restart();
      } else {
        server.send(500, "text/plain", "Update Failed");
      }
      isOTA = false;
    } else {
      if (file) {
        file.close();
        server.send(200, "text/plain", "Upload OK");
      } else {
        server.send(500, "text/plain", "Upload Error");
      }
    }
  }
}

void handleListImages() {
  String json = "[";
  Dir dir = SPIFFS.openDir("/images");
  bool first = true;
  while (dir.next()) {
    if (!first) json += ",";
    json += "\"" + String(dir.fileName().substring(8)) + "\"";
    first = false;
  }
  json += "]";
  server.send(200, "application/json", json);
}

void handleWiFiSettings() {
  if (server.method() == HTTP_POST) {
    wifiSettings.ssid = server.arg("ssid");
    wifiSettings.password = server.arg("password");
    wifiSettings.useStaticIP = server.arg("useStaticIP") == "on";
    if (wifiSettings.useStaticIP) {
      wifiSettings.localIP.fromString(server.arg("localIP"));
      wifiSettings.gateway.fromString(server.arg("gateway"));
      wifiSettings.subnet.fromString(server.arg("subnet"));
    }
    saveWiFiSettings();
    server.send(200, "text/plain", "WiFi settings saved, restarting...");
    delay(1000);
    ESP.restart();
  } else {
    String html = "<html><body><h2>Настройка Wi-Fi</h2>";
    html += "<form method='POST'>SSID: <input name='ssid' value='" + wifiSettings.ssid + "'><br>";
    html += "Password: <input type='password' name='password' value='" + wifiSettings.password + "'><br>";
    html += "Static IP: <input type='checkbox' name='useStaticIP' " + String(wifiSettings.useStaticIP ? "checked" : "") + "><br>";
    html += "IP: <input name='localIP' value='" + wifiSettings.localIP.toString() + "'><br>";
    html += "Gateway: <input name='gateway' value='" + wifiSettings.gateway.toString() + "'><br>";
    html += "Subnet: <input name='subnet' value='" + wifiSettings.subnet.toString() + "'><br>";
    html += "<input type='submit' value='Сохранить'></form>";
    html += "</body></html>";
    server.send(200, "text/html", html);
  }
}

void handleNotFound() {
  server.send(404, "text/plain", "404");
}

void handleResetWiFi() {
  SPIFFS.remove("/wifi.json");
  server.send(200, "text/plain", "OK");
  delay(1000);
  ESP.restart();
}

// ==================== Wi-Fi ====================
void setupWiFi() {
  loadWiFiSettings();

  if (wifiSettings.ssid.length() > 0) {
    WiFi.mode(WIFI_STA);
    if (wifiSettings.useStaticIP) {
      WiFi.config(wifiSettings.localIP, wifiSettings.gateway, wifiSettings.subnet);
    }
    WiFi.begin(wifiSettings.ssid.c_str(), wifiSettings.password.c_str());

    Serial.print("Connecting to " + wifiSettings.ssid);
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 30) {
      delay(500);
      Serial.print(".");
      attempts++;
    }

    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("\nConnected, IP: " + WiFi.localIP().toString());
      timeClient.begin();
      timeClient.setTimeOffset(0);
      timeClient.update();
      time_t epoch = timeClient.getEpochTime();
      struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
      settimeofday(&tv, nullptr);
      return;
    }
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP("AnimeClock", NULL);
  Serial.println("AP started, IP: " + WiFi.softAPIP().toString());
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(115200);
  Serial.println("=== Anime Clock PRO ===");

  if (!SPIFFS.begin()) {
    SPIFFS.format();
    ESP.restart();
  }

  initBMP280();

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  pinMode(TFT_BL, OUTPUT);
  analogWriteFreq(1000);
  analogWriteRange(255);

  loadSettings();
  loadAlarm();

  pinMode(2, OUTPUT);
  digitalWrite(2, LOW);
  delay(20);
  digitalWrite(2, HIGH);
  delay(150);

  tft.init();
  tft.setRotation(settings.rotation);
  updateBrightness();
  
  lastBackground = settings.background;
  lastDisplayBgColorHex = settings.displayBgColorHex;
  lastRotation = settings.rotation;
  
  drawScreen();
  needRedraw = false;

  setupWiFi();

  if (WiFi.status() == WL_CONNECTED) {
    ArduinoOTA.begin();
  }

  webSocket.begin();
  webSocket.onEvent([](uint8_t num, WStype_t type, uint8_t *payload, size_t length) {
    if (type == WStype_TEXT) {
      handleWebSocketMessage(num, payload, length);
    }
  });

  server.on("/", handleRoot);
  server.on("/images", handleListImages);
  server.on("/upload", HTTP_POST, [](){}, handleUpload);
  server.on("/wifi", handleWiFiSettings);
  server.on("/reset_wifi", HTTP_POST, handleResetWiFi);
  server.onNotFound(handleNotFound);
  server.begin();

  MDNS.begin("animeclock");

  Serial.println("Ready! http://" + (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString()));
}

// ==================== LOOP ====================
void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    ArduinoOTA.handle();
  }

  webSocket.loop();
  server.handleClient();
  MDNS.update();

  if (millis() - lastTimeUpdate >= settings.updateInterval) {
    lastTimeUpdate = millis();

    if (settings.ntpEnabled && WiFi.status() == WL_CONNECTED) {
      timeClient.update();
      time_t epoch = timeClient.getEpochTime();
      struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
      settimeofday(&tv, nullptr);
    }

    drawScreen();
  }

  static unsigned long lastAlarmCheck = 0;
  if (millis() - lastAlarmCheck >= 10000) {
    lastAlarmCheck = millis();
    checkAlarm();
  }

  if (millis() - lastBgCheck >= 3600000) {
    lastBgCheck = millis();
    updateBackgroundByTime();
  }

  if (millis() - lastBrightnessCheck >= 60000) {
    lastBrightnessCheck = millis();
    updateBrightness();
  }

  if (needRedraw) {
    drawScreen(true);
    needRedraw = false;
  }

  yield();
}