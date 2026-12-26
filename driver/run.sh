#!/bin/bash
# GTX 1050 on macOS 14.8.2: Metal, and the HDMI screen drawn by the card. EXPERIMENTAL.
#   sudo bash run.sh install /Volumes/USB   build, check, install, add NMTrust to the USB stick's EFI; then restart from the stick
#   sudo bash run.sh hdmi                   start it (or go on, if it already runs) with the HDMI screen until the next restart (logs you out once)
#   sudo bash run.sh auto on|off            start it by itself at every startup, or not any more
#   sudo bash run.sh replug                 checks unplugging and plugging HDMI back in, step by step
#   sudo bash run.sh rotate 0|90|180|270   turns the HDMI screen, if System Settings cannot
#   sudo bash run.sh fps                    measures how smooth the HDMI screen is, while you move a window on it
#   sudo bash run.sh test                   Metal test only, no screen
#   sudo bash run.sh report                 collect what happened (after hdmi, or after a crash)
#   sudo bash run.sh ssd /Volumes/USB       start without the stick: puts the stick's OpenCore folder on the SSD, after a backup
#   sudo bash run.sh sound                  checks sound over HDMI
#   sudo bash run.sh ssd undo               puts the SSD's old OpenCore folder back
#   sudo bash run.sh uninstall [/Volumes/USB]   remove everything but the bridge, and NMTrust from the stick
# The accelerator, bridge, Metal plugin and NMTrust come from NullMoth, github.com/nullmoth/nvidia-macos-driver (GPL-3.0-only),
# changed for Sonoma and NVIDIA's web driver. get-plugin.sh downloads NullMoth's ready-made plugin and changes one jump, so that
# WindowServer follows the allow list. Vulkan driver: Mesa NVK (MIT). Shader reader: LLVM 21.1.8 (Apache-2.0). Lilu: BSD-3.
set -uo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
HERE=$(cd "$(dirname "$0")" && pwd); LE=/Library/Extensions; GB=/Library/GPUBundles; TOOLS=/Library/NullMoth/gtx1050
PB=/usr/libexec/PlistBuddy; JOB=com.nullmoth.gtx1050-watch; RAN=/var/run/gtx1050-hdmi.ran
AUTO=com.nullmoth.gtx1050-auto; AP=/Library/LaunchDaemons/$AUTO.plist
fail() { echo "   STOP: $*" >&2; exit 1; }
step() { echo "== $*"; }
loaded() { case $(kmutil showloaded --list-only 2>/dev/null) in *"$1"*) return 0;; esac; return 1; }
num() { sysctl -n "$1" 2>/dev/null || echo 0; }
[ "$(id -u)" = 0 ] || fail "run it with sudo"
cd "$HERE" || exit 1
U=${SUDO_USER:-root}
OUT="$HERE/gtx1050-report.txt"

