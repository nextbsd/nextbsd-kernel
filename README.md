# nextbsd-kernel

NextBSD kernel: source patches (`patches/`), custom config (`config/NEXTBSD`),
and the build workflow. Builds run inside the
[`nextbsd-toolchain`](https://github.com/nextbsd/nextbsd-toolchain)
container, which already carries the exact baked `/usr/src`.

## Layout

```
patches/
  series      # ordered patch list (one filename per line, no comments)
  *.patch     # git format-patch diffs
config/
  NEXTBSD     # kernel config (include GENERIC; ident NEXTBSD)
src-overlay/  # NextBSD's own kernel sources + their sys/conf fragments
abi/
  ABI         # the kernel version, set by hand (see below)
ci/
  prepare-src.sh  # all source preparation (see below)
  package-sdk.sh  # the kernel SDK
  verify-zfs.sh   # build gate: ZFS is compiled into the kernel
  zfs-smoke.sh    # on-image ZFS check the PR smoke tests run
  smoke-overlay.sh  # nextbsd-ci manifest overlay for that check
.github/workflows/build.yml
```

## ZFS

ZFS is compiled into the kernel (`options ZFS` in `config/NEXTBSD`) on amd64,
arm64 and NEXTBSD-RPI5. It is FreeBSD's own OpenZFS, the copy in the
releng/15.2 tree this kernel builds (`sys/contrib/openzfs`), unmodified: no
fork, no OpenZFS from elsewhere, no `zfs.ko` and no kext. The world's
`/sbin/zfs` and `/sbin/zpool` come from the same source. Root stays UFS
(`ROOTDEVNAME`), and the swap-file and dump-file pagers stay UFS-only.

The build fails if ZFS is not in a kernel (`ci/verify-zfs.sh`: its objects,
its symbols and its arch assembly, for NEXTBSD and NEXTBSD-RPI5). The PR smoke
tests boot each arch and run `ci/zfs-smoke.sh` on the image: a file-backed
pool, a dataset with a write and a snapshot, export, import, scrub.

## Booting the live ISO from Ventoy

A Ventoy stick boots the ISO as a file, which the kernel can't see by itself.
The `VENTOY` GEOM class (`src-overlay/sys/geom/ventoy/g_ventoy.c`) publishes
that file as the read-only disk `/dev/ventoy/IMAGE`, and the live init finds
the `NEXTBSD` volume on it. It needs the ISO to carry an empty map at
`/boot/kernel/geom_ventoy.ko`, preloaded as type `ventoy_map`, which Ventoy
fills in; nextbsd's `build.sh` makes it. Without a filled map the class does
nothing.

## Source preparation

`ci/prepare-src.sh <target> <target_arch> <nextbsd-userland checkout> [srcdir]`
turns the toolchain image's unpatched `/usr/src` into the NextBSD kernel tree:
`patches/series`, the NextBSD identity, the regenerated syscall tables, the
config, `src-overlay/` and its `sys/conf` wiring, and the generated MIG servers.
The kernel build runs it; the kext builds no longer do, since they build
against the kernel SDK (below). Anything new that changes the source before a build goes in this
script, not in a workflow step.

## Triggers

- `repository_dispatch: toolchain-updated`: a chain run. It uses the
  SHA-pinned toolchain image and, after publishing, **dispatches
  `kernel-updated` to nextbsd-kernel-extensions and nextbsd-kernel-extensions-graphics**. The chain starts at
  freebsd-src's daily sync when `releng/15.2` moves, or by hand with
  freebsd-src's `Sync Fork` workflow and `force` checked.
- `push` to `main` touching `patches/`, `config/`, `src-overlay/`, `abi/`, `ci/` or the
  workflow: rebuilds and publishes the kernel on the `<arch>-latest` image. It
  does **not** rebuild the kexts; run the chain by hand when a merge should
  reach them.
- `pull_request`: build and boot test (with the ZFS check above) only, never
  publishes or dispatches.
- `workflow_dispatch`: manual; publishes but does not dispatch.

A new push to a PR cancels that PR's previous run. Runs on `main` queue.

## Kernel version and kext ABI

The kernel version is a fixed, Darwin-style release kept in `abi/ABI`
(`version 27.1.0`), not a build stamp (#376). `ci/prepare-src.sh` writes it
into `newvers.sh`, so:

```
kern.osrelease (uname -r)  27.1.0
kern.version   (uname -v)  NextBSD Kernel Version 27.1.0: <date>; root:nextbsd-kernel-<shortsha>~<attempt>/RELEASE_<ARCH>
```

`<shortsha>` is this repo's commit, `<attempt>` the CI run attempt, and
`<ARCH>` is `X86_64`, `ARM64`, or `ARM64_BCM2712` for NEXTBSD-RPI5.
`kern.ostype` stays `NextBSD` and `REVISION` is unchanged.

`ci/prepare-src.sh` also sets `__FreeBSD_version` in `sys/sys/param.h` from
the same version, major×100000 + minor×1000 + patch×10: **2701000** for
27.1.0, so `kern.osreldate` is 2701000. The world builds with the same value
(nextbsd-freebsd-compat's `NEXTBSD_VERSION`), and nextbsd-pkg fails a build
whose world and kernel disagree. The kernel and its kexts must agree on it:
each kext's `MODULE_KERNEL_MAXVER` is `roundup(__FreeBSD_version, 100000) - 1`,
so a kext built at 1501000 refuses this kernel. The kext builds run
`prepare-src.sh` too, so they get the same value. The source is still the
releng/15.2 API and the toolchain triple stays `*-freebsd15.1`. Patch `0075`
keeps `gone_in()` comparing against 15, so its "To be removed in FreeBSD N"
notices and `debug.obsolete_panic` behave as on releng/15.2.

Because 27xxxxx passes every FreeBSD "16 or newer" test, a `__FreeBSD_version`
gate that picks an API can take a path releng/15.2 doesn't have. Each such
gate is fixed with a source patch that keeps the releng/15.2 code (no
build-time defines), as the world and drm-kmod do: `patches/0106` (OpenZFS's
nvpair.c) is the kernel's. The Claude Code skill
[`.claude/skills/freebsd-base-bump`](.claude/skills/freebsd-base-bump/SKILL.md)
has the rule, the audit that finds these gates, every place the base is
pinned, and the steps for moving to 15.2 or 16.0.

The scheme:

- `27` is the major release while NextBSD is based on FreeBSD 15; FreeBSD
  16.0 is NextBSD 28.0.0.
- The minor goes up with each FreeBSD point release (27.1.0, and later 27.1.0
  on releng/15.2, 27.2.0 on 15.3) and whenever the kext ABI changes, so
  Continuous is always numbered above Beta. See the wiki's
  [Minor version bump](https://github.com/nextbsd/nextbsd/wiki/Minor-Version-Bump).
- `27.1` (major.minor) is the **kext ABI version**: kexts built for 27.0
  refuse a 27.1 kernel, and the other way round.
- A patch release (27.1.x) is a kernel change that keeps the ABI.

The version is set by hand in `abi/ABI`. It is bumped when the maintainer
decides the ABI kexts build against has changed; no build changes it. The
kernel SDK carries it as `KERNEL-VERSION` (27.1.0) and `KERNEL-ABI-VERSION`
(27.1), and `continuous` publishes both as assets and lists them in the
release notes.

## KERNEL-BUILD-ID

`KERNEL-BUILD-ID` holds the **kext ABI version**, major.minor of `abi/ABI`
(`27.1`), #376. Each build stamps it into `sys/NEXTBSD/KERNEL-BUILD-ID` in its
obj tree, so it is in both `nextbsd-kernel-<arch>.tar.gz` and
`kernel-sdk-<arch>.tar.gz`, and publishes it as the `KERNEL-BUILD-ID` release
asset; it always equals `KERNEL-ABI-VERSION`. Both arches and NEXTBSD-RPI5
share it.

The kext repos copy it from the SDK they built against into every kext's
`NBSDKernelBuildID`, next to `NBSDKernelABIVersion` (from `KERNEL-ABI-VERSION`),
and packaging and the image lanes refuse a kernel and kexts whose IDs differ
(#326). A kernel change that keeps the ABI version therefore needs no kext
rebuild; bumping `abi/ABI` to the next minor makes every kext stale until it is
rebuilt. The key names are kept for the pinned nextbsd-ci and nextbsd-pkg
checks.

Until #376 the ID was `<commit>.<run_id>.<run_attempt>`, one per build. The
build is still identified: the full commit is `kernel_commit=` in the SDK's
`SDK-INFO`, and the short commit and run attempt are in `kern.version`.

## Kernel SDK

The kernel is built with `NO_MODULES=yes`. Kexts are built against
`kernel-sdk-<arch>.tar.gz` (#327, made by `ci/package-sdk.sh`): the kernel's
headers and the module-build inputs `kmod.mk` names, the generated
`opt_*.h`/`*_if.h`, the exported-symbol list, the `KERNEL-BUILD-ID`, the
kernel and ABI versions (above), and `SDK-INFO` with the kernel commit. A
kext repo points `SYSDIR` (and `KERNBUILDDIR` where it wants the kernel's
options) into it, so it needs neither this repo's source nor the obj tree, and
never relinks the kernel. The full obj tree is not published.

See [`patches/README.md`](patches/README.md) for the patch workflow.
