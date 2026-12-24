// ==============================================================================
// 📌 הגדרת פינים (GPIO Assignment - ESP32-C3 SuperMini)
// ==============================================================================
// • GPIO 5 -> מקרר (Refrigerator):
//             שליטה דרך אופטוקופלר (בטור למעגל המפסק/חיישן דלת).
//             - יום חול (לא שבת): מוציא 1 (HIGH) -> האופטוקופלר מוליך ומחבר את המעגל.
//             - מצב שבת: מוציא 0 (LOW) -> האופטוקופלר נכבה ומנתק את המעגל.
//
// • GPIO 4 -> בר מים / מיניבר (Water Dispenser / Minibar):
//             שליטה דרך אופטוקופלר המחובר במקביל ללחצן מצב שבת בבר המים (Active HIGH).
//             - במנוחה: מוציא 0 (LOW) -> האופטוקופלר כבוי (כפתור משוחרר).
//             - בעת לחיצה: מוציא 1 (HIGH) למשך 5.5 שניות -> האופטוקופלר מוליך ומקצר את הלחצן.
//
// • GPIO 8 -> נורית LED מובנית בבקר ESP32-C3 SuperMini:
//             חיווי פעילות ומצב שבת (Active LOW - ערך LOW מדליק).
// ==============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// ==============================================================================
// הגדרות חומרה ופינים
// ==============================================================================
#define FRIDGE_PIN              5   // פין GPIO השולט באופטוקופלר של המקרר
#define WATER_PIN               4   // פין GPIO השולט באופטוקופלר של בר המים / מיניבר
#define ONBOARD_LED_PIN         8   // נורית ה-LED המובנית בלוח SuperMini

// ==============================================================================
// לוגיקת אופטוקופלרים (Active LOW / Active HIGH)
// ==============================================================================
// מקרר (Active HIGH):
// • ביום חול (לא שבת): פין הבקר מוציא 1 (HIGH) כדי שהאופטוקופלר יוליך ויסגור מעגל.
// • בשבת: פין הבקר מוציא 0 (LOW) כדי שהאופטוקופלר יכבה וינתק את המעגל.
#define FRIDGE_OPTO_ACTIVE_LOW  false // מוגדר כ-false (Active HIGH: 1 ביום חול, 0 בשבת)

#if FRIDGE_OPTO_ACTIVE_LOW
  #define FRIDGE_CIRCUIT_CONNECTED     LOW   // מודול פועל -> מעגל סגור ומחובר (יום חול)
  #define FRIDGE_CIRCUIT_DISCONNECTED  HIGH  // מודול רפוי -> מעגל מנותק (מצב שבת)
#else
  #define FRIDGE_CIRCUIT_CONNECTED     HIGH  // 1 (HIGH) -> אופטוקופלר מוליך ומחבר (יום חול)
  #define FRIDGE_CIRCUIT_DISCONNECTED  LOW   // 0 (LOW)  -> אופטוקופלר כבוי ומנתק (מצב שבת)
#endif

// בר מים / מיניבר (Active HIGH):
// • במנוחה (כפתור משוחרר): פין הבקר מוציא 0 (LOW) -> האופטוקופלר כבוי.
// • בזמן לחיצה: פין הבקר מוציא 1 (HIGH) -> האופטוקופלר מוליך ומקצר את הלחצן ל-5 שניות.
#define WATER_OPTO_ACTIVE_LOW        false // מוגדר כ-false (Active HIGH: 1 בלחיצה, 0 במנוחה)

#if WATER_OPTO_ACTIVE_LOW
  #define WATER_BUTTON_PRESS           LOW   // סגירת מגע במקביל ללחצן
  #define WATER_BUTTON_RELEASE         HIGH  // שחרור המגע
#else
  #define WATER_BUTTON_PRESS           HIGH  // 1 (HIGH) -> אופטוקופלר מוליך (דימוי לחיצה)
  #define WATER_BUTTON_RELEASE         LOW   // 0 (LOW)  -> אופטוקופלר כבוי (שחרור לחצן)
