#include <pgmspace.h>
#include "secrets.h"

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>

#include "DHT.h"
#include <OneWire.h>
#include <DallasTemperature.h>

#include <math.h>
#include <time.h>

// ==========================================
// AWS IOT CORE
// ==========================================

#define AWS_PUBLISH_TOPIC "esp32/pub"

WiFiClientSecure secureClient;
PubSubClient mqttClient(secureClient);

const unsigned long PUBLISH_INTERVAL = 5000;
const unsigned long RECONNECT_INTERVAL = 5000;

unsigned long lastPublish = 0;
unsigned long lastReconnect = 0;

String scenario = "baseline";

// ==========================================
// SENSOR PINS
// ==========================================

#define TRIG_PIN 5
#define ECHO_PIN 18

#define DHTPIN 27
#define DHTTYPE DHT22

#define ONE_WIRE_BUS 25

#define PH_PIN 34
#define TDS_PIN 35

#define TDS_RELAY 26
#define PH_RELAY 32

// ==========================================
// NEW: LED ACTUATOR PINS AND SETTINGS
// ==========================================

#define GREEN_LED 19
#define YELLOW_LED 21
#define RED_LED 22

// Thresholds
const float PH_LED_MIN = 5.5f;
const float PH_LED_MAX = 6.5f;
const float TDS_LED_MAX = 1200.0f;
const float WATER_TEMP_LED_MAX = 30.0f;

// Remember valid pH and TDS measurements
// during alternating relay operation.
const unsigned long LED_DATA_TIMEOUT = 60000UL;

float lastValidPHForLED = NAN;
float lastValidTDSForLED = NAN;

unsigned long lastValidPHTime = 0;
unsigned long lastValidTDSTime = 0;

bool haveValidPHForLED = false;
bool haveValidTDSForLED = false;

// ==========================================
// SENSOR OBJECTS
// ==========================================

DHT dht(DHTPIN, DHTTYPE);

OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature ds18b20(&oneWire);

// ==========================================
// CALIBRATION
// ==========================================

const float DIVIDER_RATIO = 1.5f;
const float PH7_VOLTAGE = 2.5f;
const float PH_SLOPE = -0.18f;
const float TDS_FACTOR = 0.5f;

// ==========================================
// SAMPLING INTERVALS
// ==========================================

const unsigned long DHT22_INTERVAL = 2000;
const unsigned long HC_SR04_INTERVAL = 1000;
const unsigned long DS18B20_INTERVAL = 2000;

const unsigned long PH_INTERVAL = 2000;
const unsigned long TDS_INTERVAL = 2000;

// ==========================================
// RELAY TIMING
// ==========================================

// 20-second cycle:
//
// 0-7 sec:   TDS active
// 7-8 sec:   Both OFF
// 8-19 sec:  pH active
// 19-20 sec: Both OFF

const unsigned long TDM_CYCLE = 20000;

const unsigned long TDS_END = 7000;
const unsigned long REST1_END = 8000;
const unsigned long PH_END = 19000;

const unsigned long TDS_SETTLE = 1000;
const unsigned long PH_SETTLE = 3000;

enum SensorPhase {
  TDS_PHASE,
  REST1_PHASE,
  PH_PHASE,
  REST2_PHASE
};

SensorPhase currentPhase = REST2_PHASE;

unsigned long cycleStart = 0;
unsigned long phaseStart = 0;

// ==========================================
// SENSOR DATA
// ==========================================

struct SensorData {

  float airTemperature = NAN;
  float humidity = NAN;

  float distance_cm = NAN;

  float waterTemperature = NAN;

  float phValue = NAN;
  float phVoltage = NAN;

  float tdsValue = NAN;
  float tdsVoltage = NAN;

  bool dhtValid = false;
  bool distanceValid = false;
  bool waterTempValid = false;

  bool phValid = false;
  bool tdsValid = false;

} sensorData;

