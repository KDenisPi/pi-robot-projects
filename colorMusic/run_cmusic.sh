#!/bin/bash
#
# Run cmusicd from the command line (in the foreground, Ctrl-C to stop)
#
#   ./run_cmusic.sh                       options from /etc/default/cmusicd (as the service)
#   ./run_cmusic.sh --screen --html       these options instead
#   ./run_cmusic.sh --keep-service-stopped [options]
#
# If the cmusicd service is running, it is stopped first (only one instance can capture)
# and started again when this run ends, unless --keep-service-stopped is given.
#
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN="$DIR/build/cmusicd"
DEFAULTS=/etc/default/cmusicd
LOG_DIR=/var/log/pi-robot

restart_service=1
if [ "$1" = "--keep-service-stopped" ]; then
    restart_service=0
    shift
fi

if [ ! -x "$BIN" ]; then
    echo "$BIN not found: build it first (cmake -Bbuild -H. && make -Cbuild)"
    exit 1
fi

# options: command line, else the service options file
if [ $# -gt 0 ]; then
    opts=("$@")
else
    opts=()
    if [ -r "$DEFAULTS" ]; then
        CMUSIC_OPTS=""
        . "$DEFAULTS"
        read -r -a opts <<< "$CMUSIC_OPTS"
        echo "Options from $DEFAULTS: ${opts[*]}"
    fi
fi

# the daemon log folder must exist and be writable
if [ ! -w "$LOG_DIR" ]; then
    echo "$LOG_DIR is missing or not writable. Create it once with:"
    echo "  sudo install -d -o $(id -un) $LOG_DIR"
    exit 1
fi

# device access (by group membership or, on a desktop, by the login session)
warn() { echo "Warning: no access to $1 ($2). Fix: sudo usermod -aG $3 $(id -un), then log in again"; }
has_opt() { local o; for o in "${opts[@]}"; do [ "$o" = "$1" ] && return 0; done; return 1; }

ls /dev/snd/controlC* >/dev/null 2>&1 && ! [ -w "$(ls /dev/snd/controlC* | head -n1)" ] && warn /dev/snd "sound card" audio
if has_opt --screen && [ -z "$DISPLAY" ] && [ -z "$WAYLAND_DISPLAY" ]; then
    card=$(ls /dev/dri/card* 2>/dev/null | head -n1)
    [ -n "$card" ] && ! [ -w "$card" ] && warn "$card" "screen" "video,render"
    event=$(ls /dev/input/event* 2>/dev/null | head -n1)
    [ -n "$event" ] && ! [ -r "$event" ] && warn /dev/input "keyboard: Esc, Q" input
fi
[ -e /dev/gpiomem ] && ! [ -w /dev/gpiomem ] && warn /dev/gpiomem "LED strip" gpio
[ -e /dev/spidev0.0 ] && ! [ -w /dev/spidev0.0 ] && warn /dev/spidev0.0 "LED strip" spi

# the service holds the sound card: stop it for this run
service_was_active=0
if systemctl is-active --quiet cmusicd 2>/dev/null; then
    echo "Stopping the cmusicd service for this run"
    sudo systemctl stop cmusicd || exit 1
    service_was_active=1
fi

on_exit() {
    if [ "$service_was_active" = 1 ] && [ "$restart_service" = 1 ]; then
        echo "Starting the cmusicd service again"
        sudo systemctl start cmusicd
    elif [ "$service_was_active" = 1 ]; then
        echo "The cmusicd service stays stopped (sudo systemctl start cmusicd)"
    fi
}
trap on_exit EXIT

cd "$DIR" || exit 1
echo "Running: $BIN ${opts[*]}   (stop: Ctrl-C; on the screen: Esc or Q)"
"$BIN" "${opts[@]}"
rc=$?
echo "cmusicd finished, exit code $rc"
exit $rc
