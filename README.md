# Morgenroutine – ESP32-S3 Wecker & Aufgaben-Countdown

Ein Wecker/Morgenroutine-Gerät auf Basis eines ESP32-S3 mit Touch-Display:
Weckzeit, ein Countdown mit abhakbarer Aufgabenliste, Feuerwerk- bzw.
Dino-Animation beim Erledigen aller Aufgaben, Ton über den eingebauten
Lautsprecher und eine MQTT-Anbindung für Hausautomation (z. B. Loxone).

Diese Anleitung richtet sich an jemanden, der **noch nie** mit einem ESP32
oder der Arduino-IDE gearbeitet hat.

---

## Inhalt

1. [Benötigte Hardware](#1-benötigte-hardware)
2. [Arduino-IDE installieren](#2-arduino-ide-installieren)
3. [ESP32-Board-Unterstützung installieren](#3-esp32-board-unterstützung-installieren)
4. [Benötigte Bibliotheken installieren](#4-benötigte-bibliotheken-installieren)
5. [Projekt herunterladen](#5-projekt-herunterladen)
6. [secrets.h anlegen (WLAN- und MQTT-Zugangsdaten)](#6-secretsh-anlegen-wlan--und-mqtt-zugangsdaten)
7. [Board in der Arduino-IDE einstellen](#7-board-in-der-arduino-ide-einstellen)
8. [Hochladen (Flashen)](#8-hochladen-flashen)
9. [Spätere Updates übers Netzwerk (OTA)](#9-spätere-updates-übers-netzwerk-ota)
10. [Bedienung](#10-bedienung)
11. [MQTT-Topics](#11-mqtt-topics)
12. [Fehlerbehebung](#12-fehlerbehebung)

---

## 1) Benötigte Hardware

- **Board:** ESP32-S3 2.8" Touch-Display-Board (baugleich/Klon der Serie
  „ES3C28P" / „ES3N28P", z. B. von diymore oder LCDWIKI)
  - Display: 2,8", 240×320 Pixel, Treiber-Chip ILI9341
  - Touchscreen: kapazitiv, Treiber-Chip FT6336G (kompatibel zur
    FT5x06-Familie)
  - Eingebauter Audio-Chip ES8311 mit Verstärker und Lautsprecher
    (kein externer Lautsprecher nötig)
  - 16 MB Flash-Speicher, 8 MB PSRAM
- **USB-C-Kabel** (Daten, kein reines Ladekabel) zum Anschluss an den PC
- Kein zusätzliches Bauteil/Verkabelung nötig – alles ist auf dem Board
  bereits verdrahtet.

> Das Board kommuniziert intern über folgende Pins (nur zur Info, nichts
> muss verkabelt werden): Display per SPI (Pins 10–13, 46), Touch und
> Audio-Codec teilen sich einen I2C-Bus (Pins 15/16), Ton läuft über I2S
> (Pins 1, 4, 5, 7, 8).

---

## 2) Arduino-IDE installieren

1. [https://www.arduino.cc/en/software](https://www.arduino.cc/en/software)
   öffnen und die aktuelle **Arduino IDE 2.x** für dein Betriebssystem
   herunterladen und installieren.

---

## 3) ESP32-Board-Unterstützung installieren

1. Arduino-IDE öffnen.
2. Menü **Datei → Einstellungen** (bzw. **File → Preferences**).
3. Bei **„Zusätzliche Boardverwalter-URLs"** folgende Adresse eintragen:
   ```
   https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
   ```
4. Mit OK bestätigen.
5. Im linken Seitenmenü auf das **Board-Symbol** (Boardverwalter) klicken.
6. „esp32" (von **Espressif Systems**) suchen und installieren
   (verwendete Version in diesem Projekt: **4.0.0**). Das dauert ein paar
   Minuten.

---

## 4) Benötigte Bibliotheken installieren

Im linken Seitenmenü auf das **Bibliotheks-Symbol** (Bibliotheksverwalter)
klicken, jeweils den Namen eingeben, installieren:

| Bibliothek | Zweck |
|---|---|
| **LovyanGFX** | Treiber für Display und Touchscreen |
| **lvgl** (Version 9.x) | Grafische Oberfläche (Buttons, Listen, Tastatur, …) |
| **PubSubClient** | MQTT-Verbindung |
| **arduino-audio-driver** (von pschatzmann) | Initialisiert den Audio-Chip ES8311 |

> `WiFi.h`, `Preferences.h`, `Wire.h` und `ESP_I2S.h` sind fest im
> ESP32-Boardpaket enthalten und müssen **nicht** zusätzlich installiert
> werden.

### lvgl konfigurieren (einmalig nötig)

LVGL braucht eine Konfigurationsdatei `lv_conf.h`. Nach der ersten
Installation der Bibliothek:

1. Im Bibliotheksordner (meist `Dokumente/Arduino/libraries/lvgl/`) liegt
   eine Datei `lv_conf_template.h`.
2. Diese Datei eine Ebene höher kopieren und in `lv_conf.h` umbenennen
   (also `Dokumente/Arduino/libraries/lv_conf.h`).
3. Darin ganz am Anfang `#if 0` auf `#if 1` ändern, damit die Datei aktiv
   ist.

*(Falls das Projekt schon einmal erfolgreich kompiliert hat, ist dieser
Schritt vermutlich schon erledigt.)*

---

## 5) Projekt herunterladen

1. Auf dieser GitHub-Seite oben auf **Code → Download ZIP** klicken, oder
   das Repository mit [GitHub Desktop](https://desktop.github.com/) klonen.
2. ZIP an einen beliebigen Ort entpacken.

> **Wichtig:** Der Ordner, der die `.ino`-Datei enthält, muss **exakt so
> heißen wie die `.ino`-Datei selbst** (ohne Endung), also z. B.
> `Morgenroutine/Morgenroutine.ino`. Das ist eine Arduino-Vorgabe – sonst
> lässt sich die Datei nicht öffnen bzw. kompilieren.

---

## 6) secrets.h anlegen (WLAN- und MQTT-Zugangsdaten)

Aus Sicherheitsgründen liegen echte Zugangsdaten **nicht** im Repository.
Stattdessen gibt es eine Vorlage `secrets.h.example`.

1. Im Projektordner die Datei `secrets.h.example` kopieren und die Kopie
   in `secrets.h` umbenennen (gleicher Ordner wie die `.ino`-Datei).
2. `secrets.h` mit einem Texteditor öffnen und die eigenen Werte eintragen:

```cpp
const char* WLAN_SSID      = "DeinWLANName";
const char* WLAN_PASSWORT  = "DeinWLANPasswort";

const char* MQTT_HOST      = "192.168.x.x";   // IP deines MQTT-Brokers
const int   MQTT_PORT      = 1883;
const char* MQTT_USER      = "mqttBenutzer";
const char* MQTT_PASS      = "mqttPasswort";
const char* MQTT_CLIENT_ID = "ESP32wecker";

const char* MQTT_TOPIC          = "ESP32wecker/aufgabe_erledigt";
const char* MQTT_TOPIC_PROGRESS = "ESP32wecker/fortschritt";
const char* MQTT_TOPIC_START    = "ESP32wecker/gestartet";
const char* MQTT_TOPIC_FAILED   = "ESP32wecker/nicht_geschafft";
const char* MQTT_TOPIC_DONE     = "ESP32wecker/aufgaben_erledigt_anzahl";
const char* MQTT_TOPIC_TOTAL    = "ESP32wecker/aufgaben_gesamt";

const char* OTA_PASSWORT   = "EinSicheresPasswort";   // Schuetzt die Firmware-Updates uebers Netzwerk (siehe Schritt 9)
```

> Falls kein MQTT-Broker verwendet werden soll: Die Werte trotzdem
> irgendwie ausfüllen (z. B. mit einer beliebigen IP) – das Programm
> versucht nur im Hintergrund zu verbinden und funktioniert auch ohne
> erreichbaren Broker, zeigt dann lediglich „getrennt" an.

3. `secrets.h` **niemals committen/pushen** – die Datei steht bereits in
   `.gitignore` und wird von Git automatisch ignoriert.

---

## 7) Board in der Arduino-IDE einstellen

1. Projektordner öffnen: **Datei → Öffnen** → die `.ino`-Datei auswählen.
2. Oben in der Toolbar auf die Boardauswahl klicken → **„Anderes Board
   und Port auswählen…"**.
3. Board suchen und auswählen: **ESP32S3 Dev Module**.
4. Danach im Menü **Werkzeuge (Tools)** folgende Einstellungen prüfen/setzen:

| Einstellung | Wert |
|---|---|
| Board | ESP32S3 Dev Module |
| Flash Size | 16MB |
| PSRAM | OPI PSRAM |
| Partition Scheme | 16M Flash (3MB APP/9.9MB FATFS) (zwei App-Plätze, damit OTA-Updates möglich sind) |
| USB CDC On Boot | Enabled |
| Port | der COM-Port/die serielle Schnittstelle, an der das Board angeschlossen ist (erscheint nach Anstecken des USB-Kabels) |

> **Bekannte Falle:** Die Arduino-IDE 2.x "vergisst" diese Board-Einstellung
> manchmal, wenn man das Projekt aus einem neuen Ordner öffnet (z. B. nach
> einem Download) – erkennbar an einer Fehlermeldung mit
> `FQBN: esp32:esp32:esp32_family`. In dem Fall einfach die obige Tabelle
> einmal neu durchklicken.

---

## 8) Hochladen (Flashen)

1. Board per USB-Kabel an den PC anschließen.
2. Port in **Werkzeuge → Port** auswählen (siehe oben).
3. Auf den **Pfeil-Button** (Hochladen) oben links klicken.
4. Die IDE kompiliert das Programm und überträgt es auf das Board – das
   dauert beim ersten Mal ein bis zwei Minuten. Fortschritt und eventuelle
   Fehlermeldungen erscheinen unten in der schwarzen Ausgabe-Konsole.
5. Nach erfolgreichem Hochladen startet das Gerät automatisch neu und
   zeigt die Oberfläche am Display.

---

## 9) Spätere Updates übers Netzwerk (OTA)

Nach dem allerersten Hochladen per USB-Kabel (Schritt 8) kannst du neue
Versionen des Programms **übers WLAN** aufspielen, ganz ohne Kabel:

1. Gerät einmal normal per USB flashen und starten (verbindet sich dann
   mit deinem WLAN, siehe `secrets.h`).
2. In der Arduino-IDE auf die **Boardauswahl** klicken → **„Anderes Board
   und Port auswählen…"** → im Reiter **„Port"** erscheint nach kurzer
   Zeit ein Eintrag mit dem Namen **„esp32wecker"** (Netzwerk-Port statt
   COM-Port). Diesen auswählen.
3. Ganz normal auf **Hochladen** klicken wie sonst auch. Die IDE fragt
   dabei nach dem **OTA-Passwort** (der Wert von `OTA_PASSWORT` aus
   deiner `secrets.h`).
4. Das Gerät spielt die neue Firmware im Hintergrund auf – das Display
   reagiert währenddessen ein paar Sekunden lang nicht, das ist normal.

> Taucht der Netzwerk-Port nicht auf? Gerät und PC müssen im **gleichen
> WLAN** sein. Ein Neustart des Geräts (Strom kurz trennen) hilft oft,
> falls der Port nicht sofort erscheint.

---

## 10) Bedienung

- **Weckzeit** und **Wochentage** werden in den Einstellungen festgelegt
  und überstehen auch einen Stromausfall (im Flash gespeichert).
- Beim Auslösen des Weckers oder Starten eines Countdowns wird eine
  **Aufgabenliste** angezeigt, die man per Fingertipp abhaken kann.
- Sind **alle Aufgaben** erledigt (oder der Countdown läuft ohne, dass
  alles erledigt wurde), gibt es eine Animation (Feuerwerk oder tanzender
  Dino, umschaltbar in den Einstellungen) inkl. Ton.
- Weitere Einstellmöglichkeiten: Helligkeit, Lautstärke, Akzentfarbe
  (Farbwähler), Aufgabenverwaltung, Animations-Modus.

---

## 11) MQTT-Topics

| Topic (Variable in `secrets.h`) | Inhalt |
|---|---|
| `MQTT_TOPIC` | Pulst für 0,5 s auf `1`, danach wieder `0`, wenn eine Aufgabe abgehakt wird |
| `MQTT_TOPIC_PROGRESS` | Text im Format `erledigt/gesamt`, z. B. `3/5` |
| `MQTT_TOPIC_DONE` | Anzahl erledigter Aufgaben, als Zahl |
| `MQTT_TOPIC_TOTAL` | Gesamtzahl der Aufgaben, als Zahl |
| `MQTT_TOPIC_START` | Wird gesendet, wenn ein Countdown gestartet wird |
| `MQTT_TOPIC_FAILED` | Pulst für 0,5 s auf `1`, wenn die Zeit abläuft, ohne dass alle Aufgaben erledigt wurden |

---

## 12) Fehlerbehebung

**"FQBN: esp32:esp32:esp32_family" beim Kompilieren**
→ Board-Einstellungen sind zurückgesetzt, siehe Tabelle in Schritt 7 neu
durchklicken.

**`ld.exe: cannot find ...\objs.a: No such file or directory` (Linker-Fehler)**
→ Meist kein Code-Problem, sondern der Virenscanner sperrt kurzzeitig
Dateien im Arduino-Zwischenspeicher. Abhilfe: In Windows-Sicherheit →
Viren- & Bedrohungsschutz → Einstellungen verwalten → Ausschlüsse den
Ordner `%LOCALAPPDATA%\arduino` als Ausnahme hinzufügen, IDE neu starten.
Falls das nicht hilft: alle Arduino-IDE-Fenster schließen und nur eines
neu öffnen (gleichzeitige Fenster können sich gegenseitig Dateien im
selben Zwischenspeicher-Ordner wegnehmen).

**Display bleibt schwarz / Touch reagiert nicht**
→ USB-Kabel muss ein Datenkabel sein (nicht nur Ladekabel). Board-
Einstellungen (Schritt 7) prüfen, insbesondere PSRAM auf „OPI PSRAM".

**Kein Ton**
→ Lautstärke in den Einstellungen prüfen. Der Verstärker-Pin (GPIO 1)
muss auf LOW stehen, das passiert automatisch beim Start.

**WLAN/MQTT zeigt dauerhaft „getrennt"**
→ Zugangsdaten in `secrets.h` prüfen. Das Programm versucht automatisch
alle 15 Sekunden erneut zu verbinden, bis es klappt.

---

## Projektstruktur

```
Morgenroutine/
├── Morgenroutine.ino      # Hauptprogramm
├── secrets.h.example      # Vorlage für Zugangsdaten (secrets.h selbst nicht im Repo)
├── .gitignore             # sorgt dafür, dass secrets.h nie mitgenommen wird
└── LICENSE                # MIT-Lizenz
```

---

## Lizenz

Dieses Projekt steht unter der [MIT-Lizenz](LICENSE) – frei nutzbar,
veränderbar und weitergebbar, auch kommerziell, solange der
Lizenz-/Copyright-Hinweis erhalten bleibt.
