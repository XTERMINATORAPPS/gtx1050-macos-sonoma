#!/bin/bash
# Started by "run.sh hdmi": restarts WindowServer once (this logs you out) and watches it for four minutes.
# If WindowServer keeps crashing or does not come back, it restarts the Mac: the accelerator never starts by itself,
# so everything is as before.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
OUT=/Library/NullMoth/gtx1050/hdmi-watch.txt
say() { echo "$(date '+%H:%M:%S') $*" >> "$OUT"; }
counts() { sysctl debug.nmtrust_allowed debug.nvaccel_iop_ok debug.nvaccel_iop_ok_h0 debug.nvaccel_iop_fail debug.nvaccel_iop_empty debug.nvaccel_iop_wait debug.nvaccel_iop_blank debug.nvaccel_planes_heads 2>&1 | tr '\n' ' '; }
giveup() {
  say "$*: restarting the Mac"
  log show --last 3m --style compact --predicate 'process == "WindowServer" OR eventMessage CONTAINS "NVAccel" OR eventMessage CONTAINS "nmtrust"' 2>/dev/null | cut -c1-300 | tail -300 >> "$OUT"
  sync; /sbin/shutdown -r now; exit 0
}
[ "${1:-}" = go ] || exit 0
# once per startup: this must never log anyone out a second time
ONCE=/var/run/gtx1050-hdmi.ran
( set -C; : > "$ONCE" ) 2>/dev/null || exit 0
: > "$OUT"; chmod 644 "$OUT"
say "watcher started by ${3:-?}"
sleep "${2:-6}"
old=$(pgrep -x WindowServer | head -1); starts=0; gone=0
say "WindowServer was $old. $(counts)"; sync
killall -HUP WindowServer 2>> "$OUT"
i=0
while [ $i -lt 80 ]; do
  sleep 3; i=$((i+1))
  now=$(pgrep -x WindowServer | head -1)
  if [ -z "$now" ]; then gone=$((gone+1)); else gone=0; fi
  if [ -n "$now" ] && [ "$now" != "$old" ]; then starts=$((starts+1)); old=$now; say "WindowServer started ($starts): $now"; fi
  if [ $starts = 0 ] && [ -n "$now" ]; then
    case $i in
    4) say "it ignored HUP, trying TERM"; killall -TERM WindowServer 2>> "$OUT";;
    8) say "it ignored TERM, trying KILL"; killall -KILL WindowServer 2>> "$OUT";;
    esac
  fi
  [ $starts -lt 4 ] || giveup "WindowServer keeps crashing"
  [ $gone -lt 25 ] || giveup "WindowServer did not come back"
  if [ $((i % 5)) = 0 ]; then say "$(counts)"; sync; fi
done
say "done: WindowServer started $starts time(s). $(counts)"; sync