#endif

// משך לחיצה להעברת בר המים למצב שבת (5.5 שניות לביטחון)
#define WATER_PRESS_DURATION_MS        5500

// ==============================================================================
// נושאי MQTT מול ה-Home Assistant / Raspberry Pi
// ==============================================================================
// סטטוס זמינות כללי של הבקר (LWT)
#define MQTT_TOPIC_AVAILABILITY        "smartHome/kitchen_controller/status"

// ערוץ שבת משותף (מפעיל/מכבה את שניהם יחד מ-Home Assistant)
#define MQTT_SHABBAT_GLOBAL_CMD        "smartHome/shabbat/set"
#define MQTT_SHABBAT_GLOBAL_STATE      "smartHome/shabbat/state"

// ערוצים ייעודיים למקרר
#define MQTT_FRIDGE_CMD                "smartHome/refrigerator/shabbat/set"
#define MQTT_FRIDGE_STATE              "smartHome/refrigerator/shabbat/state"

// ערוצים ייעודיים לבר מים
#define MQTT_WATER_CMD                 "smartHome/water_dispenser/shabbat/set"
#define MQTT_WATER_STATE               "smartHome/water_dispenser/shabbat/state"

// ערוצי Auto-Discovery להגדרה אוטומטית ב-Home Assistant
#define MQTT_DISCOVERY_FRIDGE_SWITCH   "homeassistant/switch/refrigerator_shabbat/config"
#define MQTT_DISCOVERY_WATER_SWITCH    "homeassistant/switch/water_dispenser_shabbat/config"
#define MQTT_DISCOVERY_WATER_BUTTON    "homeassistant/button/water_dispenser_trigger/config"
#define MQTT_DISCOVERY_GLOBAL_SWITCH   "homeassistant/switch/kitchen_shabbat_all/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ==============================================================================
// משתני מצב
// ==============================================================================
bool isFridgeShabbat = false;         // האם מעגל המקרר מנותק כעת (מצב שבת)
bool isWaterShabbat = false;          // האם בר המים במצב שבת
bool isWaterPressing = false;         // האם ברגע זה מתבצעת לחיצת 5 שניות
unsigned long waterPressStartTime = 0;// זמן תחילת הלחיצה (מילישניות)
bool targetWaterState = false;        // המצב המבוקש עבור בר המים לאחר שחרור הלחיצה

unsigned long lastReconnectAttempt = 0;

// פונקציית עזר לעדכון נורית ה-LED המובנית
void updateLedIndicator() {
  if (isWaterPressing) {
    // בזמן לחיצה על לחצן בר המים - הנורית דולקת ברצף
    digitalWrite(ONBOARD_LED_PIN, LOW); // Active LOW
  } else if (isFridgeShabbat || isWaterShabbat) {
    // אם אחד המכשירים לפחות במצב שבת - הנורית דולקת כאינדיקציה
    digitalWrite(ONBOARD_LED_PIN, LOW);
  } else {
    // שניהם ביום חול - נורית כבויה
    digitalWrite(ONBOARD_LED_PIN, HIGH);
  }
}

// עדכון סטטוס שבת כללי ל-Home Assistant
void updateGlobalShabbatState() {
  // נחשב שבת אם שני המכשירים בשבת (או בתהליך כניסה לשבת)
  bool fridgeActive = isFridgeShabbat;
  bool waterActive = isWaterShabbat || (isWaterPressing && targetWaterState);
  bool allShabbat = (fridgeActive && waterActive);

  mqttClient.publish(MQTT_SHABBAT_GLOBAL_STATE, allShabbat ? "ON" : "OFF", true);
}

