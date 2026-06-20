#include <ArduinoJson.h>
#include <DHT.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266WiFi.h>
#include <NTPClient.h>
#include <U8g2lib.h>
#include <WiFiUdp.h>

#include "weather_icons.h"

// ---- Local configuration ----
// Copy config.example.h to config.h and fill in your own values.
#include "config.h"

const char *WEATHER_HOST = "api.seniverse.com";
const int WEATHER_PORT = 80;
String privateKey = WEATHER_API_KEY;
String requireCity = WEATHER_CITY;
String temperatureUnit = "c";

const uint8_t DHT_PIN = D5;
const uint8_t DHT_TYPE = DHT11;
const uint8_t RUN_LED_PIN = LED_BUILTIN;

U8G2_SSD1306_128X64_NONAME_F_HW_I2C display(U8G2_R0, U8X8_PIN_NONE, D1, D2);
DHT dht(DHT_PIN, DHT_TYPE);

struct WeatherInfo;

void drawWeatherIcon(int weatherCode);
bool fetchWeather();
bool parseWeatherPayload(const String &payload);
void calculateWeekFromDate(const String &date);
void drawTimePage();
void drawWeatherPage(const WeatherInfo &weather, const char *title);

enum PageId {
  PAGE_TIME,
  PAGE_WEATHER_TODAY,
  PAGE_WEATHER_TOMORROW,
  PAGE_CODEX,
  PAGE_PRINTER
};

struct WeatherInfo {
  String date = "--";
  String day = "--";
  int dayCode = -1;
  String high = "--";
  String low = "--";
  String humidity = "--";
  bool valid = false;
};

struct CodexAccount {
  String email = "--";
  String plan = "--";
  String hourly = "--";
  String weekly = "--";
  String reset = "--";
  String weeklyReset = "--";
  String credits = "--";
  int hourlyPct = -1;
  int weeklyPct = -1;
  bool valid = false;
};

struct PrinterStatus {
  String status = "--";
  String wifi = "--";
  int progress = -1;
  int remainMin = 0;
  int layer = 0;
  int totalLayer = 0;
  float nozzle = 0.0;
  float nozzleTarget = 0.0;
  float bed = 0.0;
  float bedTarget = 0.0;
  int error = 0;
  String fileName = "--";
  String syncedAt = "--";
  bool online = false;
  bool valid = false;
};

const unsigned long WIFI_RETRY_MS = 5000;
const unsigned long WEATHER_REFRESH_MS = 65UL * 1000UL;
const unsigned long NTP_REFRESH_MS = 30UL * 60UL * 1000UL;
const unsigned long CODEX_REFRESH_MS = 2000;
const unsigned long PRINTER_REFRESH_MS = 3000;
const unsigned long DHT_REFRESH_MS = 2500;
const unsigned long WEATHER_IO_TIMEOUT_MS = 5000;
const unsigned long WEATHER_RETRY_MS = 65UL * 1000UL;
const unsigned long CODEX_IO_TIMEOUT_MS = 1500;
const unsigned long PRINTER_IO_TIMEOUT_MS = 5000;
const unsigned long RUN_LED_BLINK_MS = 500;

WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "ntp.aliyun.com", 60 * 60 * 8, 30 * 60 * 1000);
WeatherInfo todayWeather;
WeatherInfo tomorrowWeather;
WeatherInfo afterTomorrowWeather;
CodexAccount codexAccounts[2];
PrinterStatus printerStatus;

PageId currentPage = PAGE_TIME;
unsigned long pageEnteredAt = 0;
unsigned long lastWifiRetryAt = 0;
unsigned long lastWeatherFetchAt = 0;
unsigned long lastNtpUpdateAt = 0;
unsigned long lastCodexFetchAt = 0;
unsigned long lastPrinterFetchAt = 0;
unsigned long lastDhtReadAt = 0;
unsigned long lastDrawAt = 0;
unsigned long lastRunLedToggleAt = 0;

float dhtTemperatureC = 0.0;
float dhtHumidity = 0.0;
bool dhtValid = false;
bool runLedLit = false;