once() { # shows a repeated log line once, with how often it came
  awk '{t=$0; sub(/^[^ ]+ [^ ]+ /,"",t); gsub(/\[[0-9]+:[0-9a-f]+\]/,"",t); if (!(t in n)) {o[++k]=t; f[t]=$0} n[t]++}
       END {for (i=1;i<=k;i++) print f[o[i]] (n[o[i]]>1 ? "   (x" n[o[i]] ")" : "")}'
}
report() {
  { echo "== $(sw_vers -productVersion) $(sw_vers -buildVersion)  $(date)"
    echo "== kexts"; kmutil showloaded --list-only 2>/dev/null | grep -iE 'nullmoth|nvidia|lilu'
    echo "== trust"; sysctl debug.nmtrust_routed debug.nmtrust_hashes debug.nmtrust_allowed debug.nmtrust_elsewhere 2>&1
    echo "== watch"; cat "$TOOLS/hdmi-watch.txt" 2>&1; ls -l "$RAN" 2>&1; cat "$TOOLS/launch.txt" 2>/dev/null
    launchctl print system/$JOB 2>&1 | grep -E 'state|runs|last exit|pid|Could not' ; ps -axo pid,etime,command | grep '[h]dmi-watch'
    echo "== automatic start"; ls -l "$AP" 2>&1; for f in early direct.off auto.off auto.trying auto.txt auto-before.txt; do [ -f "$TOOLS/$f" ] && { echo "-- $f"; tail -60 "$TOOLS/$f"; }; done
    launchctl print system/$AUTO 2>&1 | grep -E 'state =|runs|last exit|Could not'
    echo "== prepared drawing code"; for d in $(find /private/var/folders -maxdepth 5 -type d -path '*/C/WindowServer' 2>/dev/null); do find "$d" -maxdepth 2 \( -name '*cache' -o -name 'nvmtl-mesa' \) -exec sh -c 'echo "$(find "$1" -type f | wc -l) files, $(du -sk "$1" | cut -f1) KB, newest $(find "$1" -type f -exec stat -f %Sm {} + | tail -1): $1"' _ {} \;; done
    echo "== sound"; sysctl debug.nmtrust_hda 2>&1; ioreg -w0 -r -n HDAU | cut -c1-200 | head -60; system_profiler SPAudioDataType 2>/dev/null
    echo "== counters"; sysctl debug 2>/dev/null | grep -E 'nvaccel_(early|direct|link|show|gap|surface_gpu|iop|planes|reli|turn|heads|vm_(alloc|dealloc|refused)|headless|res_)|nvaccelfb'
    echo "== accelerator"; ioreg -w0 -r -c NVAccel -d 1 | cut -c1-300 | grep -vE 'Statistics|IOReportLegend' | head -40
    echo "== outputs"; ioreg -w0 -r -c NVDA -d 1 | grep -E 'class NVDA|IOAccel|DependentIndex|CurrentPixel|IOFBTransform|IOFBProbeOptions|IOFBScalerInfo' | cut -c1-200
    echo "== WindowServer"; pgrep -lx WindowServer; lsof -p "$(pgrep -x WindowServer | head -1)" 2>/dev/null | grep GPUBundles
    echo "== kernel"
    log show --last 20m --style compact --predicate 'process == "kernel" AND (eventMessage CONTAINS "NVAccel" OR eventMessage CONTAINS "NVRMLegacy" OR eventMessage CONTAINS "nmtrust" OR eventMessage CONTAINS "Library Validation" OR eventMessage CONTAINS "Xid" OR eventMessage CONTAINS "GPU Restart")' 2>/dev/null | grep -vE 'cfg\+0x|createUserGPUTask' | cut -c1-330 | once | tail -300
    echo "== transactions"
    log show --last 20m --style compact --predicate 'process == "kernel" AND sender == "IOAcceleratorFamily2"' 2>/dev/null | grep -v display_change_handler | cut -c1-300 | once | tail -80
    echo "== WindowServer log"
    W=$(pgrep -x WindowServer | head -1)
    S=$(date -j -v-3S -f '%a %b %d %T %Y' "$(ps -o lstart= -p "$W" | sed 's/^ *//; s/ *$//; s/  */ /g')" '+%Y-%m-%d %H:%M:%S' 2>/dev/null)
    log show --start "$S" --info --style compact --predicate "processID == $W AND subsystem != \"com.apple.iohid\" AND (sender == \"IOPresentment\" OR sender == \"CoreDisplay\" OR sender == \"IOAccelerator\" OR eventMessage CONTAINS \"NullMoth\" OR eventMessage CONTAINS[c] \"metal\" OR eventMessage CONTAINS[c] \"error\" OR eventMessage CONTAINS[c] \"fail\")" 2>/dev/null | grep -vE 'InstallTiming|Attempting to install timing' | cut -c1-330 | once > /var/tmp/gtx1050-ws.txt
    head -250 /var/tmp/gtx1050-ws.txt; echo "-- end of the list:"; tail -60 /var/tmp/gtx1050-ws.txt
    for f in /Library/Logs/DiagnosticReports/*.panic /Library/Logs/DiagnosticReports/Kernel*.ips /Library/Logs/DiagnosticReports/{WindowServer,nvmtltest}*.ips; do
      [ -f "$f" ] && [ -n "$(find "$f" -mmin -60 2>/dev/null)" ] && { echo "== $f"; head -c 30000 "$f"; echo; }
    done
    [ -f plugin.log ] && { echo "== plugin (test)"; tail -200 plugin.log | cut -c1-300; }
    [ -f driver.log ] && { echo "== driver (test)"; tail -100 driver.log | cut -c1-300; }
  } > "$OUT" 2>&1
  chown "$U" "$OUT" 2>/dev/null
  echo "REPORT_SAVED  Send me gtx1050-report.txt from this folder"
}

stick() { # checks a USB stick's EFI, sets VOL and CFG
  VOL=${1%/}; CFG="$VOL/EFI/OC/config.plist"
  [ -n "$VOL" ] && [ -f "$CFG" ] || fail "no EFI/OC/config.plist on '$VOL'. Give the USB stick, for example /Volumes/USB"
  case $(diskutil info "$VOL") in *"Device Location:"*External*) ;; *) fail "$VOL is not an external disk. Your normal EFI stays as it is";; esac
  plutil -lint "$CFG" >/dev/null || fail "config.plist on $VOL is not valid"
}
kext_index() { # where a kext is in OpenCore's list
  local i=0 p
  while p=$($PB -c "Print :Kernel:Add:$i:BundlePath" "$1" 2>/dev/null); do [ "$p" = "$2" ] && { echo $i; return 0; }; i=$((i+1)); done
  return 1
}

# ---- the SSD's own EFI partition
info() { diskutil info "$1" 2>/dev/null | sed -n "s/^ *$2: *//p" | head -1; }
OPENED=""; TMPDIR=${TMPDIR:-/var/tmp}
closed() { local d; for d in $OPENED; do diskutil unmount "$d" >/dev/null 2>&1; done; OPENED=""; }
opened() { # partition: mounts it if needed, sets MP
  MP=$(info "$1" "Mount Point")
  case $MP in /*) return 0;; esac
  diskutil mount "$1" >/dev/null 2>&1 || return 1
  OPENED="$OPENED $1"; MP=$(info "$1" "Mount Point"); case $MP in /*) return 0;; esac; return 1
}
find_ssd() { # folder that has to be there, disk of the stick, partition the user named: sets ESP and MP
  local d f=""
  for d in ${3:-$(diskutil list | awk '$2 == "EFI" {print $NF}')}; do
    d=${d#/dev/}; [ -z "$2" ] || [ "$(info "$d" "Part of Whole")" != "$2" ] || continue
    opened "$d" || continue
    [ -f "$MP/$1" ] && f="$f $d"
  done
  set -- $f
  [ $# -gt 0 ] || { closed; fail "found no EFI partition with OpenCore ($d) besides the stick. Nothing was changed. Send me the output of: diskutil list"; }
  [ $# -eq 1 ] || { closed; fail "more than one disk has OpenCore: $*. Nothing was changed. Name the right one, for example: sudo bash run.sh ssd /Volumes/USB $1"; }
  ESP=$1; opened "$ESP" || fail "could not open $ESP"
}
same() { # two folders, without Finder's leftovers and what is named after them
  diff -rq "$1" "$2" 2>&1 | grep -vE '/?\._|: \._|\.DS_Store|\.before-' | grep -vE "${3:-^$}"
}
# --- a small EFI partition: only the files that differ. The old ones go to OC.before-gtx1050, new names to its list gtx1050-added
few_list() { # OpenCore folder of the stick, the one of the SSD: files that are not the same (the config is handled apart)
  ( cd "$1" && find . -type f ! -name '._*' ! -name '.DS_Store' ! -name '*.before-*' ! -path ./config.plist | sed 's|^\./||' ) | while IFS= read -r f; do cmp -s "$1/$f" "$2/$f" || printf '%s\n' "$f"; done
}
few_back() { # EFI folder
  local E=$1 O="$1/OC.before-gtx1050" f ok=0
  ( cd "$O" && find . -type f ! -name gtx1050-added ! -name '._*' | sed 's|^\./||' ) > "$TMPDIR/few.old" || return 1
  while IFS= read -r f; do cp "$O/$f" "$E/OC/$f" && cmp -s "$O/$f" "$E/OC/$f" || { echo "   could not put back $f"; ok=1; }; done < "$TMPDIR/few.old"
  while IFS= read -r f; do
    [ -n "$f" ] || continue
    rm -f "$E/OC/$f"; f=$(dirname "$f"); while [ "$f" != . ] && rmdir "$E/OC/$f" 2>/dev/null; do f=$(dirname "$f"); done
  done < "$O/gtx1050-added"
  rm -f "$E/OC/config.new"; sync
  [ $ok = 0 ] && rm -rf "$O"; return $ok
}
again() { sync; diskutil unmount "$ESP" >/dev/null 2>&1 && diskutil mount "$ESP" >/dev/null 2>&1; opened "$ESP"; }    # so files are read back from the disk
few() { # stick's OC, temporary folder with list and new config, backup of the EFI folder
  local S=$1 W=$2 B=$3 O f
  E="$MP/EFI"; O="$E/OC.before-gtx1050"
  back() { [ -f "$MP/EFI/OC.before-gtx1050/gtx1050-added" ] && few_back "$MP/EFI"; closed; fail "$* The SSD was put back as it was"; }
  if [ ! -d "$O" ]; then
    mkdir "$O" && : > "$O/gtx1050-added" && cp "$E/OC/config.plist" "$O/config.plist" && cmp -s "$B/OC/config.plist" "$O/config.plist" || { rm -rf "$O"; closed; fail "could not keep the old config. The SSD is as it was"; }
  fi
  if [ -f "$O/gtx1050-added" ]; then
    while IFS= read -r f; do
      [ ! -f "$O/$f" ] && ! grep -qxF "$f" "$O/gtx1050-added" || continue
      if [ -f "$E/OC/$f" ]; then mkdir -p "$(dirname "$O/$f")" && cp "$E/OC/$f" "$O/$f" && cmp -s "$E/OC/$f" "$O/$f" || back "could not keep the old $f."
      else printf '%s\n' "$f" >> "$O/gtx1050-added" || back "could not write to the SSD."; fi
    done < "$W/list"
  fi
  sync
  while IFS= read -r f; do mkdir -p "$(dirname "$E/OC/$f")" && cp "$S/$f" "$E/OC/$f" || back "could not copy $f."; done < "$W/list"
  cp "$W/c.plist" "$E/OC/config.new" || back "could not copy the config."
  again || fail "$ESP does not open again. The SSD still has its old config"
  E="$MP/EFI"
  [ -z "$(few_list "$S" "$E/OC")" ] && cmp -s "$W/c.plist" "$E/OC/config.new" || back "the copy is not the same as the original."
  echo "   every file was read back and is right"
  step "4. switch over"
  mv -f "$E/OC/config.new" "$E/OC/config.plist" && cmp -s "$W/c.plist" "$E/OC/config.plist" || back "could not switch to the new config."      # from here on it starts the new way
}
ssd_undo() {
  find_ssd EFI/OC.before-gtx1050/config.plist "" "${1:-}"
  local E="$MP/EFI"
  step "putting the old OpenCore folder back on $ESP"
  if [ -f "$E/OC.before-gtx1050/gtx1050-added" ]; then
    few_back "$E" || { closed; fail "not everything could be put back. Run this again, or send me the lines above. The stick still starts the Mac"; }
    [ ! -f "$E/BOOT/BOOTx64.before-gtx1050" ] || mv -f "$E/BOOT/BOOTx64.before-gtx1050" "$E/BOOT/BOOTx64.efi"
    sync; closed
    echo "SSD_UNDONE  The SSD starts the way it did before. The stick still works as well"; return 0
  fi
  mv "$E/OC" "$E/OC.gtx1050" && mv "$E/OC.before-gtx1050" "$E/OC" || { [ -d "$E/OC" ] || mv "$E/OC.gtx1050" "$E/OC"; closed; fail "could not swap the folders. The SSD is as it was"; }
  [ ! -f "$E/BOOT/BOOTx64.before-gtx1050" ] || mv -f "$E/BOOT/BOOTx64.before-gtx1050" "$E/BOOT/BOOTx64.efi"
  rm -rf "$E/OC.gtx1050"; sync; closed
  echo "SSD_UNDONE  The SSD starts the way it did before. The stick still works as well"
}
ssd() {
  local E new old free need args was a now small="" A=7C436110-AB2A-4BBB-A880-FE41995C9F82
  stick "$1"
  step "1. checks"
  [ -f "$VOL/EFI/OC/OpenCore.efi" ] || fail "no OpenCore.efi on the stick"
  kext_index "$CFG" NMTrust.kext >/dev/null || fail "NMTrust is not on this stick. Run install first"
  [ "$(num debug.nmtrust_routed)" = 2 ] && [ "$(num debug.nvaccel_iop_ok)" -gt 0 ] || fail "start from the stick first, with the HDMI screen working. Only what works now is copied"
  find_ssd EFI/OC/config.plist "$(info "$VOL" "Part of Whole")" "${2:-}"
  E="$MP/EFI"
  plutil -lint "$E/OC/config.plist" >/dev/null || { closed; fail "the config on the SSD is not valid. Nothing was changed"; }
  echo "   stick: $VOL    SSD: $ESP ($(info "$(info "$ESP" "Part of Whole")" "Device \/ Media Name"))"
  echo "   its EFI folder has: $(ls "$E" | tr '\n' ' ')"
  need=$(( $(du -sk "$VOL/EFI/OC" | cut -f1) + 2048 )); free=$(df -k "$MP" | awk 'NR==2 {print $4}')
  W=$(mktemp -d /var/tmp/gtx1050.XXXXXX) || { closed; fail "mktemp. Nothing was changed"; }
  if [ "$free" -le "$need" ]; then      # no room for a second OpenCore folder next to the old one
    small=1; few_list "$VOL/EFI/OC" "$E/OC" > "$W/list"
    need=$(( $(while IFS= read -r a; do du -k "$VOL/EFI/OC/$a" "$E/OC/$a" 2>/dev/null; done < "$W/list" | awk '{s += $1} END {print s + 0}') + 3072 ))
    [ "$free" -gt "$need" ] || { rm -rf "$W"; closed; fail "not enough space on $ESP: $((need/1024)) MB needed, $((free/1024)) MB free. Nothing was changed"; }
    echo "   little space there ($((free/1024)) MB), so only what differs is copied: the config and $(grep -c . "$W/list") files, $((need/1024)) MB at most"
    sed 's/^/      /' "$W/list" | head -40
  fi
  echo "   Only its OC folder is changed. The rest stays. From then on the Mac always starts with the lowered security"
  printf '   Type SSD to go on: '; read -r a < "${TTY:-/dev/tty}" || a=""
  [ "$a" = SSD ] || { rm -rf "$W"; closed; echo "   Nothing was changed"; exit 1; }

  step "2. backup"
  now=$(date +%Y%m%d-%H%M%S); BK=/Library/GTX1050-EFI-backup/$now
  mkdir -p "$BK" && cp -RX "$E" "$BK/" && [ -z "$(same "$E" "$BK/EFI")" ] || { closed; fail "the backup is not complete. Nothing was changed"; }
  chmod 700 /Library/GTX1050-EFI-backup
  echo "   on this Mac: $BK"
  if [ "$(df -k "$VOL" | awk 'NR==2 {print $4}')" -gt $(( $(du -sk "$E" | cut -f1) + 2048 )) ]; then
    mkdir -p "$VOL/SSD-EFI-backup-$now" && cp -RX "$E" "$VOL/SSD-EFI-backup-$now/" && [ -z "$(same "$E" "$VOL/SSD-EFI-backup-$now/EFI")" ] && echo "   on the stick: SSD-EFI-backup-$now" || echo "   note: no second copy on the stick"
  fi

  step "3. copy"
  new="$E/OC.new"; old="$E/OC.before-gtx1050"
  gone() { rm -rf "$new"; sync; closed; fail "$* The SSD is as it was"; }
  rm -rf "$new"; [ -n "$small" ] || cp -RX "$VOL/EFI/OC" "$new" || gone "could not copy."
  [ -n "$small" ] || find "$new" \( -name '._*' -o -name '.DS_Store' -o -name '*.before-*' \) -exec rm -rf {} + 2>/dev/null
  # the start-up text stays off if it was off on the SSD, and the Mac keeps the serial number it has there
  cp "$CFG" "$W/c.plist" || gone "could not read the config."
  was=$($PB -c "Print :NVRAM:Add:$A:boot-args" "$BK/EFI/OC/config.plist" 2>/dev/null); args=$($PB -c "Print :NVRAM:Add:$A:boot-args" "$W/c.plist" 2>/dev/null)
  case " $was " in *" -v "*) ;; *)
    now=""; for a in $args; do [ "$a" = -v ] || now="$now $a"; done
    $PB -c "Set :NVRAM:Add:$A:boot-args ${now# }" "$W/c.plist" || gone "could not write the config.";; esac
  if [ "$($PB -c "Print :PlatformInfo:Generic:SystemSerialNumber" "$BK/EFI/OC/config.plist" 2>/dev/null)" != "$($PB -c "Print :PlatformInfo:Generic:SystemSerialNumber" "$W/c.plist" 2>/dev/null)" ]; then
    plutil -extract PlatformInfo xml1 -o "$W/id.plist" "$BK/EFI/OC/config.plist" && plutil -replace PlatformInfo -xml "$(sed -e '/<?xml/d' -e '/<!DOCTYPE/d' -e 's/<plist[^>]*>//' -e 's/<\/plist>//' "$W/id.plist")" "$W/c.plist" || gone "could not keep the serial number."
    echo "   the SSD's own serial number is kept"
  fi
  plutil -lint "$W/c.plist" >/dev/null && kext_index "$W/c.plist" NMTrust.kext >/dev/null || gone "the new config is not valid."
  if [ -n "$small" ]; then few "$VOL/EFI/OC" "$W" "$BK/EFI"; else
  cp "$W/c.plist" "$new/config.plist" || gone "could not write the config."
  sync; diskutil unmount "$ESP" >/dev/null 2>&1 && diskutil mount "$ESP" >/dev/null 2>&1    # read back from the disk, not from memory
  opened "$ESP" || fail "$ESP does not open again. Its OC folder was not changed yet"
  E="$MP/EFI"; new="$E/OC.new"; old="$E/OC.before-gtx1050"
  a=$(same "$VOL/EFI/OC" "$new" 'config\.plist'); [ -z "$a" ] && cmp -s "$W/c.plist" "$new/config.plist" || { echo "$a" | head -5; gone "the copy is not the same as the original."; }
  echo "   every file was read back and is right"

  step "4. switch over"
  if [ -d "$old" ]; then rm -rf "$E/OC.prev"; mv "$E/OC" "$E/OC.prev" || gone "could not rename."; a="$E/OC.prev"; else mv "$E/OC" "$old" || gone "could not rename."; a="$old"; fi
  mv "$new" "$E/OC" || { mv "$a" "$E/OC"; gone "could not rename."; }
  fi
  # the small starter in EFI/BOOT only has to change with OpenCore itself, and only if it is OpenCore's
  if ! cmp -s "$BK/EFI/OC/OpenCore.efi" "$E/OC/OpenCore.efi" && [ -f "$VOL/EFI/BOOT/BOOTx64.efi" ] && [ -f "$E/BOOT/BOOTx64.efi" ] \
     && perl -0777 -ne 'exit(!/O\0p\0e\0n\0C\0o\0r\0e\0/)' "$E/BOOT/BOOTx64.efi"; then
    [ -f "$E/BOOT/BOOTx64.before-gtx1050" ] || cp "$E/BOOT/BOOTx64.efi" "$E/BOOT/BOOTx64.before-gtx1050"
    cp "$VOL/EFI/BOOT/BOOTx64.efi" "$E/BOOT/BOOTx64.efi" && cmp -s "$VOL/EFI/BOOT/BOOTx64.efi" "$E/BOOT/BOOTx64.efi" || { cp "$BK/EFI/BOOT/BOOTx64.efi" "$E/BOOT/BOOTx64.efi"; echo "   note: the starter in EFI/BOOT stayed the old one"; }
  fi
  [ -z "$(few_list "$VOL/EFI/OC" "$E/OC")" ] && cmp -s "$W/c.plist" "$E/OC/config.plist" || echo "   WARNING: the folder does not look right. Run: sudo bash run.sh ssd undo"
  rm -rf "$W" "$E/OC.prev"; sync; closed
  echo "SSD_OK  Shut down, take the stick out and start normally. Keep the stick as it is: it is your way in if something goes wrong"
}

start_accel() { # "screens" or nothing
  V=$(kmutil showloaded --list-only 2>/dev/null | grep com.nullmoth.NVRMLegacy)
  case $V in *1.3.0*) ;; "") fail "the bridge is not loaded. Run install, allow it in Privacy & Security, restart";; *) fail "the old bridge is still loaded. Restart first";; esac
  [ -x "$TOOLS/accel-start" ] && [ -x "$TOOLS/nvmtltest" ] || fail "run install first"
  sync
  loaded com.nullmoth.NVAccel || kmutil load -b com.nullmoth.NVAccel > load.log 2>&1
  loaded com.nullmoth.NVAccel || { tail -4 load.log; fail "its kext did not load"; }
  sync
  "$TOOLS/accel-start" "$@" || { report; exit 1; }
  sync
}

case "${1:-}" in
report) report; exit 0;;
ssd)
  case "${2:-}" in undo) ssd_undo "${3:-}";; "") fail "give the USB stick, for example: sudo bash run.sh ssd /Volumes/USB";; *) ssd "$2" "${3:-}";; esac
  exit 0;;
sound)
  S=$(num debug.nmtrust_hda)
  case $S in
  1) echo "   Apple's audio driver knows the GTX 1050's sound part";;
  -1) echo "   the place to change in Apple's audio driver was not found";;
  -2) echo "   switched off with the boot argument -nmtrustnohda";;
  *) echo "   not active ($S). Did you install version 14 and start from the stick?";;
  esac
  T=$(ioreg -w0 -r -n HDAU)
  case $T in *AppleHDAController*) echo "   the driver started on it";; *) echo "   the driver did not start on it";; esac
  case $T in *IOHDACodecDevice*) echo "   its HDMI sound chip answers";; *) echo "   no HDMI sound chip answered";; esac
  report >/dev/null
  { echo "== sound, everything that was logged"; ioreg -w0 -l -r -n HDAU | cut -c1-600
    ioreg -w0 -l -p IOService -n GFX0 -r -d 2 | grep -vE 'vbios|NVPM' | cut -c1-400 | grep -E '\+-o|connector|hda|audio'
    ioreg -lw0 | grep IODisplayEDID
    log show --last boot --info --debug --style compact --predicate 'process == "kernel" AND (sender CONTAINS "HDA" OR sender CONTAINS "IOAudio" OR sender CONTAINS "AppleALC" OR eventMessage CONTAINS "nmtrust" OR eventMessage CONTAINS "HDAU")' 2>/dev/null | grep -vE 'streamFormat->|validateFormat' | cut -c1-300 | once | head -1500; } >> "$OUT" 2>&1
  chown "$U" "$OUT" 2>/dev/null
  case $(system_profiler SPAudioDataType) in
  *"Transport: HDMI"*|*"Transport: DisplayPort"*) echo "SOUND_OK  macOS has an HDMI output now. Choose the screen in System Settings > Sound > Output and play something";;
  *) echo "SOUND_NOT_YET  No HDMI output. Is the screen with speakers plugged in? Send me gtx1050-report.txt from this folder";;
  esac
  exit 0;;
fps)
  sysctl -n debug.nvaccel_direct_rows >/dev/null 2>&1 || fail "version 12 of the driver is not running. Run install, restart from the stick, and try again"
  F="$HERE/fps.txt"; C="show_frames show_us show_wait_us show_pieces show_all show_late gap_1 gap_2 gap_3 gap_more"
  cnt() { local c; for c in $C; do printf '%s ' "$(num "debug.nvaccel_$c")"; done; }
  measure() { # name, seconds
    sysctl -w debug.nvaccel_show_max_us=0 debug.nvaccel_show_wait_max_us=0 >/dev/null
    local a b; a=$(cnt); sleep "$2"; b=$(cnt)
    echo "$a $b" | awk -v n="$1" -v s="$2" -v m="$(num debug.nvaccel_show_max_us)" -v w="$(num debug.nvaccel_show_wait_max_us)" '{for (i=1;i<=10;i++) d[i]=$(i+10)-$i; f=d[1]?d[1]:1; g=d[7]+d[8]+d[9]+d[10]; if (!g) g=1
      printf "%s: %.1f frames a second. On time %.0f%%, one refresh late %.0f%%, two %.0f%%, more %.0f%%. Written in %.1f ms (longest %.1f), waited %.1f ms (longest %.1f), %.0f%% of the picture, %d dropped\n",
        n, d[1]/s, 100*d[7]/g, 100*d[8]/g, 100*d[9]/g, 100*d[10]/g, d[2]/f/1000, m/1000, d[3]/f/1000, w/1000, d[5]?100*d[4]/d[5]:0, d[6]}'
  }
  : > "$F"
  step "Put a window on the HDMI screen and keep moving it around in circles, without stopping, until this says DONE"
  printf '   Starting in '; for i in 5 4 3 2 1; do printf '%s ' $i; sleep 1; done; echo
  way() { echo "   frames on the card: $(num debug.nvaccel_direct_frames), $(num debug.nvaccel_direct_trust)"; echo "   $(num debug.nvaccel_direct_did)"; }
  way >> "$F"; measure "moving a window" 10 | tee -a "$F"; way | tee -a "$F"
  sysctl -n debug.nvaccel_direct_rows | tr ';' '\n' | sed 's/^ */   /' | tee -a "$F"
  echo "   connection: $(num debug.nvaccel_link)" | tee -a "$F"
  echo "   keep moving it, 6 more seconds..."
  W=$(pgrep -x WindowServer | head -1)
  spindump "$W" 5 2 -onlyTarget -o "$F.spin" >/dev/null 2>&1; [ -s "$F.spin" ] || sample "$W" 5 2 -file "$F.spin" >/dev/null 2>&1
  echo "   DONE, you can stop. Making the report, this takes a minute"
  report >/dev/null
  { echo "== smoothness"; cat "$F"; echo "== where WindowServer spent its time"; head -c 3000000 "$F.spin" 2>/dev/null | cut -c1-220; } >> "$OUT" 2>&1
  rm -f "$F" "$F.spin"; chown "$U" "$OUT" 2>/dev/null
  echo "FPS_DONE  Send me gtx1050-report.txt from this folder"; exit 0;;
rotate)
  [ "$(num debug.nvaccel_turn)" = 1 ] || fail "rotation is not active ($(num debug.nvaccel_turn)). Run install, restart from the stick, and try again. If it stays like this, send me: sudo bash run.sh report"
  [ -x "$TOOLS/rotate" ] || fail "run install first"
  "$TOOLS/rotate" "${2:-}"; exit $?;;
replug)
  [ -n "$(sysctl -n debug.nvaccel_relit 2>/dev/null)" ] || fail "version 6 of the driver is not running. Run install, restart from the stick, and try again"
  [ "$(num debug.nvaccel_iop_ok)" -gt 0 ] || fail "the HDMI screen shows no picture yet. Start with the screen working"
  T="$HERE/replug.txt"; : > "$T"; B=$(date '+%Y-%m-%d %H:%M:%S')
  note() { echo "$(date '+%H:%M:%S') $*" >> "$T"; }
  state() {
    sysctl -w debug.nvaccel_relight=100 >/dev/null 2>&1 || note "state could not be read"
    note "state $1: frames $(num debug.nvaccel_iop_ok), colour table loaded $(num debug.nvaccel_relit) times, last answer $(num debug.nvaccel_relight_last), events $(num debug.nvaccel_relight_events)"
    ioreg -w0 -r -c NVAccel -d 1 | grep '"NVAccelDisplayState"' >> "$T"
  }
  seen() { local a; while :; do printf '   Is there a picture on the HDMI screen? (y/n) '; read -r a < "${TTY:-/dev/tty}" || { a=n; echo; }; note "$1: $a"
    case $a in [yYoO]*) return 0;; [nN]*) return 1;; esac; done; }
  wait_key() { printf '   %s, then press Return. ' "$1"; read -r _ < "${TTY:-/dev/tty}" || echo; }
  step "Keep this window on the laptop's own screen"
  state working
  wait_key "Unplug HDMI"; note unplugged; echo "   10 seconds..."; sleep 10
  wait_key "Plug HDMI back in"; note "plugged in"; echo "   10 seconds..."; sleep 10
  WAY=""
  if seen "by itself"; then WAY="by itself"; else
    state black
    echo "   Trying 4 ways to bring it back. The screens may flicker."
    step "1 of 4: colour table"; sysctl -w debug.nvaccel_relight=1 >> "$T" 2>&1; sleep 3
    if seen "colour table"; then WAY="colour table"; else
      step "2 of 4: screen signal off and on"; sysctl -w debug.nvaccel_relight=2 >> "$T" 2>&1; sleep 5
      if seen "signal"; then WAY="signal"; else
        step "3 of 4: another resolution and back"
        if [ -x "$TOOLS/modeswitch" ]; then launchctl asuser "$(id -u "$U")" sudo -u "$U" "$TOOLS/modeswitch" >> "$T" 2>&1; else note "no modeswitch"; fi; sleep 3
        if seen "resolution"; then WAY="resolution"; else
          step "4 of 4: both screens off for 8 seconds, then on"; pmset displaysleepnow; sleep 8; caffeinate -u -t 5; sleep 5
          seen "screens off and on" && WAY="screens off and on"
        fi
      fi
    fi
  fi
  state "at the end"; note "result: ${WAY:-nothing brought it back}"
  report >/dev/null
  { echo "== replug test"; cat "$T"
    echo "== replug, everything that was logged"
    log show --start "$B" --info --style compact --predicate '(process == "kernel" AND (eventMessage CONTAINS "NVAccel" OR eventMessage CONTAINS "NVDA" OR eventMessage CONTAINS "Xid" OR sender CONTAINS "NVDA" OR sender == "IOGraphicsFamily")) OR (process == "WindowServer" AND sender == "CoreDisplay")' 2>/dev/null \
      | grep -vE 'GetThermal|^[[:space:]]+[0-9]+ |capabilities|iop: K6|timeline: display_fade' | cut -c1-260 | head -1500
  } >> "$OUT" 2>&1
  rm -f "$T"; chown "$U" "$OUT" 2>/dev/null
  if [ "$WAY" = "by itself" ]; then echo "REPLUG_OK  The picture came back by itself. Send me gtx1050-report.txt anyway"
  elif [ -n "$WAY" ]; then echo "REPLUG_FOUND  This brought it back: $WAY. Send me gtx1050-report.txt"
  else echo "REPLUG_BLACK  Nothing brought it back. Send me gtx1050-report.txt. A restart brings the picture back"; fi
  exit 0;;
