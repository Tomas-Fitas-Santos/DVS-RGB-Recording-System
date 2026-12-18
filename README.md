# DVS-RGB Recording System

This branch records **DVXplorer events, Daheng MER2-302-56U3C RGB frames, or both** on one Raspberry Pi 5. Only cameras selected for recording are required to start. For paired recordings, the Daheng outputs its exposure signal on Line2 (pin 5) into the DVXplorer's external trigger input. The recorder then writes the edges in the DVXplorer timestamp domain; it does not synchronize the two cameras' internal clocks.

## What it does

- Shows one camera image at a time on the Pi display. The button between **Start recording** and **Settings** switches between enabled sources while idle and is disabled during recording. The selected preview stays fixed throughout the recording. When RGB is enabled, Daheng acquisition also runs during idle event preview to drive `ExposureActive` on Line2 (pin 5); RGB thumbnail conversion is skipped until RGB is selected. The live idle falling/rising edge counts are displayed separately and are not saved. The event view is polarity-colored, not an intensity image; a still scene may look black. It shows only events from a recent camera-timestamp window (10 ms by default), so movement is not smeared across the full display refresh interval. Above the event view, **Window** cycles through 5, 10, 20, and 50 ms while recording; shorter windows sharpen fast movement but show fewer events. **Noise filter** removes isolated pixels from the displayed image only and can also be toggled during recording; switch it off if small real features disappear. There is no persistence or trail between frames. The RGB view samples BayerRG8 frames at up to 10 Hz and reduces them to at most 640 × 480 for framing/focus checks; saved raw frames retain their original resolution and rate. RGB preview work is skipped if the writer queue is under pressure.
- Writes every received DVXplorer event with its camera timestamp to an `.aedat4` recording. The preview is sampled separately and is never used as the recording input.
- Saves received Daheng frames in `rgb.raw` as uncompressed BayerRG8. A `rgb.frames.csv` index records frame ID, camera timestamp ticks, host UTC and monotonic receipt times, byte offset, and size for each frame. A bounded 16-frame queue separates RGB capture from disk writes. Queue overflow or RGB capture/write error interrupts the recording.
- Shows RGB frame counts, missing frame IDs and incomplete frames live. The existing performance/temperature/storage monitoring includes RGB work in app CPU and process writes; the CSV and report track RGB frame rate, raw throughput and gap counts.
- Sets Daheng Line2 (pin 5) to output mode and `ExposureActive` with the line inverter off, enables both DVXplorer external trigger edges, and records received triggers in AEDAT4 only while recording. Idle preview keeps Daheng streaming when RGB is enabled and counts received external edges without creating files. During paired capture, `rgb.exposures.csv` pairs falling and rising edges as exposure windows in the DVXplorer timestamp domain. The report counts incomplete and anomalous edge sequences. These markers require the external circuit and an on-device test.
- Creates one folder per recording, named with its UTC creation time and selected sources. It keeps all selected data files, `session.json`, `report.md`, and an optional `monitor.csv` together. The JSON stores the camera information, acquisition parameters, UTC host start/end times, and counts. Camera timestamps in AEDAT4 are authoritative for event-to-trigger alignment; the host times are operational metadata.
- Provides a settings screen on the Pi display. Settings and recording directory can be changed only between recordings. The DVXplorer worker owns AEDAT4 capture and preview; separate RGB capture and writer threads share a bounded queue. The Qt GUI runs on its normal thread. No thread is pinned to a core.
- Remembers successfully applied settings across app restarts on the Pi.
- Offers `--headless` recording from an SSH terminal: no Qt display, DVXplorer event preview, RGB color conversion, or screen sharing. Capture, monitoring, and saved reports use the same recorder as the GUI.
- Optional 1 Hz performance, temperature, and storage diagnostics during capture, shown on the live screen and saved beside each recording.

ON/OFF contrast defaults to 9. The recorder applies no software event filtering and saves every event delivered by the DVXplorer. Between recordings, Settings also provides fixed RGB exposure time in Standard (20–1,000,000 µs) or UltraShort (1–100 µs) mode and an optional RGB frame-rate limit (1–56 fps); zero disables the camera's frame-rate limit. Choose RGB exposure mode **Camera unchanged**, **Fixed**, or **Automatic (bounded)**. Existing fixed exposure settings are preserved on upgrade. Automatic exposure uses Standard mode and a configurable maximum (default 2,000 µs). Gain can likewise be left unchanged, fixed at 0–24 dB, or automatic with a maximum (default 12 dB). Start with fixed 1,000–2,000 µs and 6 dB, then adjust in the actual lighting with the lens aperture open. Fixed settings give more comparable recordings; automatic settings may vary during capture. The settings screen is locked during recording.

