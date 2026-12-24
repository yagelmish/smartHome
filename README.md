# מדריך ניהול וצריבת בקרים - פרויקט בית חכם (SmartHome)

![ESP32-C3](https://img.shields.io/badge/ESP32--C3-E7352C?style=flat-square&logo=espressif&logoColor=white)
![PlatformIO](https://img.shields.io/badge/PlatformIO-FF7F00?style=flat-square&logo=platformio&logoColor=white)
![Home Assistant](https://img.shields.io/badge/Home%20Assistant-18BCF2?style=flat-square&logo=homeassistant&logoColor=white)
![Raspberry Pi HAOS](https://img.shields.io/badge/Raspberry%20Pi%20(HAOS)-A22846?style=flat-square&logo=raspberrypi&logoColor=white)
![MQTT Auto-Discovery](https://img.shields.io/badge/MQTT-Auto--Discovery-660066?style=flat-square&logo=mqtt&logoColor=white)
![ArduinoOTA](https://img.shields.io/badge/Updates-ArduinoOTA-00979D?style=flat-square&logo=arduino&logoColor=white)
![IRremote](https://img.shields.io/badge/IR-IRremote-4A5568?style=flat-square)
![C++](https://img.shields.io/badge/C%2B%2B-Arduino-00599C?style=flat-square&logo=cplusplus&logoColor=white)
[![Portfolio](https://img.shields.io/badge/Portfolio-Project%20Page-18181B?style=flat-square&logo=vercel&logoColor=white)](https://yagelmish.vercel.app/projects/smart-home)

פרויקט זה מנהל בקרים מבוססי **ESP32-C3 SuperMini** המנוהלים ישירות ע"י שרת **Home Assistant** שרץ על **Raspberry Pi** בתקשורת **MQTT**:

1. **בקר מאוחד למטבח (`kitchen_controller`)** - שליטה במקביל על **המקרר** (ניתוק מעגל) ועל **בר המים** (לחיצה של 5.5 שניות) באופטוקופלרים.
2. **בקר מאוורר תקרה (`ceiling_fan`)** - שלט אינפרא-אדום (IR) למאוורר תקרה (מהירויות: כבוי, נמוך, בינוני, גבוה) ותאורה (Toggle), כולל מצב למידה והקלטת שלטים.
3. **בקר מכונת כביסה (`washing_machine`)** - ניטור פעילות המכונה ושליחת התראת סיום כביסה.
4. **בקר מזגן (`air_conditioner`)** - שלט אינפרא-אדום (IR) למזגן (פרוטוקול Coolix) מול ישות Climate ב-Home Assistant.

---

## 🔐 הגדרת משתני סביבה (חובה לפני קומפילציה ראשונה)

סיסמאות ה-WiFi, פרטי ה-MQTT וסיסמת ה-OTA אינם נשמרים בקוד אלא נטענים אוטומטית מקובץ `.env` (שנמצא ב-`.gitignore` ולא עולה ל-Git) באמצעות הסקריפט `scripts/load_env.py`:

1. העתק את קובץ התבנית `.env.example` לקובץ חדש בשם `.env` בתיקיית הפרויקט הראשית.
2. ערוך את `.env` ומלא את הפרטים האישיים שלך (`WIFI_SSID`, `WIFI_PASSWORD`, `MQTT_BROKER_IP`, `MQTT_PORT`, `MQTT_USER`, `MQTT_PASSWORD`, ואופציונלית `OTA_PASSWORD`).
3. לחלופין (למשל ב-CI/CD), ניתן להגדיר אותם כמשתני סביבה רגילים במערכת ההפעלה — משתני מערכת מקבלים עדיפות על פני `.env`.

---

## 📌 פירוט חיבורי הפינים (GPIO Pinout)

### 1. בקר מטבח מאוחד (`kitchen_controller`):
| פין (GPIO) | מכשיר נשלט | סוג חיבור | התנהגות |
| :--- | :--- | :--- | :--- |
| **`GPIO 5`** | **מקרר** | אופטוקופלר (Active HIGH) | **1 (HIGH)** ביום חול (מוליך), **0 (LOW)** בשבת (**ניתוק מעגל**). |
| **`GPIO 4`** | **בר מים / מיניבר** | אופטוקופלר (Active HIGH) | **0 (LOW)** במנוחה, **1 (HIGH)** למשך **5.5 שניות** בעת לחיצה (מקצר במקביל ללחצן). |
| **`GPIO 8`** | **חיווי לוח** | נורית LED מובנית | דולקת בעת מצב שבת פעיל או בזמן לחיצת בר המים (Active LOW). |

### 2. בקר מאוורר תקרה IR (`ceiling_fan`):
| פין (GPIO) | רכיב חומרה | תיאור |
| :--- | :--- | :--- |
| **`GPIO 3`** | **משדר IR (Transmitter)** | דיודת IR (או מודול משדר) המשדרת אותות למאוורר. |
| **`GPIO 2`** | **מקלט IR (Receiver)** | מודול קליטה (למשל VS1838B) לקליטה והקלטת השלט המקורי. |
| **`GPIO 8`** | **חיווי לוח** | מהבהבת בעת שידור או קליטת אות IR. |

---

## 🎯 שלב הקלטת השלט המקורי של המאוורר (Learning Mode)

הקוד בקובץ `src/ceiling_fan/main.cpp` מאזין באופן רציף למקלט ה-IR ומדפיס ל-Serial Monitor את הקודים בפורמט מוכן להעתקה:

1. צרוב את הבקר: `pio run -e ceiling_fan -t upload`.
2. פתח את ה-**Serial Monitor** בקצב **`115200`**.
3. כוון את השלט המקורי של המאוורר לעבר מקלט ה-IR (המחובר ל-`GPIO 2`) ולחץ על כפתור (לדוגמה: מהירות נמוכה).
4. ב-Serial Monitor יופיע פלט כזה:
   ```text
   🎯 [IR RECEIVER] נקלט אות אינפרא-אדום מהשלט!
   Protocol: 3 (NEC), Address: 0x01, Command: 0x11
   📌 להעתקה ישירה לקוד בראש הקובץ:
   { (decode_type_t)3, 0x0001, 0x0011 }
   ```
5. העתק את השורה והדבק אותה בראש הקובץ `src/ceiling_fan/main.cpp` תחת המשתנה המתאים:
   * `CODE_FAN_OFF` (כיבוי)
   * `CODE_FAN_LOW` (מהירות נמוכה)
   * `CODE_FAN_MED` (מהירות בינונית)
   * `CODE_FAN_HIGH` (מהירות גבוהה)
   * `CODE_LIGHT_TOGGLE` (לחצן תאורה)
6. צרוב את הבקר שוב – וזה מוכן לעבודה!

---

## 📡 ישויות Home Assistant עבור מאוורר התקרה

הבקר שולח הגדרות **Auto-Discovery** אוטומטיות ל-HA:
* **מאוורר (`fan.ceiling_fan`):** תומך בהדלקה/כיבוי ובבורר מהירויות מובנה (`off`, `low`, `medium`, `high`).
* **תאורה (`light.ceiling_fan_light`):** שליטה על מנורת המאוורר (מדליק ומכבה באותו כפתור Toggle בצורה חכמה ומסונכרנת).
* **כפתור היפוך (`button.ceiling_fan_light_toggle_btn`):** כפתור ידני להיפוך מצב התאורה (במידה ומישהו השתמש בשלט הפיזי).

---

## 🚀 איך צורבים כל בקר?

### פעם ראשונה (באמצעות כבל USB):
דרך הטרמינל או ממשק PlatformIO ב-VS Code (לוחצים על ה-V או החץ למטה):
* **בקר מטבח (מקרר + בר מים):**  
  `pio run -e kitchen_controller -t upload`
* **בקר מאוורר תקרה:**  
  `pio run -e ceiling_fan -t upload`
* **בקר מכונת כביסה:**  
  `pio run -e washing_machine -t upload`

---

## 📶 עדכוני תוכנה אלחוטיים (OTA - Over The Air)

לאחר הצריבה הראשונית דרך כבל ה-USB, כל הבקרים מוגדרים ומאזינים ברשת ה-WiFi לעדכוני OTA! מעכשיו אין צורך לפרק את הבקרים או לחבר כבל.

### איך מבצעים צריבה אלחוטית בעתיד?
1. פתח את הקובץ `platformio.ini`.
2. תחת הבקר שברצונך לעדכן, בטל את סימן ההערה (`;`) משתי השורות והזן את כתובת ה-IP שלו בבית:
   ```ini
   upload_protocol = espota
   upload_port = 192.168.10.XX ; ה-IP שהבקר קיבל מהראוטר (ניתן לראות ב-Serial או בראוטר)
   ```
3. בצע צריבה רגילה (כפתור Upload ב-PlatformIO או `pio run -e <env> -t upload`).
4. הקוד יישלח ישירות דרך ה-WiFi ויאתחל את הבקר תוך שניות בודדות!
