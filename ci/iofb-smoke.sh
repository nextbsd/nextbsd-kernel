#!/bin/sh
#
# iofb-smoke.sh -- the on-image IOFramebuffer check the kernel smoke tests
# run (nextbsd/nextbsd#1066).
#
# Baked into the PR image as /usr/tests/nextbsd-kernel/iofb-smoke.sh and run
# by ci/kernel-smoke.sh, as root. Two checks:
#
#   IOFB-SELFTEST  hw.iokit.framebuffer.selftest: the connect counter (one
#                  kIOMessageServiceIsSuspended outstanding at a time, flaps
#                  collapsed into one follow-up, acknowledgements only from
#                  a client it went to and only for the outstanding
#                  reference, a dead client not waited for), an ops
#                  driver's registration, properties, set mode, power and
#                  retirement, and drm.ko's bridge path (register, connect
#                  change, IODisplayEDID from get_edid, retire, all through
#                  the by-name iofb_bridge_* eventhandlers), against test
#                  framebuffers in the kernel.
#   IOFB-BOOT      the boot framebuffer: with a console framebuffer
#                  (hw.iokit.console.width > 0; q35's std VGA under OVMF),
#                  `ioreg -c IOFramebuffer -l` lists IOBootFramebuffer with
#                  the console's size and AAPL,boot-display. Skipped with no
#                  console framebuffer (the arm64 `virt` machine on a serial
#                  boot: its virtio-gpu GOP is blit-only).
#
# Protocol (nextbsd-ci manifest/README.md): one MARKER-OK / -FAIL / -SKIP
# line per check, then the counts. Run alone it ends with
# `NEXTBSD-TEST-SUMMARY ok=<n> fail=<n> skip=<n>'; under kernel-smoke.sh
# (NB_SMOKE_PART set) with `smoke-part ok=<n> fail=<n> skip=<n>', which the
# wrapper adds up. Exits <fail>.
#
PATH=/sbin:/bin:/usr/sbin:/usr/bin
export PATH

ok=0
fail=0
skip=0
pass() { printf '%s-OK\n' "$1"; ok=$((ok + 1)); }
flunk() { printf '%s-FAIL\n' "$1"; fail=$((fail + 1)); }
skipm() { printf '%s-SKIP\n' "$1"; skip=$((skip + 1)); }
info() { printf 'iofb-smoke: %s\n' "$*"; }
OUT=/tmp/iofb-smoke.out

info "kernel: $(uname -v)"

# IOFB-SELFTEST
before=$(sysctl -n hw.iokit.framebuffer.selftest 2>/dev/null)
info "hw.iokit.framebuffer.selftest before: ${before:-<none>}"
if [ -n "$before" ] &&
   sysctl hw.iokit.framebuffer.selftest=1 > "$OUT" 2>&1; then
	r=$(sysctl -n hw.iokit.framebuffer.selftest 2>/dev/null)
	info "hw.iokit.framebuffer.selftest: $r (0 passed, else the failing step)"
	if [ "$r" = 0 ]; then
		pass IOFB-SELFTEST
	else
		flunk IOFB-SELFTEST
	fi
else
	sed 's/^/iofb-smoke:   /' "$OUT"
	flunk IOFB-SELFTEST
fi

# IOFB-BOOT
w=$(sysctl -n hw.iokit.console.width 2>/dev/null)
h=$(sysctl -n hw.iokit.console.height 2>/dev/null)
id=$(sysctl -n hw.iokit.framebuffer.boot 2>/dev/null)
info "console framebuffer: ${w:-?}x${h:-?}; IOBootFramebuffer id: ${id:-<none>}"
if [ -z "$w" ] || [ "$w" = 0 ]; then
	info "no console framebuffer: nothing to publish"
	skipm IOFB-BOOT
else
	ioreg -c IOFramebuffer -l > "$OUT" 2>&1
	rc=$?
	sed 's/^/iofb-smoke:   /' "$OUT"
	[ "$rc" -eq 0 ] || info "exit $rc: ioreg -c IOFramebuffer -l"
	# The entry's own block: from its header to the next header.
	awk '/\+-o /{p = ($0 ~ /\+-o IOBootFramebuffer  <class IOFramebuffer>/)} p' \
	    "$OUT" > "$OUT.boot"
	if [ "$rc" -eq 0 ] && [ -n "$id" ] && [ "$id" != 0 ] &&
	   grep -q '+-o IOBootFramebuffer  <class IOFramebuffer>' "$OUT.boot" &&
	   grep -q "\"org.nextbsd.fb.Width\" = $w\$" "$OUT.boot" &&
	   grep -q "\"org.nextbsd.fb.Height\" = $h\$" "$OUT.boot" &&
	   grep -q '"AAPL,boot-display" = Yes$' "$OUT.boot" &&
	   grep -q '"org.nextbsd.fb.ConnectChangeCount" = ' "$OUT.boot"; then
		pass IOFB-BOOT
	else
		flunk IOFB-BOOT
	fi
fi

if [ -n "${NB_SMOKE_PART:-}" ]; then
	printf 'smoke-part ok=%d fail=%d skip=%d\n' "$ok" "$fail" "$skip"
else
	printf 'NEXTBSD-TEST-SUMMARY ok=%d fail=%d skip=%d\n' "$ok" "$fail" "$skip"
fi
exit "$fail"
