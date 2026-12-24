// ==============================================================================
// הגדרת פינים (GPIO Assignment - ESP32-C3 SuperMini)
// ==============================================================================
// - GPIO 3 -> משדר אינפרא-אדום (IR LED / Transmitter):
//             שליחת פקודות שליטה למזגן.
// - GPIO 2 -> מקלט אינפרא-אדום (IR Receiver / VS1838B):
//             קליטה והקלטת האותות מהשלט המקורי של המזגן.
// - GPIO 8 -> נורית LED מובנית בלוח SuperMini:
//             חיווי קליטה ושידור אינפרא-אדום (Active LOW).
// ==============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "common/config.h"
#include "common/ota.h"

// מצב עבודה מקומי ללא WiFi / MQTT (להקלטת שלט המזגן ובדיקות שידור דרך Serial Monitor)
// שנה ל-false כאשר תחבר את הבקר לרשת הביתית ול-Home Assistant (Raspberry Pi).
#define STANDALONE_IR_MODE true

// הגדרת פיני IR לספריית IRremote
#define IR_SEND_PIN         3   // פין שידור IR
#define IR_RECEIVE_PIN      2   // פין קליטת IR
#define ONBOARD_LED_PIN     8   // נורית חיווי מובנית

#include <IRremote.hpp>

// ==============================================================================
// הגדרות פרוטוקול Coolix 24-bit עבור המזגן (אומת מול השלט המקורי)
// ==============================================================================
#define COOLIX_OFF_CODE   0xB27BE0UL
#define COOLIX_TEMP_MIN   17
#define COOLIX_TEMP_MAX   30

// טבלת המרת טמפרטורה (17°C - 30°C) ל-4 ביטים עליונים בבית השלישי של Coolix
static const uint8_t COOLIX_TEMP_NIBBLE[14] = {
  0x0, // 17C
  0x1, // 18C
  0x3, // 19C
  0x2, // 20C (אומת)
  0x6, // 21C
  0x7, // 22C (אומת)
  0x5, // 23C (אומת)
  0x4, // 24C
  0xC, // 25C (אומת)
  0xD, // 26C
  0x9, // 27C
  0x8, // 28C
  0xA, // 29C
  0xB  // 30C
};

// ==============================================================================
// נושאי MQTT מול Home Assistant (ישות Climate)
// ==============================================================================
#define MQTT_TOPIC_AVAILABILITY          "smartHome/ac/status"

#define MQTT_AC_MODE_CMD                 "smartHome/ac/mode/set"
#define MQTT_AC_MODE_STATE               "smartHome/ac/mode/state"
#define MQTT_AC_TEMP_CMD                 "smartHome/ac/temp/set"
#define MQTT_AC_TEMP_STATE               "smartHome/ac/temp/state"
#define MQTT_AC_FAN_CMD                  "smartHome/ac/fan/set"
#define MQTT_AC_FAN_STATE                "smartHome/ac/fan/state"

#define MQTT_DISCOVERY_AC                "homeassistant/climate/air_conditioner/config"

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ==============================================================================
// משתני מצב
// ==============================================================================
String currentMode = "off";     // off, auto, cool, heat, dry, fan_only
int currentTemp = 24;           // 17 - 30
String currentFanMode = "auto"; // auto, low, medium, high

unsigned long lastReconnectAttempt = 0;
unsigned long ledOffAtMillis = 0;

// אחסון האות האחרון שהוקלט מהשלט לצורך בדיקת replay
bool hasLastRecordedIR = false;
IRData lastRecordedIR;
uint8_t lastRawTicks[RAW_BUFFER_LENGTH];
uint16_t lastRawLen = 0;

bool hasLastCoolix = false;
uint32_t lastCoolixCode = 0;

// ==============================================================================
// עזרי שידור ופרסום MQTT
// ==============================================================================
void beginIRTransmit() {
  digitalWrite(ONBOARD_LED_PIN, LOW); // Active LOW
  IrReceiver.stop();                  // עצירה זמנית כדי לא לקלוט את השידור של עצמנו
}