// עדכון מצב שבת במקרר (שבת = ניתוק המעגל, חול = חיבור המעגל)
void setFridgeShabbat(bool enable) {
  isFridgeShabbat = enable;

  if (isFridgeShabbat) {
    // מצב שבת: ניתוק של המעגל (מוציא 0 / LOW)
    digitalWrite(FRIDGE_PIN, FRIDGE_CIRCUIT_DISCONNECTED);
    Serial.println("[Refrigerator] SHABBAT MODE ACTIVATED: Pin 5 set to 0 (LOW) -> Optocoupler OFF / Circuit DISCONNECTED.");
  } else {
    // יום חול: חיבור וסגירת המעגל (מוציא 1 / HIGH)
    digitalWrite(FRIDGE_PIN, FRIDGE_CIRCUIT_CONNECTED);
    Serial.println("[Refrigerator] SHABBAT MODE DEACTIVATED: Pin 5 set to 1 (HIGH) -> Optocoupler ON / Circuit CONNECTED.");
  }

  // דיווח סטטוס ל-Home Assistant
  mqttClient.publish(MQTT_FRIDGE_STATE, isFridgeShabbat ? "ON" : "OFF", true);

  updateGlobalShabbatState();
  updateLedIndicator();
}

// התחלת לחיצה ממושכת של 5.5 שניות על כפתור בר המים
void startWaterPress(bool willBeShabbat) {
  if (isWaterPressing) {
    Serial.println("[Water Dispenser] Button press already in progress!");
    return;
  }

  targetWaterState = willBeShabbat;
  isWaterPressing = true;
  waterPressStartTime = millis();

  // סגירת המגע באופטוקופלר (לחיצה במקביל לכפתור)
  digitalWrite(WATER_PIN, WATER_BUTTON_PRESS);
  Serial.printf("[Water Dispenser] Starting 5.5-second press via optocoupler (Target state: %s)...\n",
                targetWaterState ? "SHABBAT" : "WEEKDAY");

  mqttClient.publish(MQTT_WATER_STATE, "pressing", true);
  updateGlobalShabbatState();
  updateLedIndicator();
}

// פונקציה חכמה לניהול מצב שבת בבר המים (כולל טיפול בביטול מיידי)
void setWaterShabbat(bool enable) {
  // מקרה 1: כבר במצב המבוקש ואין לחיצה בעיצומה -> אין מה לשנות
  if (isWaterShabbat == enable && !isWaterPressing) {
    Serial.println("[Water Dispenser] Already in requested state.");
    return;
  }

  // מקרה 2: כרגע מתבצעת לחיצה, אך המשתמש ביטל / ביקש מצב הפוך (למשל הפעיל ומיד ביטל!)
  if (isWaterPressing) {
    if (targetWaterState != enable) {
      Serial.println("[Water Dispenser] Press aborted early by user! Releasing button immediately.");
      // שחרור מיידי של האופטוקופלר (מפסיק את הלחיצה הפיזית)
      digitalWrite(WATER_PIN, WATER_BUTTON_RELEASE);
      isWaterPressing = false;

      // מאחר והלחיצה נקטעה לפני שחלפו 5.5 שניות, בר המים הפיזי לא שינה את מצבו!
      // לכן המצב נשאר המצב הקודם שהיה לפני תחילת הלחיצה (שהוא בדיוק enable)
      isWaterShabbat = enable;
      mqttClient.publish(MQTT_WATER_STATE, isWaterShabbat ? "ON" : "OFF", true);
      updateGlobalShabbatState();
      updateLedIndicator();
    }
    return;
  }

  // מקרה 3: לחיצה חדשה רגילה
  startWaterPress(enable);
}

// שחרור כפתור בר המים בתום 5.5 השניות
void finishWaterPress() {
  isWaterPressing = false;
  
  // שחרור המגע באופטוקופלר
  digitalWrite(WATER_PIN, WATER_BUTTON_RELEASE);
  isWaterShabbat = targetWaterState;

  const char* finalState = isWaterShabbat ? "ON" : "OFF";
  mqttClient.publish(MQTT_WATER_STATE, finalState, true);

  Serial.printf("[Water Dispenser] 5.5-second press completed! Shabbat mode is now: %s\n", finalState);

  updateGlobalShabbatState();
  updateLedIndicator();
}

