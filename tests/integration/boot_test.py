#!/usr/bin/env python3
"""Boot AUREON OS in QEMU and verify its serial output.

The kernel writes its boot log to COM1. This test runs QEMU headless with
COM1 attached to a pipe and checks that:

  1. the expected boot lines appear, in order, within a timeout;
  2. no line reports a fatal error;
  3. after the final line the virtual machine is still running, i.e. the
     kernel halted in place instead of faulting. With -no-reboot, a triple
     fault makes QEMU exit, which this check detects.

Exit status: 0 on success, 1 on test failure, 2 on usage/setup errors.
"""

from __future__ import annotations

import argparse
import queue
import re
import shlex
import subprocess
import sys
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
VERSION_HEADER = REPO_ROOT / "kernel" / "version.h"

# Seconds the VM must keep running after the last expected line.
HALT_STABILITY_SECONDS = 2.0

FATAL_MARKERS = ("FATAL", "PANIC")


def read_define(header: Path, name: str) -> str:
    """Return the string value of `#define NAME "value"` from a C header."""
    text = header.read_text(encoding="utf-8")
    match = re.search(rf'^#define\s+{re.escape(name)}\s+"([^"]*)"', text, re.MULTILINE)
    if match is None:
        raise ValueError(f"{name} not found in {header}")
    return match.group(1)


def expected_lines() -> list[str]:
    name = read_define(VERSION_HEADER, "AUREON_NAME")
    version = read_define(VERSION_HEADER, "AUREON_VERSION_STRING")
    return [
        f"{name} {version}",
        "[boot] Limine base revision 6 accepted",
        '[boot] command line: ""',
        "[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10",
        "[tss] loaded: tr=0x28 type=busy",
        "[idt] loaded: 32 exception gates, limit=0x0fff",
        "[idt] self-test: int3 handled, execution resumed, registers preserved",
        "[boot] early initialization complete, halting",
    ]


def build_command(args: argparse.Namespace) -> list[str]:
    return [
        *shlex.split(args.qemu),
        "-machine", "q35",
        "-m", "256M",
        "-no-reboot",
        "-display", "none",
        "-monitor", "none",
        "-serial", "stdio",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={args.ovmf_vars}",
        "-cdrom", str(args.iso),
    ]


def pump_lines(stream, sink: "queue.Queue[str | None]") -> None:
    """Forward decoded lines from `stream` to `sink`; None marks end of stream."""
    for raw in iter(stream.readline, b""):
        sink.put(raw.decode("utf-8", errors="replace").rstrip("\r\n"))
    sink.put(None)


def stop(process: subprocess.Popen) -> None:
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def run(args: argparse.Namespace) -> int:
    for path in (args.iso, args.ovmf_code, args.ovmf_vars):
        if not Path(path).is_file():
            print(f"error: required file not found: {path}", file=sys.stderr)
            return 2

    wanted = expected_lines()
    command = build_command(args)
    print("boot_test: " + " ".join(shlex.quote(part) for part in command))

    try:
        process = subprocess.Popen(command, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    except OSError as error:
        print(f"error: cannot start QEMU: {error}", file=sys.stderr)
        return 2

    lines: "queue.Queue[str | None]" = queue.Queue()
    threading.Thread(target=pump_lines, args=(process.stdout, lines), daemon=True).start()

    captured: list[str] = []
    next_index = 0
    failure: str | None = None
    deadline = time.monotonic() + args.timeout

    try:
        while next_index < len(wanted):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                failure = f"timed out after {args.timeout}s waiting for: {wanted[next_index]!r}"
                break
            try:
                line = lines.get(timeout=remaining)
            except queue.Empty:
                continue
            if line is None:
                failure = (f"QEMU exited (status {process.wait()}) before printing: "
                           f"{wanted[next_index]!r}")
                break
            captured.append(line)
            if any(marker in line for marker in FATAL_MARKERS):
                failure = f"kernel reported a fatal error: {line!r}"
                break
            if line.strip() == wanted[next_index]:
                next_index += 1

        if failure is None:
            time.sleep(HALT_STABILITY_SECONDS)
            if process.poll() is not None:
                failure = (f"QEMU exited (status {process.returncode}) after the final line; "
                           "the kernel did not stay halted (possible triple fault)")
    finally:
        stop(process)

    # Collect anything printed before QEMU stopped.
    while True:
        try:
            line = lines.get_nowait()
        except queue.Empty:
            break
        if line is not None:
            captured.append(line)

    if args.log:
        log_path = Path(args.log)
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log_path.write_text("\n".join(captured) + "\n", encoding="utf-8")

    print("---- serial output ----")
    for line in captured:
        print(line)
    print("-----------------------")

    if failure is not None:
        print(f"FAIL: {failure}")
        return 1
    print(f"PASS: all {len(wanted)} expected lines seen; kernel stayed halted")
    return 0


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--qemu", default="qemu-system-x86_64",
                        help="QEMU command (may include extra arguments)")
    parser.add_argument("--iso", required=True, type=Path, help="bootable ISO image")
    parser.add_argument("--ovmf-code", required=True, type=Path, help="OVMF code firmware")
    parser.add_argument("--ovmf-vars", required=True, type=Path,
                        help="writable copy of the OVMF variable store")
    parser.add_argument("--timeout", type=float, default=30.0,
                        help="seconds to wait for all expected lines (default: 30)")
    parser.add_argument("--log", default="build/boot_test_serial.log",
                        help="file to save the captured serial output to ('' to disable)")
    return parser.parse_args(argv)


if __name__ == "__main__":
    sys.exit(run(parse_args(sys.argv[1:])))
