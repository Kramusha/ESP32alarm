// ====================================================================
//  ESP32wecker v1.2.0
//  Morgenroutine: Countdown + Aufgaben + Feuerwerk + MQTT
//  Board: ESP32-S3 2.8" (ES3C28P), Bibliotheken: LovyanGFX, LVGL 9.x, PubSubClient
// ====================================================================

#define LGFX_USE_V1
#include <LovyanGFX.hpp>     // Display- und Touch-Treiber
#include <lvgl.h>            // Oberflaeche (Buttons, Listen, Tastatur ...)
#include <WiFi.h>            // WLAN (fest im ESP32-Paket enthalten)
#include <PubSubClient.h>    // MQTT
#include <Preferences.h>     // Dauerhaftes Speichern im Flash (fest im ESP32-Paket enthalten)
#include <Wire.h>            // I2C-Bus, wird sich mit dem Touchscreen geteilt (fest im ESP32-Paket enthalten)
#include <ESP_I2S.h>         // Spielt den Ton ab (fest im ESP32-Paket enthalten)
#include "AudioBoard.h"      // Bibliothek "arduino-audio-driver": initialisiert den Audio-Chip (ES8311) ueber I2C
using namespace audio_driver;
#include <ArduinoOTA.h>      // Firmware-Updates uebers Netzwerk statt USB-Kabel (fest im ESP32-Paket enthalten)

// ====================================================================
//  1) ZUGANGSDATEN: stehen in der Datei secrets.h (gleicher Ordner wie diese Datei)
// ====================================================================
#include "secrets.h"         // WLAN_SSID, WLAN_PASSWORT, MQTT_HOST, MQTT_PORT, MQTT_USER, MQTT_PASS, MQTT_CLIENT_ID,
                             // MQTT_TOPIC, MQTT_TOPIC_PROGRESS, MQTT_TOPIC_START, MQTT_TOPIC_FAILED,
                             // MQTT_TOPIC_DONE, MQTT_TOPIC_TOTAL, OTA_PASSWORT (neu, bitte secrets.h ergaenzen!)

// ====================================================================
//  2) DISPLAY-BESCHREIBUNG (identisch zu deinem funktionierenden Test)
// ====================================================================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
  lgfx::Touch_FT5x06 _touch;
public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = 12;
      cfg.pin_mosi = 11;
      cfg.pin_miso = 13;
      cfg.pin_dc = 46;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = 10;
      cfg.pin_rst = -1;
      cfg.pin_busy = -1;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = false;
      cfg.invert = true;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl = 45;
      cfg.invert = false;
      cfg.freq = 44100;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    {
      auto cfg = _touch.config();
      cfg.i2c_port = 0;
      cfg.i2c_addr = 0x38;
      cfg.pin_sda = 16;
      cfg.pin_scl = 15;
      cfg.pin_int = -1;
      cfg.pin_rst = -1;
      cfg.freq = 400000;
      cfg.x_min = 0;
      cfg.x_max = 239;
      cfg.y_min = 0;
      cfg.y_max = 319;
      cfg.bus_shared = false;
      cfg.offset_rotation = 2;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};

LGFX tft;              // Unser Display-Objekt
Preferences prefs;     // Speicher fuer Einstellungen und Aufgaben

// ====================================================================
//  3) GLOBALE VARIABLEN
// ====================================================================
const int MAX_TASKS = 8;             // Maximal so viele Aufgaben in der Liste
String tasks[MAX_TASKS];             // Die Texte der Aufgaben
int taskCount = 0;                   // Wie viele Aufgaben es gerade gibt

int durationMin = 45;                // Countdown-Dauer in Minuten (aenderbar in den Einstellungen)
int brightness = 200;                // Helligkeit 0..255

int alarmHour = 6;                   // Weckzeit: Stunde (aenderbar in den Einstellungen)
int alarmMin = 0;                    // Weckzeit: Minute
bool alarmOn = false;                // Ist der Wecker eingeschaltet?
int lastFiredKey = -1;               // Merker: In welcher Minute hat der Wecker zuletzt ausgeloest?
int ignoreKey = -1;                  // Merker: Diese Minute ignorieren (damit Einstellen nicht aus Versehen ausloest)
uint8_t alarmDays = 0x1F;            // Wochentage des Weckers als Bits: Bit0=Mo ... Bit6=So (0x1F = Mo bis Fr)
const uint32_t IDLE_MS = 15UL * 60UL * 1000UL;   // Nach 15 Minuten ohne Beruehrung kommt der Ruhebildschirm
const int IDLE_BRIGHTNESS = 30;      // Helligkeit im Ruhebildschirm (0..255)
bool idleActive = false;             // Ist der Ruhebildschirm gerade sichtbar?

enum State { IDLE, RUNNING, PAUSED, FINISHED };  // Zustaende des Countdowns (PAUSED = manuell gestoppt, kein echtes Pausieren/Fortsetzen)
State state = IDLE;                  // Aktueller Zustand
uint32_t remainingMs = 0;            // Verbleibende Zeit in Millisekunden
uint32_t endTimeMs = 0;              // Zeitpunkt (millis), an dem der Countdown ablaeuft

bool fireworksPending = false;       // true = beim naechsten Durchlauf Feuerwerk zeigen
bool alarmPending = false;           // true = Countdown ist abgelaufen, Bildschirm blinken lassen
bool finalePending = false;          // true = alle Aufgaben erledigt: grosses Feuerwerk, danach Reset
bool mqttTaskResetPending = false;   // true = MQTT_TOPIC muss bald wieder auf "0" gesetzt werden (Impuls statt Dauersignal)
uint32_t mqttTaskResetAt = 0;        // Zeitpunkt (millis), zu dem die "0" gesendet werden soll
bool mqttFailedResetPending = false; // true = MQTT_TOPIC_FAILED muss bald wieder auf "0" gesetzt werden (Impuls statt Dauersignal)
uint32_t mqttFailedResetAt = 0;      // Zeitpunkt (millis), zu dem die "0" gesendet werden soll

// Bedienelemente, auf die wir spaeter zugreifen muessen
lv_obj_t* lblTime;                   // Grosse Zeitanzeige
lv_obj_t* lblStart;                  // Beschriftung des Start/Pause-Buttons
lv_obj_t* taskList;                  // Behaelter mit den Aufgaben
lv_obj_t* lblDur;                    // Anzeige der Dauer in den Einstellungen
lv_obj_t* lblNet;                    // Uhrzeit/WLAN/MQTT-Status in den Einstellungen
lv_obj_t* lblAlarm;                  // Zeile "Uhrzeit | Wecker" im Routine-Tab
lv_obj_t* lblAlarmH;                 // Anzeige der Weck-Stunde in den Einstellungen
lv_obj_t* lblAlarmM;                 // Anzeige der Weck-Minute in den Einstellungen
lv_obj_t* tabs;                      // Die Tab-Leiste (um per Code auf "Routine" zu wechseln)
lv_obj_t* swQuick;                   // Wecker-Schalter im Routine-Tab
lv_obj_t* swSettings;                // Wecker-Schalter in den Einstellungen
lv_obj_t* dayBtns[7];                // Die sieben Wochentag-Tasten (fuer die Einfaerbung)
lv_obj_t* idleScr;                   // Ruhebildschirm (liegt ueber allem, solange er sichtbar ist)
lv_obj_t* idleTime;                  // Uhrzeit im Ruhebildschirm
lv_obj_t* idleDate;                  // Datum im Ruhebildschirm
lv_obj_t* ringOverlay;                // Vollbild-Anzeige, solange der Wecker klingelt
bool ringingAlarm = false;            // true = der Wecker klingelt gerade
uint32_t ringStartMs = 0;             // Zeitpunkt (millis), seit dem aktuell geklingelt wird
const uint32_t RING_TIMEOUT_MS = 15UL * 60UL * 1000UL;   // Nach 15 Minuten klingelt der Ton automatisch nicht mehr

// ---------- Lautsprecher (ES8311-Chip auf dem Board) ----------
const int PIN_I2C_SDA = 16;          // I2C-Datenleitung, geteilt mit dem Touchscreen
const int PIN_I2C_SCL = 15;          // I2C-Taktleitung, geteilt mit dem Touchscreen
const int PIN_I2S_MCLK = 4;          // I2S Master-Takt
const int PIN_I2S_BCLK = 5;          // I2S Bit-Takt
const int PIN_I2S_WS   = 7;          // I2S Links/Rechts
const int PIN_I2S_DOUT = 8;          // I2S Daten zum Chip
const int PIN_SPEAKER_PA = 1;        // Verstaerker ein/aus (LOW = an)

DriverPins audioPins;                 // Pinbelegung fuer den Audio-Chip
AudioBoard audioBoard(AudioDriverES8311, audioPins);   // Steuert Lautstaerke/Verstaerker ueber I2C
I2SClass i2sOut;                      // Spielt die eigentlichen Toene ab
int volumePct = 60;                   // Lautstaerke 0..100 (aenderbar in den Einstellungen)

enum SoundMode { SND_NONE, SND_CLICK, SND_BUM, SND_ALARM, SND_FANFARE };   // Welcher Ton gerade gespielt wird
SoundMode soundMode = SND_NONE;
uint32_t soundSampleClock = 0;         // Laufender Zaehler aller bisher geschriebenen Samples
uint32_t soundStartSample = 0;         // Sample-Nummer, bei der der aktuelle Ton begonnen hat
float sndPhase = 0;                    // Position der Tonwelle (fuer einen knackfreien Übergang)
bool dinoMode = false;                 // false = Feuerwerk, true = tanzender Dino (umschaltbar in den Einstellungen)
uint32_t accentRgb = 0x2196F3;       // Akzentfarbe der Oberflaeche als 0xRRGGBB (Standard: Blau)
lv_display_t* gDisp;                 // Das LVGL-Display (wird fuers Aendern der Farbe gebraucht)
lv_obj_t* colorPanel = nullptr;      // Fenster "Farbe waehlen" (nur sichtbar, wenn offen)
const int RING_SZ = 184;             // Kantenlaenge des Farbrings in Pixeln
const int RING_R_OUT = 92;           // Aussenradius des Rings
const int RING_R_IN = 64;            // Innenradius des Rings
const int RING_R_MARK = 78;          // Radius, auf dem die Markierung sitzt (Mitte des Rings)
uint16_t* ringBuf = nullptr;         // Bildspeicher fuer den Farbring (liegt im PSRAM)
bool ringDrawn = false;              // Wurde der Ring schon gezeichnet? (passiert nur einmal)
lv_obj_t* ringCv = nullptr;          // Das Zeichenfeld mit dem Ring
lv_obj_t* ringDisc = nullptr;        // Kreis in der Mitte mit der gewaehlten Farbe
lv_obj_t* ringMark = nullptr;        // Markierung auf dem Ring
lv_obj_t* slSat = nullptr;           // Regler Saettigung
lv_obj_t* slVal = nullptr;           // Regler Helligkeit
int pickH = 210, pickS = 100, pickV = 100;   // Gewaehlte Farbe: Farbton 0..359, Saettigung 0..100, Helligkeit 0..100
lv_obj_t* addPanel = nullptr;        // Fenster "Neue Aufgabe" (nur sichtbar, wenn offen)
lv_obj_t* addTa = nullptr;           // Eingabefeld in diesem Fenster
lv_obj_t* managePanel = nullptr;     // Fenster "Aufgaben verwalten" (nur sichtbar, wenn offen)
lv_obj_t* manageList = nullptr;      // Liste mit Loesch-/Verschiebe-Buttons in diesem Fenster
lv_obj_t* progBar;                   // Balken unter der Zeitanzeige, zeigt die verbleibende Zeit

