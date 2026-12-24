#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include "common/config.h"

#ifndef DEVICE_NAME
#define DEVICE_NAME "esp32_smarthome"
#endif

#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif

namespace SmartHomeOTA {
  static bool otaStarted = false;

  inline void setup(const char* hostname = DEVICE_NAME, const char* password = OTA_PASSWORD) {
    if (otaStarted) return;

    if (hostname != nullptr && strlen(hostname) > 0) {
      ArduinoOTA.setHostname(hostname);
    }

    if (password != nullptr && strlen(password) > 0) {
      ArduinoOTA.setPassword(password);
    }

    ArduinoOTA.onStart([]() {
      String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch (firmware)" : "filesystem";
      Serial.println("\n[OTA] ⬇️ Start updating " + type + "...");
    });

    ArduinoOTA.onEnd([]() {
      Serial.println("\n[OTA] ✅ Update complete! Rebooting controller...");
    });

    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
      static unsigned int lastPercent = 0;
      unsigned int percent = (progress / (total / 100));
      if (percent != lastPercent && (percent % 10 == 0 || percent == 100)) {
        lastPercent = percent;
        Serial.printf("[OTA] Progress: %u%%\n", percent);
      }
    });

    ArduinoOTA.onError([](ota_error_t error) {
      Serial.printf("[OTA] ❌ Error[%u]: ", error);
      if (error == OTA_AUTH_ERROR) Serial.println("Auth Failed");
      else if (error == OTA_BEGIN_ERROR) Serial.println("Begin Failed");
      else if (error == OTA_CONNECT_ERROR) Serial.println("Connect Failed");
      else if (error == OTA_RECEIVE_ERROR) Serial.println("Receive Failed");
      else if (error == OTA_END_ERROR) Serial.println("End Failed");
      else Serial.println("Unknown Error");
    });

    ArduinoOTA.begin();
    otaStarted = true;

    Serial.printf("[OTA] 🚀 Service active! Hostname: %s.local | IP: %s\n",
                  hostname ? hostname : "esp32",
                  WiFi.localIP().toString().c_str());
  }

  inline void loop() {
    if (WiFi.status() == WL_CONNECTED) {
      if (!otaStarted) {
        setup();
      }
      ArduinoOTA.handle();
    }
  }
}

// פונקציות גלובליות לשימוש נוח בבקרים
inline void setupOTA(const char* hostname = DEVICE_NAME, const char* password = OTA_PASSWORD) {
  SmartHomeOTA::setup(hostname, password);
}

inline void handleOTA() {
  SmartHomeOTA::loop();
}