uninstall)
  if [ -n "${2:-}" ]; then
    stick "$2"
    if i=$(kext_index "$CFG" NMTrust.kext); then
      cp "$CFG" "$CFG.before-untrust-$(date +%Y%m%d-%H%M%S)" && $PB -c "Delete :Kernel:Add:$i" "$CFG" && plutil -lint "$CFG" >/dev/null || fail "could not edit $CFG"
    fi
    rm -rf "$VOL/EFI/OC/Kexts/NMTrust.kext"; sync; echo "   NMTrust removed from $VOL"
  fi
  launchctl bootout system/$AUTO 2>/dev/null; rm -f "$AP"
  rm -rf "$LE/NVAccel.kext" "$LE/NMTrustList.kext" "$GB/NVMTLDriver.bundle" "$GB/nvmtl" "$GB/nvmtl-allow.txt" "$TOOLS"
  rmdir "$GB" /Library/NullMoth 2>/dev/null
  kmutil install --update-all >/dev/null 2>&1
  echo "REMOVED  Restart to finish."; exit 0;;
test)
  step "1. start the accelerator (only until the next restart)"
  start_accel
  step "2. Metal"
  rm -f plugin.log driver.log gtx1050-metal.bmp
  NVMTL_PROCESS_ENV=1 NVMTL_LOG_PATH="$HERE/plugin.log" NVK_HOST_IMPORT=0 "$TOOLS/nvmtltest" "$HERE/gtx1050-metal.bmp" 2> driver.log
  R=$?
  chown "$U" ./*.log gtx1050-metal.bmp 2>/dev/null
  report
  exit $R;;
hdmi)
  step "1. checks"
  [ ! -e "$RAN" ] || fail "this already ran since the last restart. Restart from the stick first"
  RUNNING=$(ioreg -r -c NVAccel -d 1)
  [ "$(num debug.nmtrust_routed)" = 2 ] || fail "NMTrust is not active. Did you start from the USB stick? If yes, run: sudo bash run.sh report"
  [ "$(num debug.nmtrust_hashes)" -ge 5 ] || fail "NMTrust has no list of our files. Allow the kexts in Privacy & Security and restart, or run: sudo bash run.sh report"
  echo "   macOS trusts $(num debug.nmtrust_hashes) files of the driver"
  [ "$(ioreg -r -c NVDA -d 3 | grep -c 'class AppleDisplay')" -gt 0 ] || fail "no screen on HDMI. Plug it in and switch it on first"
  [ -x "$TOOLS/accel-start" ] || fail "run install first"
  cp hdmi-watch.sh "$TOOLS/hdmi-watch.sh" && chown root:wheel "$TOOLS/hdmi-watch.sh" && chmod 755 "$TOOLS/hdmi-watch.sh" || fail "could not copy the watcher"
  echo "   HDMI screen found"
  step "2. start the accelerator with its screens (only until the next restart)"
  A=$(num debug.nmtrust_allowed)
  printf '# Programs that get the GTX 1050 from Metal, one name per line.\nWindowServer\n' > "$GB/nvmtl-allow.txt"
  if [ -n "$RUNNING" ]; then echo "   it is already running, going on with it"; else start_accel screens; fi
  N=$(ioreg -r -c NVAccel -d 1 | sed -n 's/.*"NVAccelScreens" = //p')
  [ "${N:-0}" -ge 1 ] || { report; fail "no output is attached. Restart from the stick, then run this again"; }
  echo "   $N outputs attached"
  P=$(num debug.nvaccel_planes)
  [ "$P" = 1 ] || { report; fail "the new part that tells macOS about the screen's planes is not active ($P). If you did not restart after install, restart from the stick and run this again. If you did, send me the report"; }
  echo "   macOS will be told that the outputs can show a picture"
  [ -n "$RUNNING" ] && A=0 || sleep 6
  B=$(num debug.nmtrust_allowed)
  [ "$B" -gt "$A" ] || { report; fail "macOS still refuses the driver, so WindowServer was not restarted"; }
  echo "   macOS let the driver in"
  step "3. restart WindowServer. SAVE YOUR WORK NOW: this logs you out"
  launchctl remove com.nullmoth.gtx1050-hdmi 2>/dev/null
  launchctl bootout system/$JOB 2>/dev/null
  cat > "$TOOLS/watch.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>Label</key><string>$JOB</string>
<key>ProgramArguments</key><array><string>/bin/bash</string><string>$TOOLS/hdmi-watch.sh</string><string>go</string><string>20</string><string>launchd</string></array>
<key>RunAtLoad</key><true/>
<key>LaunchOnlyOnce</key><true/>
<key>ProcessType</key><string>Interactive</string>
</dict></plist>
EOF
  chown root:wheel "$TOOLS/watch.plist"; chmod 644 "$TOOLS/watch.plist"
  { launchctl bootstrap system "$TOOLS/watch.plist"; echo "bootstrap: $?"; launchctl kickstart system/$JOB; echo "kickstart: $?"; } > "$TOOLS/launch.txt" 2>&1
  up() { local n=0; while [ $n -lt 6 ]; do [ -e "$RAN" ] && return 0; sleep 1; n=$((n+1)); done; return 1; }
  up || {
    launchctl bootout system/$JOB 2>/dev/null; rm -f /var/run/gtx1050-hdmi.ran
    echo "launchd did not start it, detaching it instead" >> "$TOOLS/launch.txt"
    perl -MPOSIX -e 'exit if fork; POSIX::setsid(); exit if fork; $SIG{HUP}="IGNORE"; chdir "/"; open STDIN,"</dev/null"; open STDOUT,">/dev/null"; open STDERR,">/dev/null"; exec @ARGV' \
      /bin/bash "$TOOLS/hdmi-watch.sh" go 20 detached
    up || { report; fail "the restart step did not start. Nothing else was changed"; }
  }
  echo "   the watcher is running: you will be logged out in about 20 seconds"
  echo "   Log in again and look at the HDMI screen. If both screens stay black for 5 minutes, hold the power button:"
  echo "   the next start is normal again. If it keeps crashing, the Mac restarts by itself."
  echo "   Afterwards, in this folder: sudo bash run.sh report"
  exit 0;;
auto)
  case "${2:-}" in
  on)
    [ "$(sw_vers -buildVersion)" = 23J126 ] || fail "this is made for macOS 14.8.2 (23J126) only"
    [ -x "$TOOLS/accel-start" ] && grep -q nvaccel_planes "$LE/NVAccel.kext/Contents/MacOS/NVAccel" 2>/dev/null || fail "version 3 or later is not installed. Run install first"
    [ -f "$GB/nvmtl-allow.txt" ] || printf '# Programs that get the GTX 1050 from Metal, one name per line.\nWindowServer\n' > "$GB/nvmtl-allow.txt"
    cp auto.sh "$TOOLS/auto.sh" && chown root:wheel "$TOOLS/auto.sh" && chmod 755 "$TOOLS/auto.sh" || fail "could not copy it"
    rm -f "$TOOLS/auto.off" "$TOOLS/auto.trying" "$TOOLS/direct.off"; printf 0 > "$TOOLS/early"; chown root:wheel "$TOOLS/early"; chmod 644 "$TOOLS/early"
    cat > "$AP.new" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>Label</key><string>$AUTO</string>
<key>ProgramArguments</key><array><string>/bin/bash</string><string>$TOOLS/auto.sh</string><string>go</string></array>
<key>RunAtLoad</key><true/>
<key>LaunchOnlyOnce</key><true/>
<key>ProcessType</key><string>Interactive</string>
</dict></plist>
EOF
    plutil -lint "$AP.new" >/dev/null || { rm -f "$AP.new"; fail "the start file is not valid"; }
    chown root:wheel "$AP.new" && chmod 644 "$AP.new" && mv -f "$AP.new" "$AP" || fail "could not write $AP"
    launchctl enable system/$AUTO 2>/dev/null; sync
    echo "AUTO_ON  From the next startup on, the HDMI screen works by itself. Nothing changes until you restart";;
  off)
    launchctl bootout system/$AUTO 2>/dev/null; rm -f "$AP" "$TOOLS/auto.trying" "$TOOLS/early"; sync
    echo "AUTO_OFF  From the next startup on, it no longer starts by itself";;
  *) echo "   use: auto on   or: auto off"; exit 2;;
  esac
  exit 0;;
install) ;;
*) sed -n '3,14p' "$0" | sed 's/^# *//'; exit 2;;
esac

