// ==============================================================================
// 📌 הגדרת פינים (GPIO Assignment - ESP32-C3 SuperMini)
// ==============================================================================
// • GPIO 3 -> משדר אינפרא-אדום (IR LED / Transmitter):
//             שליחת אותות לשליטה במאוורר התקרה ובתאורה.
// • GPIO 2 -> מקלט אינפרא-אדום (IR Receiver / VS1838B):
//             קליטה והקלטת האותות מהשלט המקורי (פתוח לקליטה ברקע).
// • GPIO 8 -> נורית LED מובנית בלוח SuperMini:
//             חיווי קליטה ושידור אינפרא-אדום (Active LOW).
// ==============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// מצב עבודה מקומי ללא WiFi / MQTT (להקלטת שלט ובדיקות שידור דרך Serial Monitor בלבד)
// שנה ל-false כאשר תחבר את הבקר לרשת הביתית ול-Home Assistant (Raspberry Pi).
#define STANDALONE_IR_MODE true

// הגדרת פיני IR לספריית IRremote
#define IR_SEND_PIN         3   // פין שידור IR
#define IR_RECEIVE_PIN      2   // פין קליטת IR
#define ONBOARD_LED_PIN     8   // נורית חיווי מובנית

#include <IRremote.hpp>

// ==============================================================================
// 📡 הגדרת פקודות ה-IR עבור מאוורר התקרה
// ==============================================================================
// לאחר שתקליט את השלט המקורי דרך ה-Serial Monitor (קצב 115200),
// עדכן כאן את הפרוטוקול, הכתובת (address) והפקודה (command) עבור כל כפתור:
// ==============================================================================
struct IRCode {
    decode_type_t protocol;               // סוג הפרוטוקול (NEC, SONY, PULSE_DISTANCE, PULSE_WIDTH וכו')
    uint16_t address;                     // כתובת השלט (לפרוטוקולים תקניים)
    uint16_t command;                     // קוד הפקודה (לפרוטוקולים תקניים)
    IRDecodedRawDataType rawData;         // מידע גולמי בביטים (לפרוטוקול PULSE_DISTANCE / PULSE_WIDTH)
    uint8_t bits;                         // מספר ביטים (לפרוטוקול PULSE_DISTANCE / PULSE_WIDTH)
    uint8_t flags;                        // PROTOCOL_IS_LSB_FIRST או PROTOCOL_IS_MSB_FIRST
    DistanceWidthTimingInfoStruct timing; // תזמונים במיקרו-שניות
};

// קודי שלט המאוורר (הוקלטו ואומתו מהשלט המקורי):
IRCode CODE_FAN_OFF      = { OTHER, 0x0000, 0x00E9 }; // כיבוי מאוורר (0)
IRCode CODE_FAN_LOW      = { OTHER, 0x0000, 0x00BC }; // מהירות נמוכה (1)
IRCode CODE_FAN_MED      = { OTHER, 0x0000, 0x007B }; // מהירות בינונית (2)
IRCode CODE_FAN_HIGH     = { OTHER, 0x0000, 0x00EC }; // מהירות גבוהה (3)
IRCode CODE_LIGHT_TOGGLE = { OTHER, 0x0000, 0x008C }; // הדלקה/כיבוי מנורה (light)

// ==============================================================================
// נושאי MQTT מול Home Assistant
// ==============================================================================
#define MQTT_TOPIC_AVAILABILITY          "smartHome/ceiling_fan/status"

// ערוצי שליטה במאוורר
#define MQTT_FAN_CMD                     "smartHome/ceiling_fan/set"
#define MQTT_FAN_STATE                   "smartHome/ceiling_fan/state"
#define MQTT_FAN_SPEED_CMD               "smartHome/ceiling_fan/speed/set"
#define MQTT_FAN_SPEED_STATE             "smartHome/ceiling_fan/speed/state"

// ערוצי שליטה בתאורה
#define MQTT_LIGHT_CMD                   "smartHome/ceiling_fan/light/set"
#define MQTT_LIGHT_STATE                 "smartHome/ceiling_fan/light/state"
#define MQTT_LIGHT_TOGGLE_CMD            "smartHome/ceiling_fan/light/toggle"

