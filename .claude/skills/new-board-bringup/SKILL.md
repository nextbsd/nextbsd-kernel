---
name: new-board-bringup
description: Use when the user attaches a new single board computer and says "bring up this board", "port NextBSD to this board", "get NextBSD running on <board>" or similar - any arm64 U-Boot board (Allwinner, Rockchip, Amlogic, ...) that today runs a vendor Linux such as Armbian. A guided runbook that tells the user what to connect and what to do at each step and carries on until the desktop runs with all hardware supported - serial console through the user's screen session, inventory under Linux, board U-Boot in the gap of a NextBSD Raspberry Pi card (one card for both), first boot with booti and device tree fixups, network login, HDMI through U-Boot's framebuffer, HDMI capture dongle, unattended boot.scr, hardware support matrix, analysis agents per subsystem, kernel branch and CI, board tests. Includes helper scripts and the traps hit on the Pine A64+.
---

# Bring up a new board

Goal: the user attaches a board and says "bring up this board". You lead: say what to connect
and what to do, one request at a time, and keep going until every row of the hardware support
matrix is "works" or has a stated reason why it cannot.

- Techniques, device tree fixups, HDMI diagnosis, traps: [references/techniques.md](references/techniques.md)
- Worked example with all measurements: `~/pine-a64-nextbsd/pine-a64-nextbsd.md` (Pine A64+)
- Scripts: [scripts/](scripts/) - `board-ser`, `board-ssh`, `catch-uboot`, `deploy-uboot`,
  `hdmi-frames`, `inventory.sh`. Set `BOARD_LOG`, `BOARD_HOST`, `BOARD_USER` per board.
- Related skills: **nextbsd-boot** (splash, HDMI capture), **nextbsd-kext-development** (kernel,
  kexts), **nextbsd**, **mdns-first-discovery**, **gershwin-remote-systems**.

## Standing rules

- You own the board, its serial line and its card. Agents never touch them unless you grant
  read-only SSH in their brief.
- Never type a password into a login prompt. Ask the user to log in once; then set up
  passwordless sudo and serial autologin from that shell. An account without a password is fine.
- Never record MAC addresses, card or board serial numbers. The scripts filter them; filter
  anything else before it is saved or shown. Compare hosts by a hash.
- The vendor Linux card stays untouched as the rescue. Test on a second card.
- Ask before: downloading packages or images, writing to a block device (verify size and label
  right before `dd`), committing, pushing. One go-ahead does not cover the next action.
- Keep `~/<board>-nextbsd/<board>-nextbsd.md` current after every step, each statement tagged
  measured / source / web / forum / inference / unverified. Save every boot log there.
- Always show the user the contact sheet: after every HDMI recording build it with
  `hdmi-frames sheet` and send it (SendUserFile, rendered), unasked, every time.
- Risky moves revert by themselves. Before any step that can leave the board frozen, unbootable
  or unreachable (driver test build, kernel, boot arguments, boot script, boot loader, display
  or network settings), build and prove a safety net so the working state returns without the
  user: watchdog or timer first, power cycle second, serial third. Needing the card in the
  host's reader is never the plan. Never install an untested build where it loads at boot;
  never overwrite the file or boot loader the boot uses before the new one ran as a one-shot
  trial. Read [references/self-reverting.md](references/self-reverting.md) before the first
  such step and pass it on in the brief of every agent that gets the board.
- If a step still needs the user for a power cycle, say so before running it and batch such
  steps.