String lastSyncText = "--";
String statusText = "BOOT";
String weekDay = "--";
String nowTime = "--:--:--";
String weatherStatusText = "WEATHER --";
String dhtStatusText = "DHT --";
String dhtLastReadText = "--";
String printerStatusText = "A1 --";

void drawWeatherIcon(int weatherCode) {
  switch (weatherCode) {
    case 0:
    case 1:
    case 2:
    case 3:
      display.drawXBMP(0, 0, 64, 64, Sunny);
      break;
    case 4:
      display.drawXBMP(0, 0, 64, 64, Cloudy);
      break;
    case 5:
    case 6:
    case 7:
    case 8:
      display.drawXBMP(0, 0, 64, 64, PartlyOrMostlyCloudy);
      break;
    case 9:
      display.drawXBMP(0, 0, 64, 64, Overcast);
      break;
    case 10:
    case 11:
    case 13:
    case 14:
    case 15:
    case 16:
    case 17:
    case 18:
      display.drawXBMP(0, 0, 64, 64, Shower);
      break;
    case 20:
    case 21:
    case 22:
    case 23:
    case 24:
    case 25:
      display.drawXBMP(0, 0, 64, 64, Snow);
      break;
    case 30:
      display.drawXBMP(0, 0, 64, 64, Foggy);
      break;
    case 31:
      display.drawXBMP(0, 0, 64, 64, Haze);
      break;
    default:
      display.drawXBMP(0, 0, 64, 64, unknown);
      break;
  }
}

int parsePercent(const String &text) {
  int percentPos = text.indexOf('%');
  String numeric = percentPos >= 0 ? text.substring(0, percentPos) : text;
  numeric.trim();
  if (numeric.length() == 0) {
    return -1;
  }
  for (unsigned int i = 0; i < numeric.length(); ++i) {
    if (!isDigit(numeric[i])) {
      return -1;
    }
  }
  return constrain(numeric.toInt(), 0, 100);
}

String shortEmail(String email) {
  int atPos = email.indexOf('@');
  if (atPos > 0) {
    email = email.substring(0, atPos);
  }
  if (email.length() > 5) {
    email = email.substring(0, 5);
  }
  return email;
}

String shortTime(String timestamp) {
  if (timestamp.length() >= 5 && timestamp.charAt(2) == ':') {
    return timestamp.substring(0, 5);
  }
  if (timestamp.length() >= 16) {
    return timestamp.substring(11, 16);
  }
  return "--:--";
}

String shortReset(String resetValue) {
  long seconds = resetValue.toInt();
  if (seconds <= 0) {
    return "--";
  }
  long minutes = seconds / 60;
  if (minutes < 60) {
    return String(minutes) + "m";
  }
  long hours = minutes / 60;
  if (hours < 24) {
    return String(hours) + "h" + String(minutes % 60);
  }
  return String(hours / 24) + "d" + String(hours % 24) + "h";
}

String shortFileName(String fileName) {
  fileName.trim();
  if (fileName.length() == 0 || fileName == "--") {
    return "--";
  }
  if (fileName.length() > 7) {
    return fileName.substring(0, 7);
  }
  return fileName;
}

void drawMiniBar(int x, int y, int width, int percent) {
  display.drawFrame(x, y, width, 5);
  if (percent < 0) {
    return;
  }
  int fillWidth = ((width - 2) * percent) / 100;
  if (fillWidth > 0) {
    display.drawBox(x + 1, y + 1, fillWidth, 3);
  }
}