// ==========================================
// TIMERS
// ==========================================

unsigned long lastDHT22 = 0;
unsigned long lastHC_SR04 = 0;
unsigned long lastDS18B20 = 0;
unsigned long lastDSDiagnostic = 0;

uint32_t dsFailures = 0;

float dhtTimeMs = 0;
float hcTimeMs = 0;
float dsTimeMs = 0;
float phTimeMs = 0;
float tdsTimeMs = 0;

unsigned long lastPH = 0;
unsigned long lastTDS = 0;

// ==========================================
// SENSOR PHASE NAME
// ==========================================

const char* phaseName() {

  switch (currentPhase) {

    case TDS_PHASE:
      return "TDS";

    case PH_PHASE:
      return "PH";

    case REST1_PHASE:
      return "REST1";

    default:
      return "REST2";
  }
}

// ==========================================
// RELAY CONTROL
// ==========================================

// Active-LOW relay with NC contacts.
// Preserves your teammate's tested wiring.
//
// HIGH = Sensor powered
// LOW  = Sensor disconnected

void setSensorPower(bool tdsOn, bool phOn) {

  digitalWrite(TDS_RELAY, LOW);
  digitalWrite(PH_RELAY, LOW);

  if (tdsOn && !phOn) {

    digitalWrite(TDS_RELAY, HIGH);

  } else if (phOn && !tdsOn) {

    digitalWrite(PH_RELAY, HIGH);
  }
}

// ==========================================
// RELAY SWITCHING
// ==========================================

void updateRelaySwitching(unsigned long now) {

  unsigned long elapsed =
      (now - cycleStart) % TDM_CYCLE;

  SensorPhase nextPhase =
      elapsed < TDS_END ? TDS_PHASE :
      elapsed < REST1_END ? REST1_PHASE :
      elapsed < PH_END ? PH_PHASE :
      REST2_PHASE;

  if (nextPhase == currentPhase) {
    return;
  }

  currentPhase = nextPhase;
  phaseStart = now;

  // Clear outdated pH and TDS readings
  sensorData.phValid = false;
  sensorData.tdsValid = false;

  sensorData.phValue = NAN;
  sensorData.phVoltage = NAN;

  sensorData.tdsValue = NAN;
  sensorData.tdsVoltage = NAN;

  setSensorPower(
      currentPhase == TDS_PHASE,
      currentPhase == PH_PHASE
  );

  Serial.print("[RELAY] Active phase: ");
  Serial.println(phaseName());
}

// ==========================================
// DHT22
// ==========================================

void readDHT22() {

  float t = dht.readTemperature();
  float h = dht.readHumidity();

  sensorData.dhtValid =
      isfinite(t) && isfinite(h);

  if (sensorData.dhtValid) {

    sensorData.airTemperature = t;
    sensorData.humidity = h;

  } else {

    sensorData.airTemperature = NAN;
    sensorData.humidity = NAN;
  }
}

// ==========================================
// HC-SR04
// ==========================================

void readHCSR04() {

  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);

  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  unsigned long duration =
      pulseIn(ECHO_PIN, HIGH, 30000);

  sensorData.distanceValid = duration > 0;

  sensorData.distance_cm =
      duration
      ? duration * 0.0343f / 2.0f
      : NAN;
}

// ==========================================
// DS18B20
// ==========================================

void readDS18B20() {

  // Blocking 12-bit conversion.
  // Takes up to 750 ms.
  ds18b20.setWaitForConversion(true);
  ds18b20.requestTemperatures();

  float t = ds18b20.getTempCByIndex(0);

  bool valid = isfinite(t) &&
               t != DEVICE_DISCONNECTED_C &&
               t >= -55.0f &&
               t <= 125.0f &&
               t != 85.0f;

  sensorData.waterTempValid = valid;

  sensorData.waterTemperature =
      valid ? t : NAN;

  if (!valid) {

    dsFailures++;

    if (millis() - lastDSDiagnostic >= 10000UL) {

      lastDSDiagnostic = millis();

      Serial.print("[DS18B20] Invalid reading: ");
      Serial.print(t);

      Serial.print(" C | detected devices: ");
      Serial.print(ds18b20.getDeviceCount());

      Serial.print(" | failures: ");
      Serial.println(dsFailures);

      // Refresh bus discovery
      ds18b20.begin();
      ds18b20.setResolution(12);
    }
  }
}