# ---------------------------------------------------------------- install
[ "$(sw_vers -buildVersion)" = 23J126 ] || fail "this is made for macOS 14.8.2 (23J126) only, this is $(sw_vers -buildVersion)"
stick "${2:-}"
bash ./get-plugin.sh || fail "the Metal plugin is missing. Nothing was changed"
[ -d "$LE/NVDAResmanWeb.kext" ] || fail "NVIDIA's driver is not installed (gtx1050-sonoma.sh install)"
L=$(kext_index "$CFG" Lilu.kext) && [ "$($PB -c "Print :Kernel:Add:$L:Enabled" "$CFG")" = true ] || fail "Lilu.kext is not switched on in the stick's OpenCore config. NMTrust needs it. Nothing was changed"
LV=$($PB -c "Print :CFBundleShortVersionString" "$VOL/EFI/OC/Kexts/Lilu.kext/Contents/Info.plist" 2>/dev/null) || fail "no Lilu.kext on the stick"
echo "   stick: $VOL, Lilu $LV"
SDK=$(xcrun --show-sdk-path 2>/dev/null); H="$SDK/System/Library/Frameworks/Kernel.framework/Headers"
[ -f "$H/IOKit/IOUserClient.h" ] || fail "Apple's developer tools are missing the kernel headers (looked in $H)"
WORK=$(mktemp -d /var/tmp/gtx1050.XXXXXX) || fail "mktemp"
trap 'rm -rf "$WORK"' EXIT
xattr -cr . 2>/dev/null
cp -R accel bridge trust "$WORK/" && cp accel-start.c rotate.c modeswitch.c nvmtltest.m loadtest.c check.py hdmi-watch.sh "$WORK/" || fail "copy"
ditto Library "$WORK/Library" || fail "copy"
cd "$WORK" || exit 1

