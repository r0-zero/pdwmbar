#!/bin/sh
# Runs pdwmbar on a virtual X screen against tests/fake_pdwm.py and checks
# that it is a dock with the right strut, shows pdwm's state, runs the
# status blocks and sends clicks back to pdwm.
#
# usage: sh tests/test_xvfb.sh ./pdwmbar [snapshot.png [screen.png]]
# SNI_ITEM may name the tests/sni_item binary to test the tray too.
# XEMBED_ICON may name the tests/xembed_icon binary to test the old X tray.
set -u
BIN=$(readlink -f "${1:-./pdwmbar}")
SNAP=${2:-}
SCREEN=${3:-}
SNI=${SNI_ITEM:-}
XICON=${XEMBED_ICON:-}
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d)
FAIL=0
DPY=:97

ok() { printf 'ok   %s\n' "$1"; }
bad() { printf 'FAIL %s\n' "$1"; FAIL=1; }

cleanup() {
	[ -n "${BAR:-}" ] && kill "$BAR" 2>/dev/null
	[ -n "${ITEM:-}" ] && kill "$ITEM" 2>/dev/null
	[ -n "${XI:-}" ] && kill "$XI" 2>/dev/null
	[ -n "${DBUS_PID:-}" ] && kill "$DBUS_PID" 2>/dev/null
	[ -n "${FAKE:-}" ] && kill "$FAKE" 2>/dev/null
	[ -n "${XVFB:-}" ] && kill "$XVFB" 2>/dev/null
	rm -rf "$T"
}
trap cleanup EXIT INT TERM

# a config home with two blocks, one at 15% battery
mkdir -p "$T/config/phyos/dwmblocks/statusbar" "$T/config/phyos/pdwmbar" "$T/bin" "$T/run"
cat > "$T/config/phyos/dwmblocks/dwmblocks.cfg" <<'EOF'
blocks = (
	@include "statusbar/pOS-clock.cfg",
	@include "statusbar/pOS-battery.cfg"
);
EOF
printf '{ cmd = "pOS-clock"; interval = 1; signal = 1; }\n' > "$T/config/phyos/dwmblocks/statusbar/pOS-clock.cfg"
printf '{ cmd = "pOS-battery"; interval = 0; signal = 3; }\n' > "$T/config/phyos/dwmblocks/statusbar/pOS-battery.cfg"
cat > "$T/bin/pOS-clock" <<EOF
#!/bin/sh
[ -n "\${BLOCK_BUTTON:-}" ] && echo "\$BLOCK_BUTTON" >> "$T/clicks"
echo "12:34"
EOF
cat > "$T/bin/pOS-battery" <<EOF
#!/bin/sh
cat "$T/battery" 2>/dev/null || echo "15%"
EOF
# a fake pactl: "subscribe" prints what the test writes to pa-events, the
# get-* commands print the state in pa-sink, pa-volume and pa-mute
touch "$T/pa-events"
echo test-sink > "$T/pa-sink"
echo "Volume: front-left: 32768 /  50% / -18.06 dB" > "$T/pa-volume"
echo "Mute: no" > "$T/pa-mute"
cat > "$T/bin/pactl" <<EOF
#!/bin/sh
case "\$1" in
subscribe) echo started >> "$T/pa-subscribes"; exec tail -n0 -F "$T/pa-events" 2>/dev/null ;;
get-default-sink) cat "$T/pa-sink" ;;
get-sink-volume) cat "$T/pa-volume" ;;
get-sink-mute) cat "$T/pa-mute" ;;
*) exit 1 ;;
esac
EOF
cat > "$T/bin/pOS-volume" <<EOF
#!/bin/sh
echo run >> "$T/volume-runs"
sed 's/.* \\([0-9]*%\\).*/\\1/' "$T/pa-volume"
EOF
cat > "$T/bin/pdwm-layout" <<'EOF'
#!/bin/sh
case "$1" in
list) printf '* work\n  games\n' ;;
*) echo "$*" >> "$PDWMBAR_TEST_LOG" ;;
esac
EOF
chmod +x "$T/bin/"*
icons=$(cd "$HERE/.." && pwd)/tests/icons
cat > "$T/config/phyos/pdwmbar/pdwmbar.conf" <<EOF
[bar]
icon-dir=$icons
settings-command=true
EOF