void drawCodexPage() {
  display.clearBuffer();
  display.setFont(u8g2_font_6x10_tr);
  display.setCursor(0, 0);
  display.print(shortEmail(codexAccounts[0].email) + " " + codexAccounts[0].plan);
  display.setCursor(88, 0);
  display.print("R" + shortReset(codexAccounts[0].reset));

  display.setCursor(0, 11);
  display.print("5H");
  display.setCursor(14, 11);
  display.print(codexAccounts[0].hourly);
  drawMiniBar(35, 14, 23, codexAccounts[0].hourlyPct);
  display.setCursor(62, 11);
  display.print("WK");
  display.setCursor(76, 11);
  display.print(codexAccounts[0].weekly);
  drawMiniBar(101, 14, 26, codexAccounts[0].weeklyPct);
  display.drawHLine(0, 22, 128);

  display.setCursor(0, 24);
  display.print(shortEmail(codexAccounts[1].email) + " " + codexAccounts[1].plan);
  display.setCursor(88, 24);
  display.print("R" + shortReset(codexAccounts[1].reset));

  display.setCursor(0, 35);
  display.print("5H");
  display.setCursor(14, 35);
  display.print(codexAccounts[1].hourly);
  drawMiniBar(35, 38, 23, codexAccounts[1].hourlyPct);
  display.setCursor(62, 35);
  display.print("WK");
  display.setCursor(76, 35);
  display.print(codexAccounts[1].weekly);
  drawMiniBar(101, 38, 26, codexAccounts[1].weeklyPct);
  display.drawHLine(0, 47, 128);

  display.setFont(u8g2_font_5x7_tr);
  display.setCursor(0, 53);
  String footerStatus = statusText;
  if (footerStatus == "WIFI...") {
    footerStatus = "WIFI";
  } else if (footerStatus == "NO PROXY") {
    footerStatus = "NOPX";
  } else if (footerStatus.length() > 4) {
    footerStatus = footerStatus.substring(0, 4);
  }
  String footer = footerStatus + " " + shortTime(lastSyncText) + " W" +
                  shortReset(codexAccounts[0].weeklyReset) + "/" +
                  shortReset(codexAccounts[1].weeklyReset) + " C" +
                  codexAccounts[0].credits + "/" + codexAccounts[1].credits;
  display.print(footer);
  display.sendBuffer();
}

void drawPrinterPage() {
  display.clearBuffer();
  display.setFont(u8g2_font_6x10_tr);
  display.setCursor(0, 0);
  display.print("A1 ");
  display.print(printerStatus.online ? printerStatus.status : "OFF");
  display.setCursor(82, 0);
  display.print(printerStatus.wifi);
  display.drawHLine(0, 11, 128);

  if (!printerStatus.online || !printerStatus.valid) {
    display.setFont(u8g2_font_6x12_tr);
    display.setCursor(0, 20);
    display.print(printerStatusText);
    display.setCursor(0, 38);
    display.print("Proxy / printer");
    display.sendBuffer();
    return;
  }

  int nozzle = static_cast<int>(printerStatus.nozzle + 0.5f);
  int nozzleTarget = static_cast<int>(printerStatus.nozzleTarget + 0.5f);
  int bed = static_cast<int>(printerStatus.bed + 0.5f);
  int bedTarget = static_cast<int>(printerStatus.bedTarget + 0.5f);

  display.setCursor(0, 14);
  display.print("N ");
  display.print(nozzle);
  display.print("/");
  display.print(nozzleTarget);
  display.print("C");
  display.setCursor(68, 14);
  display.print("B ");
  display.print(bed);
  display.print("/");
  display.print(bedTarget);
  display.print("C");

  display.setCursor(0, 28);
  display.print("P ");
  display.print(printerStatus.progress);
  display.print("%");
  drawMiniBar(36, 31, 52, printerStatus.progress);
  display.setCursor(94, 28);
  display.print("R");
  display.print(printerStatus.remainMin);
  display.print("m");

  display.setCursor(0, 44);
  display.print("L ");
  display.print(printerStatus.layer);
  display.print("/");
  display.print(printerStatus.totalLayer);
  display.setCursor(80, 44);
  display.print(printerStatusText);
  display.setFont(u8g2_font_5x7_tr);
  display.setCursor(0, 56);
  String detail = "E" + String(printerStatus.error) + " F" +
                  shortFileName(printerStatus.fileName) + " S" +
                  shortTime(printerStatus.syncedAt);
  display.print(detail);
  display.sendBuffer();
}

