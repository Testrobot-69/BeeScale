// BeeScale - Bienenwaage mit ESP32
// Zugangsdaten stehen in secrets.h (nicht auf GitHub hochladen).

#include <Arduino.h>
#include <Wire.h>
#include <WiFiMulti.h>
#include <WiFiUdp.h>
#include <WiFiClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <InfluxDbClient.h>
#include <InfluxDbCloud.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "HX711.h"
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <BH1750.h>
#include <NTP.h>
#include "secrets.h"

const bool DBGMODE = true;

// ---- Netzwerk ----------------------------------------------
const char* MDNSname = "beescale1";
WebServer server(80);
WiFiMulti wifiMulti;
bool wifiWasConnected = false;
bool servicesStarted = false;

// ---- InfluxDB ----------------------------------------------
#define DEVICE "ESP32"
#define HIVE "1"
#define TZ_INFO "CET-1CEST,M3.5.0,M10.5.0/3"
InfluxDBClient client(INFLUXDB_URL, INFLUXDB_ORG, INFLUXDB_BUCKET, INFLUXDB_TOKEN, InfluxDbCloud2CACert);
Point sensor("Beescale");
Point weather("Weather");

// ---- Sensoren ----------------------------------------------
#define ONE_WIRE_BUS 15
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature sensTempInside(&oneWire);

HX711 loadcell;
const int LOADCELL_DOUT_PIN = 18;
const int LOADCELL_SCK_PIN = 5;
const long LOADCELL_OFFSET = -273421;
const long LOADCELL_DIVIDER = -21038;

#define SEALEVELPRESSURE_HPA (1013.25)
Adafruit_BME280 bme;
bool bmeOk = false;

BH1750 lightMeter;

// Messwerte (NAN bzw. -1 = ungueltig)
double tempInside = NAN;
double stockWeight = NAN;
float bmeTemp = NAN;
float bmePressure = NAN;
float bmeAltitude = NAN;
float bmeHumidity = NAN;
int lux = -1;

// ---- Zeit --------------------------------------------------
WiFiUDP wifiUdp;
NTP ntp(wifiUdp);
String msgDate;
String msgTime;
int h = 0;
int m = 0;
int last_h = -1;
int last_m = -10;  // sorgt dafuer, dass nach dem Start sofort gesendet wird

unsigned long lastWifiCheck = 0;
unsigned long lastTimeCheck = 0;
const unsigned long WIFI_INTERVAL_MS = 10000;
const unsigned long CHECK_INTERVAL_MS = 10000;


// ++++ Setup ++++++++++++++++++++++++++++++++++++++++++++++++++
void setup() {
  Serial.begin(115200);

  pinMode(ONE_WIRE_BUS, INPUT_PULLUP);
  sensTempInside.begin();

  loadcell.begin(LOADCELL_DOUT_PIN, LOADCELL_SCK_PIN);
  loadcell.set_scale(LOADCELL_DIVIDER);
  loadcell.set_offset(LOADCELL_OFFSET);

  Wire.begin();
  bmeOk = bme.begin(0x76);
  if (!bmeOk) Serial.println("BME280 nicht gefunden.");
  if (!lightMeter.begin()) Serial.println("BH1750 nicht gefunden.");

  sensor.addTag("device", DEVICE);
  sensor.addTag("beeHive", HIVE);

  server.on("/", handleRoot);
  server.on("/tempOutside", handleTempOutside);
  server.on("/pressure", handlePressure);
  server.on("/humOutside", handleHumOutside);
  server.on("/brightness", handleBrightness);
  server.onNotFound(handleNotFound);

  wifiMulti.addAP(WIFI_SSID, WIFI_PASSWORD);  // nur einmal!
  checkWiFi();
}


// ++++ Loop +++++++++++++++++++++++++++++++++++++++++++++++++++
void loop() {
  unsigned long now = millis();

  if (now - lastWifiCheck >= WIFI_INTERVAL_MS) {
    lastWifiCheck = now;
    checkWiFi();
  }

  if (!servicesStarted) return;

  server.handleClient();

  if (now - lastTimeCheck >= CHECK_INTERVAL_MS) {
    lastTimeCheck = now;
    getDateTime();
    if (sendDataRequired()) measureAndSend();
  }

  delay(2);
}


