# Techniques and traps (from the Pine A64+ bring-up, 2026-12-29)

Worked example with every measurement: `~/pine-a64-nextbsd/pine-a64-nextbsd.md`.

## Serial through the user's screen session

`screen` holds the tty exclusively, so `cat`/`stty` on it fail with "busy".

- Send: write the line to a file, `screen -S <id> -X readbuf <file>`, `screen -S <id> -X paste .`.
  Do not use `-X stuff`: it interprets backslashes, `^` and `$`.
- Read: `screen -X logfile <path>; screen -X logfile flush 0; screen -X log on`, remember the
  log size before sending and print from that offset. `hardcopy` wraps at 80 columns and is
  written late. Output can still lag a second or two: wait before reading.
- Never `sed -i` a log that screen is writing (new inode, screen keeps the old one). Rewrite in
  place with same-length replacements.
- Stop U-Boot autoboot: send a space every 0.15 s until `=> ` shows up in the log, then send
  Ctrl-U to clear the typed spaces. With a video console the prompt line carries escape
  sequences: match `=> ` anywhere in the line, not `^=> `.
- U-Boot has no flow control: one command per paste, 2-3 s apart.

## First boot without code changes

A NextBSD Raspberry Pi card is MBR with the first partition at sector 8192: the 4 MiB before it
are free. Allwinner boot ROMs load the SPL from 8 KiB (and 128 KiB), so the board's U-Boot fits
in that gap, the Pi firmware never sees it, and the card boots both families.

1. U-Boot for the board: FreeBSD package `u-boot-<board>` from pkg.freebsd.org
   (`FreeBSD:15:aarch64/latest/All/`, a `.pkg` is a zstd tar) gives
   `u-boot-sunxi-with-spl.bin`. Check the eGON header, then
   `dd if=... of=/dev/sdX bs=1k seek=8 conv=notrunc,fsync` and compare the readback.
2. At the U-Boot prompt (kernel is the raw arm64 image the Pi uses, `kernel8-rpi.img`):

   ```
   fdt move ${fdtcontroladdr} ${fdt_addr_r} 0x20000
   fdt addr ${fdt_addr_r}; fdt resize 8192
   <device tree fixups>
   fatload mmc 0:1 ${kernel_addr_r} kernel8-rpi.img
   setenv bootargs "FreeBSD: -v -D -h <same arguments as the Pi's cmdline.txt>"
   booti ${kernel_addr_r} - ${fdt_addr_r}
   ```

   - The kernel reads `/chosen/bootargs` after the guard `FreeBSD:`; kenv variables go there too.
   - `-D -h` = dual console. Without it the console moves to the screen as soon as a framebuffer
     exists and serial goes silent, which looks like a hang.
   - Work on a copy of the device tree, U-Boot needs its own intact.
3. Silent serial after launchd does not mean a hang: Pi images have no serial login. Plug in
   Ethernet, find the host by mDNS (`avahi-browse -atrp`) and match it by a hash of its MAC.
4. Then `boot.scr`: the same commands in `boot.cmd`, kernel arguments from a one-line
   `nextbsd-env.txt` (`bootargs=...`, `env import -t`), built with U-Boot's `tools/mkimage -A
   arm64 -T script -C none`. Use `${devtype} ${devnum}:${distro_bootpart}`, never a hard-coded
   device. Distro boot finds `/boot.scr` on the first FAT partition.

## Device tree fixups seen so far

Mainline U-Boot passes its own device tree, which follows Linux bindings (and may be U-Boot's
older copy, not current Linux). FreeBSD drivers often expect something else.

| Symptom | Cause | Fixup |
|---|---|---|
| A64: unstable time | kernel tests `allwinner,sun50i-a64-unstable-timer`, DT has `allwinner,erratum-unknown1` | `fdt set /timer allwinner,sun50i-a64-unstable-timer` |
| `VT(simplefb): resolution 0x0` | `vt_simplefb` takes the first `simple-framebuffer` under /chosen, also a disabled one | `fdt rm /chosen/framebuffer-lcd` |
| PMIC "cannot allocate resources" | interrupt controller node claimed by a driver that rejects its cell count | do not work around blindly: an attaching PMIC driver may reprogram rails |
| no pcm device, "cpu node is missing" | `audio_soc` wants `simple-audio-card,cpu` directly under the card | overlay with the old layout |

Every fixup is a kernel bug to fix properly afterwards; the fixup only proves the diagnosis.

## HDMI

FreeBSD has no display driver for most of these SoCs: the picture is U-Boot's framebuffer
(`simple-framebuffer` with `booti`, GOP with `bootefi`), X runs on `scfb`.

- `bdinfo` -> `Video = ... inactive` means U-Boot did not bring the display up. `dm tree` shows
  which half probed. U-Boot gives up silently: rebuild with `#define DEBUG` in the display
  driver to see why.
