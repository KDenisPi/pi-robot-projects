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
- **Effects** — frame skipping (`--loop_skip`) to slow down LED changes, two LED
  palettes (`--palidx`), and a rotating shift of the LED picture (`--shift`).

## Usage

```
cmusicd [--device alsa_device] [--channels 1|2] [--stdin] [--file input_file.raw]
        [--loop_skip n] [--html] [--data_dir path] [--record [file.raw]]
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

Legacy pipeline (`run_record.sh`):

```
arecord --file-type raw --channels=1 --rate=44100 --format=FLOAT_LE -D pulse --buffer-size=50 | ./build/cmusicd --stdin
```

Signals `SIGINT` (Ctrl‑C), `SIGTERM` and `SIGQUIT` stop the daemon cleanly.
The log is written to `/var/log/pi-robot/cmusic_log_<date>`; the folder must exist and
be writable.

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
| `consumer_html.h` | `CmrHtml` — HTML table output for debugging |
| `colors.h` | Frequency bands and color palettes (HTML, LED, LED R/G/B only) |
| `colormusic_hw.h` | GPIO provider type alias |
| `version.h.in` | Version and `is_real_hardware()` flag, generated by CMake |
| `tests/stream-info` | `srm_info` — prints the stream parameters |
| `tests/test-palette` | `test_pal` — renders the HTML palette to `test_palette.html` |
| `test/*.raw, *.wav` | Sine test signals (50 Hz – 19.9 kHz, 1 s) |
| `gen_sign.sh` | Generates a sine test signal with `signalgen` |
| `run_record.sh` | Live capture with `arecord` piped into `cmusicd` |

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
- `fmt` (x86_64 only), `curl`, `crypt`, `pthread`, `dl`.

```
cmake -Bbuild -H.
make -Cbuild
```

The build is treated as real hardware (`REAL_HARDWARE=1`, WS2801 output) when the
user is `pi` or `-DREAL_HARDWARE=1` is given; otherwise the HTML consumers are used.