Xvfb $DPY -screen 0 1280x720x24 -nolisten tcp >/dev/null 2>&1 &
XVFB=$!
sleep 1
python3 "$HERE/fake_pdwm.py" "$T/run/pdwm.sock" "$T/ipc.log" 1280 720 &
FAKE=$!
sleep 0.5

export DISPLAY=$DPY XDG_CONFIG_HOME="$T/config" XDG_RUNTIME_DIR="$T/run" \
	PATH="$T/bin:$PATH" PDWMBAR_TEST_LOG="$T/layout.log" NO_AT_BRIDGE=1 GTK_A11Y=none GSK_RENDERER=cairo
out=$(dbus-daemon --session --fork --print-address=1 --print-pid=1)
DBUS_SESSION_BUS_ADDRESS=$(echo "$out" | sed -n 1p)
DBUS_PID=$(echo "$out" | sed -n 2p)
export DBUS_SESSION_BUS_ADDRESS
"$BIN" ${SNAP:+--snapshot "$SNAP"} --snapshot-delay 5 >"$T/bar.log" 2>&1 &
BAR=$!
sleep 2
if [ -n "$SNI" ]; then
	"$SNI" >"$T/sni.log" 2>&1 &
	ITEM=$!
fi
sleep 2

# GTK also makes a 1x1 leader window with the same name: take the dock
WIN=
for w in $(xdotool search --name '^pdwmbar$' 2>/dev/null); do
	xprop -id "$w" _NET_WM_WINDOW_TYPE 2>/dev/null | grep -q DOCK && WIN=$w
done
if [ -n "$WIN" ]; then ok "bar window is up"; else bad "no bar window"; cat "$T/bar.log"; exit 1; fi

xprop -id "$WIN" _NET_WM_WINDOW_TYPE | grep -q _NET_WM_WINDOW_TYPE_DOCK &&
	ok "window type is dock" || bad "window type is not dock"
strut=$(xprop -id "$WIN" _NET_WM_STRUT_PARTIAL | sed 's/.*= //')
[ "$strut" = "0, 0, 44, 0, 0, 0, 0, 0, 0, 1279, 0, 0" ] &&
	ok "strut reserves 44px on top ($strut)" || bad "strut is '$strut'"
geo=$(xwininfo -id "$WIN" | awk '/Absolute upper-left X/{x=$4} /Absolute upper-left Y/{y=$4} /Width/{w=$2} /Height/{h=$2} END{print x","y","w","h}')
[ "$geo" = "0,0,1280,44" ] && ok "window at 0,0 size 1280x44" || bad "geometry is $geo"

grep -q '"cmd":"subscribe"' "$T/ipc.log" && ok "subscribed to pdwm events" || bad "no subscribe"
grep -q '"cmd":"list_monitors"' "$T/ipc.log" && ok "read the monitors" || bad "no list_monitors"

# clicks: tag 3 at the left, then the clock block at the right
xdotool mousemove --window "$WIN" 1 1 >/dev/null 2>&1
sleep 0.2

# known layout with the fallback font: logo, tags 1 and 3 (occupied 0b101)
xdotool mousemove --window "$WIN" 116 22 click 1 >/dev/null 2>&1
sleep 0.6
grep -q '"cmd":"view","tag":3' "$T/ipc.log" && ok "click on tag 3 sent view" ||
	{ bad "tag click not sent"; tail -5 "$T/ipc.log"; }

kill -USR1 "$FAKE"
sleep 0.5
xdotool mousemove --window "$WIN" 1176 22 click 3 >/dev/null 2>&1
sleep 1.5
grep -qx 3 "$T/clicks" 2>/dev/null && ok "right click on the clock ran it with BLOCK_BUTTON=3" ||
	bad "block click did not reach pOS-clock"

# SIGRTMIN+3 refreshes the battery block
echo "80%" > "$T/battery"
pkill -RTMIN+3 -x pdwmbar
sleep 0.5
kill -0 "$BAR" 2>/dev/null && ok "pdwmbar survives SIGRTMIN+3" || bad "pdwmbar died on SIGRTMIN+3"
pkill -RTMIN+29 -x pdwmbar
sleep 0.3
kill -0 "$BAR" 2>/dev/null && ok "pdwmbar survives a signal no block uses" || bad "pdwmbar died on SIGRTMIN+29"

