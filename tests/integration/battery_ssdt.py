"""An SSDT with a battery, for QEMU's -acpitable: QEMU has no battery.

Assembled here by hand, so the test needs no ACPI compiler. In ASL:

    Scope (\\_SB) {
        Device (BAT0) {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, One)
            OperationRegion (CMS, SystemIO, 0x70, 2)      // the CMOS
            Field (CMS, ByteAcc, NoLock, Preserve) { CIDX, 8, CDAT, 8 }
            IndexField (CIDX, CDAT, ByteAcc, NoLock, Preserve) {
                Offset (0x4e), CHRG, 8                     // a spare byte
            }
            Name (PBST, Package (4) { 0, 0, 0, 0 })
            Method (_STA) { Return (0x1f) }
            Method (_BIF) {
                Return (Package (13) { 1, 5000, 4800, 1, 11100, 480, 100,
                                       10, 10, "AUREON", "1", "LION", "QEMU" })
            }
            Method (_BST) {
                Store (Zero, Local0)
                While (LLess (Local0, 62)) { Increment (Local0) }
                Store (Local0, CHRG)                       // through the CMOS
                Store (2, Index (PBST, 0))                 // charging
                Store (Multiply (CHRG, 48), Index (PBST, 2))
                Store (11100, Index (PBST, 3))
                Return (PBST)
            }
        }
        Device (ADP0) {
            Name (_HID, "ACPI0003")
            Method (_PSR) {
                If (LEqual (DerefOf (Index (\\_SB.BAT0._BST, 0)), 2)) { Return (One) }
                Return (Zero)
            }
        }
    }

The battery reads 2976 of 4800 (62%), charging, on AC power.
"""

from __future__ import annotations


def _length_value(n: int) -> bytes:
    """A PkgLength holding n itself (as field lists use it)."""
    if n < 0x40:
        return bytes([n])
    for extra in (1, 2, 3):
        if n < 1 << (4 + 8 * extra):
            out = [(extra << 6) | (n & 0x0F)]
            n >>= 4
            for _ in range(extra):
                out.append(n & 0xFF)
                n >>= 8
            return bytes(out)
    raise ValueError("too long")


def _package(op: bytes, body: bytes) -> bytes:
    """op, then a PkgLength that counts itself, then body."""
    for size in (1, 2, 3, 4):
        encoded = _length_value(len(body) + size)
        if len(encoded) == size:
            return op + encoded + body
    raise ValueError("too long")


def _name(path: str) -> bytes:
    out = b""
    if path.startswith("\\"):
        out, path = b"\\", path[1:]
    segs = [s.ljust(4, "_").encode() for s in path.split(".")]
    if len(segs) == 1:
        return out + segs[0]
    if len(segs) == 2:
        return out + b"\x2e" + b"".join(segs)
    return out + b"\x2f" + bytes([len(segs)]) + b"".join(segs)


def _int(n: int) -> bytes:
    if n in (0, 1):
        return bytes([n])
    for prefix, size in ((0x0A, 1), (0x0B, 2), (0x0C, 4), (0x0E, 8)):
        if n < 1 << (8 * size):
            return bytes([prefix]) + n.to_bytes(size, "little")
    raise ValueError(n)


def _str(s: str) -> bytes:
    return b"\x0d" + s.encode() + b"\x00"


def _pkg(items: list[bytes]) -> bytes:
    return _package(b"\x12", bytes([len(items)]) + b"".join(items))


def _method(name: str, args: int, body: bytes) -> bytes:
    return _package(b"\x14", _name(name) + bytes([args]) + body)


def _device(name: str, body: bytes) -> bytes:
    return _package(b"\x5b\x82", _name(name) + body)


LOCAL0 = b"\x60"
NULL_TARGET = b"\x00"


def _store(value: bytes, target: bytes) -> bytes:
    return b"\x70" + value + target


def _index(source: bytes, i: int) -> bytes:
    return b"\x88" + source + _int(i) + NULL_TARGET


def _return(value: bytes) -> bytes:
    return b"\xa4" + value


def ssdt() -> bytes:
    battery = _device("BAT0", b"".join([
        b"\x08" + _name("_HID") + b"\x0c" + (0x0A0CD041).to_bytes(4, "little"),
        b"\x08" + _name("_UID") + _int(1),
        b"\x5b\x80" + _name("CMS") + b"\x01" + _int(0x70) + _int(2),
        _package(b"\x5b\x81", _name("CMS") + b"\x01"
                 + _name("CIDX") + _length_value(8) + _name("CDAT") + _length_value(8)),
        _package(b"\x5b\x86", _name("CIDX") + _name("CDAT") + b"\x01"
                 + b"\x00" + _length_value(0x4E * 8) + _name("CHRG") + _length_value(8)),
        b"\x08" + _name("PBST") + _pkg([_int(0)] * 4),
        _method("_STA", 0, _return(_int(0x1F))),
        _method("_BIF", 0, _return(_pkg(
            [_int(v) for v in (1, 5000, 4800, 1, 11100, 480, 100, 10, 10)]
            + [_str(s) for s in ("AUREON", "1", "LION", "QEMU")]))),
        _method("_BST", 0, b"".join([
            _store(_int(0), LOCAL0),
            _package(b"\xa2", b"\x95" + LOCAL0 + _int(62) + b"\x75" + LOCAL0),
            _store(LOCAL0, _name("CHRG")),
            _store(_int(2), _index(_name("PBST"), 0)),
            _store(b"\x77" + _name("CHRG") + _int(48) + NULL_TARGET, _index(_name("PBST"), 2)),
            _store(_int(11100), _index(_name("PBST"), 3)),
            _return(_name("PBST")),
        ])),
    ]))
    adapter = _device("ADP0", b"".join([
        b"\x08" + _name("_HID") + _str("ACPI0003"),
        _method("_PSR", 0, b"".join([
            _package(b"\xa0", b"\x93" + b"\x83" + _index(_name("\\_SB.BAT0._BST"), 0)
                     + _int(2) + _return(_int(1))),
            _return(_int(0)),
        ])),
    ]))
    body = _package(b"\x10", _name("\\_SB") + battery + adapter)
    header = bytearray(b"SSDT" + (36 + len(body)).to_bytes(4, "little") + b"\x02\x00"
                       + b"AUREON" + b"BATTERY " + (1).to_bytes(4, "little")
                       + b"AURN" + (1).to_bytes(4, "little"))
    table = header + body
    table[9] = (-sum(table)) & 0xFF
    return bytes(table)
