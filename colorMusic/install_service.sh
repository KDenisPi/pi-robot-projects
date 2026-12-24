#!/bin/bash
#
# Install cmusicd as a systemd service
#
#   sudo ./install_service.sh             install and enable (starts at the next boot)
#   sudo ./install_service.sh --start     install, enable and start now
#   sudo ./install_service.sh --uninstall stop, disable and remove the unit (options file is kept)
#   ./install_service.sh --dry-run        print the unit and the options file, change nothing
#
# The service runs as the user who called sudo, from this folder (./build/cmusicd).
# Options are in /etc/default/cmusicd (CMUSIC_OPTS); it is created once and never overwritten.
#
set -e

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
UNIT=/etc/systemd/system/cmusicd.service
DEFAULTS=/etc/default/cmusicd
SVC_USER="${SUDO_USER:-$(id -un)}"

mode=install
case "$1" in
    "")          ;;
    --start)     mode=start ;;
    --uninstall) mode=uninstall ;;
    --dry-run)   mode=dry ;;
    *) echo "Usage: sudo $0 [--start|--uninstall|--dry-run]"; exit 1 ;;
esac

if [ "$mode" = uninstall ]; then
    [ "$(id -u)" = 0 ] || { echo "Run with sudo"; exit 1; }
    systemctl disable --now cmusicd.service 2>/dev/null || true
    rm -f "$UNIT"
    systemctl daemon-reload
    echo "Removed $UNIT ($DEFAULTS kept)"
    exit 0
fi

if [ "$SVC_USER" = root ]; then
    echo "Run it with sudo from the user account that should run cmusicd, not as root"
    exit 1
fi

if [ ! -x "$DIR/build/cmusicd" ]; then
    echo "$DIR/build/cmusicd not found: build it first (cmake -Bbuild -H. && make -Cbuild)"
    exit 1
fi

# only groups that exist on this machine: a missing group stops the service from starting
groups=""
for g in audio video render input gpio spi; do
    getent group "$g" >/dev/null && groups="$groups $g"
done
groups="${groups# }"

# default options: the screen only if the binary was built with SDL2
if ldd "$DIR/build/cmusicd" | grep -q libSDL2; then
    opts="--screen"
else
    opts=""
fi

unit_text="$(sed -e "s|@USER@|$SVC_USER|g" -e "s|@DIR@|$DIR|g" -e "s|@GROUPS@|$groups|g" "$DIR/cmusicd.service.in")"
defaults_text="# cmusicd options (see CMUSIC.md), e.g. --screen --screen_skip 1 --screen_color palette
# Apply a change: sudo systemctl restart cmusicd
CMUSIC_OPTS=\"$opts\""

if [ "$mode" = dry ]; then
    echo "### $UNIT"
    echo "$unit_text"
    echo
    echo "### $DEFAULTS (only if missing)"
    echo "$defaults_text"
    exit 0
fi

[ "$(id -u)" = 0 ] || { echo "Run with sudo"; exit 1; }

echo "$unit_text" > "$UNIT"
echo "Installed $UNIT (user $SVC_USER, groups: $groups)"

if [ ! -f "$DEFAULTS" ]; then
    echo "$defaults_text" > "$DEFAULTS"
    echo "Created $DEFAULTS: CMUSIC_OPTS=\"$opts\""
else
    echo "Kept $DEFAULTS: $(grep '^CMUSIC_OPTS' "$DEFAULTS")"
fi

systemctl daemon-reload
systemctl enable cmusicd.service

if [ "$mode" = start ]; then
    systemctl restart cmusicd.service
    sleep 1
    systemctl --no-pager status cmusicd.service | head -n 12
else
    echo "Enabled: starts at the next boot. Start now: sudo systemctl start cmusicd"
fi