// ====================================================================
//  4) SPEICHERN UND LADEN (bleibt auch nach dem Ausschalten erhalten)
// ====================================================================
void loadDefaultTasks() {            // Standard-Aufgaben (ohne Umlaute, siehe Hinweis)
  tasks[0] = "Anziehen";
  tasks[1] = "Fruehstuecken";
  tasks[2] = "Zaehne putzen";
  tasks[3] = "Frisieren";
  taskCount = 4;
}

void saveTasks() {                   // Alle Aufgaben in den Flash schreiben
  prefs.putInt("n", taskCount);      // Anzahl speichern
  for (int i = 0; i < taskCount; i++) {
    char key[8];
    snprintf(key, sizeof(key), "t%d", i);   // Schluessel "t0", "t1", ...
    prefs.putString(key, tasks[i]);         // Text speichern
  }
}

void loadTasks() {                   // Aufgaben aus dem Flash lesen
  int n = prefs.getInt("n", -1);     // -1 = noch nie gespeichert
  if (n < 0) {                       // Erster Start: Standard-Aufgaben nehmen
    loadDefaultTasks();
    saveTasks();
    return;
  }
  taskCount = (n > MAX_TASKS) ? MAX_TASKS : n;
  for (int i = 0; i < taskCount; i++) {
    char key[8];
    snprintf(key, sizeof(key), "t%d", i);
    tasks[i] = prefs.getString(key, "");
  }
}

// ====================================================================
//  5) NETZWERK (laeuft in einem eigenen Hintergrund-Task, blockiert die Oberflaeche nie)
// ====================================================================
WiFiClient wifiClient;               // TCP-Verbindung fuer MQTT
PubSubClient mqtt(wifiClient);       // MQTT-Client
volatile bool wifiOk = false;        // Ist das WLAN verbunden?
volatile bool mqttOk = false;        // Ist der MQTT-Broker verbunden?
volatile bool remoteStartPending = false;   // true = von aussen per MQTT "1" auf MQTT_TOPIC_START empfangen

struct MqttMsg {                     // Eine Nachricht, die an den Broker geschickt werden soll
  char topic[48];
  char payload[16];
};
QueueHandle_t pubQueue;              // Warteschlange ausgehender Nachrichten (beliebiges Topic + Wert)

void sendMqtt(const char* topic, const char* payload) {   // Von der Oberflaeche aufgerufen: Nachricht einreihen
  MqttMsg m;
  strncpy(m.topic, topic, sizeof(m.topic) - 1);
  m.topic[sizeof(m.topic) - 1] = '\0';
  strncpy(m.payload, payload, sizeof(m.payload) - 1);
  m.payload[sizeof(m.payload) - 1] = '\0';
  xQueueSend(pubQueue, &m, 0);
}

void onMqttMessage(char* topic, byte* payload, unsigned int length) {   // Nachricht vom Broker empfangen
  if (strcmp(topic, MQTT_TOPIC_START) == 0 && length >= 1 && payload[0] == '1') {
    remoteStartPending = true;       // Wird in loop() auf dem Hauptkern ausgewertet (dort darf die Oberflaeche geaendert werden)
  }
}

void netTask(void*) {                // Dieser Task laeuft parallel zur Oberflaeche
  WiFi.mode(WIFI_STA);               // ESP32 als WLAN-Client
  WiFi.begin(WLAN_SSID, WLAN_PASSWORT);   // Verbindung zum WLAN starten
  mqtt.setServer(MQTT_HOST, MQTT_PORT);   // Broker festlegen
  mqtt.setSocketTimeout(2);          // Nach 2 Sekunden aufgeben, wenn der Broker nicht antwortet
  mqtt.setCallback(onMqttMessage);   // Ankommende Nachrichten an diese Funktion weiterleiten

  ArduinoOTA.setHostname("esp32wecker");   // Erscheint in der Arduino-IDE unter Werkzeuge -> Port -> Netzwerk
  ArduinoOTA.setPassword(OTA_PASSWORT);    // Aus secrets.h: schuetzt vor ungewolltem Ueberschreiben im Heimnetz
  ArduinoOTA.begin();                      // Lauscht ab jetzt im Hintergrund auf Firmware-Updates uebers Netzwerk

  uint32_t lastTry = 0;              // Wann wir zuletzt versucht haben, den Broker zu erreichen
  uint32_t lastNtpTry = 0;           // Wann wir zuletzt versucht haben, die Uhrzeit zu holen
  uint32_t lastWifiRetry = 0;        // Wann wir zuletzt einen erzwungenen WLAN-Reconnect versucht haben
  uint32_t downSince = 0;            // Seit wann das WLAN ununterbrochen getrennt ist (0 = gerade verbunden)
  bool wasConnected = true;          // Fuer den Uebergang "verbunden -> getrennt" unten
  for (;;) {                         // Endlosschleife
    ArduinoOTA.handle();             // Prueft, ob gerade ein Firmware-Update ankommt (blockiert kurz waehrend des Flashens)
    wifiOk = (WiFi.status() == WL_CONNECTED);

    if (wifiOk) {
      wasConnected = true;
      downSince = 0;
      struct tm ti;
      bool haveTime = getLocalTime(&ti, 0) && ti.tm_year > (2020 - 1900);
      // Uhrzeit fehlt noch: alle 15s erneut versuchen. Ist sie schon gesetzt: trotzdem alle paar Stunden
      // nochmal nachfragen (Selbstheilung), falls die interne Uhr durch einen seltenen Aussetzer mal falsch
      // laufen sollte (z.B. Zeitzonen-/Sommerzeit-Berechnung) - sonst wuerde das bis zum naechsten Neustart so bleiben.
      uint32_t resyncInterval = haveTime ? (4UL * 60 * 60 * 1000) : 15000;
      if (millis() - lastNtpTry > resyncInterval) {
        lastNtpTry = millis();
        configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
      }
    } else {
      if (wasConnected) { downSince = millis(); wasConnected = false; }   // Erstmaliges Erkennen der Trennung merken
      // WLAN seit mehr als 20s getrennt: nicht nur abwarten, sondern aktiv einen neuen Verbindungsversuch erzwingen.
      // Die automatische Wiederverbindung des ESP32 kann in seltenen Faellen haengen bleiben - das hier ist das Netz darunter.
      if (downSince != 0 && millis() - downSince > 20000 && millis() - lastWifiRetry > 20000) {
        lastWifiRetry = millis();
        WiFi.disconnect();
        WiFi.begin(WLAN_SSID, WLAN_PASSWORT);
      }
    }

    if (wifiOk) {
      if (!mqtt.connected()) {       // Nicht mit dem Broker verbunden?
        mqttOk = false;
        if (millis() - lastTry > 5000) {   // Alle 5 Sekunden neu versuchen
          lastTry = millis();
          if (mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASS)) {
            mqttOk = true;
            mqtt.subscribe(MQTT_TOPIC_START);   // Von hier an auf Start-Befehle von aussen hoeren
          }
        }
      } else {                       // Verbunden: wartende Nachrichten senden
        mqttOk = true;
        MqttMsg item;
        while (xQueuePeek(pubQueue, &item, 0) == pdTRUE) {   // Naechste wartende Nachricht ansehen
          if (mqtt.publish(item.topic, item.payload)) {      // Senden
            xQueueReceive(pubQueue, &item, 0);               // Erfolgreich: aus der Warteschlange entfernen
          } else {
            break;                                           // Fehlgeschlagen: spaeter nochmal versuchen
          }
        }
        mqtt.loop();                 // Verbindung am Leben halten, ruft bei Bedarf onMqttMessage() auf
      }
    } else {
      mqttOk = false;
    }
    vTaskDelay(pdMS_TO_TICKS(50));   // 50 ms Pause, damit der Prozessor nicht heiss laeuft
  }
}

// ====================================================================
//  6) ANBINDUNG LVGL <-> DISPLAY/TOUCH
// ====================================================================
static uint8_t drawBuf[240 * 48 * 2] __attribute__((aligned(4)));   // Zeichenpuffer (48 Zeilen auf einmal)

static uint32_t tickCb() {           // LVGL braucht eine Uhr in Millisekunden
  return millis();
}

static void flushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* px) {   // LVGL gibt fertige Pixel ans Display
  uint32_t w = area->x2 - area->x1 + 1;                 // Breite des Bereichs
  uint32_t h = area->y2 - area->y1 + 1;                 // Hoehe des Bereichs
  tft.startWrite();                                     // Schreiben starten
  tft.setAddrWindow(area->x1, area->y1, w, h);          // Zielbereich festlegen
  tft.writePixels((lgfx::rgb565_t*)px, w * h);          // Pixel senden
  tft.endWrite();                                       // Schreiben beenden
  lv_display_flush_ready(disp);                         // LVGL melden: fertig
}

static void touchCb(lv_indev_t* indev, lv_indev_data_t* data) {   // LVGL fragt: wird gerade beruehrt?
  int32_t x, y;
  if (tft.getTouch(&x, &y)) {
    data->state = LV_INDEV_STATE_PRESSED;               // Ja, beruehrt
    data->point.x = x;
    data->point.y = y;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;              // Nein
  }
}

// ====================================================================
//  7) FEUERWERK (wird direkt aufs Display gezeichnet, LVGL pausiert dabei kurz)
// ====================================================================
void startSound(SoundMode m) {        // Einen Ton beginnen (ueberschreibt einen laufenden)
  soundMode = m;
  soundStartSample = soundSampleClock;
}

