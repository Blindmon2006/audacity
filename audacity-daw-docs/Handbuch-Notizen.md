# Audacity-DAW: Notizen für das Benutzerhandbuch

Diese Datei sammelt alles, was Audacity-DAW gegenüber Audacity 3.7.9 neu
macht oder anders macht, mit den Hinweisen und Einschränkungen, die im
Handbuch erklärt werden müssen. Sie wird mit jeder Testfassung ergänzt.
Stand: Testfassung 030.

Grundsätzlich gilt: Alle neuen Befehle haben kein festes Tastenkürzel.
Kürzel vergibt man selbst unter Bearbeiten > Einstellungen > Tastatur.

---

## 1. Audio-Modus und Musik-Modus

- Zwei Arbeitsweisen: **Audio-Modus** (Audiobearbeitung, wie Audacity) und
  **Musik-Modus** (Musikproduktion, Arbeiten in Takten und Schlägen).
- Umschalten mit **F6** (Ansicht > Musik-Modus). Das Mehrfachwerkzeug hat
  dafür sein bisheriges Kürzel F6 abgegeben.
- Im Musik-Modus steht „ - Music Mode“ im Fenstertitel, Zeitanzeigen und
  Lineal zeigen Takte und Schläge.
- Der Modus wird mit dem Projekt gespeichert. Neue Projekte beginnen im
  Audio-Modus.
- Nur im Musik-Modus: Tempoerkennung beim Import, Angleichen ans
  Projekttempo, Clip-Korrekturen. Im Audio-Modus sagen diese Befehle, dass
  sie nur im Musik-Modus gehen.

## 2. Bereich „Taktart“ (Strg+F6 bis dorthin)

- Enthält Tempo, Taktart sowie:
  - Kontrollkästchen „Tempo beim Import erkennen“
  - Kontrollkästchen „Spuren ans Projekttempo angleichen“
  - Auswahl „Raster“: Viertel (Voreinstellung), Achtel, Sechzehntel
- Alle Elemente sind immer erreichbar (auch während der Wiedergabe und im
  Audio-Modus), damit Tab und Screenreader sie immer finden.
  - Im Audio-Modus: Meldung, dass es nur im Musik-Modus geht; das Kästchen
    springt zurück.
  - Während der Wiedergabe: Die Wiedergabe wird erst gestoppt, dann wird
    geändert. Das gilt auch für das Tempofeld (eine Tempoänderung streckt
    alle Clips).
- Kontrollkästchen lassen sich mit Leertaste und Eingabetaste umschalten.

## 3. Tempoerkennung beim Import (nur Musik-Modus)

- In den Einstellungen unter Import/Export („Musik-Importe“), mit dem
  Hinweis, dass es nur im Musik-Modus gilt; zusätzlich im Taktart-Bereich
  umschaltbar. Im Musik-Modus ab Werk eingeschaltet.
- Nach dem Import kommt bei Material mit klarem Schlag die Frage, ob das
  Projekttempo auf das erkannte Tempo gesetzt werden soll (mit Angabe des
  Bereichs, z. B. „etwa 130 BPM, zwischen 128 und 132“).
  - Ja: Das Projekttempo wird gesetzt, das importierte Audio behält seine
    Geschwindigkeit, und seine erste Eins wird auf einen Taktanfang gelegt.
    Die übrigen Clips im Projekt folgen dem neuen Tempo (wie bei jeder
    Tempoänderung).
  - Bei Sprache oder Material ohne klaren Schlag kommt keine Frage.
- Unterschied zu Audacity: Dessen eingebaute Erkennung fand nur Loops oder
  eine BPM-Zahl im Dateinamen; Audacity-DAW erkennt auch ganze Songs.

## 4. Analysieren > „Schläge und Takte erkennen“

- Erzeugt eine Textspur mit Marken „Takt.Schlag (BPM)“.

## 5. Spuren ans Projekttempo angleichen (wie „Warp“ in Ableton)

- Hält Audio konstant im Projekttempo und quantisiert es, auch wenn das
  Material selbst im Tempo schwankt.
- Arbeitsweise: Auf jeden erkannten Schlag (beim Raster Achtel/Sechzehntel
  auch auf Anschläge dazwischen) kommt ein Marker; jedes Stück zwischen zwei
  Markern wird so gedehnt, dass beide auf dem Raster liegen. Die Stücke
  werden beim Abspielen nahtlos mit Prisma zusammengefügt.
- Nach dem Einschalten kommt ein Bericht je Clip: Tempo vorher (mit
  Bereich), jetzt konstant, Raster, Zahl der Abschnitte. Oder der Grund,
  warum nichts geändert wurde:
  - „kürzer als drei Sekunden“
  - „kein gleichmäßiger Schlag gefunden“ mit gemessener Sicherheit der
    Erkennung und Mindestwert (0,12)