// ==========================================
// PH SENSOR
// ==========================================

void readPH() {

  float total = 0;

  for (int i = 0; i < 30; i++) {

    total +=
        analogReadMilliVolts(PH_PIN)
        / 1000.0f;

    delay(10);
  }

  float voltage =
      (total / 30.0f) * DIVIDER_RATIO;

  float ph =
      7.0f +
      (voltage - PH7_VOLTAGE)
      / PH_SLOPE;

  sensorData.phValid =
      isfinite(ph) &&
      ph >= 0 &&
      ph <= 14;

  sensorData.phVoltage =
      sensorData.phValid ? voltage : NAN;

  sensorData.phValue =
      sensorData.phValid ? ph : NAN;

  // NEW: Save last valid pH for LED actuator
  if (sensorData.phValid) {

    lastValidPHForLED = sensorData.phValue;
    lastValidPHTime = millis();
    haveValidPHForLED = true;
  }
}

// ==========================================
// TDS SENSOR
// ==========================================

void readTDS() {

  float total = 0;

  for (int i = 0; i < 30; i++) {

    total +=
        analogReadMilliVolts(TDS_PIN)
        / 1000.0f;

    delay(10);
  }

  float voltage = total / 30.0f;

  float temp =
      sensorData.waterTempValid
      ? sensorData.waterTemperature
      : 25.0f;

  float compensated =
      voltage /
      (1.0f + 0.02f * (temp - 25.0f));

  float ppm =
      (
        133.42f * powf(compensated, 3)
        - 255.86f * powf(compensated, 2)
        + 857.39f * compensated
      ) * TDS_FACTOR;

  sensorData.tdsValid =
      isfinite(ppm) &&
      ppm >= 0;

  sensorData.tdsVoltage =
      sensorData.tdsValid
      ? voltage
      : NAN;

  sensorData.tdsValue =
      sensorData.tdsValid
      ? ppm
      : NAN;

  // NEW: Save last valid TDS for LED actuator
  if (sensorData.tdsValid) {

    lastValidTDSForLED = sensorData.tdsValue;
    lastValidTDSTime = millis();
    haveValidTDSForLED = true;
  }
}

// ==========================================
// NEW: LED ACTUATOR CONTROL
// ==========================================

void updateLEDActuators(unsigned long now) {

  // Is the previous pH reading still recent?
  bool phFresh =
      haveValidPHForLED &&
      (now - lastValidPHTime <= LED_DATA_TIMEOUT);

  // Is the previous TDS reading still recent?
  bool tdsFresh =
      haveValidTDSForLED &&
      (now - lastValidTDSTime <= LED_DATA_TIMEOUT);

  // Green LED: abnormal pH
  bool greenOn =
      phFresh &&
      (lastValidPHForLED < PH_LED_MIN ||
       lastValidPHForLED > PH_LED_MAX);

  // Yellow LED: high TDS
  bool yellowOn =
      tdsFresh &&
      (lastValidTDSForLED > TDS_LED_MAX);

  // Red LED: high water temperature
  bool redOn =
      sensorData.waterTempValid &&
      isfinite(sensorData.waterTemperature) &&
      (sensorData.waterTemperature >
       WATER_TEMP_LED_MAX);

  digitalWrite(
      GREEN_LED,
      greenOn ? HIGH : LOW
  );

  digitalWrite(
      YELLOW_LED,
      yellowOn ? HIGH : LOW
  );

  digitalWrite(
      RED_LED,
      redOn ? HIGH : LOW
  );

  // Print only when actuator states change.
  static bool prevGreen = false;
  static bool prevYellow = false;
  static bool prevRed = false;

  if (greenOn != prevGreen ||
      yellowOn != prevYellow ||
      redOn != prevRed) {

    Serial.print("[LEDS] pH/green=");
    Serial.print(greenOn ? "ON" : "OFF");

    Serial.print(" | TDS/yellow=");
    Serial.print(yellowOn ? "ON" : "OFF");

    Serial.print(" | WaterTemp/red=");
    Serial.println(redOn ? "ON" : "OFF");

    prevGreen = greenOn;
    prevYellow = yellowOn;
    prevRed = redOn;
  }
}