void fillAudioBuffer() {              // Erzeugt das naechste Stueck Ton und schickt es an den Lautsprecher.
  if (soundMode == SND_NONE) return;  // Muss sehr oft aufgerufen werden (in loop()), sonst reisst der Ton ab.
  int16_t buf[256 * 2];               // 256 Stereo-Samples (links+rechts, identisch)
  const float rate = 16000.0f;
  float vol = volumePct / 100.0f;
  for (int i = 0; i < 256; i++) {
    float t = (soundSampleClock + i - soundStartSample) / rate;   // Zeit seit Beginn dieses Tons
    float freq = 0, amp = 0;
    if (soundMode == SND_CLICK) {                        // Kurzer, hoher Klick (Aufgabe erledigt)
      freq = 1500; amp = (t < 0.08f) ? 1.0f : 0.0f;
    } else if (soundMode == SND_BUM) {                    // Tiefes "Bum" (Finale, einmal pro Rakete)
      freq = 110; amp = (t < 0.18f) ? (1.0f - t / 0.18f * 0.3f) : 0.0f;
    } else if (soundMode == SND_ALARM) {                  // Wiederholter Weckton, bis "Wecker aus" gedrueckt wird
      float tt = fmodf(t, 0.7f);
      freq = 1000; amp = (tt < 0.35f) ? 1.0f : 0.0f;
    } else if (soundMode == SND_FANFARE) {                // Feierliche "Tada"-Tonfolge (alle Aufgaben erledigt)
      static const float notes[4] = {523.25f, 659.25f, 783.99f, 1046.50f};   // C5-E5-G5-C6, ansteigend
      const float noteLen = 0.22f;
      int idx = (int)(t / noteLen);
      if (idx >= 0 && idx < 4) {
        freq = notes[idx];
        float tn = t - idx * noteLen;                     // Zeit innerhalb dieser Note
        float fadeStart = noteLen * 0.85f;                // Kurz vor dem naechsten Ton sanft ausklingen (kein Knacken)
        amp = (tn < fadeStart) ? 1.0f : (1.0f - (tn - fadeStart) / (noteLen - fadeStart));
      }
    }
    int16_t s = 0;
    if (amp > 0.0f) {
      s = (int16_t)(amp * vol * 9000.0f * sinf(sndPhase));
      sndPhase += 2.0f * PI * freq / rate;
      if (sndPhase > 2.0f * PI) sndPhase -= 2.0f * PI;
    }
    buf[i * 2] = s; buf[i * 2 + 1] = s;
  }
  soundSampleClock += 256;
  i2sOut.write(buf, sizeof(buf));

  float endT = (soundSampleClock - soundStartSample) / rate;      // Einmalige Toene nach ihrer Dauer beenden
  if (soundMode == SND_CLICK   && endT > 0.08f) soundMode = SND_NONE;
  if (soundMode == SND_BUM     && endT > 0.18f) soundMode = SND_NONE;
  if (soundMode == SND_FANFARE && endT > 0.90f) soundMode = SND_NONE;   // 4 Noten x 0.22s
  // SND_ALARM bleibt an, bis der "Wecker aus"-Button ihn stoppt (siehe onAlarmOffBtn)
}

void frameWait() {                    // Ersetzt ein einzelnes delay(16) im Feuerwerk: haelt den Ton am Laufen
  fillAudioBuffer();
  delay(16);
}

void pauseWithSound(int ms) {         // Ersetzt ein laengeres delay(...), haelt den Ton dabei am Laufen
  for (int i = 0; i < ms / 16; i++) frameWait();
}

void playFireworks(bool finale) {    // finale = false: kurzes Feuerwerk, true: grosses Finale
  static const uint8_t pal[6][3] = {   // Farbpalette (Rot, Gruen, Blau)
    {255, 60, 60}, {255, 200, 40}, {80, 255, 120},
    {80, 180, 255}, {220, 90, 255}, {255, 255, 255}
  };
  const int MAXR = 3;                                   // Maximal so viele Raketen gleichzeitig
  const int N = 45;                                     // Anzahl Funken pro Explosion
  int rounds = finale ? 4 : 3;                          // Anzahl Durchgaenge
  int perRound = finale ? 3 : 1;                        // Raketen pro Durchgang (gleichzeitig)
  int frames = finale ? 50 : 40;                        // Dauer der Explosion in Bildern
  tft.fillScreen(TFT_BLACK);                            // Nachthimmel
  for (int r = 0; r < rounds; r++) {
    if (finale && r > 0) tft.fillScreen(TFT_BLACK);     // Beim Finale zwischen den Durchgaengen aufraeumen
    int rx[MAXR], ty[MAXR];                             // Position und Explosionshoehe je Rakete
    for (int k = 0; k < perRound; k++) {
      rx[k] = random(30, 210);
      ty[k] = random(60, 170);
    }
    for (int y = 319; y > 60; y -= 14) {                // Raketen steigen auf
      for (int k = 0; k < perRound; k++) if (y > ty[k]) tft.fillRect(rx[k] - 1, y, 3, 8, TFT_WHITE);
      frameWait();
      for (int k = 0; k < perRound; k++) if (y > ty[k]) tft.fillRect(rx[k] - 1, y, 3, 8, TFT_BLACK);
    }
    if (finale) startSound(SND_BUM);                    // "Bum": ein tiefer Ton pro Rakete, genau bei der Explosion
    float px[MAXR][N], py[MAXR][N], vx[MAXR][N], vy[MAXR][N];   // Position und Geschwindigkeit je Funke
    const uint8_t* c[MAXR];                             // Farbe je Rakete
    for (int k = 0; k < perRound; k++) {
      c[k] = pal[random(0, 6)];
      for (int i = 0; i < N; i++) {                     // Funken in alle Richtungen schicken
        float a = random(0, 628) / 100.0f;              // Zufaelliger Winkel (0 bis 2*Pi)
        float sp = random(20, 60) / 10.0f;              // Zufaellige Geschwindigkeit
        px[k][i] = rx[k]; py[k][i] = ty[k];
        vx[k][i] = cosf(a) * sp;
        vy[k][i] = sinf(a) * sp;
      }
    }
    for (int f = 0; f < frames; f++) {                  // Explosion animieren
      float fade = 1.0f - f / (float)frames;            // Funken werden mit der Zeit dunkler
      for (int k = 0; k < perRound; k++) {
        uint16_t col = tft.color565((uint8_t)(c[k][0] * fade), (uint8_t)(c[k][1] * fade), (uint8_t)(c[k][2] * fade));
        for (int i = 0; i < N; i++) {
          px[k][i] += vx[k][i];                         // Funke bewegen
          py[k][i] += vy[k][i];
          vy[k][i] += 0.12f;                            // Schwerkraft zieht nach unten
          vx[k][i] *= 0.97f;                            // Luftwiderstand
          vy[k][i] *= 0.97f;
          tft.fillRect((int)px[k][i], (int)py[k][i], 2, 2, col);   // Funke zeichnen
        }
      }
      frameWait();                                       // ca. 60 Bilder pro Sekunde, Ton laeuft dabei weiter
    }
  }
  tft.setTextColor(TFT_WHITE);                          // Text einblenden
  tft.setTextSize(3);
  if (finale) {
    startSound(SND_FANFARE);                            // Feierliche Tada-Melodie zum Abschluss-Text
    tft.drawCenterString("Alles", 120, 110);
    tft.drawCenterString("geschafft!", 120, 145);
    pauseWithSound(2200);                                // Ton laeuft waehrend der Text zu sehen ist
  } else {
    tft.drawCenterString("Geschafft!", 120, 145);
    delay(700);
  }
  lv_obj_invalidate(lv_screen_active());                // LVGL soll den ganzen Bildschirm neu zeichnen
}

void playDinoAnim(bool finale) {     // Alternative zum Feuerwerk: ein tanzender Dino. Kein "Bum" (das gehoert zu den
                                      // Raketen) - nur der normale Klick je Aufgabe und bei allen erledigten die Fanfare.
  static const uint8_t pal[4][3] = {                    // Ein paar froehliche Dino-Farben, pro Tanz zufaellig gewaehlt
    {90, 200, 120}, {230, 150, 60}, {120, 170, 230}, {220, 90, 130}
  };
  const uint8_t* c = pal[random(0, 4)];
  uint16_t bodyCol  = tft.color565(c[0], c[1], c[2]);
  uint16_t darkCol  = tft.color565((uint8_t)(c[0] * 0.6f), (uint8_t)(c[1] * 0.6f), (uint8_t)(c[2] * 0.6f));         // fuer Stacheln
  uint16_t bellyCol = tft.color565((uint8_t)min(255, c[0] + 70), (uint8_t)min(255, c[1] + 70), (uint8_t)min(255, c[2] + 70));  // heller Bauch
  int frames = finale ? 160 : 70;                       // Beim Finale tanzt der Dino deutlich laenger
  int cx = 120, baseY = 220;                            // Bildschirmmitte / "Boden"-Linie
  const int ex0 = 35, ey0 = 110, ew = 165, eh = 145;    // Bereich, der jedes Bild geloescht wird (nicht der ganze Schirm -> kein Flackern)

  tft.fillScreen(TFT_BLACK);                            // Einmal den ganzen Schirm loeschen, danach nur noch den Dino-Bereich
  for (int f = 0; f < frames; f++) {
    tft.fillRect(ex0, ey0, ew, eh, TFT_BLACK);           // Nur das kleine Dino-Rechteck loeschen: viel schneller, kein Flackern
    float t = f * 0.25f;
    int bob       = (int)(10.0f * fabsf(sinf(t)));        // Auf und ab huepfen
    int tailSwing = (int)(16.0f * sinf(t * 1.3f));        // Schwanz wedelt
    int legSwing  = (int)(7.0f * sinf(t * 2.0f));         // Beine schwingen weich (statt hartem Umschalten) gegenlaeufig
    int armSwing  = (int)(5.0f * sinf(t * 2.0f + PI));    // Aermchen schwingen gegen die Beine
    bool blink    = (f % 50) >= 47;                       // Alle paar Sekunden kurz blinzeln
    int y = baseY - bob;

    tft.fillRoundRect(cx - 34, y - 48, 68, 48, 20, bodyCol);          // Koerper (runder als vorher)
    tft.fillRoundRect(cx - 18, y - 26, 38, 22, 10, bellyCol);         // Heller Bauch
    tft.fillCircle(cx + 30, y - 58, 20, bodyCol);                     // Kopf
    tft.fillCircle(cx + 42, y - 54, 8, bellyCol);                     // Heller Schnauzen-Ansatz
    for (int i = 0; i < 3; i++) {                                     // Ruecken-Stacheln (nur auf dem Koerper, nicht bis zum Kopf)
      int sx = cx - 32 + i * 14;
      tft.fillTriangle(sx, y - 46, sx + 6, y - 62, sx + 12, y - 46, darkCol);
    }
    if (blink) {
      tft.fillRect(cx + 34, y - 63, 8, 2, TFT_BLACK);                 // Blinzeln: nur ein Strich statt Auge
    } else {
      tft.fillCircle(cx + 38, y - 62, 5, TFT_WHITE);                  // Augapfel
      tft.fillCircle(cx + 39, y - 62, 2, TFT_BLACK);                  // Pupille
    }
    tft.fillTriangle(cx - 34, y - 30, cx - 34 - 36, y - 30 + tailSwing, cx - 34, y - 16, bodyCol);   // Schwanz
    tft.fillRoundRect(cx - 32, y - 20 + armSwing, 9, 16, 4, bodyCol);  // Kleines Aermchen, wippt leicht gegen die Beine
    tft.fillRoundRect(cx - 20, y, 16, 20 + legSwing, 4, bodyCol);      // Beine: weiches, gegenlaeufiges Wippen
    tft.fillRoundRect(cx + 6,  y, 16, 20 - legSwing, 4, bodyCol);

    frameWait();                                          // ca. 60 Bilder/Sekunde, Ton laeuft dabei weiter
  }

  tft.setTextColor(TFT_WHITE);
  tft.setTextSize(3);
  if (finale) {
    startSound(SND_FANFARE);
    tft.drawCenterString("Alles", 120, 110);
    tft.drawCenterString("geschafft!", 120, 145);
    pauseWithSound(2200);
  } else {
    tft.drawCenterString("Geschafft!", 120, 145);
    delay(700);
  }
  lv_obj_invalidate(lv_screen_active());
}

void playCelebration(bool finale) {   // Je nach Einstellung Feuerwerk oder tanzenden Dino zeigen
  if (dinoMode) playDinoAnim(finale);
  else playFireworks(finale);
}