step "1. build"
KDEF=(-arch x86_64 -mmacosx-version-min=14.0 -mkernel -nostdinc -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT)
BASE=("${KDEF[@]}" "-I$H")
CXX=(-fapple-kext -std=c++17 -fno-rtti -fno-exceptions -fno-builtin -fno-common -O2 -Wno-everything)
compile() { # output, source, flags...
  local o=$1 s=$2; shift 2
  xcrun clang++ "${CXX[@]}" "$@" -c "$s" -o "$o" 2> c.err || { grep -E 'error' c.err | head -15 >&2; fail "$(basename "$s") did not compile. Send me the lines above"; }
  nm -u "$o" > c.und
  if grep -q cxa_atexit c.und; then
    xcrun clang++ "${CXX[@]}" "$@" -mllvm -disable-atexit-based-global-dtor-lowering -c "$s" -o "$o" 2> c.err || { grep error c.err | head >&2; fail "$(basename "$s"), second pass"; }
  fi
}
link() { # name, objects...
  local k=$1; shift
  mkdir -p "repo/$k.kext/Contents/MacOS"
  xcrun clang++ -arch x86_64 -mmacosx-version-min=14.0 -fapple-kext -nostdlib -Xlinker -kext "$@" -lkmodc++ -lkmod -lcc_kext \
    -o "repo/$k.kext/Contents/MacOS/$k" 2> l.err || { head -12 l.err >&2; fail "$k did not link. Send me the lines above"; }
}
compile bridge.o bridge/NVRMLegacy.cpp "${BASE[@]}" -Ibridge -Ibridge/nv
xcrun clang "${BASE[@]}" -c bridge/kmod_info.c -o kmod.o 2> k.err || { head -8 k.err >&2; fail "kmod_info"; }
link NVRMLegacy bridge.o kmod.o; cp bridge/Info.plist repo/NVRMLegacy.kext/Contents/
ACC=("${BASE[@]}" -DNM_TAHOE -DNM_NVWEB -Iaccel -Iaccel/accel -Iaccel/accel/iofam -Iaccel/accel/re -Iaccel/nv)
compile accel.o accel/accel/nvrm-accel.cpp "${ACC[@]}"
compile scan.o accel/accel/nvweb_scan.cpp "${ACC[@]}"
link NVAccel accel.o scan.o; cp accel/accel/Info.plist repo/NVAccel.kext/Contents/
TR=("${KDEF[@]}" -Itrust/sdk -Itrust/lilu -DPRODUCT_NAME=NMTrust -DMODULE_VERSION=1.0.0)
compile trust.o trust/nmtrust.cpp "${TR[@]}"
compile plugin.o trust/lilu/plugin_start.cpp "${TR[@]}"
link NMTrust trust.o plugin.o; cp trust/Info.plist repo/NMTrust.kext/Contents/
xcrun clang -O2 -mmacosx-version-min=14.0 accel-start.c -o accel-start -framework IOKit -framework CoreFoundation 2> b.err || { head -8 b.err >&2; fail "accel-start"; }
xcrun clang -O2 -mmacosx-version-min=14.0 rotate.c -o rotate -framework IOKit -framework CoreFoundation 2> b.err || { head -8 b.err >&2; fail "rotate"; }
xcrun clang -O2 -mmacosx-version-min=14.0 modeswitch.c -o modeswitch -framework CoreGraphics -framework CoreFoundation 2> b.err || { rm -f modeswitch; echo "   note: the resolution test did not compile, going on without it"; }
xcrun clang -O2 -fobjc-arc -mmacosx-version-min=14.0 nvmtltest.m -o nvmtltest -framework Metal -framework Foundation 2> b.err || { head -8 b.err >&2; fail "nvmtltest"; }
xcrun clang -O2 -mmacosx-version-min=14.0 loadtest.c -o loadtest 2> b.err || { head -8 b.err >&2; fail "loadtest"; }
echo "   built"

