#!/bin/bash
# gtx1050-sonoma.sh - GTX 1050 (Pascal) display output on macOS 14 Sonoma. EXPERIMENTAL.
#
# Loads NVIDIA's own display kexts from its last web driver (387.10.10.10.40.140), so HDMI wired to the
# NVIDIA GPU can light up. No Metal/OpenGL on the NVIDIA card; the Intel GPU is not touched.
# The approach comes from NullMoth's Maxwell/Pascal kit (macOS 26 only): github.com/nullmoth/nvidia-macos-driver
#
#   sudo bash gtx1050-sonoma.sh efi /Volumes/NAME   edit the OpenCore config on a USB STICK (makes a backup)
#   sudo bash gtx1050-sonoma.sh vbios FILE.rom /Volumes/NAME   give the driver the card's own BIOS (never flashed)
#   sudo bash gtx1050-sonoma.sh check               test everything, install nothing
#   sudo bash gtx1050-sonoma.sh install             check, then install the three kexts
#   sudo bash gtx1050-sonoma.sh status              show what loaded; writes a report to the Desktop
#   sudo bash gtx1050-sonoma.sh uninstall           remove the three kexts
set -uo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export LC_ALL=C   # config.plist holds raw bytes that sed refuses in a UTF-8 locale

KEXTS="NVDAStartupWeb NVDAResmanWeb NVDAGP100HalWeb"
IDS="com.nvidia.NVDAStartupWeb com.nvidia.web.NVDAResmanWeb com.nvidia.web.NVDAGP100HalWeb"
LE=/Library/Extensions
KEEP=/Library/GTX1050Sonoma
PKG_URL=https://images.nvidia.com/mac/pkg/387/WebDriver-387.10.10.10.40.140.pkg
PKG_SHA=a877c0ef81fbbb4d42bee6c1de063fff47d610a5397ffc6ce7617f28269bfe73
APPLE=7C436110-AB2A-4BBB-A880-FE41995C9F82
PB=/usr/libexec/PlistBuddy
WORK=""

fail() { echo "   STOP: $*" >&2; exit 1; }
step() { echo "== $*"; }
cleanup() { [ -n "$WORK" ] && rm -rf "$WORK"; return 0; }
trap cleanup EXIT
usage() { sed -n '8,13p' "$0" | sed 's/^# *//'; exit 2; }

need_root() { [ "$(id -u)" = 0 ] || fail "run it with sudo"; }
need_sonoma() {
  case $(sw_vers -productVersion) in 14|14.*) ;; *) fail "this is for macOS 14 Sonoma, you have $(sw_vers -productVersion)";; esac
}

