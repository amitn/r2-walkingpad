# R2 WalkingPad controller

Control a KingSmith WalkingPad R2 treadmill over Bluetooth, from an **Android app** or from a
**desk knob** built on an ESP32-S3 with a round touchscreen. Both talk to the pad directly: no
account, no cloud, no pairing code.

<p align="center">
  <a href="docs/knob.mp4"><img src="docs/knob.gif" width="400" alt="The knob connecting to the pad, setting a speed, starting, speeding up to 8 km/h and stopping"></a>
</p>
<p align="center"><em>Frames captured from the knob's own screen while it controlled a real pad
(<a href="docs/knob.mp4">video</a>). Parts are sped up, and the stop is a separate take.</em></p>

> [!WARNING]
> This is an unofficial hobby project that moves a treadmill. Keep the pad's own remote within reach.
> If the Bluetooth link drops, neither the app nor the knob can stop the belt.

## The knob

![Ready to start, running at 5.0 km/h, and stopping](docs/knob-screens.png)

Runs on the [Waveshare ESP32-S3-Knob-Touch-LCD-1.8](https://www.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8).

| Action | What it does |
|---|---|
| Turn | Changes the speed by 0.1 km/h per click |
| Press, or touch STOP | Stops at once |
| Hold for about a second | Starts the belt, at the speed shown |
| Tap the speed under the big number | Presets: 2, 3, 4, 5, 6, 8, 10, 12 km/h |
| Tap the pad's name while the belt stands still | Disconnects, so the phone app can connect |

It reconnects to your pad by itself. After 5 idle minutes the screen turns off and the pad is released. On
battery the knob then goes into deep sleep. Touch it, turn it or press it to wake it: that restarts it, and it
connects again. The touch, turn or press that wakes it does nothing else. It stays awake while the belt moves, and
for up to 30 minutes if the connection drops while the belt is moving.

The bottom of the screen shows the battery level, in red from 15% down. It is estimated from the voltage, so
take it as a rough guide. On USB power there is a bolt instead, because the board cannot measure the battery
while a cable is in.

To install it without building, take `walkingpad-knob-….bin` from the
[latest release](https://github.com/amitn/r2-walkingpad/releases/latest), plug the knob in and run:

```bash
uvx esptool --chip esp32s3 --port /dev/ttyACM0 write-flash 0x0 walkingpad-knob-v0.2.0.bin
```

Building needs [`uv`](https://docs.astral.sh/uv/) and [`just`](https://github.com/casey/just):

```bash
cd firmware
just setup      # once: creates the venv and fetches the ESP32 toolchain
just test       # protocol and control logic, on your computer
just flash      # build and write to the knob
```

- The board has two chips behind one USB-C port. If only `/dev/ttyUSB*` shows up, turn the plug over:
  the ESP32-S3 is the one that appears as `/dev/ttyACM*`.
- If neither shows up, the knob may be in deep sleep: touch it to wake it. It does not sleep while a cable is in.
- Flashing replaces the firmware on the knob. Back it up first if you want to return to it.

#### The second chip

The board also has an ESP32-U4WDH for Bluetooth audio, which the knob does not use. With the factory firmware it
is [reported to draw about 50 mA](https://github.com/svwhisper/lyngdorf-secondary-sleep) all the time. The main
chip has no line to its power or reset, only a serial line, and that helps only if the firmware on the other end
listens for a command to sleep. There is no sign that the factory's does. The simplest fix is a firmware that
does nothing but sleep. To install it, turn the USB-C plug over so that `/dev/ttyUSB*` shows up, and run:

```bash
just flash-second-chip
```

This replaces its factory firmware, a Bluetooth speaker. To get that back, take `ESP32-KNOB_ESP32_0.bin` from
[Waveshare's archive](https://files.waveshare.com/wiki/ESP32-S3-Knob-Touch-LCD-1.8/ESP32-S3-Knob-Touch-LCD-1.8-BIN.zip)
and write it with the plug the same way round:

```bash
uv run pio pkg exec -p tool-esptoolpy -- esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash 0x0 ESP32-KNOB_ESP32_0.bin
```

### Printed mount for the rail

<p align="center">
  <img src="docs/mount-top.jpg" width="380" alt="The knob in its yellow mount on the pad's rail, showing 0.0 km/h and Hold to start">
  <img src="docs/mount-side.jpg" width="380" alt="The mount from the side: the clip wraps around the rail and tilts the knob">
</p>

A clip that snaps onto the pad's rail and holds the knob tilted by 20 degrees. The cradle hooks onto the
clip and has a 67 mm wide seat for the knob.

| File | What it is |
|---|---|
| [`R2-V5-Fit-Test.3mf`](mount/R2-V5-Fit-Test.3mf) | A 5 mm slice of the clip. Print this first to check that it fits your rail |
| [`R2-V5-ESP-Mount.3mf`](mount/R2-V5-ESP-Mount.3mf) | The full mount: clip and cradle on one plate |
| [`R2-V5-Rail-Clip.3mf`](mount/R2-V5-Rail-Clip.3mf) | The clip alone |

Adapted from a [phone holder by Rego](https://www.nexprint.com/en/models/G6820949), and licensed
[CC BY-NC-SA 4.0](mount/LICENSE.md): no commercial use.

## The Android app

<p align="center">
  <img src="docs/android-controls.png" width="560" alt="The app's main controls in the light and dark themes">
</p>
<p align="center"><em>Rendered from the app's own screen code, with sample readings.</em></p>

Kotlin and Jetpack Compose, for Android 8.0 and later. It shows speed, time, distance and steps, sets
the speed in small steps or by preset, and has a log you can copy if something goes wrong.

Get the APK from the [latest release](https://github.com/amitn/r2-walkingpad/releases/latest) and open it on the
phone. Or build it, with JDK 21 and the Android SDK installed:

```bash
./gradlew testDebugUnitTest assembleDebug     # app/build/outputs/apk/debug/app-debug.apk
```

## What has been tried

Developed against one pad, which advertises as `KS-SC-BLR2C`.

| | Confirmed on that pad |
|---|---|
| Android app | Connect, start, change speed, stop |
| Knob | Connect, start, speeds up to 8.0 km/h, stop from 2.0 km/h |
| Rail mount | Printed and clipped to the rail, good for both walking and running |

The app also contains the text protocol that some other KingSmith pads use. It is covered by unit tests
only and has never been tried on a pad. The pad accepts one Bluetooth connection at a time as far as
we know, so disconnect one controller before using the other.

## Protocol

The pad has service `fe00`, with notifications on `fe01` and commands on `fe02`.

| Message | Bytes |
|---|---|
| Command | `f7 a2 <cmd> <value> <sum> fd` |
| Status reply | `f8 a2 <belt> <speed> <mode> <time:3> <distance:3> <steps:3> ...` |
| Pushed changes | `f8 b2 <length> <key> <value> ... <sum> fd` |

Speeds are tenths of km/h. The details are in
[`ClassicProtocol.kt`](app/src/main/java/dev/amitn/walkingpad/protocol/ClassicProtocol.kt) and
[`pad_proto.h`](firmware/components/pad/include/pad_proto.h).

## Credits

- Protocol knowledge from [ph4-walkingpad](https://github.com/ph4r05/ph4-walkingpad) and
  [qdomyos-zwift](https://github.com/cagnulein/qdomyos-zwift).
- Board drivers from [knobcaster](https://github.com/amitn/knobcaster).
- The idea of putting the second chip to sleep from [lyngdorf-secondary-sleep](https://github.com/svwhisper/lyngdorf-secondary-sleep) (MIT).
- Battery voltage curve measured on this board by [desk-knob](https://github.com/TimeLincoln/desk-knob) (MIT).
- The rail mount is adapted from a [phone holder by Rego](https://www.nexprint.com/en/models/G6820949)
  ([CC BY-NC-SA 4.0](mount/LICENSE.md)).
- The walking figure in the app icon is from Google's Material Icons (Apache 2.0). The knob's digits are
  Lato Bold ([SIL Open Font License](firmware/components/ui/fonts/LICENSE-Lato.txt)).

## License

[MIT](LICENSE), except for the [printed mount](mount/LICENSE.md) (CC BY-NC-SA 4.0, no commercial use) and the
[code by others](licenses/README.md), which keeps its own license.

Not affiliated with KingSmith or WalkingPad.