// ערוצי Auto-Discovery ל-Home Assistant
#define MQTT_DISCOVERY_FAN               "homeassistant/fan/ceiling_fan/config"
#define MQTT_DISCOVERY_LIGHT             "homeassistant/light/ceiling_fan_light/config"
#define MQTT_DISCOVERY_LIGHT_BTN         "homeassistant/button/ceiling_fan_light_toggle/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ==============================================================================
// משתני מצב
// ==============================================================================
bool isFanOn = false;
String currentFanSpeed = "off"; // off, low, medium, high
bool isLightOn = false;         // מעקב אחר מצב התאורה (כי הלחצן בשלט הוא Toggle)

unsigned long lastReconnectAttempt = 0;
unsigned long ledOffAtMillis = 0;

// אחסון האות האחרון שהוקלט מהשלט לצורך בדיקת שידור חוזר (פקודת replay / r)
bool hasLastRecordedIR = false;
IRData lastRecordedIR;
uint8_t lastRawTicks[RAW_BUFFER_LENGTH];
uint16_t lastRawLen = 0;

bool hasLastFanCode = false;
uint8_t lastFanCode = 0;
unsigned long lastFanSeenMs = 0;

// עזר מאוחד להדלקת/כיבוי לד וחידוש קליטה סביב כל שידור IR
void beginIRTransmit() {
  digitalWrite(ONBOARD_LED_PIN, LOW); // Active LOW
  IrReceiver.stop();                  // עצירה זמנית כדי לא לקלוט את השידור של עצמנו
}

void endIRTransmit() {
  delay(60);
  IrReceiver.start();                 // הפעלה מחדש של המקלט לקליטה
  digitalWrite(ONBOARD_LED_PIN, HIGH);
}

void publishMqttIfConnected(const char* topic, const char* payload, bool retained = true) {
#if !STANDALONE_IR_MODE
  if (mqttClient.connected()) {
    mqttClient.publish(topic, payload, retained);
  }
#else
  (void)topic;
  (void)payload;
  (void)retained;
#endif
}

// ==============================================================================
// שידור ופענוח פרוטוקול ייעודי של שלט מאוורר התקרה (5150us + 16-bit byte/~byte)
// ==============================================================================
void sendCeilingFanCode(uint8_t cmdByte, uint8_t frameCount = 5) {
  if (frameCount < 1) frameCount = 1;
  if (frameCount > 15) frameCount = 15;

  // פתיח התעוררות (Wakeup/AGC burst) תואם במדויק ללחיצה מהשלט המקורי + השהייה קצרה לפני החבילות
  static const uint16_t FAN_PREAMBLE[24] = {
    1260, 420,  1260, 420,
     420, 1260,  420, 1260,  420, 1260,  420, 1260,
     420, 1260,  420, 1260,  420, 1260,  420, 1260,
     420, 1260,  420, 9000
  };

  uint16_t rawBuf[24 + 15 * 34];
  uint16_t idx = 0;
  for (uint8_t i = 0; i < 24; i++) {
    rawBuf[idx++] = FAN_PREAMBLE[i];
  }

  uint16_t frame16 = ((uint16_t)cmdByte << 8) | (uint8_t)(~cmdByte);
  for (uint8_t f = 0; f < frameCount; f++) {
    rawBuf[idx++] = 5150; // Header MARK
    for (int b = 15; b >= 0; b--) {
      bool bitOne = ((frame16 >> b) & 1) != 0;
      if (bitOne) {
        rawBuf[idx++] = 420;  // SPACE
        rawBuf[idx++] = 1260; // MARK
      } else {
        rawBuf[idx++] = 1260; // SPACE
        rawBuf[idx++] = 420;  // MARK
      }
    }
    rawBuf[idx++] = 420; // Trailing SPACE
  }

  beginIRTransmit();
  Serial.printf("[FAN SEND] Code: 0x%02X (frame: 0x%04X, frames=%u)\n",
                cmdByte, frame16, frameCount);
  IrSender.sendRaw(rawBuf, idx, 38);
  endIRTransmit();
}

