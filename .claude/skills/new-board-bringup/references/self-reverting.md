# Risky moves must revert by themselves

On 2026-12-29/30 the Pine A64+ needed the user's hands nine times in one evening: freezes from
display driver test builds installed for autoload, a watchdog that was never armed, and a new
U-Boot that hung so the card had to go to the host's reader. Every one of these was avoidable.

## Rule

Before any step that can leave the board unbootable, frozen or unreachable, set it up so that
the working state comes back WITHOUT the user. Pick the highest level that is feasible and tell
the user which level applies before the step:

1. Reverts by itself (watchdog reset or a timer) - no user action.
2. Reverts on a plain power cycle - one user action, no tools.
3. Needs the serial console (stop at the boot loader prompt, boot something else).
4. Needs the card in the host's reader.

Level 4 is never acceptable as the plan when 1-3 can be built. "The old image is kept as a
rollback" is not a safety net if using it needs the reader. Building the net is part of the
task, not an extra.

Prove the net before relying on it: trigger it once on purpose with the known-good state
(let the watchdog expire, boot with the marker and a deliberately missing trial file).

## Patterns

Tags: [proven] = used on the board; [design] = not yet run, verify first.

### Kernel driver (kext / module) [proven]
- The known-good driver stays installed for boot. The test build lives in the home directory
  and is loaded by hand. Install for autoload only after it survived by-hand loading, X start
  and one user check.
- Arm the watchdog first and check that it IS armed. FreeBSD/NextBSD on Allwinner: timeout 8;
  16 is refused with "Can't arm, timeout is more than 16 sec" in the kernel log and the command
  still looks fine. Read the kernel message, do not assume. A frozen bus can also stop the
  watchdog: if a reset did not come, say so and stop that kind of test.
- Set panics to reboot, not to the debugger.
- A driver loaded from the root disk cannot stop the root disk from being found; but a driver
  autoloaded early can freeze every boot. Rescue for that (level 3): at the boot loader prompt
  boot the previous OS release's kernel, which refuses the new kexts, then fix over ssh:
  `setenv devtype mmc; setenv devnum 0; setenv distro_bootpart 1; load mmc 0:1 ${scriptaddr} boot-27.0.scr; source ${scriptaddr}`
  Keep such an older kernel and its boot script on the boot partition for exactly this.
- Hunting a freeze: one register read or one step per stamp on the serial console, kernel
  messages verbose on serial for those boots. No blind loads.

### Kernel image, boot arguments, boot script [design]
- Never overwrite the file the boot uses. Write the trial beside it (`kernel-trial.img`,
  `env-trial.txt`) and let the boot script use it once: the script checks a marker file,
  removes the marker FIRST (`fatrm`, needs CONFIG_FAT_WRITE), then boots the trial. A hang is
  cured by a power cycle (level 2). With the watchdog started by the boot loader it becomes
  level 1.
- Alternative: U-Boot's boot counter (CONFIG_BOOTCOUNT_LIMIT, `bootlimit`, `altbootcmd`): the
  OS resets the counter after a good boot; after N failed boots `altbootcmd` boots the
  known-good set.
- Promote the trial to the real name only from the running, checked system.

### One-shot kernel trial with a watchdog [proven on the Pine A64+ 2026-12-30]
- `boot.scr.uimg` (tried before `boot.scr`): if a marker file is there, remove it, check it is
  gone, arm the watchdog, load the trial kernel from its own file and `booti`; if the load
  fails, `sleep 30` so the watchdog resets. Without the marker the script just returns and
  distro boot goes on to the untouched `boot.scr`. Prove the net with the trial file missing.
- A loader without the `wdt` command: A64 `mw.l 0x01c20cb4 1; mw.l 0x01c20cb8 0xb1;
  mw.l 0x01c20cb0 0x14af` (16 s, whole system).
- The kernel's `aw_wdog` disarms it at attach: only the early boot is covered. Add
  `debug.debugger_on_panic=0` to the trial arguments so a panic returns to the proven kernel.

### Boot loader [proven on the Pine A64+ 2026-12-30]
- The proven SPL + U-Boot stay at their place on the card. Try a new U-Boot proper by
  chainloading it from the boot partition with the marker mechanism above, never by
  overwriting the proven one first.
