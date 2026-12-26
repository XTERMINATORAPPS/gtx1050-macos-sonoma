#!/bin/bash
# Starts the GTX 1050 with its screens at every startup. Installed and run by launchd ("run.sh auto on").
# It stays off when: the Mac started with an EFI without NMTrust, in Safe Mode, on another macOS build, after two starts
# in a row that did not finish, or after WindowServer kept crashing. "run.sh auto on" switches it on again.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
T=/Library/NullMoth/gtx1050; L=$T/auto.txt; TRY=$T/auto.trying; OFF=$T/auto.off; RAN=/var/run/gtx1050-hdmi.ran; EARLY=$T/early
[ "${1:-}" = go ] || exit 0
say() { echo "$(date '+%H:%M:%S') $*" >> "$L"; }
num() { local v; v=$(sysctl -n "$1" 2>/dev/null); echo "${v:-0}"; }
ws() { pgrep -x WindowServer | head -1; }
count() { local n; n=$(ioreg -w0 -r -c "$1" -d "$2" 2>/dev/null | grep -c "$3"); echo "${n:-0}"; }
stop() { say "staying off: $*"; exit 0; }
arm() { [ -f "$EARLY" ] && { printf 0 > "$EARLY"; sync; }; }   # the next startup may begin in the kernel, before WindowServer

BOOT=$(sysctl -n kern.boottime | sed 's/^{ sec = \([0-9]*\).*/\1/')
if [ -e "$RAN" ]; then
  [ "$(stat -f %m "$RAN")" -lt "${BOOT:-0}" ] || exit 0      # already started since the last restart
  rm -f /var/run/gtx1050-hdmi.ran
fi
[ -f "$L" ] && mv -f "$L" "$T/auto-before.txt"
: > "$L"; chmod 644 "$L"
say "startup, $(( $(date +%s) - ${BOOT:-0} )) s after power-on"
[ -e "$OFF" ] && stop "$(cat "$OFF")"
[ "$(sw_vers -buildVersion)" = 23J126 ] || stop "macOS is now $(sw_vers -buildVersion), this driver is for 23J126"
[ "$(num kern.safeboot)" = 0 ] || stop "Safe Mode"
[ "$(num debug.nmtrust_routed)" = 2 ] || stop "this EFI has no NMTrust"
N=$(cat "$TRY" 2>/dev/null); case $N in 1|2) ;; *) N=0;; esac
if [ "$N" -ge 2 ]; then
  echo "two starts in a row did not finish" > "$OFF"; rm -f "$TRY"; sync; stop "two starts in a row did not finish"
fi
echo $((N+1)) > "$TRY"; sync
quit() { rm -f "$TRY"; stop "$*"; }                          # nothing was started, so this does not count as a bad start

# The bridge, the list of trusted files, and NVIDIA's device control (NVDC). That one appears only when WindowServer opens
# the outputs, and the driver has to add its plane answer to it, so starting before it is there leaves the screen black.
i=0; k=0
while :; do
  kmutil showloaded --list-only 2>/dev/null | grep com.nullmoth.NVAccel >/dev/null && k=1
  [ $k = 1 ] || kmutil load -b com.nullmoth.NVAccel >/dev/null 2>&1
  [ "$(count NVRMLegacy 1 'class NVRMLegacy')" -ge 1 ] && [ "$(count NVDC 1 'class NVDC')" -ge 1 ] && [ "$(num debug.nmtrust_hashes)" -ge 5 ] && [ $k = 1 ] && break
  i=$((i+1)); [ $i -lt 300 ] || quit "not ready: bridge $(count NVRMLegacy 1 'class NVRMLegacy'), outputs $(count NVDA 1 'class NVDA'), device control $(count NVDC 1 'class NVDC'), trusted files $(num debug.nmtrust_hashes), kext $k"
  sleep 0.3
done
( set -C; : > "$RAN" ) 2>/dev/null || { rm -f "$TRY"; exit 0; }
sleep 3                                                      # WindowServer finishes opening the outputs
LATE=$(count NVDA 2 IOFramebufferUserClient)                 # it looked at the card without its accelerator: it needs a restart
E=$(num debug.nvaccel_early)
direct_off() { sysctl -w debug.nvaccel_direct=0 >/dev/null 2>&1; say "frames go through normal memory: $1"; }   # slower, but as before
[ ! -e "$T/direct.off" ] || direct_off "$(cat "$T/direct.off")"
G=/Library/GPUBundles/nvmtl-allow.txt                         # without this line WindowServer draws with the Intel chip instead
if ! grep -qx WindowServer "$G" 2>/dev/null; then echo WindowServer >> "$G"; say "WindowServer added to the list of programs for the GTX 1050"; fi
[ "$E" = 1 ] && [ "$(count NVAccel 1 'class NVAccel')" -ge 1 ] && LATE=0           # not this time: the kernel had it ready before
R=$("$T/accel-start" screens 2>&1) || { rm -f "$RAN"; quit "$R"; }
P=$(num debug.nvaccel_planes)
case $E in 1) say "the kernel started the driver before WindowServer opened the outputs";; 2) say "the kernel started the driver, but a little late";; -3) say "the kernel did not start the driver: the last time it did, the startup was not finished. To try it again: sudo bash run.sh auto on";; *) say "no start from the kernel this time ($E)";; esac
say "accelerator started. WindowServer: $(ws), had already opened the outputs: $LATE, plane answer: $P, rotation: $(num debug.nvaccel_turn)"
[ "$P" = 1 ] || { rm -f "$TRY"; stop "the plane answer is not in place ($P), so WindowServer was left alone"; }