// ==========================================
// JSON HELPER
// ==========================================

// Converts invalid readings into JSON null.

String jsonNumber(
    float value,
    bool valid,
    int decimals = 3
) {

  if (!valid || !isfinite(value)) {
    return "null";
  }

  return String(value, decimals);
}

// ==========================================
// CREATE FORMATTED JSON
// ==========================================

// This function works WITHOUT Wi-Fi.

String createJSONPayload() {

  String json;
  json.reserve(768);

  json += "{\n";

  json += "  \"node_id\": \"";
  json += THINGNAME;
  json += "\",\n";

  json += "  \"scenario\": \"";
  json += scenario;
  json += "\",\n";

  json += "  \"air_temperature_c\": ";
  json += jsonNumber(
      sensorData.airTemperature,
      sensorData.dhtValid
  );
  json += ",\n";

  json += "  \"humidity_percent\": ";
  json += jsonNumber(
      sensorData.humidity,
      sensorData.dhtValid
  );
  json += ",\n";

  json += "  \"water_temperature_c\": ";
  json += jsonNumber(
      sensorData.waterTemperature,
      sensorData.waterTempValid
  );
  json += ",\n";

  json += "  \"reservoir_distance_cm\": ";
  json += jsonNumber(
      sensorData.distance_cm,
      sensorData.distanceValid
  );
  json += ",\n";

  json += "  \"ph_value\": ";
  json += jsonNumber(
      sensorData.phValue,
      sensorData.phValid
  );
  json += ",\n";

  json += "  \"ph_voltage_v\": ";
  json += jsonNumber(
      sensorData.phVoltage,
      sensorData.phValid
  );
  json += ",\n";

  json += "  \"tds_ppm\": ";
  json += jsonNumber(
      sensorData.tdsValue,
      sensorData.tdsValid
  );
  json += ",\n";

  json += "  \"tds_voltage_v\": ";
  json += jsonNumber(
      sensorData.tdsVoltage,
      sensorData.tdsValid
  );
  json += ",\n";

  json += "  \"active_phase\": \"";
  json += phaseName();
  json += "\",\n";

  json += "  \"esp32_uptime_ms\": ";
  json += String(millis());
  json += "\n";

  json += "}";

  return json;
}

// ==========================================
// WIFI INITIALIZATION
// ==========================================

void connectWiFi() {

  WiFi.mode(WIFI_STA);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.println("[WIFI] Connection requested");
}

// ==========================================
// AWS CONNECTION
// ==========================================

void connectAWS() {

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  if (mqttClient.connected()) {
    return;
  }

  // TLS requires correct system time.

  if (time(nullptr) < 1700000000) {

    Serial.println("[AWS] Waiting for NTP...");
    return;
  }

  Serial.println("[AWS] Connecting...");

  if (mqttClient.connect(THINGNAME)) {

    Serial.println("[AWS] Connected");

  } else {

    Serial.print("[AWS] MQTT error: ");
    Serial.println(mqttClient.state());
  }
}

// ==========================================
// MAINTAIN CONNECTION
// ==========================================