bool fetchCodexStatus() {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(CODEX_IO_TIMEOUT_MS);
  if (!http.begin(client, CODEX_STATUS_URL)) {
    statusText = "HTTP BEGIN";
    return false;
  }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    if (code == -1) {
      statusText = "NO PROXY";
    } else {
      statusText = String("HTTP ") + String(code);
    }
    http.end();
    return false;
  }

  String body = http.getString();
  http.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err) {
    statusText = "JSON ERR";
    return false;
  }

  const char *syncedAt = doc["synced_at"] | nullptr;
  String proxySyncText = syncedAt ? syncedAt : (doc["updated_at"] | "--");
  lastSyncText = timeClient.isTimeSet() ? nowTime : proxySyncText;
  statusText = doc["state"] | "OK";

  JsonArray accounts = doc["accounts"].as<JsonArray>();
  if (!accounts.isNull() && accounts.size() > 0) {
    JsonObject a0 = accounts[0];
    codexAccounts[0].email = a0["email"] | "--";
    codexAccounts[0].plan = a0["plan"] | "--";
    codexAccounts[0].hourly = a0["hourly"] | "--";
    codexAccounts[0].weekly = a0["weekly"] | "--";
    codexAccounts[0].reset = a0["reset"] | "--";
    codexAccounts[0].weeklyReset = a0["weekly_reset"] | "--";
    codexAccounts[0].credits = a0["credits"] | "--";
    codexAccounts[0].hourlyPct = parsePercent(codexAccounts[0].hourly);
    codexAccounts[0].weeklyPct = parsePercent(codexAccounts[0].weekly);
    codexAccounts[0].valid = true;
  } else {
    codexAccounts[0].email = doc["email"] | "--";
    codexAccounts[0].plan = doc["plan"] | "--";
    codexAccounts[0].hourly = doc["hourly"] | "--";
    codexAccounts[0].weekly = doc["weekly"] | "--";
    codexAccounts[0].reset = doc["reset"] | "--";
    codexAccounts[0].weeklyReset = doc["weekly_reset"] | "--";
    codexAccounts[0].credits = doc["credits"] | "--";
    codexAccounts[0].hourlyPct = parsePercent(codexAccounts[0].hourly);
    codexAccounts[0].weeklyPct = parsePercent(codexAccounts[0].weekly);
    codexAccounts[0].valid = true;
  }

  if (!accounts.isNull() && accounts.size() > 1) {
    JsonObject a1 = accounts[1];
    codexAccounts[1].email = a1["email"] | "--";
    codexAccounts[1].plan = a1["plan"] | "--";
    codexAccounts[1].hourly = a1["hourly"] | "--";
    codexAccounts[1].weekly = a1["weekly"] | "--";
    codexAccounts[1].reset = a1["reset"] | "--";
    codexAccounts[1].weeklyReset = a1["weekly_reset"] | "--";
    codexAccounts[1].credits = a1["credits"] | "--";
    codexAccounts[1].hourlyPct = parsePercent(codexAccounts[1].hourly);
    codexAccounts[1].weeklyPct = parsePercent(codexAccounts[1].weekly);
    codexAccounts[1].valid = true;
  } else {
    codexAccounts[1] = CodexAccount();
  }

  return true;
}

bool fetchPrinterStatus() {
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(PRINTER_IO_TIMEOUT_MS);
  if (!http.begin(client, PRINTER_STATUS_URL)) {
    printerStatusText = "A1 HTTP";
    printerStatus.online = false;
    printerStatus.valid = false;
    return false;
  }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    printerStatusText = code == -1 ? "A1 OFF" : "A1 HTTP";
    printerStatus.online = false;
    printerStatus.valid = false;
    http.end();
    return false;
  }

  String body = http.getString();
  http.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);
  if (err) {
    printerStatusText = "A1 JSON";
    printerStatus.online = false;
    printerStatus.valid = false;
    return false;
  }

  const char *state = doc["state"] | "OK";
  const char *syncedAt = doc["synced_at"] | "--";
  JsonObject printer = doc["printer"].as<JsonObject>();
  bool online = printer["online"] | false;
  if (String(state) == "PRINTER_OFFLINE" || !online) {
    printerStatus = PrinterStatus();
    printerStatusText = "A1 OFF";
    return false;
  }

  printerStatus.status = printer["status"] | "--";
  printerStatus.wifi = printer["wifi"] | "--";
  printerStatus.progress = constrain(printer["progress"] | 0, 0, 100);
  printerStatus.remainMin = printer["remain_min"] | 0;
  printerStatus.layer = printer["layer"] | 0;
  printerStatus.totalLayer = printer["total_layer"] | 0;
  printerStatus.nozzle = printer["nozzle"] | 0.0;
  printerStatus.nozzleTarget = printer["nozzle_target"] | 0.0;
  printerStatus.bed = printer["bed"] | 0.0;
  printerStatus.bedTarget = printer["bed_target"] | 0.0;
  printerStatus.error = printer["error"] | 0;
  printerStatus.fileName = printer["file"] | "--";
  printerStatus.syncedAt = syncedAt;
  printerStatus.online = true;
  printerStatus.valid = true;
  printerStatusText = "A1 OK";
  return true;
}

