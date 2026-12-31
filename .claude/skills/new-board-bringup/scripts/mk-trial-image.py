#!/usr/bin/env python3
#
# Copyright (c) 2026 Simon Peter
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Usage: mk-trial-image.py U-BOOT.BIN TEXT_BASE RAM_BASE OUT
#
# Wraps a U-Boot proper (u-boot.bin, device tree appended) so that a running
# U-Boot can start it with "booti": booti is the only command that shuts the
# running U-Boot down properly (devices stopped, caches and MMU off) before
# jumping, which is the state U-Boot proper expects from TF-A. booti insists
# on a Linux arm64 Image header, so one is put in front. Its text offset
# places the header right below TEXT_BASE, because U-Boot is not position
# independent and has to run at its link address.
import struct
import sys

src, text_base, ram_base, out = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3], 0), sys.argv[4]
HEADER = 64
data = open(src, "rb").read()
text_offset = text_base - HEADER - ram_base
# booti aligns the RAM base to 2 MiB before adding the offset
if ram_base % 0x200000 or text_offset <= 0:
    sys.exit("RAM base must be 2 MiB aligned and below TEXT_BASE")
header = struct.pack(
    "<IIQQQQQQII",
    0x14000000 | (HEADER // 4),  # b <end of header>
    0,
    text_offset,
    HEADER + len(data),
    0,  # flags: little endian, placement fixed by text_offset
    0, 0, 0,
    0x644D5241,  # "ARM\x64"
    0,
)
assert len(header) == HEADER
open(out, "wb").write(header + data)