bool decodeCeilingFanFrame(uint8_t* outCode, uint16_t* outFull16) {
  IRRawlenType len = IrReceiver.decodedIRData.rawlen;
  if (len < 36) {
    return false;
  }

  // אינדקסים אי-זוגיים ב-rawbuf הם MARK, וזוגיים הם SPACE
  for (IRRawlenType i = 1; i + 33 < len; i += 2) {
    uint32_t headerMarkUs = (uint32_t)IrReceiver.irparams.rawbuf[i] * MICROS_PER_TICK;
    if (headerMarkUs < 3800 || headerMarkUs > 6500) {
      continue;
    }

    uint16_t val16 = 0;
    bool ok = true;
    for (uint8_t bit = 0; bit < 16; bit++) {
      uint32_t spUs = (uint32_t)IrReceiver.irparams.rawbuf[i + 1 + bit * 2] * MICROS_PER_TICK;
      uint32_t mkUs = (uint32_t)IrReceiver.irparams.rawbuf[i + 2 + bit * 2] * MICROS_PER_TICK;

      bool spShort = (spUs >= 200 && spUs <= 750);
      bool spLong  = (spUs >= 900 && spUs <= 1650);
      bool mkShort = (mkUs >= 200 && mkUs <= 750);
      bool mkLong  = (mkUs >= 900 && mkUs <= 1650);

      val16 <<= 1;
      if (spShort && mkLong) {
        val16 |= 1;
      } else if (spLong && mkShort) {
        // bit is 0
      } else {
        ok = false;
        break;
      }
    }

    if (ok) {
      uint8_t hi = (uint8_t)(val16 >> 8);
      uint8_t lo = (uint8_t)(val16 & 0xFF);
      if (hi == (uint8_t)(~lo)) {
        *outCode = hi;
        *outFull16 = val16;
        return true;
      }
    }
  }
  return false;
}

// ==============================================================================
// 🛠️ פונקציית שידור פקודת IR
// ==============================================================================
void sendIR(const IRCode& code, int_fast8_t repeats = 0) {
  if (code.protocol == OTHER) {
    uint8_t frames = (repeats > 0) ? (uint8_t)repeats : 5;
    sendCeilingFanCode((uint8_t)code.command, frames);
    return;
  }

  beginIRTransmit();

  if (code.protocol == PULSE_DISTANCE || code.protocol == PULSE_WIDTH) {
    Serial.printf("[IR SEND] Protocol: %s (%d), Raw: 0x%llX, Bits: %u, Repeats: %d\n",
                  getProtocolString(code.protocol), code.protocol,
                  (unsigned long long)code.rawData, code.bits, repeats);
    IrSender.sendPulseDistanceWidth(
        38,
        code.timing.HeaderMarkMicros,
        code.timing.HeaderSpaceMicros,
        code.timing.OneMarkMicros,
        code.timing.OneSpaceMicros,
        code.timing.ZeroMarkMicros,
        code.timing.ZeroSpaceMicros,
        code.rawData,
        code.bits,
        code.flags,
        20,
        repeats);
  } else {
    Serial.printf("[IR SEND] Protocol: %s (%d), Address: 0x%04X, Command: 0x%04X, Repeats: %d\n",
                  getProtocolString(code.protocol), code.protocol, code.address, code.command, repeats);
    if (IrSender.write(code.protocol, code.address, code.command, repeats) == 0) {
      Serial.println("[IR SEND] Protocol not supported by write(), falling back to NEC.");
      IrSender.sendNEC(code.address, code.command, repeats);
    }
  }

  endIRTransmit();
}