- Ausschalten stellt das ursprüngliche Timing exakt wieder her.
- Neues Audio wird beim Import gleich angeglichen, wenn eingeschaltet.
- Eine spätere Änderung des Projekttempos: angeglichene Clips folgen.

## 6. Clip-Korrekturen (Ansicht > Clip-Korrekturen und Kontextmenü des Clips)

Wirken auf den Clip am Cursor in jeder ausgewählten Spur (ohne Auswahl: die
Spur mit dem Fokus). Nur im Musik-Modus. Jeweils Bericht und ein
Rückgängig-Schritt.

- **Tempo des Clips halbieren / verdoppeln:** wenn die Erkennung das halbe
  oder doppelte Tempo gefunden hat. Angeglichene Clips werden neu
  angeglichen; sonst wird die Korrektur fürs spätere Angleichen gemerkt.
- **„Eins“ hier setzen:** Cursor auf eine echte Eins stellen. Der nächste
  Schlag wird zum Taktanfang. Mit Angleichen: neu angeglichen. Ohne: der
  Clip wird so verschoben, dass dieser Schlag auf dem nächsten Taktanfang
  liegt (mit Angabe der Verschiebung und des Takts); geht nicht, wenn ein
  anderer Clip im Weg ist.
- **Clip vom Angleichen ausnehmen** (Schalter, im Menü als „aktiviert“
  angesagt): Der Clip behält sein eigenes Timing, z. B. für Sprache,
  Geräusche, Atmo. Wird mit dem Projekt gespeichert.
- Die Korrekturen bleiben beim Clip gespeichert (auch beim Aus- und
  Einschalten des Angleichens oder Wechsel des Rasters).
- **Einschränkung:** Ein angeglichener Clip, der danach zerschnitten oder
  in Teilen verschoben wurde, lässt sich nicht mehr korrigieren; seine
  Abschnitte bekommen dann wieder ihr eigenes Timing (Hinweis im Bericht).

## 7. Effekte ohne Wartezeit

Grundsatz: Effekte werden sofort angewendet; gerechnet wird beim Abspielen,
Rendern oder Exportieren. Ausnahmen sind Effekte, die das ganze Audio
kennen müssen (z. B. Normalisieren, Rauschverminderung) – diese werden
einzeln besprochen.

### 7.1 Clip-Effekte

- Effekte aus dem Effekt-Menü, die live laufen können (z. B. Verstärken,
  Hall, Echo, Kompressor, die meisten VST-Plugins), werden als Clip-Effekt
  eingetragen (nicht destruktiv).
- Ausklänge (Hall, Echo) laufen über einen eigenen Kanal weiter, auch nach
  dem Stoppen; man kann währenddessen weiterarbeiten. **Escape** stoppt die
  Ausklänge sofort.
- Die Wiedergabe startet ohne Verzögerung genau beim Tastendruck.

### 7.2 Verfahren für Tempo und Tonhöhe

- **Prisma**: das eigene Verfahren von Audacity-DAW (Voreinstellung).
- Rubber Band R3, Rubber Band R2 (schneller), Signalsmith Stretch, SBSMS
  (bisheriges Verfahren von Audacity).
- Ohne „Dehnung mit hochwertiger Qualität verwenden“: das einfache
  Verfahren von Audacity (SoundTouch). Es schwankt von Natur aus im Timing
  um etwa 10 bis 20 ms.
- Jeder Clip merkt sich, mit welchem Verfahren er gedehnt bzw. in der
  Tonhöhe verschoben ist; Abspielen, Rendern und Export nehmen genau dieses.
- Hinweis zur Rechenlast: Rubber Band R3 braucht live viel Rechenleistung.

### 7.3 Tempo ändern

- Sofort angewendet als Dehnung der Clips (alle Verfahren außer SBSMS).
- Liegt die Auswahl mitten in einem Clip, wird er an den Auswahlgrenzen
  geteilt (aus einem Clip werden bis zu drei). Nachfolgende Clips rücken
  nach; Marken, MIDI-Spuren und synchron gesperrte Spuren folgen.
- Ans Projekttempo angeglichene Clips werden nicht noch einmal gedehnt
  (Meldung).

### 7.4 Tonhöhe ändern

- Sofort angewendet als Tonhöhenverschiebung der Clips, mit allen
  Verfahren und Formant-Einstellungen:
  - Formantkorrektur: Aus, Sprechstimme (PSOLA), Sprechstimme (spektral),
    Professionell (Musik und Gesang; nur mit hochwertiger Dehnung).
  - Das Feld „Formantverschiebung“ erscheint nur, wenn eine
    Formantkorrektur gewählt ist; damit lassen sich auch nur die Formanten
    verschieben.
  - Rubber Band R2 kann Formanten nicht getrennt verschieben; bei einer
    Formantverschiebung wird automatisch R3 verwendet.
- Clips, die per „Geschwindigkeit ändern“ live umgerechnet werden, behalten
  ihre Tonhöhe als Tonhöhenverschiebung; danach gilt das gewählte Verfahren.