# workspace profiles: open the popover, restore "games" (the second row)
xdotool mousemove --window "$WIN" 250 22 click 1 >/dev/null 2>&1
sleep 0.8
[ -n "$SCREEN" ] && import -window root "$SCREEN.profiles.png" 2>/dev/null
pop=$(xdotool search --onlyvisible --name '' 2>/dev/null | while read -r w; do
	g=$(xwininfo -id "$w" 2>/dev/null | awk '/Absolute upper-left Y/{y=$4} /Height/{h=$2} /Width/{wd=$2} END{print y" "h" "wd}')
	set -- $g
	[ "${1:-0}" -ge 40 ] && [ "${2:-0}" -gt 60 ] && [ "${3:-0}" -lt 600 ] && echo "$w"
done | head -1)
if [ -n "$pop" ]; then
	ok "profile popover opened"
	# rows: title, "work", "games"
	py=$(xwininfo -id "$pop" | awk '/Absolute upper-left Y/{print $4}')
	px=$(xwininfo -id "$pop" | awk '/Absolute upper-left X/{print $4}')
	xdotool mousemove $((px + 60)) $((py + 86)) click 1 >/dev/null 2>&1
	sleep 0.8
	grep -q '^restore games$' "$T/layout.log" 2>/dev/null && ok "clicking a profile restores it" ||
		{ bad "profile restore not run"; cat "$T/layout.log" 2>/dev/null; }
	grep -q '^profile=games$' "$T/config/phyos/pdwmbar/state.ini" 2>/dev/null &&
		ok "the bar remembers the profile" || bad "profile not remembered"
else
	bad "profile popover did not open"
fi
xdotool key Escape >/dev/null 2>&1

if [ -n "$SNI" ]; then
	grep -q registered "$T/sni.log" && ok "tray item registered with pdwmbar's watcher" ||
		bad "tray item did not register"
	# the tray icon sits left of the blocks
	xdotool mousemove --window "$WIN" 1120 22 click 1 >/dev/null 2>&1
	sleep 0.5
	grep -q '^Activate' "$T/sni.log" && ok "left click on the tray icon calls Activate" ||
		{ bad "no Activate"; cat "$T/sni.log"; }
	xdotool mousemove --window "$WIN" 1120 22 click 3 >/dev/null 2>&1
	sleep 0.8
	grep -q '^GetLayout' "$T/sni.log" && ok "right click reads the dbusmenu" || bad "no GetLayout"
	[ -n "$SCREEN" ] && import -window root "$SCREEN.menu.png" 2>/dev/null
	menu=$(xdotool search --onlyvisible --name '' 2>/dev/null | while read -r w; do
		g=$(xwininfo -id "$w" 2>/dev/null | awk '/Absolute upper-left X/{x=$4} /Absolute upper-left Y/{y=$4} /Height/{h=$2} END{print x" "y" "h}')
		set -- $g
		[ "${1:-0}" -ge 900 ] && [ "${2:-0}" -ge 40 ] && [ "${3:-0}" -gt 60 ] && echo "$w"
	done | head -1)
	if [ -n "$menu" ]; then
		mx=$(xwininfo -id "$menu" | awk '/Absolute upper-left X/{print $4}')
		my=$(xwininfo -id "$menu" | awk '/Absolute upper-left Y/{print $4}')
		xdotool mousemove $((mx + 50)) $((my + 20)) click 1 >/dev/null 2>&1
		sleep 0.6
		grep -q "^Event (1, 'clicked'" "$T/sni.log" && ok "a tray menu item sends its Event" ||
			{ bad "tray menu click not sent"; cat "$T/sni.log"; }
	else
		bad "tray menu did not open"
	fi
	xdotool key Escape >/dev/null 2>&1
fi

