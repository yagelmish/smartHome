#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// ========================================================
// הגדרות חומרה - בקר מכונת כביסה
// ========================================================
// פין החיישן (נשאר פתוח לחיבור חיישן רטט, זרם, אופטי וכו')
// פין מומלץ ובטוח ב-ESP32-C3 SuperMini הוא GPIO 4 (או 5, 6, 7, 10)
#define SENSOR_PIN                  4

// זמני סינון ומניעת התראות שווא (ניתן לכוונן לפי התנהגות המכונה שלך):
#define MIN_ACTIVITY_TO_START_MS    10000   // 10 שניות של פעילות כדי להכריז שהמכונה התחילה לעבוד
#define INACTIVITY_TO_FINISH_MS     90000   // 90 שניות של שקט רצוף כדי להכריז שהמכונה סיימה

// ========================================================
// מצבי מכונת הכביסה (State Machine)
// ========================================================
enum MachineState {
  STATE_IDLE,       // מכונה כבויה / ממתינה לכביסה הבאה
  STATE_RUNNING,    // המכונה בעיצומה של פעולה
  STATE_FINISHED    // פעולת הכביסה הסתיימה! יש להוציא את הכביסה
};

MachineState currentState = STATE_IDLE;

// ========================================================
// נושאי MQTT מול Home Assistant
// ========================================================
#define MQTT_TOPIC_STATE            "smartHome/washing_machine/state"
#define MQTT_TOPIC_DONE_BINARY      "smartHome/washing_machine/done"
#define MQTT_TOPIC_COMMAND          "smartHome/washing_machine/command"
#define MQTT_TOPIC_AVAILABILITY     "smartHome/washing_machine/status"

#define MQTT_DISCOVERY_SENSOR       "homeassistant/sensor/washing_machine_status/config"
#define MQTT_DISCOVERY_BINARY       "homeassistant/binary_sensor/washing_machine_done/config"
#define MQTT_DISCOVERY_BUTTON       "homeassistant/button/washing_machine_reset/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

unsigned long lastActivityTime = 0;
unsigned long activityStartTime = 0;
bool activityInProgress = false;
unsigned long lastReconnectAttempt = 0;

// ========================================================
// 🛠️ פונקציית דגימת החיישן (Hardware Abstraction Layer)
// כאן נגדיר איך קוראים את החיישן הפיזי כשתחליט עליו!
// ========================================================
bool isSensorDetectingActivity() {
  /*
   * אפשרויות עתידיות שתוכל להפעיל כאן לפי סוג החיישן שתבחר:
   * 
   * 1. חיישן רטט דיגיטלי (לדוגמה SW-420):
   *    return digitalRead(SENSOR_PIN) == HIGH;
   * 
   * 2. קריאת זרם אנלוגית (שנאי זרם CT / מודול ADC):
   *    int currentRaw = analogRead(SENSOR_PIN);
   *    return currentRaw > 500; // סף זרם שמצביע על פעולת מנוע/משאבה
   * 
   * 3. חיישן תאוצה ב-I2C (כמו MPU6050):
   *    קריאת רעידות ב-3 צירים והשוואה לסף רטט.
   */

  // כברירת מחדל בסיסית: קריאה דיגיטלית מהפין (פעיל ב-LOW עם Pull-Up פנימי)
  return digitalRead(SENSOR_PIN) == LOW;
}

// המרת מצב למחרוזת
const char* getStateString(MachineState state) {
  switch (state) {
    case STATE_RUNNING:  return "running";
    case STATE_FINISHED: return "finished";
    case STATE_IDLE:
    default:             return "idle";
  }
}