// שליחת הגדרות Auto-Discovery ל-Home Assistant
void publishDiscoveryConfig() {
  // 1. מתג מצב שבת למקרר
  {
    JsonDocument doc;
    doc["name"] = "מצב שבת מקרר";
    doc["unique_id"] = "esp32c3_refrigerator_shabbat";
    doc["cmd_t"] = MQTT_FRIDGE_CMD;
    doc["stat_t"] = MQTT_FRIDGE_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:fridge-outline";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_kitchen_controller");
    devObj["name"] = "בקר מטבח חכם (מקרר ובר מים)";
    devObj["model"] = "ESP32-C3 SuperMini";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_FRIDGE_SWITCH, (const uint8_t*)buffer, len, true);
  }

  // 2. מתג מצב שבת לבר מים (מבצע לחיצה של 5 שניות)
  {
    JsonDocument doc;
    doc["name"] = "מצב שבת בר מים";
    doc["unique_id"] = "esp32c3_water_dispenser_shabbat";
    doc["cmd_t"] = MQTT_WATER_CMD;
    doc["stat_t"] = MQTT_WATER_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:cup-water";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_kitchen_controller");
    devObj["name"] = "בקר מטבח חכם (מקרר ובר מים)";
    devObj["model"] = "ESP32-C3 SuperMini";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_WATER_SWITCH, (const uint8_t*)buffer, len, true);
  }

  // 3. לחצן ידני (Button) ללחיצה של 5.5 שניות בבר מים בכל עת
  {
    JsonDocument doc;
    doc["name"] = "לחיצה 5.5 שניות (בר מים)";
    doc["unique_id"] = "esp32c3_water_press_trigger";
    doc["cmd_t"] = MQTT_WATER_CMD;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["payload_press"] = "TRIGGER";
    doc["icon"] = "mdi:gesture-tap-hold";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_kitchen_controller");
    devObj["name"] = "בקר מטבח חכם (מקרר ובר מים)";
    devObj["model"] = "ESP32-C3 SuperMini";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_WATER_BUTTON, (const uint8_t*)buffer, len, true);
  }

  // 4. מתג ראשי משותף (שבת לכל המטבח - מקרר ובר מים יחד)
  {
    JsonDocument doc;
    doc["name"] = "מצב שבת כולל (מקרר + בר מים)";
    doc["unique_id"] = "esp32c3_kitchen_shabbat_all";
    doc["cmd_t"] = MQTT_SHABBAT_GLOBAL_CMD;
    doc["stat_t"] = MQTT_SHABBAT_GLOBAL_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:candle";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_kitchen_controller");
    devObj["name"] = "בקר מטבח חכם (מקרר ובר מים)";
    devObj["model"] = "ESP32-C3 SuperMini";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_GLOBAL_SWITCH, (const uint8_t*)buffer, len, true);
  }

  Serial.println("[MQTT] Auto-discovery configs sent to Home Assistant successfully.");
}

