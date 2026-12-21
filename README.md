# MultiCameraShm

A low-latency pipeline that captures **up to four V4L2 cameras**, normalizes every frame to **616×512 UYVY**, and publishes synchronized frame groups through a **System V shared-memory ring buffer**. Separate reader processes (Qt viewer, terminal reader, raw monitor) consume them.

It was written in C/C++ for an NVIDIA Jetson Orin NX with four cameras, and runs on any Linux machine with V4L2 devices.

## Architecture

```text
/dev/video0 ── CameraSource ── thread 0 ─┐
/dev/video1 ── CameraSource ── thread 1 ─┤
/dev/video2 ── CameraSource ── thread 2 ─┼─> writer ──> SHM ring ──> ReaderCore ──> ReaderThread ──> Qt viewer
/dev/video3 ── CameraSource ── thread 3 ─┘      │
                                                └──> Debug tap ──> Raw monitor
```

- **`CameraSource`** hides each physical camera's format from the writer. It queries the camera's V4L2 modes and picks the best one. If the camera already offers 616×512 UYVY, frames are copied **directly**. Otherwise (YUYV, Bayer BA10, …) they are converted to UYVY with OpenCV.
- **Writer**: one capture thread per camera. Each thread keeps only its **newest frame** (latest-frame-wins), so latency never accumulates. The writer groups the newest frames and measures the timestamp spread inside each group (`OK` below 10 ms, `SYNC WARN` above). Then it writes the group into the ring.
- **Shared-memory ring**: a System V segment (`key 0x43414D52`, "CAMR") made of 64-byte-aligned slots. Each slot moves through the states `EMPTY → WRITING → READY → READING`. The data that goes into it is always:

  ```text
  616 x 512, UYVY 4:2:2, stride 1232 B, 630 784 B per frame
  ```

- **Readers**
  - `qt_reader`: a Qt 5 viewer with a 1×4 or 2×2 layout, configurable display order, and `WAITING` / `NO CAMERA` / `NO FRAME` states
  - `terminal_reader`: a minimal C consumer for testing
  - `raw_monitor`: reads a separate debug-tap segment (`CAMD`) to inspect raw camera data before conversion

## Project layout

```text
include/        shared protocol headers (frame_protocol.h, shared_ring.h, …)
src/common/     SysV transport, ring buffer, debug tap, INI config parser
src/writer/     camera_source.cpp (V4L2 + format selection), writer.cpp
src/reader/     reader_core.c, terminal reader
src/display/    Qt viewer
src/raw_monitor Qt raw-frame monitor
config/app.ini  optional runtime configuration
scripts/        build helper
docs/           detailed Turkish docs and command cheat sheet
```

## Requirements

- Linux with V4L2 (tested on Jetson Orin NX / Ubuntu 22.04)
- CMake ≥ 3.16, a C11 / C++17 compiler
- Qt 5.15 (Core, Gui, Widgets)
- OpenCV 4 (core, imgproc)

```bash
sudo apt update
sudo apt install -y build-essential cmake pkg-config qtbase5-dev libopencv-dev v4l-utils
```

## Build

```bash
./scripts/build.sh
# or
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake -j"$(nproc)"
```

## Run

```bash
# Terminal 1: viewer (press "Başlat" / Start)
./build-cmake/qt_reader [config/app.ini]

# Terminal 2: writer
./build-cmake/writer [config/app.ini]

# Without physical cameras: simulate 4 sources
./build-cmake/writer --simulate-4

# Optional: raw-frame monitor
./build-cmake/raw_monitor
```

## Configuration

`config/app.ini` is **optional**. With no config file, cameras, resolution, format and FPS are all chosen automatically.

```ini
[cameras]
devices=auto                         ; or /dev/video0,-,/dev/video2,-  ('-' = empty slot)
resolution=auto
format=auto
fps=auto

[display]
layout=1x4                           ; or 2x2
order=0,1,2,3
```

## Documentation (Turkish)

- [docs/README_TR.md](docs/README_TR.md): detailed design notes and the suggested order for reading the code
- [docs/TERMINAL_KOMUTLARI.txt](docs/TERMINAL_KOMUTLARI.txt): command cheat sheet

## Related

- [multicam-studio](https://github.com/smihc0671/multicam-studio): a Qt application that shows the same four cameras as one panoramic view and records them.

## License

Released under the [MIT License](LICENSE).
