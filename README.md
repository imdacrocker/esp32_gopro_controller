# ESP32 GoPro CAN-Bus Controller

Control your GoPros from a RaceCapture. When RaceCapture starts logging, your cameras start recording. When it stops, they stop.

It runs on the Autosport Labs ESP32-CAN-X2 and handles up to **four cameras** at once. It also sets their clocks and shows their status on your RaceCapture dash. You set it up from your phone's browser.

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/L6I62CG09H)

---

## Quick start

### What you need

- An [Autosport Labs ESP32-CAN-X2](https://www.autosportlabs.com/product/esp32-can-x2-dual-can-bus-automotive-grade-development-board/)
- A RaceCapture with Lua scripting (every model except the original RaceCapture/Track)
- One to four GoPros. Hero7 and newer connect over Bluetooth, older ones over WiFi.
- A USB-C cable, and a computer with Chrome or Edge

### 1. Install the firmware

1. Connect the ESP32-CAN-X2 to your computer with the USB-C cable.
2. Open ESP Launchpad:

   <a href="https://espressif.github.io/esp-launchpad/?flashConfigURL=https://firmware-proxy.imdacrocker.workers.dev/launchpad.toml">
     <img alt="Try it with ESP Launchpad" src="https://espressif.github.io/esp-launchpad/assets/try_with_launchpad-B9lRT94x.png" width="250" height="70">
   </a>

3. Click **Connect** and pick the board's serial port.
4. Click **Flash**. When it finishes, unplug the board and plug it back in.

You only need the cable once. Later updates install from the web page, under **Settings → Updates**.

### 2. Wire it to your RaceCapture

Connect the board's **CAN 1** port to your RaceCapture's **CAN 1** port: CAN H to CAN H, and CAN L to CAN L. The [board's wiki page](https://wiki.autosportlabs.com/ESP32-CAN-X2) has the pinout, power and termination details.

Both ends must use the same CAN speed. The controller's default is **1 Mbps**, and you can change it under **Settings → CAN-BUS Settings**.

### 3. Add your cameras

1. On your phone, join the WiFi network **`HERO-RC-XXXXXX`**. There's no password.
2. Open **<http://10.71.79.1/>** in your browser.
3. Open the settings menu at the top right and set your **Time Zone**.
4. Tap **Add / Manage Cameras**, then **Add Camera**. Pick your model and follow the steps on screen.

### 4. Set up RaceCapture

In the RaceCapture app, load these presets. In each place, press **Presets**, open **Shared**, and search for the name.

| Where to load it | Preset name | What it does |
|---|---|---|
| **Setup → Scripting** | **ESP32 Camera Telemetry** | Starts and stops the cameras, and sets their clocks |
| **Setup → CAN Mapping** | **ESP32-CAN-X2 Cam1**, **Cam2**, **Cam3**, **Cam4** (one for each camera you have) | Adds the camera's status, battery, recording time left and GPS lock |
| **Dashboard** | **ESP32 Four Camera Dash** | Shows the cameras on your dash |

Then write the configuration to your RaceCapture.

The dash looks like this:

![The ESP32 Four Camera Dash in the RaceCapture app, showing status, recording time left, battery and GPS for four cameras](assets/dash.png)

> **On RaceCapture firmware older than 2.25.0?** Don't use the Lua preset. Use the script in [Lua setup](docs/racecapture-lua.md#script-for-firmware-older-than-2250) instead.
>
> **Already have a Lua script?** The preset replaces it. See [how to combine them](docs/racecapture-lua.md#combining-it-with-your-own-script).

### 5. Try it

Start logging on your RaceCapture. Your cameras should start recording, and stop when logging stops.

If they don't, see [Lua troubleshooting](docs/racecapture-lua.md#if-something-isnt-working). If they do but your dash shows no camera data, see the [CAN checks](docs/racecapture-can-mapping.md#8-checking-it-on-the-bench).

---

## More documentation

- [RaceCapture Lua script](docs/racecapture-lua.md): new and older firmware, using your own script or a different CAN bus
- [RaceCapture CAN mapping](docs/racecapture-can-mapping.md): what each value means, and mapping by hand
- [Building from source](docs/development.md)
- [All documentation](docs/README.md)
- [Changelog](CHANGELOG.md)

## License

See [LICENSE](LICENSE).