// קליטת פקודות MQTT מ-Home Assistant
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  message.trim();

  Serial.printf("[MQTT] Received on [%s]: %s\n", topic, message.c_str());

  String topicStr = String(topic);

  // 1. ערוץ שבת גלובלי - מפעיל/מכבה את שניהם יחד
  if (topicStr == MQTT_SHABBAT_GLOBAL_CMD) {
    if (message.equalsIgnoreCase("ON") || message.equalsIgnoreCase("ENTER") || message == "1") {
      setFridgeShabbat(true);
      setWaterShabbat(true);
    } 
    else if (message.equalsIgnoreCase("OFF") || message.equalsIgnoreCase("EXIT") || message == "0") {
      setFridgeShabbat(false);
      setWaterShabbat(false);
    }
  }

  // 2. ערוץ פרטי למקרר
  else if (topicStr == MQTT_FRIDGE_CMD) {
    if (message.equalsIgnoreCase("ON") || message.equalsIgnoreCase("ENTER") || message == "1") {
      setFridgeShabbat(true);
    } else if (message.equalsIgnoreCase("OFF") || message.equalsIgnoreCase("EXIT") || message == "0") {
      setFridgeShabbat(false);
    }
  }

  // 3. ערוץ פרטי לבר המים
  else if (topicStr == MQTT_WATER_CMD) {
    if (message.equalsIgnoreCase("ON") || message.equalsIgnoreCase("ENTER") || message == "1") {
      setWaterShabbat(true);
    } 
    else if (message.equalsIgnoreCase("OFF") || message.equalsIgnoreCase("EXIT") || message == "0") {
      setWaterShabbat(false);
    } 
    else if (message.equalsIgnoreCase("TRIGGER") || message.equalsIgnoreCase("PRESS")) {
      // לחיצה ידנית ישירה (או ביטול לחיצה אם מתבצעת כעת)
      if (isWaterPressing) {
        digitalWrite(WATER_PIN, WATER_BUTTON_RELEASE);
        isWaterPressing = false;
        mqttClient.publish(MQTT_WATER_STATE, isWaterShabbat ? "ON" : "OFF", true);
        updateGlobalShabbatState();
        updateLedIndicator();
      } else {
        startWaterPress(!isWaterShabbat);
      }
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
  String clientId = "ESP32C3-KitchenController-";
  clientId += String(random(0xffff), HEX);

  // LWT מוגדר לסטטוס הבקר
  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD, 
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);

    // הרשמה לערוצים
    mqttClient.subscribe(MQTT_SHABBAT_GLOBAL_CMD);
    mqttClient.subscribe(MQTT_FRIDGE_CMD);
    mqttClient.subscribe(MQTT_WATER_CMD);

    // שליחת רכיבי Home Assistant Auto-Discovery
    publishDiscoveryConfig();

    // דיווח סטטוס נוכחי
    mqttClient.publish(MQTT_FRIDGE_STATE, isFridgeShabbat ? "ON" : "OFF", true);
    mqttClient.publish(MQTT_WATER_STATE, isWaterShabbat ? "ON" : "OFF", true);
    updateGlobalShabbatState();

    return true;
  } else {
    Serial.printf(" Failed, rc=%d. Will retry soon.\n", mqttClient.state());
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000); // אתחול CDC USB ב-ESP32-C3 SuperMini

  Serial.println("\n=======================================================");
  Serial.println("  SmartHome - Kitchen Controller (Fridge & Water Bar) ");
  Serial.println("  ESP32-C3 SuperMini                                   ");
  Serial.println("  GPIO 5: Fridge Optocoupler (Shabbat = Disconnect)   ");
  Serial.println("  GPIO 4: Water Bar Optocoupler (5.5s Parallel Press)  ");
  Serial.println("=======================================================");

  // אתחול פין לד מובנה
  pinMode(ONBOARD_LED_PIN, OUTPUT);
  digitalWrite(ONBOARD_LED_PIN, HIGH); // כבוי באתחול (Active LOW)

  // אתחול פין אופטוקופלר מקרר (GPIO 5)
  // ברירת מחדל באתחול: יום חול -> מעגל סגור ומחובר
  pinMode(FRIDGE_PIN, OUTPUT);
  digitalWrite(FRIDGE_PIN, FRIDGE_CIRCUIT_CONNECTED);
  isFridgeShabbat = false;

  // אתחול פין אופטוקופלר בר מים (GPIO 4)
  // ברירת מחדל באתחול: כפתור משוחרר
  pinMode(WATER_PIN, OUTPUT);
  digitalWrite(WATER_PIN, WATER_BUTTON_RELEASE);
  isWaterShabbat = false;
  isWaterPressing = false;

  updateLedIndicator();

  setupWiFi();
  setupOTA();

  mqttClient.setServer(MQTT_BROKER_IP, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512);
}

void loop() {
  // בדיקת חיבור לרשת ה-WiFi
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

  // בדיקת חיבור ל-MQTT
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

  // ניהול טיימר לחיצה לבר המים (ללא חסימת מעבד - Non-blocking)
  if (isWaterPressing) {
    if (millis() - waterPressStartTime >= WATER_PRESS_DURATION_MS) {
      finishWaterPress();
    }
  }
}
