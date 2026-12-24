#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// ========================================================
// הגדרות חומרה - בקר בר מים (מצב שבת)
// ========================================================
// הפין שמחובר לממסר / Optocoupler במקביל לכפתור מצב שבת בבר המים
#define SHABBAT_PIN             4

// רוב כרטיסי הממסר / אופטוקפלרים עובדים ב-Active LOW.
#define SHABBAT_ACTIVE_LOW      true

#if SHABBAT_ACTIVE_LOW
  #define BUTTON_PRESS          LOW
  #define BUTTON_RELEASE        HIGH
#else
  #define BUTTON_PRESS          HIGH
  #define BUTTON_RELEASE        LOW
#endif

// משך הלחיצה הרציפה להעברה למצב שבת (5.5 שניות לביטחון)
#define PRESS_DURATION_MS       5500

// ========================================================
// נושאי MQTT
// ========================================================
#define MQTT_TOPIC_PRIVATE_CMD      "smartHome/water_dispenser/shabbat/set"
#define MQTT_TOPIC_STATE            "smartHome/water_dispenser/shabbat/state"
#define MQTT_TOPIC_AVAILABILITY     "smartHome/water_dispenser/status"
#define MQTT_DISCOVERY_SWITCH       "homeassistant/switch/water_dispenser_shabbat/config"
#define MQTT_DISCOVERY_BUTTON       "homeassistant/button/water_dispenser_shabbat/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ניהול זמן לחיצה ללא חסימת הקוד (Non-blocking)
bool isPressing = false;
unsigned long pressStartTime = 0;
bool shabbatModeActive = false; // מעקב אחר המצב (true = שבת, false = חול)
bool targetModeAfterPress = false; // המצב המבוקש בתום הלחיצה
unsigned long lastReconnectAttempt = 0;

// פונקציה להתחלת לחיצה פיזית על כפתור השבת
void startShabbatPress(bool willBeActive) {
  if (isPressing) {
    Serial.println("[Water Dispenser] Button press already in progress!");
    return;
  }

  targetModeAfterPress = willBeActive;
  Serial.printf("[Water Dispenser] Starting 5-second press (Target mode: %s)...\n", 
                targetModeAfterPress ? "SHABBAT" : "WEEKDAY");

  isPressing = true;
  pressStartTime = millis();

  // סגירת המגע (דימוי לחיצה ממושכת על הכפתור)
  digitalWrite(SHABBAT_PIN, BUTTON_PRESS);
  
  // הדלקת הנורית המובנית לחיווי (Active LOW)
  digitalWrite(LED_PIN, LOW);

  // עדכון זמני ל-Home Assistant
  mqttClient.publish(MQTT_TOPIC_STATE, "pressing", true);
}

// שחרור הכפתור בתום 5 השניות
void finishShabbatPress() {
  isPressing = false;
  digitalWrite(SHABBAT_PIN, BUTTON_RELEASE); // שחרור המגע
  digitalWrite(LED_PIN, HIGH);              // כיבוי נורית חיווי

  shabbatModeActive = targetModeAfterPress;
  const char* finalState = shabbatModeActive ? "ON" : "OFF";
  mqttClient.publish(MQTT_TOPIC_STATE, finalState, true);

  Serial.printf("[Water Dispenser] 5-second press completed! Shabbat mode is now: %s\n", finalState);
}

// שליחת הגדרות Auto-Discovery ל-Home Assistant
void publishDiscoveryConfig() {
  // 1. מתג (Switch) להפעלת שבת ויציאה משבת
  {
    JsonDocument doc;
    doc["name"] = "מצב שבת בר מים";
    doc["unique_id"] = "esp32c3_water_shabbat_switch";
    doc["cmd_t"] = MQTT_TOPIC_PRIVATE_CMD;
    doc["stat_t"] = MQTT_TOPIC_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:cup-water";

    JsonObject device = doc["device"].to<JsonObject>();
    JsonArray identifiers = device["identifiers"].to<JsonArray>();
    identifiers.add("esp32c3_water_dispenser");
    device["name"] = "בקר בר מים חכם";
    device["model"] = "ESP32-C3 SuperMini";
    device["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_SWITCH, (const uint8_t*)buffer, len, true);
  }

  // 2. לחצן ידני (Button) ללחיצה ישירה של 5 שניות ללא תנאי
  {
    JsonDocument doc;
    doc["name"] = "לחיצה 5 שניות (בר מים)";
    doc["unique_id"] = "esp32c3_water_shabbat_trigger";
    doc["cmd_t"] = MQTT_TOPIC_PRIVATE_CMD;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["payload_press"] = "TRIGGER";
    doc["icon"] = "mdi:gesture-tap-hold";

    JsonObject device = doc["device"].to<JsonObject>();
    JsonArray identifiers = device["identifiers"].to<JsonArray>();
    identifiers.add("esp32c3_water_dispenser");

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_BUTTON, (const uint8_t*)buffer, len, true);
  }

  Serial.println("[MQTT] Auto-discovery configs sent to Home Assistant.");
}

// קבלת פקודות (מהערוץ הפרטי או מערוץ הסנכרון המשותף של שבת)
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
      // כניסת שבת: אם עדיין לא במצב שבת, לוחץ 5 שניות להעברה לשבת
      if (!shabbatModeActive) {
        startShabbatPress(true);
      } else {
        Serial.println("[Water Dispenser] Already in Shabbat mode.");
      }
    } 
    else if (message.equalsIgnoreCase("OFF") || message.equalsIgnoreCase("EXIT") || message == "0") {
      // יציאת שבת: אם היינו בשבת, לוחץ 5 שניות להחזרה לחול
      if (shabbatModeActive) {
        startShabbatPress(false);
      } else {
        Serial.println("[Water Dispenser] Already in Weekday mode.");
      }
    } 
    else if (message.equalsIgnoreCase("TRIGGER") || message.equalsIgnoreCase("PRESS")) {
      // לחיצה ידנית ישירה (הופכת את המצב)
      startShabbatPress(!shabbatModeActive);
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
  String clientId = "ESP32C3-WaterDispenser-";
  clientId += String(random(0xffff), HEX);

  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD, 
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);

    // הרשמה לערוץ הפרטי
    mqttClient.subscribe(MQTT_TOPIC_PRIVATE_CMD);

    // הרשמה לערוץ המשותף לסנכרון שבת של כל הבקרים בבית!
    mqttClient.subscribe(MQTT_SHABBAT_GLOBAL_CMD);

    publishDiscoveryConfig();

    const char* stateStr = shabbatModeActive ? "ON" : "OFF";
    mqttClient.publish(MQTT_TOPIC_STATE, stateStr, true);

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
  Serial.println("  SmartHome - Water Dispenser Shabbat Ctrl");
  Serial.println("  ESP32-C3 SuperMini                      ");
  Serial.println("==========================================");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH); // כבוי

  pinMode(SHABBAT_PIN, OUTPUT);
  digitalWrite(SHABBAT_PIN, BUTTON_RELEASE); // שחרור התחלתי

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

  // ניהול טיימר 5 שניות לחיצה ללא חסימה
  if (isPressing) {
    if (millis() - pressStartTime >= PRESS_DURATION_MS) {
      finishShabbatPress();
    }
  }
}