// ++++ WLAN ++++++++++++++++++++++++++++++++++++++++++++++++++++
// Blockiert nicht dauerhaft: ein Versuch, danach geht es weiter.
void checkWiFi() {
  if (wifiMulti.run() != WL_CONNECTED) {
    if (DBGMODE) Serial.println("Kein WLAN, neuer Versuch folgt.");
    wifiWasConnected = false;
    return;
  }
  if (wifiWasConnected) return;
  wifiWasConnected = true;

  if (DBGMODE) Serial.printf("Verbunden, IP-Adresse %s\n", WiFi.localIP().toString().c_str());

  MDNS.end();
  if (MDNS.begin(MDNSname) && DBGMODE) Serial.println("MDNS-Responder gestartet.");

  if (!servicesStarted) startServices();
}

void startServices() {
  server.begin();

  ntp.ruleDST("CEST", Last, Sun, Mar, 2, 120);
  ntp.ruleSTD("CET", Last, Sun, Oct, 3, 60);
  ntp.begin();

  timeSync(TZ_INFO, "pool.ntp.org", "time.nis.gov");

  if (DBGMODE) {
    if (client.validateConnection()) {
      Serial.print("Verbunden mit InfluxDB: ");
      Serial.println(client.getServerUrl());
    } else {
      Serial.print("InfluxDB-Verbindung fehlgeschlagen: ");
      Serial.println(client.getLastErrorMessage());
    }
  }
  servicesStarted = true;
}


// ++++ Messen und Senden +++++++++++++++++++++++++++++++++++++++
void measureAndSend() {
  getTempInside();
  getWeight();
  getLight();
  getTempHumPress();

  if (WiFi.status() != WL_CONNECTED) return;

  sendToBeelogger();

  sensor.clearFields();
  if (!isnan(tempInside)) sensor.addField("temperature", tempInside);
  if (!isnan(stockWeight)) sensor.addField("weight", stockWeight);
  writeInflux(sensor);

  weather.clearFields();
  if (!isnan(bmeTemp)) weather.addField("temperatureOUT", bmeTemp);
  if (!isnan(bmeHumidity)) weather.addField("humidityOUT", bmeHumidity);
  if (!isnan(bmePressure)) weather.addField("pressure", bmePressure);
  if (lux >= 0) weather.addField("lightOUT", lux);
  writeInflux(weather);
}

void writeInflux(Point& point) {
  if (!point.hasFields()) return;
  if (DBGMODE) {
    Serial.print("Writing: ");
    Serial.println(client.pointToLineProtocol(point));
  }
  if (!client.writePoint(point) && DBGMODE) {
    Serial.print("InfluxDB write failed: ");
    Serial.println(client.getLastErrorMessage());
  }
}

// Ungueltige Werte werden als leeres Feld uebertragen
String valueOrEmpty(double value, int decimals) {
  if (isnan(value)) return "";
  return String(value, decimals);
}

void sendToBeelogger() {
  String url = String(BEELOGGER_URL) + "?A=1&Z=2&M1_Data=" + msgDate + "_" + msgTime;
  url += "," + valueOrEmpty(tempInside, 2);    // 01 TempIN
  url += "," + valueOrEmpty(bmeTemp, 2);       // 02 TempOUT
  url += ",";                                  // 03 FeuchteIN
  url += "," + valueOrEmpty(bmeHumidity, 0);   // 04 FeuchteOUT
  url += ",";                                  // 05 Licht
  if (lux >= 0) url += String(lux);
  url += "," + valueOrEmpty(stockWeight, 2);   // 06 Gewicht
  url += ",";                                  // 07 VAkku / BienenRein
  url += ",";                                  // 08 VSolar / BienenRaus
  url += ",0";                                 // 09 Service / BienenDiff
  url += ",";                                  // 10 ?
  url += "," + valueOrEmpty(bmePressure, 0);   // 11 Luftdruck (Aux1)
  url += ",";                                  // 12 Aux2
  url += ",";                                  // 13 Aux3
  url += "&Show=1&Passwort=" + String(BEELOGGER_PASSWORD);

  HTTPClient http;
  http.begin(url);
  int code = http.GET();
  if (DBGMODE) {
    Serial.printf("BeeLogger HTTP-Code: %d\n", code);
    if (code > 0) Serial.println(http.getString());
  }
  http.end();
}


