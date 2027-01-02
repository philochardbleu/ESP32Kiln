# ESP32Kiln
ESP32Kiln is PID temperature controller, for any task involving high temperatures - like burning ceramic, glass fusing, soft metal melting, burning lost wax casting forms - and probably much more.

> **State of version 2.1**: set up for a single-phase Naber N 50 P kiln (1200°C). Tested in an emulated ESP32 only, not on a real board yet. Do the first tests with the kiln unplugged. What has changed since 2.0 is in [Changelog.txt](Changelog.txt).

## Key features:
- Interface accessible both from LCD screen and WWW Webpage
- Unlimited (limited only by storage) temperature programs number, program file size limited to 10KiB (but this is artificial limit - can be extended)
- Internal ESP SPIFFS storage for programs, data, logs, configuration (perhaps later SD - but I'm not sure yet)
- Local preferences on disk, editable with Web interface
- Online monitoring, program management, editing, graphs and kiln control
- Build in clock synchronised with NTP servers (if Internet connected)
- Safety features build in (temperature run out protection, probe failure, SSR failure, kiln insulation failure). After a fault, nothing heats until the power is cut: see [Faults](#faults-and-interrupted-firings)
- Online firmware upgrade with web interface
- Syslog type, over the network (UDP) logging to remote server
- MQTT reporting with automatic discovery in Home Assistant
- ...simply cool and cheap (comparing to commercially available products) all in one solution

### Sample LCD screens
![LCD screens](Documentation/images/ESP32Kiln_LCD_ST7796S.png)
### Sample Web interface window
![Web interface](Documentation/images/PIDKiln-web-chart.png)

## Required components:
- ESP32-Wrover board (I've used TTGO with MicroSD)
- MAX31856 breakout board (MAX31855 and MAX6675 also work, but only with K-type)
- K, S, R, N, J, E or T-type thermocouple
- DC->AC solid state relay

Kind of optional, but recommended:
- 3.5" 320x480 IPS LCD with ST7796S driver and SPI header (no touch needed)
- Rotary encoder with button

Optional:
- DC/AC secondary relay - like SLA-05VDC-SL-C (240V/30A) mechanical relay
- Additional MAX31855 board with K-type thermocouple for housing temperature measuring
- DS18B20 on the radiator of the SSR, to follow its temperature
- Coil power meter - 30A/1V. This is contact less power meter that generates small current when energy flows inside it's coil. Mine already had burden resistor - so on output it produces -1V to 1V, proportionally it's coil rated for 30A. We just need to measure it to know how much juice flows to the heater.
- Perhaps a kiln :)

## BOM and expenses

Total expenses for this set should be around 30-40$
- ESP32-Wrover board: 11-14$ if exactly like mine, but other ESP32-Wrover you can bought for 6$+
- MAX31856 board (or MAX31855: ~2$)
- LCD 3.5" ST7796S, SPI
- K-type thermocouple: 1$-10$ - depending on max temperature it can withstand
- Encoder: 1$
- SSR: 4$ + 4$ for radiator
- Capacitor between T+ and T-, if the thermocouple board has none: 100nF for MAX31856, 10nF for MAX31855

- Mechanical relay EMR SLA-05VDC-SL-C (Songle): 3$


## Why this configuration?

I've already used "kind of" controller made on Linux server and cron procedures, and it was ok.. for a while. Then I bought cheap Chinese controller PC410, just to find out, it is missing most of required stuff (that original PC410 should have), and I already was accustom to be able to see everything over Internet.
So I've made few attempts with Arduino - it was fine, but since I need remote access - ESP will be much better choice. I've started to work on ESP8266, but being afraid that I will be lacking some GPIOs - I've moved to ESP32. And since price difference is negligible, this is the platform of choice for this project.
It is also beneficial, because it has build in flash memory, that I can use for all required data - without need of connecting additional SD cards. Since I had ESP-Wrover (not ESP32-Wroom), I've also utilised it's PSRAM, but since PIDKiln 1.2 you can also use Wroom module (see Wiki).

MAX31856 is the recommended thermocouple board: it reads seven types of thermocouple, filters the mains frequency and has 3,3V logic. MAX31855 also works up to 1350C with 3,3V logic, but only with type K. MAX6675 stops at 1000C.

The LCD is a 3.5" 320x480 IPS panel with an ST7796S driver, on SPI. It works with 3,3V logic, like the ESP32. Screens are drawn in the PSRAM of the WROVER module, then only what has changed is sent to the LCD.

Relays - Main relay is SSR (Solid State Relay) type. It's because we need to switch it fast and often - SSR can do it, but it will get hot, so make sure you have good radiator. Also if you are going to use cheap Chinese knock offs, make sure it's rated twice the output current of your heater(s).
All relays may fail, and they may fail in closed (conductive) state. Because of it, I've also implemented second stage EMR (Electromechanical Relay) relay in case of SSR failure. It's mechanical, so it won't get hot too much. This will allow to turn off the kiln, in case of SSR failure, with EMR (and other way around too). This additional relay (SLA-05VDC-SL-C) is optional, and off by default in the firmware (see "Relays").

Initially for kiln housing temperature readout I wanted to use thermistors, but since I've already had MAX31855 connected (and it costs 2$), using additional one requires only 1 new GPIO on ESP. Without hassle to provide reference voltage etc. Low temperature thermocouples are also darn cheap.

## GPIO/PINs connection

**LCD**

3.5" ST7796S module, connected to one of three SPI on ESP32 - called VSPI. Pins are listed as on the module, from pin 1.

ESP32	| LCD
--------|---------
GND	| 1 - GND
+3.3V	| 2 - VCC
18	| 3 - SCL
23	| 4 - SDA
4	| 5 - RST
25	| 6 - DC
5	| 7 - CS
+3.3V	| 8 - BL (backlight)
not connected | 9 - SDA-O

The screen is used vertically (320x480). If it is upside down, set `LCD_ROTATION` to 2 in ESP32Kiln.h.

After boot, the screen offers the last started program. Turn to choose another one, press for OK, then press again to start the firing. The start screen lasts 2 seconds: the WiFi connects in the background, and the kiln can be used without it. During the firing, the same press stops it, after a No/Yes confirmation. The triangle on the main screen is the difference with the set temperature: -16 means 16°C too cold. "Étapes du programme" in the menu shows the selected program step by step and can delete it.

The "Paramètres" page of the menu sets the thermocouple, its module, the radiator temperatures that start and stop the fan, and the WiFi network with its password. The network is chosen from a list of those found; a hidden one has to be typed in the web page. Holding the encoder button for 5 seconds opens it from any screen. It is not available while the kiln is running. All other preferences are on the web page.

**Never connect SDA-O to GPIO 19**, although it is the usual VSPI MISO pin: here GPIO 19 drives the SSR.

If the module has IM0/IM1/IM2 jumpers, all three must be on "1" (4-wire SPI). GPIO 16 and 17 can't be used on a WROVER, they are wired to its PSRAM.

If colours look like a photo negative, or red and blue are swapped, or the picture is corrupted (long wires), change `LCD_INVERT`, `LCD_RGB_ORDER` or `LCD_SPI_HZ` in ESP32Kiln.h. `LCD_FRENCH` selects the language of the screens (1 = French, 0 = English).

**Encoder**

ESP32	| Encoder
--------|---------
+3.3V	| 5V/VCC
GND	| GND
32	| Key / SW
34	| S2 / CLK
35	| S1 / DT

If turning right goes left, swap the last two.

**Thermocouple module (MAX31856 recommended)**

Connected to one of three SPI on ESP32 - called HSPI. Power the module from 3,3V only: ESP32 inputs do not tolerate 5V.

ESP32	| MAX31856 | MAX31855 / MAX6675
--------|----------|---------
+3.3V	| VCC/VIN | VCC
GND	| GND | GND
12	| SDO | SO/DO
13	| SDI | not connected
14	| SCK | SCK
27	| CS  | CS

FLT/FAULT and DRDY pins of MAX31856 are not used. Put 100nF between T+ and T- on MAX31856 if your board does not have it (10nF for MAX31855).

Choose the module and the thermocouple type in the web preferences (`Thermocouple_Module`, `Thermocouple_Type`):

Module | Types | Highest program temperature
-------|-------|-----------------
MAX31856 | K, J, N, R, S, T, E | K 1350, J 1180, N 1280, R and S 1745, T 380, E 980
MAX31855 | K | 1350
MAX6675 | K | 1000

These are limits of the electronics, your thermocouple itself may stand less. `MAX_Temperature` (1200°C by default) applies too, and the lower one wins: hotter programs are refused. A firing is aborted when the kiln is 10°C over the highest temperature of its program. Type B is not offered, because MAX31856 can't measure it below 250C. Extension wire and connectors have to be of the same type as the thermocouple.

Optional second module for housing temperature (always type K) shares the same wires, with CS on 15: uncomment `MAXCS2` and set `MAXCS2_MODULE` in ESP32Kiln.h.

**SSR radiator temperature (optional)**

One DS18B20, attached to the radiator of the SSR. Its temperature is shown on the main LCD screen and sent over MQTT (`ssr_temp`) every few seconds. The firmware raises no alarm and never stops a firing because of it, that is left to Home Assistant. It only starts a fan, see below.

ESP32	| DS18B20
--------|---------
+3.3V	| VDD
GND	| GND
22	| DQ (data)

Put a 4,7k resistor between DQ and 3,3V. The sensor needs all three wires (parasite power is not supported) and has to be alone on its pin. Its case is not mains insulation: the radiator must be earthed. GPIO 22 was also the optional second SSR: to use that one, move or comment out `SSR_TEMP_PIN` in ESP32Kiln.h.

**SSR radiator fan (optional)**

GPIO 33 goes HIGH when the radiator is over `SSR_Fan_Temperature` (preferences, 50°C by default, 0 = never), and LOW again at `SSR_Fan_Off_Temperature` (45°C by default). If the DS18B20 does not answer, the fan runs during the whole firing. The state is sent over MQTT (`ssr_fan`), and the temperature turns green on the LCD while the fan runs.

A GPIO can't feed a fan: use a logic level N-MOSFET (or a MOSFET module that accepts 3,3V) between the fan and GND, 10k from gate to GND so the fan stays off while the ESP32 starts, and a flyback diode across the fan. GPIO 33 is also the pin of the optional power meter: to use both, change `SSR_FAN_PIN` in ESP32Kiln.h.

ESP32	| MOSFET
--------|---------
33	| gate / SIG
GND	| source / GND

**Relays**

ESP32	| SSR
--------|-------
GND	| GND
19**    | IN

The control input of the SSR must accept 3,3V: its label has to say 3-32 VDC. With 4-32 VDC, the ESP32 can't switch it reliably.

The pins are not driven while the ESP32 starts and GPIO 19 has no internal pull resistor: put 10k between GPIO 19 and GND, so nothing can turn the SSR on at power up. This is a must if the SSR is driven through a transistor.

Second relay (optional, off by default): without it, the ESP32 can't cut the power if the SSR fails closed. The firmware then only raises the alarm and asks, on the LCD and in Home Assistant, to cut the power at the main switch. After a firing it goes on watching the temperature: 50°C of rise with the heater off is reported as a stuck SSR. The last protection is then the thermostat of the kiln, to be set about 20°C over the highest temperature of each program: it opens the contactor, and this also turns the ESP32 off.

To use the second relay, uncomment `EMR_RELAY_PIN` in ESP32Kiln.h:

ESP32   | EMR (SLA-05VDC-SL-C)
--------|----------------
GND     | GND
21      | IN
5-48V*  | VCC

It is closed only while a program (or PID tuning) is running. It opens at the end, on any abort and when ESP32 restarts. This does not suit a contact placed in the holding circuit of a contactor that powers the ESP32 itself: the power would go off before a firing could start. The program has to be adapted for that.

(*) Do not connect 5V from ESP - use external source. This can be any 5V-48V power supply with around 1W power.

(**) For additional SSR relay (works simultaneously with first one) use PIN 22, if it's not taken by the radiator sensor - see documentation for explanation

**Power meter**

See the documentation for detailed instruction.

ESP   | 30A/1V
------|--------
3,3V  | 3,3V
GND   | GND
33    | most outside mini jack connector

**Alarm**

This ALARM_PIN goes HIGH for `Alarm_Timeout` seconds (preferences, 5 by default, 0 = no alarm) when a firing is aborted, by a fault or by the user, and when a stuck SSR is noticed after the firing. You can connect this pin to buzzer or small relay to trigger some other action on failure.

ESP   | Relay/Buzzer
------|-------------
GND   | GND
26    | +3,3V

**Wiring diagrams (in French)**

Low voltage side: ESP32 WROVER, MAX31856, ST7796S LCD, encoder, SSR, radiator sensor and fan. GPIO 21 is kept in reserve.

![Low voltage wiring](Documentation/schemas/ESP32Kiln_schema_1_basse_tension.png)

Mains side, for a single-phase Naber N 50 P kiln (220 V, 14,5 A): a push button closes the power contactor, its contact 13-14 holds it closed, and its outputs power the electronics. An Auto/Manual switch bypasses the SSR in manual. There is no EMR on GPIO 21: the ESP32 can't open the contactor, and the kiln's own thermo-regulator is the only automatic cut-off if the SSR stays on. **Mains voltage can kill**: have the wiring checked before power on. Dashed orange parts are to be checked on the kiln first, purple parts are to be added. Nothing of it has been wired or tried yet.

The ESP32 has its own type K thermocouple in this kiln. The original platinum-rhodium one stays on the thermo-regulator: never connect it to a module set to type K, the temperature would be wrong.

![Mains side principle](Documentation/schemas/ESP32Kiln_schema_2_secteur.png)

GPIO 34 and 35 have no internal pull-up: the encoder module needs its own (10k to 3,3V). Both diagrams also exist as SVG in [Documentation/schemas](Documentation/schemas). The older drawings, for the ST7920 LCD, are still in [Documentation](Documentation/PIDKiln_Wiring.png): do not use them with this LCD.

## Faults and interrupted firings

A firing never starts again by itself. If it was cut by a power failure or a restart, the LCD says so at the next start, until a program is loaded again.

After a fault, the kiln is locked: no program and no PID tuning can start, from the LCD, the web page or MQTT, until the power is cut. Choosing another program, restarting from the menu or updating the firmware does not unlock it. The cause is shown on the start screen, and stays there after the power came back, until the next firing starts: look for it first. Stopping or aborting a firing yourself is not a fault. The reset button of the board counts as a power cut.

![Screens after a fault](Documentation/images/ESP32Kiln_LCD_faults.png)

What locks the kiln | When | Preference
--------------------|------|-----------
Thermocouple or its module fails | heating stops at once, the firing is aborted when the failures go over the allowed number | `MAX31855_Error_Grace_Count` (5), also for the other modules
Too hot | 10°C over the highest temperature of the program |
Too cold | under the minimum during a firing | `MIN_Temperature` (10°C)
No rise | heating without a rise of 5°C in this time | `Thermal_Runaway` (30 minutes, 0 = not checked)
Stuck SSR | 50°C of rise with the heater off, also after the firing |
Housing too hot | only with the second module | `MAX_Housing_Temperature` (130°C)
Crash of the controller | restart nobody asked for, after the first minute of a firing |

The same faults lock the kiln during PID tuning. A start with the kiln under `MIN_Temperature` is refused, and does not lock anything.

What to do: read the cause, find and repair it, then set the main switch to 0. When the power is back, nothing heats until you start a program.

## Power consideration

Preferably you should power your PIDKiln device with regulated 5V. This way you can power ESP32 board through VIN (do not use VIN and USB at once!) pin and use 5V to directly power the optional EMR relay (around 185mA) and LCD backlight (depends of brightness).
You could power board with just USB, but 5V output from my board (ESP32-Wrover TTGO with microsd) is too weak to handle EMR and LCD and most of other boards even do not have 5V out. You could also use VIN as 5V Vout (this pin should be connected directly to USB 5V output) - but then you are limited by USB output and how much board traces can handle.

## Installation

This is short version. The [Wiki of the original PIDKiln](https://github.com/Saur0o0n/pidkiln/wiki/Hardware-assembly) has more details, but for its own hardware: for the pins, the LCD and the installation, follow this page.

- Assembly hardware, as specified above.
- Clone git into the Arduino user programs directory (on Linux "/home/username/Arduino/").
- Install the ESP32 board package "esp32 by Espressif Systems", version **3.3.13** (recommended) or 4.0.0, from the Boards Manager ([how to](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html)).
- Install the libraries below. This exact set compiles with both board packages (checked on 2026-12-28 for "ESP32 Wrover Module", and again with 3.3.13 on 2027-01-01 with the lock after a fault; not run on a board).

Library | Version | Remark
--------|---------|-------
[ESPAsyncWebServer](https://github.com/ESP32Async/ESPAsyncWebServer/releases/tag/v3.12.1) | 3.12.1 | from ESP32Async; the me-no-dev one is older
[AsyncTCP](https://github.com/ESP32Async/AsyncTCP/releases/tag/v3.6.1) | 3.6.1 | from ESP32Async
[LovyanGFX](https://github.com/lovyan03/LovyanGFX/releases/tag/1.3.2) | 1.3.2 | LCD
[espMqttClient](https://github.com/bertmelis/espMqttClient/releases/tag/v1.7.3) | 1.7.3 | MQTT
[PID](https://github.com/br3ttb/Arduino-PID-Library/releases/tag/v1.2.0) | 1.2.0 | by Brett Beauregard
[Syslog](https://github.com/arcao/Syslog/releases/tag/v2.0.1) | 2.0.1 | by Martin Sloup
[EmonLib](https://github.com/openenergymonitor/EmonLib) | | only with a power meter

PID AutoTune is not in this list: it is part of the sketch (`ESP32Kiln_autotune.h` and `.cpp`). A `PID_AutoTune_v0` library already installed can stay, it is not used.

- For production use, disable serial debug in ESP32Kiln.ino: `#define DEBUG false`
- Select the board "ESP32 Wrover Module" and the partition scheme "Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)". The partitions.csv file of this project replaces that scheme: it gives two application slots of 1.6 MB (updates over the network keep working) on 4 MB of flash, 384 KB for the web pages and 444 KB for your preferences, programs and logs. The menu choice is only needed because the default one refuses programs over 1.2 MB. The program must stay under 1 638 400 bytes.
- Compile and upload, over USB the first time: a network update can't change the partition table. Changing it erases the stored programs, logs and preferences, so save them before if you are upgrading from version 2.1 or older. This is the last time: they are now on a partition of their own.
- If you want, open data/etc/pidkiln.conf and edit your WiFi credentials and other parameters. This file and data/programs are only used at the first start, when the board has no preferences yet. Afterwards, change them on the LCD or on the web page.
- Send the `data` folder (web pages, programs, preferences) to the board with the commands below. They use two tools installed with the ESP32 board package. The programs, logs and preferences already on the board are kept. Do it again only when the web pages change. The first start then takes longer, with a black screen, while the preferences and programs are copied.

Do not use the "Upload SPIFFS" plugins of the Arduino IDE ([arduino-spiffs-upload](https://github.com/espx-cz/arduino-spiffs-upload), [ESP32FS](https://github.com/me-no-dev/arduino-esp32fs-plugin)): they ignore the partitions.csv file of the project and take the "Minimal SPIFFS" sizes of the board package, 128 KB: they write an incomplete copy of the folder, at the wrong address.

Close the serial monitor and replace `COM3` with the port shown in the Arduino IDE. The address and the size are those of the `www` line of partitions.csv.

Windows: open the project folder in the Explorer, type `powershell` in the address bar, press Enter, then paste:

```powershell
$tools = "$env:LOCALAPPDATA/Arduino15/packages/esp32/tools"
$mkspiffs = (Get-ChildItem "$tools/mkspiffs/*/mkspiffs.exe" | Select-Object -Last 1).FullName
$esptool = (Get-ChildItem "$tools/esptool_py/*/esptool.exe" | Select-Object -Last 1).FullName
& $mkspiffs -c data -p 256 -b 4096 -s 0x60000 "$env:TEMP/www-spiffs.bin"
& $esptool --chip esp32 --port COM3 --baud 460800 write-flash 0x330000 "$env:TEMP/www-spiffs.bin"
```

Linux (on macOS the tools are in `~/Library/Arduino15`), from the project folder:

```sh
tools=~/.arduino15/packages/esp32/tools
$tools/mkspiffs/*/mkspiffs -c data -p 256 -b 4096 -s 0x60000 /tmp/www-spiffs.bin
$tools/esptool_py/*/esptool --chip esp32 --port /dev/ttyUSB0 --baud 460800 write-flash 0x330000 /tmp/www-spiffs.bin
```

## What is kept

Upload | Preferences, WiFi, programs, logs
-------|-------
Program, over USB or network | kept
`data` folder (web pages), over USB or network | kept
Tools->Erase All Flash Before Sketch Upload, or "Erase Flash" in a flashing tool | erased
Data image of version 2.1 or older (832 KB) sent over USB | erased: do not use it any more

About 300 KB can really be used for your files. The oldest logs are deleted to always keep 100 KB for those of the next program.

## Updates over the network

After the first upload over USB, the program can be updated in two ways. Programs, logs and preferences are kept.

- Arduino IDE: choose `ESP32Kiln` in Tools->Port (network ports), then upload. The password is the one of the web page (`Auth_Password`). With an empty `Auth_Password` this way is disabled.
- Web page: Flash Firmware, with the `ESP32Kiln.ino.bin` file made by Sketch->Export Compiled Binary. You have to be logged in. A file with "spiffs" in its name (the image of the `data` folder made above) replaces the web pages instead. The programs, logs and preferences are kept.

Both are refused while the kiln is running (also paused or during PID tuning): the network port disappears from the Arduino IDE, and the web page answers "The kiln is running, update refused". A program can't be started during an update.

## Firing programs

The Profiles page of the web interface lists the programs. New and Edit open an editor: name, description, steps, curve and total duration. Changing the name in Edit saves a copy. Saving does not change the program already loaded: press Load to use the new version.

Programs are text files, that can also be made on a computer and sent with Upload:

```
# Biscuit, séchage lent
# Any other comment
120:60:30    # target °C : minutes to reach it : minutes to hold it
1000:300:15
```

- The first line starting with `#` is the description shown on the LCD and in Home Assistant. Everything after a `#` is a comment, accents are accepted. The file has to be in UTF-8; the web page converts the files of old Windows editors.
- A step is exactly 3 whole numbers, up to 9999, without spaces between them. 1 to 40 steps, 10 KB at most.
- The name has 19 characters at most with `.txt`: letters without accents, digits, `.` and `_`.

The board checks the whole file before it touches the stored one. If something is wrong, it says in which line, and the previous program stays as it was. This is also true if the storage is full or the power is cut while saving.

## Who can command the kiln

The web page asks for a login. The board then creates a random string of 128 bits (32 characters), only for this browser: without it, start, pause, stop, abort, the live readings, the programs and the updates are refused. It is never stored in the code nor in the flash. It ends after 24 hours without use, or when the board restarts: log in again.

The string is only as safe as the password that gives it. The default password, `hotashell`, is public: change `Auth_Password` in the Preferences page.

## MQTT and Home Assistant

Fill in the "MQTT / Home Assistant" part of the Preferences page: broker address, username and password. The kiln appears by itself in Home Assistant, as a device named "Four".

Topic (with the default `MQTT_Topic`) | Content
--------|---------
`esp32kiln/state` | JSON with all the kiln data, every `MQTT_Interval` seconds and at every change of state
`esp32kiln/status` | `online` or `offline`
`esp32kiln/command` | `START`, `RESUME`, `PAUSE`, `STOP` or `ABORT`

`MQTT_Control` decides which commands are accepted: 0 - none, 1 - only `PAUSE`, `STOP` and `ABORT` (default), 2 - all of them. `START` works only when a program is loaded and ready, and never after a fault until the power is cut. Commands stored by the broker (retained) are always ignored, so a reconnection can not start a firing.

MQTT is not a safety device: the connection is not encrypted, and a command can get lost. Do not rely on it to stop the kiln in an emergency.

## Documentation

- [Changelog.txt](Changelog.txt): what has changed in each version
- [Wiring diagrams](Documentation/schemas), in French
- [Wiki of the original PIDKiln](https://github.com/Saur0o0n/pidkiln/wiki): PID tuning, power meter and general explanations. Its pins, LCD and menus are not those of this version
- Some less formal updates information and step by step instructions are on the [webpage of the author of PIDKiln](https://adrian.siemieniak.net/portal/tag/PIDKiln/)

## Some future ideas

Almost all, what I had in mind is done.. so not much to write here :)
Perhaps...
- RTC clock for better timing and no Internet installations