step "2. compare with your macOS"
xcrun python3 -I check.py accel.o accel/tables-23J126.json.gz scan.o || fail "the accelerator does not fit. Nothing was installed. Send me the lines above"

step "3. the Metal files and their fingerprints"
chown -R root:wheel Library; chmod -R go-w Library
for f in Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/air-runtime/*.dylib Library/GPUBundles/nvmtl/*.dylib \
         Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/{*.dylib,nvmtl-air-dis}; do
  codesign -s - -f "$f" >/dev/null 2>&1 || fail "sign $(basename "$f")"
done
codesign -s - -f Library/GPUBundles/NVMTLDriver.bundle >/dev/null 2>&1 || codesign -s - -f Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver >/dev/null 2>&1
B="$WORK/Library/GPUBundles"
./loadtest "$B/NVMTLDriver.bundle/Contents/MacOS/air-runtime/libLLVM.dylib" "$B/NVMTLDriver.bundle/Contents/MacOS/libnvmtl_translate.dylib" \
  "$B/nvmtl/libvulkan_nouveau.dylib" "$B/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver" || fail "one of them does not load. Nothing was installed. Send me the lines above"
mkdir -p repo/NMTrustList.kext/Contents; T=repo/NMTrustList.kext/Contents/Info.plist; cp trust/list.plist $T
n=0
for f in "$B"/NVMTLDriver.bundle/Contents/MacOS/{NVMTLDriver,*.dylib,air-runtime/*.dylib} "$B"/nvmtl/*.dylib; do
  h=$(codesign -dvvv --arch x86_64 "$f" 2>&1 | awk -F= '/^CDHash=/ && !h {h=$2} END {print h}')
  [ ${#h} -eq 40 ] || fail "no fingerprint for $(basename "$f")"
  b=$(perl -MMIME::Base64 -e 'print encode_base64(pack("H*", $ARGV[0]), "")' "$h")
  plutil -insert "IOKitPersonalities.NMTrustList.NMTrustCDHashes.$n" -data "$b" $T || fail "fingerprint list"
  n=$((n+1))
done
[ $n -ge 5 ] || fail "only $n fingerprints"
echo "   they load, $n fingerprints"

step "4. test link (nothing is installed)"
for k in NVRMLegacy NVAccel NMTrust NMTrustList; do
  plutil -lint "repo/$k.kext/Contents/Info.plist" >/dev/null || fail "$k Info.plist"
  codesign -s - -f "repo/$k.kext" >/dev/null 2>&1 || fail "sign $k"
done
chown -R root:wheel repo; chmod -R go-w repo
mv repo/NMTrust.kext . ; cp -R repo all
for x in "$LE"/*.kext; do [ -d "$x" ] && [ ! -e "all/$(basename "$x")" ] && cp -R "$x" all/; done
kmutil create -n aux --volume-root / --allow-missing-kdk -B /System/Library/KernelCollections/BootKernelExtensions.kc \
  -S /System/Library/KernelCollections/SystemKernelExtensions.kc --repository all -p all/NVRMLegacy.kext -p all/NVAccel.kext -p all/NMTrustList.kext -A aux.kc -z > link.log 2>&1 \
  || { tail -12 link.log >&2; fail "it does not link on this macOS. Nothing was installed. Send me the lines above"; }
kmutil inspect -A aux.kc > in.txt 2>/dev/null
for k in NVRMLegacy NVAccel; do grep -qF "com.nullmoth.$k" in.txt || { tail -12 link.log >&2; fail "$k is missing from the test. Nothing was installed"; }; done
grep -qF com.nullmoth.NMTrustList in.txt || echo "   note: the list kext does not show in the test collection"
echo "   they link"

step "5. NMTrust on $VOL"
cp "$CFG" c.plist || fail "read $CFG"
i=$(kext_index c.plist NMTrust.kext) || {
  i=0; while $PB -c "Print :Kernel:Add:$i" c.plist >/dev/null 2>&1; do i=$((i+1)); done
  $PB -c "Add :Kernel:Add:$i dict" c.plist || fail "could not add NMTrust to the config. The stick was not changed"
  for e in "Arch string x86_64" "BundlePath string NMTrust.kext" "Comment string only the GTX 1050 driver files in /Library/GPUBundles" "Enabled bool true" \
           "ExecutablePath string Contents/MacOS/NMTrust" "MaxKernel string 23.99.99" "MinKernel string 23.0.0" "PlistPath string Contents/Info.plist"; do
    $PB -c "Add :Kernel:Add:$i:$e" c.plist || fail "could not add NMTrust to the config. The stick was not changed"
  done
}
[ "$i" -gt "$L" ] || fail "NMTrust would load before Lilu. The stick was not changed"
plutil -lint c.plist >/dev/null && [ "$($PB -c "Print :Kernel:Add:$i:BundlePath" c.plist)" = NMTrust.kext ] || fail "the edited config is not valid. The stick was not changed"
BK="$CFG.before-nmtrust-$(date +%Y%m%d-%H%M%S)"
cp "$CFG" "$BK" || fail "could not make a backup on the stick"
rm -rf "$VOL/EFI/OC/Kexts/NMTrust.kext"
cp -RX NMTrust.kext "$VOL/EFI/OC/Kexts/" && cmp -s NMTrust.kext/Contents/MacOS/NMTrust "$VOL/EFI/OC/Kexts/NMTrust.kext/Contents/MacOS/NMTrust" || fail "could not copy NMTrust to the stick. Its config was not changed"
cp c.plist "$CFG" && cmp -s c.plist "$CFG" || { cp "$BK" "$CFG"; fail "could not write the config. The old one was put back"; }
sync
echo "   added. Backup: $(basename "$BK")"

step "6. install"
rm -rf "$GB/NVMTLDriver.bundle" "$GB/nvmtl"
mkdir -p "$GB" "$TOOLS" && ditto Library/GPUBundles "$GB" || fail "Metal files"
cp accel-start rotate nvmtltest hdmi-watch.sh "$TOOLS/" && chown -R root:wheel "$GB" /Library/NullMoth && chmod -R go-w "$GB" /Library/NullMoth || fail "tools"
[ -x modeswitch ] && cp modeswitch "$TOOLS/" && chown root:wheel "$TOOLS/modeswitch" && chmod 755 "$TOOLS/modeswitch"
for k in NVRMLegacy NVAccel NMTrustList; do
  rm -rf "${LE:?}/$k.kext"
  ditto "repo/$k.kext" "$LE/$k.kext" || { rm -rf "${LE:?}/$k.kext"; fail "could not copy $k"; }
done
kmutil load -p "$LE/NVRMLegacy.kext" -p "$LE/NVAccel.kext" -p "$LE/NMTrustList.kext" 2>&1 | grep -oE 'not approved to load|requires a reboot' | head -1
if [ -f "$AP" ]; then cp "$HERE/auto.sh" "$TOOLS/auto.sh" && chown root:wheel "$TOOLS/auto.sh" && chmod 755 "$TOOLS/auto.sh" && rm -f "$TOOLS/auto.trying" "$TOOLS/auto.off" "$TOOLS/direct.off" && printf 0 > "$TOOLS/early" && chown root:wheel "$TOOLS/early" && chmod 644 "$TOOLS/early" || fail "could not update the automatic start"; fi
if [ -f "$AP" ]; then echo "HDMI_SETUP_OK  Allow it in System Settings > Privacy & Security if asked, then restart from the USB stick. The HDMI screen comes up by itself"
else echo "HDMI_SETUP_OK  Allow it in System Settings > Privacy & Security if asked, restart from the USB stick, then: sudo bash run.sh hdmi"; fi