bool fetchWeather() {
  WiFiClient client;
  client.setTimeout(WEATHER_IO_TIMEOUT_MS);
  String reqRes = "/v3/weather/daily.json?key=" + privateKey +
                  "&location=" + requireCity + "&language=en&unit=" +
                  temperatureUnit + "&start=0&days=3";
  String httpRequest = String("GET ") + reqRes + " HTTP/1.1\r\n" +
                       "Host: " + WEATHER_HOST + "\r\n" +
                       "Connection: close\r\n\r\n";

  if (!client.connect(WEATHER_HOST, WEATHER_PORT)) {
    weatherStatusText = "WEATHER NET";
    return false;
  }

  client.print(httpRequest);
  String statusLine = client.readStringUntil('\n');
  if (!statusLine.startsWith("HTTP/1.1 200")) {
    weatherStatusText = "WEATHER HTTP";
    client.stop();
    return false;
  }

  if (!client.find("\r\n\r\n")) {
    weatherStatusText = "WEATHER HDR";
    client.stop();
    return false;
  }

  String payload = client.readString();
  client.stop();
  return parseWeatherPayload(payload);
}

bool parseWeatherPayload(const String &payload) {
  DynamicJsonDocument doc(3072);
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    weatherStatusText = "WEATHER JSON";
    return false;
  }

  JsonArray daily = doc["results"][0]["daily"].as<JsonArray>();
  if (daily.isNull() || daily.size() < 3) {
    weatherStatusText = "WEATHER DATA";
    return false;
  }

  auto applyWeather = [](JsonObject src, WeatherInfo &dest) {
    dest.date = src["date"].as<String>();
    dest.day = src["text_day"].as<String>();
    dest.dayCode = src["code_day"].as<int>();
    dest.high = src["high"].as<String>();
    dest.low = src["low"].as<String>();
    dest.humidity = src["humidity"].as<String>();
    dest.valid = true;
  };

  todayWeather.valid = false;
  tomorrowWeather.valid = false;
  afterTomorrowWeather.valid = false;
  applyWeather(daily[0].as<JsonObject>(), todayWeather);
  applyWeather(daily[1].as<JsonObject>(), tomorrowWeather);
  applyWeather(daily[2].as<JsonObject>(), afterTomorrowWeather);
  calculateWeekFromDate(todayWeather.date);
  weatherStatusText = "WEATHER OK";
  return true;
}

void calculateWeekFromDate(const String &date) {
  if (date.length() < 10) {
    weekDay = "--";
    return;
  }
  int year = date.substring(0, 4).toInt();
  int month = date.substring(5, 7).toInt();
  int day = date.substring(8, 10).toInt();
  if (month == 1 || month == 2) {
    year--;
    month += 12;
  }
  int c = year / 100;
  int y = year - c * 100;
  int week = y + y / 4 + c / 4 - 2 * c + 26 * (month + 1) / 10 + day - 1;
  while (week < 0) {
    week += 7;
  }
  week %= 7;
  switch (week) {
    case 0: weekDay = "Sunday"; break;
    case 1: weekDay = "Monday"; break;
    case 2: weekDay = "Tuesday"; break;
    case 3: weekDay = "Wednesday"; break;
    case 4: weekDay = "Thursday"; break;
    case 5: weekDay = "Friday"; break;
    case 6: weekDay = "Saturday"; break;
  }
}

unsigned long pageDurationMs(PageId page) {
  switch (page) {
    case PAGE_TIME:
      return 5000;
    case PAGE_WEATHER_TODAY:
      return 3000;
    case PAGE_WEATHER_TOMORROW:
      return 3000;
    case PAGE_CODEX:
      return 8000;
    case PAGE_PRINTER:
      return 5000;
  }
  return 3000;
}

