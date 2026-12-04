# Govee H70D1 – ESPHome

ESPHome-Komponente für die Govee H70D1 mit WLAN-Modul PKM8720CM (Realtek RTL8720CM).

![Closeup](https://github.com/DarthDestroyer/govee-h70d1-2-esphome/blob/main/images/1.jpg)
![Closeup](https://github.com/DarthDestroyer/govee-h70d1-2-esphome/blob/main/images/2.jpg)
![Closeup](https://github.com/DarthDestroyer/govee-h70d1-2-esphome/blob/main/images/3.jpg)

## Funktionsweise

Das WLAN-Modul steuert die LEDs nicht selbst. DATA1 wird vom LED-/BLE-Controller
auf der Hauptplatine erzeugt. Das WLAN-Modul schickt ihm nur Befehle über einen
internen UART. Diese Komponente ersetzt dabei die Govee-Firmware auf dem WLAN-Modul.
Der LED-Controller behält seine Original-Firmware, und die Steuerung per Bluetooth
über die Govee-App funktioniert weiterhin.

Das Protokoll wurde aus der Original-Firmware 1.03.08 rekonstruiert:

| | |
|---|---|
| Leitung | UART0, TX = PA14 (Pad „BT_TX“), RX = PA13, 2 000 000 Baud, 8N1 |
| Frame | `55 01 LL LL LL LL TT <Nutzdaten> CS` – LL = Länge (LE32), CS = Summe aller Bytes mod 256 |
| `0x86` | An/Aus, 1 Byte |
| `0x87` | Helligkeit, 1 Byte, **1–100** (Matter rechnet `level·100/254`) |
| `0x88` | Farbe: R G B Kelvin (16 Bit BE); Kelvin = 0 → RGB |
| `0x82` | Statusabfrage, Antwort `0xC1` |
| `0xC1/C2/C3` | Meldungen des Controllers: Gesamtstatus / Helligkeit / Farbe |

Farbtemperatur 2000–9000 K: Wie im Original werden RGB-Werte aus der Govee-Tabelle
und zusätzlich der Kelvin-Wert gesendet.

## Installation

```
esphome/
├── govee-h70d1-1.yaml                 (Haupt-YAML Template)
└── components/
    ├── templates/govee_H70D1.yaml
    └── govee/
        └── h70d1/
            ├── __init__.py
            ├── light.py
            ├── govee_h70d1.h
            └── govee_h70d1.cpp
```

## Gerät öffnen

Der Kasten mit dem Button ist von der Rückseite an den äußeren Ecken und mittig auf der langen Seite geklipst.
Ich konnte es vorsichtig mit einem Messer entlangfahren und aushebeln.
**Seid vorsichtig, das Ding ist komplett voll mit Kleber / Dichtmittel**
Seid auch ebenso vorsichtig, bei der Entfernung der Dichtmasse. Ich habe hier ein Kunststoff-Plektrum verwendet um die Komponenten nicht zu beschädigen.
Auf den Fotos könnt ihr sehen, welchen Bereich ihr freimachen müsst (Bei der Suche nach dem Controller, hatte ich eine Diode abgerissen (hat sich aber wieder anlöten lassen))

Da das Teil bei mir, nicht außen sein wird, war mir die Abdichtung egal - Ihr könntet das Gerät aber nachher ebenso mit Dichtmittel fluten wie Govee es getan hat!

## Verbindung herstellen
| Govee | Serieller Adapter |
|---|---|
| GND | GND |
| RXD | TX |
| TXD | RX |
| 3V3 WIFI | 3V3 |
| UPDATE | 3V3 ( Download-Modus )|
| BT_TX | 3V3 ( Download-Modus ) |

## Erstes Flashen (seriell)

### BACKUP !!! `ltchiptool flash read rtl8720c govee_h70d1_backup.bin -d COM4`

1. ESPHome → Gerät → *Install* → *Manual download* → **UF2 package**
2. Download-Modus: **UPDATE** und **BT_TX** beim Einschalten auf 3,3 V legen.
   Das ROM meldet dann `Download Image over UART2`.
3. Flashen:
   ```
   ltchiptool flash write govee-h70d1.uf2 -d COM4
   ```
4. **Die Brücke an UPDATE und BT_TX entfernen**, sonst startet das Modul wieder im Download-Modus.
5. Gerät über 24 V betreiben. Alle weiteren Updates laufen per OTA.

Zurück zur Original-Firmware:
```
ltchiptool flash write govee_h70d1_backup.bin -d COM4
```

## Erste Inbetriebnahme – was im Log stehen sollte

```
[govee_h70d1] Frage Startstatus ab (0x82)
[govee_h70d1] TX (8): 55 01 00 00 00 00 82 D8
[govee_h70d1] RX (..): 55 01 .. C1 ...
[govee_h70d1] Status: AN, Helligkeit .., RGB ../../.., .... K
[govee_h70d1] Controller bereit
```

* **Kommt kein `RX`:** RX-Weg prüfen (PA13). Die Komponente sendet nach 4 s trotzdem.
* **`Status unplausibel`:** Das Layout von `0xC1` ist nur aus dem Code abgeleitet. Bitte
  die RX-Zeile schicken, dann wird es korrigiert. Zum Abschalten: `sync_state: false`.

## Szenen (Effekte)

Der Controller speichert seinen letzten Modus. Mit `restore_color_on_turn_on: true` (Standard)
schickt die Komponente beim Einschalten Farbe und Helligkeit aus Home Assistant neu.

Die Statusmeldung `0xC1` besteht aus einem 13-Byte-Kopf und Govee-BLE-Statuspaketen
(je 20 Byte). `AA 05 04 lo hi` heißt: Szene mit Code `hi·256+lo` ist aktiv. `AA 05 15` heißt:
Farb-/Segmentmodus. Die Komponente fragt den Status alle 10 s ab (`poll_interval`) und
schreibt bei einer Änderung zum Beispiel `Szene Code 8749 (0x222D)` ins Log.

Szenen werden als Govee-BLE-Pakete über `0x83` gesendet, so wie es die Cloud mit `ptReal` macht.

```yaml
effects:
  - govee_scene:            # nur Code (aus dem Log)
      name: "Eis Glitzer"
      code: 8749
  - govee_scene:            # Code + Daten aus der Govee-Effektbibliothek (govee_scenes.py)
      name: "Wald"
      code: 212
      param: "AyYAAQAK..."
  - govee_scene:            # beliebige BLE-Pakete, 1-19 Byte werden aufgefuellt
      name: "Test"
      packets:
        - "33 05 04 2d 22"
```

Wechselt man die Szene in der Govee-App und ist sie als Effekt angelegt, zeigt Home Assistant
den Effekt an.

Testen ohne Flashen: In der Web-Oberfläche oder in Home Assistant gibt es drei Eingabefelder.

| Feld | Beispiel | Wirkung |
|---|---|---|
| Szene-Code | `8749` | sendet `33 05 04 2D 22` per `0x83` |
| BLE-Pakete (Hex) | `33 05 04 2d 22, 33 05 15 01 ff 00 00` | Pakete mit Komma trennen; Pruefsumme wird ergaenzt |
| UART-Frame (Hex) | `86 01` | erstes Byte = Typ, Rest = Nutzdaten |

## Alle Szenen (govee_scenes)

```yaml
light:
  - platform: h70d1
    govee_scenes:
      sku: H70D1
      # include: [Aurora, 8737]   # nur diese (Name oder Code)
      # exclude: [Party]
      # max_age: 7d               # Cache-Alter
```

Beim Kompilieren lädt die Komponente die Govee-Effektbibliothek (`app2.govee.com`) und legt
jede Szene als `govee_scene`-Effekt an. Die Liste wird unter `.esphome/govee_scenes_H70D1.json`
zwischengespeichert. Ohne Internet nimmt sie den Cache, sonst `scenes_H70D1.json` aus dem
Komponentenordner (89 Szenen, Stand Dezember 2026). Eigene `govee_scene`-Effekte mit gleichem Code
oder Namen haben Vorrang, so bleiben deutsche Namen erhalten. Zur Laufzeit wird nichts aus
dem Internet geladen.

## Szenendaten (BLE-Mitschnitt der App)

Die App spricht per BLE verschlüsselt mit dem Controller (AES-128-ECB + RC4, Sitzungsschlüssel
aus `e7 01`). Entschlüsselt sendet sie für eine Szene:

```
a3 00 01 <Anzahl> [Typ] Daten...   a3 01 ...   a3 ff ...   (je 19 Byte + XOR)
33 05 04 <Code LE>
```

* sceneType 2 (z.B. Aurora): Typ-Byte `02` vor den Daten.
* sceneType 5 (Daten beginnen mit `4A 0A`, 41 Szenen, z.B. Snow flake, Glacier): kein Typ-Byte,
  das erste Datenbyte `4A` wird durch `58` ersetzt.
* Ohne Daten (Rainbow 22, Meteor shower 38, Star 39): nur `33 05 04 <Code>`.

`type: auto` (Standard) erkennt das an den Daten. Für Snow flake, Glacier, Waterfall, Fire und
Aurora stimmen die erzeugten Pakete Byte für Byte mit dem Mitschnitt überein. Der Controller
bestätigt die Daten mit `a3 58 00` bzw. `a3 02 00`.

## Segmente (Sektionen)

Die Lichterkette hat 10 Segmente. Ein Segment färbt man mit dem Govee-BLE-Befehl
`33 05 15 01 R G B 00 00 00 00 00 <Maske lo> <Maske hi>` (Bit 0 = Segment 1).
Der Status meldet die Segmente in `AA A5 01..03`: je Segment Helligkeit, R, G, B.

```yaml
light:
  - platform: h70d1
    type: segments
    h70d1_id: govee_out
    name: "Segmente"
    effects:
      - addressable_rainbow:
```

Das Segmentlicht ist ein adressierbares Licht mit 10 LEDs, und die ESPHome-Effekte
(`addressable_*`) funktionieren damit. Gesendet werden nur geänderte Segmente, Segmente mit
gleicher Farbe in einem gemeinsamen Paket, höchstens alle 200 ms (`min_interval`).
Ausschalten stellt die Farbe des Hauptlichts wieder her.

## Antwort des Controllers auf BLE-Pakete

`0x63` enthält das Echo des Befehls mit Status: `33 01 00` / `33 05 00` = OK,
`33 05 01` = abgelehnt. Eine Szene nur mit dem Code wird abgelehnt, sie braucht ihre Daten (`param`).

## Offene Punkte

* Per Bluetooth gewählte Szenen meldet der Controller nicht über `0x64`, nur über den Status (`0xC1`).
* Musikmodus ist noch nicht umgesetzt.