// שידור חוזר של האות האחרון שהוקלט מהשלט (כולל פרוטוקול המאוורר / PULSE_DISTANCE / RAW)
void replayLastIR(int_fast8_t repeats = 0) {
  if (hasLastFanCode) {
    uint8_t frames = (repeats > 0) ? (uint8_t)repeats : 5;
    sendCeilingFanCode(lastFanCode, frames);
    return;
  }

  if (!hasLastRecordedIR) {
    Serial.println("[IR REPLAY] No IR signal recorded yet. Press a remote button first.");
    return;
  }

  beginIRTransmit();
  Serial.printf("[IR REPLAY] Re-sending last recorded signal (%s, repeats=%d)...\n",
                getProtocolString(lastRecordedIR.protocol), repeats);

  if (lastRecordedIR.protocol == PULSE_DISTANCE || lastRecordedIR.protocol == PULSE_WIDTH) {
    uint8_t msbFlag = (lastRecordedIR.flags & IRDATA_FLAGS_IS_MSB_FIRST)
                        ? PROTOCOL_IS_MSB_FIRST
                        : PROTOCOL_IS_LSB_FIRST;
    IrSender.sendPulseDistanceWidthFromArray(
        38, &lastRecordedIR.DistanceWidthTimingInfo,
        lastRecordedIR.decodedRawDataArray, lastRecordedIR.numberOfBits, msbFlag, 20, repeats);
  } else if (lastRecordedIR.protocol == UNKNOWN) {
    if (lastRawLen > 0) {
      for (int_fast8_t i = 0; i <= repeats; i++) {
        IrSender.sendRaw(lastRawTicks, lastRawLen, 38);
        if (i < repeats) delay(20);
      }
    } else {
      Serial.println("[IR REPLAY] No raw timing buffer available.");
    }
  } else {
    IrSender.write(&lastRecordedIR, repeats);
  }

  endIRTransmit();
}

// קביעת מהירות מאוורר
void setFanSpeed(String speed) {
  speed.toLowerCase();

  if (speed == "off") {
    sendIR(CODE_FAN_OFF);
    isFanOn = false;
    currentFanSpeed = "off";
  } else if (speed == "low") {
    sendIR(CODE_FAN_LOW);
    isFanOn = true;
    currentFanSpeed = "low";
  } else if (speed == "medium" || speed == "med") {
    sendIR(CODE_FAN_MED);
    isFanOn = true;
    currentFanSpeed = "medium";
  } else if (speed == "high") {
    sendIR(CODE_FAN_HIGH);
    isFanOn = true;
    currentFanSpeed = "high";
  }

  // דיווח סטטוסים מעודכנים ל-Home Assistant (אם מחובר)
  publishMqttIfConnected(MQTT_FAN_STATE, isFanOn ? "ON" : "OFF", true);
  publishMqttIfConnected(MQTT_FAN_SPEED_STATE, currentFanSpeed.c_str(), true);

  Serial.printf("[Ceiling Fan] Speed set to: %s (Fan State: %s)\n",
                currentFanSpeed.c_str(), isFanOn ? "ON" : "OFF");
}

// הפעלה/כיבוי מאוורר
void setFanPower(bool enable) {
  if (enable) {
    if (!isFanOn) {
      // אם המאוורר היה כבוי, מפעילים במהירות בינונית כברירת מחדל
      setFanSpeed("medium");
    }
  } else {
    setFanSpeed("off");
  }
}

// שליטה בתאורת המאוורר (Toggle חכם)
void setLightPower(bool enable) {
  if (isLightOn != enable) {
    // שליחת פולס Toggle רק אם המצב המבוקש שונה מהמצב הנוכחי
    sendIR(CODE_LIGHT_TOGGLE);
    isLightOn = enable;
    publishMqttIfConnected(MQTT_LIGHT_STATE, isLightOn ? "ON" : "OFF", true);
    Serial.printf("[Ceiling Fan] Light turned: %s\n", isLightOn ? "ON" : "OFF");
  } else {
    Serial.println("[Ceiling Fan] Light is already in requested state.");
  }
}

// היפוך תאורה ידני (במידה ושונה ישירות בשלט הפיזי)
void toggleLight() {
  sendIR(CODE_LIGHT_TOGGLE);
  isLightOn = !isLightOn;
  publishMqttIfConnected(MQTT_LIGHT_STATE, isLightOn ? "ON" : "OFF", true);
  Serial.printf("[Ceiling Fan] Light toggled manually to: %s\n", isLightOn ? "ON" : "OFF");
}