void ensureWifiConnected(unsigned long nowMs) {
  if (WiFi.status() == WL_CONNECTED) {
    if (statusText == "WIFI...") {
      statusText = "WIFI OK";
    }
    return;
  }
  statusText = "WIFI...";
  if (lastWifiRetryAt == 0 || nowMs - lastWifiRetryAt >= WIFI_RETRY_MS) {
    lastWifiRetryAt = nowMs;
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

void connectWifiBlocking() {
  display.clearBuffer();
  display.setFont(u8g2_font_6x12_tr);
  display.drawStr(0, 12, "Connecting WiFi");
  display.sendBuffer();

  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  int dots = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    yield();
    display.setCursor((dots % 20) * 6, 30);
    display.print(".");
    display.sendBuffer();
    dots++;
  }

  statusText = "WIFI OK";
  display.clearBuffer();
  display.setCursor(0, 0);
  display.print("WiFi OK");
  display.setCursor(0, 18);
  display.print(WiFi.localIP());
  display.sendBuffer();
  delay(800);
}

void updateTimeCache(unsigned long nowMs) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  if (!timeClient.isTimeSet()) {
    timeClient.begin();
    timeClient.update();
  }
  if (lastNtpUpdateAt == 0 || nowMs - lastNtpUpdateAt >= 1000) {
    lastNtpUpdateAt = nowMs;
    timeClient.update();
    nowTime = timeClient.getFormattedTime();
  }
}

void updateWeatherCache(unsigned long nowMs) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  unsigned long refreshInterval = todayWeather.valid ? WEATHER_REFRESH_MS : WEATHER_RETRY_MS;
  if (lastWeatherFetchAt != 0 && nowMs - lastWeatherFetchAt < refreshInterval) {
    return;
  }
  lastWeatherFetchAt = nowMs;
  fetchWeather();
}

void updateCodexCache(unsigned long nowMs) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  if (lastCodexFetchAt == 0 || nowMs - lastCodexFetchAt >= CODEX_REFRESH_MS) {
    lastCodexFetchAt = nowMs;
    fetchCodexStatus();
  }
}

void updatePrinterCache(unsigned long nowMs) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }
  if (lastPrinterFetchAt == 0 || nowMs - lastPrinterFetchAt >= PRINTER_REFRESH_MS) {
    lastPrinterFetchAt = nowMs;
    fetchPrinterStatus();
  }
}

void updateDhtCache(unsigned long nowMs) {
  if (lastDhtReadAt != 0 && nowMs - lastDhtReadAt < DHT_REFRESH_MS) {
    return;
  }
  lastDhtReadAt = nowMs;

  float humidity = dht.readHumidity();
  float temperature = dht.readTemperature();
  if (isnan(humidity) || isnan(temperature)) {
    dhtStatusText = "DHT ERR";
    Serial.println("DHT ERR");
    return;
  }

  dhtHumidity = humidity;
  dhtTemperatureC = temperature;
  dhtValid = true;
  dhtStatusText = "DHT OK";
  dhtLastReadText = timeClient.isTimeSet() ? nowTime : String(nowMs / 1000) + "s";

  Serial.print("DHT OK T=");
  Serial.print(dhtTemperatureC, 1);
  Serial.print("C H=");
  Serial.print(dhtHumidity, 1);
  Serial.println("%");
}

void rotatePageIfNeeded(unsigned long nowMs) {
  const int pageCount = 5;
  if (pageEnteredAt == 0) {
    pageEnteredAt = nowMs;
    return;
  }
  if (nowMs - pageEnteredAt < pageDurationMs(currentPage)) {
    return;
  }
  currentPage = static_cast<PageId>((static_cast<int>(currentPage) + 1) % pageCount);
  pageEnteredAt = nowMs;
  lastDrawAt = 0;
}

