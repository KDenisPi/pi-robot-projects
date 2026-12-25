# cmusic releases

## Versioning

`MAJOR.MINOR.PATCH`, set in one place: `project(cmusic VERSION x.y.z)` in `CMakeLists.txt`.
CMake writes it into `version.h` together with the git commit of the build
(`git describe --always --dirty`, updated whenever `cmake` runs).

- **MAJOR** — incompatible changes for users: options removed or changed in meaning,
  a different input format, a service that has to be reinstalled.
- **MINOR** — new functionality that keeps old command lines working.
- **PATCH** — fixes only.

Check a build: `./build/cmusicd --version` → `cmusicd 0.5.0 (git v0.5.0)` for the tagged
release, `(git v0.5.0-3-gabc1234)` for a build 3 commits after it (commit `abc1234`).
The version is also the first line of every run in the log. `-dirty` means the build
had uncommitted changes.

## How to release

1. Set the new version in `CMakeLists.txt` (`project(cmusic VERSION x.y.z)`).
2. Add a section for it at the top of the release notes below: date, then
   Added / Changed / Fixed / Requirements.
3. Commit (`Release x.y.z`), tag and push:
   ```
   git tag -a vx.y.z -m "cmusic x.y.z"
   git push origin master --tags
   ```
4. On the Pi: `git pull`, `cmake -Bbuild -H.`, `make -Cbuild`, check
   `./build/cmusicd --version`, then `sudo systemctl restart cmusicd`.
   Reinstall the service (`sudo ./install_service.sh`) only if the release notes say so.

## Release notes

### Unreleased

**Added**
- Screen intervals: `full`, `bass`, `voice`, `speech`, `middle`, `high`, switched on the fly
  with keys 1–6, Left/Right, Tab; `--screen_range` selects the one shown at start.
  `bass` and `voice` use a 160 ms FFT (6.25 Hz per bar). The interval name, range and step
  are shown at the top left.
  Digit keys work by physical key position (any layout, key pad with or without Num Lock).

**Changed**
- Screen: its own FFT with a Hann window instead of the main FFT levels; a loud bass tone
  no longer raises the whole spectrum.

**Fixed**
- Build: the pi-robot libraries are taken from the pi-robot build folder first, then from
  the installed package (before, `/usr/lib` always won, so a new pi-robot build that was
  not installed yet was ignored). Override with `-DPI_ROBOT_HOME_BUILD=<path>`.

### 0.5.0 — 2026-12-23

First release with release notes; earlier history is in `git log`
(the previous, unused version number was 0.45).

**Added**
- Direct ALSA capture (default input), Behringer UCA202 `hw:CARD=CODEC,DEV=0`:
  `--device`, `--channels`. Recovers from overruns, reopens the device after it was
  unplugged, logs a heartbeat once per minute (chunks, overruns, reopens).
- Single-instance lock (`/run/lock/cmusicd.lock`) for ALSA capture.
- `--data_dir` (default `./data/`) for the output files, created if missing.
- `--record [file.raw]`: saves the received samples (raw FLOAT_LE mono, replay with
  `--file`), written on its own thread.
- Screen output (`--screen`, SDL2): 128 spectrum bars 25 Hz – 20 kHz at 25 Hz
  resolution, Hz labels, `--screen_skip`, `--screen_color RRGGBB|palette`.
  A window on a desktop, KMSDRM full screen on a console. Esc or Q stops cmusicd.
- systemd service: `install_service.sh`, `cmusicd.service.in`, options in
  `/etc/default/cmusicd`.
- `run_cmusic.sh`: runs cmusicd in the foreground, stops and restarts the service around
  the run.
- `--version`; the version and git commit in `--help` and in the log.

**Changed**
- Default input is ALSA. The old `arecord` pipeline needs `--stdin`
  (`run_record.sh` updated).
- HTML output goes to `--data_dir` instead of the working folder.
- Version scheme: `MAJOR.MINOR.PATCH` from `project(VERSION)`; `VER_MJR`/`VER_MIN` removed.

**Fixed**
- Receiver/sender handoff and a lost wakeup in the consumers.
- Review findings in the receiver, FFT, settings and signal handling.
- Build: FFTW3 lookup (`FFTW_HOME` first, then system); `fmt` linked on all
  architectures; `libatomic` on 32-bit ARM.

**Requirements**
- `libasound2-dev`, `libfftw3-dev` (or FFTW built in `fftw-3.3.11/`), `libfmt-dev`,
  `libcurl`; `libsdl2-dev` for `--screen` (optional).
- pi-robot 1.7.6 or later with commit `eb972dc` (builds with mongoose 7.24).

**Tested**
- PC (Ubuntu 22.04, x86_64): ALSA with UCA202, file and stdin input, record and replay,
  screen in a window.
- Raspberry Pi 3 B+ (32-bit Raspberry Pi OS, armv7l): build and run.