# layout: right click opens the list, picking "[M]" sends setlayout 2
xdotool mousemove --window "$WIN" 206 22 click 3 >/dev/null 2>&1
sleep 0.8
[ -n "$SCREEN" ] && import -window root "$SCREEN.layout.png" 2>/dev/null
lpop=$(xdotool search --onlyvisible --name '' 2>/dev/null | while read -r w; do
	g=$(xwininfo -id "$w" 2>/dev/null | awk '/Absolute upper-left Y/{y=$4} /Height/{h=$2} /Width/{wd=$2} END{print y" "h" "wd}')
	set -- $g
	[ "${1:-0}" -ge 30 ] && [ "${2:-0}" -gt 60 ] && [ "${3:-0}" -lt 300 ] && echo "$w"
done | head -1)
if [ -n "$lpop" ]; then
	lx=$(xwininfo -id "$lpop" | awk '/Absolute upper-left X/{print $4}')
	ly=$(xwininfo -id "$lpop" | awk '/Absolute upper-left Y/{print $4}')
	lh=$(xwininfo -id "$lpop" | awk '/Height/{print $2}')
	# five rows: the third is in the middle
	xdotool mousemove $((lx + 30)) $((ly + lh / 2)) click 1 >/dev/null 2>&1
	sleep 0.6
	grep -q '"cmd":"setlayout","layout":2' "$T/ipc.log" && ok "the layout list sets a layout" ||
		{ bad "setlayout not sent"; tail -3 "$T/ipc.log"; }
else
	bad "layout list did not open"
fi
xdotool key Escape >/dev/null 2>&1

# dwmblocks.cfg changes are picked up without a restart
printf '#!/bin/sh\ntouch "%s/mark-ran"\necho mark\n' "$T" > "$T/bin/pOS-mark"
chmod +x "$T/bin/pOS-mark"
printf 'blocks = ( @include "statusbar/pOS-clock.cfg", { cmd = "pOS-mark"; interval = 0; signal = 0; } );\n' \
	> "$T/config/phyos/dwmblocks/dwmblocks.cfg"
sleep 1.5
[ -e "$T/mark-ran" ] && ok "a new block runs after dwmblocks.cfg changes" || bad "config not reloaded"

# a run that is dropped takes its children along, not only its sh
printf 'blocks = ( { cmd = "sleep 86399; true"; interval = 0; signal = 0; } );\n' \
	> "$T/config/phyos/dwmblocks/dwmblocks.cfg"
sleep 1
pgrep -fx 'sleep 86399' >/dev/null && ok "a slow block runs" || bad "the slow block did not run"

# the volume block follows the sound server without a signal or a click
printf '{ cmd = "pOS-volume"; interval = 0; signal = 10; }\n' > "$T/config/phyos/dwmblocks/statusbar/pOS-volume.cfg"
printf 'blocks = ( @include "statusbar/pOS-clock.cfg", @include "statusbar/pOS-volume.cfg" );\n' \
	> "$T/config/phyos/dwmblocks/dwmblocks.cfg"
sleep 1.5
runs() { wc -l < "$T/volume-runs" 2>/dev/null || echo 0; }
[ "$(runs)" -ge 1 ] && ok "the volume block runs" || bad "the volume block did not run"
pgrep -fx 'sleep 86399' >/dev/null && bad "a dropped block left its child running" ||
	ok "a dropped block leaves no child running"
[ -s "$T/pa-subscribes" ] && ok "pdwmbar listens to sound server events" || bad "no pactl subscribe"
n=$(runs)
echo "Volume: front-left: 45875 /  70% / -9.29 dB" > "$T/pa-volume"
echo "Event 'change' on sink #1" >> "$T/pa-events"
sleep 0.8
[ "$(runs)" -gt "$n" ] && ok "a volume change refreshes the volume block" ||
	bad "volume change did not refresh the block"
n=$(runs)
# a sink that only goes idle, and a program's own stream: nothing to show
echo "Event 'change' on sink #1" >> "$T/pa-events"
echo "Event 'new' on sink-input #7" >> "$T/pa-events"
echo "Event 'change' on sink-input #7" >> "$T/pa-events"
sleep 0.8
[ "$(runs)" = "$n" ] && ok "events that change nothing do not run the block" ||
	bad "the block ran without a volume change ($n -> $(runs))"