pipes() { count NVAccel 2 IOAccelDisplayPipeUserClient2; }
restart_ws() {
  local old n=0; old=$(ws); [ -n "$old" ] || return
  killall -HUP WindowServer
  while [ $n -lt 40 ]; do
    sleep 1; n=$((n+1)); [ "$(ws)" = "$old" ] || { say "WindowServer restarted once: $old -> $(ws)"; return; }
    [ $n = 8 ] && killall -TERM WindowServer; [ $n = 16 ] && killall -KILL WindowServer
  done
  say "WindowServer did not restart"
}
if [ "$LATE" -gt 0 ]; then
  sleep 1; restart_ws
else
  i=0; j=0
  while [ $i -lt 14 ] && [ $j -lt 120 ] && [ "$(pipes)" = 0 ]; do sleep 1; j=$((j+1)); [ -z "$(ws)" ] || i=$((i+1)); done
  if [ "$(pipes)" = 0 ]; then say "WindowServer does not use the outputs yet"; restart_ws
  elif [ "$E" = 1 ] && [ "$(count NVDA 3 'class AppleDisplay')" -gt 0 ]; then
    i=0; while [ $i -lt 20 ] && [ "$(num debug.nvaccel_iop_ok)" = 0 ]; do sleep 1; i=$((i+1)); done
    if [ "$(num debug.nvaccel_iop_ok)" = 0 ]; then say "outputs in use but no frames"; restart_ws; fi
  fi
fi

# watch: a crashing WindowServer switches this off and restarts the Mac
bad() { # the file "early" stays at 1, so the driver does not start in the kernel either
  say "$*: switching the automatic start off and restarting the Mac"
  echo "$*" > "$OFF"; rm -f "$TRY"
  log show --last 3m --style compact --predicate 'process == "WindowServer" OR eventMessage CONTAINS "NVAccel"' 2>/dev/null | cut -c1-300 | tail -200 >> "$L"
  sync; /sbin/shutdown -r now; exit 0
}
result() {
  local f v="screen works"; f=$(num debug.nvaccel_iop_ok)
  [ "$f" -gt 0 ] || { v="NO FRAMES"; [ "$(count NVDA 3 'class AppleDisplay')" -gt 0 ] || v="no screen on HDMI"; }
  say "$v: $(pipes) outputs in use, $f frames shown, $(num debug.nvaccel_iop_fail) refused"
}
good() { [ "$(num debug.nvaccel_iop_ok)" -gt 0 ] || [ "$(count NVDA 3 'class AppleDisplay')" = 0 ]; }
turned() { # a saved rotation is in the settings before this driver is there: set it once more if it did not arrive
  local want now a
  [ "$(count NVDA 3 'class AppleDisplay')" -gt 0 ] || return
  want=$(ioreg -w0 -r -c NVDA -d 1 2>/dev/null | sed -n 's/.*"IOFBTransform" = \([0-9]*\).*/\1/p' | awk '$1 > 0 {print $1; exit}'); now=$(num debug.nvaccel_turn_now)
  case ${want:-0} in 48) a=90;; 96) a=180;; 80) a=270;; *) return;; esac
  if [ "$now" = "$want" ]; then say "rotation: $a degrees"; return; fi
  say "rotation: $a degrees is saved but not on the screen ($now), setting it again"
  "$T/rotate" 0 >> "$L" 2>&1; sleep 6; "$T/rotate" $a >> "$L" 2>&1; sleep 4
  say "rotation now: $(num debug.nvaccel_turn_now) (wanted $want)"
}
old=$(ws); starts=0; gone=0; i=0
while [ $i -lt 60 ]; do
  sleep 3; i=$((i+1)); now=$(ws)
  if [ -z "$now" ]; then gone=$((gone+1)); else gone=0; fi
  if [ -n "$now" ] && [ "$now" != "$old" ]; then [ -z "$old" ] || { starts=$((starts+1)); say "WindowServer started again ($starts): $now"; }; old=$now
    [ $starts != 2 ] || [ -e "$T/direct.off" ] || { echo "WindowServer crashed twice" > "$T/direct.off"; direct_off "WindowServer crashed twice"; }; fi
  [ $starts -lt 4 ] || bad "WindowServer kept crashing"
  [ $gone -lt 25 ] || bad "WindowServer did not come back"
  [ $i = 5 ] && { result; turned; }
  [ $i = 8 ] && [ "$E" != -3 ] && [ $starts = 0 ] && [ -n "$now" ] && good && arm
  if [ $i = 25 ] && [ $starts = 0 ]; then rm -f "$TRY"; sync; result; fi
done
rm -f "$TRY"; sync
result; say "done"
