#pragma once

// ==========================================
// הגדרות רשת ו-Home Assistant (MQTT)
// ==========================================
// הערכים מוזרקים אוטומטית בזמן קומפילציה מקובץ .env (או ממשתני סביבה של המערכת)
// באמצעות הסקריפט scripts/load_env.py.
// להגדרה ראשונית: העתק את .env.example אל .env ומלא את הפרטים האישיים.

#ifndef WIFI_SSID
  #error "WIFI_SSID is not defined. Copy .env.example to .env and configure your credentials."
#endif

#ifndef WIFI_PASSWORD
  #error "WIFI_PASSWORD is not defined. Copy .env.example to .env and configure your credentials."
#endif

#ifndef MQTT_BROKER_IP
  #error "MQTT_BROKER_IP is not defined. Copy .env.example to .env and configure your credentials."
#endif

#ifndef MQTT_PORT
  #define MQTT_PORT 1883
#endif

#ifndef MQTT_USER
  #error "MQTT_USER is not defined. Copy .env.example to .env and configure your credentials."
#endif

#ifndef MQTT_PASSWORD
  #error "MQTT_PASSWORD is not defined. Copy .env.example to .env and configure your credentials."
#endif

// ==========================================
// הגדרות עדכון אלחוטי (OTA - Over The Air)
// ==========================================
// סיסמת אבטחה לצריבה אלחוטית (מוגדרת ב-.env; ריק "" אם לא נדרשת סיסמה)
#ifndef OTA_PASSWORD
  #define OTA_PASSWORD ""
#endif

// מזהה בקר מובנה של SuperMini (נורית LED מובנית בדרך כלל ב-GPIO 8, active LOW)
#define LED_PIN 8

// ==========================================
// ערוץ סנכרון שבת משותף לכל הבקרים בבית
// פקודה אחת בערוץ זה מפעילה/מכבה מצב שבת במקרר ובבר המים בו זמנית!
// ==========================================
#define MQTT_SHABBAT_GLOBAL_CMD "smartHome/shabbat/set"
#define MQTT_SHABBAT_GLOBAL_STATE "smartHome/shabbat/state"
