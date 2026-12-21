---
name: freebsd-base-bump
description: Moving NextBSD to a new FreeBSD base (releng/15.1 to 15.2, 16.0, ...), and fixing builds that break on __FreeBSD_version. Use when changing FREEBSD_BRANCH anywhere, when a kernel, world, kext or drm-kmod build fails with a FreeBSD-16-style API or "incompatible function pointer types" after a version change, or when adding code that tests __FreeBSD_version. Covers why NextBSD's __FreeBSD_version is not FreeBSD's, the one pattern for fixing a gate, the audit to run, every place the base is pinned, and the rebuild order.
---

# Moving NextBSD to a new FreeBSD base

## The one thing to internalise

NextBSD's `__FreeBSD_version` is **its own release, not the FreeBSD API it
builds on**. Today it is **2701000** (NextBSD 27.1.0) while the source is
**releng/15.1** (FreeBSD's own value: 1501000). `ci/prepare-src.sh` works it
out from `abi/ABI` (major×100000 + minor×1000 + patch×10) and rewrites it in
`sys/sys/param.h`; the world sets the same value from nextbsd-freebsd-compat's
`NEXTBSD_VERSION`, and nextbsd-pkg fails a build where the two disagree.

FreeBSD code uses `__FreeBSD_version` as an **API** test: `>= 1600010` means
"FreeBSD 16's API is here". 2700000 passes every such test, so NextBSD takes
code paths for APIs its releng/15.1 tree does not have. Those are the build
breaks this skill is about.

## The rule: two kinds of use, two fixes

| The code asks | Fix | Examples |
|---|---|---|
| **Which API?** (a version gate choosing between FreeBSD code paths) | A plain source patch that **keeps the base's code unconditionally**: drop the FreeBSD clause, or replace the gate with the base's branch. **No build-time defines, no new macros, no `< 2700000` ranges.** | kernel `patches/0106` and world `patches/0002` (nvpair.c), world `0003`-`0005` (devd, ctladm, efiio.h), drm-kmod `0008` (intel_freebsd.c) in nextbsd-kernel-extensions-graphics#109 |
| **Which system?** (identity) | NextBSD's own value (27 / 2700000) | world `0001` (crtbrand: the ELF ABI note is `__FreeBSD_version`), pkg ABI `NextBSD:27:<arch>` (nextbsd-pkg#41, nextbsd-contrib#17), kext ABI `27.0` (`abi/ABI`) |

Name each API patch "keep the releng/X.Y …", say in its message why the gate
flips at NextBSD's value, and keep copies in step: the kernel and the world
compile some files twice (nvpair.c is kernel `0106` = world `0002`).

## Where the base is pinned

| Repo | What to change |
|---|---|
| nextbsd/freebsd-src (fork of freebsd/freebsd-src) | `sync-fork.yml` syncs every branch in its matrix (the old one stays for Beta); add the new `releng/X.Y`, and move `CHAIN_BRANCH` to it: only that branch starts main's chain (`force` starts it by hand) |
| nextbsd-toolchain | `FREEBSD_BRANCH` in `.github/workflows/build-toolchain.yml` **and** the `ARG FREEBSD_BRANCH` in both Dockerfiles (bakes `/usr/src` into the image: the kernel and world build from it, so a 15.2 image must publish before a kernel or world PR on 15.2 can build). **Not** `llvm/source.env`: see "The compiler is LTS" below |
| nextbsd-kernel (this repo) | `FREEBSD_BRANCH` in `.github/workflows/build.yml`; `abi/ABI` (`ci/prepare-src.sh` derives `__FreeBSD_version` from it); README's version section |
| nextbsd-freebsd-compat (world) | `FREEBSD_BRANCH` and the `__FreeBSD_version` step in `.github/workflows/build.yml`; `patches/series` |
| nextbsd-kernel-extensions, -graphics, -audio, -nvidia | rebuild against the new kernel SDK; graphics: `DRM_KMOD_REF` (the drm-kmod branch matching the base) and `graphics/drm-kmod-patches/`. Note: graphics' `FREEBSD_BRANCH` still reads `releng/15.0`; check what it is used for before trusting it |
| nextbsd-contrib | `build-contrib.sh`: the `case "$SYS_MAJOR"` map from NextBSD major to the triple's FreeBSD release (`27) OSMAJOR=15; OSMINOR=1`). An unmapped major fails on purpose |
| nextbsd-pkg | the FreeBSD VM `release:` (twice in `.github/workflows/build.yml`, for pkg-static); the `NextBSD:<major>:<arch>` ABI it stamps (only if the NextBSD major changes; see below). Nothing to change for `SystemVersion.plist`'s `FreeBSDRelease` (`sw_vers -freebsdRelease`, nextbsd/nextbsd#793): `scripts/build.sh` reads it from the compat world's `bin/freebsd-version`, so it follows the world's `FREEBSD_BRANCH` in the same build, and `install-test.sh` fails if they differ. Check that the new packages say the new release; Server's jails take it as their target base |

## The compiler is LTS

NextBSD treats its compiler like an LTS distribution does: **clang/lld 19.1.7
for all of NextBSD 27.x (FreeBSD 15.x)**, whatever LLVM a FreeBSD point
release imports. releng/15.2 imports LLVM 21.1.8; NextBSD stays on 19.1.7.
The next LLVM comes with FreeBSD 16.0 (NextBSD 28.0). Decided by the
maintainer on 2026-12-21.

- Don't touch nextbsd-toolchain's `llvm/source.env`, `mesa-clc/`,
  `llvm-static/`, the `llvm-19` paths, or nextbsd-mesa's `LLVM_STATIC_TAG`
  on a point-release move. The toolchain and on-device triples stay
  `*-freebsd15.1` (only `__FreeBSD__`, the major, matters to them).
- It works because NextBSD's base ships no compiler (`WITHOUT_TOOLCHAIN`):
  the only clang is the one nextbsd-toolchain builds from its own pin. Base
  only provides headers and libraries, and 15.2's libc++ supports Clang 19
  and later. FreeBSD's own CI cross-builds 15.2 with older clangs too.
- At each point release, check that this still holds: libc++'s minimum
  compiler (`contrib/llvm-project/libcxx/include/__configuration/compiler.h`,
  `_LIBCPP_CLANG_VER`), and that kernel and world build with the pinned
  clang. If a 15.x release ever needs a newer compiler, stop and ask the
  maintainer; never bump LLVM as a side effect of a base move.
- Also list FreeBSD's compiler-version gates above the pinned clang:
  `git grep -nE 'COMPILER_VERSION\} *(>=|>) *2[0-9]{5}' -- '*.mk' '*Makefile*'`.
  FreeBSD tunes warnings for the compiler it ships, so a warning it turns
  off only from a newer clang stays on (and, with `-Werror`, fatal) for
  ours. At 15.2, `share/mk/bsd.sys.mk` turned off libc++ 21's C++20
  extension warnings only from clang 21, and every C++ program in world
  failed until world patch `0025` applied them from clang 19. The
  `__FreeBSD_version` audit does not see these gates.
- At 16.0, the LLVM move is planned with the major bump. Everything built
  with the toolchain's clang (GNUstep, the WebKit SDK and its ccache, Mesa
  and its static LLVM, the on-device clang package) moves with it.

