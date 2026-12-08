#!/usr/bin/env bash
# Phase 1 read-only report: OS, DeckLink card, Desktop Video driver, firmware and build tools.
# Changes nothing and needs no root. Exit status: 0 all critical checks pass, 1 otherwise.

set -u

fails=0
pass() { printf '  [PASS] %s\n' "$*"; }
warn() { printf '  [WARN] %s\n' "$*"; }
fail() { printf '  [FAIL] %s\n' "$*"; fails=$((fails + 1)); }
section() { printf '\n== %s\n' "$*"; }

section "System"
printf '  OS        : %s\n' "$(lsb_release -ds 2>/dev/null || grep PRETTY_NAME /etc/os-release | cut -d= -f2)"
printf '  Kernel    : %s\n' "$(uname -r)"
printf '  CPU       : %s (%s threads)\n' "$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | xargs)" "$(nproc)"
printf '  Memory    : %s\n' "$(free -h | awk '/^Mem:/ {print $2}')"

section "DeckLink hardware (PCI)"
cards=$(lspci -nn 2>/dev/null | grep -i 'bdbd:')
if [ -n "$cards" ]; then
    while IFS= read -r line; do pass "$line"; done <<<"$cards"
else
    fail "No Blackmagic Design PCI device found"
fi

section "Desktop Video driver"
dv=$(dpkg-query -W -f='${Version}' desktopvideo 2>/dev/null)
if [ -n "$dv" ]; then pass "desktopvideo package $dv"; else fail "desktopvideo package not installed"; fi

if [ -d "/lib/modules/$(uname -r)/build" ]; then
    pass "Kernel headers present for $(uname -r)"
else
    fail "Kernel headers missing for $(uname -r) (driver cannot be rebuilt)"
fi

if command -v dkms >/dev/null; then
    dkms_out=$(dkms status 2>/dev/null | grep -i blackmagic | grep "$(uname -r)")
    if [ -n "$dkms_out" ]; then
        while IFS= read -r line; do pass "DKMS: $line"; done <<<"$dkms_out"
    else
        fail "No Blackmagic DKMS module built for running kernel $(uname -r)"
    fi
else
    fail "dkms not installed"
fi

mods=$(lsmod | awk '/^blackmagic/ {print $1}' | xargs)
if [ -n "$mods" ]; then pass "Kernel modules loaded: $mods"; else fail "No blackmagic kernel module loaded"; fi

if ls /dev/blackmagic/* >/dev/null 2>&1; then
    pass "Device nodes: $(ls /dev/blackmagic | xargs)"
else
    fail "No device nodes under /dev/blackmagic"
fi

if systemctl is-active --quiet DesktopVideoHelper 2>/dev/null; then
    pass "DesktopVideoHelper service active"
else
    warn "DesktopVideoHelper service not active"
fi

section "Firmware"
if command -v DesktopVideoUpdateTool >/dev/null; then
    fw=$(DesktopVideoUpdateTool --list 2>&1)
    printf '%s\n' "$fw" | sed 's/^/  /'
    if grep -qi 'out of date' <<<"$fw"; then
        fail "Firmware out of date: run 'DesktopVideoUpdateTool -u -a', then shut down fully and power on"
    elif grep -qi 'up to date' <<<"$fw"; then
        pass "Firmware up to date"
    else
        warn "Could not determine firmware state"
    fi
else
    fail "DesktopVideoUpdateTool not found"
fi

section "Secure Boot"
if command -v mokutil >/dev/null; then
    sb=$(mokutil --sb-state 2>&1)
    if grep -qi 'enabled' <<<"$sb"; then
        warn "$sb (the DKMS module must be signed with an enrolled MOK key)"
    else
        pass "$sb"
    fi
else
    warn "mokutil not installed; Secure Boot state unknown"
fi

section "Build tools"
for t in g++ cmake git pkg-config; do
    if command -v "$t" >/dev/null; then pass "$t: $("$t" --version 2>&1 | head -1)"; else fail "$t missing"; fi
done
for p in libyaml-cpp-dev libcpp-httplib-dev libturbojpeg0-dev nlohmann-json3-dev catch2; do
    v=$(dpkg-query -W -f='${Version}' "$p" 2>/dev/null)
    if [ -n "$v" ]; then pass "$p $v"; else fail "$p missing"; fi
done
for t in ffmpeg; do
    if command -v "$t" >/dev/null; then pass "$t (optional: test clips)"; else echo "  [info] $t not installed (optional: needed only to prepare test clips)"; fi
done

section "Summary"
if [ "$fails" -eq 0 ]; then
    echo "  All critical checks passed."
    exit 0
fi
echo "  $fails critical check(s) failed."
exit 1