void maintainConnection(unsigned long now) {

  if (WiFi.status() != WL_CONNECTED) {

    if (now - lastReconnect >= RECONNECT_INTERVAL) {

      lastReconnect = now;

      Serial.println("[WIFI] Reconnecting...");
      WiFi.reconnect();
    }

    return;
  }

  if (!mqttClient.connected()) {

    if (now - lastReconnect >= RECONNECT_INTERVAL) {

      lastReconnect = now;
      connectAWS();
    }
  }

  if (mqttClient.connected()) {
    mqttClient.loop();
  }
}

// ==========================================
// PRINT JSON AND SEND TO AWS
// ==========================================

// JSON is ALWAYS printed, even without Wi-Fi.

void outputSensorJSON() {

  String payload = createJSONPayload();

  Serial.println();
  Serial.println("========== SENSOR JSON ==========");
  Serial.println(payload);
  Serial.println("=================================");

  if (WiFi.status() != WL_CONNECTED) {

    Serial.println(
        "[AWS] OFFLINE - Wi-Fi unavailable"
    );

    return;
  }

  if (!mqttClient.connected()) {

    Serial.println(
        "[AWS] OFFLINE - MQTT not connected"
    );

    return;
  }

  bool success = mqttClient.publish(
      AWS_PUBLISH_TOPIC,
      payload.c_str()
  );

  if (success) {

    Serial.println("[AWS] Publish successful");

  } else {

    Serial.println("[AWS] Publish failed");
  }
}

// ==========================================
// CSV OUTPUT
// ==========================================

void csvNumber(
    float v,
    bool valid,
    int decimals = 2
) {
  if (valid && isfinite(v)) {
    Serial.print(v, decimals);
  }
}

void outputCSV() {

  Serial.print("CSV,");
  Serial.print(millis());
  Serial.print(',');

  Serial.print(phaseName());
  Serial.print(',');

  csvNumber(
      sensorData.airTemperature,
      sensorData.dhtValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.humidity,
      sensorData.dhtValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.waterTemperature,
      sensorData.waterTempValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.distance_cm,
      sensorData.distanceValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.phValue,
      sensorData.phValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.phVoltage,
      sensorData.phValid,
      3
  );
  Serial.print(',');

  csvNumber(
      sensorData.tdsValue,
      sensorData.tdsValid
  );
  Serial.print(',');

  csvNumber(
      sensorData.tdsVoltage,
      sensorData.tdsValid,
      3
  );
  Serial.print(',');

  Serial.print(sensorData.dhtValid ? 1 : 0);
  Serial.print(',');

  Serial.print(sensorData.waterTempValid ? 1 : 0);
  Serial.print(',');

  Serial.print(sensorData.distanceValid ? 1 : 0);
  Serial.print(',');

  Serial.print(sensorData.phValid ? 1 : 0);
  Serial.print(',');

  Serial.print(sensorData.tdsValid ? 1 : 0);
  Serial.print(',');

  Serial.print(dhtTimeMs, 2);
  Serial.print(',');

  Serial.print(hcTimeMs, 2);
  Serial.print(',');

  Serial.print(dsTimeMs, 2);
  Serial.print(',');

  Serial.print(phTimeMs, 2);
  Serial.print(',');

  Serial.println(tdsTimeMs, 2);
}

// ==========================================
// SETUP
// ==========================================