## Versioning decision first

The scheme (decided 2026-12-20, nextbsd/nextbsd#794): `27` is the major for
FreeBSD 15. **A FreeBSD point release is a NextBSD minor** (15.2 and 15.3 come
with 27.x.0 bumps), so Continuous on the new base is always numbered above
Beta on the old one; the pkg ABI stays `NextBSD:27`. The steps for a minor
bump are on the wiki: [Minor version bump](https://github.com/nextbsd/nextbsd/wiki/Minor-Version-Bump).
**FreeBSD 16.0 is NextBSD 28.0.0**, which means deciding, before any edit:

- NextBSD major: 28 (`__FreeBSD_version` 2800000, `abi/ABI` 28.0.0, kext ABI
  28.0, contrib map `28) OSMAJOR=… OSMINOR=…`).
- The pkg ABI: `NextBSD:27` to `NextBSD:28` changes the repository ABI, so
  installed systems need an upgrade path (pkg refuses a repo whose ABI
  differs). Plan it with nextbsd-pkg before the switch; don't change it as a
  side effect.

Ask the maintainer; don't pick these yourself.

## The audit (run for every base move, and after adding any patch)

Find every gate that evaluates differently at FreeBSD's real value and at
NextBSD's. In a checkout of the new base with NextBSD's patches applied:

```sh
BASE=1502000      # the new base's own __FreeBSD_version, from its sys/sys/param.h
NB=2800000        # NextBSD's value for that base
grep -rnE '__FreeBSD_version[[:space:]]*(>=|>|<=|<|==|!=)[[:space:]]*[0-9]{6,7}' \
    --include='*.[ch]' --include='*.cc' --include='*.cpp' . |
awk -v base="$BASE" -v nb="$NB" '
  BEGIN { base += 0; nb += 0 }
  { line=$0
    while (match(line, /__FreeBSD_version[ \t]*(>=|>|<=|<|==|!=)[ \t]*[0-9]+/)) {
      e=substr(line, RSTART, RLENGTH); line=substr(line, RSTART+RLENGTH)
      op=e; sub(/^__FreeBSD_version[ \t]*/, "", op); n=op; sub(/^[^0-9]*/, "", n); sub(/[0-9]+$/, "", op); gsub(/[ \t]/, "", op); n += 0
      a=(op==">=")?base>=n:(op==">")?base>n:(op=="<=")?base<=n:(op=="<")?base<n:(op=="==")?base==n:base!=n
      b=(op==">=")?nb>=n:(op==">")?nb>n:(op=="<=")?nb<=n:(op=="<")?nb<n:(op=="==")?nb==n:nb!=n
      if (a != b) { print "FLIPS: " $0; break }
    } }'
```

Run it on: the kernel tree (`sys/`, including `sys/contrib/openzfs`), the
world tree (the whole source), and the drm-kmod tag. Ignore Linux-only code
(`__linux__` branches). Every `FLIPS` line needs an API patch (the rule
above) or a written reason it is identity. The awk tests each comparison on
its own, so a compound gate is flagged when any part flips; read it whole.
drm-kmod's `(>= 1500508 && < 1600000) || >= 1600011` is flagged but is true
at both values, so it needs no patch.

Keep the `+= 0` lines: without them awk compares the numbers as text
(`"1502000" < "227001"`), which reports false flips such as sendmail's
2.2-era gates (found at the 15.2 move).

Record the results as a table in the PR (site, gate, value at base / at
NextBSD, decision), as nextbsd-kernel-extensions-graphics#109 did for
drm-kmod.

## Step by step

1. **Decide** the NextBSD major and the pkg ABI plan (above).
2. **Toolchain**: bump `FREEBSD_BRANCH` in nextbsd-toolchain (workflow and
   both Dockerfiles), and nothing about LLVM within a major (see "The
   compiler is LTS"). Update nextbsd-contrib's major map in the same round.
3. **Kernel** (this repo): bump `FREEBSD_BRANCH`, `FBSD_VERSION`, `abi/ABI`.
   Rebase `patches/`: every patch must still `git apply` (prepare-src.sh fails
   on the first that doesn't). The method and the kinds of breakage are on
   the wiki in [Minor version bump](https://github.com/nextbsd/nextbsd/wiki/Minor-Version-Bump#moving-to-a-new-freebsd-point-release);
   what broke at each move has its own page, one per move
   ([FreeBSD 15.1 → 15.2](https://github.com/nextbsd/nextbsd/wiki/FreeBSD-15.1-to-15.2)).
   Start the next move's page (`FreeBSD-15.2-to-15.3`) as you go.
   In short: fetch the old branch into the new checkout, replay with
   `git am --3way`, place what still fails by hand from `git apply --reject`,
   then regenerate **every** patch file from the commits (`--3way` merges do
   not apply with plain `git apply`) and check that the stored patches give
   the same tree. Also diff, between the old and new branch, every FreeBSD
   function the patches call or change: at 15.2, `proc_reap()` gained an
   argument and a rule, and `0029` was wrong although it applied. Then the
   audit:
   - an API patch whose gate no longer flips is dropped (example: at a 16.x
     base, nvpair.c's `>= 1600010` branch is the right one, so `0106` goes,
     and so does world `0002`);
   - a new `FLIPS` gets a new API patch;
   - a backport already in the new base is dropped from `patches/` and
     `series` (its header says which branch has it): at releng/15.2, `0127`
     (Linuxulator epoll_pwait sigmask fix, 0143078248 there), `0104` and
     `0105` (cuse). Upstream often changes a backport slightly, so if it
     doesn't reverse-apply, grep the new base for the lines it adds.
4. **World** (nextbsd-freebsd-compat): the same rebase and audit over the
   whole tree; keep shared files identical to the kernel's patches.
5. **Kexts**: rebuild all four kext repos on the new kernel SDK:
   nextbsd-kernel-extensions, -graphics and -audio (the kernel's chain run
   dispatches these three, but its token returns 403 since nextbsd-kernel#463:
   start them by hand), then -nvidia by hand once graphics has published. A kernel merge to main dispatches none of them. For
   graphics, move `DRM_KMOD_REF` to the drm-kmod branch for the base, rebase
   `graphics/drm-kmod-patches/`, and redo its audit table.
6. **Userland, contrib, pkg, images**: rebuild in that order. The user starts
   nextbsd-pkg and nextbsd/nextbsd builds by hand; ask, don't dispatch.

Merge in dependency order (toolchain, kernel, kexts, world, contrib/userland,
pkg, images), each only after its own CI passes. A kext built for the old
kernel refuses the new one (`MODULE_KERNEL_MAXVER` is derived from
`__FreeBSD_version`), so kernel and kexts ship together.

## What CI proves, and what it doesn't

- **kernel / world / kext builds**: every patch applies and every file
  compiles. A flipped gate usually shows up here as a type error, as nvpair.c
  did (`-Wincompatible-function-pointer-types`).
- **kernel CI's QEMU boot and the ZFS smoke test** (`ci/zfs-smoke.sh`): the
  kernel boots, and a file-backed pool can be created, written, snapshotted,
  exported, imported and scrubbed.
- **Not proved**: a flipped gate that compiles both ways but behaves
  differently at run time. That is why the audit is run on every move, not
  only when a build fails.