RGB preview gamma defaults to 2.2 (1.0 gives the original linear display); red/blue white balance multipliers default to 1.0. These corrections use lookup tables and affect only preview pixels; `rgb.raw` remains the received BayerRG8 bytes. The live screen displays the latest camera exposure/gain readback and optional raw brightness (mean, fraction ≤5 and fraction ≥250). **Sample raw RGB brightness** enables a sparse Bayer sample approximately once per second, even with event preview or headless capture. `monitor.csv` includes latest readbacks and brightness, while `report.md` and `session.json` include sampled ranges and a 16-bin raw brightness histogram. These are sampled diagnostics, not per-frame metadata or a calibrated exposure assessment. The existing Performance checkbox turns CPU, memory, event-rate and loop-delay sampling on or off independently of Temperature and Storage monitoring.

## Build on the Raspberry Pi

Use a 64-bit Raspberry Pi OS installation with a graphical desktop, a C++23-capable compiler compatible with your installed dv-processing version (current dv-processing requires at least GCC 13 or Clang 18), CMake, Qt 6 Widgets development files, the **C++ dv-processing development package** including its CMake config, and the **Daheng Galaxy Linux ARM64 SDK**. The Python `dv-processing` wheel alone is not sufficient. Follow [iniVation's dv-processing installation instructions](https://dv-processing.inivation.com/master/installation.html) for your OS and architecture. Confirm DVXplorer permissions and connection with `dv-list-devices` if installed.

Copy the supplied `Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231.zip` to the Pi. From the directory containing it, install the Daheng USB3 driver and udev rules, and keep the extracted SDK headers:

```bash
unzip Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231.zip -d galaxy-sdk
cd galaxy-sdk/Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231/Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231
bash Galaxy_camera.run
```

The installer is interactive and may request `sudo`; unplug and reconnect the RGB camera after it installs the udev rules. Note the absolute path of the resulting `Galaxy_camera` directory (containing `inc/` and `lib/armv8/`). Return to the repo root and build:

```bash
sudo apt update
sudo apt install cmake ninja-build qt6-base-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DGALAXY_SDK_ROOT=/absolute/path/to/Galaxy_camera
cmake --build build -j2
./build/dvxplorer_recorder
```

If `dv-processing` is not found, install its C++ development package or pass its installation prefix to CMake with `-DCMAKE_PREFIX_PATH=/path/to/prefix`. If your default compiler is too old, select a supported compiler before the first CMake configure, for example `-DCMAKE_CXX_COMPILER=g++-13` if GCC 13 is installed. Build in Release mode to reduce Pi CPU load. Pass `GALAXY_SDK_ROOT` even if `libgxiapi.so` is under `/usr/lib`: the supplied installer does not copy C headers to a standard include path.

### Pi 5 Galaxy library page-size compatibility

If the executable fails before opening with `liblog4cplus_gx.so: ELF load command address/offset not page-aligned`, check `getconf PAGE_SIZE`. The supplied Galaxy ARM64 library has 4 KiB-aligned load segments and does not load under a 16 KiB page kernel. The Pi 5's default `kernel_2712.img` commonly uses 16 KiB pages. Ask Daheng for a 16 KiB-compatible SDK library if available. To run this supplied SDK with the Raspberry Pi OS 4 KiB kernel instead, first verify that `/boot/firmware/kernel8.img` exists, back up `/boot/firmware/config.txt`, and add this at the **end** of that file:

```ini
[pi5]
kernel=kernel8.img
```

Reboot and confirm `getconf PAGE_SIZE` reports `4096`, then run the recorder again. The 4 KiB kernel has different Pi 5 optimizations; repeat capture/storage/thermal measurements under the kernel actually used for field recording. If `getconf PAGE_SIZE` already reports `4096`, investigate the installed shared library rather than changing the kernel.

## Field use

1. Connect the cameras you intend to record over USB 3 and the SSD to a blue Pi USB 3 port. The Pi 5 has two blue ports, so three USB 3 peripherals require a suitable **powered USB 3 hub** on the other port or another storage interface. They share USB bandwidth; test the chosen physical topology under real load.
2. Open **Settings** while idle. Select **Record DVXplorer events**, **Record Daheng RGB frames**, or both; at least one must be on. Choose the SSD output directory, adjust ON/OFF contrast, RGB exposure and frame-rate limit, preview interval, and performance/temperature/storage/power monitoring. If several Daheng cameras are attached, enter the intended RGB serial. Tap **Apply settings** and wait for the acknowledgement. Start the first sync check with Standard fixed exposure around 1,000 µs; test UltraShort only after both exposure edges are reliably detected.
3. Use the middle **Preview** button to choose which enabled source to display. The button is disabled when only one source is selected or recording is active. With both sources enabled, Daheng runs in the background even when the event image is selected, to produce exposure pulses. The **Preview trigger edges (not saved)** line counts DVXplorer input edges while idle. For the event view, adjust **Window** and **Noise filter** above the preview, even during recording. Try 5 or 10 ms for fast motion and 20 ms if too few events are visible; turn off the noise filter if it removes faint subject pixels. Click **Start recording**. The app opens only the selected recording sources; counters update for those sources.
4. Click **Stop recording** and wait for **Saved ...** before disconnecting power. The selected files close and the app saves a report.
5. When events were selected, inspect the AEDAT4 with `dv-filestat -v /path/to/session/events.aedat4` or `dv::io::MonoCameraRecording` / DV GUI. For paired sync, check `report.md` for plausible exposure edges and no repeated/missing edges. Compare `rgb.exposures.csv` with `rgb.frames.csv`; the former uses DVX timestamps and the latter uses Daheng camera ticks plus host receipt times. A complete window count near the saved frame count is a first check, not proof that each window matches its corresponding frame.

Each new recording has its own folder inside the chosen output directory. For example, `2026-10-02_15-34-12-123Z_Events-RGB/` contains:

```text
events.aedat4
rgb.raw
rgb.frames.csv
rgb.exposures.csv
session.json
report.md
monitor.csv
```

`rgb.exposures.csv` is present only when both sources are recorded; `monitor.csv` is present only when at least one monitoring option is on. The timestamp in the folder name is UTC; a numeric suffix prevents collisions if two recordings start within the same millisecond.

| Sources selected | Folder suffix | Data files inside |
| --- | --- | --- |
| Events only | `_Events` | `events.aedat4` |
| RGB only | `_RGB` | `rgb.raw`, `rgb.frames.csv` |
| Both | `_Events-RGB` | `events.aedat4`, `rgb.raw`, `rgb.frames.csv`, `rgb.exposures.csv` |

Every folder also contains `session.json` and `report.md`, and contains `monitor.csv` when monitoring was enabled. Older recordings retain their original flat filenames; the app does not move them.

The app stops a recording when free space drops below 1 GiB, and refuses to start when less than 2 GiB is available; it checks every 500 ms while recording. An interrupted session is marked in its metadata if the process is still running. Sudden power loss can leave the current data files incomplete, so stop and wait for completion before powering down.

### Build and control the HDMI app from SSH

From your PC's SSH terminal, in the repository directory, use the launcher. It detects the logged-in Pi desktop's Wayland or X11 socket and opens the **normal app window on the HDMI monitor**. The recording still begins and ends with the app's buttons.

```bash
cd ~/Desktop/DVS-RGB-Recording-System
bash scripts/recorder.sh build      # Compile current source; app must be closed
bash scripts/recorder.sh start      # Open the app on the Pi HDMI desktop
bash scripts/recorder.sh status     # Check whether it is still running
bash scripts/recorder.sh stop       # Close; safely finish an active recording first
bash scripts/recorder.sh restart    # Stop, build, and open again
bash scripts/recorder.sh logs       # Read recent startup/finalization messages
```

Run `git pull --rebase origin tomas-dvs-rgb` separately when you want to fetch branch changes; the launcher never edits Git files. `restart` closes the current app and stops any active recording before rebuilding, so use it between sessions. `stop` asks the GUI to finish the selected files and report, waits for the process to exit, and leaves it running with an error message if finalization takes longer than 120 seconds. Do not unplug the SSD until the process has stopped. The launcher itself exits after opening the app; no VNC session or additional recording service is left running. Its status and log live under `~/.local/state/dvs-rgb-recorder/`.

### Remote recording over SSH without a desktop

Build as above and choose an existing output directory on the mounted SSD. Check it with `findmnt -T /path/to/ssd/recordings` before recording so you do not accidentally write to the SD card. The headless mode reads the selected recording sources, contrast, RGB serial, and monitoring selections last applied in the GUI for the same Linux user. Its `--output` argument is required and overrides the saved directory for that run.

```bash
cd ~/Desktop/DVS-RGB-Recording-System
./build/dvxplorer_recorder --headless --output /path/to/ssd/recordings
```

It waits for the selected camera sources, then starts recording and prints status and any enabled monitoring in the terminal. It does not open a window or construct either live preview. Press **Ctrl+C once** to stop; wait until `Saved ...` appears before shutting down or unplugging the SSD. A start error or interrupted recording exits with a nonzero status.

For a recording that must survive an SSH disconnect, launch the command inside `tmux new -s birds-record`; detach with **Ctrl+B, D** and later run `tmux attach -t birds-record` to return and stop with Ctrl+C. You can inspect `monitor.csv` and `report.md` in the session folder over SSH while the data files stay on the Pi. Screen sharing is unnecessary and has its own CPU and network overhead. Headless mode still uses the required camera and writer threads; it does not dedicate or pin a CPU core.

### Start the Pi-screen preview and recording from the PC

If you want to keep both previews on the Pi touchscreen, use `--autostart` instead. It launches the **normal GUI on the existing Pi desktop** and starts recording as soon as the DVXplorer is ready. First check the graphical session's display variables in a terminal **on the Pi desktop**:

```bash
printf 'DISPLAY=%s WAYLAND_DISPLAY=%s XDG_RUNTIME_DIR=%s\n' "$DISPLAY" "$WAYLAND_DISPLAY" "$XDG_RUNTIME_DIR"
```

Connect by SSH as the same `birds` user while that desktop is logged in. Set the three variables to the values shown on the Pi (for example, `XDG_RUNTIME_DIR=/run/user/1000`, `WAYLAND_DISPLAY=wayland-1`; `DISPLAY` is usually also set). If `WAYLAND_DISPLAY` is set, select Qt's Wayland backend. Otherwise use the desktop's `DISPLAY` value with `QT_QPA_PLATFORM=xcb`. Then:

```bash
cd ~/Desktop/DVS-RGB-Recording-System
./build/dvxplorer_recorder --autostart
```

The preview remains on the Pi screen, and the recording uses the settings last applied in the GUI, including the SSD output directory and monitoring choices. **Ctrl+C in that SSH terminal** requests a clean stop; wait for `Saved ...` before disconnecting storage. The Pi's Stop button also works. Use `tmux` if you need to reattach after an SSH disconnect. SSH only carries text status, so it adds no remote-display encoding load. The local preview still consumes its usual processing time. Do not open another recorder instance while one already owns the cameras.

The RGB raw file is tightly packed BayerRG8: each frame has exactly `width × height` bytes with no per-frame header. Use `byte_offset` and `bytes` in the CSV to read a frame, then demosaic BayerRG8 in analysis. The JSON reports resolution, serial, frame count and errors. At full 2048 × 1536 and 56 fps, RGB alone produces about **168 MiB/s** of raw image data (plus DV events). Check the combined SSD throughput and RGB gap/queue-overflow counts. Zero frame-ID gaps cannot prove the sensor itself never missed a frame.

An RGB writer queue overflow interrupts the recording and means its writer fell behind camera intake; it does not by itself prove that the storage device is the only bottleneck. Check the report's output device, queue high-water mark, and the monitoring CSV. An interrupted session saves a monitoring sample at failure before draining the RGB queue, so even a short failed recording includes its available measurements. A 16-frame queue at full resolution holds about 48 MiB; enlarging it only delays an overload and uses more RAM.

### If the Daheng preview is unavailable

The app reports whether Galaxy enumerated zero devices, found a different model or serial, or detected the intended camera but could not open it. You can read the full status in the RGB panel or with `bash scripts/recorder.sh logs`. Discovery retries every 10 seconds on a separate task so a one-second Galaxy enumeration timeout does not stall the DVXplorer capture loop.

With the app stopped, run `lsusb` and `lsusb -t` on the Pi. Confirm that the Daheng camera is physically listed and attached over USB 3 (`5000M`) through a blue port or a suitable powered USB 3 hub. The Galaxy SDK installer says to unplug and reconnect USB3 cameras after installation; do that if the app reports zero devices. If USB lists the camera but Galaxy still finds none, inspect the SDK's udev permissions for the `birds` user. If the app detects the exact model and serial but cannot open it, close GalaxyView or any other application that has the camera open and check the reported Galaxy status. A nonmatching serial entered in Settings also prevents selection. Keep the full status text when reporting the problem; "not found" alone cannot distinguish these cases.

### Verify the Daheng Line2 wire without recording

The Galaxy feature name `Line2` selects the camera's GPIO output independently of connector pin numbering. The Daheng MER2/ME2P manual labels it **pin 5** and GPIO GND **pin 2** in the **back view of the camera receptacle**; a view into the cable's mating plug is mirrored. The manual's core colors are orange for pin 5 and blue for pin 2, but confirm the mapping for the particular cable in use. Never identify a contact solely by viewing a diagram from the opposite side.

With power off, verify that the resistor's camera-side test point actually goes to Line2/pin 5, and that the scope ground test point goes to GPIO GND/pin 2. For the bench circuit use a 5 V supply through a 1 kΩ resistor to the Line2 test point, with its 0 V connected to GPIO GND. Scope the **resistor's camera side** relative to that 0 V; the 5 V supply side will stay flat. Stop the recorder first so the test program can open the camera exclusively:

```bash
cd ~/Desktop/DVS-RGB-Recording-System
bash scripts/recorder.sh stop
bash scripts/recorder.sh build
./build/daheng_line2_test FDS25090548
```

Replace the example serial with the camera's actual serial, or omit it if only one MER2-302-56U3C is attached. The utility sets Line2 to `Output`, selects `UserOutput0` and alternates its value every 500 ms for 10 seconds. It does **not** acquire frames or create recordings. Use DC coupling and a roughly 500 ms/div scope time base. A 1 Hz waveform at the accessible Line2 junction confirms the software can switch the GPIO and that this wire reaches it; a flat trace means to check the actual wire/connector mapping, 5 V pull-up and ground before diagnosing `ExposureActive`. If the 1 Hz test succeeds but RGB preview produces no exposure pulses, check that RGB frames update and that the fixed exposure and frame rate settings have been applied. The recorder restores `ExposureActive` when it next opens the camera.

### Paired-camera exposure-marker test

With power removed, wire Daheng **Line2 GPIO (pin 5)** to DVXplorer **SIGNAL_IN** and to a regulated **5 V through a 1 kΩ pull-up resistor**. Wire Daheng **GPIO GND (pin 2)** to the supply 0 V and DVXplorer **GND_IN**; supply that same 5 V to DVXplorer **VDD_IN**, and connect **CLOCK_IN** to **VDD_IN** if no clock signal is used. Confirm the Hirose connector orientation and actual wire continuity against both camera manuals before powering on. Connect to the DVXplorer **INPUT SYNC** connector, never its output connector. Line2 is a configurable GPIO output and is not optically isolated; the shared ground is required. The Daheng manual specifies a 5 V, 1 kΩ pull-up example for Line2 output (about 4.8 mA when low). Pin 8/7 (Line1) is not driven by this configuration.

With the two cameras connected, select **both** sources, apply Standard fixed 1,000 µs exposure, and leave the app idle. The Daheng acquisition runs even with the event image selected, so you can probe the voltage between DVXplorer `SIGNAL_IN` and `GND_IN` on an oscilloscope without starting a recording. Expect an active-low pulse for each RGB exposure: the falling edge begins the exposure and the rising edge ends it. Check that both **Preview trigger edges** counters rise at approximately the frame rate. The idle counts only verify observed edges and are not saved. Then record a short static scene with Standard 1,000 µs exposure. The software programs `ExposureActive` on Daheng Line1: a falling edge marks exposure start and a rising edge marks exposure end with this circuit. Examine `report.md`, `rgb.exposures.csv`, `rgb.frames.csv`, and the AEDAT4 trigger stream. Zero complete windows means the synchronization has **not** been demonstrated; check the circuit, camera line configuration and input detector. Check the frame IDs and edge anomalies across a longer movement recording before using window order to associate exposures with images. Frame boundaries at start/stop can account for a small count difference. The CSV uses `window_index,start_dvx_us,end_dvx_us,duration_us`; these are **DVXplorer** timestamps, directly comparable with event timestamps. The RGB frame CSV's native camera ticks have another clock and cannot be directly subtracted from them.

UltraShort exposures need a separate hardware check. The Daheng Line2 GPIO output has rise/fall delays (specified under 20 µs), and DVXplorer's stated temporal resolution is 200 µs. Very short pulses may be missed, and two valid edges can carry the same DVX timestamp, giving a reported `duration_us` of zero. A zero-width timestamp window is not a zero physical exposure. Verify the electrical waveform at the DVX input with suitable test equipment before relying on UltraShort start/end markers.

## Recording diagnostics

The Settings page has independent monitoring options, changeable only between recordings:

| Option | Live display and `monitor.csv` fields |
| --- | --- |
| Performance | Received event and trigger rates, the highest 10 ms camera-timestamp event rate in each monitoring interval, application CPU use normalized to all online cores (100% means the entire Pi CPU capacity), recorder worker CPU use normalized to one core, whole-system CPU usage, application RAM, CPU frequency, and the longest interval between capture-loop starts. Event counts on screen use commas every three digits. |
| Temperature | Pi SoC temperature from `/sys/class/thermal/thermal_zone0/temp`. A blank CSV value or “unavailable” means that path could not be read. Treat it as a trend indicator; Raspberry Pi recommends `vcgencmd measure_temp` for an accurate instantaneous reading. |
| Storage | AEDAT4 file growth, process write rate from `/proc/self/io`, block-device write rate, busy time, mean completed-write latency, and sampled I/O requests in flight from Linux sysfs, longest and total writer-call time, relative capture lag, writer finalization time, free filesystem space, system-wide dirty and writeback memory, and system-wide I/O pressure `some avg10`. The recording JSON identifies the filesystem’s block device when Linux exposes it, such as `mmcblk0p2` or `nvme0n1p1`. |
| Power (enabled by default) | Pi 5 V input voltage, configured USB/fan current limit, below-4.8 V samples, active and historical undervoltage/throttling flags, and USB device removal count. A background worker also prints timestamped readings to the launcher’s local `app.log` once per second during recording. |
| Waveshare UPS HAT (B) battery readings | Optional I2C measurements of battery bus voltage, signed battery current/power (negative = discharge) and a rough voltage-based battery level estimate. Enable only for this HAT model. |

Performance, temperature and storage are sampled approximately once per second by the existing recording worker. Power monitoring uses a small background thread so firmware commands and I2C access do not delay capture; no thread is pinned to a core. The CSV includes the age of the latest power sample. A short voltage transient can be missed; historical flags refer to the current boot, not only the recording. Counts are USB device removals across the host, not proof of undervoltage. An unavailable or failed sensor/feed leaves blank CSV fields. RGB acquisition and file writing have dedicated threads because frame transfers and SSD writes must not stall the recording loop. The OS schedules these threads on available cores. If any monitoring option is enabled, the app saves `monitor.csv` in the session folder, and `session.json` records the selected sources and options, storage device, final file size when applicable, and any monitoring-file error. A CSV error does not stop recording.

### Battery-powered recordings (Raspberry Pi 5)

For a regulated 5 V, 5 A pogo-pin supply, enable the board's higher USB current allowance by adding `usb_max_current_enable=1` under `[all]` in `/boot/firmware/config.txt`, then reboot. This raises the shared USB/fan budget from 600 mA to 1600 mA; it does not increase the actual capacity of the power source. See [Raspberry Pi's USB PD documentation](https://pip-assets.raspberrypi.com/categories/685-app-notes-guides-whitepapers/documents/RP-009856-WP-1-USB%20Power%20delivery%20on%20Raspberry%20Pi%205.pdf).

For the Waveshare UPS HAT (B), enable I2C using `sudo raspi-config` → Interface Options → I2C, reboot, and enable its battery checkbox in the recorder. The sensor is on I2C bus 1 at 0x42, with a 0.1-ohm shunt (see the [Waveshare HAT (B) documentation](https://www.waveshare.com/wiki/UPS_HAT_(B))). The recorder only reads its registers; leave the checkbox off for other hardware. The recording user must have access to `/dev/i2c-1` (normally membership in the `i2c` group). If battery data are unavailable, check the HAT's SDA/SCL connections, I2C access, and whether another driver owns the sensor. The battery current is not the 5 V output current. Near the sensor's measurement limit, current and power may be unavailable. The estimated battery percentage uses a simple 6.0–8.4 V range and is not a calibrated state of charge.

Power readings are saved in `monitor.csv` and summarized in `report.md`. Independently, the launcher redirects the background worker's power messages to the SD card's local app log (assuming the usual state-directory location), so these remain accessible during an SSD failure while the Pi stays alive:

```bash
tail -f ~/.local/state/dvs-rgb-recorder/app.log
```

Look for supply voltage below 4.8 V, undervoltage or throttle flags, and USB removal lines. A complete power loss may still lose buffered log data or prevent report finalization.

After **every recording**, the app also saves a human-readable `report.md` in that folder. It identifies the selected sources and session outcome, and includes available event totals, peak intake and file size, RGB frame diagnostics, and (when monitoring was enabled) a minimum/mean/maximum table for sampled numeric metrics in the CSV. The **peak event-intake interval** section selects the one-second monitoring sample with the highest recorded event rate when events are enabled. The CSV remains the complete time series with individual sample times. Report generation happens after capture stops on the existing worker; a report error is shown in the app and recorded in JSON. Abrupt power loss or process termination cannot produce a final report.

The **Saved** message and JSON include the peak number of recorded events in any one-second camera-timestamp bin. The JSON and report also include the maximum count in a 10 ms camera-timestamp bin. Both counts are measured while recording even if monitoring is off. The live event-rate display instead divides events received since the last monitoring sample by its actual elapsed time. The report identifies the DVXplorer's negotiated USB speed and sysfs port when the camera serial matches the connected USB device; this is a link rating (normally 480 or 5000 Mb/s), not a measured transfer rate.

The live labels mean:

| Label | What it measures |
| --- | --- |
| App RAM (formerly RSS) | Physical RAM pages resident for this recorder process, in MiB. |
| AEDAT file growth | Change in the visible `.aedat4` file size per elapsed second. The writer or Linux may buffer data, so it is not the SD card's actual physical write speed. |
| SD/SSD writes | Completed sector writes per elapsed second on the block device containing the output folder; it includes other applications writing to that partition. It can be unavailable on non-block filesystems. |
| Longest gap between capture checks (formerly loop max) | Largest time between starts of successive capture-loop passes during the last sampling interval, including time spent writing and rendering the preview. It is not an event-loss count. |
| Slowest AEDAT write (formerly writer max) | Longest individual AEDAT writer call for one event batch or trigger batch during the interval. It includes encoding and buffering and does not mean the data was physically flushed to storage. |
| Relative capture lag | Additional delay in receiving the newest camera timestamp relative to the first recorded event batch. It can increase while the worker is blocked, but is not an absolute camera-to-host latency measurement. A camera timestamp reset restarts the baseline. |
| Worst lag this interval | Highest relative capture lag observed in an event batch since the last monitoring sample. Unlike the latest-lag sample, it retains a short spike; the report also counts separate excursions crossing 50 ms. Neither number proves that events were lost. |
| Peak 10 ms intake | The most received events in a fixed 10 ms camera-timestamp bin during the monitoring interval, multiplied by 100 to display events/s. It exposes bursts hidden by one-second averages. The report also records the highest 10 ms bin for the entire session. |
| Recorder worker CPU | CPU consumed by the single thread that reads DVXplorer batches and writes AEDAT4, as a percentage of one core. Near 100% can reveal a bottleneck hidden by the all-core app CPU percentage. |
| Device write latency / I/O in flight | Linux block statistics for the output device: mean time per completed device write during the interval and pending device I/O at sample time. They include other processes and do not measure one AEDAT4 write call. |
| RGB writer queue | Current frames waiting for the RGB writer, and the highest occupancy reached in this recording. The 16-frame limit interrupts capture when full; a rising high-water mark gives earlier warning. |

**Lost events:** The app shows `unavailable` for accumulated lost events and lost events per second, and leaves the CSV numeric fields empty (`loss_count_status=unavailable`). A displayed zero would incorrectly imply proof of no loss. The DVXplorer has a device-side USB-buffer drop counter, but the public camera interface used by this recorder does not expose a complete event-loss count. Host queues can also drop packets, and sensor-side losses cannot always be counted. The JSON sets `event_loss_count_available=false`. Negotiated USB speed, short-window intake, and lag episodes are diagnostic indicators, not loss counters. Treat write stalls and growing relative capture lag as warning signs, not as a measured number of missing events. [iniVation describes the distinct loss locations](https://docs.inivation.com/help/faq.html#can-events-be-lost) and [the DVXplorer API lists its device counters](https://dv-processing.inivation.com/master/api.html).

To compare SD card and SSD, collect several minutes of recordings with comparable real movement, contrast settings, and RGB selection on each output device. Compare the 10 ms and one-second event peaks, relative lag episodes, RGB queue high-water mark, file growth, process writes, and block-device write rate. Look for writer-call spikes, capture-loop delays, rising device latency, growing dirty data, I/O pressure, declining free space, and temperature alongside CPU frequency. Repeat the movement with the DVXplorer on a blue USB 3 port and a black USB 2 port; compare the negotiated speed and the event/lag diagnostics. Linux can buffer writes in RAM; the process write count includes other files, block-device counters include other processes on that filesystem, and dirty memory and I/O pressure cover the whole system. These readings help locate a bottleneck but cannot alone prove zero sensor event loss.

## Verification status

The implementation follows the [DVXplorer settings and trigger APIs](https://dv-processing.inivation.com/master/reading_data.html), [AEDAT4 writer API](https://dv-processing.inivation.com/master/writing_data.html) and the supplied Daheng Galaxy ARM64 headers/examples. This environment has no cameras, Qt development files or dv-processing C++ headers. The RGB translation unit was syntax-checked against the supplied SDK; a full app build, USB throughput, frame decoding, trigger capture, touch layout and long-duration storage tests must be run on the Pi. First check a short record/stop/playback cycle, RGB raw offsets and DV event counts; then inspect RGB gaps/queue overflows, I/O stalls, Pi temperature and relative DV capture lag in a longer simultaneous load.

## Offline RGB/exposure event images (desktop)

Copy a **paired** session folder from the Pi to the computer. The standalone
Python script consumes its original recordings without changing them. On the
desktop, install the dependencies (Python 3.11 is supported):

```powershell
python -m pip install aedat numpy opencv-python matplotlib
```

Choose the zero-based **frame_index** values from the RGB frame CSV:

```powershell
python scripts/accumulate_polarities.py "D:\recordings\my-session" --frames 0 25 100 --show
```

Omit **--show** to export without opening figure windows. Each selected pair
produces a native-resolution RGB PNG, a native-resolution event PNG and a
300 dpi side-by-side comparison PNG in **polarity_accumulations/** inside the
session folder (or use **--output** to choose a different directory). The
**selected_frames.csv** export records the source IDs, exposure bounds in
DVXplorer microseconds, total ON/OFF events and pairing assumption.

The script uses events in the half-open interval **[start_dvx_us, end_dvx_us)**,
not a fixed preview interval or the time between RGB frames. Positive/ON
events use cyan-blue (30, 205, 255), negative/OFF events use pink-red
(255, 100, 160), and pixels without events are black. At a pixel with multiple
events, the latest event determines the displayed colour, matching the Pi
preview without its optional noise filter. This is a polarity visualization,
not a signed count image. RGB is demosaiced from the saved BayerRG8 bytes and
uses the recorded preview gamma and white balance; use **--linear-rgb** to
omit those display corrections. The event image is reflected left-to-right by
default to compensate for the observed mirror orientation of the beam-splitter
rig. Use **--event-flip none** for native sensor orientation, **vertical** for
top-to-bottom, or **both** for both axes. No calibration or resampling is applied.

**Frame association:** the RGB camera and DVXplorer do not share an internal
timestamp clock. The RGB index starts at zero while the exposure index starts
at one. By default the script assumes order-based correspondence
(frame_index + 1 = window_index) only when counts agree, frame IDs are
consecutive and synchronization anomaly counters are clear. Even then,
matching counts do not prove association; verify the trigger/frame alignment
before using these figures as synchronized results. If there is a known
constant start-of-recording offset, set **--window-offset N** (window_index =
frame_index + 1 + N). If gaps or edge errors occurred, supply individually
verified correspondences:

```powershell
python scripts/accumulate_polarities.py "D:\recordings\my-session" --pair 25:27 100:103
```

Zero-duration exposure windows are rejected because the timestamp resolution
does not determine a usable event interval. No spatial calibration is implied
by the comparison. Run the synthetic tests with
**python -m unittest discover -s tests -p test_accumulate_polarities.py**.

### Convert an RGB raw recording to MP4

With FFmpeg installed and available on the desktop PATH, run:

```powershell
python scripts/raw_to_mp4.py "D:\recordings\my-session\rgb.raw" --resolution 2048x1536 --fps 56
```

By default, the script saves **rgb.mp4** next to **rgb.raw**. Use **--output**
to choose another MP4 path, **--crf** to adjust compression quality (18 by
default), and **--overwrite** to replace an existing output. Use the actual
recorded resolution and frame rate. The video assumes constant frame spacing,
and applies display gamma correction (2.2 by default) using FFmpeg. Use **--gamma 1.0** to disable it or choose another value. This approximates the Pi preview brightness without its white balance correction. The raw recording remains unchanged.

For lossless encoding of the demosaiced RGB frames:

```powershell
python scripts/raw_to_mp4.py "D:\recordings\my-session\rgb.raw" --resolution 2048x1536 --fps 56 --lossless --gamma 2.2 --output "D:\recordings\my-session\rgb_lossless.mp4"
```

This uses libx264rgb with CRF 0 and full RGB colour resolution (no YUV 4:2:0
subsampling). Gamma is applied directly to RGB; **--gamma 1.0** preserves the
linear demosaiced values. Lossless refers to encoding the resulting RGB
frames, not to recovering the original Bayer samples. Expect much larger
files and reduced hardware/player compatibility; VLC or FFplay can be used
for playback. Keep **rgb.raw** as the scientific source.

### Paired capture boundary verification

Before starting the Daheng stream, the application now opens the exposure
CSV and waits for 100 ms without queued DVXplorer triggers (with a one-second
startup limit). Pending pre-acquisition trigger packets are discarded and
counted in the session report. At a normal stop, the capture thread requests
Daheng AcquisitionStop, continues retrieving in-flight frames until the
RGB queue is quiet, and then lets the writer finish. The DVXplorer continues
recording during this process and briefly afterward to retain late event
and trigger packets.

On the Pi, rebuild and record several short paired sessions (including
immediate stop, repeated start/stop, and long exposure). Check:

- **rgb_acquisition_stop_succeeded** and **rgb_shutdown_drain_completed**
  are true.
- **rgb_shutdown_frames_received** counts frames enqueued during the final
  drain; **discarded_preview_triggers** counts discarded trigger records.
- RGB frame IDs are contiguous, exposure windows have normal spacing, and
  recorded RGB frame and complete exposure-window counts agree.
- Neither camera reports errors; no incomplete frame, queue overflow,
  unmatched/repeated edge, or unexpectedly open window is reported.

The bounded quiet windows mitigate queued records but cannot prove frame-to-
exposure association. Validate with the physical LED/trigger experiment.
Galaxy AcquisitionStop followed by buffered GXGetImage retrieval must be
confirmed against the installed SDK and actual Daheng camera.