void setup() {

  Serial.begin(115200);
  delay(1000);

  Serial.println();
  Serial.println("HYDROPONIC MONITORING SYSTEM");

  // NEW: Initialize LED actuators
  digitalWrite(GREEN_LED, LOW);
  digitalWrite(YELLOW_LED, LOW);
  digitalWrite(RED_LED, LOW);

  pinMode(GREEN_LED, OUTPUT);
  pinMode(YELLOW_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);

  // Relays
  digitalWrite(TDS_RELAY, LOW);
  digitalWrite(PH_RELAY, LOW);

  pinMode(TDS_RELAY, OUTPUT);
  pinMode(PH_RELAY, OUTPUT);

  setSensorPower(false, false);

  // Ultrasonic
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  digitalWrite(TRIG_PIN, LOW);

  // DHT22
  dht.begin();

  // DS18B20
  ds18b20.begin();
  ds18b20.setResolution(12);
  ds18b20.setWaitForConversion(true);

  Serial.print(
      "[DS18B20] Devices detected at startup: "
  );
  Serial.println(ds18b20.getDeviceCount());

  // ADC
  analogReadResolution(12);

  analogSetPinAttenuation(
      PH_PIN,
      ADC_11db
  );

  analogSetPinAttenuation(
      TDS_PIN,
      ADC_11db
  );

  // Sensor timers
  unsigned long now = millis();

  cycleStart = now;

  lastDHT22 = now - DHT22_INTERVAL;
  lastHC_SR04 = now - HC_SR04_INTERVAL;
  lastDS18B20 = now - DS18B20_INTERVAL;

  lastPH = now;
  lastTDS = now;

  lastPublish = now;
  lastReconnect = now;

  updateRelaySwitching(now);

  Serial.println("[SYSTEM] Sensors initialized");

  // AWS certificates
  secureClient.setCACert(AWS_CERT_CA);
  secureClient.setCertificate(AWS_CERT_CRT);
  secureClient.setPrivateKey(AWS_CERT_PRIVATE);

  // MQTT
  mqttClient.setServer(
      AWS_IOT_ENDPOINT,
      8883
  );

  mqttClient.setBufferSize(1024);
  mqttClient.setKeepAlive(30);

  // Wi-Fi
  connectWiFi();

  // Synchronize time for TLS certificates
  configTime(
      0,
      0,
      "pool.ntp.org",
      "time.google.com"
  );

  Serial.println("[SYSTEM] Ready");
}

// ==========================================
// MAIN LOOP
// ==========================================

void loop() {

  unsigned long now = millis();

  // Keep relay switching active
  updateRelaySwitching(now);

  // DHT22
  if (now - lastDHT22 >= DHT22_INTERVAL) {

    lastDHT22 = now;

    unsigned long t0 = micros();
    readDHT22();

    dhtTimeMs = (micros() - t0) / 1000.0f;
  }

  // HC-SR04
  if (now - lastHC_SR04 >= HC_SR04_INTERVAL) {

    lastHC_SR04 = now;

    unsigned long t0 = micros();
    readHCSR04();

    hcTimeMs = (micros() - t0) / 1000.0f;
  }

  // DS18B20
  if (now - lastDS18B20 >= DS18B20_INTERVAL) {

    lastDS18B20 = now;

    unsigned long t0 = micros();
    readDS18B20();

    dsTimeMs = (micros() - t0) / 1000.0f;
  }

  // PH
  if (
      currentPhase == PH_PHASE &&
      now - phaseStart >= PH_SETTLE &&
      now - lastPH >= PH_INTERVAL
  ) {

    lastPH = now;

    unsigned long t0 = micros();
    readPH();

    phTimeMs = (micros() - t0) / 1000.0f;
  }

  // TDS
  if (
      currentPhase == TDS_PHASE &&
      now - phaseStart >= TDS_SETTLE &&
      now - lastTDS >= TDS_INTERVAL
  ) {

    lastTDS = now;

    unsigned long t0 = micros();
    readTDS();

    tdsTimeMs = (micros() - t0) / 1000.0f;
  }

  // Update relay after readings
  now = millis();
  updateRelaySwitching(now);

  // NEW: Update LED actuator states
  updateLEDActuators(now);

  // Print JSON every 5 seconds,
  // regardless of Wi-Fi status.

  if (now - lastPublish >= PUBLISH_INTERVAL) {

    lastPublish = now;

    outputSensorJSON();
    outputCSV();
  }

  // Maintain Wi-Fi and AWS connectivity
  maintainConnection(millis());
}