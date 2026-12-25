# cmusic — Color Music daemon

`cmusicd` is a "color music" light controller for the Raspberry Pi. It reads a live
audio stream, splits it into frequency bands with an FFT, maps every band to a color
by frequency and loudness, and drives a strip of WS2801 RGB LEDs over SPI.
On a development PC (no LED hardware) the same pipeline writes the colors into
HTML tables, so the output can be inspected in a browser.

## Functionality

- **Audio input** — 44100 Hz, captured directly from an ALSA device (default
  `hw:CARD=CODEC,DEV=0`, Behringer UCA202) as S16_LE mono or stereo (averaged to mono).
  Overruns are recovered, and a lost device (USB unplug, not yet present at boot) is
  reopened once per second. Alternatively mono 32‑bit float little‑endian samples are read
  from `stdin` (`--stdin`, piped from `arecord`) or from a raw file (`--file`).
- **Spectrum analysis** — every 40 ms chunk (1764 samples) is transformed with FFTW
  (`fftw_plan_dft_r2c_1d`). Power of each coefficient is computed in dB
  (`10·log10(re² + im²)`) and the maximum of 4 neighbouring coefficients
  (25 Hz each) forms one 100 Hz measurement interval → 220 intervals for 0–22 kHz.
- **Color mapping** — each interval is assigned to one of 14 frequency bands
  (`col_intervals` in `colors.h`: ≤200 Hz, ≤300 Hz … ≤9 kHz, ≤22 kHz). Each band has
  two colors: a dimmer one for power below half of the average level and a brighter one
  above it. Silent intervals are black.
- **Outputs (consumers)**
  - **WS2801 LED strip** (63 LEDs, SPI at 2 MHz, real hardware only). The 220
    intervals are reduced to 63 values (loudest value per group, weak values dropped).
  - **HTML debug output** — two tables, one with all 220 intervals and one with the
    63 LED values, written to `<data_dir>/colormusic_<items>_<part>.html` (200 rows per file,
    up to 10 rotating files).
  - **Screen** (`--screen`, needs SDL2) — spectrum bars at 1024x600: a window on a
    desktop, full screen through KMSDRM on a text console (Raspberry Pi). See *Screen output*.
- **Effects** — frame skipping (`--loop_skip`) to slow down LED changes, two LED
  palettes (`--palidx`), and a rotating shift of the LED picture (`--shift`).

## Usage

```
cmusicd [--device alsa_device] [--channels 1|2] [--stdin] [--file input_file.raw]
        [--loop_skip n] [--html] [--data_dir path] [--record [file.raw]]
        [--screen] [--screen_skip n] [--screen_color RRGGBB|palette]
        [--screen_range full|bass|voice|speech|middle|high] [--version]
        [--palidx n] [--shift n] [--help]
```

| Option | Range | Default | Meaning |
|---|---|---|---|
| `--device` | ALSA name | `hw:CARD=CODEC,DEV=0` | ALSA capture device. Use the card name, not the number: numbers change between boots |
| `--channels` | 1–2 | 2 | ALSA capture channels; 2 = stereo averaged to mono |
| `--stdin` | — | off | Read raw FLOAT_LE mono samples from stdin instead of ALSA |
| `--file` | path | — | Read raw FLOAT_LE mono samples from a file instead of ALSA (played back in real time) |
| `--loop_skip` | 0–6 | 3 | Number of frames skipped between two outputs |
| `--data_dir` | path | `./data/` | Folder for output files (HTML); created if missing |
| `--record` | path (optional) | off | Save the received samples as raw FLOAT_LE mono (replay with `--file`). No name: `rec_YYYYmmdd_HHMMSS.raw`; a relative name goes into `--data_dir` |
| `--screen` | — | off | Spectrum bars on the screen (SDL2) |
| `--screen_skip` | 0–6 | 0 | Frames skipped between two screen updates (independent of `--loop_skip`) |
| `--screen_color` | `RRGGBB` or `palette` | `38C8EE` | Bar color (`#` or `0x` prefix allowed); `palette` — color by frequency (HTML palette) |
| `--screen_range` | name or 1–6 | `full` | Frequency interval shown at start; keys switch it on the fly (see *Screen output*) |
| `--version` | — | — | Print the version and the git commit of the build, then exit |
| `--html` | — | off | Also write HTML output on real hardware (always on for PC builds) |
| `--palidx` | 0–1 | 0 | LED palette: 0 — full color, 1 — pure R/G/B |
| `--shift` | 1–6 | 0 | Rotate the LED picture by n positions more on every frame |