void drawTimePage() {
  if (timeClient.isTimeSet()) {
    nowTime = timeClient.getFormattedTime();
  }
  String clockText = shortTime(nowTime);
  int temperature = static_cast<int>(dhtTemperatureC + 0.5f);
  int humidity = static_cast<int>(dhtHumidity + 0.5f);

  display.clearBuffer();
  display.setFont(u8g2_font_6x12_tr);
  display.setCursor(0, 0);
  display.print(weekDay);
  display.setCursor(96, 0);
  display.print(requireCity);
  display.drawHLine(0, 13, 128);

  display.setCursor(0, 17);
  display.print(todayWeather.valid ? todayWeather.date : "--");

  display.drawVLine(82, 18, 42);

  display.setFont(u8g2_font_crox2h_tf);
  display.setCursor((temperature >= 100 || temperature <= -10) ? 86 : 92, 20);
  if (dhtValid) {
    display.print(temperature);
  } else {
    display.print("--");
  }
  display.setCursor(114, 20);
  display.print("C");

  display.setFont(u8g2_font_crox2h_tf);
  display.setCursor(humidity >= 100 ? 86 : 92, 42);
  if (dhtValid) {
    display.print(humidity);
  } else {
    display.print("--");
  }
  display.setCursor(114, 42);
  display.print("%");

  display.setFont(u8g2_font_logisoso24_tn);
  display.setCursor(0, 35);
  display.print(clockText);
  display.sendBuffer();
}

void drawWeatherPage(const WeatherInfo &weather, const char *title) {
  display.clearBuffer();
  if (weather.valid) {
    drawWeatherIcon(weather.dayCode);
    display.setFont(u8g2_font_crox2h_tf);
    display.setCursor(65, 0);
    display.print(weather.date.substring(5, 10));
    display.setCursor(65, 16);
    display.print(weather.day);
    display.setCursor(65, 32);
    display.print("T:" + weather.low + "~" + weather.high + "C");
    display.setCursor(65, 48);
    display.print("H:" + weather.humidity + "%");
  } else {
    display.setFont(u8g2_font_6x12_tr);
    display.drawStr(0, 12, title);
    display.drawStr(0, 30, "WEATHER --");
    display.drawStr(0, 48, weatherStatusText.c_str());
  }
  display.sendBuffer();
}

void drawCurrentPage(unsigned long nowMs) {
  unsigned long drawInterval = currentPage == PAGE_TIME ? 5000 : 250;
  if (currentPage == PAGE_CODEX || currentPage == PAGE_PRINTER) {
    drawInterval = 1000;
  }
  if (lastDrawAt != 0 && nowMs - lastDrawAt < drawInterval) {
    return;
  }
  lastDrawAt = nowMs;

  switch (currentPage) {
    case PAGE_TIME:
      drawTimePage();
      break;
    case PAGE_WEATHER_TODAY:
      drawWeatherPage(todayWeather, "TODAY");
      break;
    case PAGE_WEATHER_TOMORROW:
      drawWeatherPage(tomorrowWeather, "TOMORROW");
      break;
    case PAGE_CODEX:
      drawCodexPage();
      break;
    case PAGE_PRINTER:
      drawPrinterPage();
      break;
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("BOOT");
  pinMode(RUN_LED_PIN, OUTPUT);
  digitalWrite(RUN_LED_PIN, HIGH);
  dht.begin();

  display.begin();
  display.enableUTF8Print();
  display.setFontPosTop();
  display.clearBuffer();
  display.setFont(u8g2_font_6x12_tr);
  display.drawStr(0, 12, "Starting...");
  display.sendBuffer();

  connectWifiBlocking();
  timeClient.begin();
  timeClient.update();
  nowTime = timeClient.getFormattedTime();
  fetchCodexStatus();
  fetchPrinterStatus();
  fetchWeather();
}

void loop() {
  unsigned long nowMs = millis();

  if (lastRunLedToggleAt == 0 || nowMs - lastRunLedToggleAt >= RUN_LED_BLINK_MS) {
    lastRunLedToggleAt = nowMs;
    runLedLit = !runLedLit;
    digitalWrite(RUN_LED_PIN, runLedLit ? LOW : HIGH);
  }

  ensureWifiConnected(nowMs);
  updateTimeCache(nowMs);
  updateDhtCache(nowMs);
  rotatePageIfNeeded(nowMs);
  drawCurrentPage(nowMs);
  if (currentPage != PAGE_TIME) {
    updateCodexCache(nowMs);
    updatePrinterCache(nowMs);
    updateWeatherCache(nowMs);
  }
}