- Noch mit Wartezeit: SBSMS; Tonhöhenänderungen über eine Oktave in Summe
  (Grenze für Clips); umgerechnete Clips, die zusätzlich eine
  Schallplatten-Gleitdehnung haben.

### 7.5 Geschwindigkeit ändern

- Sofort angewendet; der Clip wird live umgerechnet (wie ein schneller oder
  langsamer laufendes Band, Tonhöhe folgt der Geschwindigkeit).
- Hat ein Clip schon eine Dehnung oder Tonhöhe, wird die Geschwindigkeit
  als Dehnung plus passende Tonhöhenänderung eingetragen.

### 7.6 Begriffe bei der Wartezeit

- **„Vorverarbeitung“**: Audacity rendert Clips mit Tempo-/Tonhöhen-
  eigenschaften, bevor ein Effekt angewendet wird, der damit nicht umgehen
  kann (bei Audacity-Effekten wie Normalisieren ganz allgemein; bei den
  Tempo- und Tonhöhen-Effekten nur noch in den genannten Sonderfällen).
- **„Clips mit mehr als zehnfacher Geschwindigkeit werden berechnet“**: der
  Schutz vor zu schnellen Clips (siehe unten).

### 7.7 Schutz vor zu schnellen Clips

- Würde ein Clip durch „Tempo ändern“, „Geschwindigkeit ändern“ oder die
  Gleitdehnung mehr als zehnmal so schnell, wird er gleich beim Anwenden
  berechnet (Fortschrittsanzeige, abbrechbar). Grund: So viel Audio lässt
  sich nicht in Echtzeit lesen und berechnen.

### 7.8 Gleitdehnung

- Auswahl „Art“:
  - **Tempo und Tonhöhe getrennt:** Tempo am Anfang/Ende (%), Tonhöhe am
    Anfang/Ende (Halbtöne oder %), „Dehnung mit hochwertiger Qualität“,
    Verfahren, Formantkorrektur und – wenn gewählt – Formantverschiebung am
    Anfang und am Ende (auch allein, ohne Tonhöhenänderung).
  - **Schallplatte (Tempo und Tonhöhe gemeinsam):** nur Start- und
    Endgeschwindigkeit in Prozent der Originalgeschwindigkeit (0 bis 400 %;
    100 % = normal, 50 % = halb so schnell und eine Oktave tiefer, 0 % =
    Stillstand, z. B. zum Abbremsen wie bei einer Platte). Plattenumdrehungen
    als Beispiel: von 45 auf 33⅓ U/min sind etwa 74 %.
- Der Verlauf ändert sich gleichmäßig über die Zeit des Ergebnisses.
- Sofort angewendet; geht auch über mehrere Clips und Lücken hinweg.
- Clips, die schon eine Dehnung, Tonhöhe oder Gleitdehnung haben, bekommen
  die neue Gleitdehnung obendrauf (mehrere Gleitdehnungen nacheinander sind
  möglich), ohne vorher berechnet zu werden.
- „Vorverarbeitung“ (Berechnung vorher) gibt es nur noch:
  - bei SBSMS,
  - bei getrennter Gleitdehnung auf Clips, die per Geschwindigkeit bzw.
    Schallplatte live umgerechnet werden und deren Tonhöhe sich nicht als
    Tonhöhenverschiebung ausdrücken lässt (über eine Oktave, oder mit
    Schallplatten-Gleitdehnung),
  - bei Schallplatten-Gleitdehnung auf umgerechneten Clips, die zusätzlich
    eine Tonhöhen- oder Formantverschiebung haben.
- Bei Schallplatten-Art auf einem Clip mit tonhöhenerhaltender Dehnung folgt
  die Tonhöhe der neuen Gleitdehnung, die übrige Dehnung bleibt tonhöhen-
  erhaltend.
- Genauigkeit: Prisma, Signalsmith, Sprechstimme und Schallplatte bleiben im
  Timing genau; Rubber Band R3 verrutscht bei gleitender Tonhöhe um bis zu
  etwa 15 ms über mehrere Sekunden.
- **Einschränkung:** Wird ein Clip mit Gleitdehnung nachträglich
  zerschnitten, bleibt der Verlauf beim Audio, aber die Teile können
  zeitlich leicht verrutschen. Vor dem Schneiden „Tonhöhe und
  Geschwindigkeit rendern“.

## 8. MIDI

- MIDI-Aufnahme und Metronom (Details im Handbuch noch ausführen).

## 9. Noch offen / für das Handbuch später ergänzen

- Hintergrund-Rechner für Effekte, die nicht live laufen können (SBSMS,
  Nyquist, ...), sobald gebaut.
- Nyquist-Effekte werden nach und nach als eingebaute Effekte (in Rust)
  neu geschrieben; dann jeweils hier beschreiben.
- 3D-Audio-Effekt (Rust), MIDI-Thru, VSTi, DJ-Modus, ASIO.