- Ask the user one thing at a time, with the exact action ("plug the Ethernet cable into the
  board and tell me"), and keep working on what does not depend on the answer.

## What to ask the user for (tell them up front)

| Item | Needed for | When |
|---|---|---|
| USB serial adapter on the board's debug UART (3.3 V, GND/TX/RX crossed) | everything | phase 1 |
| The board's Linux card and its login | inventory | phase 1 |
| A second SD card, ideally a NextBSD Raspberry Pi card | first boot | phase 3 |
| Ethernet cable to the LAN | login, file transfer | phase 4 |
| Monitor on HDMI | display | phase 5 |
| UVC HDMI capture dongle on the host, in place of or next to the monitor | so you can see the screen | phase 5 |
| USB keyboard, USB stick, headphones | USB, audio tests | phase 7 |
| Hands for power cycles | whenever a test hangs | always |

## Phase 1 - talk to it

1. `ls -l /dev/serial/by-id/`; `fuser -v /dev/ttyUSB0`. Ask the user to run
   `screen /dev/ttyUSB0 115200` in a terminal, log in, and leave it attached (or detach with
   Ctrl-a d). Drive it with `scripts/board-ser`.
2. Passwordless sudo and serial autologin need one password entry by the user; give them the
   one-line commands (see the worked example, section 1).
3. Exit: `board-ser 3 'uname -a'` prints the Linux kernel line.

## Phase 2 - know the board

1. Under Linux: model and `compatible` from `/proc/device-tree`, RAM, `lsblk`, `/proc/cmdline`,
   partition table, U-Boot version (`dd` the first 2 MiB `| strings | grep U-Boot`), EFI or
   `boot.scr`, and `dmesg` lines for PSCI, GIC, timer errata, UART address, MMC, ethernet, PMIC,
   USB, display.
2. In parallel, three agents (sonnet): (a) NextBSD source survey: are the SoC drivers in the
   `NEXTBSD` kernel config (it includes FreeBSD `GENERIC` and its `std.<soc>` files), what is a
   kext, what must be built in to reach root; (b) web: FreeBSD on this board (U-Boot port, `dd`
   offset, image layout, loader tunables, known problems); (c) web: NetBSD and OpenBSD on it.
3. Write the findings and a gap list into the document.
4. Exit: you can name the SoC family, the boot ROM's SPL offset, the U-Boot port, the console
   UART, and which drivers exist.

## Phase 3 - first boot, no code changes

1. Ask for the second card in the host's reader. Inspect read-only: partition table, gap before
   the first partition, kernels on the FAT partition (`grep -ac <soc string> kernel8-rpi.img`).
2. Ask before downloading the FreeBSD `u-boot-<board>` package and before writing it into the
   gap (`bs=1k seek=8` for Allwinner; other SoCs have other offsets and may need a different
   layout, check the FreeBSD release config for the board). Verify the readback.
3. Shut Linux down cleanly, start `scripts/catch-uboot wait` in the background, ask the user to
   swap cards and power on.
4. At the prompt: copy the device tree, apply fixups, `fatload` the generic kernel, Pi boot
   arguments plus `-v -D -h`, `booti`. Save the serial log.
5. Exit: launchd starts on serial. If not: read the last lines, fix one thing, repeat.

## Phase 4 - get in over the network

1. Ask for the Ethernet cable. `avahi-browse -atrp | grep -i nextbsd`; match the board by the
   hash of the MAC its ethernet driver printed. Use `scripts/board-ssh` (account `admin`, no
   password, `sudo -A`).
2. Check time (20 s on the board against the host), timers in use, load.
3. Exit: `board-ssh uptime` works and survives `scripts/catch-uboot reboot` plus a manual boot.

## Phase 5 - display

1. Ask for a monitor on HDMI, then for the capture dongle (`ls /sys/class/video4linux/*/name`,
   pick "USB Video"). `scripts/hdmi-frames` records one frame per second;
   `hdmi-frames sheet` makes a contact sheet you can read. Send every contact sheet to the
   user (SendUserFile, rendered), each time, unasked.
2. U-Boot must bring the display up: `bdinfo` (Video active?), `dm tree`, `regulator status -a`.
   If inactive, build U-Boot yourself with debug in the display driver (cross gcc on the host,
   TF-A first), fix the cause (PMIC driver for the supply rail, fixed mode when there is no
   EDID), deploy with `scripts/deploy-uboot`.
3. Boot with the framebuffer fixups and `hw.regulator.disable_unused=0`.
4. Exit: the user or the capture shows the desktop. Record flicker, wrong colors, missing splash
   as open items; do not stop for them.

## Phase 6 - make it boot by itself

1. `boot.cmd` with the same commands, kernel arguments from `nextbsd-env.txt` (derived from the
   Pi's `cmdline.txt`, quiet, with splash style), `mkimage`, copy both to the FAT partition from
   the running system, `fsync`, `umount`, `sync; sync`, reboot without touching the keyboard.
2. Exit: cold boot and warm reboot both reach the desktop unattended, and the card still boots a
   Raspberry Pi.

## Phase 7 - support matrix

1. `board-ssh 'sh -s' < scripts/inventory.sh`, filtered, saved next to the document.
2. One row per hardware function: driver, state (works / attached, untested / fails / no driver
   / disabled in DT), evidence. Ask the user to plug in a USB keyboard and stick, headphones, and
   test each port; ask what the screen shows where you cannot capture it.
3. Exit: every function of the board (from its schematic or the Linux device tree) has a row.

## Phase 8 - fix what is broken

1. Write a common brief file (trees, hard rules, deliverables: `REPORT.md`, patches,
   `BOARD-TESTS.md`) and start one sonnet agent per failing subsystem, in parallel. Give each
   the measured symptoms, never your guess. Ask for a zero-kernel-change test (U-Boot `fdt`
   commands or a DT overlay) next to the proper patch. Port from other BSDs first, from Linux
   only by reimplementation.
2. While they run, do the board tests that need no new kernel.
3. Review the results skeptically: nothing counts until it ran on the board. PMIC, regulator
   and clock patches get the hardest review, they can break a boot beyond a reset.
4. With the user's go-ahead: a branch off the latest upstream in the user's kernel fork, the
   patches in the series, CI build. Put the new kernel on the FAT partition under a second name
   and select it in `boot.scr`, so the old kernel stays as rescue.
5. Run each topic's `BOARD-TESTS.md`, one change per boot, update the matrix.
6. Repeat until the matrix is done. Then: image lane and CI for the board (one image for all
   families), upstream PRs (FreeBSD, U-Boot) for the generic fixes.

## When you are done

- Matrix complete, cold and warm boot unattended, document current, helper scripts for the
  board saved, patches on a branch with CI green.
- Update [references/techniques.md](references/techniques.md) with every new fixup, offset and
  trap of this board.