find_card() {   # prints 10de:xxxx for a Pascal card that macOS can see
  local id dev
  for id in $(ioreg -r -c IOPCIDevice -l | awk -F'<|>' '
      function out() { if (v == "de100000" && d != "") print d; d = ""; v = "" }
      /\+-o / { out() }  /"device-id" = </ { d = $2 }  /"vendor-id" = </ { v = $2 }  END { out() }'); do
    dev=$(( 0x${id:2:2}${id:0:2} ))
    if [ $dev -ge $((0x1b00)) ] && [ $dev -lt $((0x1d80)) ]; then printf '10de:%04x\n' $dev; return 0; fi
  done
  return 1
}

# ---------------------------------------------------------------- efi
do_efi() {
  need_root
  local vol=${1:-} cfg b args new a i p csr old n path keys key k list off=0
  [ -n "$vol" ] || fail "give the USB stick, for example: efi /Volumes/USB"
  vol=${vol%/}
  cfg="$vol/EFI/OC/config.plist"
  [ -f "$cfg" ] || fail "no EFI/OC/config.plist on $vol"
  list=$(diskutil info "$vol")
  grep -qE 'Device Location: +External' <<<"$list" || fail "$vol is not an external disk. Use a USB stick, so your normal EFI stays as it is"
  plutil -lint "$cfg" >/dev/null || fail "config.plist is not valid"

  b="$cfg.before-gtx1050-$(date +%Y%m%d-%H%M%S)"
  cp "$cfg" "$b" || fail "could not make a backup"
  step "backup: $b"
  WORK=$(mktemp -d /var/tmp/gtx1050.XXXXXX) || fail "mktemp"
  cp "$cfg" "$WORK/c.plist"; p="$WORK/c.plist"

  step "boot-args"
  args=$($PB -c "Print :NVRAM:Add:$APPLE:boot-args" "$p" 2>/dev/null) || fail "no boot-args entry in config.plist"
  new=""
  for a in $args; do
    case $a in -wegnoegpu|nv_disable=*|nvda_drv_vrl=*|nvaccel=*|nvfb=*) ;; *) new="$new $a";; esac
  done
  case " $new " in *" -v "*) ;; *) new="$new -v";; esac
  new="${new# } nvda_drv_vrl=1"
  $PB -c "Set :NVRAM:Add:$APPLE:boot-args $new" "$p" || fail "could not set boot-args"
  echo "   before: $args"; echo "   after:  $new"

  step "SIP and SecureBootModel"
  old=$(plutil -extract "NVRAM.Add.$APPLE.csr-active-config" raw -o - "$p" 2>/dev/null | perl -MMIME::Base64 -0777 -ne 'print unpack("H*", decode_base64($_))')
  [ ${#old} -eq 8 ] || old=00000000
  csr=$(( 0x${old:6:2}${old:4:2}${old:2:2}${old:0:2} | 0x0A03 ))
  n=$(printf '%08x' $csr); n="${n:6:2}${n:4:2}${n:2:2}${n:0:2}"
  a=$(perl -MMIME::Base64 -e 'print encode_base64(pack("H*", $ARGV[0]), "")' "$n")
  [ ${#a} -eq 8 ] || fail "could not work out the SIP value; the stick was not changed"
  plutil -replace "NVRAM.Add.$APPLE.csr-active-config" -data "$a" "$p" || fail "could not set csr-active-config"
  $PB -c "Set :Misc:Security:SecureBootModel Disabled" "$p" || fail "could not set SecureBootModel"
  echo "   csr-active-config $old -> $n, SecureBootModel Disabled"

  # OpenCore does not overwrite an NVRAM value that exists unless it is also listed under NVRAM > Delete
  $PB -c "Print :NVRAM:Delete:$APPLE" "$p" >/dev/null 2>&1 || $PB -c "Add :NVRAM:Delete:$APPLE array" "$p" || fail "NVRAM Delete"
  list=$($PB -c "Print :NVRAM:Delete:$APPLE" "$p")
  for k in boot-args csr-active-config; do
    grep -qE "^ *$k\$" <<<"$list" || $PB -c "Add :NVRAM:Delete:$APPLE: string $k" "$p" || fail "NVRAM Delete $k"
  done

  step "settings that switch the NVIDIA card off"
  keys=$($PB -c "Print :DeviceProperties:Add" "$p" 2>/dev/null | sed -nE 's/^    (Pci.*) = Dict \{$/\1/p')
  while IFS= read -r key; do
    [ -n "$key" ] || continue
    for k in disable-gpu disable-external-gpu; do
      $PB -c "Delete :DeviceProperties:Add:$key:$k" "$p" >/dev/null 2>&1 && echo "   removed $k from $key"
    done
  done <<EOF
$keys
EOF
  i=0
  while path=$($PB -c "Print :ACPI:Add:$i:Path" "$p" 2>/dev/null); do
    if grep -qiE 'dgpu|noh?gpu|no[-_]?hyb|gpu[-_]?(off|disable)|(disable|off)[-_]?(d?gpu|nvidia|peg)|nvidia|optimus' <<<"$path"; then
      $PB -c "Set :ACPI:Add:$i:Enabled false" "$p" && echo "   OFF   $path" && off=$((off+1))
    else
      echo "   kept  $path"
    fi
    i=$((i+1))
  done
  [ $off -gt 0 ] || echo "   NOTE: no SSDT that switches the NVIDIA card off was recognised. Send me this list before you restart"
  plutil -lint "$p" >/dev/null || fail "the edited config is not valid; the stick was not changed"
  cp "$p" "$cfg" && sync || fail "could not write $cfg"
  echo "EFI_OK  Restart, press F12 and boot from this USB stick."
}

# ---------------------------------------------------------------- vbios
# On Optimus laptops the card's BIOS is part of the laptop's BIOS, where this driver may not find it. The driver
# also accepts it as a "vbios" property on the PCI device (at most 256 KB). OpenCore sets that property at boot.
# Nothing is written to the graphics card.
do_vbios() {
  need_root
  local rom=${1:-} vol=${2:-} cfg b p info id card list key
  [ -f "$rom" ] && [ -n "$vol" ] || fail "usage: vbios FILE.rom /Volumes/NAME"
  vol=${vol%/}; cfg="$vol/EFI/OC/config.plist"
  [ -f "$cfg" ] || fail "no EFI/OC/config.plist on $vol"
  list=$(diskutil info "$vol")
  grep -qE 'Device Location: +External' <<<"$list" || fail "$vol is not an external disk"
  WORK=$(mktemp -d /var/tmp/gtx1050.XXXXXX) || fail "mktemp"

  step "1. the BIOS file"
  info=$(perl -e '
    use strict; my ($in,$out)=@ARGV; local $/; open(my $f,"<:raw",$in) or die "cannot read the file\n"; my $d=<$f>;
    my $p=-1;
    while (($p=index($d,"\x55\xaa",$p+1))>=0) {
      last if $p+0x20>length $d;
      my $q=$p+unpack("v",substr($d,$p+0x18,2)); next if $q+0x18>length $d;
      next unless substr($d,$q,4) eq "PCIR" && unpack("v",substr($d,$q+4,2))==0x10de;
      my $id=unpack("v",substr($d,$q+6,2)); my $r=substr($d,$p); $r=~s/\xff+\z//;
      $r.="\xff" x ((512-length($r)%512)%512);
      die "the BIOS is ".length($r)." bytes, the driver takes 262144 at most\n" if length($r)>0x40000;
      die "the BIOS is too short, the dump is not complete\n" if length($r)<0x8000;
      open(my $o,">:raw",$out) or die "cannot write\n"; print $o $r; close $o;
      printf "%04x %d %d\n",$id,length($r),$p; exit 0;
    }
    die "no NVIDIA BIOS found in this file\n";' "$rom" "$WORK/v.rom" 2>&1) || fail "$info"
  id=${info%% *}
  echo "   NVIDIA BIOS for 10de:$id, $(echo "$info" | cut -d' ' -f2) bytes"

  step "2. the card"
  if card=$(find_card); then
    echo "   $card"
    [ "$card" = "10de:$id" ] || fail "this BIOS is for 10de:$id but your card is $card. Use the BIOS read from this laptop"
    list=$(ioreg -r -c IOPCIDevice -l -w0 | grep '"pcidebug"')
    { grep -q '"1:0:0"' <<<"$list" && grep -qF '"0:1:0(1:' <<<"$list"; } || { echo "$list" >&2; fail "the card is not where this script expects it. Send me the lines above"; }
  else
    fail "macOS does not see the card. Boot from the USB stick first"
  fi

  step "3. OpenCore config"
  b="$cfg.before-vbios-$(date +%Y%m%d-%H%M%S)"
  cp "$cfg" "$b" || fail "could not make a backup"
  cp "$cfg" "$WORK/c.plist"; p="$WORK/c.plist"
  key='PciRoot(0x0)/Pci(0x1,0x0)/Pci(0x0,0x0)'
  $PB -c "Print :DeviceProperties:Add:$key" "$p" >/dev/null 2>&1 || $PB -c "Add :DeviceProperties:Add:$key dict" "$p" || fail "could not add the device"
  $PB -c "Delete :DeviceProperties:Add:$key:vbios" "$p" >/dev/null 2>&1
  $PB -c "Import :DeviceProperties:Add:$key:vbios $WORK/v.rom" "$p" || fail "could not add the BIOS"
  plutil -extract "DeviceProperties.Add.$key.vbios" raw -o - "$p" | perl -MMIME::Base64 -0777 -ne 'print decode_base64($_)' > "$WORK/back.rom"
  cmp -s "$WORK/v.rom" "$WORK/back.rom" || fail "the BIOS did not survive the edit; the stick was not changed"
  plutil -lint "$p" >/dev/null || fail "the edited config is not valid; the stick was not changed"
  cp "$p" "$cfg" && sync || fail "could not write $cfg"
  echo "   backup: $b"
  echo "VBIOS_OK  Restart from the USB stick with HDMI plugged in."
}

# ---------------------------------------------------------------- check / install
do_check() {
  need_root; need_sonoma
  local card k id build dep
  step "1. NVIDIA card"
  card=$(find_card) || fail "macOS does not see a GTX 10-series card. Boot from the USB stick first. If you did, an SSDT is still switching the card off"
  echo "   $card"

  step "2. NVIDIA's driver package"
  WORK=$(mktemp -d /var/tmp/gtx1050.XXXXXX) || fail "mktemp"
  curl -fL --retry 3 -# -o "$WORK/wd.pkg" "$PKG_URL" || fail "download failed"
  [ "$(shasum -a 256 "$WORK/wd.pkg" | cut -d' ' -f1)" = "$PKG_SHA" ] || fail "the downloaded file is not the expected one"
  pkgutil --expand-full "$WORK/wd.pkg" "$WORK/x" >/dev/null || fail "could not unpack it"
  mkdir "$WORK/repo"
  for k in $KEXTS; do
    dep=$(find "$WORK/x" -type d -name "$k.kext" -path '*/Library/Extensions/*' | head -1)
    [ -n "$dep" ] || fail "$k.kext is not in the package"
    ditto "$dep" "$WORK/repo/$k.kext" || fail "copy $k.kext"
  done

  step "3. unlock for this macOS build"
  build=$(sw_vers -buildVersion)
  $PB -c "Set :IOKitPersonalities:NVDAStartup:NVDARequiredOS $build" "$WORK/repo/NVDAStartupWeb.kext/Contents/Info.plist" || fail "OS lock not found"
  for k in $KEXTS; do codesign -s - -f "$WORK/repo/$k.kext" >/dev/null 2>&1 || fail "sign $k.kext"; done
  chown -R root:wheel "$WORK/repo"; chmod -R go-w "$WORK/repo"
  echo "   $build"

  step "4. test link against your Sonoma kernel (nothing is installed)"
  kmutil inspect -B /System/Library/KernelCollections/BootKernelExtensions.kc \
    -S /System/Library/KernelCollections/SystemKernelExtensions.kc 2>/dev/null | awk '{print $1}' > "$WORK/ids"
  for id in $IDS; do ! grep -qxF "$id" "$WORK/ids" || fail "$id is already in the system (OpenCore Legacy Patcher?). Revert its graphics root patch first"; done
  cp -R "$WORK/repo" "$WORK/all"
  for k in "$LE"/*.kext; do   # include what is installed now, so a conflict shows up here and not at boot
    [ -d "$k" ] && [ ! -e "$WORK/all/$(basename "$k")" ] && cp -R "$k" "$WORK/all/"
  done
  set --; for k in $KEXTS; do set -- "$@" -p "$WORK/all/$k.kext"; done
  kmutil create -n aux --volume-root / --allow-missing-kdk \
    -B /System/Library/KernelCollections/BootKernelExtensions.kc \
    -S /System/Library/KernelCollections/SystemKernelExtensions.kc \
    --repository "$WORK/all" "$@" -A "$WORK/aux.kc" -z > "$WORK/link.log" 2>&1 \
    || { tail -15 "$WORK/link.log" >&2; fail "the driver does not link on this macOS. Nothing was installed. Send me the lines above"; }
  [ -s "$WORK/aux.kc" ] || fail "the test produced nothing. Nothing was installed"
  kmutil inspect -A "$WORK/aux.kc" > "$WORK/in.txt" 2>/dev/null
  for id in $IDS; do grep -qF "$id" "$WORK/in.txt" || fail "$id is missing from the test link. Nothing was installed"; done
  echo "CHECK_OK  all three kexts link on this Mac"
}

do_install() {
  local k
  do_check
  step "5. install"
  for k in $KEXTS; do
    [ ! -e "$LE/$k.kext" ] || [ -e "$KEEP/installed" ] || fail "$LE/$k.kext is already there and is not from this script. Remove it first"
  done
  mkdir -p "$KEEP" && date > "$KEEP/installed" || fail "cannot write $KEEP"
  for k in $KEXTS; do
    rm -rf "${LE:?}/$k.kext"
    ditto "$WORK/repo/$k.kext" "$LE/$k.kext" || { remove_kexts; fail "copy failed, removed again"; }
  done
  set --; for k in $KEXTS; do set -- "$@" -p "$LE/$k.kext"; done
  kmutil load "$@" || echo "   This is normal: open System Settings > Privacy & Security, press Allow, then restart."
  echo "INSTALLED  Restart from the USB stick with HDMI plugged in."
}

# ---------------------------------------------------------------- uninstall / status
remove_kexts() {
  local k bad=""
  for k in $KEXTS; do rm -rf "${LE:?}/$k.kext"; [ ! -e "$LE/$k.kext" ] || bad="$bad $k"; done
  [ -z "$bad" ] || fail "could not remove:$bad. Boot from the USB stick (SIP lowered) and run uninstall again"
  rm -rf "$KEEP"
}
do_uninstall() {
  need_root
  [ -e "$KEEP/installed" ] || fail "this script has not installed anything here"
  remove_kexts
  kmutil install --update-all >/dev/null 2>&1 || echo "   NOTE: macOS will rebuild its extension list at the next restart"
  echo "REMOVED  Restart to finish."
}
do_status() {
  need_root
  local u=${SUDO_USER:-root} home out
  home=$(eval echo "~$u"); out="$home/Desktop/gtx1050-report.txt"
  { echo "macOS $(sw_vers -productVersion) $(sw_vers -buildVersion)  $(sysctl -n hw.model)"
    echo "--- card";      find_card || echo "not visible"
    echo "--- vbios property"; ioreg -r -c IOPCIDevice -l -w0 | awk -F'[<>]' '/"vbios" = </ { print length($2)/2 " bytes"; f=1 } END { if (!f) print "not set" }'
    echo "--- pci";       ioreg -r -c IOPCIDevice -l -w0 | grep -E '"(pcidebug|IOPCIExpressLinkStatus|rom-revision|VRAM,totalMB|acpi-path)"' | cut -c1-160
    echo "--- boot-args"; sysctl -n kern.bootargs
    echo "--- SIP";       csrutil status
    echo "--- loaded";    kmutil showloaded 2>/dev/null | grep -iE 'nvda|nvidia' || echo "no NVIDIA kext loaded"
    echo "--- framebuffers"; ioreg -l -w0 -r -c IOFramebuffer -d 1 | grep -E '\+-o |IOFBCurrentPixelCount |"connector-type"|NVDA' | cut -c1-200
    echo "--- displays";  system_profiler SPDisplaysDataType
    echo "--- kernel log"; log show --last boot --predicate 'process == "kernel" AND (eventMessage CONTAINS[c] "NVDA" OR eventMessage CONTAINS "NVRM")' --style compact 2>/dev/null | tail -60
  } > "$out" 2>&1
  chown "$u" "$out"; cat "$out"; echo; echo "Saved: $out"
}

case ${1:-} in
  efi) do_efi "${2:-}";;
  vbios) do_vbios "${2:-}" "${3:-}";;
  check) do_check;;
  install) do_install;;
  status) do_status;;
  uninstall) do_uninstall;;
  *) usage;;
esac
