#!/bin/sh
# Integration test: runs xfce4-panel + ThinTail under Xvfb and checks the popup.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
MODULE=${1:-"$ROOT/build/libthintail.so"}

if [ "${1:-}" = "--inner" ]; then
    TMP=$2
    MODULE=$3
    ROOT=$4

    PULSE_PID=
    REC_PID=
    export DBUS_SYSTEM_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-}"
    export XDG_RUNTIME_DIR="$TMP/run"
    mkdir -p "$XDG_RUNTIME_DIR"
    chmod 700 "$XDG_RUNTIME_DIR"
    if command -v pulseaudio >/dev/null 2>&1 && command -v pactl >/dev/null 2>&1; then
        pulseaudio -n --load="module-null-sink sink_name=test" \
            --load="module-pipe-source source_name=testmic file=$TMP/micpipe" \
            --load="module-native-protocol-unix" --exit-idle-time=-1 \
            --daemonize=no >"$TMP/pulse.log" 2>&1 &
        PULSE_PID=$!
        sleep 1
        if pactl info >/dev/null 2>&1; then
            pactl set-default-sink test
            pactl set-sink-volume test 100%
        else
            kill "$PULSE_PID" 2>/dev/null || true
            wait "$PULSE_PID" 2>/dev/null || true
            PULSE_PID=
        fi
    fi

    xfwm4 --compositor=off >"$TMP/xfwm.log" 2>&1 &
    WM_PID=$!
    sleep 1
    xfce4-panel -d >"$TMP/panel.log" 2>&1 &
    PANEL_PID=$!
    trap 'kill $PANEL_PID $WM_PID ${PULSE_PID:-} ${REC_PID:-} 2>/dev/null || true' EXIT
    sleep 2

    popup() {
        xdotool search --onlyvisible --name '^ThinTail$' 2>/dev/null | head -1 || true
    }
    click_button() {
        xdotool mousemove 13 752 click 1
        sleep 0.5
    }
    fail() {
        echo "FAIL: $*" >&2
        cat "$TMP/panel.log" >&2 || true
        exit 1
    }

    click_button
    wid=$(popup)
    [ -n "$wid" ] || fail "popup did not open"

    eval "$(xwininfo -id "$wid" | awk '
        /Absolute upper-left X:/ { print "X=" $4 }
        /Absolute upper-left Y:/ { print "Y=" $4 }
        /Width:/ { print "W=" $2 }
        /Height:/ { print "H=" $2 }')"
    WA=$(xprop -root _NET_WORKAREA | sed 's/.*= //' | tr ',' ' ')
    set -- $WA
    [ $((X + W)) -eq $(($1 + $3)) ] || fail "classic popup not flush right (x=$X w=$W)"
    [ $((Y + H)) -eq $(($2 + $4)) ] || fail "classic popup not flush above panel (y=$Y h=$H)"

    xdotool key Escape
    sleep 0.5
    [ -z "$(popup)" ] || fail "Escape did not close popup"

    click_button
    [ -n "$(popup)" ] || fail "popup did not reopen"
    xdotool mousemove 500 300 click 1
    sleep 0.5
    [ -z "$(popup)" ] || fail "outside click did not close popup"

    click_button
    [ -n "$(popup)" ] || fail "popup did not reopen"
    click_button
    [ -z "$(popup)" ] || fail "second button click did not close popup"

    if [ -n "$PULSE_PID" ] && pactl info >/dev/null 2>&1; then
        volume() {
            pactl get-sink-volume test | head -1 | sed 's/.*\/\s*\([0-9]*\)%.*/\1/'
        }
        mute_state() {
            pactl get-sink-mute test | sed 's/.*: //'
        }

        xdotool mousemove 13 752 click 5
        sleep 0.5
        vol=$(volume)
        [ "$vol" = 95 ] || fail "scroll down did not set 95% (got $vol)"

        pactl set-sink-volume test 40%
        sleep 0.5
        xdotool mousemove 13 752 click 4
        sleep 0.5
        vol=$(volume)
        [ "$vol" = 45 ] || fail "scroll up did not step from external 40% to 45% (got $vol)"

        click_button
        xdotool mousemove $((X + 28)) $((Y + 28)) click 1
        sleep 0.5
        [ "$(mute_state)" = yes ] || fail "mute button did not mute"
        xdotool mousemove $((X + 28)) $((Y + 28)) click 1
        sleep 0.5
        [ "$(mute_state)" = no ] || fail "mute button did not unmute"

        xdotool mousemove $((X + 100)) $((Y + 28)) mousedown 1 \
            mousemove $((X + 190)) $((Y + 28)) sleep 0.3 mouseup 1
        sleep 0.5
        vol=$(volume)
        [ "$vol" -ge 60 ] || fail "slider drag did not change volume (got $vol)"
        xdotool key Escape
        sleep 0.5

        pactl set-sink-volume test 50%
        sleep 0.5
        xdotool key XF86AudioRaiseVolume
        sleep 0.5
        vol=$(volume)
        [ "$vol" = 55 ] || fail "media volume up did not set 55% (got $vol)"
        xdotool key XF86AudioLowerVolume
        sleep 0.5
        vol=$(volume)
        [ "$vol" = 50 ] || fail "media volume down did not set 50% (got $vol)"
        xdotool key XF86AudioMute
        sleep 0.5
        [ "$(mute_state)" = yes ] || fail "media mute key did not mute"
        xdotool key XF86AudioMute
        sleep 0.5
        [ "$(mute_state)" = no ] || fail "media mute key did not unmute"

        if command -v scrot >/dev/null 2>&1 && command -v parec >/dev/null 2>&1 \
                && pactl list short sources | grep -q testmic; then
            xdotool mousemove 500 300
            scrot -a 0,738,400,30 "$TMP/panel-idle.png"
            parec --device=testmic >/dev/null 2>&1 &
            REC_PID=$!
            sleep 1
            scrot -a 0,738,400,30 "$TMP/panel-mic.png"
            kill "$REC_PID" 2>/dev/null || true
            wait "$REC_PID" 2>/dev/null || true
            REC_PID=
            sleep 1
            scrot -a 0,738,400,30 "$TMP/panel-idle2.png"
            ! cmp -s "$TMP/panel-idle.png" "$TMP/panel-mic.png" \
                || fail "mic icon did not appear while recording"
            cmp -s "$TMP/panel-idle.png" "$TMP/panel-idle2.png" \
                || fail "mic icon did not disappear after recording"
        fi

        kill "$PULSE_PID" 2>/dev/null || true
        wait "$PULSE_PID" 2>/dev/null || true
        sleep 0.5
        pulseaudio -n --load="module-null-sink sink_name=test" \
            --load="module-pipe-source source_name=testmic file=$TMP/micpipe" \
            --load="module-native-protocol-unix" --exit-idle-time=-1 \
            --daemonize=no >"$TMP/pulse2.log" 2>&1 &
        PULSE_PID=$!
        sleep 6
        pactl set-default-sink test
        pactl set-sink-volume test 100%
        sleep 0.5
        xdotool mousemove 13 752 click 5
        sleep 0.5
        vol=$(volume)
        [ "$vol" = 95 ] || fail "did not reconnect after audio server restart (got $vol)"
    fi

    echo "OK"
    exit 0