Live input from the UCA202 line‑in (default):

```
./build/cmusicd
```

The receiver logs a heartbeat once per minute: chunks processed, overruns and device reopens.

Only one instance may capture from ALSA: the daemon takes an exclusive `flock()` on
`/run/lock/cmusicd.lock` (it contains the owner's PID). A second instance exits with
"Another cmusicd is already running (PID n)". The kernel releases the lock when the process
ends, also after a crash or `kill -9`. `--file` and `--stdin` runs take no lock.

Record a session and replay it later (about 10.6 MB per minute):

```
./build/cmusicd --record session1.raw        # writes ./data/session1.raw
./build/cmusicd --file data/session1.raw     # same signal, played back in real time
```

The recorder writes on its own thread, so a slow disk (SD card) never stalls the capture.
If the disk cannot keep up for 10 s, chunks are dropped and counted. On a write error
(for example, the disk is full) the recording stops and the capture goes on. The heartbeat
and the final log line show the recorded and dropped chunks.

From the command line (`run_cmusic.sh`, foreground, Ctrl‑C to stop):

```
./run_cmusic.sh                          # options from /etc/default/cmusicd, as the service
./run_cmusic.sh --screen --screen_skip 1 # these options instead
./run_cmusic.sh --keep-service-stopped   # do not start the service again afterwards
```

The script runs `./build/cmusicd` from the project folder. If the `cmusicd` service is
running, it stops it first (only one instance can capture; asks for the sudo password) and
starts it again when the run ends. It checks that `/var/log/pi-robot` is writable and
warns about devices the user cannot open (sound card, screen, keyboard, LED strip).

Legacy pipeline (`run_record.sh`):

```
arecord --file-type raw --channels=1 --rate=44100 --format=FLOAT_LE -D pulse --buffer-size=50 | ./build/cmusicd --stdin
```

Signals `SIGINT` (Ctrl‑C), `SIGTERM` and `SIGQUIT` stop the daemon cleanly.
The log is written to `/var/log/pi-robot/cmusic_log_<date>`; the folder must exist and
be writable.

## Screen output

`--screen` draws the spectrum with SDL2. It does not use the LED data: the screen gets the
raw samples (`Consumer::samples()`) and runs its own FFT with a Hann window, in dBFS,
without the 0 dB threshold of the LED intervals, so quiet parts of the spectrum are visible
too. (The main FFT has no window: a loud bass tone leaks over the whole spectrum. That is
fine for the LEDs, but on the bars it shows as a raised floor.)

- **Intervals** — the screen shows one frequency interval (`screen_ranges.h`):

  | Key | Name | Range | FFT | Step per bar | Bars |
  |---|---|---|---|---|---|
  | 1 | `full` | 25 Hz – 20 kHz | 40 ms | 25 Hz and wider (log axis, see below) | 128 |
  | 2 | `bass` | 20 – 250 Hz | 160 ms | 6.25 Hz | 37 |
  | 3 | `voice` | 50 – 350 Hz | 160 ms | 6.25 Hz | 49 |
  | 4 | `speech` | 300 – 3400 Hz | 40 ms | 25 Hz | 125 |
  | 5 | `middle` | 250 Hz – 4 kHz | 40 ms | 25 Hz | 151 |
  | 6 | `high` | 4 – 20 kHz | 40 ms | 75 Hz | 214 |

  `voice` is the speaking pitch: men about 85–180 Hz, women 165–255 Hz, children up to
  330 Hz. `speech` is the telephone band (vowels and consonants).
  Narrow intervals need a finer step than 25 Hz, otherwise they get only 9–12 bars: they use
  an FFT over the last 4 chunks (160 ms, 7056 samples, 6.25 Hz). It still updates every
  40 ms, but reacts a little slower. All intervals but `full` have a linear axis with one FFT
  coefficient per bar, merged only above 256 bars (`high`: 3 coefficients per bar).
  The name, range and step are shown at the top left.
- **Switching** — keys `1`–`6` select an interval, `Right` / `Tab` the next one,
  `Left` / `Shift+Tab` the previous one. `--screen_range` selects the one shown at start.
  Digits are taken by the physical key, so they work with any keyboard layout, and on the
  key pad with Num Lock on or off. Other keys are logged (`range_key Key not used: ...`).
- **Bars (`full`)** — 128 bars from 25 Hz to 20 kHz at the FFT resolution of 25 Hz. The axis is split
  into sections, each with its own number of bars (`_sections` in `consumer_screen.h`):

  | Section | Bars | Bar width |
  |---|---|---|
  | 25 Hz – 1 kHz | 20 | 25 Hz up to 275 Hz, then 50–125 Hz |
  | 1 – 2.5 kHz | 37 | 25–75 Hz |
  | 2.5 – 8 kHz | 44 | 50–200 Hz |
  | 8 – 20 kHz | 27 | 275–675 Hz |

  Inside a section the bars are logarithmic, never narrower than one coefficient.
  The exact ranges are logged (`set_range ... Hz:`). A bar shows its loudest
  coefficient. The DC coefficient (0 Hz) is not shown. Bar positions are fractional, so the
  bars fill the width; a label that would touch its neighbour is left out (50 Hz).
- **Scale** — the full height is 60 dB. Its top follows loud parts at once and drops
  3 dB/s, never below −40 dBFS, so silence stays low.
- **Motion** — bars rise at once and fall at 1.5 heights/s; peak caps hold for 0.4 s.
  `--screen_skip n` updates the screen only every n+1 frames (25 fps at 0).
- **Axis** — `full`: grid lines and labels at 50, 100, 200, 500 Hz, 1, 2, 5, 10, 20 kHz;
  other intervals: a round step with at most 8 marks (for example every 50 Hz for `voice`).
- **Window** — with `DISPLAY` or `WAYLAND_DISPLAY` set: a 1024x600 resizable window;
  otherwise full screen (KMSDRM), drawn at 1024x600 and scaled to the screen mode.
  Closing the window, Esc or Q stop the daemon like Ctrl‑C.
- **Raspberry Pi** — needs the KMS driver (`dtoverlay=vc4-kms-v3d`, default on current
  Raspberry Pi OS); the user must be in the `video` and `render` groups.

## Service (systemd)

`install_service.sh` installs cmusicd as the systemd service `cmusicd`. Run it with `sudo`
from the account that should run the daemon, after the build:

```
sudo ./install_service.sh            # install and enable: starts at the next boot
sudo ./install_service.sh --start    # install, enable and start now
sudo ./install_service.sh --uninstall
./install_service.sh --dry-run       # print the unit and the options file only
```

- **Unit** — `/etc/systemd/system/cmusicd.service`, generated from `cmusicd.service.in`:
  `User` = the user who called sudo, `WorkingDirectory` = this folder (so `./data/` is here),
  `ExecStart` = `./build/cmusicd $CMUSIC_OPTS`.
- **Options** — `/etc/default/cmusicd`, `CMUSIC_OPTS="..."`. Created once (`--screen` if the
  binary has SDL2), never overwritten. After a change: `sudo systemctl restart cmusicd`.
- **Groups** — `audio` (ALSA), `video` and `render` (screen), `input` (keyboard on the
  screen), `gpio` and `spi` (WS2801) are
  added as `SupplementaryGroups`, only those that exist on the machine. No root is needed:
  the LED strip uses `/dev/gpiomem` and `/dev/spidev0.x`.
- **Restart** — `Restart=on-failure` after 3 s; a clean stop (`systemctl stop`, SIGTERM) is
  not restarted. After 5 failed starts in 2 minutes systemd gives up
  (`systemctl reset-failed cmusicd` to try again). A missing UCA202 is not a failure: the
  receiver keeps retrying.
- **Log** — the daemon log stays in `/var/log/pi-robot/` (`LogsDirectory` creates the folder
  and gives it to the service user); stdout/stderr go to the journal: `journalctl -u cmusicd -f`.
- **Priority** — `Nice=-5`, so capture is not delayed by other processes.
- **Manual runs** — while the service runs, a second ALSA instance stops at the
  single-instance lock: `sudo systemctl stop cmusicd` first.
- **Screen** — the service has no `DISPLAY`, so `--screen` goes full screen through KMSDRM.
  KMSDRM needs the display to be free: boot to the console, not to the desktop
  (`raspi-config` → System → Boot → Console).

### Control

| Where | How |
|---|---|
| Keyboard on the Pi | Esc or Q: stops cmusicd. A service stopped this way stays stopped (clean exit, no restart) until `sudo systemctl start cmusicd` or the next boot |
| SSH | `sudo systemctl stop`, `start`, `restart cmusicd`; `systemctl status cmusicd`; `journalctl -u cmusicd -f` |
| Command line run | Ctrl‑C, or Esc / Q on the screen |
| Screen interval | Keys 1–6, Left / Right, Tab (see *Screen output*) |
| Desktop window | Close the window, Esc or Q |

## Architecture

```
      ALSA / stdin / file
                 │  samples, 44.1 kHz
                 ▼
        ┌──────────────────┐   publish()   ┌──────────────┐  acquire()  ┌──────────────────────┐
        │ Receiver thread  │ ────────────► │  CMusicData  │ ──────────► │    Sender thread     │
        │ reads 1764-sample│               │ triple buffer│             │ FftProc: FFT → 220   │
        │ chunks (40 ms)   │               │ (mutex + cv) │             │ intervals (power,    │
        └──────────────────┘               └──────────────┘             │ frequency)           │
                                                                        └──────────┬───────────┘
                                                      Consumer::process() (non-blocking,
                                                      frame dropped if consumer is busy)
                                    ┌───────────────────────────┼───────────────────────────┐
                                    ▼                           ▼                           ▼
                           ┌────────────────┐          ┌────────────────┐          ┌────────────────┐
                           │ CmrWS2801      │          │ CmrHtml (220)  │          │ CmrHtml (63)   │
                           │ thread → SPI → │          │ thread → HTML  │          │ thread → HTML  │
                           │ 63 LEDs        │          │ file           │          │ file           │
                           └────────────────┘          └────────────────┘          └────────────────┘
```

### Threads and data flow

1. **Receiver** (`receiver.h`) reads exactly 1764 samples per chunk into the write
   buffer and publishes it. With ALSA (`alsa_source.h`) the device is opened non‑blocking
   (period 441 frames = 10 ms, buffer 8 periods = 80 ms) and polled with a 200 ms timeout,
   so a stop request is noticed quickly. A chunk interrupted by an overrun or device loss
   is discarded and filled again. On stdin it waits for input; when reading from a file
   it sleeps to emulate real‑time pacing.
2. **CMusicData** (`cmusicdata.h`) is a triple buffer: the Receiver owns the write
   buffer, the Sender owns the read buffer, the third holds the newest chunk. Buffers are
   swapped under a mutex, so neither side ever touches a buffer in use by the other. If the
   Sender falls behind, older chunks are dropped and the newest is processed.
3. **Sender** (`sender.h`) waits for a new chunk, runs `FftProc::process()`, then hands the
   result to every consumer.
4. **Consumers** (`consumer.h` and subclasses) each run their own thread. `process()`
   is called from the Sender thread: it skips frames per `--loop_skip`, reduces the data to
   the consumer's item count, assigns colors, sets the `_busy` flag under the lock and
   wakes the consumer thread, which performs the slow output (SPI write or file write).
   While a consumer is busy, new frames for it are ignored, so a slow output never blocks
   the analysis.

### Source files

| File | Content |
|---|---|
| `main.cpp` | Command line parsing, logger setup, signal handlers, start/stop |
| `colormusic.h` | `ColorMusic` — creates shared data, Receiver, Sender and the consumers |
| `receiver.h` | `InputSettings`, `Receiver` — reads chunks from ALSA, stdin or file |
| `single_instance.h` | `SingleInstance` — exclusive lock file, one ALSA capturing instance |
| `recorder.h` | `Recorder` — writes received chunks to a raw file on its own thread |
| `alsa_source.h` | `AlsaSource` — ALSA capture, S16 → float mono, overrun recovery, reopen on device loss |
| `cmusicdata.h` | `CMusicData` — triple buffer between Receiver and Sender |
| `sender.h` | `Sender` — runs the FFT and dispatches results to consumers |
| `fft_processor.h` | `FftProc` — FFTW wrapper and stream constants (rate, chunk size, intervals) |
| `consumer.h` | `ConsumerSettings` and `Consumer` base class: frame skipping, data reduction, color mapping, shift |
| `consumer_ws2801.h` | `CmrWS2801` — WS2801 LED strip output over SPI (GPIO 18/19 as CE1/CE0) |
| `consumer_screen.h` | `CmrScreen` — spectrum bars on the screen (SDL2), own FFT, interval switching |
| `screen_ranges.h` | Screen frequency intervals (name, range, FFT length) |
| `consumer_html.h` | `CmrHtml` — HTML table output for debugging |
| `colors.h` | Frequency bands and color palettes (HTML, LED, LED R/G/B only) |
| `colormusic_hw.h` | GPIO provider type alias |
| `version.h.in` | Version, git commit and `is_real_hardware()` flag, generated by CMake |
| `RELEASE.md` | Versioning rules, release steps, release notes |
| `tests/stream-info` | `srm_info` — prints the stream parameters |
| `tests/test-palette` | `test_pal` — renders the HTML palette to `test_palette.html` |
| `test/*.raw, *.wav` | Sine test signals (50 Hz – 19.9 kHz, 1 s) |
| `gen_sign.sh` | Generates a sine test signal with `signalgen` |
| `run_record.sh` | Live capture with `arecord` piped into `cmusicd` |
| `cmusicd.service.in` | systemd unit template |
| `install_service.sh` | Installs, enables or removes the `cmusicd` service |
| `run_cmusic.sh` | Runs cmusicd in the foreground; stops and restarts the service around the run |

### Key constants (`fft_processor.h`)

| Constant | Value |
|---|---|
| Sample rate | 44100 Hz |
| Chunk interval | 40 ms (25 frames/s) |
| Chunk size | 1764 samples |
| Frequency per FFT coefficient | 25 Hz |
| Measurement interval | 100 Hz (4 coefficients) |
| Number of intervals | 220 (0–22 kHz) |

## Build

Dependencies:

- [pi-robot](../../pi-robot) built in `../../pi-robot/build` — `libpi-utils` (threads,
  logger) and `libpi-library` (GPIO, SPI).
- FFTW 3 (double precision). CMake first looks in `FFTW_HOME` (default `fftw-3.3.11/`;
  either a source build tree after `./configure && make`, or an install prefix with
  `include/` and `lib/`), then in the system folders (`libfftw3-dev`, `/usr/local`).
  A candidate is used only if a test program links against it, so a library built for
  another architecture is skipped. Override with `-DFFTW_HOME=<path>`.
- `fmt` (x86_64 only), `curl`, `crypt`, `pthread`, `dl`, `asound` (`libasound2-dev`).
- SDL2 (`libsdl2-dev`), optional: without it the daemon is built without `--screen`.

```
cmake -Bbuild -H.
make -Cbuild
```

The build is treated as real hardware (`REAL_HARDWARE=1`, WS2801 output) when the
user is `pi` or `-DREAL_HARDWARE=1` is given; otherwise the HTML consumers are used.

## Planned

- **Screen: own intervals** — intervals given on the command line, for example
  `--screen_ranges "guitar:80-1200,..."`, next to the built-in ones.
- **Screen: touch control** — many 1024x600 HDMI panels have a USB touch panel; SDL
  delivers touches as events next to the keyboard, so cmusicd can be controlled without a
  keyboard or SSH. Ideas: a swipe switches the interval, a long press stops cmusicd, a tap
  switches the bar color mode. The service already has the `input` group needed for the touch device.
- **Hardware buttons** — the main control in real use (keys reach the screen only from a
  keyboard on the Pi, not from an SSH terminal). A few push buttons on free GPIO pins, read
  with the pi-robot GPIO library already used for the LED strip (the service has the `gpio`
  group). Ideas: a short press switches to the next interval, a long press stops cmusicd;
  more buttons for the previous interval or the bar color mode. To decide: pins (not 18/19
  used by WS2801 SPI), pull-ups and debouncing.
