#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// ========================================================
// הגדרות חומרה - בקר מקרר (מצב שבת)
// ========================================================
// הפין שמחובר לממסר במקביל/בטור למפסק דלת המקרר
// פין מומלץ ובטוח ב-ESP32-C3 SuperMini: GPIO 4
#define RELAY_PIN               4

// הגדרת סוג הממסר:
// רוב כרטיסי הממסר הנפוצים עובדים ב-Active LOW
#define RELAY_ACTIVE_LOW        true

#if RELAY_ACTIVE_LOW
  #define CIRCUIT_CLOSE         LOW   // ממסר פעיל -> מעגל סגור (מנטרל את כפתור הדלת)
  #define CIRCUIT_OPEN          HIGH  // ממסר רפוי -> מעגל משוחרר (מצב יום חול)
#else
  #define CIRCUIT_CLOSE         HIGH
  #define CIRCUIT_OPEN          LOW
#endif

// ========================================================
// נושאי MQTT
// ========================================================
#define MQTT_TOPIC_PRIVATE_CMD      "smartHome/refrigerator/shabbat/set"
#define MQTT_TOPIC_STATE            "smartHome/refrigerator/shabbat/state"
#define MQTT_TOPIC_AVAILABILITY     "smartHome/refrigerator/status"
#define MQTT_DISCOVERY_SWITCH       "homeassistant/switch/refrigerator_shabbat/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

bool isShabbatActive = false; // האם כרגע מצב שבת פעיל (מעגל סגור תמידית)
unsigned long lastReconnectAttempt = 0;

// פונקציה לעדכון מצב שבת במקרר
void setShabbatMode(bool enable) {
  isShabbatActive = enable;

  if (isShabbatActive) {
    // כניסת שבת: סגירת המעגל תמידית (כך שפתיחת הדלת לא תדליק אור)
    digitalWrite(RELAY_PIN, CIRCUIT_CLOSE);
    digitalWrite(LED_PIN, LOW); // נורית מובנית דולקת כחיווי שבת פעילה (Active LOW)
    Serial.println("[Refrigerator] SHABBAT MODE ACTIVATED: Door switch locked/bypassed permanently.");
  } else {
    // יציאת שבת: שחרור המעגל חזרה לפעולת יום חול רגילה
    digitalWrite(RELAY_PIN, CIRCUIT_OPEN);
    digitalWrite(LED_PIN, HIGH); // כיבוי נורית חיווי
    Serial.println("[Refrigerator] SHABBAT MODE DEACTIVATED: Door switch released for normal weekday use.");
  }

  // דיווח סטטוס עדכני ל-Home Assistant
  const char* statePayload = isShabbatActive ? "ON" : "OFF";
  mqttClient.publish(MQTT_TOPIC_STATE, statePayload, true);
}

// שליחת הגדרת Auto-Discovery ל-Home Assistant
void publishDiscoveryConfig() {
  JsonDocument doc;
  doc["name"] = "מצב שבת מקרר";
  doc["unique_id"] = "esp32c3_refrigerator_shabbat";
  doc["cmd_t"] = MQTT_TOPIC_PRIVATE_CMD;
  doc["stat_t"] = MQTT_TOPIC_STATE;
  doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
  doc["pl_on"] = "ON";
  doc["pl_off"] = "OFF";
  doc["icon"] = "mdi:fridge-outline";

  JsonObject device = doc["device"].to<JsonObject>();
  JsonArray identifiers = device["identifiers"].to<JsonArray>();
  identifiers.add("esp32c3_refrigerator");
  device["name"] = "בקר מקרר חכם";
  device["model"] = "ESP32-C3 SuperMini";
  device["manufacturer"] = "DIY SmartHome";

  char buffer[512];
  size_t len = serializeJson(doc, buffer);
  mqttClient.publish(MQTT_DISCOVERY_SWITCH, (const uint8_t*)buffer, len, true);
  Serial.println("[MQTT] Auto-discovery config sent to Home Assistant.");
}

// קבלת פקודות (מהערוץ הפרטי של המקרר או מהערוץ המשותף לשבת של כל הבית)
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  message.trim();

  Serial.printf("[MQTT] Received on [%s]: %s\n", topic, message.c_str());

  bool isGlobalCmd = (String(topic) == MQTT_SHABBAT_GLOBAL_CMD);
  bool isPrivateCmd = (String(topic) == MQTT_TOPIC_PRIVATE_CMD);

  if (isGlobalCmd || isPrivateCmd) {
    if (message.equalsIgnoreCase("ON") || message.equalsIgnoreCase("ENTER") || message == "1") {
      setShabbatMode(true);
    } else if (message.equalsIgnoreCase("OFF") || message.equalsIgnoreCase("EXIT") || message == "0") {
      setShabbatMode(false);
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

// התחברות ל-MQTT והרשמה לערוצים
bool connectMQTT() {
  if (mqttClient.connected()) return true;

  Serial.print("[MQTT] Connecting to broker...");
  String clientId = "ESP32C3-Refrigerator-";
  clientId += String(random(0xffff), HEX);

  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD, 
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);

    // הרשמה לערוץ הפרטי של המקרר
    mqttClient.subscribe(MQTT_TOPIC_PRIVATE_CMD);
    
    // הרשמה לערוץ המשותף לסנכרון שבת של כל הבקרים בבית!
    mqttClient.subscribe(MQTT_SHABBAT_GLOBAL_CMD);

    publishDiscoveryConfig();

    // שליחת סטטוס נוכחי
    const char* statePayload = isShabbatActive ? "ON" : "OFF";
    mqttClient.publish(MQTT_TOPIC_STATE, statePayload, true);

    return true;
  } else {
    Serial.printf(" Failed, rc=%d. Will retry soon.\n", mqttClient.state());
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000); // אתחול CDC USB ב-ESP32-C3 SuperMini

  Serial.println("\n==========================================");
  Serial.println("  SmartHome - Refrigerator Shabbat Control");
  Serial.println("  ESP32-C3 SuperMini                      ");
  Serial.println("==========================================");

  pinMode(LED_PIN, OUTPUT);
  pinMode(RELAY_PIN, OUTPUT);

  // ברירת מחדל באתחול: יום חול (מעגל משוחרר)
  setShabbatMode(false);

  setupWiFi();
  setupOTA();

  mqttClient.setServer(MQTT_BROKER_IP, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
}

void loop() {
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
}