// ====================================================================
//  8) COUNTDOWN-LOGIK
// ====================================================================
void showTime() {                    // Zeit als MM:SS anzeigen, Balken auf die verbleibende Zeit setzen
  uint32_t sec = (remainingMs + 999) / 1000;            // Aufrunden auf ganze Sekunden
  lv_label_set_text_fmt(lblTime, "%02u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
  uint32_t totalMs = (uint32_t)durationMin * 60000UL;   // Volle Dauer = Balken ganz voll
  lv_bar_set_range(progBar, 0, (int32_t)totalMs);
  lv_bar_set_value(progBar, (int32_t)remainingMs, LV_ANIM_OFF);   // Schrumpft auf 0, wenn die Zeit ablaeuft
}

void uncheckAllTasks() {             // Alle Haken entfernen
  uint32_t n = lv_obj_get_child_count(taskList);
  for (uint32_t i = 0; i < n; i++) {
    lv_obj_remove_state(lv_obj_get_child(taskList, i), LV_STATE_CHECKED);
  }
}

void updateStartButton() {           // Symbol des Start/Stop/Neustart-Buttons an den Zustand anpassen (nur Icon, kein Text)
  lv_obj_t* btn = lv_obj_get_parent(lblStart);          // Der Button ist der Elternteil des Labels
  lv_obj_remove_state(btn, LV_STATE_DISABLED);          // Button ist jetzt in jedem Zustand bedienbar (kein Sperren mehr)
  if (state == RUNNING) lv_label_set_text(lblStart, LV_SYMBOL_STOP);                   // Laeuft: Stop anbieten
  else if (state == FINISHED || state == PAUSED) lv_label_set_text(lblStart, LV_SYMBOL_REFRESH);   // Abgelaufen oder gestoppt: Neustart anbieten
  else lv_label_set_text(lblStart, LV_SYMBOL_PLAY);     // Steht (IDLE): Start anbieten
}

void resetAll() {                    // Countdown zurueck auf Anfang, Haken entfernen
  state = IDLE;
  remainingMs = (uint32_t)durationMin * 60000UL;
  updateStartButton();
  lv_obj_set_style_text_color(lblTime, lv_color_white(), 0);
  uncheckAllTasks();
  showTime();
  sendProgress();                                       // Fortschritt zuruecksetzen, z.B. "0/5"
}

void onStart(lv_event_t* e) {        // Start/Stop/Neustart-Button gedrueckt: Wirkung haengt vom aktuellen Zustand ab
  if (state == IDLE) {                                  // Steht: starten
    endTimeMs = millis() + remainingMs;
    state = RUNNING;
  } else if (state == RUNNING) {                        // Laeuft: jetzt wirklich abbrechen (kein Pausieren/Fortsetzen)
    state = PAUSED;                                      // Zeigt ab jetzt das Neustart-Symbol, siehe updateStartButton()
  } else if (state == FINISHED || state == PAUSED) {    // Abgelaufen oder manuell gestoppt: von vorne
    resetAll();
    return;
  }
  updateStartButton();
  showTime();
}

void onReset(lv_event_t* e) {        // Reset gedrueckt
  resetAll();
}

void tickCountdown(lv_timer_t* t) {  // Wird alle 200 ms aufgerufen
  if (state == RUNNING) {
    int32_t left = (int32_t)(endTimeMs - millis());     // Verbleibende Zeit berechnen
    if (left <= 0) {                                    // Zeit ist um
      remainingMs = 0;
      state = FINISHED;
      updateStartButton();
      lv_obj_set_style_text_color(lblTime, lv_palette_main(LV_PALETTE_RED), 0);
      alarmPending = true;                              // Bildschirm blinken lassen
      if (!allTasksDone()) {                            // Zeit um, aber nicht alles erledigt
        sendMqtt(MQTT_TOPIC_FAILED, "1");               // Signal nach aussen (z.B. fuer Loxone), kurzer Impuls (siehe unten)
        mqttFailedResetAt = millis() + 500;             // ... und in 500ms automatisch wieder auf "0" zuruecksetzen
        mqttFailedResetPending = true;
        ringingAlarm = true;                            // Und jetzt auch hoerbar: derselbe Weckton+Bildschirm wie beim Morgenalarm,
        ringStartMs = millis();                         // (stoppt automatisch nach RING_TIMEOUT_MS, siehe tickNet())
        startSound(SND_ALARM);                          // bis "Wecker aus" gedrueckt wird
        lv_obj_remove_flag(ringOverlay, LV_OBJ_FLAG_HIDDEN);
      }
    } else {
      remainingMs = (uint32_t)left;
    }
  }
  showTime();
}

bool getNow(struct tm* ti) {         // Aktuelle Uhrzeit holen; false = noch nicht per Internet synchronisiert
  if (!getLocalTime(ti, 0)) return false;               // 0 = nicht warten
  return ti->tm_year > (2020 - 1900);                   // Jahr unter 2021 = Uhr noch nicht gestellt
}

void showIdle() {                    // Ruhebildschirm einblenden und dimmen
  idleActive = true;
  lv_obj_remove_flag(idleScr, LV_OBJ_FLAG_HIDDEN);
  tft.setBrightness(IDLE_BRIGHTNESS);
}

void wakeFromIdle() {                // Ruhebildschirm ausblenden, normale Helligkeit
  if (!idleActive) return;
  idleActive = false;
  lv_obj_add_flag(idleScr, LV_OBJ_FLAG_HIDDEN);
  tft.setBrightness(brightness);
  lv_display_trigger_activity(NULL);                    // Zaehler fuer "Inaktivitaet" zuruecksetzen
}

void onIdleTap(lv_event_t* e) {      // Tipp auf den Ruhebildschirm: nur aufwecken, sonst nichts ausloesen
  wakeFromIdle();
}

void stopRinging() {                 // Klingeln beenden (manuell per Button oder automatisch nach Timeout)
  ringingAlarm = false;
  soundMode = SND_NONE;
  lv_obj_add_flag(ringOverlay, LV_OBJ_FLAG_HIDDEN);
}

void onAlarmOffBtn(lv_event_t* e) {  // "Wecker aus" gedrueckt: Klingeln stoppen
  stopRinging();
}

void startRoutineFromAlarm() {       // Wecker hat ausgeloest: Routine automatisch starten
  wakeFromIdle();                                       // Falls der Ruhebildschirm aktiv war
  lv_display_trigger_activity(NULL);
  lv_tabview_set_active(tabs, 0, LV_ANIM_OFF);          // Auf den Tab "Routine" wechseln
  resetAll();                                           // Alles auf Anfang (volle Dauer, Haken weg)
  endTimeMs = millis() + remainingMs;                   // Countdown ab jetzt laufen lassen
  state = RUNNING;
  updateStartButton();
  tft.setBrightness(brightness);                        // Falls das Display gedimmt war
  ringingAlarm = true;                                  // Klingel-Bildschirm einblenden und Ton starten
  ringStartMs = millis();                               // (stoppt automatisch nach RING_TIMEOUT_MS, siehe tickNet())
  startSound(SND_ALARM);
  lv_obj_remove_flag(ringOverlay, LV_OBJ_FLAG_HIDDEN);
}

void tickNet(lv_timer_t* t) {        // Wird jede Sekunde aufgerufen: Uhrzeit, Wecker, Ruhebildschirm, Netzwerkstatus
  static const char* dayNames[7] = {"Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag"};
  struct tm ti;
  bool timeOk = getNow(&ti);                            // Ist die Uhrzeit bekannt?
  char clk[8] = "--:--";
  if (timeOk) snprintf(clk, sizeof(clk), "%02d:%02d", ti.tm_hour, ti.tm_min);

  // Zeile im Routine-Tab: Weckzeit und aktuelle Uhrzeit
  if (alarmOn) lv_label_set_text_fmt(lblAlarm, LV_SYMBOL_BELL " %02d:%02d | %s", alarmHour, alarmMin, clk);
  else         lv_label_set_text_fmt(lblAlarm, "Wecker aus | %s", clk);

  // Statusblock in den Einstellungen
  lv_label_set_text_fmt(lblNet, "Uhrzeit: %s\nWLAN: %s\nMQTT: %s",
                        timeOk ? clk : "wird geholt ...",
                        wifiOk ? "verbunden" : "getrennt",
                        mqttOk ? "verbunden" : "getrennt");

  // Ruhebildschirm: Uhrzeit und Datum aktualisieren bzw. nach 15 Minuten ohne Beruehrung einblenden
  if (idleActive) {
    lv_label_set_text(idleTime, clk);
    if (timeOk) lv_label_set_text_fmt(idleDate, "%s\n%02d.%02d.%04d", dayNames[ti.tm_wday],
                                      ti.tm_mday, ti.tm_mon + 1, ti.tm_year + 1900);
  } else if ((state == IDLE || state == FINISHED || state == PAUSED) && lv_display_get_inactive_time(NULL) > IDLE_MS) {
    lv_label_set_text(idleTime, clk);                   // Nur wenn kein Countdown laeuft oder pausiert ist
    if (timeOk) lv_label_set_text_fmt(idleDate, "%s\n%02d.%02d.%04d", dayNames[ti.tm_wday],
                                      ti.tm_mday, ti.tm_mon + 1, ti.tm_year + 1900);
    showIdle();
  }

  if (ringingAlarm && (uint32_t)(millis() - ringStartMs) > RING_TIMEOUT_MS) {   // Nach 15 Min automatisch stoppen
    stopRinging();
  }

  if (timeOk && alarmOn) {                              // Wecker pruefen
    int key = ti.tm_yday * 1440 + ti.tm_hour * 60 + ti.tm_min;   // Eindeutige Nummer fuer diese Minute des Jahres
    bool dayOk = (alarmDays & (1 << ((ti.tm_wday + 6) % 7))) != 0;   // Ist heute ein gewaehlter Wochentag? (Mo=Bit0)
    if (dayOk && ti.tm_hour == alarmHour && ti.tm_min == alarmMin &&
        key != lastFiredKey && key != ignoreKey) {      // Weckzeit erreicht und noch nicht ausgeloest
      lastFiredKey = key;                               // Merken, damit es in dieser Minute nur einmal passiert
      startRoutineFromAlarm();                          // Routine starten
    }
  }
}

// ====================================================================
//  9) AUFGABENLISTE
// ====================================================================
void countTasks(int &done, int &total) {   // Zaehlt, wie viele von wie vielen Aufgaben abgehakt sind
  total = taskCount;                       // Nicht die Kindelemente zaehlen: taskList enthaelt am Ende
  done = 0;                                // zusaetzlich den Neustart-Button, der kein Haekchen hat
  for (int i = 0; i < taskCount; i++) {
    if (lv_obj_has_state(lv_obj_get_child(taskList, i), LV_STATE_CHECKED)) done++;
  }
}

void sendProgress() {                // Schickt den Fortschritt an MQTT: als "erledigt/gesamt"-Text UND als zwei einzelne Zahlen
  int done, total;
  countTasks(done, total);
  char buf[12];
  snprintf(buf, sizeof(buf), "%d/%d", done, total);
  sendMqtt(MQTT_TOPIC_PROGRESS, buf);
  char n[6];
  snprintf(n, sizeof(n), "%d", done);
  sendMqtt(MQTT_TOPIC_DONE, n);        // Nur die Anzahl erledigter Aufgaben, z.B. "2"
  snprintf(n, sizeof(n), "%d", total);
  sendMqtt(MQTT_TOPIC_TOTAL, n);       // Nur die maximale Anzahl Aufgaben, z.B. "5"
}

bool allTasksDone() {                // Sind alle Aufgaben abgehakt?
  int done, total;
  countTasks(done, total);
  return total > 0 && done == total;
}

void onTaskToggled(lv_event_t* e) {  // Haken gesetzt oder entfernt
  lv_obj_t* cb = (lv_obj_t*)lv_event_get_target(e);
  if (lv_obj_has_state(cb, LV_STATE_CHECKED)) {         // Nur beim Setzen des Hakens
    sendMqtt(MQTT_TOPIC, "1");                          // "1" an MQTT schicken (kurzer Impuls, siehe unten)
    mqttTaskResetAt = millis() + 500;                   // ... und in 500ms automatisch wieder auf "0" zuruecksetzen
    mqttTaskResetPending = true;
    if (allTasksDone()) finalePending = true;           // Letzte Aufgabe: grosses Finale, danach Reset (Toene: siehe playFireworks)
    else { fireworksPending = true; startSound(SND_CLICK); }   // Sonst normales Feuerwerk mit kurzem Klick
  }
  sendProgress();                                       // Bei jedem Haken (auch beim Entfernen): Fortschritt melden
}

// Vorab-Deklaration: makeButton() wird ab hier mehrfach gebraucht, ist aber erst
// weiter unten (im Abschnitt "Hilfsfunktionen") tatsaechlich definiert.
lv_obj_t* makeButton(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb);

void addTaskWidget(int idx) {        // Eine Aufgabe als Checkbox in die Liste einfuegen
  lv_obj_t* cb = lv_checkbox_create(taskList);
  lv_checkbox_set_text(cb, tasks[idx].c_str());
  lv_obj_set_width(cb, LV_PCT(100));
  lv_obj_set_style_text_font(cb, &lv_font_montserrat_20, 0);
  lv_obj_add_event_cb(cb, onTaskToggled, LV_EVENT_VALUE_CHANGED, NULL);
}

void rebuildTaskList() {             // Liste komplett neu aufbauen
  lv_obj_clean(taskList);
  for (int i = 0; i < taskCount; i++) addTaskWidget(i);
  lv_obj_t* br = makeButton(taskList, LV_SYMBOL_REFRESH " Neustart", 200, 40, onReset);   // Letztes Element in der Liste: nur sichtbar, wenn man bis ans Ende scrollt
  lv_obj_set_style_margin_top(br, 6, 0);
}

void closeAddPanel() {               // Fenster "Neue Aufgabe" schliessen
  if (addPanel) {
    lv_obj_delete_async(addPanel);
    addPanel = nullptr;
    addTa = nullptr;
  }
}

void rebuildManageList();            // Vorab-Deklaration (Funktion steht weiter unten)

void onAddConfirm(lv_event_t* e) {   // "Hinzufuegen" oder Haken auf der Tastatur
  if (addTa) {
    const char* txt = lv_textarea_get_text(addTa);
    if (strlen(txt) > 0 && taskCount < MAX_TASKS) {
      tasks[taskCount] = txt;
      taskCount++;
      saveTasks();
      rebuildTaskList();                // Statt nur anzuhaengen: komplett neu aufbauen, damit der Neustart-Button am Ende bleibt
      sendProgress();                   // Neue Gesamtanzahl gleich an MQTT melden
    }
  }
  closeAddPanel();
  rebuildManageList();                // Falls das Verwaltungs-Fenster offen ist: Liste dort ebenfalls aktualisieren
}

void onAddCancel(lv_event_t* e) {    // "Abbrechen"
  closeAddPanel();
}

void openAddPanel(lv_event_t* e) {   // "+" gedrueckt: Fenster mit Tastatur oeffnen
  if (addPanel || taskCount >= MAX_TASKS) return;
  addPanel = lv_obj_create(lv_screen_active());         // Vollbild-Fenster ueber allem
  lv_obj_set_size(addPanel, 240, 320);
  lv_obj_set_pos(addPanel, 0, 0);
  lv_obj_set_style_radius(addPanel, 0, 0);
  lv_obj_set_style_border_width(addPanel, 0, 0);
  lv_obj_set_style_pad_all(addPanel, 0, 0);
  lv_obj_remove_flag(addPanel, LV_OBJ_FLAG_SCROLLABLE);

  addTa = lv_textarea_create(addPanel);                 // Eingabefeld
  lv_textarea_set_one_line(addTa, true);
  lv_textarea_set_max_length(addTa, 24);
  lv_textarea_set_placeholder_text(addTa, "Neue Aufgabe");
  lv_obj_set_size(addTa, 228, 40);
  lv_obj_set_pos(addTa, 6, 6);

  lv_obj_t* bc = lv_button_create(addPanel);            // Abbrechen-Button
  lv_obj_set_size(bc, 108, 36);
  lv_obj_set_pos(bc, 6, 52);
  lv_obj_t* lc = lv_label_create(bc);
  lv_label_set_text(lc, "Abbrechen");
  lv_obj_center(lc);
  lv_obj_add_event_cb(bc, onAddCancel, LV_EVENT_CLICKED, NULL);

  lv_obj_t* bo = lv_button_create(addPanel);            // Hinzufuegen-Button
  lv_obj_set_size(bo, 108, 36);
  lv_obj_set_pos(bo, 126, 52);
  lv_obj_t* lo = lv_label_create(bo);
  lv_label_set_text(lo, "Hinzufuegen");
  lv_obj_center(lo);
  lv_obj_add_event_cb(bo, onAddConfirm, LV_EVENT_CLICKED, NULL);

  lv_obj_t* kb = lv_keyboard_create(addPanel);          // Bildschirmtastatur
  lv_obj_set_size(kb, 240, 180);
  lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
  lv_keyboard_set_textarea(kb, addTa);                  // Tastatur schreibt ins Eingabefeld
  lv_obj_add_event_cb(kb, onAddConfirm, LV_EVENT_READY, NULL);   // Haken auf der Tastatur = hinzufuegen
  lv_obj_add_state(addTa, LV_STATE_FOCUSED);            // Cursor im Eingabefeld anzeigen
}

// ---------- Aufgaben verwalten: loeschen, verschieben, neue anlegen ----------
void moveTaskUp(int idx) {           // Aufgabe mit der darueber liegenden tauschen
  if (idx <= 0 || idx >= taskCount) return;
  String tmp = tasks[idx]; tasks[idx] = tasks[idx - 1]; tasks[idx - 1] = tmp;
  saveTasks();
  rebuildTaskList();
}

void moveTaskDown(int idx) {         // Aufgabe mit der darunter liegenden tauschen
  if (idx < 0 || idx >= taskCount - 1) return;
  String tmp = tasks[idx]; tasks[idx] = tasks[idx + 1]; tasks[idx + 1] = tmp;
  saveTasks();
  rebuildTaskList();
}

void deleteTask(int idx) {           // Aufgabe entfernen, restliche ruecken nach
  if (idx < 0 || idx >= taskCount) return;
  for (int i = idx; i < taskCount - 1; i++) tasks[i] = tasks[i + 1];
  taskCount--;
  saveTasks();
  rebuildTaskList();
  sendProgress();                      // Neue Gesamtanzahl gleich an MQTT melden
}

void closeManagePanel() {            // Fenster "Aufgaben verwalten" schliessen
  if (managePanel) {
    lv_obj_delete_async(managePanel);
    managePanel = nullptr;
    manageList = nullptr;
  }
}

void onManageBack(lv_event_t* e) {   // "Zurueck" gedrueckt
  closeManagePanel();
}

void onManageAddBtn(lv_event_t* e) { // "Neue Aufgabe" gedrueckt: denselben Dialog wie bisher oeffnen
  openAddPanel(e);
}

// Vorab-Deklarationen: Beide Funktionen werden hier schon gebraucht, sind aber
// erst weiter unten in der Datei definiert (im Abschnitt "Hilfsfunktionen").
lv_obj_t* makeButton(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb);
lv_obj_t* makeRow(lv_obj_t* parent);

void rebuildManageList() {           // Liste im Verwaltungsfenster neu aufbauen (eine Zeile pro Aufgabe)
  if (!manageList) return;
  lv_obj_clean(manageList);
  for (int i = 0; i < taskCount; i++) {
    lv_obj_t* row = makeRow(manageList);
    lv_obj_t* lbl = lv_label_create(row);
    lv_label_set_text(lbl, tasks[i].c_str());
    lv_obj_set_flex_grow(lbl, 1);                       // Text nimmt den restlichen Platz der Zeile ein

    lv_obj_t* bUp = lv_button_create(row);              // Nach oben verschieben
    lv_obj_set_size(bUp, 32, 30);
    lv_obj_t* lUp = lv_label_create(bUp);
    lv_label_set_text(lUp, LV_SYMBOL_UP);
    lv_obj_center(lUp);
    lv_obj_add_event_cb(bUp, [](lv_event_t* e2) {
      moveTaskUp((int)(intptr_t)lv_event_get_user_data(e2));
      rebuildManageList();
    }, LV_EVENT_CLICKED, (void*)(intptr_t)i);

    lv_obj_t* bDown = lv_button_create(row);            // Nach unten verschieben
    lv_obj_set_size(bDown, 32, 30);
    lv_obj_t* lDown = lv_label_create(bDown);
    lv_label_set_text(lDown, LV_SYMBOL_DOWN);
    lv_obj_center(lDown);
    lv_obj_add_event_cb(bDown, [](lv_event_t* e2) {
      moveTaskDown((int)(intptr_t)lv_event_get_user_data(e2));
      rebuildManageList();
    }, LV_EVENT_CLICKED, (void*)(intptr_t)i);

    lv_obj_t* bDel = lv_button_create(row);             // Loeschen
    lv_obj_set_size(bDel, 32, 30);
    lv_obj_set_style_bg_color(bDel, lv_palette_main(LV_PALETTE_RED), 0);
    lv_obj_t* lDel = lv_label_create(bDel);
    lv_label_set_text(lDel, LV_SYMBOL_TRASH);
    lv_obj_center(lDel);
    lv_obj_add_event_cb(bDel, [](lv_event_t* e2) {
      deleteTask((int)(intptr_t)lv_event_get_user_data(e2));
      rebuildManageList();
    }, LV_EVENT_CLICKED, (void*)(intptr_t)i);
  }
}

void openManagePanel(lv_event_t* e) {   // "Aufgaben verwalten" gedrueckt: Fenster oeffnen
  if (managePanel) return;
  managePanel = lv_obj_create(lv_screen_active());      // Vollbild-Fenster ueber allem
  lv_obj_set_size(managePanel, 240, 320);
  lv_obj_set_pos(managePanel, 0, 0);
  lv_obj_set_style_radius(managePanel, 0, 0);
  lv_obj_set_style_border_width(managePanel, 0, 0);
  lv_obj_set_style_pad_all(managePanel, 6, 0);
  lv_obj_remove_flag(managePanel, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* title = lv_label_create(managePanel);
  lv_label_set_text(title, "Aufgaben verwalten");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 0);

  manageList = lv_obj_create(managePanel);              // Scrollbare Liste mit einer Zeile pro Aufgabe
  lv_obj_set_size(manageList, 216, 188);
  lv_obj_align(manageList, LV_ALIGN_TOP_MID, 0, 30);
  lv_obj_set_flex_flow(manageList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(manageList, 6, 0);
  rebuildManageList();

  lv_obj_t* addBtn = makeButton(managePanel, LV_SYMBOL_PLUS " Neue Aufgabe", 216, 40, onManageAddBtn);
  lv_obj_align(addBtn, LV_ALIGN_BOTTOM_MID, 0, -46);

  lv_obj_t* backBtn = makeButton(managePanel, LV_SYMBOL_LEFT " Zurueck", 216, 40, onManageBack);
  lv_obj_align(backBtn, LV_ALIGN_BOTTOM_MID, 0, -4);
}

// ====================================================================
//  10) EINSTELLUNGEN
// ====================================================================
void applyDuration() {               // Neue Dauer uebernehmen und speichern
  lv_label_set_text_fmt(lblDur, "%d min", durationMin);
  prefs.putInt("min", durationMin);
  if (state == IDLE) {               // Nur wenn der Countdown nicht laeuft, sofort anzeigen
    remainingMs = (uint32_t)durationMin * 60000UL;
    showTime();
  }
}

void onDurMinus(lv_event_t* e) {     // "-" gedrueckt: 5 Minuten weniger
  if (durationMin > 5) durationMin -= 5;
  applyDuration();
}

void onDurPlus(lv_event_t* e) {      // "+" gedrueckt: 5 Minuten mehr
  if (durationMin < 120) durationMin += 5;
  applyDuration();
}

void onBrightness(lv_event_t* e) {   // Helligkeits-Regler bewegt
  lv_obj_t* s = (lv_obj_t*)lv_event_get_target(e);
  brightness = lv_slider_get_value(s);
  tft.setBrightness(brightness);                        // Sofort anwenden
  if (lv_event_get_code(e) == LV_EVENT_RELEASED) prefs.putInt("bri", brightness);  // Beim Loslassen speichern
}

void onVolume(lv_event_t* e) {        // Lautstaerke-Regler bewegt
  lv_obj_t* s = (lv_obj_t*)lv_event_get_target(e);
  volumePct = lv_slider_get_value(s);
  if (lv_event_get_code(e) == LV_EVENT_RELEASED) prefs.putInt("vol", volumePct);  // Beim Loslassen speichern
}

void applyAlarm() {                  // Weckzeit anzeigen, speichern und Fehlausloesung verhindern
  lv_label_set_text_fmt(lblAlarmH, "%02d", alarmHour);
  lv_label_set_text_fmt(lblAlarmM, "%02d", alarmMin);
  prefs.putInt("ah", alarmHour);
  prefs.putInt("am", alarmMin);
  prefs.putBool("aon", alarmOn);
  prefs.putUChar("ad", alarmDays);
  struct tm ti;
  if (getNow(&ti)) ignoreKey = ti.tm_yday * 1440 + ti.tm_hour * 60 + ti.tm_min;   // Aktuelle Minute nicht ausloesen
}

void onAlarmSwitch(lv_event_t* e) {  // Wecker an/aus geschaltet
  lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
  alarmOn = lv_obj_has_state(sw, LV_STATE_CHECKED);
  lv_obj_t* other = (sw == swQuick) ? swSettings : swQuick;   // Den jeweils anderen Schalter mitziehen
  if (alarmOn) lv_obj_add_state(other, LV_STATE_CHECKED);
  else         lv_obj_remove_state(other, LV_STATE_CHECKED);
  applyAlarm();
}

void onAnimModeSwitch(lv_event_t* e) {   // "Tanzender Dino" an/aus geschaltet (sonst: Feuerwerk)
  lv_obj_t* sw = (lv_obj_t*)lv_event_get_target(e);
  dinoMode = lv_obj_has_state(sw, LV_STATE_CHECKED);
  prefs.putBool("dino", dinoMode);
}

void onDayToggled(lv_event_t* e) {   // Wochentag-Taste gedrueckt
  int d = (int)(intptr_t)lv_event_get_user_data(e);     // 0 = Mo ... 6 = So
  lv_obj_t* b = (lv_obj_t*)lv_event_get_target(e);
  if (lv_obj_has_state(b, LV_STATE_CHECKED)) alarmDays |= (1 << d);
  else                                       alarmDays &= ~(1 << d);
  applyAlarm();
}

void onHourMinus(lv_event_t* e) {    // Stunde zurueck (23 -> 0 usw.)
  alarmHour = (alarmHour + 23) % 24;
  applyAlarm();
}

void onHourPlus(lv_event_t* e) {     // Stunde vor
  alarmHour = (alarmHour + 1) % 24;
  applyAlarm();
}

void onMinMinus(lv_event_t* e) {     // Minute in 5er-Schritten zurueck
  alarmMin = (alarmMin + 55) % 60;
  applyAlarm();
}

void onMinPlus(lv_event_t* e) {      // Minute in 5er-Schritten vor
  alarmMin = (alarmMin + 5) % 60;
  applyAlarm();
}

lv_obj_t* makeButton(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb);   // Vorab-Deklaration (steht weiter unten)

void applyTheme() {                  // Akzentfarbe auf die gesamte Oberflaeche anwenden
  lv_theme_t* th = lv_theme_default_init(gDisp, lv_color_hex(accentRgb),
                                         lv_palette_main(LV_PALETTE_RED), true, LV_FONT_DEFAULT);   // Dunkles Design
  lv_display_set_theme(gDisp, th);
  lv_obj_report_style_change(NULL);                     // Alle vorhandenen Elemente neu einfaerben
  for (int i = 0; i < 7; i++) {                         // Wochentag-Tasten haben eine fest gesetzte Farbe,
    if (dayBtns[i]) lv_obj_set_style_bg_color(dayBtns[i], lv_color_hex(accentRgb), LV_STATE_CHECKED);   // die hier mitgezogen wird
  }
}

void closeColorPanel() {             // Fenster "Farbe waehlen" schliessen
  if (colorPanel) {
    lv_obj_delete_async(colorPanel);
    colorPanel = nullptr;
    ringCv = nullptr; ringDisc = nullptr; ringMark = nullptr;
    slSat = nullptr; slVal = nullptr;                   // Der Bildspeicher des Rings bleibt bestehen und wird wiederverwendet
  }
}

void drawRingOnce() {                // Farbring einmalig in den Bildspeicher zeichnen
  if (ringDrawn || !ringBuf) return;
  uint16_t bg = lv_color_to_u16(lv_obj_get_style_bg_color(colorPanel, LV_PART_MAIN));   // Hintergrundfarbe des Fensters
  float c = (RING_SZ - 1) / 2.0f;                       // Mittelpunkt
  for (int y = 0; y < RING_SZ; y++) {
    for (int x = 0; x < RING_SZ; x++) {
      float dx = x - c, dy = y - c;
      float r = sqrtf(dx * dx + dy * dy);               // Abstand zur Mitte
      uint16_t col = bg;
      if (r >= RING_R_IN && r <= RING_R_OUT) {          // Nur im Ringbereich faerben
        float a = atan2f(dy, dx) * 57.29578f;           // Winkel in Grad
        if (a < 0) a += 360.0f;                         // Farbton = Winkel (0 Grad = rechts, im Uhrzeigersinn)
        col = lv_color_to_u16(lv_color_hsv_to_rgb((uint16_t)a, 100, 100));
      }
      ringBuf[y * RING_SZ + x] = col;
    }
  }
  ringDrawn = true;
}

void updatePickUi() {                // Mittelkreis und Markierung an die gewaehlte Farbe anpassen
  if (!ringDisc || !ringMark) return;
  lv_obj_set_style_bg_color(ringDisc, lv_color_hsv_to_rgb(pickH, pickS, pickV), 0);
  float a = pickH * 0.0174533f;                         // Grad in Bogenmass
  lv_obj_set_pos(ringMark, 120 + (int)(RING_R_MARK * cosf(a)) - 8,
                           4 + RING_SZ / 2 + (int)(RING_R_MARK * sinf(a)) - 8);
}

void onRingTouch(lv_event_t* e) {    // Finger auf dem Ring: Farbton aus dem Winkel berechnen
  lv_indev_t* in = lv_indev_active();
  if (!in || !ringCv) return;
  lv_point_t p;
  lv_indev_get_point(in, &p);                           // Position des Fingers
  lv_area_t ar;
  lv_obj_get_coords(ringCv, &ar);                       // Lage des Rings auf dem Bildschirm
  float dx = p.x - (ar.x1 + ar.x2) / 2.0f;
  float dy = p.y - (ar.y1 + ar.y2) / 2.0f;
  if (dx * dx + dy * dy < 30.0f * 30.0f) return;        // Beruehrungen ganz in der Mitte ignorieren
  float a = atan2f(dy, dx) * 57.29578f;
  if (a < 0) a += 360.0f;
  pickH = (int)a % 360;
  updatePickUi();
}

void onPickSlider(lv_event_t* e) {   // Regler fuer Saettigung oder Helligkeit bewegt
  if (!slSat || !slVal) return;
  pickS = lv_slider_get_value(slSat);
  pickV = lv_slider_get_value(slVal);
  updatePickUi();
}

void onColorOk(lv_event_t* e) {      // OK: Farbe uebernehmen und speichern
  lv_color_t c = lv_color_hsv_to_rgb(pickH, pickS, pickV);
  accentRgb = lv_color_to_u32(c) & 0xFFFFFF;
  prefs.putUInt("acc", accentRgb);                      // Dauerhaft speichern
  applyTheme();
  closeColorPanel();
}

void onColorBack(lv_event_t* e) {    // Zurueck-Pfeil: nichts aendern
  closeColorPanel();
}

void openColorPanel(lv_event_t* e) { // "Farbe"-Button: Fenster mit Farbring oeffnen
  if (colorPanel) return;
  if (!ringBuf) {                                       // Bildspeicher fuer den Ring besorgen (bevorzugt PSRAM)
    ringBuf = (uint16_t*)heap_caps_malloc(RING_SZ * RING_SZ * 2, MALLOC_CAP_SPIRAM);
    if (!ringBuf) ringBuf = (uint16_t*)malloc(RING_SZ * RING_SZ * 2);
    if (!ringBuf) return;                               // Kein Speicher: Fenster nicht oeffnen
  }

  colorPanel = lv_obj_create(lv_screen_active());       // Vollbild-Fenster ueber allem
  lv_obj_set_size(colorPanel, 240, 320);
  lv_obj_set_pos(colorPanel, 0, 0);
  lv_obj_set_style_radius(colorPanel, 0, 0);
  lv_obj_set_style_border_width(colorPanel, 0, 0);
  lv_obj_set_style_pad_all(colorPanel, 0, 0);
  lv_obj_remove_flag(colorPanel, LV_OBJ_FLAG_SCROLLABLE);

  lv_color_hsv_t hsv = lv_color_to_hsv(lv_color_hex(accentRgb));   // Mit der aktuellen Farbe starten
  pickH = hsv.h % 360;
  pickS = hsv.s;
  pickV = hsv.v < 25 ? 25 : hsv.v;

  drawRingOnce();                                       // Ring zeichnen (nur beim ersten Mal)
  ringCv = lv_canvas_create(colorPanel);                // Zeichenfeld mit dem Ring
  lv_canvas_set_buffer(ringCv, ringBuf, RING_SZ, RING_SZ, LV_COLOR_FORMAT_RGB565);
  lv_obj_set_pos(ringCv, 28, 4);                        // (240 - 184) / 2 = 28 von links
  lv_obj_add_flag(ringCv, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(ringCv, onRingTouch, LV_EVENT_PRESSED, NULL);
  lv_obj_add_event_cb(ringCv, onRingTouch, LV_EVENT_PRESSING, NULL);

  ringDisc = lv_obj_create(colorPanel);                 // Kreis in der Mitte: zeigt die gewaehlte Farbe
  lv_obj_set_size(ringDisc, 76, 76);
  lv_obj_set_pos(ringDisc, 120 - 38, 4 + RING_SZ / 2 - 38);
  lv_obj_set_style_radius(ringDisc, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(ringDisc, 0, 0);
  lv_obj_remove_flag(ringDisc, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(ringDisc, LV_OBJ_FLAG_SCROLLABLE);

  ringMark = lv_obj_create(colorPanel);                 // Markierung auf dem Ring
  lv_obj_set_size(ringMark, 16, 16);
  lv_obj_set_style_radius(ringMark, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(ringMark, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(ringMark, 3, 0);
  lv_obj_set_style_border_color(ringMark, lv_color_white(), 0);
  lv_obj_remove_flag(ringMark, LV_OBJ_FLAG_CLICKABLE);  // Beruehrungen gehen durch zum Ring
  lv_obj_remove_flag(ringMark, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* l1 = lv_label_create(colorPanel);           // Regler Saettigung
  lv_label_set_text(l1, "Satt.");
  lv_obj_set_pos(l1, 6, 198);
  slSat = lv_slider_create(colorPanel);
  lv_obj_set_size(slSat, 160, 10);
  lv_obj_set_pos(slSat, 60, 203);
  lv_slider_set_range(slSat, 0, 100);
  lv_slider_set_value(slSat, pickS, LV_ANIM_OFF);
  lv_obj_add_event_cb(slSat, onPickSlider, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t* l2 = lv_label_create(colorPanel);           // Regler Helligkeit
  lv_label_set_text(l2, "Hell.");
  lv_obj_set_pos(l2, 6, 228);
  slVal = lv_slider_create(colorPanel);
  lv_obj_set_size(slVal, 160, 10);
  lv_obj_set_pos(slVal, 60, 233);
  lv_slider_set_range(slVal, 25, 100);                  // Nicht ganz dunkel, damit man noch alles sieht
  lv_slider_set_value(slVal, pickV, LV_ANIM_OFF);
  lv_obj_add_event_cb(slVal, onPickSlider, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t* bb = makeButton(colorPanel, LV_SYMBOL_LEFT, 100, 44, onColorBack);   // Zurueck-Pfeil links unten
  lv_obj_align(bb, LV_ALIGN_BOTTOM_LEFT, 6, -6);
  lv_obj_t* bo = makeButton(colorPanel, LV_SYMBOL_OK " OK", 100, 44, onColorOk); // OK rechts unten
  lv_obj_align(bo, LV_ALIGN_BOTTOM_RIGHT, -6, -6);

  updatePickUi();                                       // Mittelkreis und Markierung setzen
}

void onDefaultTasks(lv_event_t* e) { // "Standard-Aufgaben laden" gedrueckt
  loadDefaultTasks();
  saveTasks();
  rebuildTaskList();
}

lv_obj_t* makeRow(lv_obj_t* parent) {                   // Hilfsfunktion: unsichtbare Zeile
  lv_obj_t* r = lv_obj_create(parent);
  lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_border_width(r, 0, 0);
  lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
  lv_obj_set_style_pad_all(r, 0, 0);
  lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
  return r;
}

lv_obj_t* makeButton(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb) {   // Hilfsfunktion: Button mit Text
  lv_obj_t* b = lv_button_create(parent);
  lv_obj_set_size(b, w, h);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, text);
  lv_obj_center(l);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
  return b;
}

// ====================================================================
//  11) OBERFLAECHE AUFBAUEN
// ====================================================================
void buildUi() {
  lv_obj_t* tv = lv_tabview_create(lv_screen_active());          // Tab-Leiste
  tabs = tv;                                                     // Merken (Wecker springt damit auf "Routine")
  lv_tabview_set_tab_bar_position(tv, LV_DIR_BOTTOM);            // Leiste unten
  lv_tabview_set_tab_bar_size(tv, 44);                           // Leistenhoehe
  lv_obj_remove_flag(lv_tabview_get_content(tv), LV_OBJ_FLAG_SCROLLABLE);  // Kein Wischen zwischen Tabs
  lv_obj_t* tabRoutine = lv_tabview_add_tab(tv, "Routine");
  lv_obj_t* tabSettings = lv_tabview_add_tab(tv, "Einstellungen");
  lv_obj_set_style_pad_all(tabRoutine, 6, 0);
  lv_obj_set_style_pad_all(tabSettings, 6, 0);

  // ---------- Tab "Routine" ----------
  // Zeit und Start-Button in einer Zeile: Zeit links, Button (nur Pfeil-Icon) rechts.
  // Beides zusammen ca. 1/3 kleiner als vorher (kleinere Schrift, kleinerer Button).
  lblTime = lv_label_create(tabRoutine);                         // Zeitanzeige
  lv_obj_set_style_text_font(lblTime, &lv_font_montserrat_20, 0);
  lv_obj_align(lblTime, LV_ALIGN_TOP_LEFT, 0, 8);

  lv_obj_t* bs = makeButton(tabRoutine, LV_SYMBOL_PLAY, 48, 36, onStart);   // Nur Icon, kein Text; gesperrt waehrend der Countdown laeuft
  lv_obj_align(bs, LV_ALIGN_TOP_RIGHT, 0, 0);
  lblStart = lv_obj_get_child(bs, 0);                            // Beschriftung (Icon) merken

  progBar = lv_bar_create(tabRoutine);                           // Balken: zeigt die verbleibende Zeit, schrumpft auf 0
  lv_obj_set_size(progBar, 228, 14);
  lv_obj_align(progBar, LV_ALIGN_TOP_MID, 0, 40);

  lblAlarm = lv_label_create(tabRoutine);                        // Zeile: Weckzeit und aktuelle Uhrzeit
  lv_label_set_text(lblAlarm, "Wecker aus | --:--");
  lv_obj_set_width(lblAlarm, 176);
  lv_obj_align(lblAlarm, LV_ALIGN_TOP_LEFT, 0, 62);

  swQuick = lv_switch_create(tabRoutine);                        // Schneller Ein/Aus-Schalter fuer den Wecker
  lv_obj_set_size(swQuick, 44, 24);
  lv_obj_align(swQuick, LV_ALIGN_TOP_RIGHT, 0, 58);
  if (alarmOn) lv_obj_add_state(swQuick, LV_STATE_CHECKED);
  lv_obj_add_event_cb(swQuick, onAlarmSwitch, LV_EVENT_VALUE_CHANGED, NULL);

  taskList = lv_obj_create(tabRoutine);                          // Aufgabenliste (scrollbar; Neustart-Button haengt unten als letztes Element dran)
  lv_obj_set_size(taskList, 228, 160);
  lv_obj_align(taskList, LV_ALIGN_TOP_LEFT, 0, 90);
  lv_obj_set_flex_flow(taskList, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(taskList, 10, 0);
  rebuildTaskList();                                             // Erzeugt die Aufgaben UND haengt den Neustart-Button als letztes Element an (siehe oben)

  // ---------- Tab "Einstellungen" ----------
  lv_obj_set_flex_flow(tabSettings, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(tabSettings, 10, 0);

  lv_obj_t* l1 = lv_label_create(tabSettings);
  lv_label_set_text(l1, "Countdown-Dauer");

  lv_obj_t* row = makeRow(tabSettings);                          // [-]  45 min  [+]
  makeButton(row, LV_SYMBOL_MINUS, 60, 40, onDurMinus);
  lblDur = lv_label_create(row);
  lv_obj_set_style_text_font(lblDur, &lv_font_montserrat_20, 0);
  makeButton(row, LV_SYMBOL_PLUS, 60, 40, onDurPlus);
  applyDuration();

  lv_obj_t* lw = lv_label_create(tabSettings);                   // Wecker: Titel + Ein/Aus-Schalter
  lv_label_set_text(lw, "Wecker (startet den Countdown)");

  lv_obj_t* rowSw = makeRow(tabSettings);                        // "Wecker aktiv  [Schalter]"
  lv_obj_t* lsw = lv_label_create(rowSw);
  lv_label_set_text(lsw, "Wecker aktiv");
  lv_obj_t* sw = lv_switch_create(rowSw);
  swSettings = sw;
  if (alarmOn) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, onAlarmSwitch, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t* rowT = makeRow(tabSettings);                         // [-] 06 [+]  :  [-] 00 [+]
  makeButton(rowT, LV_SYMBOL_MINUS, 38, 40, onHourMinus);
  lblAlarmH = lv_label_create(rowT);
  lv_obj_set_style_text_font(lblAlarmH, &lv_font_montserrat_20, 0);
  makeButton(rowT, LV_SYMBOL_PLUS, 38, 40, onHourPlus);
  lv_obj_t* colon = lv_label_create(rowT);
  lv_label_set_text(colon, ":");
  makeButton(rowT, LV_SYMBOL_MINUS, 38, 40, onMinMinus);
  lblAlarmM = lv_label_create(rowT);
  lv_obj_set_style_text_font(lblAlarmM, &lv_font_montserrat_20, 0);
  makeButton(rowT, LV_SYMBOL_PLUS, 38, 40, onMinPlus);

  lv_obj_t* ld = lv_label_create(tabSettings);                   // Wochentage, an denen der Wecker gilt
  lv_label_set_text(ld, "Wochentage");
  static const char* dn[7] = {"Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"};
  lv_obj_t* rowD = makeRow(tabSettings);
  for (int i = 0; i < 7; i++) {
    lv_obj_t* b = lv_button_create(rowD);
    lv_obj_set_size(b, 30, 34);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);                   // Taste bleibt gedrueckt = Tag aktiv
    lv_obj_set_style_bg_color(b, lv_palette_darken(LV_PALETTE_GREY, 2), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(accentRgb), LV_STATE_CHECKED);   // Akzentfarbe statt fixem Gruen
    if (alarmDays & (1 << i)) lv_obj_add_state(b, LV_STATE_CHECKED);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, dn[i]);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, onDayToggled, LV_EVENT_VALUE_CHANGED, (void*)(intptr_t)i);
    dayBtns[i] = b;                                      // Merken, damit applyTheme() die Farbe spaeter aendern kann
  }
  applyAlarm();

  lv_obj_t* l2 = lv_label_create(tabSettings);
  lv_label_set_text(l2, "Helligkeit");

  lv_obj_t* sl = lv_slider_create(tabSettings);                  // Helligkeits-Regler
  lv_obj_set_width(sl, 190);
  lv_obj_set_style_margin_left(sl, 12, 0);
  lv_slider_set_range(sl, 20, 255);
  lv_slider_set_value(sl, brightness, LV_ANIM_OFF);
  lv_obj_add_event_cb(sl, onBrightness, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_event_cb(sl, onBrightness, LV_EVENT_RELEASED, NULL);

  lv_obj_t* l3 = lv_label_create(tabSettings);
  lv_label_set_text(l3, "Lautstaerke");

  lv_obj_t* slVol = lv_slider_create(tabSettings);               // Lautstaerke-Regler
  lv_obj_set_width(slVol, 190);
  lv_obj_set_style_margin_left(slVol, 12, 0);
  lv_slider_set_range(slVol, 0, 100);
  lv_slider_set_value(slVol, volumePct, LV_ANIM_OFF);
  lv_obj_add_event_cb(slVol, onVolume, LV_EVENT_VALUE_CHANGED, NULL);
  lv_obj_add_event_cb(slVol, onVolume, LV_EVENT_RELEASED, NULL);

  lblNet = lv_label_create(tabSettings);                         // Netzwerkstatus
  lv_label_set_text(lblNet, "Uhrzeit: ...\nWLAN: ...\nMQTT: ...");

  makeButton(tabSettings, LV_SYMBOL_EDIT " Farbe", 200, 40, openColorPanel);   // Oeffnet das Farbfenster
  makeButton(tabSettings, LV_SYMBOL_LIST " Aufgaben verwalten", 200, 40, openManagePanel);   // Loeschen/Verschieben/Hinzufuegen (Standard-Aufgaben-Button entfernt)

  lv_obj_t* rowAnim = makeRow(tabSettings);                      // Feuerwerk oder tanzender Dino bei erledigten Aufgaben
  lv_obj_t* lAnim = lv_label_create(rowAnim);
  lv_label_set_text(lAnim, "Tanzender Dino");
  lv_obj_t* swAnim = lv_switch_create(rowAnim);
  if (dinoMode) lv_obj_add_state(swAnim, LV_STATE_CHECKED);
  lv_obj_add_event_cb(swAnim, onAnimModeSwitch, LV_EVENT_VALUE_CHANGED, NULL);

  // ---------- Ruhebildschirm (liegt auf der obersten Ebene, anfangs versteckt) ----------
  idleScr = lv_obj_create(lv_layer_top());
  lv_obj_set_size(idleScr, 240, 320);
  lv_obj_set_pos(idleScr, 0, 0);
  lv_obj_set_style_bg_color(idleScr, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(idleScr, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(idleScr, 0, 0);
  lv_obj_set_style_border_width(idleScr, 0, 0);
  lv_obj_set_style_pad_all(idleScr, 0, 0);
  lv_obj_remove_flag(idleScr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(idleScr, LV_OBJ_FLAG_CLICKABLE);               // Faengt den Tipp ab, damit nichts darunter ausgeloest wird
  lv_obj_add_flag(idleScr, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(idleScr, onIdleTap, LV_EVENT_CLICKED, NULL);

  idleTime = lv_label_create(idleScr);
  lv_obj_set_style_text_font(idleTime, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(idleTime, lv_color_white(), 0);
  lv_label_set_text(idleTime, "--:--");
  lv_obj_align(idleTime, LV_ALIGN_CENTER, 0, -30);

  idleDate = lv_label_create(idleScr);
  lv_obj_set_style_text_font(idleDate, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(idleDate, lv_palette_main(LV_PALETTE_GREY), 0);
  lv_obj_set_style_text_align(idleDate, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(idleDate, "");
  lv_obj_align(idleDate, LV_ALIGN_CENTER, 0, 35);

  // ---------- Klingel-Bildschirm (liegt noch ueber dem Ruhebildschirm, anfangs versteckt) ----------
  ringOverlay = lv_obj_create(lv_layer_top());
  lv_obj_set_size(ringOverlay, 240, 320);
  lv_obj_set_pos(ringOverlay, 0, 0);
  lv_obj_set_style_bg_color(ringOverlay, lv_palette_main(LV_PALETTE_RED), 0);
  lv_obj_set_style_bg_opa(ringOverlay, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(ringOverlay, 0, 0);
  lv_obj_set_style_border_width(ringOverlay, 0, 0);
  lv_obj_remove_flag(ringOverlay, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(ringOverlay, LV_OBJ_FLAG_CLICKABLE);           // Faengt Beruehrungen ab, ausser dem Button unten
  lv_obj_add_flag(ringOverlay, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t* rl = lv_label_create(ringOverlay);
  lv_label_set_text(rl, LV_SYMBOL_BELL "\nWecker");
  lv_obj_set_style_text_font(rl, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(rl, lv_color_white(), 0);
  lv_obj_set_style_text_align(rl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(rl, LV_ALIGN_CENTER, 0, -50);

  lv_obj_t* offBtn = lv_button_create(ringOverlay);              // Grosser Button zum Stoppen
  lv_obj_set_size(offBtn, 200, 70);
  lv_obj_align(offBtn, LV_ALIGN_BOTTOM_MID, 0, -24);
  lv_obj_set_style_bg_color(offBtn, lv_color_white(), 0);
  lv_obj_t* offLbl = lv_label_create(offBtn);
  lv_label_set_text(offLbl, "Wecker aus");
  lv_obj_set_style_text_color(offLbl, lv_palette_main(LV_PALETTE_RED), 0);
  lv_obj_set_style_text_font(offLbl, &lv_font_montserrat_20, 0);
  lv_obj_center(offLbl);
  lv_obj_add_event_cb(offBtn, onAlarmOffBtn, LV_EVENT_CLICKED, NULL);
}

// ====================================================================
//  12) START UND HAUPTSCHLEIFE
// ====================================================================
void setup() {
  Serial.begin(115200);
  tft.init();                                   // Display starten
  tft.setRotation(2);                           // 180 Grad gedreht (USB unten)

  prefs.begin("pomo", false);                   // Speicherbereich oeffnen
  durationMin = prefs.getInt("min", 45);        // Gespeicherte Dauer (Standard 45)
  brightness = prefs.getInt("bri", 200);        // Gespeicherte Helligkeit
  alarmHour = prefs.getInt("ah", 6);            // Gespeicherte Weckzeit (Standard 06:00)
  alarmMin = prefs.getInt("am", 0);
  alarmOn = prefs.getBool("aon", false);        // Wecker ist nach dem ersten Start aus
  alarmDays = prefs.getUChar("ad", 0x1F);       // Standard: Montag bis Freitag
  accentRgb = prefs.getUInt("acc", 0x2196F3);   // Gespeicherte Akzentfarbe (Standard: Blau)
  volumePct = prefs.getInt("vol", 60);          // Gespeicherte Lautstaerke
  dinoMode = prefs.getBool("dino", false);      // Gespeicherte Animations-Auswahl (Standard: Feuerwerk)
  tft.setBrightness(brightness);
  loadTasks();                                  // Aufgaben laden
  remainingMs = (uint32_t)durationMin * 60000UL;
  randomSeed(micros());                         // Zufallszahlen initialisieren

  // ---------- Lautsprecher: Audio-Chip und I2S starten (wie im erfolgreichen Tontest) ----------
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);          // I2C-Bus, geteilt mit dem Touchscreen
  audioPins.addI2C(PinFunction::CODEC, PIN_I2C_SCL, PIN_I2C_SDA);
  audioPins.addI2S(PinFunction::CODEC, PIN_I2S_MCLK, PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, -1);
  audioPins.addPin(PinFunction::PA, PIN_SPEAKER_PA, PinLogic::Output);
  CodecConfig audioCfg;
  audioCfg.i2s.rate = RATE_16K;
  audioCfg.i2s.bits = BIT_LENGTH_16BITS;
  audioCfg.output_device = DAC_OUTPUT_ALL;
  bool audioOk = audioBoard.begin(audioCfg);
  Serial.println(audioOk ? "Audio-Chip: Initialisierung OK" : "Audio-Chip: Initialisierung FEHLGESCHLAGEN");
  audioBoard.setPAPower(true);
  audioBoard.setMute(false);
  audioBoard.setVolume(volumePct);
  pinMode(PIN_SPEAKER_PA, OUTPUT);               // Verstaerker-Pin sicherheitshalber zusaetzlich direkt setzen
  digitalWrite(PIN_SPEAKER_PA, LOW);             // LOW = an (siehe Tontest)
  i2sOut.setPins(PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, -1, PIN_I2S_MCLK);
  i2sOut.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);

  lv_init();                                    // LVGL starten
  lv_tick_set_cb(tickCb);                       // Uhr fuer LVGL
  lv_display_t* disp = lv_display_create(240, 320);   // Display bei LVGL anmelden
  lv_display_set_flush_cb(disp, flushCb);
  lv_display_set_buffers(disp, drawBuf, NULL, sizeof(drawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);

  lv_indev_t* indev = lv_indev_create();        // Touch bei LVGL anmelden
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touchCb);

  gDisp = disp;                                 // Display merken (fuer die Farbwahl)
  applyTheme();                                 // Dunkles Design mit der gespeicherten Akzentfarbe

  buildUi();                                    // Oberflaeche erstellen
  showTime();
  lv_timer_create(tickCountdown, 200, NULL);    // Countdown alle 200 ms aktualisieren
  lv_timer_create(tickNet, 1000, NULL);         // Netzwerkstatus jede Sekunde aktualisieren

  pubQueue = xQueueCreate(10, sizeof(MqttMsg)); // Warteschlange fuer MQTT-Nachrichten
  xTaskCreatePinnedToCore(netTask, "net", 8192, NULL, 1, NULL, 0);   // Netzwerk-Task auf Kern 0
}

void loop() {
  lv_timer_handler();                           // LVGL arbeiten lassen (Touch, Zeichnen, Timer)
  fillAudioBuffer();                            // Ton weiterspielen (Klick, Bum, Wecker-Klingeln), falls einer laeuft
  if (remoteStartPending) {                     // "1" von aussen (z.B. Loxone) auf MQTT_TOPIC_START empfangen
    remoteStartPending = false;
    if (state == IDLE) {
      wakeFromIdle();                           // Falls der Ruhebildschirm aktiv war
      lv_tabview_set_active(tabs, 0, LV_ANIM_OFF);
      endTimeMs = millis() + remainingMs;
      state = RUNNING;
      updateStartButton();
    }
  }
  if (alarmPending) {                           // Countdown abgelaufen: Bildschirm 3x blinken
    alarmPending = false;
    for (int i = 0; i < 3; i++) {
      tft.setBrightness(0);   pauseWithSound(200);   // pauseWithSound statt delay: der Weckton laeuft dabei weiter, ohne zu stocken
      tft.setBrightness(brightness);   pauseWithSound(200);
    }
  }
  if (finalePending) {                          // Letzte Aufgabe erledigt: grosses Finale, danach alles zuruecksetzen
    finalePending = false;
    fireworksPending = false;
    playCelebration(true);                      // Feuerwerk oder tanzender Dino, je nach Einstellung
    resetAll();                                 // Countdown stoppen, Zeit und Haken zuruecksetzen
  }
  if (fireworksPending) {                       // Aufgabe erledigt: Feuerwerk/Dino zeigen
    fireworksPending = false;
    playCelebration(false);
  }
  if (mqttTaskResetPending && (int32_t)(millis() - mqttTaskResetAt) >= 0) {   // 500ms nach der "1": wieder auf "0" zuruecksetzen
    mqttTaskResetPending = false;
    sendMqtt(MQTT_TOPIC, "0");
  }
  if (mqttFailedResetPending && (int32_t)(millis() - mqttFailedResetAt) >= 0) {   // dasselbe fuer MQTT_TOPIC_FAILED
    mqttFailedResetPending = false;
    sendMqtt(MQTT_TOPIC_FAILED, "0");
  }
  delay(5);
}
