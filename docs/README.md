# Documentation

New here? Start with the [quick start](../README.md).

## Using the controller

| Page | What's in it |
|---|---|
| [RaceCapture Lua script](racecapture-lua.md) | The script for new and older firmware, combining it with your own, troubleshooting |
| [RaceCapture CAN mapping](racecapture-can-mapping.md) | Camera channels: preset, manual mapping, what every value means, updating from an earlier version |
| [Changelog](../CHANGELOG.md) | What changed in each release |

## Building and changing the firmware

| Page | What's in it |
|---|---|
| [Development](development.md) | ESP-IDF setup, building, flashing, tests, web UI work |
| [Architecture](architecture.md) | How it works, repo layout, components, boot sequence, network, radio coexistence |
| [Hardware](hardware.md) | SoC, flash, partition layout |
| [Releases](releases.md) | Release channels, cutting and promoting releases |
| [HTTP API](http-api.md) | The web UI's `/api/*` endpoints |

## Design documents

| Page | What's in it |
|---|---|
| [Camera manager](design/camera-manager.md) | Camera lifecycle, driver vtable, slot persistence |
| [Camera telemetry](design/camera-telemetry.md) | How battery, card and recording state are read and sent |
| [CAN channel states](design/can-channel-states.md) | The CAN frame layout and the reasons for it |
| [CAN ID configuration](design/can-id-configuration.md) | User-configurable CAN IDs |
| [GoPro HTTP status](design/gopro-http-status.md) | Reading a Hero 4 over WiFi |
| [Log capture](design/log-capture.md) | The diagnostic log and its download |
| [OTA](design/ota.md) | Update flow, manifest, recovery |
| [Shutdown](design/shutdown.md) | Operator and CAN-triggered shutdown |
| [Web UI](design/web-ui.md) | UI specification and HTTP contracts |
| [Wired variant](design/wired-variant.md) | The USB-host GoPro controller |