// עדכון ודיווח מצב ל-Home Assistant
void updateState(MachineState newState) {
  if (currentState == newState) return;

  currentState = newState;
  const char* stateStr = getStateString(currentState);

  // פרסום סטטוס כללי (idle / running / finished)
  mqttClient.publish(MQTT_TOPIC_STATE, stateStr, true);

  // פרסום חיישן בינארי ייעודי עבור סיום כביסה (ON / OFF)
  const char* doneStr = (currentState == STATE_FINISHED) ? "ON" : "OFF";
  mqttClient.publish(MQTT_TOPIC_DONE_BINARY, doneStr, true);

  Serial.printf("[Washing Machine] New State: %s\n", stateStr);
}

// שליחת הגדרות Auto-Discovery ל-Home Assistant
void publishDiscoveryConfig() {
  // 1. חיישן סטטוס ראשי (Sensor: idle, running, finished)
  {
    JsonDocument doc;
    doc["name"] = "מצב מכונת כביסה";
    doc["unique_id"] = "esp32c3_washing_machine_status";
    doc["stat_t"] = MQTT_TOPIC_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["icon"] = "mdi:washing-machine";

    JsonObject device = doc["device"].to<JsonObject>();
    JsonArray identifiers = device["identifiers"].to<JsonArray>();
    identifiers.add("esp32c3_washing_machine");
    device["name"] = "בקר מכונת כביסה חכם";
    device["model"] = "ESP32-C3 SuperMini";
    device["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_SENSOR, (const uint8_t*)buffer, len, true);
  }

  // 2. חיישן בינארי להתראת "סיום כביסה" (מתאים במיוחד להקפצת Push Notification ב-HA)
  {
    JsonDocument doc;
    doc["name"] = "התראת סיום כביסה";
    doc["unique_id"] = "esp32c3_washing_machine_done";
    doc["stat_t"] = MQTT_TOPIC_DONE_BINARY;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:bell-ring-outline";

    JsonObject device = doc["device"].to<JsonObject>();
    JsonArray identifiers = device["identifiers"].to<JsonArray>();
    identifiers.add("esp32c3_washing_machine");

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_BINARY, (const uint8_t*)buffer, len, true);
  }

  // 3. כפתור איפוס סטטוס ב-Home Assistant (לאחר הוצאת הבגדים)
  {
    JsonDocument doc;
    doc["name"] = "איפוס מצב מכונה";
    doc["unique_id"] = "esp32c3_washing_machine_reset";
    doc["cmd_t"] = MQTT_TOPIC_COMMAND;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["payload_press"] = "RESET";
    doc["icon"] = "mdi:restart";

    JsonObject device = doc["device"].to<JsonObject>();
    JsonArray identifiers = device["identifiers"].to<JsonArray>();
    identifiers.add("esp32c3_washing_machine");

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_BUTTON, (const uint8_t*)buffer, len, true);
  }

  Serial.println("[MQTT] Auto-discovery configs sent to Home Assistant.");
}

// קבלת פקודות (למשל פקודת איפוס) מה-Raspberry Pi
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  message.trim();

  Serial.printf("[MQTT] Received on [%s]: %s\n", topic, message.c_str());

  if (String(topic) == MQTT_TOPIC_COMMAND) {
    if (message.equalsIgnoreCase("RESET") || message.equalsIgnoreCase("IDLE")) {
      Serial.println("[Washing Machine] Reset commanded from Home Assistant.");
      activityInProgress = false;
      updateState(STATE_IDLE);
    }
  }
}

// התחברות ל-WiFi
void setupWiFi() {
  Serial.printf("\n[WiFi] Connecting to %s ...\n", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int retries = 0;
  while (WiFi.status() != WL_CONNECTED && retries < 20) {
    delay(500);
    Serial.print(".");
    retries++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("\n[WiFi] Connection failed. Will retry in loop...");
  }
}

// התחברות לשרת MQTT
bool connectMQTT() {
  if (mqttClient.connected()) return true;

  Serial.print("[MQTT] Connecting to broker...");
  String clientId = "ESP32C3-WashingMachine-";
  clientId += String(random(0xffff), HEX);

  // הגדרת LWT (Last Will and Testament)
  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD, 
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);
    mqttClient.subscribe(MQTT_TOPIC_COMMAND);

    publishDiscoveryConfig();

    // שליחת סטטוס נוכחי
    const char* stateStr = getStateString(currentState);
    mqttClient.publish(MQTT_TOPIC_STATE, stateStr, true);
    mqttClient.publish(MQTT_TOPIC_DONE_BINARY, (currentState == STATE_FINISHED) ? "ON" : "OFF", true);

    return true;
  } else {
    Serial.printf(" Failed, rc=%d. Will retry soon.\n", mqttClient.state());
    return false;
  }
}