- Causes found: EDID read fails (monitor that sleeps until it gets a signal; a capture dongle
  on the same port read fine) and stock defconfig without PMIC driver, so the HDMI supply rail
  is never enabled. Fixes: enable `DM_PMIC`, `PMIC_AXP`, `REGULATOR_AXP`, `SYS_I2C_SUN8I_RSB`;
  patch the display init to drive CEA 1920x1080@60 when there is no EDID.
- Hot-plug bit and rail state can be read at the prompt (`md.l <phy status>`,
  `regulator status -a`).
- Pass `hw.regulator.disable_unused=0` while the kernel has no consumer for the display rails.
- NextBSD's splash needs a framebuffer from the loader or from the Pi framebuffer driver's
  hook; a `booti` start on a simple framebuffer shows no splash until the kernel is taught.
- See the screen yourself with a UVC capture dongle (**nextbsd-boot**, hdmi-capture): one frame
  per second and a contact sheet (`ffmpeg ... -vf "select=...,tile=4x3"`) is enough to follow a
  boot. Only one ffmpeg can hold the device. The dongle has its own EDID (720p).

## Building and deploying U-Boot

- Host with `aarch64-linux-gnu-gcc`: TF-A `make PLAT=<plat> bl31`, U-Boot `make
  <board>_defconfig`, `make CROSS_COMPILE=aarch64-linux-gnu- BL31=.../bl31.bin SCP=/dev/null`.
  About two minutes.
- Deploy with the card in the board: boot the OS, copy the image over SSH, `sysctl
  kern.geom.debugflags=16`, `dd of=/dev/sdda0 bs=1k seek=8 conv=sync`, compare the readback
  hash, reset the flag, `sync; sync`, `shutdown -r now`, catch the prompt.
- Files on the FAT partition: `mount_msdosfs /dev/sdda0s1 /mnt`, copy, `fsync` the files (not
  the mount point: "Invalid argument"), `umount`, `sync; sync`.

## Agents

One agent per subsystem, sonnet, with a common brief file: trees are read-only, no board
access, write only under `work/<topic>/`, deliver `REPORT.md` (root cause with file:line),
patch files, and `BOARD-TESTS.md` with the exact commands for the board owner. Ask for a
zero-kernel-change test (U-Boot `fdt` commands or an overlay) next to the proper kernel patch.
Tell them what was measured, never what you suspect. Port from other BSDs first, from Linux
only by reimplementation.

Agents report causes with confidence they have not earned: nothing counts until it ran on the
board. Review PMIC and clock patches hardest; they can damage a boot beyond a reset.

## Traps

- A stale SPL at 8 KiB wins over one at 128 KiB (FreeBSD's offset): use a clean card or 8 KiB.
- A warm reboot is not a cold boot: one root-mount failure appeared only after `shutdown -r`.
- An EFI loader boot that shows the splash and then nothing is not diagnosable over serial;
  record HDMI.
- A monitor's "it was connected the whole time" says nothing about EDID.
- `/Developer` is root-owned: project notes go to a directory in the home folder.

- Always send the contact sheet of every recording to the user (SendUserFile, rendered), unasked.
