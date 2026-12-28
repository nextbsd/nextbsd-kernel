#!/bin/sh
#
# kernel-smoke.sh -- the one on-image suite the kernel smoke tests run.
#
# The nextbsd-ci harness runs ONE suite (NB_SUITE) and reads ONE
# `NEXTBSD-TEST-SUMMARY ok=<n> fail=<n> skip=<n>' line. This runs each part
# baked next to it in /usr/tests/nextbsd-kernel (zfs-smoke.sh, iofb-smoke.sh)
# with NB_SMOKE_PART set, so each prints its markers and a
# `smoke-part ok=<n> fail=<n> skip=<n>' line instead of a summary, and
# prints the sum as the summary. A part that ends without its counts line
# (it crashed) counts as one failure. Exits <fail>.
#
PATH=/sbin:/bin:/usr/sbin:/usr/bin
export PATH

D=$(dirname "$0")
ok=0
fail=0
skip=0
for part in zfs-smoke.sh iofb-smoke.sh; do
	printf 'kernel-smoke: running %s\n' "$part"
	NB_SMOKE_PART=1 sh "$D/$part" 2>&1 | tee /tmp/kernel-smoke.part
	line=$(grep '^smoke-part ok=' /tmp/kernel-smoke.part | tail -1)
	if [ -z "$line" ]; then
		printf 'kernel-smoke: %s ended without its counts\n' "$part"
		fail=$((fail + 1))
		continue
	fi
	set -- $(printf '%s\n' "$line" | sed 's/[a-z-]*=/ /g; s/smoke-part//')
	ok=$((ok + $1))
	fail=$((fail + $2))
	skip=$((skip + $3))
done
printf 'NEXTBSD-TEST-SUMMARY ok=%d fail=%d skip=%d\n' "$ok" "$fail" "$skip"
exit "$fail"