- How to chainload on arm64 (worked: QEMU virt at EL2, U-Boot 2026.10 starting a second
  U-Boot linked at 0x4a000000):
  - Use `booti`, not `go`. `booti` stops devices and switches caches and MMU off before the
    jump, the state U-Boot proper expects from TF-A. `go` jumps with the MMU on and the old
    page tables at the top of RAM, where the new U-Boot relocates itself; `dcache off` would
    be needed first and CONFIG_CMD_CACHE is often not built (it is not in our sunxi config).
    TF-A is not involved: the running U-Boot is already at EL2 and stays there.
  - `booti` wants a Linux arm64 Image header. Put 64 bytes in front of `u-boot.bin` (the one
    with the device tree appended) with a text offset that places the header right below
    CONFIG_TEXT_BASE, since U-Boot is not position independent. Tool:
    `scripts/mk-trial-image.py u-boot.bin TEXT_BASE RAM_BASE out`.
    Then `load ... ${kernel_addr_r} u-boot-trial.img; booti ${kernel_addr_r} - ${fdtcontroladdr}`.
  - `bootm` with a legacy image marked as a Linux kernel does NOT work: "Bad Linux ARM64 Image
    magic", and it then RESETS the board.
  - The trial starts on hardware the first U-Boot already set up (display link up, USB was
    started), so it is like a warm reset: it proves "does not hang, boots the OS", not the
    cold-boot picture.
- `fatrm` exists when CONFIG_FAT_WRITE is on (ENV_IS_IN_FAT selects it; check with
  `strings loader.bin | grep -x fatrm`). After `fatrm`, test that the marker is really gone
  and start nothing if it is not (a marker that cannot be removed would repeat the trial on
  every boot). Marker logic tested in the U-Boot sandbox on a FAT image, four cases.
- A new boot script does not have to replace `boot.scr`: distro boot tries `boot.scr.uimg`
  first and goes on to `boot.scr` when that script fails ("SCRIPT FAILED: continuing...").
  Install the new script under that name and keep the proven `boot.scr`.
- Only what cannot be chainloaded (SPL, DRAM init, TF-A) is written directly, alone, with every
  other change left out, and only after a config diff against the proven build in which each
  changed option is justified. One change per write.
- USB boot mode (Allwinner FEL, Rockchip MaskROM, i.MX SDP) loads a boot loader into RAM and
  changes nothing on the card, but is rarely hands-free: an Allwinner boot ROM enters FEL only
  when it finds no bootable card (or a FEL key), so the card has to come out, and the Pine
  A64+ needs a USB A-to-A cable on its upper USB port (unverified). Chainloading is the
  better net when a proven loader is already on the card.
- Console options are a known way to hang early. Proven case: CONFIG_SYS_CONSOLE_IS_IN_ENV
  off with CONFIG_CONSOLE_MUX on writes through a NULL table in `console_init_r`
  (U-Boot 2026.10); the sandbox build crashes with SIGSEGV at that line, the A64 hung right
  after "Err:". Build the sandbox with the same console options BEFORE any board test:
  `make sandbox_defconfig` + fragment, `NO_SDL=1`, run `./u-boot -T` under `script` for a tty.

### Display mode, X or desktop configuration, network settings [proven pattern, write it per case]
- Start a timer that restores the previous state, then apply the change, then cancel the timer
  once the check passed:
  `(sleep 120; restore_cmd) & t=$!; apply_cmd; check && kill $t`
  This covers a black screen or a lost network connection without a reboot (level 1).
- Never change the network setup of the only path into the board without this.

### Tests that need the user's eyes or ears
- Hold the board still from the request until the answer is passed back: no reboot, no script,
  nothing that moves the pointer or the mode.
- Say exactly what was changed before the test, and one change per test.
- A board without a battery-backed clock shows a wrong time and a jumping uptime after a cold
  start: do not conclude "it rebooted" from uptime alone, compare with the serial log.

## Before every risky step - checklist

- Which level (1-4) applies, and did I tell the user?
- Is the net armed? Evidence (kernel message, marker removed, timer pid).
- Is the serial log growing right now? (Write a test line from the board; the logger dies
  silently. One process only on the serial device.)
- Is only ONE thing changing compared with the last good state?
- Files synced (fsync + sync twice) and a few seconds waited before a reboot?
- If the net fails: what exactly does the user have to do, written down before the step.
