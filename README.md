# BeeScale
Bienenwaage mit ESP32, HX711, DS18B20, BME280 und BH1750.
Die Daten gehen an InfluxDB und BeeLogger.

## Einrichtung
1. `secrets.example.h` in `secrets.h` umbenennen
2. Eigene Zugangsdaten eintragen
3. Sketch mit der Arduino IDE auf den ESP32 laden

## Web-Aufrufe

Der ESP32 hat einen kleinen Webserver (Port 80). Er ist im selben Netzwerk erreichbar unter `http://beescale1.local/` oder über die IP-Adresse, die beim Start im seriellen Monitor erscheint.

| Aufruf | Inhalt | Antwort (Beispiel) |
|---|---|---|
| `/` | Grafische Anzeige von Außentemperatur und Luftfeuchtigkeit | HTML-Seite |
| `/tempOutside` | Außentemperatur in °C | `TEMP:21.35` |
| `/humOutside` | Luftfeuchtigkeit außen in % | `HUMI:58` |
| `/pressure` | Luftdruck in hPa | `PRES:968` |
| `/brightness` | Helligkeit in Lux | `LUX :12450` |

Jeder andere Pfad liefert den Fehler 404.

### Hinweise

- Bei jedem Aufruf wird der jeweilige Sensor neu ausgelesen.
- Fehlt der BME280, bleibt der Wert leer (z. B. `TEMP:`). Bei einem Fehler des Helligkeitssensors erscheint `LUX :-1`.
- Gewicht und Innentemperatur sind nicht über den Webserver abrufbar, sondern nur über InfluxDB und BeeLogger.
- Die grafische Anzeige lädt eine Bibliothek aus dem Internet (jsDelivr). Das Gerät, mit dem man die Seite öffnet, braucht daher Internetzugang.
- Die Aufrufe sind nicht passwortgeschützt. Der Webserver sollte deshalb nicht per Portweiterleitung ins Internet freigegeben werden.