// ==============================================================================
// שליחת הגדרות Auto-Discovery ל-Home Assistant
// ==============================================================================
void publishDiscoveryConfig() {
  // 1. ישות מאוורר (Fan) עם מהירויות
  {
    JsonDocument doc;
    doc["name"] = "מאוורר תקרה";
    doc["unique_id"] = "esp32c3_ceiling_fan";
    doc["cmd_t"] = MQTT_FAN_CMD;
    doc["stat_t"] = MQTT_FAN_STATE;
    doc["pr_mode_cmd_t"] = MQTT_FAN_SPEED_CMD;
    doc["pr_mode_stat_t"] = MQTT_FAN_SPEED_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["icon"] = "mdi:fan";

    JsonArray modes = doc["pr_modes"].to<JsonArray>();
    modes.add("off");
    modes.add("low");
    modes.add("medium");
    modes.add("high");

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_ceiling_fan_controller");
    devObj["name"] = "מאוורר תקרה חכם (אינפרא אדום)";
    devObj["model"] = "ESP32-C3 SuperMini IR Controller";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[768];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_FAN, (const uint8_t*)buffer, len, true);
  }

  // 2. ישות תאורת המאוורר (Light)
  {
    JsonDocument doc;
    doc["name"] = "תאורת מאוורר תקרה";
    doc["unique_id"] = "esp32c3_ceiling_fan_light";
    doc["cmd_t"] = MQTT_LIGHT_CMD;
    doc["stat_t"] = MQTT_LIGHT_STATE;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["pl_on"] = "ON";
    doc["pl_off"] = "OFF";
    doc["icon"] = "mdi:ceiling-fan-light";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_ceiling_fan_controller");
    devObj["name"] = "מאוורר תקרה חכם (אינפרא אדום)";
    devObj["model"] = "ESP32-C3 SuperMini IR Controller";
    devObj["manufacturer"] = "DIY SmartHome";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_LIGHT, (const uint8_t*)buffer, len, true);
  }

  // 3. כפתור היפוך תאורה ידני (Button) לסנכרון מהיר
  {
    JsonDocument doc;
    doc["name"] = "היפוך תאורה (Toggle)";
    doc["unique_id"] = "esp32c3_ceiling_fan_light_toggle_btn";
    doc["cmd_t"] = MQTT_LIGHT_TOGGLE_CMD;
    doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
    doc["payload_press"] = "TOGGLE";
    doc["icon"] = "mdi:light-switch";

    JsonObject devObj = doc["device"].to<JsonObject>();
    JsonArray ids = devObj["identifiers"].to<JsonArray>();
    ids.add("esp32c3_ceiling_fan_controller");
    devObj["name"] = "מאוורר תקרה חכם (אינפרא אדום)";

    char buffer[512];
    size_t len = serializeJson(doc, buffer);
    mqttClient.publish(MQTT_DISCOVERY_LIGHT_BTN, (const uint8_t*)buffer, len, true);
  }

  Serial.println("[MQTT] Auto-discovery configs sent to Home Assistant.");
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

  // הפעלה/כיבוי כללי של המאוורר
  if (topicStr == MQTT_FAN_CMD) {
    if (message.equalsIgnoreCase("ON") || message == "1") {
      setFanPower(true);
    } else if (message.equalsIgnoreCase("OFF") || message == "0") {
      setFanPower(false);
    }
  }
  // קביעת מהירות מאוורר (off, low, medium, high)
  else if (topicStr == MQTT_FAN_SPEED_CMD) {
    setFanSpeed(message);
  }
  // שליטה בתאורה
  else if (topicStr == MQTT_LIGHT_CMD) {
    if (message.equalsIgnoreCase("ON") || message == "1") {
      setLightPower(true);
    } else if (message.equalsIgnoreCase("OFF") || message == "0") {
      setLightPower(false);
    }
  }
  // היפוך תאורה ידני
  else if (topicStr == MQTT_LIGHT_TOGGLE_CMD) {
    toggleLight();
  }
}