// ++++ Sensoren lesen ++++++++++++++++++++++++++++++++++++++++++
void getTempInside() {
  sensTempInside.requestTemperatures();
  double t = sensTempInside.getTempCByIndex(0);
  // -127 = nicht verbunden, 85 = Startwert ohne gueltige Messung
  tempInside = (t == DEVICE_DISCONNECTED_C || t == 85.0) ? NAN : t;
  if (DBGMODE) Serial.printf("DS18B20: %.1f C\n", tempInside);
}

void getWeight() {
  stockWeight = loadcell.wait_ready_timeout(1000) ? loadcell.get_units(25) : NAN;
  if (DBGMODE) Serial.printf("HX711: %.3f kg\n", stockWeight);
}

void getTempHumPress() {
  if (!bmeOk) return;
  bmeTemp = bme.readTemperature();
  bmePressure = bme.readPressure() / 100;
  bmeAltitude = bme.readAltitude(SEALEVELPRESSURE_HPA);
  bmeHumidity = bme.readHumidity();
  if (DBGMODE) {
    Serial.printf("BME280: %.2f C, %.2f hPa, %.1f m, %.1f %%\n",
                  bmeTemp, bmePressure, bmeAltitude, bmeHumidity);
  }
}

void getLight() {
  float value = lightMeter.readLightLevel();  // negativ = Fehler
  lux = value < 0 ? -1 : (int)value;
  if (DBGMODE) Serial.printf("BH1750: %d lx\n", lux);
}


// ++++ Zeit ++++++++++++++++++++++++++++++++++++++++++++++++++++
void getDateTime() {
  ntp.update();
  msgDate = ntp.formattedTime("%Y/%m/%d");
  msgTime = ntp.formattedTime("%H:%M:00");
  h = ntp.hours();
  m = ntp.minutes();
}

// Tagsueber alle 10 Minuten, nachts (22-5 Uhr) einmal pro Stunde
bool sendDataRequired() {
  if (h > 21 || h < 5) {
    if (h == last_h) {
      last_m = 99;
      return false;
    }
  } else if (m / 10 == last_m / 10) {
    return false;
  }
  last_h = h;
  last_m = m;
  return true;
}


// ++++ Webserver +++++++++++++++++++++++++++++++++++++++++++++++
void handleRoot() {
  getTempHumPress();
  String page = "<!DOCTYPE html><html><head><meta charset='utf-8'>"
                "<title>ESP32 Thermometer / Hygrometer</title></head><body>"
                "<canvas data-type='linear-gauge' data-width='200' data-height='500' "
                "data-title='Temperatur' data-units='&#8451;' data-value='";
  page += valueOrEmpty(bmeTemp, 2);
  page += "'></canvas>"
          "<canvas data-type='radial-gauge' data-width='500' data-height='500' "
          "data-title='Luftfeuchtigkeit' data-units='&#37;' data-value='";
  page += valueOrEmpty(bmeHumidity, 0);
  page += "'></canvas>"
          "<script src='https://cdn.jsdelivr.net/npm/canvas-gauges@2.1.7/gauge.min.js'></script>"
          "</body></html>";
  server.send(200, "text/html", page);
}

void handleNotFound() {
  server.send(404, "text/plain", "Pfad " + server.uri() + " wurde nicht gefunden.\n");
}

void handleTempOutside() {
  getTempHumPress();
  server.send(200, "text/plain", "TEMP:" + valueOrEmpty(bmeTemp, 2));
}

void handlePressure() {
  getTempHumPress();
  server.send(200, "text/plain", "PRES:" + valueOrEmpty(bmePressure, 0));
}

void handleHumOutside() {
  getTempHumPress();
  server.send(200, "text/plain", "HUMI:" + valueOrEmpty(bmeHumidity, 0));
}

void handleBrightness() {
  getLight();
  server.send(200, "text/plain", "LUX :" + String(lux));
}
