# XRoboToolkit-Orin-Video-Sender
Video Previewer/Encoder/Sender on Linux (x86_64 / aarch64).

Supports webcam (V4L2) and Intel RealSense D435i (via ZMQ from TWIST2 `realsense_streamer.py`).

> Developed and tested using `Logitech HD Pro Webcam C920` and `Intel RealSense D435i`.

<table>
<tr>
<td><img src="docs/screenshot.jpg" width="400"/><br/><sub>Mono webcam (Available)</sub></td>
<td><img src="docs/screenshot-stereo.jpg" width="400"/><br/><sub>Stereo webcam (Invisible as "visibleRatio = 0")</sub></td>
</tr>
</table>

> Note: Press B button on right-hand controller to switch.

## Features

- **D435i ZMQ source**: Subscribes to JPEG-encoded RGB frames from `realsense_streamer.py` via ZMQ, decodes, and re-encodes to H.264
- **Webcam capture** via V4L2 (use `main_web_gst.cpp` branch)
- Local video preview (`--preview`)
- H.264 encoding via GStreamer (x264enc software encoder)
- TCP video streaming (`--send`)
- Remote control via TCP commands (`--listen`)
  - Supports `OPEN_CAMERA` / `CLOSE_CAMERA` protocol commands

## Data Flow (D435i ZMQ Mode)

```
D435i (on Orin)              This App (separate PC)               VR Headset
realsense_streamer.py        ZMQ SUB -> JPEG decode -> appsrc     Unity Client
ZMQ PUB tcp://*:5555    -->  -> x264enc -> appsink -> TCP     --> H.264 decoder
```

## Prerequisites

- [Pixi](https://pixi.sh) package manager (recommended), or system-installed GStreamer + OpenCV + ZeroMQ

### D435i ZMQ Source

The D435i camera must be running on the robot (Orin) with `realsense_streamer.py` from TWIST2 publishing JPEG-encoded RGB+depth frames on `tcp://*:5555`. The default stream resolution is 424x240@60fps.

### Using Pixi (Recommended)

```bash
pixi install
```

This installs all dependencies (GStreamer, glib, x264, OpenCV, ZeroMQ, etc.) from conda-forge.

### Using system packages (Debian/Ubuntu)

```bash
sudo apt-get install libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
    gstreamer1.0-plugins-good gstreamer1.0-plugins-ugly gstreamer1.0-x \
    libopencv-dev libzmq3-dev
```

## Build

```bash
# Using Pixi
pixi run build

# Or directly
pixi shell

make
```

## Usage

```bash
./OrinVideoSender --help
```

### D435i ZMQ Preview

```bash
# ROBOT_IP is the IP of the Orin running realsense_streamer.py
./OrinVideoSender --zmq-sub tcp://ROBOT_IP:5555 --preview
```

### D435i ZMQ Direct Send

```bash
# Stream D435i video to headset
./OrinVideoSender --zmq-sub tcp://ROBOT_IP:5555 --send --server HEADSET_IP --port 12345
./OrinVideoSender --zmq-sub tcp://ROBOT_IP:5555 --send --server HEADSET_IP --port 12345 --preview
```

### D435i ZMQ Listen Mode

Waits for `OPEN_CAMERA` / `CLOSE_CAMERA` commands from a remote client (Headset).

```bash
./OrinVideoSender --zmq-sub tcp://ROBOT_IP:5555 --listen 0.0.0.0:13579
./OrinVideoSender --zmq-sub tcp://ROBOT_IP:5555 --listen 0.0.0.0:13579 --preview
```

### Linux Firewall Issue

Allow port 12345 (send) and 13579 (listen)
```bash
sudo ufw allow 12345
sudo ufw allow 13579
```

## Copy Config File

- Download `video_source.yml` file

- PICO Headset

```bash
adb push video_source.yml /sdcard/Android/data/com.xrobotoolkit.client/files/
```

- Quest Headset

```bash
adb push video_source.yml /sdcard/Android/data/com.xrobotoolkit.client.quest/files/
```

- Run the Unity Client in Headset

## Default D435i Stream Resolution

| Resolution | FPS | Notes   |
| ---------- | --- | ------- |
| 424x240    | 60  | Default |

## Related Projects

- [Video-Viewer](https://github.com/XR-Robotics/XRoboToolkit-Native-Video-Viewer) - H.264 stream receiver [TCP/UDP]
- [VideoPlayer](https://github.com/XR-Robotics/RobotVision-PC/tree/main/VideoTransferPC/VideoPlayer) - H.264 stream receiver [TCP Only]
- [Unity-Client](https://github.com/XR-Robotics/XRoboToolkit-Unity-Client) - Unity H.264 stream receiver [TCP Only]
- [Unity-Client-Quest](https://github.com/XR-Robotics/XRoboToolkit-Unity-Client-Quest) - Unity H.264 stream receiver [TCP Only]
- [RobotVisionTest](https://github.com/XR-Robotics/RobotVision-PC/tree/main/VideoTransferPC/RobotVisionTest) - FFmpeg software encoding reference