fi

for cmd in Xvfb dbus-run-session xfwm4 xfce4-panel xdotool xwininfo xprop awk; do
    command -v "$cmd" >/dev/null 2>&1 || { echo "skip: missing $cmd" >&2; exit 77; }
done

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/.config/xfce4/xfconf/xfce-perchannel-xml"
mkdir -p "$TMP/.local/share/xfce4/panel/plugins"
mkdir -p "$TMP/.local/lib/xfce4/panel/plugins"
mkdir -p "$TMP/.local/lib/$(uname -m)-linux-gnu/xfce4/panel/plugins"
cp "$ROOT/thintail.desktop" "$TMP/.local/share/xfce4/panel/plugins/"
cp "$MODULE" "$TMP/.local/lib/xfce4/panel/plugins/libthintail.so"
cp "$MODULE" "$TMP/.local/lib/$(uname -m)-linux-gnu/xfce4/panel/plugins/libthintail.so"
cat >"$TMP/.config/xfce4/xfconf/xfce-perchannel-xml/xfce4-panel.xml" <<'XML'
<?xml version="1.0" encoding="UTF-8"?>
<channel name="xfce4-panel" version="1.0">
  <property name="configver" type="int" value="2"/>
  <property name="panels" type="array">
    <value type="int" value="1"/>
    <property name="dark-mode" type="bool" value="true"/>
    <property name="panel-1" type="empty">
      <property name="position" type="string" value="p=8;x=0;y=0"/>
      <property name="length" type="uint" value="100"/>
      <property name="position-locked" type="bool" value="true"/>
      <property name="icon-size" type="uint" value="22"/>
      <property name="size" type="uint" value="30"/>
      <property name="plugin-ids" type="array">
        <value type="int" value="1"/>
      </property>
    </property>
  </property>
  <property name="plugins" type="empty">
    <property name="plugin-1" type="string" value="thintail"/>
  </property>
</channel>
XML

export HOME="$TMP"
export XDG_CONFIG_HOME="$TMP/.config"
export XDG_DATA_HOME="$TMP/.local/share"
export XDG_CACHE_HOME="$TMP/.cache"
export XDG_DATA_DIRS="/usr/local/share:/usr/share"

exec xvfb-run -a -s "-screen 0 1024x768x24" \
    dbus-run-session -- "$0" --inner "$TMP" "$MODULE" "$ROOT"