// ==============================================================================
// 🎯 האזנה והקלטת אותות מהשלט המקורי (Learning Mode)
// ==============================================================================
void checkIRReceiver() {
  if (!IrReceiver.decode()) {
    return;
  }

  // נורית מהבהבת לאישור קליטה (כיבוי לא-חוסם ב-loop)
  digitalWrite(ONBOARD_LED_PIN, LOW);
  ledOffAtMillis = millis() + 80;

  // 1. בדיקה ראשונה: האם מדובר בפרוטוקול הייעודי של שלט המאוורר
  uint8_t fanCode = 0;
  uint16_t fanFull16 = 0;
  if (decodeCeilingFanFrame(&fanCode, &fanFull16)) {
    unsigned long now = millis();
    if (hasLastFanCode && fanCode == lastFanCode && (now - lastFanSeenMs) < 400) {
      lastFanSeenMs = now;
      IrReceiver.resume();
      return;
    }

    hasLastFanCode = true;
    lastFanCode = fanCode;
    lastFanSeenMs = now;

    Serial.println("\n=======================================================");
    Serial.printf("[FAN REMOTE] Button code: 0x%02X (frame: 0x%04X)\n", fanCode, fanFull16);
    Serial.printf("Copy-paste into main.cpp: { OTHER, 0x0000, 0x00%02X }\n", fanCode);
    Serial.println("Tip: Type 'r' in Serial Monitor to test sending this code!");
    Serial.println("=======================================================\n");

    IrReceiver.resume();
    return;
  }

  // 2. אחרת: סינון רעש קצר, חזרות או שאריות זנב מיד לאחר חבילת מאוורר
  bool isRepeat = (IrReceiver.decodedIRData.flags & (IRDATA_FLAGS_IS_REPEAT | IRDATA_FLAGS_IS_AUTO_REPEAT)) != 0;
  bool isShortNoise = (IrReceiver.decodedIRData.protocol == UNKNOWN && IrReceiver.decodedIRData.rawlen < 8);
  bool isFanTail = (hasLastFanCode && (millis() - lastFanSeenMs) < 400 && IrReceiver.decodedIRData.rawlen < 40);

  if (isShortNoise || isRepeat || isFanTail) {
    IrReceiver.resume();
    return;
  }

  hasLastFanCode = false;
  // שמירת האות האחרון לצורך בדיקת replay מה-Serial Monitor
  lastRecordedIR = IrReceiver.decodedIRData;
  hasLastRecordedIR = true;
  if (IrReceiver.decodedIRData.protocol == UNKNOWN && IrReceiver.decodedIRData.rawlen > 1) {
    lastRawLen = IrReceiver.decodedIRData.rawlen - 1;
    IrReceiver.compensateAndStoreIRResultInArray(lastRawTicks);
  } else {
    lastRawLen = 0;
  }

  Serial.println("\n=======================================================");
  Serial.println("[IR RECEIVER] Signal captured!");
  Serial.println("=======================================================");

  IrReceiver.printIRResultShort(&Serial);
  IrReceiver.printIRSendUsage(&Serial);
  IrReceiver.printIRResultRawFormatted(&Serial, true);

  Serial.printf("Protocol : %s (%d)\n",
                getProtocolString(IrReceiver.decodedIRData.protocol),
                IrReceiver.decodedIRData.protocol);

  if (IrReceiver.decodedIRData.protocol == PULSE_DISTANCE ||
      IrReceiver.decodedIRData.protocol == PULSE_WIDTH) {
    const DistanceWidthTimingInfoStruct& t = IrReceiver.decodedIRData.DistanceWidthTimingInfo;
    const char* protoName = (IrReceiver.decodedIRData.protocol == PULSE_DISTANCE)
                              ? "PULSE_DISTANCE"
                              : "PULSE_WIDTH";
    const char* bitOrder = (IrReceiver.decodedIRData.flags & IRDATA_FLAGS_IS_MSB_FIRST)
                             ? "PROTOCOL_IS_MSB_FIRST"
                             : "PROTOCOL_IS_LSB_FIRST";

    Serial.println("-------------------------------------------------------");
    Serial.println("Copy-paste this into CODE_FAN_... at the top of main.cpp:");
    Serial.printf("{ %s, 0, 0, 0x%llXULL, %u, %s, {%u, %u, %u, %u, %u, %u} }\n",
                  protoName,
                  (unsigned long long)IrReceiver.decodedIRData.decodedRawData,
                  IrReceiver.decodedIRData.numberOfBits,
                  bitOrder,
                  t.HeaderMarkMicros, t.HeaderSpaceMicros,
                  t.OneMarkMicros, t.OneSpaceMicros,
                  t.ZeroMarkMicros, t.ZeroSpaceMicros);
  } else if (IrReceiver.decodedIRData.protocol != UNKNOWN) {
    Serial.printf("Address  : 0x%04X\n", IrReceiver.decodedIRData.address);
    Serial.printf("Command  : 0x%04X\n", IrReceiver.decodedIRData.command);
    Serial.println("-------------------------------------------------------");
    Serial.println("Copy-paste this into CODE_FAN_... at the top of main.cpp:");
    Serial.printf("{ (decode_type_t)%d, 0x%04X, 0x%04X }  // %s\n",
                  IrReceiver.decodedIRData.protocol,
                  IrReceiver.decodedIRData.address,
                  IrReceiver.decodedIRData.command,
                  getProtocolString(IrReceiver.decodedIRData.protocol));
  }

  Serial.println("Tip: Type 'r' (or 'r 2' for repeats) in Serial Monitor to re-send.");
  Serial.println("=======================================================\n");

  // חזרה מיידית להאזנה לאות הבא (ללא delay כדי לא לאבד חלק שני של פקודה)
  IrReceiver.resume();
}

