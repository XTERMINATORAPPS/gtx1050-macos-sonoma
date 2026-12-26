#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Screen3: third screen on the USB to HDMI/VGA adapter 534D:6021. No sudo, no kernel extension, nothing in the EFI
cd "$(dirname "$0")" || exit 1
fail() { echo "   STOP: $*"; exit 1; }
[ "$(id -u)" != 0 ] || fail "run it without sudo"
[ -n "$HOME" ] && [ -d "$HOME/Library" ] || fail "no home folder"
APP="$HOME/Applications/Screen3.app"; BIN="$APP/Contents/MacOS/Screen3"; ID=com.xterminatorapps.screen3
AGENT="$HOME/Library/LaunchAgents/$ID.plist"; LOG="$HOME/Library/Logs/Screen3.log"; TLOG="$HOME/Library/Logs/Screen3-test.log"
trash() { [ -e "$1" ] || return 0; mkdir -p "$HOME/.Trash"; mv "$1" "$HOME/.Trash/$(date +%H%M%S)-$(basename "$1")"; }
build() {
  xcrun --find clang >/dev/null 2>&1 || fail "the Command Line Tools are missing. Run: xcode-select --install"
  mkdir -p build
  xcrun clang -O3 -fobjc-arc -mmacosx-version-min=14.0 main.m chip.c frame.c usb.c -o build/Screen3 -framework AppKit -framework CoreGraphics -framework CoreMedia \
    -framework CoreVideo -framework ScreenCaptureKit -framework IOKit -framework CoreFoundation 2> build/err || { grep -E -A2 'error|Undefined|ld:' build/err | head -30; fail "it did not compile. Send me the lines above"; }
}
stop() { pkill -TERM -x Screen3 2>/dev/null || return 0; for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -x Screen3 >/dev/null || return 0; sleep .5; done; pkill -KILL -x Screen3; sleep 1; }
case "${1:-}" in
test) build; stop; ./build/Screen3 --test 2>&1 | tee "$TLOG" ;;
install)
  build; stop; mkdir -p "$APP/Contents/MacOS"
  cp Info.plist "$APP/Contents/" && cp build/Screen3 "$BIN.new" && mv -f "$BIN.new" "$BIN" || fail "could not copy the app"
  # the name decides about the Screen Recording permission, so it survives a new version
  codesign -f -s - --identifier $ID -r="designated => identifier \"$ID\"" "$APP" 2> build/err || { cat build/err; fail "signing"; }
  open "$APP" || fail "it does not open"
  echo "INSTALLED  Look for the two-screens icon in the menu bar. If macOS asks, allow Screen Recording for Screen3, then run: bash run.sh restart" ;;
smooth)
  [ -x "$BIN" ] || fail "install it first"
  build; cp build/Screen3 build/Screen3-smooth || fail "copy"; S="$HOME/Desktop/screen3-smooth.txt"
  echo "== Takes about two minutes. Leave the mouse and keyboard alone, windows move by themselves"
  pgrep -x Screen3 >/dev/null || open "$APP"
  go() { ./build/Screen3-smooth --smooth "$1" "$2" 2>&1 | tee -a "$S"; }
  { date; sw_vers -buildVersion; } > "$S"; sleep 8
  go "USB screen on, quiet" 0; sleep 2; go "USB screen on, busy" 1; sleep 2; go "USB screen on, quiet again" 0
  stop; sleep 6; go "USB screen off" 0; sleep 2; go "USB screen off, again" 0
  open "$APP"; { echo "== app"; tail -40 "$LOG"; } >> "$S"
  echo "SMOOTH_DONE  Send me the lines above" ;;
restart) stop; open "$APP" || fail "not installed" ;;
stop) stop; echo "STOPPED" ;;
auto)
  case "${2:-}" in
  on) [ -x "$BIN" ] || fail "install it first"; mkdir -p "$HOME/Library/LaunchAgents"
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
      "<plist version=\"1.0\"><dict><key>Label</key><string>$ID</string><key>ProgramArguments</key><array><string>/usr/bin/open</string><string>$APP</string></array><key>RunAtLoad</key><true/></dict></plist>" > "$AGENT"
    echo "AUTO_ON  It starts at the next login" ;;
  off) trash "$AGENT"; echo "AUTO_OFF" ;;
  *) fail "auto on or auto off" ;;
  esac ;;
report)
  R="$HOME/Desktop/screen3-report.txt"
  { date; sw_vers; echo "== test"; cat "$TLOG"; echo "== app"; tail -80 "$LOG"; ps -Ao pid,%cpu,rss,comm | grep -E '[S]creen3|[W]indowServer'
    echo "== USB"; system_profiler SPUSBDataType | grep -v "Serial Number"; echo "== displays"; system_profiler SPDisplaysDataType | grep -v -i "serial"
    echo "== crashes"; find "$HOME/Library/Logs/DiagnosticReports" -name 'Screen3*' -mtime -2 2>/dev/null; } > "$R" 2>&1
  echo "REPORT_OK  $R" ;;
uninstall) stop; trash "$APP"; trash "$AGENT"; tccutil reset ScreenCapture $ID >/dev/null 2>&1; echo "UNINSTALLED  The app is in the Trash" ;;
*) echo "bash run.sh test | install | smooth | restart | stop | auto on | auto off | report | uninstall" ;;
esac