void endIRTransmit() {
  delay(60);
  IrReceiver.start();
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
// מפענח ומשדר Coolix (48 ביט = 3 בתים + משלים לכל בית, משודר פעמיים)
// ==============================================================================
void sendCoolix24(uint32_t code24, const char* label = "COOLIX") {
  if (code24 == 0) {
    Serial.printf("[AC SEND] '%s' is not configured yet.\n", label);
    return;
  }

  uint8_t b0 = (uint8_t)((code24 >> 16) & 0xFF);
  uint8_t b2 = (uint8_t)((code24 >> 8) & 0xFF);
  uint8_t b4 = (uint8_t)(code24 & 0xFF);
  uint8_t bytes6[6] = { b0, (uint8_t)(~b0), b2, (uint8_t)(~b2), b4, (uint8_t)(~b4) };

  // שתי מסגרות זהות (99 + 100 = 199 ערכי מיקרו-שניות) בתדר 38kHz
  uint16_t rawBuf[199];
  uint16_t idx = 0;

  for (uint8_t frame = 0; frame < 2; frame++) {
    rawBuf[idx++] = 4400; // Header MARK
    rawBuf[idx++] = 4400; // Header SPACE
    for (uint8_t byteIdx = 0; byteIdx < 6; byteIdx++) {
      uint8_t val = bytes6[byteIdx];
      for (int bit = 7; bit >= 0; bit--) {
        rawBuf[idx++] = 550; // Bit MARK
        rawBuf[idx++] = ((val >> bit) & 1) ? 1600 : 540;
      }
    }
    rawBuf[idx++] = 550; // Stop MARK
    if (frame == 0) {
      rawBuf[idx++] = 5200; // Gap SPACE between the two frames
    }
  }

  beginIRTransmit();
  Serial.printf("[AC COOLIX SEND] %s | Code: 0x%06lX (Bytes: %02X %02X %02X)\n",
                label, (unsigned long)code24, b0, b2, b4);
  IrSender.sendRaw(rawBuf, idx, 38);
  endIRTransmit();
}

bool decodeCoolixFrame(uint32_t* outCode24) {
  IRRawlenType len = IrReceiver.decodedIRData.rawlen;
  if (len < 99) {
    return false;
  }

  // אינדקס 1 = Header MARK (~4400us), אינדקס 2 = Header SPACE (~4400us)
  uint32_t hdrMarkUs = (uint32_t)IrReceiver.irparams.rawbuf[1] * MICROS_PER_TICK;
  uint32_t hdrSpaceUs = (uint32_t)IrReceiver.irparams.rawbuf[2] * MICROS_PER_TICK;
  if (hdrMarkUs < 3500 || hdrMarkUs > 5300 || hdrSpaceUs < 3500 || hdrSpaceUs > 5300) {
    return false;
  }

  uint8_t bytes6[6] = {0};
  for (uint8_t bitIdx = 0; bitIdx < 48; bitIdx++) {
    uint32_t mkUs = (uint32_t)IrReceiver.irparams.rawbuf[3 + bitIdx * 2] * MICROS_PER_TICK;
    uint32_t spUs = (uint32_t)IrReceiver.irparams.rawbuf[4 + bitIdx * 2] * MICROS_PER_TICK;
    if (mkUs < 250 || mkUs > 900) {
      return false;
    }

    uint8_t bitVal = 0;
    if (spUs >= 1200 && spUs <= 2100) {
      bitVal = 1;
    } else if (spUs >= 250 && spUs <= 900) {
      bitVal = 0;
    } else {
      return false;
    }

    bytes6[bitIdx / 8] = (uint8_t)((bytes6[bitIdx / 8] << 1) | bitVal);
  }

  // אימות שלושת זוגות המשלים ההופכי (byte == ~complement)
  if (bytes6[0] != (uint8_t)(~bytes6[1]) ||
      bytes6[2] != (uint8_t)(~bytes6[3]) ||
      bytes6[4] != (uint8_t)(~bytes6[5])) {
    return false;
  }

  *outCode24 = ((uint32_t)bytes6[0] << 16) | ((uint32_t)bytes6[2] << 8) | bytes6[4];
  return true;
}

void replayLastIR(int_fast8_t repeats = 0) {
  if (hasLastCoolix) {
    sendCoolix24(lastCoolixCode, "REPLAY");
    return;
  }

  if (!hasLastRecordedIR) {
    Serial.println("[IR REPLAY] No IR signal recorded yet. Press an AC remote button first.");
    return;
  }

  beginIRTransmit();
  Serial.printf("[IR REPLAY] Re-sending last captured signal (%s, bits=%u, repeats=%d)...\n",
                getProtocolString(lastRecordedIR.protocol), lastRecordedIR.numberOfBits, repeats);

  if (lastRecordedIR.protocol == PULSE_DISTANCE || lastRecordedIR.protocol == PULSE_WIDTH) {
    uint8_t msbFlag = (lastRecordedIR.flags & IRDATA_FLAGS_IS_MSB_FIRST)
                        ? PROTOCOL_IS_MSB_FIRST
                        : PROTOCOL_IS_LSB_FIRST;
    IrSender.sendPulseDistanceWidthFromArray(
        38,
        &lastRecordedIR.DistanceWidthTimingInfo,
        lastRecordedIR.decodedRawDataArray,
        lastRecordedIR.numberOfBits,
        msbFlag,
        20,
        repeats);
  } else if (lastRecordedIR.protocol == UNKNOWN) {
    if (lastRawLen > 0) {
      for (int_fast8_t i = 0; i <= repeats; i++) {
        IrSender.sendRaw(lastRawTicks, lastRawLen, 38);
        if (i < repeats) delay(30);
      }
    } else {
      Serial.println("[IR REPLAY] No raw timing buffer available.");
    }
  } else {
    IrSender.write(&lastRecordedIR, repeats);
  }

  endIRTransmit();
}

// ==============================================================================
// חישוב קוד Coolix מלא לפי מצב, טמפרטורה ועוצמת מאוורר
// ==============================================================================
uint32_t buildCoolixCode(const String& mode, int temp, const String& fanMode) {
  if (mode == "off") {
    return COOLIX_OFF_CODE;
  }

  int clampedTemp = temp;
  if (clampedTemp < COOLIX_TEMP_MIN) clampedTemp = COOLIX_TEMP_MIN;
  if (clampedTemp > COOLIX_TEMP_MAX) clampedTemp = COOLIX_TEMP_MAX;

  uint8_t tempNib = COOLIX_TEMP_NIBBLE[clampedTemp - COOLIX_TEMP_MIN];
  uint8_t modeNib = 0x0; // ברירת מחדל: cool
  uint8_t fanByte = 0xBF; // ברירת מחדל: auto ב-cool/heat

  if (fanMode == "low") {
    fanByte = 0x9F;
  } else if (fanMode == "medium" || fanMode == "med") {
    fanByte = 0x5F;
  } else if (fanMode == "high") {
    fanByte = 0x3F;
  } else {
    fanByte = 0xBF;
  }

  if (mode == "cool") {
    modeNib = 0x0;
  } else if (mode == "dry") {
    modeNib = 0x4;
    fanByte = 0x1F;
  } else if (mode == "auto") {
    modeNib = 0x8;
    fanByte = 0x1F;
  } else if (mode == "heat") {
    modeNib = 0xC;
  } else if (mode == "fan_only") {
    tempNib = 0xE;
    modeNib = 0x4;
  }

  uint8_t stateByte = (uint8_t)((tempNib << 4) | modeNib);
  return ((uint32_t)0xB2 << 16) | ((uint32_t)fanByte << 8) | stateByte;
}

String describeCoolixCode(uint32_t code24) {
  if (code24 == COOLIX_OFF_CODE) {
    return "Mode=OFF";
  }

  uint8_t b0 = (uint8_t)((code24 >> 16) & 0xFF);
  uint8_t b1 = (uint8_t)((code24 >> 8) & 0xFF);
  uint8_t b2 = (uint8_t)(code24 & 0xFF);
  if (b0 != 0xB2) {
    return "Special/Non-state frame";
  }

  const char* fanStr = "unknown";
  if (b1 == 0x9F) fanStr = "low";
  else if (b1 == 0x5F) fanStr = "medium";
  else if (b1 == 0x3F) fanStr = "high";
  else if (b1 == 0xBF) fanStr = "auto";
  else if (b1 == 0x1F) fanStr = "auto/fixed";

  uint8_t tempNib = (b2 >> 4) & 0x0F;
  uint8_t modeNib = b2 & 0x0F;

  int tempC = -1;
  for (int i = 0; i < 14; i++) {
    if (COOLIX_TEMP_NIBBLE[i] == tempNib) {
      tempC = COOLIX_TEMP_MIN + i;
      break;
    }
  }

  const char* modeStr = "unknown";
  if (modeNib == 0x0) modeStr = "cool";
  else if (modeNib == 0x8) modeStr = "auto";
  else if (modeNib == 0xC) modeStr = "heat";
  else if (modeNib == 0x4) modeStr = (tempNib == 0xE) ? "fan_only" : "dry";

  char out[64];
  if (tempC >= 0) {
    snprintf(out, sizeof(out), "Mode=%s, Temp=%dC, Fan=%s", modeStr, tempC, fanStr);
  } else {
    snprintf(out, sizeof(out), "Mode=%s, Fan=%s", modeStr, fanStr);
  }
  return String(out);
}

// ==============================================================================
// לוגיקת בקרת מזגן (שליחת מצב מלא למזגן)
// ==============================================================================
void applyACState() {
  uint32_t code24 = buildCoolixCode(currentMode, currentTemp, currentFanMode);
  String label = currentMode;
  label.toUpperCase();
  sendCoolix24(code24, label.c_str());

  char tempBuf[8];
  snprintf(tempBuf, sizeof(tempBuf), "%d", currentTemp);
  publishMqttIfConnected(MQTT_AC_MODE_STATE, currentMode.c_str(), true);
  publishMqttIfConnected(MQTT_AC_TEMP_STATE, tempBuf, true);
  publishMqttIfConnected(MQTT_AC_FAN_STATE, currentFanMode.c_str(), true);

  Serial.printf("[AC] State: mode=%s, temp=%dC, fan=%s\n",
                currentMode.c_str(), currentTemp, currentFanMode.c_str());
}

// ==============================================================================
// שליחת הגדרות Auto-Discovery ל-Home Assistant
// ==============================================================================
void publishDiscoveryConfig() {
  JsonDocument doc;
  doc["name"] = "מזגן";
  doc["unique_id"] = "esp32c3_air_conditioner";
  doc["avty_t"] = MQTT_TOPIC_AVAILABILITY;
  doc["mode_cmd_t"] = MQTT_AC_MODE_CMD;
  doc["mode_stat_t"] = MQTT_AC_MODE_STATE;
  doc["temp_cmd_t"] = MQTT_AC_TEMP_CMD;
  doc["temp_stat_t"] = MQTT_AC_TEMP_STATE;
  doc["fan_mode_cmd_t"] = MQTT_AC_FAN_CMD;
  doc["fan_mode_stat_t"] = MQTT_AC_FAN_STATE;
  doc["min_temp"] = COOLIX_TEMP_MIN;
  doc["max_temp"] = COOLIX_TEMP_MAX;
  doc["temp_step"] = 1;
  doc["temp_unit"] = "C";

  JsonArray modes = doc["modes"].to<JsonArray>();
  modes.add("off");
  modes.add("auto");
  modes.add("cool");
  modes.add("heat");
  modes.add("dry");
  modes.add("fan_only");

  JsonArray fanModes = doc["fan_modes"].to<JsonArray>();
  fanModes.add("auto");
  fanModes.add("low");
  fanModes.add("medium");
  fanModes.add("high");

  JsonObject devObj = doc["device"].to<JsonObject>();
  JsonArray ids = devObj["identifiers"].to<JsonArray>();
  ids.add("esp32c3_air_conditioner_controller");
  devObj["name"] = "בקר מזגן חכם (IR)";
  devObj["model"] = "ESP32-C3 SuperMini IR Controller";
  devObj["manufacturer"] = "DIY SmartHome";

  char buffer[1024];
  size_t len = serializeJson(doc, buffer);
  mqttClient.publish(MQTT_DISCOVERY_AC, (const uint8_t*)buffer, len, true);
  Serial.println("[MQTT] Auto-discovery config sent to Home Assistant.");
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String message = "";
  for (unsigned int i = 0; i < length; i++) {
    message += (char)payload[i];
  }
  message.trim();

  Serial.printf("[MQTT] Received on [%s]: %s\n", topic, message.c_str());
  String topicStr = String(topic);

  if (topicStr == MQTT_AC_MODE_CMD) {
    message.toLowerCase();
    currentMode = message;
    applyACState();
  } else if (topicStr == MQTT_AC_TEMP_CMD) {
    int targetTemp = message.toInt();
    if (targetTemp >= COOLIX_TEMP_MIN && targetTemp <= COOLIX_TEMP_MAX) {
      currentTemp = targetTemp;
      if (currentMode == "off") {
        currentMode = "cool";
      }
      applyACState();
    }
  } else if (topicStr == MQTT_AC_FAN_CMD) {
    message.toLowerCase();
    currentFanMode = message;
    applyACState();
  }
}

// ==============================================================================
// האזנה והקלטת אותות משלט המזגן (Learning Mode)
// ==============================================================================
void checkIRReceiver() {
  if (!IrReceiver.decode()) {
    return;
  }

  bool isRepeat = (IrReceiver.decodedIRData.flags & (IRDATA_FLAGS_IS_REPEAT | IRDATA_FLAGS_IS_AUTO_REPEAT)) != 0;
  bool isShortNoise = (IrReceiver.decodedIRData.protocol == UNKNOWN && IrReceiver.decodedIRData.rawlen < 8);

  if (isRepeat || isShortNoise) {
    IrReceiver.resume();
    return;
  }

  digitalWrite(ONBOARD_LED_PIN, LOW);
  ledOffAtMillis = millis() + 80;

  // בדיקה ראשונה: האם זהו אות Coolix תקין
  uint32_t coolixCode = 0;
  if (decodeCoolixFrame(&coolixCode)) {
    hasLastCoolix = true;
    lastCoolixCode = coolixCode;

    uint8_t b0 = (uint8_t)((coolixCode >> 16) & 0xFF);
    uint8_t b2 = (uint8_t)((coolixCode >> 8) & 0xFF);
    uint8_t b4 = (uint8_t)(coolixCode & 0xFF);

    Serial.println("\n=======================================================");
    Serial.printf("[AC COOLIX] Decoded 24-bit code: 0x%06lX  (Bytes: %02X %02X %02X)\n",
                  (unsigned long)coolixCode, b0, b2, b4);
    Serial.printf("  -> %s\n", describeCoolixCode(coolixCode).c_str());
    Serial.println("Tip: Type 'r' or 'ac B29F2C' in Serial Monitor to test sending.");
    Serial.println("=======================================================\n");

    IrReceiver.resume();
    return;
  }

  hasLastCoolix = false;
  lastRecordedIR = IrReceiver.decodedIRData;
  hasLastRecordedIR = true;
  if (IrReceiver.decodedIRData.protocol == UNKNOWN && IrReceiver.decodedIRData.rawlen > 1) {
    lastRawLen = IrReceiver.decodedIRData.rawlen - 1;
    IrReceiver.compensateAndStoreIRResultInArray(lastRawTicks);
  } else {
    lastRawLen = 0;
  }

  Serial.println("\n=======================================================");
  Serial.println("[IR RECEIVER] AC signal captured!");
  Serial.println("=======================================================");

  IrReceiver.printIRResultShort(&Serial);
  IrReceiver.printIRSendUsage(&Serial);
  IrReceiver.printIRResultRawFormatted(&Serial, true);

  Serial.printf("Protocol : %s (%d)\n",
                getProtocolString(IrReceiver.decodedIRData.protocol),
                IrReceiver.decodedIRData.protocol);
  Serial.printf("Bits     : %u\n", IrReceiver.decodedIRData.numberOfBits);
  if (IrReceiver.decodedIRData.protocol != UNKNOWN &&
      IrReceiver.decodedIRData.protocol != PULSE_DISTANCE &&
      IrReceiver.decodedIRData.protocol != PULSE_WIDTH) {
    Serial.printf("Address  : 0x%04X\n", IrReceiver.decodedIRData.address);
    Serial.printf("Command  : 0x%04X\n", IrReceiver.decodedIRData.command);
  }

  Serial.println("Tip: Type 'r' (or 'r 2') in Serial Monitor to re-send this signal to the AC.");
  Serial.println("=======================================================\n");

  IrReceiver.resume();
}

// ==============================================================================
// פקודות בדיקה דרך ה-Serial Monitor (ללא צורך ב-WiFi / Raspberry Pi)
// ==============================================================================
void printSerialHelp() {
  Serial.println("\n--- AC Serial Monitor Test Commands ---");
  Serial.println("  off / 0                     -> Turn OFF (0xB27BE0)");
  Serial.println("  cool | heat | auto | dry | fan -> Set mode and send");
  Serial.println("  17..30 (or 'temp 24')       -> Set temperature (17-30C) and send");
  Serial.println("  low | med | high | fauto    -> Set fan speed and send");
  Serial.println("  set <mode> <temp> <fan>     -> Set all at once (e.g. 'set cool 24 auto')");
  Serial.println("  ac <hex24>                  -> Send raw 24-bit Coolix hex (e.g. 'ac B29F2C')");
  Serial.println("  r / replay                  -> Re-send last captured AC signal");
  Serial.println("  help / ?                    -> Show this command list");
  Serial.println("---------------------------------------\n");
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
  } else if (lower.startsWith("ac ")) {
    unsigned long code24 = 0;
    if (sscanf(cmd.c_str() + 3, "%lx", &code24) == 1 && code24 <= 0xFFFFFF) {
      sendCoolix24((uint32_t)code24, "MANUAL");
    } else {
      Serial.println("[SERIAL] Usage: ac <6-digit-hex> (e.g. 'ac B29F2C' or 'ac B27BE0')");
    }
  } else if (lower.startsWith("set ")) {
    char modeBuf[16] = {0};
    int t = 24;
    char fanBuf[16] = {0};
    if (sscanf(lower.c_str() + 4, "%15s %d %15s", modeBuf, &t, fanBuf) == 3) {
      String m = String(modeBuf);
      if (m == "fan") m = "fan_only";
      currentMode = m;
      if (t >= COOLIX_TEMP_MIN && t <= COOLIX_TEMP_MAX) currentTemp = t;
      String f = String(fanBuf);
      if (f == "med") f = "medium";
      currentFanMode = f;
      applyACState();
    } else {
      Serial.println("[SERIAL] Usage: set <cool|heat|auto|dry|fan> <17..30> <auto|low|med|high>");
    }
  } else if (lower.startsWith("temp ")) {
    int t = lower.substring(5).toInt();
    if (t >= COOLIX_TEMP_MIN && t <= COOLIX_TEMP_MAX) {
      currentTemp = t;
      if (currentMode == "off") currentMode = "cool";
      applyACState();
    } else {
      Serial.printf("[SERIAL] Temperature must be between %d and %d.\n", COOLIX_TEMP_MIN, COOLIX_TEMP_MAX);
    }
  } else if (lower == "off" || lower == "0") {
    currentMode = "off";
    applyACState();
  } else if (lower == "cool" || lower == "heat" || lower == "auto" || lower == "dry") {
    currentMode = lower;
    applyACState();
  } else if (lower == "fan") {
    currentMode = "fan_only";
    applyACState();
  } else if (lower == "low" || lower == "med" || lower == "medium" || lower == "high" || lower == "fauto") {
    if (lower == "med") currentFanMode = "medium";
    else if (lower == "fauto") currentFanMode = "auto";
    else currentFanMode = lower;
    if (currentMode == "off") currentMode = "cool";
    applyACState();
  } else {
    // בדיקה אם הוקלד מספר טמפרטורה ישירות (למשל "24")
    int directTemp = lower.toInt();
    if (directTemp >= COOLIX_TEMP_MIN && directTemp <= COOLIX_TEMP_MAX && String(directTemp) == lower) {
      currentTemp = directTemp;
      if (currentMode == "off") currentMode = "cool";
      applyACState();
    } else {
      Serial.printf("[SERIAL] Unknown command: '%s' (type 'help' for commands)\n", cmd.c_str());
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
  String clientId = "ESP32C3-AC-";
  clientId += String(random(0xffff), HEX);

  if (mqttClient.connect(clientId.c_str(), MQTT_USER, MQTT_PASSWORD,
                         MQTT_TOPIC_AVAILABILITY, 1, true, "offline")) {
    Serial.println(" Connected!");

    mqttClient.publish(MQTT_TOPIC_AVAILABILITY, "online", true);
    mqttClient.subscribe(MQTT_AC_MODE_CMD);
    mqttClient.subscribe(MQTT_AC_TEMP_CMD);
    mqttClient.subscribe(MQTT_AC_FAN_CMD);

    publishDiscoveryConfig();

    char tempBuf[8];
    snprintf(tempBuf, sizeof(tempBuf), "%d", currentTemp);
    mqttClient.publish(MQTT_AC_MODE_STATE, currentMode.c_str(), true);
    mqttClient.publish(MQTT_AC_TEMP_STATE, tempBuf, true);
    mqttClient.publish(MQTT_AC_FAN_STATE, currentFanMode.c_str(), true);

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
  Serial.println("  SmartHome - Air Conditioner IR Controller           ");
  Serial.println("  ESP32-C3 SuperMini                                   ");
  Serial.println("  GPIO 3: IR Transmitter (Send)                       ");
  Serial.println("  GPIO 2: IR Receiver (Learn/Record)                  ");
  Serial.println("=======================================================");

  pinMode(ONBOARD_LED_PIN, OUTPUT);
  digitalWrite(ONBOARD_LED_PIN, HIGH); // כבוי באתחול (Active LOW)

  IrSender.begin(IR_SEND_PIN);
  IrReceiver.begin(IR_RECEIVE_PIN, DISABLE_LED_FEEDBACK);

  Serial.println("[IR] Receiver is active. Point your AC remote and press a button to record!");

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
  mqttClient.setBufferSize(1024);
#endif
}

void loop() {
  if (ledOffAtMillis != 0 && (long)(millis() - ledOffAtMillis) >= 0) {
    digitalWrite(ONBOARD_LED_PIN, HIGH);
    ledOffAtMillis = 0;
  }

  checkIRReceiver();
  handleSerialCommands();

#if !STANDALONE_IR_MODE
  if (WiFi.status() != WL_CONNECTED) {
    static unsigned long lastWifiCheck = 0;
    if (millis() - lastWifiCheck > 10000) {
      lastWifiCheck = millis();
      WiFi.reconnect();
    }
    return;
  }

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
#endif
}