// ==============================================================================
// 💬 שליטה ובדיקות דרך ה-Serial Monitor (ללא צורך ב-WiFi / Raspberry Pi)
// ==============================================================================
void printSerialHelp() {
  Serial.println("\n--- Serial Monitor Test Commands ---");
  Serial.println("  r / replay [frames]       -> Re-send last captured signal (e.g. 'r' or 'r 8')");
  Serial.println("  fan <hex>                 -> Send ceiling fan byte code (e.g. 'fan E9' or 'fan 0xBC')");
  Serial.println("  0 / off                   -> Send CODE_FAN_OFF");
  Serial.println("  1 / low                   -> Send CODE_FAN_LOW");
  Serial.println("  2 / med / medium          -> Send CODE_FAN_MED");
  Serial.println("  3 / high                  -> Send CODE_FAN_HIGH");
  Serial.println("  l / light / toggle        -> Send CODE_LIGHT_TOGGLE");
  Serial.println("  send <proto> <addr> <cmd> -> Manual standard IR send (e.g. 'send 7 0x01 0x10')");
  Serial.println("  help / ?                  -> Show this command list");
  Serial.println("------------------------------------\n");
}

void handleSerialCommands() {
  if (!Serial.available()) {
    return;
  }

  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd.length() == 0) {
    return;
  }

  String lower = cmd;
  lower.toLowerCase();

  if (lower == "help" || lower == "?") {
    printSerialHelp();
  } else if (lower == "r" || lower == "replay") {
    replayLastIR(0);
  } else if (lower.startsWith("r ") || lower.startsWith("replay ")) {
    int spaceIdx = lower.indexOf(' ');
    int reps = lower.substring(spaceIdx + 1).toInt();
    if (reps < 0) reps = 0;
    if (reps > 10) reps = 10;
    replayLastIR((int_fast8_t)reps);
  } else if (lower == "0" || lower == "off") {
    setFanSpeed("off");
  } else if (lower == "1" || lower == "low") {
    setFanSpeed("low");
  } else if (lower == "2" || lower == "med" || lower == "medium") {
    setFanSpeed("medium");
  } else if (lower == "3" || lower == "high") {
    setFanSpeed("high");
  } else if (lower == "l" || lower == "light" || lower == "toggle") {
    toggleLight();
  } else if (lower.startsWith("fan ")) {
    unsigned int fanHex = 0;
    if (sscanf(cmd.c_str() + 4, "%x", &fanHex) == 1 && fanHex <= 0xFF) {
      sendCeilingFanCode((uint8_t)fanHex, 5);
    } else {
      Serial.println("[SERIAL] Usage: fan <hex_byte> (e.g. 'fan E9' or 'fan 0xBC')");
    }
  } else if (lower.startsWith("send ")) {
    int protoNum = 0;
    unsigned int addr = 0;
    unsigned int command = 0;
    if (sscanf(cmd.c_str() + 5, "%i %i %i", &protoNum, &addr, &command) == 3) {
      IRCode customCode = { (decode_type_t)protoNum, (uint16_t)addr, (uint16_t)command };
      sendIR(customCode);
    } else {
      Serial.println("[SERIAL] Usage: send <proto_num> <addr_hex> <cmd_hex> (e.g. send 7 0x01 0x10)");
    }
  } else {
    Serial.printf("[SERIAL] Unknown command: '%s' (type 'help' for commands)\n", cmd.c_str());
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
  String clientId = "ESP32C3-CeilingFan-";
  clientId += String(random(0xffff), HEX);

  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD, 
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);

    // הרשמה לערוצי השליטה
    mqttClient.subscribe(MQTT_FAN_CMD);
    mqttClient.subscribe(MQTT_FAN_SPEED_CMD);
    mqttClient.subscribe(MQTT_LIGHT_CMD);
    mqttClient.subscribe(MQTT_LIGHT_TOGGLE_CMD);

    publishDiscoveryConfig();

    // דיווח סטטוס נוכחי
    mqttClient.publish(MQTT_FAN_STATE, isFanOn ? "ON" : "OFF", true);
    mqttClient.publish(MQTT_FAN_SPEED_STATE, currentFanSpeed.c_str(), true);
    mqttClient.publish(MQTT_LIGHT_STATE, isLightOn ? "ON" : "OFF", true);

    return true;
  } else {
    Serial.printf(" Failed, rc=%d. Will retry soon.\n", mqttClient.state());
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500); // אתחול CDC USB ב-ESP32-C3 SuperMini

  Serial.println("\n=======================================================");
  Serial.println("  SmartHome - Ceiling Fan IR Controller               ");
  Serial.println("  ESP32-C3 SuperMini                                   ");
  Serial.println("  GPIO 3: IR Transmitter (Send)                       ");
  Serial.println("  GPIO 2: IR Receiver (Learn/Record)                  ");
  Serial.println("=======================================================");

  pinMode(ONBOARD_LED_PIN, OUTPUT);
  digitalWrite(ONBOARD_LED_PIN, HIGH); // כבוי באתחול (Active LOW)

  // אתחול משדר ומקלט אינפרא-אדום (ללא LED feedback של הספרייה כי אנו שולטים ב-GPIO 8 ידנית)
  IrSender.begin(IR_SEND_PIN);
  IrReceiver.begin(IR_RECEIVE_PIN, DISABLE_LED_FEEDBACK);

  Serial.println("[IR] Receiver is active. Point your remote and press any button to record!");

#if STANDALONE_IR_MODE
  Serial.println("[MODE] Standalone IR test/record mode (WiFi / MQTT disabled).");
  printSerialHelp();
#else
  setupWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    setupOTA();
  }

  mqttClient.setServer(MQTT_BROKER_IP, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(768);
#endif
}

void loop() {
  // כיבוי נורית החיווי בצורה לא-חוסמת
  if (ledOffAtMillis != 0 && (long)(millis() - ledOffAtMillis) >= 0) {
    digitalWrite(ONBOARD_LED_PIN, HIGH);
    ledOffAtMillis = 0;
  }

  // האזנה רציפה לאותות IR מהשלט המקורי וטיפול בפקודות Serial Monitor
  checkIRReceiver();
  handleSerialCommands();

#if !STANDALONE_IR_MODE
  // בדיקת חיבור WiFi (לא חוסם את קליטת/שידור ה-IR)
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

  // בדיקת חיבור MQTT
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
#endif
}
