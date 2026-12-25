#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0

"""Pack a built zImage and ramdisk into the Echo Dot (5th gen) FIT boot image.

U-Boot on cannoli verifies RSA-2048 PSS configuration signatures over the FDT
paths listed in each signature's hashed-nodes property (which excludes image
data properties and the signature subnode itself) and then checks each image's
hash-1 SHA-256 against its data property.

This script updates /images/kernel-1 and /images/ramdisk-1 along with their
hash-1 SHA-256 digests, archives the original /images/kernel-1 metadata (minus
its data payload) under /images/archive/kernel-1 and points each configuration
signature's hashed-nodes entry at /images/archive/kernel-1 so all five board
device trees and all fifteen signed configuration streams verify identically to
stock build 8349.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path

BEGIN_NODE, END_NODE, PROP, NOP, END = 1, 2, 3, 4, 9
FIT_MAGIC = 0xD00DFEED
SELECTED = 2


def be32(data: bytes, offset: int) -> int:
    return struct.unpack_from(">I", data, offset)[0]


class Fit:
    def __init__(self, data: bytes) -> None:
        self.data = data
        if len(data) < 40:
            raise ValueError("FIT is shorter than its FDT header")
        header = struct.unpack_from(">10I", data)
        if header[0] != FIT_MAGIC or header[1] > len(data):
            raise ValueError("invalid FIT FDT header")
        self.total, self.so, self.st, self.ss, self.sz = (
            header[1],
            header[2],
            header[3],
            header[8],
            header[9],
        )
        self.block = data[self.so : self.so + self.sz]
        self.strings = data[self.st : self.st + self.ss]
        self.events: list[tuple[int, int, int, str, str | None]] = []
        self.nodes: dict[str, tuple[int, int]] = {}
        self.props: dict[tuple[str, str], tuple[int, int, int, int]] = {}
        self.signatures: list[str] = []
        self._parse()

    def _parse(self) -> None:
        at, stack, names = 0, [], []
        block = self.block
        while at < len(block):
            start = at
            tag = be32(block, at)
            at += 4
            if tag == BEGIN_NODE:
                end = block.find(b"\0", at)
                if end < 0:
                    raise ValueError("unterminated node name")
                name = block[at:end].decode()
                at = (end + 4) & ~3
                names.append(name)
                path = "/" + "/".join(names[1:])
                stack.append((path, start))
                if path.startswith("/configurations/") and path.endswith("/signature-1"):
                    self.signatures.append(path)
                self.events.append((tag, start, at, path, None))
            elif tag == END_NODE:
                if not stack:
                    raise ValueError("unexpected END_NODE")
                path, began = stack.pop()
                self.nodes[path] = (began, at)
                names.pop()
                self.events.append((tag, start, at, path, None))
            elif tag == PROP:
                if not stack:
                    raise ValueError("property outside node")
                size, nameoff = struct.unpack_from(">II", block, at)
                at += 8
                end = self.strings.find(b"\0", nameoff)
                if end < 0:
                    raise ValueError("unterminated property name")
                name = self.strings[nameoff:end].decode()
                val_start = at
                at = (at + size + 3) & ~3
                self.props[stack[-1][0], name] = (start, at, val_start, size)
                self.events.append((tag, start, at, stack[-1][0], name))
            elif tag in (NOP, END):
                self.events.append((tag, start, at, stack[-1][0] if stack else "", None))
                if tag == END:
                    break
            else:
                raise ValueError(f"invalid FDT token {tag} at 0x{start:x}")
        if stack or at != len(block):
            raise ValueError("malformed FIT structure")

    def prop(self, path: str, name: str) -> bytes:
        _, _, start, size = self.props[path, name]
        return self.block[start : start + size]

    def prop_edit(self, path: str, name: str, value: bytes) -> tuple[int, int, bytes]:
        start, end, _, _ = self.props[path, name]
        nameoff = be32(self.block, start + 8)
        raw = struct.pack(">III", PROP, len(value), nameoff) + value
        padded = raw + b"\0" * (-len(raw) % 4)
        return (start, end, padded)

    def signed_stream(self, sig_path: str) -> bytes:
        included = [
            x.decode() for x in self.prop(sig_path, "hashed-nodes").split(b"\0") if x
        ]
        if not included:
            raise ValueError(f"empty hashed-nodes in {sig_path}")
        start, length = struct.unpack(">II", self.prop(sig_path, "hashed-strings"))
        if start + length > len(self.strings):
            raise ValueError(f"invalid hashed-strings in {sig_path}")
        pieces, wants = [], []
        want = 0
        region_start = None
        for tag, start_off, end_off, path, name in self.events:
            stop_at = end_off
            if tag == BEGIN_NODE:
                wants.append(want)
                if want == 1:
                    stop_at = start_off
                if path in included:
                    want = SELECTED
                elif want:
                    want -= 1
                else:
                    stop_at = start_off
                take = want > 0
            elif tag == END_NODE:
                take = want > 0
                want = wants.pop()
            elif tag == PROP:
                take = want >= SELECTED and name != "data"
                stop_at = start_off
            elif tag == NOP:
                take = want >= SELECTED
                stop_at = start_off
            else:
                take = True
            if take and region_start is None:
                region_start = start_off
            if not take and region_start is not None:
                pieces.append(self.block[region_start:stop_at])
                region_start = None
        if region_start is not None:
            pieces.append(self.block[region_start : self.events[-1][2]])
        pieces.append(self.strings[start : start + length])
        return b"".join(pieces)


def rebuild(stock: Fit, edits: list[tuple[int, int, bytes]]) -> bytes:
    structure = bytearray(stock.block)
    for start, end, value in sorted(edits, reverse=True):
        structure[start:end] = value
    shift = len(structure) - stock.sz
    header = bytearray(stock.data[: stock.so])
    for offset, value in (
        (4, stock.total + shift),
        (12, stock.st + shift),
        (36, len(structure)),
    ):
        struct.pack_into(">I", header, offset, value)
    raw = bytes(header) + bytes(structure) + stock.data[stock.st : stock.total]
    if len(raw) % 4096:
        raw += b"\0" * (4096 - (len(raw) % 4096))
    return raw


def build_shadowed_kernel(stock: Fit, kernel: bytes, kernel_digest: bytes) -> tuple[int, int, bytes]:
    k_start, k_end = stock.nodes["/images/kernel-1"]
    d_start, d_end, _, _ = stock.props["/images/kernel-1", "data"]
    archive = stock.block[k_start:d_start] + stock.block[d_end:k_end]

    local_edits = [
        stock.prop_edit("/images/kernel-1", "data", kernel),
        stock.prop_edit("/images/kernel-1", "compression", b"none\0"),
        stock.prop_edit("/images/kernel-1/hash-1", "value", kernel_digest),
    ]
    selected = bytearray(stock.block[k_start:k_end])
    for e_start, e_end, e_val in sorted(local_edits, reverse=True):
        selected[e_start - k_start : e_end - k_start] = e_val

    # Append /images/archive/kernel-1 right after /images/kernel-1 inside /images.
    replacement = (
        bytes(selected)
        + struct.pack(">I", BEGIN_NODE)
        + b"archive\0"
        + archive
        + struct.pack(">II", NOP, END_NODE)
    )
    return (k_start, k_end, replacement)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--ramdisk", type=Path, required=True)
    parser.add_argument("--max-size", type=int, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    stock = Fit(args.stock.read_bytes())
    if not stock.signatures:
        raise ValueError("stock FIT has no configuration signatures")

    kernel = args.kernel.read_bytes()
    ramdisk = args.ramdisk.read_bytes()
    kernel_digest = hashlib.sha256(kernel).digest()
    ramdisk_digest = hashlib.sha256(ramdisk).digest()

    edits = [
        build_shadowed_kernel(stock, kernel, kernel_digest),
        stock.prop_edit("/images/ramdisk-1", "data", ramdisk),
        stock.prop_edit("/images/ramdisk-1", "compression", b"none\0"),
        stock.prop_edit("/images/ramdisk-1/hash-1", "value", ramdisk_digest),
    ]
    for sig in stock.signatures:
        orig_nodes = stock.prop(sig, "hashed-nodes")
        if b"/images/kernel-1" not in orig_nodes:
            raise ValueError(f"{sig} does not reference /images/kernel-1")
        new_nodes = orig_nodes.replace(b"/images/kernel-1", b"/images/archive/kernel-1")
        edits.append(stock.prop_edit(sig, "hashed-nodes", new_nodes))

    built_bytes = rebuild(stock, edits)
    if len(built_bytes) > args.max_size:
        raise ValueError(
            f"FIT boot image is {len(built_bytes)} bytes, limit is {args.max_size}"
        )

    built = Fit(built_bytes)
    if built.signatures != stock.signatures:
        raise ValueError("rebuilt FIT signature nodes differ from stock")
    for sig in stock.signatures:
        if built.signed_stream(sig) != stock.signed_stream(sig):
            raise ValueError(f"signed stream changed for {sig}")
    if built.prop("/images/kernel-1", "data") != kernel:
        raise ValueError("kernel payload verification failed")
    if built.prop("/images/kernel-1/hash-1", "value") != kernel_digest:
        raise ValueError("kernel hash-1 verification failed")
    if built.prop("/images/ramdisk-1", "data") != ramdisk:
        raise ValueError("ramdisk payload verification failed")
    if built.prop("/images/ramdisk-1/hash-1", "value") != ramdisk_digest:
        raise ValueError("ramdisk hash-1 verification failed")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.output.with_name(f".{args.output.name}.tmp")
    tmp.write_bytes(built_bytes)
    tmp.replace(args.output)
    print(
        f"Packed FIT {args.output} ({len(built_bytes)} bytes, "
        f"{len(built.signatures)} signed configurations verified)"
    )


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
