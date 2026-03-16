# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

XRoboToolkit-Orin-Video-Sender is a C++11 application for webcam video capture, H.264 encoding, and TCP streaming on Linux (x86_64/aarch64). It's part of the XRoboToolkit ecosystem for XR robotics, where this app runs on a robot/PC and streams video to VR headsets (PICO, Quest) running Unity clients.

## Build Commands

```bash
# Install dependencies (requires Pixi: https://pixi.sh)
pixi install

# Build (release)
pixi run build

# Build (debug, with -DDEBUG -g3 -O0)
pixi run debug

# Clean
pixi run clean

# Or use make directly inside pixi shell
pixi shell
make          # release
make debug    # debug
make clean    # clean
```

The build produces a single binary: `OrinVideoSender`.

## Running

```bash
./OrinVideoSender --preview                                          # local preview only
./OrinVideoSender --send --server 192.168.0.46 --port 12345         # direct TCP stream
./OrinVideoSender --listen 192.168.0.20:13579                       # wait for remote control
# --preview can be combined with --send or --listen
```

## Architecture

Single-source C++ application (`main_web_gst.cpp`) with one header (`include/network_helper.hpp`).

### Three operation modes

1. **Preview-only** (`--preview` alone): Simple GStreamer pipeline, no threading. V4L2 → videoconvert → ximagesink.
2. **Send** (`--send`): Spawns a streaming thread. Connects as TCP client to the receiver. Uses hardcoded 1280x720@30fps config.
3. **Listen** (`--listen IP:PORT`): Spawns a listen thread running a `TCPServer`. Waits for binary `OPEN_CAMERA`/`CLOSE_CAMERA` commands from a remote headset client. On `OPEN_CAMERA`, spawns a streaming thread using camera config from the command payload.

### Key components in main_web_gst.cpp

- **Binary protocol layer** (lines 26–182): `CameraRequestData`, `NetworkDataProtocol`, and their deserializers. Camera requests use magic bytes `0xCAFE`, version 1, little-endian int32 fields, and compact strings.
- **GStreamer pipeline** (lines 448–557): Built dynamically as a string. V4L2 source → videoconvert → x264enc (zerolatency/ultrafast) → appsink. With preview, a `tee` splits to both encoder and ximagesink.
- **`on_new_sample` callback** (lines 243–280): Pulls encoded H.264 frames from appsink and sends over TCP with a 4-byte big-endian length prefix.
- **Thread management**: Atomic flags (`stop_requested`, `streaming_active`, `send_enabled`, `preview_enabled`) coordinate between listen, streaming, and main threads. `config_mutex` protects `current_camera_config`.

### include/network_helper.hpp

- **TCPClient**: Socket connect, retry-based `sendData` with `MSG_NOSIGNAL`, connection state tracking.
- **TCPServer**: Single-client TCP server with accept loop, data/disconnect callbacks, `SO_REUSEADDR`, promise/future for shutdown coordination.

### video_source.yml

Configuration file pushed to VR headsets via ADB. Defines camera profiles (C920/ZEDMINI/PICO4U) with resolution, FPS, bitrate, and shader parameters for the Unity client side.

## Dependencies

Managed via Pixi (conda-forge): GStreamer 1.22+, glib 2.0+, x264, g++ 11+. Alternatively, install system packages on Debian/Ubuntu (see README).

## Network Ports

- **12345**: Default send port (video stream to receiver)
- **13579**: Default listen port (control commands from headset)
- Firewall: `sudo ufw allow 12345 && sudo ufw allow 13579`

## Conventions

- C++11 standard (no `std::make_unique`, uses `make_unique_helper` template instead)
- Global state with atomics for thread coordination
- GStreamer pipelines constructed as parse-launch strings
- Video frames sent with 4-byte big-endian length prefix over TCP
- Only camera type `"WEB"` is handled in OPEN_CAMERA; other types are ignored