// ========================================================
// לוגיקת מעקב אחרי פעילות המכונה וסיומה
// ========================================================
void processMachineStateMachine() {
  unsigned long now = millis();
  bool isDetecting = isSensorDetectingActivity();

  if (isDetecting) {
    lastActivityTime = now;
  }

  switch (currentState) {
    case STATE_IDLE:
      // אם מזוהה פעילות - בודקים האם הפעילות נמשכת ברציפות מספיק זמן כדי להכריז על תחילת כביסה
      if (isDetecting) {
        if (!activityInProgress) {
          activityInProgress = true;
          activityStartTime = now;
        } else if (now - activityStartTime >= MIN_ACTIVITY_TO_START_MS) {
          // פעילות נמשכת מעל 10 שניות רצוף -> המכונה התחילה לעבוד!
          updateState(STATE_RUNNING);
        }
      } else {
        // אם הפעילות הופסקה לפני שהגיע לזמן המינימלי -> מדובר בנגיעה מקרית או טריקת דלת
        if (activityInProgress && (now - lastActivityTime > 3000)) {
          activityInProgress = false;
        }
      }
      break;

    case STATE_RUNNING:
      // המכונה עובדת. מחכים לראות אם יש חוסר פעילות רצוף מעל פרק הזמן שהוגדר
      if (now - lastActivityTime >= INACTIVITY_TO_FINISH_MS) {
        // 90 שניות רצופות של שקט מוחלט -> המכונה סיימה את הכביסה!
        activityInProgress = false;
        updateState(STATE_FINISHED);
      }
      break;

    case STATE_FINISHED:
      // המכונה סיימה. נהבהב בנורית ה-LED המובנית כדי לתת אינדיקציה פיזית
      static unsigned long lastBlink = 0;
      if (now - lastBlink > 500) {
        lastBlink = now;
        digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      }
      break;
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000); // אתחול CDC USB ב-ESP32-C3 SuperMini

  Serial.println("\n==========================================");
  Serial.println("  SmartHome - Washing Machine Controller  ");
  Serial.println("  ESP32-C3 SuperMini                      ");
  Serial.println("==========================================");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH); // כבוי (Active LOW)

  // הגדרת פין החיישן עם נגד משיכה פנימי (מתאים לחיישנים פסיביים/מגעים)
  pinMode(SENSOR_PIN, INPUT_PULLUP);

  setupWiFi();
  setupOTA();

  mqttClient.setServer(MQTT_BROKER_IP, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
}

void loop() {
  // בדיקת רשת
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWifiCheck = 0;
    if (millis() - lastWifiCheck > 10000) {
      lastWifiCheck = millis();
      WiFi.reconnect();
    }
    return;
  }

  // טיפול בעדכוני תוכנה אלחוטיים (OTA)
  handleOTA();

  // בדיקת MQTT
  if (!mqttClient.connected()) {
    unsigned long now = millis();
    if (now - lastReconnectAttempt > 5000) {
      lastReconnectAttempt = now;
      if (connectMQTT()) {
        lastReconnectAttempt = 0;
      }
    }
  } else {
    mqttClient.loop();
  }

  // עיבוד הלוגיקה של זיהוי פעולת המכונה וסיומה
  processMachineStateMachine();
}