echo "Mute: yes" > "$T/pa-mute"
echo "Event 'change' on sink #1" >> "$T/pa-events"
sleep 0.8
[ "$(runs)" -gt "$n" ] && ok "muting refreshes the volume block" || bad "mute did not refresh the block"
n=$(runs)
# another default output (headphones): a server event
echo headphones > "$T/pa-sink"
echo "Event 'change' on server #-1" >> "$T/pa-events"
sleep 0.8
[ "$(runs)" -gt "$n" ] && ok "a new default output refreshes the volume block" ||
	bad "default sink change did not refresh the block"
# the sound server goes away and comes back: pdwmbar listens again
pkill -f "tail -n0 -F $T/pa-events"
sleep 2
[ "$(wc -l < "$T/pa-subscribes")" -ge 2 ] && ok "listens again after the sound server goes away" ||
	bad "pactl subscribe was not started again"
n=$(runs)
echo "Mute: no" > "$T/pa-mute"
echo "Event 'change' on sink #1" >> "$T/pa-events"
sleep 0.8
[ "$(runs)" -gt "$n" ] && ok "volume changes are followed after that" || bad "no refresh after the restart"

# pdwm restarts: the bar connects again
kill "$FAKE"
sleep 0.5
python3 "$HERE/fake_pdwm.py" "$T/run/pdwm.sock" "$T/ipc2.log" 1280 720 &
FAKE=$!
sleep 2.5
grep -q '"cmd":"subscribe"' "$T/ipc2.log" 2>/dev/null && ok "reconnects when pdwm comes back" ||
	bad "no reconnect"
kill -0 "$BAR" 2>/dev/null && ok "pdwmbar still running" || bad "pdwmbar died"

# a new pdwmbar finds tray items that registered with the one before it and,
# like Electron apps, never register again
if [ -n "$SNI" ]; then
	kill "$BAR"
	wait "$BAR" 2>/dev/null
	"$BIN" >"$T/bar2.log" 2>&1 &
	BAR=$!
	sleep 2.5
	reg=$(gdbus call --session -d org.kde.StatusNotifierWatcher -o /StatusNotifierWatcher \
		-m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher \
		RegisteredStatusNotifierItems 2>&1)
	n=$(printf '%s' "$reg" | grep -o '/StatusNotifierItem' | wc -l)
	[ "$n" = 1 ] && ok "a restarted pdwmbar finds the tray item that was already there" ||
		bad "tray items after a restart: $reg"
	grep -c '^registered' "$T/sni.log" | grep -qx 1 && ok "the item did not register again" ||
		bad "item registered more than once"
fi

# an old type tray icon that keeps resizing itself must not start an endless
# resize exchange with the bar: that floods the X server and freezes the desktop
if [ -n "$XICON" ]; then
	"$XICON" fight > "$T/xicon.log" 2>&1 &
	XI=$!
	sleep 3
	n=$(grep -c '^fight' "$T/xicon.log")
	grep -q '^parent' "$T/xicon.log" && ok "old type tray icon docks" || bad "old type icon did not dock"
	[ "$n" -lt 50 ] && ok "an icon that fights its size is left alone ($n resizes)" ||
		bad "endless resize exchange with a tray icon ($n resizes in 3s)"
	# an icon that dies: its window is gone before the bar reads its events
	for i in 1 2 3 4 5; do
		kill -9 "$XI" 2>/dev/null
		sleep 0.2
		"$XICON" > /dev/null 2>&1 &
		XI=$!
		sleep 0.3
	done
	kill -0 "$BAR" 2>/dev/null && ok "pdwmbar survives tray icons that die" ||
		bad "a tray icon that died took pdwmbar with it"
fi

if [ -n "$SNAP" ]; then
	sleep 1
	[ -s "$SNAP" ] && ok "snapshot written to $SNAP" || bad "no snapshot"
fi

# GTK 4.24 prints the frame timings line by itself on a screen without vsync
warnings=$(grep -E 'CRITICAL|WARNING' "$T/bar.log" | grep -v gdk_frame_timings_submitted)
if [ -n "$warnings" ]; then
	bad "GTK warnings:"
	echo "$warnings" | head -10
else
	ok "no GTK warnings"
fi
[ -n "$SCREEN" ] && import -window root "$SCREEN" 2>/dev/null
[ $FAIL = 0 ] && echo "test_xvfb: ok" || echo "test_xvfb: FAILED"
exit $FAIL
