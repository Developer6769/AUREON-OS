#!/usr/bin/env python3
"""Boot AUREON OS in QEMU and verify its serial output.

The kernel writes its boot log to COM1. This test runs QEMU headless with
COM1 attached to a pipe and checks that:

  1. the expected boot lines appear, in order, within a timeout (each is a
     regular expression that must match the whole line);
  2. no other line reports a fatal error;
  3. after the final line the virtual machine is still running, i.e. the
     kernel is idling or halted instead of faulting. With -no-reboot, a
     triple fault makes QEMU exit, which this check detects.

--case selects what is expected. "shell", "disk", "programs" and "desktop"
(PARTS) are regular boots, which end in the kernel shell: the test types a
session of commands, a part of it in each,
through the QEMU monitor (a Unix socket) and checks each output. The
fault-* cases, and the other self-test cases, boot an image whose kernel
command line contains selftest=<case> (see kernel/selftest.h): they expect
the matching report and kernel panic, and still require the VM to keep
running afterwards.

Exit status: 0 on success, 1 on test failure, 2 on usage/setup errors.
"""

from __future__ import annotations

import argparse
import os
import dataclasses
import datetime
import queue
import random
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import zlib
import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import battery_ssdt
import screen_text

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


def lit(text: str) -> str:
    """A pattern matching `text` literally."""
    return re.escape(text)


HEX64 = "0x[0-9a-f]{16}"

# Per-case lines expected after "[selftest] triggering <case>", ending with
# the panic line. Values that identify the fault precisely (vector, error
# code, faulting address, the unusable stack) are pinned; addresses that
# depend on the build are not.
EXCEPTION_PANIC = lit("[panic] KERNEL PANIC: unhandled CPU exception")

SELFTEST_CASES: dict[str, list[str]] = {
    "fault-de": [
        lit("[exception] #DE Divide Error (vector 0x00)"),
        lit("[exception] error=0x0000000000000000"),
        EXCEPTION_PANIC,
    ],
    "fault-ud": [
        lit("[exception] #UD Invalid Opcode (vector 0x06)"),
        lit("[exception] error=0x0000000000000000"),
        EXCEPTION_PANIC,
    ],
    "fault-gp": [
        lit("[exception] #GP General Protection Fault (vector 0x0d)"),
        lit("[exception] error=0x0000000000000000"),
        EXCEPTION_PANIC,
    ],
    "fault-pf": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0: page not present, read access, supervisor mode.
        lit("[exception] error=0x0000000000000000 cr2=0x0000700000000000"),
        EXCEPTION_PANIC,
    ],
    "fault-df": [
        lit("[exception] #DF Double Fault (vector 0x08)"),
        lit("[exception] error=0x0000000000000000"),
        rf"\[exception\] rip={HEX64} cs=0x0000000000000008 rflags={HEX64}",
        # The interrupted stack pointer is the unmapped address: the report
        # exists only because the CPU switched to the IST1 stack.
        lit("[exception] rsp=0x0000700000000000 ss=0x0000000000000010"),
        EXCEPTION_PANIC,
    ],
    "vmm-write-text": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0x3: the page is present, and the access was a write. The
        # text segment starts right after the one-page Limine request section.
        lit("[exception] error=0x0000000000000003 cr2=0xffffffff80001000"),
        EXCEPTION_PANIC,
    ],
    "vmm-exec-data": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0x11: the page is present, and the access was an instruction
        # fetch. The address depends on the size of text and rodata.
        r"\[exception\] error=0x0000000000000011 cr2=0xffffffff80[0-9a-f]{3}000",
        EXCEPTION_PANIC,
    ],
    "kernel-stack-overflow": [
        lit("[exception] #DF Double Fault (vector 0x08)"),
        lit("[exception] error=0x0000000000000000"),
        rf"\[exception\] rip={HEX64} cs=0x0000000000000008 rflags={HEX64}",
        # The push that faulted did not complete: RSP is still the lowest
        # mapped byte of the kernel stack, right above the guard page.
        lit("[exception] rsp=0xffffe00000001000 ss=0x0000000000000010"),
        EXCEPTION_PANIC,
    ],
    "ist-stack-overflow": [
        lit("[exception] #DF Double Fault (vector 0x08)"),
        lit("[exception] error=0x0000000000000000"),
        rf"\[exception\] rip={HEX64} cs=0x0000000000000008 rflags={HEX64}",
        # The overflow stopped exactly at the bottom of the IST1 stack, right
        # above its guard page.
        lit("[exception] rsp=0xffffe00000021000 ss=0x0000000000000010"),
        EXCEPTION_PANIC,
    ],
    "vmm-alloc-guard": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0x2: the page is not present, and the access was a write.
        # The write is 8 bytes below the allocation, in the guard page under
        # it: the address ends in ff8. Where in the area the allocation lands
        # depends on how many 64 KiB chunks (each with its guard page) the
        # heap has taken before it.
        r"\[exception\] error=0x0000000000000002 cr2=0xffffd0000[0-9a-f]{4}ff8",
        EXCEPTION_PANIC,
    ],
    "vmm-bad-free": [
        lit("[panic] KERNEL PANIC: vmm_free_pages: not an allocation from vmm_alloc_pages"),
    ],
    "heap-double-free": [lit("[panic] KERNEL PANIC: kfree: double free")],
    "smep": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0x11: present, and an instruction fetch, from ring 0.
        r"\[exception\] error=0x0000000000000011 cr2=0x0000000000400000",
        EXCEPTION_PANIC,
    ],
    "smap": [
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        # Error 0x1: a read of a present page, from ring 0.
        r"\[exception\] error=0x0000000000000001 cr2=0x0000000000400000",
        EXCEPTION_PANIC,
    ],
    "mutex-not-owner": [
        lit("[sched] mutex selftest in thread shell"),
        lit("[panic] KERNEL PANIC: mutex_unlock: not held by this thread"),
    ],
    "heap-bad-free": [lit("[panic] KERNEL PANIC: kfree: not a heap pointer")],
    "lock-twice": [lit("[panic] KERNEL PANIC: selftest: lock taken twice on one CPU")],
    # Booted on two CPUs: CPU 1 waits for a lock CPU 0 keeps.
    "lock-deadlock": [lit("[panic] KERNEL PANIC: spinlock wait over 30e9 TSC cycles (deadlock?): "
                          "selftest: deadlock lock; held by CPU 0, waiting on CPU 1")],
    "stack-smash": [
        lit("[panic] KERNEL PANIC: stack smashing detected (stack protector canary overwritten)"),
    ],
    "heap-overflow": [lit("[panic] KERNEL PANIC: kfree: corrupted block header (heap overflow?)")],
    "irq-unhandled": [
        rf"\[irq\] unexpected IRQ 0x03 \(vector 0x23\) at rip={HEX64}",
        lit("[panic] KERNEL PANIC: unhandled IRQ"),
    ],
    # The '[' reaches serial before drawing it faults; then the report.
    # Error 0x2: not present, write. The address depends on where the
    # cursor was.
    "fb-fault": [
        lit("["),
        lit("[exception] #PF Page Fault (vector 0x0e)"),
        r"\[exception\] error=0x0000000000000002 cr2=0x00007000[0-9a-f]{8}",
        EXCEPTION_PANIC,
    ],
    "pmm-double-free": [
        lit("[panic] KERNEL PANIC: pmm_free_page: page is not in use "
            "(double free or untracked page)"),
    ],
}

# Boots that end with a shell command turning the machine off or restarting
# it: the message the command prints. QEMU runs with -no-reboot, so either
# must make it exit with status 0.
POWER_CASES: dict[str, str] = {
    "shutdown": "[power] powering off",
    "reboot": "[power] restarting",
}
# How long QEMU may take to exit after the message.
POWER_EXIT_SECONDS = 10

# A boot with a virtio-net card in place of the e1000e: a short session on
# the network (VIRTIO_SESSION, below).
# Install: boot the ISO, format the disk and install on it, power off
# ("install"); then boot the disk alone, without the ISO ("installed").
# Both end turning the machine off.
# Fallback: the PICs and the PIT, as on a machine with no usable I/O APIC
# or LAPIC timer: the keyboard must still type, and `sleep` must still wake.
# Ends turning the machine off.
FALLBACK_CMDLINE = "ioapic=off lapictimer=off dhcplease=4"
# SMP: four CPUs. The APs start, every CPU allocates at once, a TLB
# shootdown reaches them all; then every CPU runs threads: pinned and free
# kernel threads at once, then four programs at once, after which every
# CPU must have handled system calls from programs. Ends turning the
# machine off.
# The CPU count: 4 for `make test-smp`; 2, 8 and 16 for `make test-smp2`, `test-smp8`, `test-smp16`.
SMP_CPUS = int(os.environ.get("AUREON_SMP_CPUS", "4"))
SMP_PINNED = min(SMP_CPUS, 4)  # the SMP self-test pins one thread on each of the first four
# One busy program per CPU, at most 8: the line editor takes 120
# characters. Past four CPUs their marks go to
# the console, after the expected lines.
SMP_BUSY_COUNT = min(SMP_CPUS, 8)
# The first background job's thread id in the "shell" case: the boot
# self-tests take ids 1 to 26 (19 of them the wait queue and pipe race
# tests) and the network's receiver 27. A new boot thread moves it.
FIRST_JOB = 28
SMP_BUSY = "; ".join(["spin 3 > /dev/null &" if SMP_CPUS <= 4 else "spin 3 &"] * SMP_BUSY_COUNT)
SMP_SPAWNS = "; ".join(["spawn spawn hello > /dev/null &"] * 3)
SESSION_CASES = ("install", "installed", "fallback", "smp", "diskerror", "nvme", "iommu", "iommu-nvme", "usb", "users",
                 "users-again", "users-refused", "nmi", "ext2", "ext2-marked", "desk",
                 "apps", "office")
CASES = ("shell", "disk", "programs", "desktop", "virtio", *SESSION_CASES, *POWER_CASES, *SELFTEST_CASES)


# QEMU `sendkey` names for the symbols the session types.
KEY_NAMES = {" ": "spc", ",": "comma", ".": "dot", "-": "minus",
             '"': "shift-apostrophe", "!": "shift-1", ":": "shift-semicolon",
             "/": "slash", "&": "shift-7", "*": "shift-8", "(": "shift-9",
             ")": "shift-0", "+": "shift-equal", "<": "shift-comma", ">": "shift-dot",
             "=": "equal", "%": "shift-5", "|": "shift-backslash",
             "$": "shift-4", "#": "shift-3", "{": "shift-bracket_left",
             "}": "shift-bracket_right", "[": "bracket_left", "]": "bracket_right",
             "?": "shift-slash", ";": "semicolon", "'": "apostrophe"}


def keys_for(text: str) -> tuple[str, ...]:
    """QEMU `sendkey` names that type `text` (lowercase letters, digits and
    the few symbols the session uses) on a US keyboard."""
    names = KEY_NAMES
    keys = []
    for c in text:
        if c in names:
            keys.append(names[c])
        elif c.isupper():
            keys.append(f"shift-{c.lower()}")
        else:
            keys.append(c)
    return tuple(keys)


# A normal boot ends in the shell. The test types each step's keys (QEMU
# `sendkey` names) and expects its lines: first the prompt with the line as
# echoed (as a terminal shows it, see as_shown()), then the
# command's output. The next prompt follows on the same line as the next
# command, so each step starts with "aureon> ".
PROMPT = "aureon> "
SH_PROMPT = "sh:/$ "  # /bin/sh's, in the root directory
# What the clear command writes to serial: erase the screen, cursor home.
CLEAR = "\x1b[2J\x1b[H"

@dataclasses.dataclass(frozen=True)
class ScreenCheck:
    """At the start of a session step: press `keys`, then check the screen
    before typing the step's own keys. `pending` is the unfinished line the
    serial output ends with (it may start with CLEAR). "pgup" and "pgdn" in
    `keys` move the view back and forward half a screen."""
    pending: str
    keys: tuple[str, ...] = ()

@dataclasses.dataclass(frozen=True)
class DesktopCheck:
    """Among a session step's keys, with the desktop showing: its bottom
    bar must read `status` (kernel/ui/desktop.c draws it in the console's font
    and cell size, so it reads like console text)."""
    status: str


@dataclasses.dataclass(frozen=True)
class FrontCheck:
    """Among a session step's keys, with desk showing: the window in front, as
    desk (user/system/desk.c) said last, is or soon is the one with `title`."""
    title: str


@dataclasses.dataclass(frozen=True)
class PixelCheck:
    """Among a session step's keys: the screen's pixel at (x, y) has this
    color, 0xRRGGBB."""
    x: int
    y: int
    color: int


# The desktop's bars (kernel/ui/desktop.c): 34 pixels high, text from x = 12,
# 8 pixels below the top of the bar.
DESKTOP_BAR_HEIGHT = 34
DESKTOP_TEXT_LEFT = 12
DESKTOP_TEXT_TOP = 8


def mouse_double_click() -> tuple[str, ...]:
    """Monitor commands, typed as keys (see type_keys): two clicks."""
    return ("mouse_button 1", "mouse_button 0", "mouse_button 1", "mouse_button 0")


def mouse_click_at(x: int, y: int) -> tuple[str, ...]:
    """The same: one click, on the way from the screen's top left corner."""
    keys = ("mouse_move -120 -120",) * 12
    while x > 0 or y > 0:
        keys += (f"mouse_move {min(x, 100)} {min(y, 100)}",)
        x, y = x - min(x, 100), y - min(y, 100)
    return keys + ("mouse_button 1", "mouse_button 0")


# The UTC date yesterday, today and tomorrow: the clock's date must be one.
HOST_DATES = [(datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(days=d))
              .strftime("%Y-%m-%d") for d in (-1, 0, 1)]


# A DNS server for the guest, on the host's loopback, which QEMU's user
# network shows the guest as its gateway, 10.0.2.2. It knows aureon.test,
# and www.aureon.test as an alias of it; other names do not exist. The
# socket is bound now, so its port can go into the typed commands.
DNS_SOCKET = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
DNS_SOCKET.bind(("127.0.0.1", 0))
DNS_SERVER = f"10.0.2.2:{DNS_SOCKET.getsockname()[1]}"
DNS_ADDRESS = bytes([192, 0, 2, 10])


def dns_answer(query: bytes) -> bytes | None:
    """The answer to a query for one name, or None if it is not one."""
    if len(query) < 17:
        return None
    end = query.index(0, 12)
    labels, at = [], 12
    while at < end:
        labels.append(query[at + 1:at + 1 + query[at]].decode("ascii", "replace").lower())
        at += 1 + query[at]
    name = ".".join(labels)
    question = query[12:end + 5]
    header = query[:2]
    a_record = lambda pointer: pointer + b"\x00\x01\x00\x01\x00\x00\x00\x3c\x00\x04" + DNS_ADDRESS
    if name == "aureon.test":
        return header + b"\x81\x80\x00\x01\x00\x01\x00\x00\x00\x00" + question + a_record(b"\xc0\x0c")
    if name == "www.aureon.test":
        # A CNAME to aureon.test (a pointer into the question), then its A.
        cname = b"\xc0\x0c\x00\x05\x00\x01\x00\x00\x00\x3c\x00\x02\xc0\x10"
        return (header + b"\x81\x80\x00\x01\x00\x02\x00\x00\x00\x00" + question + cname
                + a_record(b"\xc0\x10"))
    return header + b"\x81\x83\x00\x01\x00\x00\x00\x00\x00\x00" + question


def serve_dns() -> None:
    while True:
        try:
            query, peer = DNS_SOCKET.recvfrom(512)
            answer = dns_answer(query)
            if answer is not None:
                DNS_SOCKET.sendto(answer, peer)
        except (OSError, ValueError):
            pass


threading.Thread(target=serve_dns, daemon=True).start()

# An HTTP server for the guest, the same way: a short text file and a
# 200000-byte one whose CRC-32 the guest must compute.
HTTP_FILES = {
    "/hello.txt": b"Hello over TCP!\n",
    "/big.bin": bytes((i * 7 + i // 251) & 0xff for i in range(200000)),
}


class FileHandler(BaseHTTPRequestHandler):
    def do_GET(self) -> None:  # noqa: N802 (the name http.server calls)
        body = HTTP_FILES.get(self.path)
        self.send_response(200 if body is not None else 404)
        body = body if body is not None else b"not found\n"
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args) -> None:
        pass


HTTP_SERVER = ThreadingHTTPServer(("127.0.0.1", 0), FileHandler)
HTTP_URL = f"http://10.0.2.2:{HTTP_SERVER.server_address[1]}"
threading.Thread(target=HTTP_SERVER.serve_forever, daemon=True).start()

# AUREON's own web server (httpd): QEMU forwards this host port to the
# guest's port 8080. Once httpd says it is serving, a thread fetches pages
# from it; each request goes out only if the one before came back right, so
# the guest's log of requests shows that they did.
def free_port(kind: socket.SocketKind) -> int:
    """A free host port for QEMU to forward, below the ones the system hands
    out by itself: another test running now could be given one of those."""
    while True:
        port = random.randrange(10000, 32000)
        with socket.socket(socket.AF_INET, kind) as probe:
            try:
                probe.bind(("127.0.0.1", port))
                return port
            except OSError:
                pass


HTTPD_HOST_PORT = free_port(socket.SOCK_STREAM)
HTTPD_SERVING = threading.Event()


def fetch_from_httpd() -> None:
    import http.client
    HTTPD_SERVING.wait()

    def get(path: str) -> tuple[int, bytes]:
        for _attempt in range(20):
            try:
                connection = http.client.HTTPConnection("127.0.0.1", HTTPD_HOST_PORT, timeout=10)
                connection.request("GET", path)
                response = connection.getresponse()
                return response.status, response.read()
            except (OSError, http.client.HTTPException):
                time.sleep(0.5)
        return 0, b""

    readme = ("\n".join(README) + "\n").encode()
    status, body = get("/readme.txt")
    if status != 200 or body != readme:
        get("/readme-came-back-wrong")
        return
    status, body = get("/")
    if status != 200 or b"<h1>Index of /</h1>" not in body or b'href="/readme.txt"' not in body:
        get("/listing-came-back-wrong")
        return
    # 200000 bytes, saved by wget earlier: many TCP segments from the guest.
    started = time.monotonic()
    status, body = get("/disk/big.bin")
    if status != 200 or body != HTTP_FILES["/big.bin"]:
        get("/big-came-back-wrong")
        return
    print(f"httpd: 200000 bytes to the host in {time.monotonic() - started:.2f} s", flush=True)
    get("/private")
    get("/nope")
    get("/%1b[2J")
    with socket.create_connection(("127.0.0.1", HTTPD_HOST_PORT), timeout=20) as silent:
        silent.recv(100)


threading.Thread(target=fetch_from_httpd, daemon=True).start()

# UDP: an echo server on the host that answers in capitals (for udp send),
# and datagrams to the guest's port 7777 through a forwarded host port once
# udp listen says it is listening.
UDP_ECHO = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
UDP_ECHO.bind(("127.0.0.1", 0))
UDP_ECHO_PORT = UDP_ECHO.getsockname()[1]


def serve_udp_echo() -> None:
    while True:
        data, peer = UDP_ECHO.recvfrom(2048)
        UDP_ECHO.sendto(data.upper(), peer)


threading.Thread(target=serve_udp_echo, daemon=True).start()
UDP_LISTEN_HOST_PORT = free_port(socket.SOCK_DGRAM)
UDP_LISTENING = threading.Event()


def send_to_udp_listen() -> None:
    UDP_LISTENING.wait()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
        for _ in range(4):  # the first may come before the port is bound
            time.sleep(0.3)
            sender.sendto(b"ping from the host", ("127.0.0.1", UDP_LISTEN_HOST_PORT))


threading.Thread(target=send_to_udp_listen, daemon=True).start()

# What the session writes to /tmp/fruit, and diff's lines from it to the
# same lines sorted ("Fig", "apple", "pear", "pear"): a shortest script.
FRUIT = b"pear\napple\npear\nFig\n"
DIFF_FRUIT_SORTED = ["-pear", "+Fig", "-Fig", "+pear"]

# The shell's commands as help lists them: name and usage, then summary.
COMMANDS = [
    ("help", "", "list the commands"),
    ("echo", "[text ...]", "print the arguments"),
    ("version", "", "print the kernel version"),
    ("uptime", "", "time since the timer started"),
    ("mem", "", "physical memory and heap use"),
    ("stats", "", "interrupt and keyboard counters"),
    ("pci", "", "list the PCI devices found at boot"),
    ("cpu", "", "the processor: vendor, model, features"),
    ("battery", "", "the battery's charge, from ACPI"),
    ("timezone", "[zone]", "show or set the time zone (sofia, utc, +2...)"),
    ("date", "", "the local date and time"),
    ("cal", "[month [year]]", "a month's calendar"),
    ("history", "", "the lines typed so far"),
    ("ls", "[-l] [path]", "list a directory (-l: owners, permissions)"),
    ("chmod", "bits file ...", "who may use files: 600, 644, 755..."),
    ("chown", "user file ...", "give files to a user"),
    ("whoami", "", "the user logged in"),
    ("users", "", "the user accounts"),
    ("passwd", "[user]", "set a password"),
    ("adduser", "name", "make a user account"),
    ("deluser", "name", "remove a user account"),
    ("login", "[user]", "become another user"),
    ("logout", "", "leave, for the next user"),
    ("cd", "[path]", "change directory (to / without one)"),
    ("pwd", "", "print the current directory"),
    ("mkdir", "dir ...", "make directories"),
    ("touch", "file ...", "make empty files"),
    ("cat", "file ...", "print files"),
    ("write", "file text", "replace a file's text"),
    ("append", "file text", "add a line to a file"),
    ("cp", "from to", "copy a file"),
    ("mv", "from to", "move or rename a file"),
    ("head", "[-n N] file", "the first lines of a file"),
    ("tail", "[-n N] file", "the last lines of a file"),
    ("wc", "file ...", "count lines, words and bytes"),
    ("grep", "[-i] text file ...", "lines that contain the text"),
    ("sort", "[-rnf] file", "lines in order"),
    ("uniq", "[-ci] file", "drop repeated lines"),
    ("nl", "file", "lines with numbers"),
    ("rev", "file", "each line backwards"),
    ("tee", "file", "save a pipe's text, and pass it on"),
    ("seq", "[first] last", "count from first to last"),
    ("diff", "file1 file2", "lines that differ between files"),
    ("hexdump", "file ...", "bytes in hex and ASCII"),
    ("edit", "file", "edit a file on the full screen"),
    ("rmdir", "directory ...", "remove empty directories"),
    ("rename", "from to", "rename a file or directory (as mv)"),
    ("rm", "path ...", "remove files and empty directories"),
    ("ps", "", "list the threads"),
    ("top", "", "threads and their CPU use, live"),
    ("waitpid", "id", "wait for a program and show its exit status"),
    ("kill", "id", "end a thread"),
    ("sleep", "seconds", "wait (with & : in the background)"),
    ("primes", "limit", "count primes, to keep the CPU busy"),
    ("set", "[name value ...]", "set a variable, used as $name"),
    ("unset", "name ...", "forget variables"),
    ("time", "command ...", "how long a command takes"),
    ("which", "name ...", "what a name runs"),
    ("neofetch", "", "the system at a glance, with a logo"),
    ("desktop", "", "the graphical desktop: icons, files, games"),
    ("alias", "[name command ...]", "a short name for a command"),
    ("unalias", "name ...", "forget aliases"),
    ("find", "[dir] [-name pattern]", "files under a directory"),
    ("run", "file [args ...]", "run a file's lines as commands"),
    ("calc", "expression", "integer arithmetic, as in C"),
    ("disk", "", "the disks, SATA and NVMe"),
    ("mount", "", "mount the disk's FAT or ext2 volume at /disk"),
    ("checkfs", "[-f]", "check the disk's filesystem (-f: fix)"),
    ("umount", "", "unmount the disk from /disk"),
    ("mounts", "", "what is mounted where"),
    ("install", "", "make the disk boot AUREON OS by itself"),
    ("format", "disk [erase] [label]", "erase the disk: new FAT32"),
    ("df", "", "space used and free"),
    ("ifconfig", "", "the network card and addresses"),
    ("netstat", "", "network counters, connections and the ARP cache"),
    ("host", "name [server]", "look a name up in DNS"),
    ("wget", "url [file]", "download a file over HTTP"),
    ("sha256", "file ...", "SHA-256 digests of files"),
    ("base64", "[-d] file [out]", "encode a file as text, or decode it"),
    ("crc32", "file ...", "CRC-32 and size of files"),
    ("color", "[name]", "the text color (default, red, green, ...)"),
    ("clear", "", "clear the screen"),
    ("about", "", "about this system"),
    ("reboot", "", "restart the computer"),
    ("shutdown", "", "power the computer off"),
]
HELP_COLUMN = 18


def help_line(name: str, usage: str, summary: str) -> str:
    left = f"  {name} {usage}" if usage else f"  {name}"
    return lit(left + " " * max(1, HELP_COLUMN - len(left)) + summary)


HELP_LINES = [*(help_line(*command) for command in COMMANDS), "",
              lit("  PageUp and PageDown, or the mouse wheel, scroll back through this list")]

# The file /readme.txt the shell starts with, and a file listing's line.
README = ["Welcome to AUREON OS.",
          "This filesystem lives in memory: what you write is gone after a reboot.",
          "Try: ls, cd, mkdir, edit, cat, rm. Type 'help' for every command."]


def file_entry(name: str, size: int) -> str:
    return lit(name + " " * max(1, 33 - len(name)) + f"{size} byte" + ("" if size == 1 else "s"))


# The session in parts, each typed on a machine of its own, all at the same time
# (`make test`). A part may use only what it made itself. A part that types for
# more than 5 minutes is due to be split.
#
# "shell": the command line, files in memory, programs and what they may not do.
SHELL_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("help") + ("ret",), [lit(f"{PROMPT}help"), *HELP_LINES]),
    # Shift, a shifted digit, punctuation, and a typo fixed with Backspace.
    (keys_for("echo Hellp") + ("backspace",) + keys_for("o, World!") + ("ret",), [
        lit(f"{PROMPT}echo Hello, World!"),
        lit("Hello, World!"),
    ]),
    # Quotes keep the two spaces inside one argument.
    (keys_for('echo "a  b"   c') + ("ret",), [
        lit(f'{PROMPT}echo "a  b"   c'),
        lit("a  b c"),
    ]),
    (keys_for("version") + ("ret",), [
        lit(f"{PROMPT}version"),
        rf"AUREON OS {re.escape('0.1.0-dev')}",
    ]),
    (keys_for("uptime") + ("ret",), [
        lit(f"{PROMPT}uptime"),
        r"up [0-9]+\.[0-9]{2} s \([1-9][0-9]* timer ticks\)",
    ]),
    (keys_for("mem") + ("ret",), [
        lit(f"{PROMPT}mem"),
        r"physical: [1-9][0-9]* KiB free of [1-9][0-9]* KiB tracked",
        r"heap: [0-9]+ allocations, [0-9]+ bytes used of [0-9]+ KiB",
    ]),
    (keys_for("stats") + ("ret",), [
        lit(f"{PROMPT}stats"),
        r"timer ticks: [1-9][0-9]*",
        # At least the keys typed so far, pressed and released.
        r"key events: [1-9][0-9]+",
        lit("keys dropped: 0"),
        r"spurious IRQs: [0-9]+",
    ]),
    (keys_for("uptime now") + ("ret",), [
        lit(f"{PROMPT}uptime now"),
        lit("uptime: too many arguments"),
    ]),
    (keys_for("launch") + ("ret",), [
        lit(f"{PROMPT}launch"),
        lit("unknown command: launch (type 'help' for a list)"),
    ]),
    (keys_for('echo "oops') + ("ret",), [
        lit(f'{PROMPT}echo "oops'),
        lit("error: unterminated quote"),
    ]),
    # Ctrl+C abandons the line: nothing runs.
    (keys_for("version") + ("ctrl-c",), [
        lit(f"{PROMPT}version^C"),
    ]),
    # An empty line runs nothing either; the next prompt follows.
    (("ret",) + keys_for("echo done") + ("ret",), [
        lit(PROMPT.rstrip()),  # "aureon> " with its trailing space removed
        lit(f"{PROMPT}echo done"),
        lit("done"),
    ]),
    # Up recalls the last line.
    (("up", "ret"), [
        lit(f"{PROMPT}echo done"),
        lit("done"),
    ]),
    # Editing in the middle of the line: Left three times, insert, End.
    (keys_for("echo wrld") + ("left",) * 3 + keys_for("o") + ("end",) + keys_for("!")
     + ("ret",), [
        lit(f"{PROMPT}echo world!"),
        lit("world!"),
    ]),
    # Up twice reaches the line before; a shorter one replaces a longer one.
    # Home, then Delete four times removes "echo", and the new start goes in
    # front of the rest.
    (("up", "up", "home") + ("delete",) * 4 + keys_for("echo all") + ("ret",), [
        lit(f"{PROMPT}echo all done"),
        lit("all done"),
    ]),
    # Tab on an empty line lists every command, then draws the prompt
    # again; Tab after "upt" completes it, with a space.
    (("tab",) + keys_for("upt") + ("tab", "ret"), [
        lit(PROMPT.rstrip()),
        lit("  ".join(name for name, _usage, _summary in COMMANDS)),
        lit(f"{PROMPT}uptime"),
        r"up [0-9]+\.[0-9]{2} s \([1-9][0-9]* timer ticks\)",
    ]),
    (("v", "tab", "ret"), [
        lit(f"{PROMPT}version"),
        rf"AUREON OS {re.escape('0.1.0-dev')}",
    ]),
    # clear empties the screen; from here the screen check expects only
    # what follows it. The steps after it print enough to scroll again.
    (keys_for("clear") + ("ret",), [lit(f"{PROMPT}clear")]),
    # "pc" and Tab complete to pci, which lists what the boot scan found.
    # Right after the clear, the screen holds only the prompt.
    ((ScreenCheck(CLEAR + PROMPT), "p", "c", "tab", "ret"), [
        lit(f"{PROMPT}pci"),
        lit("00:00.0 8086:29c0 host bridge"),
        lit("00:01.0 1234:1111 VGA controller"),
        lit("00:02.0 8086:10d3 Ethernet controller (e1000)"),
        lit("00:1f.0 8086:2918 ISA bridge"),
        lit("00:1f.2 8086:2922 SATA controller (ahci)"),
        lit("00:1f.3 8086:2930 SMBus controller"),
    ]),
    (keys_for("date") + ("ret",), [
        lit(f"{PROMPT}date"),
        # QEMU starts the clock at the host's time in UTC; shown in
        # Sofia's time, EET or in summer EEST.
        rf"({'|'.join(HOST_DATES)}) [0-2][0-9]:[0-5][0-9]:[0-5][0-9] EE?S?T",
    ]),
    (keys_for("timezone") + ("ret",), [
        lit(f"{PROMPT}timezone"),
        lit("time zone: sofia (EET, UTC+2; EEST, UTC+3 in summer)"),
        rf"local time: ({'|'.join(HOST_DATES)}) [0-9:]+ EE?S?T",
        rf"UTC:        ({'|'.join(HOST_DATES)}) [0-9:]+",
    ]),
    (keys_for("timezone +5:30") + ("ret",), [
        lit(f"{PROMPT}timezone +5:30"),
        r"timezone: (saved on the disk|set \(no disk to keep it on\))",
        lit("time zone: +5:30 (UTC+5:30, UTC+5:30)"),
    ]),
    (keys_for("date") + ("ret",), [
        lit(f"{PROMPT}date"), rf"({'|'.join(HOST_DATES)}) [0-9:]+ UTC\+5:30"]),
    (keys_for("timezone mars") + ("ret",), [
        lit(f"{PROMPT}timezone mars"),
        lit("timezone: unknown zone mars (try sofia, london, berlin, utc, or an offset like +2 or -5:30)"),
    ]),
    (keys_for("timezone sofia") + ("ret",), [
        lit(f"{PROMPT}timezone sofia"), lit("time zone: sofia (EET, UTC+2; EEST, UTC+3 in summer)")]),
    (keys_for("cpu") + ("ret",), [
        lit(f"{PROMPT}cpu"),
        r"vendor    [A-Za-z ]{12}",
        r"model     \S.*",
        r"family    [0-9]+, model [0-9]+, stepping [0-9]+",
        r"features  fpu( \S+)*",
    ]),
    (keys_for("battery") + ("ret",), [
        lit(f"{PROMPT}battery"), lit("\\_SB_.BAT0: 62%, charging, on AC power")]),
    (keys_for("about") + ("ret",), [
        lit(f"{PROMPT}about"),
        lit("AUREON OS 0.1.0-dev, a 64-bit hobby operating system"),
        lit("  kernel   C17 and NASM, booted by Limine through UEFI"),
        r"  cpu      \S.*",
        r"  memory   [1-9][0-9]* MiB tracked, [1-9][0-9]* MiB free",
        lit("  screen   1280x800, text console of 104x41 cells"),
        lit("  devices  6 PCI functions"),
        r"  uptime   [0-9]+ s",
    ]),
    # "h" starts several commands: Tab lists them; "hi" is only history.
    (("h", "tab", "i", "tab", "ret"), [
        lit("  ".join(name for name, _usage, _summary in COMMANDS if name.startswith("h"))),
        lit(f"{PROMPT}history"),
        r"   1  \S.*",
        r" +(1[0-6]|[2-9])  history",
    ]),
    # More output, so the screen (44 rows at QEMU's default 1280x800) has
    # scrolled well past the boot log: the screen check expects its start
    # gone off the top.
    (keys_for("help") + ("ret",), [lit(f"{PROMPT}help"), *HELP_LINES]),
    # PageUp and PageDown move the view, stopping at the oldest row kept and
    # at the bottom; while it is moved back there is no cursor. Typing
    # returns it to the bottom.
    ((ScreenCheck(PROMPT, ("pgup", "pgup", "pgdn", "pgup")), "ret") + keys_for("echo scrolled")
     + ("ret",), [
        lit(PROMPT.rstrip()),
        lit(f"{PROMPT}echo scrolled"),
        lit("scrolled"),
    ]),
    # The filesystem: the starting tree, then making, writing, reading and
    # removing.
    (keys_for("ls") + ("ret",), [
        lit(f"{PROMPT}ls"),
        lit("bin/"),
        lit("disk/"),
        lit("home/"),
        lit("proc/"),
        file_entry("readme.txt", sum(len(line) + 1 for line in README)),
        lit("sbin/"),
        lit("tmp/"),
    ]),
    (keys_for("cat readme.txt") + ("ret",), [
        lit(f"{PROMPT}cat readme.txt"), *[lit(line) for line in README]]),
    (keys_for("mkdir docs") + ("ret",), [lit(f"{PROMPT}mkdir docs")]),
    (keys_for("cd docs") + ("ret",), [lit(f"{PROMPT}cd docs")]),
    (keys_for("write notes hello world") + ("ret",), [
        lit(f"{PROMPT}write notes hello world")]),
    (keys_for("append notes second line") + ("ret",), [
        lit(f"{PROMPT}append notes second line")]),
    (keys_for("cat notes") + ("ret",), [
        lit(f"{PROMPT}cat notes"), lit("hello world"), lit("second line")]),
    (keys_for("pwd") + ("ret",), [lit(f"{PROMPT}pwd"), lit("/docs")]),
    (keys_for("cd ..") + ("ret",), [lit(f"{PROMPT}cd ..")]),
    (keys_for("ls /docs") + ("ret",), [lit(f"{PROMPT}ls /docs"), file_entry("notes", 24)]),
    (keys_for("rm docs") + ("ret",), [
        lit(f"{PROMPT}rm docs"), lit("rm: docs: directory not empty")]),
    (keys_for("rm docs/notes docs") + ("ret",), [lit(f"{PROMPT}rm docs/notes docs")]),
    (keys_for("cat docs") + ("ret",), [
        lit(f"{PROMPT}cat docs"), lit("cat: docs: no such file or directory")]),
    # The editor: type two lines, go back up to add to the first, save with
    # Ctrl+S and quit with Ctrl+Q. Its drawing ends in a newline and a clear.
    (keys_for("edit poem") + ("ret",) + keys_for("roses") + ("ret",) + keys_for("are red")
     + ("up", "end") + keys_for("!") + ("ctrl-s", "ctrl-q"), [lit(f"{PROMPT}edit poem")]),
    (keys_for("cat poem") + ("ret",), [
        lit(f"{PROMPT}cat poem"), lit("roses!"), lit("are red")]),
    # Unsaved changes: the first Ctrl+Q only warns, the second quits.
    (keys_for("edit poem") + ("ret", "delete") + ("ctrl-q", "ctrl-q"), [lit(f"{PROMPT}edit poem")]),
    (keys_for("cat poem") + ("ret",), [
        lit(f"{PROMPT}cat poem"), lit("roses!"), lit("are red")]),
    # Threads: ids are never reused, so a background job's id follows the
    # threads the boot started (FIRST_JOB). ps lists it sleeping; kill ends it.
    (keys_for("primes 1000") + ("ret",), [
        lit(f"{PROMPT}primes 1000"), lit("168 primes below 1000")]),
    (keys_for("sleep 30 &") + ("ret",), [
        lit(f"{PROMPT}sleep 30 &"), lit(f"[{FIRST_JOB}] sleep started in the background")]),
    (keys_for("ps") + ("ret",), [
        lit(f"{PROMPT}ps"),
        lit("  ID  STATE       TICKS  NAME"),
        r"   0  running  +[0-9]+  shell",
        rf"  {FIRST_JOB}  sleeping +[0-9]+  sleep",
    ]),
    (keys_for(f"kill {FIRST_JOB}") + ("ret",), [lit(f"{PROMPT}kill {FIRST_JOB}")]),
    (keys_for("kill 0") + ("ret",), [
        lit(f"{PROMPT}kill 0"), lit("kill: no thread 0 to end (not the shell)")]),
    (keys_for("ls &") + ("ret",), [
        lit(f"{PROMPT}ls &"), lit("ls: cannot run in the background")]),
    (keys_for("ps") + ("ret",), [
        lit(f"{PROMPT}ps"),
        lit("  ID  STATE       TICKS  NAME"),
        r"   0  running  +[0-9]+  shell",
    ]),
    # kill a program that is almost always inside a file system call: it
    # ends on its way back to user mode, never holding the file system,
    # so the files still work afterwards.
    (keys_for("churn &") + ("ret",), [
        lit(f"{PROMPT}churn &"), lit(f"[{FIRST_JOB + 1}] churn started in the background")]),
    (keys_for("sleep 1") + ("ret",), [lit(f"{PROMPT}sleep 1")]),
    (keys_for(f"kill {FIRST_JOB + 1}") + ("ret",), [lit(f"{PROMPT}kill {FIRST_JOB + 1}")]),
    (keys_for(f"waitpid {FIRST_JOB + 1}") + ("ret",), [
        lit(f"{PROMPT}waitpid {FIRST_JOB + 1}"),
        lit(f"process {FIRST_JOB + 1} exited with status 137 (killed)")]),
    (keys_for("wc /tmp/churn") + ("ret",), [
        lit(f"{PROMPT}wc /tmp/churn"), lit("      0       1    4096 /tmp/churn")]),
    (keys_for("rm /tmp/churn") + ("ret",), [lit(f"{PROMPT}rm /tmp/churn")]),
    # User programs, built into the kernel and installed in /bin, run in
    # ring 3 in their own address spaces. A fault ends only the program.
    (keys_for("ls /bin") + ("ret",), [
        lit(f"{PROMPT}ls /bin"),
        r"fault +[1-9][0-9]* bytes",
        r"hello +[1-9][0-9]* bytes",
        r"spin +[1-9][0-9]* bytes",
    ]),
    (keys_for("hello a b") + ("ret",), [
        lit(f"{PROMPT}hello a b"),
        r"Hello from user mode! I am process [1-9][0-9]*\.",
        lit("  argument 1: a"),
        lit("  argument 2: b"),
    ]),
    (keys_for("/bin/hello") + ("ret",), [
        lit(f"{PROMPT}/bin/hello"),
        r"Hello from user mode! I am process [1-9][0-9]*\.",
    ]),
    (keys_for("fault") + ("ret",), [
        lit(f"{PROMPT}fault"),
        lit("fault: about to break the rules (null)"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0x0000000000000000; "
        r"process ended",
    ]),
    # $?: the last program's exit status (139 for a fault, 127 for an
    # unknown command); waitpid for one that has ended unseen.
    (keys_for("echo status $?") + ("ret",), [lit(f"{PROMPT}echo status $?"), lit("status 139")]),
    (keys_for("hello") + ("ret",), [lit(f"{PROMPT}hello")]),
    (keys_for("echo status $?") + ("ret",), [lit(f"{PROMPT}echo status $?"), lit("status 0")]),
    (keys_for("nosuchthing") + ("ret",), [lit(f"{PROMPT}nosuchthing")]),
    (keys_for("echo status $?") + ("ret",), [lit(f"{PROMPT}echo status $?"), lit("status 127")]),
    (keys_for("waitpid 999") + ("ret",), [
        lit(f"{PROMPT}waitpid 999"),
        lit("process 999 is not running, and has no exit status (not a program, or killed)")]),
    (keys_for("fault kernel") + ("ret",), [
        lit(f"{PROMPT}fault kernel"),
        lit("fault: about to break the rules (kernel)"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0xffffffff80000000; "
        r"process ended",
    ]),
    (keys_for("fault code") + ("ret",), [
        lit(f"{PROMPT}fault code"),
        lit("fault: about to break the rules (code)"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0x00002[0-9a-f]{{11}}; "
        r"process ended",
    ]),
    (keys_for("fault tables") + ("ret",), [
        lit(f"{PROMPT}fault tables"),
        lit("fault: about to break the rules (tables)"),
        rf"\[process\] fault: general protection fault at rip={HEX64}; process ended",
    ]),
    # Bad pointers to system calls are refused, never followed.
    (keys_for("fault pointers") + ("ret",), [
        lit(f"{PROMPT}fault pointers"),
        lit("fault: about to break the rules (pointers)"),
        lit("write from the kernel: refused"),
        lit("write past a mapped page: refused"),
        lit("read_file into the kernel: refused"),
        lit("read_file into code: refused"),
        lit("read_file from an unmapped path: refused"),
        lit("read_file of 16 bytes: 16, from the start"),
        lit("write_file from the kernel: refused"),
        lit("list into the kernel: refused"),
        lit("fault: every bad pointer was refused"),
    ]),
    (keys_for("echo status $?") + ("ret",), [lit(f"{PROMPT}echo status $?"), lit("status 0")]),
    # So are program files made to crash the kernel or to take its memory.
    (keys_for("fault images") + ("ret",), [
        lit(f"{PROMPT}fault images"),
        lit("fault: about to break the rules (images)"),
        lit("a made program: ran"),
        lit("a program at the end of the address space: refused"),
        lit("a program of 40 MiB: refused"),
        lit("fault: every bad program was refused"),
    ]),
    # A program keeps the directory it started in: the shell's cd after
    # it starts does not move its relative paths.
    (keys_for("echo here > /tmp/mark") + ("ret",), [lit(f"{PROMPT}echo here > /tmp/mark")]),
    (keys_for("cd /tmp") + ("ret",), [lit(f"{PROMPT}cd /tmp")]),
    (keys_for("fault dir &") + ("ret",), [
        lit(f"{PROMPT}fault dir &"), r"\[[0-9]+\] fault started in the background"]),
    (keys_for("cd /") + ("ret",), [lit(f"{PROMPT}cd /")]),
    (keys_for("sleep 7") + ("ret",), [
        lit(f"{PROMPT}sleep 7"), lit("fault: the screen is not a background program's"),
        lit("fault: mark in my directory: here")]),
    (keys_for("rm /tmp/mark") + ("ret",), [lit(f"{PROMPT}rm /tmp/mark")]),
    # A program starts a child and waits for it: spawn and wait.
    (keys_for("spawn hello x") + ("ret",), [
        lit(f"{PROMPT}spawn hello x"),
        r"Hello from user mode! I am process [1-9][0-9]*\.",
        lit("  argument 1: x"),
        lit("spawn: hello exited with status 0"),
    ]),
    (keys_for("spawn fault") + ("ret",), [
        lit(f"{PROMPT}spawn fault"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0x0000000000000000; "
        r"process ended",
        lit("spawn: fault exited with status 139"),
    ]),
    (keys_for("spawn nothing") + ("ret",), [
        lit(f"{PROMPT}spawn nothing"), lit("spawn: nothing: no such file or directory")]),
    # A program without rights: it reads, but cannot change files, start
    # programs or use the network, nor get a right back by starting a
    # sandbox that would leave it one. With -w it may change files.
    (keys_for("sandbox wc readme.txt") + ("ret",), [
        lit(f"{PROMPT}sandbox wc readme.txt"), r" +3 +[0-9]+ +[0-9]+ readme\.txt"]),
    (keys_for("sandbox rm readme.txt") + ("ret",), [
        lit(f"{PROMPT}sandbox rm readme.txt"), lit("rm: readme.txt: not allowed")]),
    (keys_for("sandbox -s sandbox -w rm readme.txt") + ("ret",), [
        lit(f"{PROMPT}sandbox -s sandbox -w rm readme.txt"), lit("rm: readme.txt: not allowed")]),
    (keys_for("sandbox cp readme.txt /tmp/no") + ("ret",), [
        lit(f"{PROMPT}sandbox cp readme.txt /tmp/no"), r"cp: .*: not allowed"]),
    (keys_for("sandbox spawn hello") + ("ret",), [
        lit(f"{PROMPT}sandbox spawn hello"), lit("spawn: hello: not allowed")]),
    (keys_for("sandbox fetch http://10.0.2.2/") + ("ret",), [
        lit(f"{PROMPT}sandbox fetch http://10.0.2.2/"), r"fetch: .*not allowed"]),
    (keys_for("sandbox -w mkdir /tmp/yes") + ("ret",), [
        lit(f"{PROMPT}sandbox -w mkdir /tmp/yes")]),
    (keys_for("sandbox -w rm /tmp/yes") + ("ret",), [
        lit(f"{PROMPT}sandbox -w rm /tmp/yes")]),
    # Open files: copy reads and writes through descriptors; fault files
    # breaks each rule of open files once.
    (keys_for("echo one two three > /tmp/src") + ("ret",), [
        lit(f"{PROMPT}echo one two three > /tmp/src")]),
    (keys_for("copy /tmp/src /tmp/dst") + ("ret",), [
        lit(f"{PROMPT}copy /tmp/src /tmp/dst"), lit("copy: 14 bytes")]),
    (keys_for("cat /tmp/dst") + ("ret",), [lit(f"{PROMPT}cat /tmp/dst"), lit("one two three")]),
    (keys_for("copy /nothing /tmp/x") + ("ret",), [
        lit(f"{PROMPT}copy /nothing /tmp/x"), lit("copy: /nothing: no such file or directory")]),
    (keys_for("rm /tmp/src") + ("ret",), [lit(f"{PROMPT}rm /tmp/src")]),
    (keys_for("rm /tmp/dst") + ("ret",), [lit(f"{PROMPT}rm /tmp/dst")]),
    (keys_for("fault files") + ("ret",), [
        lit(f"{PROMPT}fault files"),
        lit("read from a closed descriptor: refused"),
        lit("descriptor out of range: refused"),
        lit("open a directory: refused"),
        lit("open a missing file: refused"),
        lit("open with a bad mode: refused"),
        lit("read from a file opened to write: refused"),
        lit("chdir to a file: refused"),
        lit("getcwd into 1 byte: refused"),
        lit("a file too many: refused"),
        lit("chdir /bin, then open hello: found"),
        lit("stat: /bin a directory, hello's size its bytes"),
        lit("stat into the kernel: refused"),
        lit("dup: a second descriptor, one shared offset"),
        lit("dup a closed descriptor: refused"),
        lit("readdir /bin: every entry once, hello among them"),
        lit("read from a directory: refused"),
        lit("readdir into 1 byte: refused"),
        lit("open a file as a directory: refused"),
        lit("write_at: over the middle, and past the end with zeros"),
        lit("write_at a file opened to read: refused"),
        lit("fault: every file rule held"),
    ]),
    (keys_for("rm /tmp/at") + ("ret",), [lit(f"{PROMPT}rm /tmp/at")]),
    (keys_for("spin") + ("ret",), [lit(f"{PROMPT}spin"), lit("***** spin done")]),
    # Ctrl+C stops a program that would spin for 200 s.
    (keys_for("spin 1000") + ("ret", "ctrl-c"), [lit(f"{PROMPT}spin 1000"), r"\**\^C"]),
    (keys_for("echo still here") + ("ret",), [lit(f"{PROMPT}echo still here"), lit("still here")]),
]

# "disk": a disk formatted and used, then the network, with httpd serving the disk.
DISK_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("disk") + ("ret",), [
        lit(f"{PROMPT}disk"),
        lit('"QEMU HARDDISK" on AHCI port 0: 131072 sectors of 512 bytes, 64 MiB'),
        r"[0-9]+ interrupts, 0 failed commands"]),
    # The disk: format it, then the same commands work on it.
    (keys_for("format") + ("ret",), [
        lit(f"{PROMPT}format"),
        lit("format: this erases the whole disk; type 'format disk' to go ahead")]),
    (keys_for("format disk") + ("ret",), [
        lit(f"{PROMPT}format disk"),
        lit("formatting the disk as FAT32..."),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    # Formatting wrote through the controller's interrupts.
    (keys_for("fault on-disk") + ("ret",), [
        lit(f"{PROMPT}fault on-disk"), lit("fault: about to break the rules (on-disk)"),
        lit("write_at on the disk: the same")]),
    (keys_for("filetest disk") + ("ret",), [
        lit(f"{PROMPT}filetest disk"),
        lit("filetest: on the disk, a removed file is never the next one of its name")]),
    (keys_for("disk") + ("ret",), [
        lit(f"{PROMPT}disk"),
        lit('"QEMU HARDDISK" on AHCI port 0: 131072 sectors of 512 bytes, 64 MiB'),
        r"[1-9][0-9]* interrupts, 0 failed commands"]),
    (keys_for("cp readme.txt /disk") + ("ret",), [lit(f"{PROMPT}cp readme.txt /disk")]),
    (keys_for('mkdir "/disk/My Projects"') + ("ret",), [
        lit(f'{PROMPT}mkdir "/disk/My Projects"')]),
    (keys_for('cd "/disk/My Projects"') + ("ret",), [lit(f'{PROMPT}cd "/disk/My Projects"')]),
    (keys_for("write Meeting-Notes-2026.txt hello disk") + ("ret",), [
        lit(f"{PROMPT}write Meeting-Notes-2026.txt hello disk")]),
    (keys_for("append meeting-notes-2026.txt second line") + ("ret",), [
        lit(f"{PROMPT}append meeting-notes-2026.txt second line")]),
    (keys_for("cp /bin/hello ..") + ("ret",), [lit(f"{PROMPT}cp /bin/hello ..")]),
    (keys_for("pwd") + ("ret",), [lit(f"{PROMPT}pwd"), lit("/disk/My Projects")]),
    (keys_for("cat MEETING-NOTES-2026.TXT") + ("ret",), [
        lit(f"{PROMPT}cat MEETING-NOTES-2026.TXT"), lit("hello disk"), lit("second line")]),
    (keys_for("ls /disk") + ("ret",), [
        lit(f"{PROMPT}ls /disk"),
        file_entry("readme.txt", sum(len(line) + 1 for line in README)),
        lit("My Projects/"),
        r"hello +[1-9][0-9]* bytes"]),
    (keys_for("../hello disk") + ("ret",), [
        lit(f"{PROMPT}../hello disk"),
        r"Hello from user mode! I am process [1-9][0-9]*\.",
        lit("  argument 1: disk")]),
    (keys_for("rm /disk") + ("ret",), [lit(f"{PROMPT}rm /disk"), lit("rm: /disk: in use")]),
    (keys_for("rm ..") + ("ret",), [lit(f"{PROMPT}rm .."), lit("rm: ..: in use")]),
    (keys_for("cd /") + ("ret",), [lit(f"{PROMPT}cd /")]),
    (keys_for('rm "/disk/My Projects"') + ("ret",), [
        lit(f'{PROMPT}rm "/disk/My Projects"'),
        lit("rm: /disk/My Projects: directory not empty")]),
    (keys_for("df") + ("ret",), [
        lit(f"{PROMPT}df"),
        r"/      in memory: [1-9][0-9]* bytes in files",
        r'/disk  FAT32 "AUREON": [1-9][0-9]* KiB free of 6[0-9]{4} KiB']),
    # The mount table; the disk taken away and back, with its files.
    (keys_for("mounts") + ("ret",), [
        lit(f"{PROMPT}mounts"), lit("/       memory   files kept in RAM"),
        lit("/proc   procfs   the system, live (read-only)"), lit("/dev    devfs    devices"),
        lit('/disk   FAT32    the disk, "AUREON"')]),
    (keys_for("checkfs") + ("ret",), [
        lit(f"{PROMPT}checkfs"), lit("checking /disk..."),
        r"[1-9][0-9]* files, [0-9]+ directories, [1-9][0-9]* clusters in use",
        lit("no problems found")]),
    (keys_for("umount") + ("ret",), [lit(f"{PROMPT}umount"), lit("/disk unmounted")]),
    (keys_for("umount") + ("ret",), [
        lit(f"{PROMPT}umount"), lit("umount: nothing is mounted at /disk")]),
    (keys_for("mount") + ("ret",), [
        lit(f"{PROMPT}mount"), r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    # Mounted again, the disk's files are still there.
    (keys_for("ls /disk") + ("ret",), [
        lit(f"{PROMPT}ls /disk"), r"readme\.txt +160 bytes"]),
    # The network: QEMU's user network answers pings to its gateway.
    (keys_for("ping 10.0.2.2 2") + ("ret",), [
        lit(f"{PROMPT}ping 10.0.2.2 2"),
        r"reply from 10\.0\.2\.2: seq=1 ttl=[0-9]+ time=[0-9]+ ms",
        r"reply from 10\.0\.2\.2: seq=2 ttl=[0-9]+ time=[0-9]+ ms",
        lit("2 sent, 2 received")]),
    (keys_for("ping 10.0.2.99 1") + ("ret",), [
        lit(f"{PROMPT}ping 10.0.2.99 1"), lit("no reply: seq=1"), lit("1 sent, 0 received")]),
    (keys_for(f"host aureon.test {DNS_SERVER}") + ("ret",), [
        lit(f"{PROMPT}host aureon.test {DNS_SERVER}"), lit("aureon.test has address 192.0.2.10")]),
    # UDP both ways, and TCP by hand with nc (an HTTP request).
    (keys_for(f"udp send 10.0.2.2 {UDP_ECHO_PORT} hello there") + ("ret",), [
        lit(f"{PROMPT}udp send 10.0.2.2 {UDP_ECHO_PORT} hello there"), lit("sent 11 bytes"),
        lit(f"reply from 10.0.2.2:{UDP_ECHO_PORT}: HELLO THERE")]),
    (keys_for("memtest udp") + ("ret",), [
        lit(f"{PROMPT}memtest udp"), lit("memtest: UDP ports are limited and exclusive")]),
    (keys_for("udp listen 7777 3") + ("ret",), [
        lit(f"{PROMPT}udp listen 7777 3"), lit("listening on UDP port 7777..."),
        r"10\.0\.2\.2:[0-9]+: ping from the host", r"[1-4] datagrams?"]),
    (keys_for(f'nc 10.0.2.2 {HTTP_URL.rsplit(":", 1)[1]} "GET /hello.txt HTTP/1.0" ""')
     + ("ret",), [
        lit(f'{PROMPT}nc 10.0.2.2 {HTTP_URL.rsplit(":", 1)[1]} "GET /hello.txt HTTP/1.0" ""'),
        r"HTTP/1\.[01] 200 OK", lit("Hello over TCP!"), r"nc: [1-9][0-9]* bytes received"]),
    (keys_for("nc 10.0.2.2 0") + ("ret",), [
        lit(f"{PROMPT}nc 10.0.2.2 0"), lit("nc: the port is 1 to 65535")]),
    (keys_for("sandbox ping 10.0.2.2 1") + ("ret",), [
        lit(f"{PROMPT}sandbox ping 10.0.2.2 1"), lit("ping: 10.0.2.2: not allowed")]),
    (keys_for(f"host WWW.aureon.test {DNS_SERVER}") + ("ret",), [
        lit(f"{PROMPT}host WWW.aureon.test {DNS_SERVER}"),
        lit("WWW.aureon.test has address 192.0.2.10")]),
    (keys_for(f"host nothing.test {DNS_SERVER}") + ("ret",), [
        lit(f"{PROMPT}host nothing.test {DNS_SERVER}"),
        lit("host: nothing.test: no such name")]),
    # TCP: downloads, to memory and to the disk, checked by CRC-32.
    (keys_for(f"wget {HTTP_URL}/hello.txt /tmp/hello.txt") + ("ret",), [
        lit(f"{PROMPT}wget {HTTP_URL}/hello.txt /tmp/hello.txt"),
        lit(f"connecting to {HTTP_URL[7:]}"),
        lit("HTTP 200, 16 bytes saved to /tmp/hello.txt")]),
    (keys_for("cat /tmp/hello.txt") + ("ret",), [
        lit(f"{PROMPT}cat /tmp/hello.txt"), lit("Hello over TCP!")]),
    # The same from a program, through the socket calls: a page, a 404, a
    # 200000-byte body through a pipe, and a refused connection.
    (keys_for(f"fetch {HTTP_URL}/hello.txt") + ("ret",), [
        lit(f"{PROMPT}fetch {HTTP_URL}/hello.txt"), lit("Hello over TCP!")]),
    (keys_for(f"fetch {HTTP_URL}/nope") + ("ret",), [
        lit(f"{PROMPT}fetch {HTTP_URL}/nope"), lit("fetch: HTTP/1.0 404 Not Found")]),
    (keys_for(f'sh -c "fetch {HTTP_URL}/big.bin | wc"') + ("ret",), [
        lit(f'{PROMPT}sh -c "fetch {HTTP_URL}/big.bin | wc"'), r" +[0-9]+ +[0-9]+ +200000"]),
    (keys_for("fetch http://10.0.2.2:1/") + ("ret",), [
        lit(f"{PROMPT}fetch http://10.0.2.2:1/"), lit("fetch: 10.0.2.2: connection refused")]),
    (keys_for(f"wget {HTTP_URL}/big.bin /disk") + ("ret",), [
        lit(f"{PROMPT}wget {HTTP_URL}/big.bin /disk"),
        lit(f"connecting to {HTTP_URL[7:]}"),
        lit("HTTP 200, 200000 bytes saved to /disk/big.bin")]),
    (keys_for("crc32 /disk/big.bin") + ("ret",), [
        lit(f"{PROMPT}crc32 /disk/big.bin"),
        lit(f"{zlib.crc32(HTTP_FILES['/big.bin']):08x}  200000  /disk/big.bin")]),
    # Text tools.
    (keys_for("wc readme.txt") + ("ret",), [
        lit(f"{PROMPT}wc readme.txt"),
        lit(f"{len(README):7d}{sum(len(line.split()) for line in README):8d}"
            f"{sum(len(line) + 1 for line in README):8d} /readme.txt")]),
    (keys_for("head -n 1 readme.txt") + ("ret",), [
        lit(f"{PROMPT}head -n 1 readme.txt"), lit(README[0])]),
    (keys_for("tail -1 readme.txt") + ("ret",), [
        lit(f"{PROMPT}tail -1 readme.txt"), lit(README[-1])]),
    (keys_for("grep -i FILESYSTEM readme.txt /tmp/hello.txt") + ("ret",), [
        lit(f"{PROMPT}grep -i FILESYSTEM readme.txt /tmp/hello.txt"),
        lit(f"readme.txt:{README[1]}")]),
    (keys_for("grep nothing readme.txt") + ("ret",), [
        lit(f"{PROMPT}grep nothing readme.txt"), lit("grep: no matching lines")]),
    (keys_for("hexdump /tmp/hello.txt") + ("ret",), [
        lit(f"{PROMPT}hexdump /tmp/hello.txt"),
        lit("00000000  48 65 6c 6c 6f 20 6f 76  65 72 20 54 43 50 21 0a  |Hello over TCP!.|")]),
    (keys_for("mv /tmp/hello.txt /home") + ("ret",), [lit(f"{PROMPT}mv /tmp/hello.txt /home")]),
    (keys_for("cat /home/hello.txt /tmp/hello.txt") + ("ret",), [
        lit(f"{PROMPT}cat /home/hello.txt /tmp/hello.txt"), lit("Hello over TCP!"),
        lit("cat: /tmp/hello.txt: no such file or directory")]),
    # The web server: the host fetches pages (see fetch_from_httpd), then
    # Ctrl+C stops it. Root runs it, but it serves only what all may read.
    (keys_for("write /private x") + ("ret",), [lit(f"{PROMPT}write /private x")]),
    (keys_for("chmod 700 /private") + ("ret",), [lit(f"{PROMPT}chmod 700 /private")]),
    (keys_for("httpd / 8080") + ("ret",), [
        lit(f"{PROMPT}httpd / 8080"), lit("httpd: serving / on port 8080 (Ctrl+C stops)"),
        lit(f"httpd: 200 GET /readme.txt ({len(chr(10).join(README)) + 1} bytes)"),
        r"httpd: 200 GET / \([0-9]+ bytes\)",
        lit("httpd: 200 GET /disk/big.bin (200000 bytes)"),
        lit("httpd: 403 GET /private (0 bytes)"),
        lit("httpd: 404 GET /nope (0 bytes)"),
        # A path cannot steer the terminal, and a client that says nothing
        # does not keep the server.
        lit("httpd: 404 GET /?[2J (0 bytes)"),
        lit("httpd: 400 - - (0 bytes)")]),
    (("ctrl-c",), [lit("^C")]),
    (keys_for("rm /private") + ("ret",), [lit(f"{PROMPT}rm /private")]),
    (keys_for("tree /disk") + ("ret",), [
        lit(f"{PROMPT}tree /disk"), lit("/disk"), lit("  readme.txt"), lit("  My Projects/"),
        lit("    Meeting-Notes-2026.txt"), lit("  hello"), lit("  big.bin"),
        lit("1 directory, 4 files")]),
]

# "programs": calc, redirection, variables, /bin/sh, and the programs that test
# system calls and memory.
PROGRAMS_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    # calc: C's precedence, decimal and hex; an error points at its place.
    (keys_for("calc 2 + 3 * 4") + ("ret",), [lit(f"{PROMPT}calc 2 + 3 * 4"), lit("14  0xe")]),
    (keys_for("calc (1<<10) - 1 == 0x3ff") + ("ret",), [
        lit(f"{PROMPT}calc (1<<10) - 1 == 0x3ff"), lit("1  0x1")]),
    (keys_for("calc -7 / 2") + ("ret",), [lit(f"{PROMPT}calc -7 / 2"), lit("-3  0xfffffffffffffffd")]),
    (keys_for("calc 5 % (2 - 2)") + ("ret",), [
        lit(f"{PROMPT}calc 5 % (2 - 2)"), lit("calc: division by zero"), lit("  5 % (2 - 2)"),
        lit("    ^")]),
    # Redirection: > replaces a file with a command's output, >> adds to it.
    (keys_for("echo first > /tmp/out") + ("ret",), [lit(f"{PROMPT}echo first > /tmp/out")]),
    (keys_for("calc 6 * 7 >> /tmp/out") + ("ret",), [lit(f"{PROMPT}calc 6 * 7 >> /tmp/out")]),
    (keys_for("cat /tmp/out") + ("ret",), [lit(f"{PROMPT}cat /tmp/out"), lit("first"), lit("42  0x2a")]),
    (keys_for("wc /tmp/out") + ("ret",), [lit(f"{PROMPT}wc /tmp/out"), lit("      2       3      15 /tmp/out")]),
    (keys_for("echo oops >") + ("ret",), [
        lit(f"{PROMPT}echo oops >"), lit("error: > needs one file name, at the end of the line")]),
    # Variables: set, $NAME and ${NAME} in any line, unset.
    (keys_for("set GREETING hello there") + ("ret",), [lit(f"{PROMPT}set GREETING hello there")]),
    (keys_for("set N 21") + ("ret",), [lit(f"{PROMPT}set N 21")]),
    (keys_for("echo $GREETING, ${GREETING}!") + ("ret",), [
        lit(f"{PROMPT}echo $GREETING, ${{GREETING}}!"), lit("hello there, hello there!")]),
    (keys_for("calc $N * 2") + ("ret",), [lit(f"{PROMPT}calc $N * 2"), lit("42  0x2a")]),
    # A program gets the variables as its environment.
    (keys_for("env GREETING N") + ("ret",), [
        lit(f"{PROMPT}env GREETING N"), lit("hello there"), lit("21")]),
    (keys_for("env NOPE") + ("ret",), [lit(f"{PROMPT}env NOPE"), lit("env: NOPE is not set")]),
    # The shell in user space (/bin/sh) and its programs: pipes, redirection,
    # variables in the environment, $?, a background job, then exit.
    (keys_for("sh") + ("ret",), [lit(f"{PROMPT}sh")]),
    (keys_for("echo hello world | wc") + ("ret",), [
        lit(f"{SH_PROMPT}echo hello world | wc"), lit("       1       2      12")]),
    (keys_for("echo abc > /tmp/sh1; cat < /tmp/sh1") + ("ret",), [
        lit(f"{SH_PROMPT}echo abc > /tmp/sh1; cat < /tmp/sh1"), lit("abc")]),
    (keys_for("cat /tmp/sh1 /tmp/sh1 | grep b | wc") + ("ret",), [
        lit(f"{SH_PROMPT}cat /tmp/sh1 /tmp/sh1 | grep b | wc"), lit("       2       2       8")]),
    (keys_for("X=5; echo 'x is' \"$X\"; env X N") + ("ret",), [
        lit(f"{SH_PROMPT}X=5; echo 'x is' \"$X\"; env X N"), lit("x is 5"), lit("5"), lit("21")]),
    (keys_for("nope; echo status $?") + ("ret",), [
        lit(f"{SH_PROMPT}nope; echo status $?"), lit("sh: nope: not found"), lit("status 127")]),
    (keys_for("ls /sbin") + ("ret",), [lit(f"{SH_PROMPT}ls /sbin"), lit("init")]),
    # Editing with the arrows, the line before with Up, names finished with Tab, a
    # line given up with nothing run, && and ||, wildcards, a script with words.
    (keys_for("eco two") + ("home", "right", "right") + keys_for("h") + ("ret",), [
        lit(f"{SH_PROMPT}echo two"), lit("two")]),
    (("up",) + keys_for(" more") + ("ret",), [lit(f"{SH_PROMPT}echo two more"), lit("two more")]),
    (keys_for("whoa") + ("tab", "backspace") + keys_for("; cat /tmp/sh") + ("tab", "ret"), [
        lit(f"{SH_PROMPT}whoami; cat /tmp/sh1"), lit("root"), lit("abc")]),
    (keys_for("nope 2 || echo a && echo b; echo ok && echo c || echo d") + ("ret",), [
        lit(f"{SH_PROMPT}nope 2 || echo a && echo b; echo ok && echo c || echo d"),
        lit("sh: nope: not found"), lit("a"), lit("b"), lit("ok"), lit("c")]),
    (keys_for("mkdir /tmp/g; cd /tmp/g; echo 'echo $1-$2 # no' > b.sh; echo x > a.sh") + ("ret",), [
        lit(f"{SH_PROMPT}mkdir /tmp/g; cd /tmp/g; echo 'echo $1-$2 # no' > b.sh; echo x > a.sh")]),
    (keys_for("echo *.sh '*.sh' *.no; ls *.sh; sh b.sh one two") + ("ret",), [
        lit("sh:/tmp/g$ echo *.sh '*.sh' *.no; ls *.sh; sh b.sh one two"),
        lit("a.sh b.sh *.sh *.no"), lit("a.sh"), lit("b.sh"), lit("one-two")]),
    (keys_for("rm *; cd -; rm /tmp/g") + ("ret",), [lit("sh:/tmp/g$ rm *; cd -; rm /tmp/g")]),
    (keys_for("mkdir /tmp/shd; cp /tmp/sh1 /tmp/shd/g; mv /tmp/shd/g /tmp/shd/h; ls /tmp/shd")
     + ("ret",), [
        lit(f"{SH_PROMPT}mkdir /tmp/shd; cp /tmp/sh1 /tmp/shd/g; mv /tmp/shd/g /tmp/shd/h; "
            "ls /tmp/shd"),
        lit("h")]),
    (keys_for("echo bg > /tmp/sh2 &") + ("ret",), [
        lit(f"{SH_PROMPT}echo bg > /tmp/sh2 &"), r"\[[0-9]+\]"]),
    (keys_for("wait; cat /tmp/sh2") + ("ret",), [lit(f"{SH_PROMPT}wait; cat /tmp/sh2"), lit("bg")]),
    # Two pings at once: each gets its own replies.
    (keys_for("ping 10.0.2.2 3 > /tmp/sh2 &") + ("ret",), [
        lit(f"{SH_PROMPT}ping 10.0.2.2 3 > /tmp/sh2 &"), r"\[[0-9]+\]"]),
    (keys_for("ping 10.0.2.2 2; wait; grep sent /tmp/sh2") + ("ret",), [
        lit(f"{SH_PROMPT}ping 10.0.2.2 2; wait; grep sent /tmp/sh2"),
        lit("2 sent, 2 received"), lit("3 sent, 3 received")]),
    (keys_for("rm /tmp/shd/h /tmp/shd /tmp/sh1 /tmp/sh2; echo removed $?") + ("ret",), [
        lit(f"{SH_PROMPT}rm /tmp/shd/h /tmp/shd /tmp/sh1 /tmp/sh2; echo removed $?"),
        lit("removed 0")]),
    (keys_for("exit 3") + ("ret",), [lit(f"{SH_PROMPT}exit 3")]),
    (keys_for("echo back $?") + ("ret",), [lit(f"{PROMPT}echo back $?"), lit("back 3")]),
    # /sbin/init starts /bin/sh; exit there ends init too.
    (keys_for("/sbin/init") + ("ret",), [
        lit(f"{PROMPT}/sbin/init"), lit("init: starting /bin/sh")]),
    (keys_for("echo under init") + ("ret",), [
        lit(f"{SH_PROMPT}echo under init"), lit("under init")]),
    (keys_for("exit") + ("ret",), [lit(f"{SH_PROMPT}exit"), lit("init: sh exited with status 0")]),
    # mmap: pages on first touch, freed by munmap (MemFree is as before);
    # a region is gone after munmap, and 32 MiB is the most a program gets
    # (the regions start at a random place above 0x100000000000).
    (keys_for("memtest") + ("ret",), [
        lit(f"{PROMPT}memtest"),
        lit("memtest: 20 rounds of 8 MiB zeroed, kept and freed; no page lost; 16 regions")]),
    # Open-file descriptions: dup and a child's standard input share one
    # offset with the original (docs/io/VFS_DESIGN.md).
    (keys_for("filetest") + ("ret",), [
        lit(f"{PROMPT}filetest"),
        lit("filetest: dup and a child share one offset; close leaves the other open"),
        lit("filetest: a removed file stays itself while it is open")]),
    # FPU and SSE registers are each program's (audit A13).
    (keys_for("fputest") + ("ret",), [
        lit(f"{PROMPT}fputest"),
        lit("fputest: SSE and x87 registers kept across 2000 switches, two programs")]),
    # System calls with random arguments (always the same ones here).
    (keys_for("fuzz 1") + ("ret",), [
        lit(f"{PROMPT}fuzz 1"), lit("fuzz: seed 1"),
        lit("fuzz: 32000 random system calls, and the kernel goes on")]),
    # Pipe hand-offs and wait, timed (docs/smp/SCHEDULER_BENCHMARKS.md).
    (keys_for("waitbench") + ("ret",), [
        lit(f"{PROMPT}waitbench"),
        r"^waitbench: pipe round trip [0-9]+ us, start and wait [0-9]+ us \(averages of 200 and 50\)$"]),
    (keys_for("memtest after") + ("ret",), [
        lit(f"{PROMPT}memtest after"),
        r"\[process\] memtest: page fault at rip=0x[0-9a-f]+, address 0x00001[0-9a-f]{11}; "
        r"process ended"]),
    (keys_for("memtest limit") + ("ret",), [
        lit(f"{PROMPT}memtest limit"),
        r"\[process\] memtest: page fault at rip=0x[0-9a-f]+, address 0x00001[0-9a-f]{11}; "
        r"process ended"]),
    # ASLR: each program's stack and mmap regions are somewhere else.
    # All of the machine's memory taken: programs fail, not the kernel.
    (keys_for("memtest exhaust") + ("ret",), [
        lit(f"{PROMPT}memtest exhaust"),
        r"memtest: the least memory free was [0-9]{1,4} kB",
        lit("memtest: and the machine still works")]),
    (keys_for("memtest holes") + ("ret",), [
        lit(f"{PROMPT}memtest holes"),
        lit("memtest: 700 files made, every other one removed, then the rest")]),
    (keys_for("memtest aslr") + ("ret",), [
        lit(f"{PROMPT}memtest aslr"),
        lit("memtest: the code, stack and mmap addresses differ between runs")]),
    (keys_for("set") + ("ret",), [lit(f"{PROMPT}set"), r"PWD=/.*", lit("GREETING=hello there"),
                                  lit("N=21")]),
    (keys_for("unset GREETING") + ("ret",), [lit(f"{PROMPT}unset GREETING")]),
    (keys_for("echo [$GREETING]") + ("ret",), [lit(f"{PROMPT}echo [$GREETING]"), lit("[]")]),
]

# "desktop": /proc and /dev, the older desktop, scripts, tools for text and the
# games.
DESKTOP_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    # /proc: the system as it is, written when read; read-only.
    (keys_for("ls /proc") + ("ret",), [
        lit(f"{PROMPT}ls /proc"),
        *[file_entry(name, 0) for name in ("version", "uptime", "meminfo", "cpuinfo", "threads",
                                           "net")]]),
    (keys_for("cat /proc/version") + ("ret",), [
        lit(f"{PROMPT}cat /proc/version"), r"AUREON OS [0-9.]+-dev \(x86_64, built .+\)"]),
    (keys_for("grep Mem /proc/meminfo") + ("ret",), [
        lit(f"{PROMPT}grep Mem /proc/meminfo"), r"MemTotal: +[1-9][0-9]* kB", r"MemFree: +[1-9][0-9]* kB"]),
    (keys_for("cat /proc/net") + ("ret",), [
        lit(f"{PROMPT}cat /proc/net"), lit("mac      52:54:00:12:34:56"), lit("address  10.0.2.15"),
        lit("netmask  255.255.255.0"), lit("gateway  10.0.2.2"), lit("dns      10.0.2.3")]),
    (keys_for("grep shell /proc/threads") + ("ret",), [
        lit(f"{PROMPT}grep shell /proc/threads"), r"0 running [0-9]+ shell"]),
    # /dev: devices as files.
    (keys_for("ls /dev") + ("ret",), [
        lit(f"{PROMPT}ls /dev"),
        *[file_entry(name, 0) for name in ("null", "zero", "random", "console")]]),
    (keys_for("echo to the screen > /dev/console") + ("ret",), [
        lit(f"{PROMPT}echo to the screen > /dev/console"), lit("to the screen")]),
    (keys_for("wc /dev/zero") + ("ret",), [
        lit(f"{PROMPT}wc /dev/zero"), lit("      0       1     512 /dev/zero")]),
    (keys_for("echo gone > /dev/null") + ("ret",), [lit(f"{PROMPT}echo gone > /dev/null")]),
    (keys_for("cat /dev/null") + ("ret",), [lit(f"{PROMPT}cat /dev/null")]),
    (keys_for("rm /dev/zero") + ("ret",), [
        lit(f"{PROMPT}rm /dev/zero"), lit("rm: /dev/zero: read-only")]),
    (keys_for("write /proc/version hi") + ("ret",), [
        lit(f"{PROMPT}write /proc/version hi"), lit("write: /proc/version: read-only")]),
    # time: the command's output, then how long it took.
    # netstat, after the network has been used: counters, and in the ARP cache a
    # host (QEMU's name server) that was not asked before: an entry is kept for 5
    # minutes, and the gateway's may be as old by now.
    (keys_for("ping 10.0.2.3 1") + ("ret",), [
        lit(f"{PROMPT}ping 10.0.2.3 1"), lit("1 sent, 1 received")]),
    (keys_for("netstat") + ("ret",), [
        lit(f"{PROMPT}netstat"), r"frames received  [1-9][0-9]*", r"frames sent      [1-9][0-9]*",
        r"interrupts       [1-9][0-9]*",
        lit("TCP connections:"), lit("ARP cache:"), r"10\.0\.2\.3 +52:55:0a:00:02:03"]),
    # rmdir, rename, which and neofetch.
    (keys_for("mkdir /tmp/empty") + ("ret",), [lit(f"{PROMPT}mkdir /tmp/empty")]),
    (keys_for("rmdir /tmp/empty /readme.txt") + ("ret",), [
        lit(f"{PROMPT}rmdir /tmp/empty /readme.txt"), lit("rmdir: /readme.txt: not a directory")]),
    (keys_for("ls /tmp/empty") + ("ret",), [
        lit(f"{PROMPT}ls /tmp/empty"), lit("ls: /tmp/empty: no such file or directory")]),
    (keys_for("echo moved > /tmp/old") + ("ret",), [lit(f"{PROMPT}echo moved > /tmp/old")]),
    (keys_for("rename /tmp/old /tmp/new") + ("ret",), [
        lit(f"{PROMPT}rename /tmp/old /tmp/new")]),
    (keys_for("cat /tmp/new") + ("ret",), [lit(f"{PROMPT}cat /tmp/new"), lit("moved")]),
    (keys_for("which ls worm nothing") + ("ret",), [
        lit(f"{PROMPT}which ls worm nothing"), lit("ls: a shell command"), lit("worm: /bin/worm"),
        lit("nothing: not found")]),
    (keys_for("neofetch") + ("ret",), [
        lit(f"{PROMPT}neofetch"), r".* root@aureon", r".* OS       AUREON OS 0\.1\.0-dev x86_64",
        r".* Shell    aureon, [0-9]+ commands, [0-9]+ programs",
        r".* Memory   [0-9]+ MiB / [0-9]+ MiB"]),
    # The desktop: icons, chosen with the keyboard and the mouse.
    (keys_for("echo x > /zz.txt") + ("ret",), [lit(f"{PROMPT}echo x > /zz.txt")]),
    (keys_for("fault quote") + ("ret",), [
        lit(f"{PROMPT}fault quote"), lit("fault: about to break the rules (quote)")]),
    (keys_for("sleep 1000 &") + ("ret",), [
        lit(f"{PROMPT}sleep 1000 &"), r"\[[0-9]+\] sleep started in the background"]),
    (keys_for("desktop") + ("ret",), [
        lit(f"{PROMPT}desktop"),
        lit("[desktop] 17 icons: arrows move, Enter opens, Esc goes back to the shell"),
        lit("[desktop] mouse: click selects, double-click opens")]),
    ((DesktopCheck("Terminal - back to the AUREON shell  -  Enter: open  Esc: terminal"),
      "down", "ret"), [lit("[desktop] Files: /")]),
    # The pointer starts at the middle of the screen, inside the window:
    # up to its first row, "bin", and a double-click opens it.
    ((DesktopCheck("bin/  -  Enter: open  Backspace: up  Esc: close"),
      "mouse_move 0 -105", "mouse_move 0 -105") + mouse_double_click(),
     [lit("[desktop] Files: /bin")]),
    (("backspace",), [lit("[desktop] Files: /")]),
    # The window dragged by its title bar, 60 right and 80 down: "bin" is
    # then where the pointer goes with it (left where it was, it would be
    # another line).
    (("mouse_move 0 -35", "mouse_button 1", "mouse_move 60 40", "mouse_move 0 40",
      "mouse_button 0", "mouse_move 0 15", "mouse_move 0 20") + mouse_double_click(),
     [lit("[desktop] Files: /bin")]),
    # Delete asks first; only Y deletes.
    (("backspace",), [lit("[desktop] Files: /")]),
    (("end", "delete", "n", "delete",
      DesktopCheck("Delete zz.txt?  -  Y: yes  any other key: no"), "y"),
     [lit("[desktop] Files: /")]),
    # A file whose name holds a command opens in the editor, and runs nothing.
    (("end", "ret"), [lit('[desktop] editing /zz" | echo injected "')]),
    (("ctrl-q", "delete", "y"), [lit("[desktop] Files: /")]),
    (("esc", "down", "down", "ret"), [lit("[desktop] System")]),
    ((DesktopCheck("System  -  Esc: close"), "esc", "down", "ret"), [lit("[desktop] Network")]),
    # The Network window: P pings the gateway, R renews the address.
    ((DesktopCheck("Network  -  P: ping gateway  R: renew address  Esc: close"), "p"),
     [r"\[desktop\] ping 10\.0\.2\.2: 4 of 4 replies, average [0-9]+ ms"]),
    (("r",), [r"\[net\] DHCP: address 10\.0\.2\.15/24, gateway 10\.0\.2\.2, "
              r"DNS 10\.0\.2\.3, lease [1-9][0-9]* s",
              lit("[desktop] DHCP: address 10.0.2.15 renewed")]),
    ((DesktopCheck("Network  -  P: ping gateway  R: renew address  Esc: close"), "esc", "tab",
      "ret"), [lit("[desktop] Calendar")]),
    # Two windows at once: Tab and the taskbar's digits change between
    # them, and the task manager ends the program started above.
    ((DesktopCheck("Calendar  -  Left, Right: month  Home: today  Esc: close"), "esc", "right",
      "ret"), [lit("[desktop] Monitor")]),
    (("0", "up", "ret"), [lit("[desktop] Tasks")]),
    (("tab", DesktopCheck("Monitor  -  the last two minutes  -  Esc: close"), "2")
     + ("down",) * 16 + ("delete", DesktopCheck("End sleep?  -  Y: yes  any other key: no"), "y"),
     [lit("[desktop] ended a task")]),
    # Themes: at once, and kept in a file.
    (("esc", "esc", "down",
      DesktopCheck("Monitor - processor, memory and network, live  -  Enter: open  Esc: terminal"),
      "tab", "ret"), [lit("[desktop] Themes")]),
    (("down",), [lit("[desktop] theme: Sunset")]),
    (("up",), [lit("[desktop] theme: Aurora")]),
    (("esc", "tab", "ret"), [lit("[desktop] Calculator")]),
    # Digits are its own; an operator goes on from the result; an error keeps
    # what was typed.
    (keys_for("(2+3)*4") + ("ret",), [lit("[desktop] (2+3)*4 = 20")]),
    (keys_for("-50") + ("ret",), [lit("[desktop] 20-50 = -30")]),
    (keys_for("7/0") + ("ret",), [lit("[desktop] division by zero")]),
    ((DesktopCheck("Calculator  -  Enter: work it out  C: clear  Esc: close"), "backspace", "2",
      "ret"), [lit("[desktop] 7/2 = 3")]),
    (("esc", "tab", "ret"), [lit("[desktop] running neofetch")]),
    (("ret",), [lit("(press any key to go back to the desktop)")]),
    # Back from the console: the whole desktop is drawn again, not only
    # what changed since it was last shown.
    ((DesktopCheck("About - this system at a glance  -  Enter: open  Esc: terminal"), "esc"),
     [lit("[desktop] back to the shell")]),
    (keys_for("ls /zz.txt") + ("ret",), [
        lit(f"{PROMPT}ls /zz.txt"), lit("ls: /zz.txt: no such file or directory")]),
    (keys_for("cat /home/theme.txt") + ("ret",), [
        lit(f"{PROMPT}cat /home/theme.txt"), r"Aurora.*"]),
    (keys_for("time primes 1000") + ("ret",), [
        lit(f"{PROMPT}time primes 1000"), lit("168 primes below 1000"), r"time: [0-9]+\.[0-9]{3} s"]),
    # color: the text color from now on, until "color default".
    (keys_for("color") + ("ret",), [
        lit(f"{PROMPT}color"),
        lit("color: default (choices: default gray red green yellow blue magenta cyan white)")]),
    (keys_for("color yellow") + ("ret",), [lit(f"{PROMPT}color yellow")]),
    (keys_for("echo now in yellow") + ("ret",), [
        lit(f"{PROMPT}echo now in yellow"), lit("now in yellow")]),
    (keys_for("color pink") + ("ret",), [
        lit(f"{PROMPT}color pink"),
        lit("color: no color named pink (type 'color' for the choices)")]),
    (keys_for("color") + ("ret",), [
        lit(f"{PROMPT}color"),
        lit("color: yellow (choices: default gray red green yellow blue magenta cyan white)")]),
    (keys_for("color default") + ("ret",), [lit(f"{PROMPT}color default")]),
    # Aliases: a name for a command and its first words.
    (keys_for("alias greet echo hi there") + ("ret",), [lit(f"{PROMPT}alias greet echo hi there")]),
    (keys_for("greet world") + ("ret",), [lit(f"{PROMPT}greet world"), lit("hi there world")]),
    (keys_for("alias") + ("ret",), [lit(f"{PROMPT}alias"), lit("greet = echo hi there")]),
    (keys_for("unalias greet") + ("ret",), [lit(f"{PROMPT}unalias greet")]),
    (keys_for("greet") + ("ret",), [
        lit(f"{PROMPT}greet"), lit("unknown command: greet (type 'help' for a list)")]),
    # A script: comments skipped, $1 is the first argument.
    (keys_for('write /tmp/s "# a script"') + ("ret",), [lit(f'{PROMPT}write /tmp/s "# a script"')]),
    (keys_for("append /tmp/s echo hello $1") + ("ret",), [lit(f"{PROMPT}append /tmp/s echo hello $1")]),
    # (Quoted: typed bare, the * would become the names in the directory.)
    (keys_for('append /tmp/s calc "$1 * 2"') + ("ret",), [lit(f'{PROMPT}append /tmp/s calc "$1 * 2"')]),
    (keys_for("run /tmp/s 21") + ("ret",), [
        lit(f"{PROMPT}run /tmp/s 21"), lit("hello 21"), lit("42  0x2a")]),
    # sort, uniq, and pipes: each command's output is the next one's file.
    (keys_for("write /tmp/fruit pear") + ("ret",), [lit(f"{PROMPT}write /tmp/fruit pear")]),
    (keys_for("append /tmp/fruit apple") + ("ret",), [lit(f"{PROMPT}append /tmp/fruit apple")]),
    (keys_for("append /tmp/fruit pear") + ("ret",), [lit(f"{PROMPT}append /tmp/fruit pear")]),
    (keys_for("append /tmp/fruit Fig") + ("ret",), [lit(f"{PROMPT}append /tmp/fruit Fig")]),
    (keys_for("sort -f /tmp/fruit") + ("ret",), [
        lit(f"{PROMPT}sort -f /tmp/fruit"), lit("apple"), lit("Fig"), lit("pear"), lit("pear")]),
    (keys_for("sort /tmp/fruit | uniq -c") + ("ret",), [
        lit(f"{PROMPT}sort /tmp/fruit | uniq -c"), lit("      1 Fig"), lit("      1 apple"),
        lit("      2 pear")]),
    (keys_for("cat /tmp/fruit | sort -r | head -n 2") + ("ret",), [
        lit(f"{PROMPT}cat /tmp/fruit | sort -r | head -n 2"), lit("pear"), lit("pear")]),
    (keys_for("help | grep disk") + ("ret",), [
        lit(f"{PROMPT}help | grep disk"),
        *[help_line(*c) for c in COMMANDS if "disk" in " ".join(c)]]),
    # Digests and base64, there and back.
    (keys_for("sha256 /tmp/fruit") + ("ret",), [
        lit(f"{PROMPT}sha256 /tmp/fruit"), lit(f"{hashlib.sha256(FRUIT).hexdigest()}  /tmp/fruit")]),
    (keys_for("base64 /tmp/fruit > /tmp/b64") + ("ret",), [lit(f"{PROMPT}base64 /tmp/fruit > /tmp/b64")]),
    (keys_for("cat /tmp/b64") + ("ret",), [
        lit(f"{PROMPT}cat /tmp/b64"), lit(base64.b64encode(FRUIT).decode())]),
    (keys_for("base64 -d /tmp/b64 /tmp/back") + ("ret",), [lit(f"{PROMPT}base64 -d /tmp/b64 /tmp/back")]),
    (keys_for("sha256 /tmp/back") + ("ret",), [
        lit(f"{PROMPT}sha256 /tmp/back"), lit(f"{hashlib.sha256(FRUIT).hexdigest()}  /tmp/back")]),
    # cal: a given month (today's is marked, but today changes).
    (keys_for("cal 2 2026") + ("ret",), [
        lit(f"{PROMPT}cal 2 2026"), lit("    February 2026"), lit("Su Mo Tu We Th Fr Sa"),
        lit(" 1  2  3  4  5  6  7"), lit(" 8  9 10 11 12 13 14"), lit("15 16 17 18 19 20 21"),
        lit("22 23 24 25 26 27 28")]),
    # diff: what to remove and add to get from one file to the other.
    (keys_for("diff /tmp/fruit /tmp/back") + ("ret",), [
        lit(f"{PROMPT}diff /tmp/fruit /tmp/back"), lit("diff: the files are the same")]),
    (keys_for("sort /tmp/fruit > /tmp/sorted") + ("ret",), [lit(f"{PROMPT}sort /tmp/fruit > /tmp/sorted")]),
    (keys_for("diff /tmp/fruit /tmp/sorted") + ("ret",), [
        lit(f"{PROMPT}diff /tmp/fruit /tmp/sorted"),
        *[lit(line) for line in DIFF_FRUIT_SORTED]]),
    # Tab completes file names after the command, too.
    (keys_for("cat /tmp/fr") + ("tab", "ret"), [
        lit(f"{PROMPT}cat /tmp/fruit"), lit("pear"), lit("apple"), lit("pear"), lit("Fig")]),
    # seq, nl, rev and tee in pipes.
    (keys_for("seq 3 5 | tee /tmp/nums | rev") + ("ret",), [
        lit(f"{PROMPT}seq 3 5 | tee /tmp/nums | rev"), lit("3"), lit("4"), lit("5")]),
    (keys_for("nl /tmp/nums") + ("ret",), [
        lit(f"{PROMPT}nl /tmp/nums"), lit("     1  3"), lit("     2  4"), lit("     3  5")]),
    (keys_for("seq 12 | rev | sort -n | head -n 3") + ("ret",), [
        lit(f"{PROMPT}seq 12 | rev | sort -n | head -n 3"), lit("01"), lit("1"), lit("2")]),
    # Wildcards: matching names, sorted; quoted or matching nothing, as typed.
    (keys_for("wc /tmp/b*") + ("ret",), [
        lit(f"{PROMPT}wc /tmp/b*"), lit("      1       1      29 /tmp/b64"),
        lit(f"      4       4      {len(FRUIT)} /tmp/back")]),
    (keys_for('echo "*" /tmp/zz*') + ("ret",), [lit(f'{PROMPT}echo "*" /tmp/zz*'), lit("* /tmp/zz*")]),
    (keys_for('find /tmp -name "f*"') + ("ret",), [lit(f'{PROMPT}find /tmp -name "f*"'), lit("/tmp/fruit")]),
    (keys_for('find / -type d -name "t*"') + ("ret",), [
        lit(f'{PROMPT}find / -type d -name "t*"'), lit("/tmp")]),
    (keys_for("sort -x /tmp/fruit") + ("ret",), [
        lit(f"{PROMPT}sort -x /tmp/fruit"), lit("sort: unknown option -x")]),
    (keys_for("ls |") + ("ret",), [lit(f"{PROMPT}ls |"), lit("error: | needs a command on each side")]),
    # User programs with the file and screen system calls.
    (keys_for("note") + ("ret",), [lit(f"{PROMPT}note"), lit("no notes yet: note some text")]),
    (keys_for("note buy milk") + ("ret",), [lit(f"{PROMPT}note buy milk"), lit("buy milk")]),
    (keys_for("note fix the bike") + ("ret",), [
        lit(f"{PROMPT}note fix the bike"), lit("buy milk"), lit("fix the bike")]),
    # The game: q quits at once. It clears the screen when it ends.
    (keys_for("worm") + ("ret", "q"), [lit(f"{PROMPT}worm"), lit("worm: quit, score 0")]),
    (keys_for("top") + ("ret", "q"), [lit(f"{PROMPT}top"), lit("top: quit")]),
    (keys_for("starfall") + ("ret", "q"), [lit(f"{PROMPT}starfall"), lit("starfall: quit, score 0")]),
    # limoncho (not in help): a picture, and he fires his pistol; a key
    # stops it, then the console is back.
    (keys_for("limoncho") + ("ret",), [lit(f"{PROMPT}limoncho")]),
    (("spc",), [r"limoncho: [1-8] shots?(, stopped by a key| fired)"]),
    # The kernel's shell (thread 0) gave the screen back: a program gets it.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "ctrl-q"), [
        lit("desk: 1 program was open")]),
    (keys_for("life gun") + ("ret", "q"), [lit(f"{PROMPT}life gun"), r"life: [0-9]+ generations?"]),
    (keys_for(f"wget {HTTP_URL}/missing") + ("ret",), [
        lit(f"{PROMPT}wget {HTTP_URL}/missing"),
        lit(f"connecting to {HTTP_URL[7:]}"),
        lit("HTTP 404: nothing saved")]),
    (keys_for("wget ftp://x/y") + ("ret",), [
        lit(f"{PROMPT}wget ftp://x/y"), lit("wget: not an http:// URL: ftp://x/y")]),
    (keys_for("ping bad..name") + ("ret",), [
        lit(f"{PROMPT}ping bad..name"), lit("ping: bad..name: no such host")]),
    (keys_for("ifconfig") + ("ret",), [
        lit(f"{PROMPT}ifconfig"),
        lit("eth0  MAC 52:54:00:12:34:56, link up"),
        lit("      address 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3"),
        r"      frames: [1-9][0-9]* sent, [1-9][0-9]* received, 0 with errors"]),
    (keys_for("cat /bin/nothing") + ("ret",), [
        lit(f"{PROMPT}cat /bin/nothing"),
        lit("cat: /bin/nothing: no such file or directory")]),
    (keys_for("readme.txt") + ("ret",), [
        lit(f"{PROMPT}readme.txt"),
        lit("unknown command: readme.txt (type 'help' for a list)")]),
    (keys_for("./readme.txt") + ("ret",), [
        lit(f"{PROMPT}./readme.txt"),
        lit("./readme.txt: cannot run: not an ELF file")]),
]

PARTS = {"shell": SHELL_SESSION, "disk": DISK_SESSION, "programs": PROGRAMS_SESSION,
         "desktop": DESKTOP_SESSION}


# An ANSI escape sequence (colors, cursor moves): CSI, parameters, a letter.
# "ESC [ = n m" is AUREON's own: the base color (the color command).
ESCAPE = re.compile(r"\x1b\[[0-9;?=]*[@-~]")


class ColorState:
    """The console's color state as it carries from line to line (mirrors
    kernel/ui/console.c): the current ANSI color, brightness, and the base
    color a reset returns to."""

    def __init__(self) -> None:
        self.color: int | None = None
        self.bright = False
        self.base: int | None = None


def shown_with_colors(line: str, state: ColorState | None = None
                      ) -> tuple[str, list[int | None]]:
    """The line as a terminal shows it, as the console draws it: a backspace
    moves the cursor one place left without erasing, and each character is
    written at the cursor, over what is there. The line editor erases with
    backspace, space, backspace, and redraws the rest of the line after an
    insertion or deletion in the middle. Escape sequences are left out; with
    each character comes the ANSI color (0-15) it was drawn in, or None."""
    state = state if state is not None else ColorState()
    shown: list[str] = []
    colors: list[int | None] = []
    cursor = 0
    position = 0
    if CLEAR in line:  # a cleared screen: what was drawn before is gone
        line = line[line.rindex(CLEAR) + len(CLEAR):]
        state.color, state.bright = state.base, False
    color, bright = state.color, state.bright
    while position < len(line):
        escape = ESCAPE.match(line, position)
        if escape:
            sequence = escape.group()
            position = escape.end()
            if sequence.startswith("\x1b[=") and sequence.endswith("m"):
                number = int(sequence[3:-1] or "16")
                state.base = number if number < 16 else None
                color, bright = state.base, False
            elif sequence.endswith("m"):  # mirrors select_rendition() in kernel/ui/console.c
                for parameter in (sequence[2:-1] or "0").split(";"):
                    value = int(parameter) if parameter else 0
                    if value == 0:
                        color, bright = state.base, False
                    elif value == 1:
                        bright = True
                    elif value == 22:
                        bright = False
                    elif 30 <= value <= 37:
                        color = value - 30 + (8 if bright else 0)
                    elif 90 <= value <= 97:
                        color = value - 90 + 8
                    elif value == 39:
                        color = state.base
            continue
        c = line[position]
        position += 1
        if c == "\b":
            cursor = max(cursor - 1, 0)
        elif cursor < len(shown):
            shown[cursor] = c
            colors[cursor] = color
            cursor += 1
        else:
            shown.append(c)
            colors.append(color)
            cursor += 1
    state.color, state.bright = color, bright
    return "".join(shown), colors


def as_shown(line: str) -> str:
    """The text of shown_with_colors()."""
    return shown_with_colors(line)[0]

# Seconds between keys. `sendkey` holds each key for 100 ms; waiting longer
# than that keeps every press and release in order.
KEY_INTERVAL_SECONDS = 0.15
MONITOR_PROMPT = b"(qemu) "


def read_until_prompt(connection: socket.socket) -> None:
    """Read monitor output up to and including the next prompt."""
    received = b""
    while not received.endswith(MONITOR_PROMPT):
        chunk = connection.recv(4096)
        if not chunk:
            raise ConnectionError("QEMU monitor closed the connection")
        received += chunk


def type_keys(monitor: Path, keys: tuple[str, ...]) -> None:
    """Press and release each key on the VM's keyboard via the QEMU monitor."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
        connection.settimeout(10)
        connection.connect(str(monitor))
        read_until_prompt(connection)  # the greeting
        for key in keys:
            # A monitor command of its own (the mouse, a device), or a key.
            command = key if key.startswith(("mouse_", "device_", "nmi")) else f"sendkey {key}"
            connection.sendall(f"{command}\n".encode("ascii"))
            read_until_prompt(connection)
            time.sleep(KEY_INTERVAL_SECONDS)


def monitor_command(monitor: Path, command: str) -> None:
    """Run one QEMU monitor command and wait for it to finish."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
        connection.settimeout(30)
        connection.connect(str(monitor))
        read_until_prompt(connection)  # the greeting
        connection.sendall(f"{command}\n".encode("ascii"))
        read_until_prompt(connection)


def check_desktop(monitor: Path, captured: list[str], status: str) -> str | None:
    """None if the desktop's bottom bar reads `status`, else what it reads."""
    size = next((FB_SIZE.match(line) for line in captured if FB_SIZE.match(line)), None)
    if size is None:
        return "the boot log has no [fb] line"
    height = int(size.group(2))
    dump = monitor.parent / "desktop.ppm"
    # The desktop asks a site on the internet when it opens, which may be slow.
    deadline = time.monotonic() + 40
    while True:
        monitor_command(monitor, f"screendump {dump}")
        image = screen_text.read_ppm(dump)
        shown = screen_text.read_cells(image, DESKTOP_TEXT_LEFT,
                                       height - DESKTOP_BAR_HEIGHT + DESKTOP_TEXT_TOP, len(status),
                                       REPO_ROOT / "drivers" / "video" / "font.c")
        if not shown.startswith("Weather  -  asking") or time.monotonic() > deadline:
            break
        time.sleep(1)
    return None if shown == status else f"the status bar reads {shown!r}, expected {status!r}"


def check_pixel(monitor: Path, check: PixelCheck) -> str | None:
    dump = monitor.parent / "pixel.ppm"
    monitor_command(monitor, f"screendump {dump}")
    red, green, blue = screen_text.read_ppm(dump).color(check.x, check.y)
    shown = red << 16 | green << 8 | blue
    return None if shown == check.color else f"{check}: it is {shown:#08x}"


def check_front(title: str, captured: list[str], held: list[str], lines) -> str | None:
    """Wait until desk says `title` is in front. The lines read meanwhile are
    added to `held`, to be looked at in their turn."""
    says = "[desk] in front: "
    deadline = time.monotonic() + 60
    while True:
        front = None  # what it said since the last command
        for line in captured + held:
            front = None if PROMPT in line else line[len(says):] if line.startswith(says) else front
        if front == title:
            return None
        try:
            line = lines.get(timeout=max(deadline - time.monotonic(), 0))
        except queue.Empty:
            return f"in front is {front!r}, expected {title!r}"
        if line is None:
            lines.put(None)  # for the main loop, which reports it
            return "QEMU exited"
        held.append(line)


FB_SIZE = re.compile(r"\[fb\] ([0-9]+)x([0-9]+), ")
FB_LINE = re.compile(r"\[fb\] ([0-9]+)x[0-9]+, 32 bpp: text console of ([0-9]+)x([0-9]+) cells, "
                     r"12x18 pixels each, at \(([0-9]+), ([0-9]+)\)")
# The title bar (drivers/video/fb_console.c): its text cells start at the
# grid's left edge, centered in the bar above its 2-pixel accent line.
TITLE_HEIGHT = 28
TITLE_TOP = (TITLE_HEIGHT - 2 - 18) // 2
TITLE_LEFT = "AUREON OS 0.1.0-dev"
# Right of the title, once the shell runs: the CMOS clock's date and time.
TITLE_CLOCK = re.compile(r"(?:" + "|".join(HOST_DATES) + r") [0-2][0-9]:[0-5][0-9]:[0-5][0-9]")
# The console's text colors (drivers/video/fb_console.c).
# Rows the console keeps after they scroll off (FB_CONSOLE_SCROLLBACK_ROWS).
SCROLLBACK_ROWS = 500
NORMAL_COLOR = (0xd0, 0xd0, 0xd0)
ALERT_COLOR = (0xff, 0x50, 0x50)
TAG_COLOR = (0x60, 0xb0, 0xff)
PROMPT_COLOR = (0x60, 0xe0, 0x80)
TAG = re.compile(r"\[[^\]]*\]?")
# The 16 ANSI colors as the console draws them (drivers/video/fb_console.c).
ANSI_COLORS = [
    (0x50, 0x58, 0x68), (0xff, 0x6b, 0x6b), (0x7c, 0xe3, 0x8b), (0xf5, 0xd5, 0x6e),
    (0x6c, 0xa8, 0xff), (0xd0, 0x8c, 0xff), (0x5e, 0xd6, 0xe0), (0xd0, 0xd0, 0xd0),
    (0x80, 0x88, 0x98), (0xff, 0x8f, 0x8f), (0xa6, 0xf5, 0xb0), (0xff, 0xe8, 0x9a),
    (0x9c, 0xc6, 0xff), (0xe6, 0xb3, 0xff), (0x9a, 0xf0, 0xf5), (0xff, 0xff, 0xff),
]


def line_colors(text: str, ansi: list[int | None] | None = None) -> list[tuple[int, int, int]]:
    """The color the console draws each character of a line in: all red for
    an exception report or panic; the prompt green; then a character's ANSI
    color if it has one; a leading tag such as "[pci]" (through its "]", or
    the whole line if unclosed) blue; the rest light gray. Mirrors
    kernel/ui/console.c and lib/text/line_style.c."""
    if text.startswith(("[exception]", "[panic]")):
        return [ALERT_COLOR] * len(text)
    colors = [NORMAL_COLOR] * len(text)
    special, color = 0, NORMAL_COLOR
    prompt = text.startswith(PROMPT.rstrip())  # the line is right-stripped
    if prompt:
        special, color = min(len(PROMPT), len(text)), PROMPT_COLOR
    elif text.startswith("["):
        special, color = TAG.match(text).end(), TAG_COLOR
    colors[:special] = [color] * special
    for i, index in enumerate((ansi or [])[:len(text)]):
        if index is not None and not (prompt and i < special):
            colors[i] = ANSI_COLORS[index]
    return colors


def check_screen(monitor: Path, captured: list[str], pending: str,
                 keys: tuple[str, ...] = ()) -> tuple[str | None, list[str]]:
    """Check that the screen shows what the kernel wrote to serial.

    Takes a screenshot through the monitor and reads its text with
    screen_text. Everything written after the framebuffer console started,
    from the [fb] line on, also went to the screen, so the screen must show
    the end of that serial output, laid out as the console wraps and scrolls
    it, followed by `pending`: the start of a line not yet ended on serial
    (the shell's prompt, or nothing after a panic). The cursor must be right
    after it. Every character must be in its color (see line_colors).
    Returns a failure message or None, and the screen's rows for
    the log."""
    start = next((i for i, line in enumerate(captured) if FB_LINE.fullmatch(line)), None)
    if start is None:
        return "the boot log has no [fb] line, so the screen cannot be read", []
    geometry = FB_LINE.fullmatch(captured[start])
    width = int(geometry.group(1))
    columns, rows = int(geometry.group(2)), int(geometry.group(3))
    origin_x, origin_y = int(geometry.group(4)), int(geometry.group(5))

    dump = monitor.parent / "screen.ppm"
    monitor_command(monitor, f"screendump {dump}")
    image = screen_text.read_ppm(dump)
    font_c = REPO_ROOT / "drivers" / "video" / "font.c"
    screen = screen_text.read_screen(image, columns, rows, font_c, origin_x, origin_y)
    # The title bar: the OS's name at the left; the clock at the right once
    # the shell has started, nothing before.
    title_cells = (width - 2 * origin_x) // screen_text.CELL_WIDTH
    title = screen_text.read_cells(image, origin_x, TITLE_TOP, title_cells, font_c)
    clock = title[len(TITLE_LEFT):].strip()
    if not title.startswith(TITLE_LEFT + " "):
        return f"the title bar reads {title.rstrip()!r}, expected it to start {TITLE_LEFT!r}", []
    if any("[shell]" in line for line in captured):
        if not TITLE_CLOCK.fullmatch(clock):
            return f"the title bar's clock reads {clock!r}", []
    elif clock:
        return f"the title bar shows {clock!r} before the shell started", []
    shown = [row.rstrip() for row in screen.rows]
    if screen.problems:
        return "the screen does not look like console text: " + "; ".join(
            screen.problems[:5]), shown

    # (text, colors) for each screen row the serial output takes up.
    expected: list[tuple[str, list[tuple[int, int, int]]]] = []
    lines = captured[start:] + [pending]
    # Colors carry from line to line: each line's state at its start.
    state = ColorState()
    states = []
    for line in lines:
        states.append((state.color, state.bright, state.base))
        shown_with_colors(line, state)
    # After a clear, the screen holds only what was written after it.
    for index in range(len(lines) - 1, -1, -1):
        if CLEAR in lines[index]:
            lines = lines[index:]
            states = states[index:]
            break
    for line, (color, bright, base) in zip(lines, states):
        state = ColorState()
        state.color, state.bright, state.base = color, bright, base
        text, ansi = shown_with_colors(line, state)
        text = text.rstrip()
        colors = line_colors(text, ansi)
        rows_text = screen_text.wrap_lines([text], columns)
        # A row cut at a space ends in it on serial; the screen's are
        # compared without trailing spaces.
        expected.extend((row.rstrip(), colors[i * columns:(i + 1) * columns])
                        for i, row in enumerate(rows_text))
    # The mouse wheel moves the view 3 rows a notch.
    # PageUp moves the view back half a screen at a time, as far as the
    # scrollback goes; the cursor bar is not drawn while it is moved.
    oldest = min(max(len(expected) - rows, 0), SCROLLBACK_ROWS)
    back = 0
    for key in keys:
        step = {"pgup": rows // 2, "pgdn": -(rows // 2),
                "mouse_move 0 0 1": 3, "mouse_move 0 0 -1": -3}.get(key, 0)
        back = min(max(back + step, 0), oldest)
    visible = expected[max(len(expected) - rows - back, 0):len(expected) - back]
    cursor = (len(as_shown(pending)), len(visible) - 1) if back == 0 else None
    wanted = [text for text, _colors in visible]
    while wanted and wanted[-1] == "":
        wanted.pop()
    while shown and shown[-1] == "":
        shown.pop()
    if shown != wanted:
        for index, (got, want) in enumerate(zip(shown, wanted)):
            if got != want:
                return f"screen row {index} is {got!r}, serial says {want!r}", shown
        return f"the screen has {len(shown)} rows of text, serial says {len(wanted)}", shown
    if screen.cursor != cursor:
        return f"the cursor is at {screen.cursor}, expected at {cursor}", shown

    for index, (text, colors) in enumerate(visible):
        for column, (got, want) in enumerate(zip(screen.colors[index], colors)):
            if got is not None and got != want:
                return (f"screen row {index} ({text!r}) column {column} is drawn in "
                        f"{got}, expected {want}"), shown
    return None, shown


def typed_text(keys: tuple[str, ...]) -> str:
    """What a step's keys type (enough to pick steps by)."""
    names = {v: k for k, v in KEY_NAMES.items()}
    return "".join(names.get(key, key if len(key) == 1 else "") for key in keys
                   if isinstance(key, str) and key != "ret")


# The virtio case: the network steps of the disk and desktop parts.
VIRTIO_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    step for step in DISK_SESSION + DESKTOP_SESSION
    if typed_text(step[0]) in ("ping 10.0.2.2 2", f"host aureon.test {DNS_SERVER}",
                               f"wget {HTTP_URL}/hello.txt /tmp/hello.txt", "cat /tmp/hello.txt",
                               "ifconfig")
] + [
    # The wheel of a PS/2 mouse (this machine has no vmmouse) moves the view.
    ((ScreenCheck(PROMPT, ("mouse_move 0 0 1",) * 3 + ("mouse_move 0 0 -1",)), "ret")
     + keys_for("echo wheel") + ("ret",), [
        lit(PROMPT.rstrip()), lit(f"{PROMPT}echo wheel"), lit("wheel")]),
    # 200000 bytes: the receive ring goes round many times.
    (keys_for(f"wget {HTTP_URL}/big.bin /tmp") + ("ret",), [
        lit(f"{PROMPT}wget {HTTP_URL}/big.bin /tmp"),
        lit(f"connecting to {HTTP_URL[7:]}"),
        lit("HTTP 200, 200000 bytes saved to /tmp/big.bin")]),
    (keys_for("crc32 /tmp/big.bin") + ("ret",), [
        lit(f"{PROMPT}crc32 /tmp/big.bin"),
        lit(f"{zlib.crc32(HTTP_FILES['/big.bin']):08x}  200000  /tmp/big.bin")]),
    (keys_for("netstat") + ("ret",), [
        lit(f"{PROMPT}netstat"), lit("card             virtio-net"),
        r"frames received  [1-9][0-9]*"]),
]


SHUTDOWN_STEP = (keys_for("shutdown") + ("ret",), [
    lit(f"{PROMPT}shutdown"), lit("[power] powering off")])
# Windows in user space (desk).
# The applications of desk (user/apps).
APPS_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    # The applications: the calculator's keys; Files, a program opened from it, a
    # file in Notepad, changed and saved, changed and not saved, one deleted.
    (keys_for("calculator 1.5*3=") + ("ret",), [
        lit(f"{PROMPT}calculator 1.5*3="), lit("4.5")]),
    (keys_for("calculator 2+3*4-50%==") + ("ret",), [ # 20 - 10, and once more
        lit(f"{PROMPT}calculator 2+3*4-50%=="), lit("0")]),
    (keys_for("calculator 7/0=5+1=") + ("ret",), [
        lit(f"{PROMPT}calculator 7/0=5+1="), lit("6")]),
    (keys_for("files") + ("ret",), [
        lit(f"{PROMPT}files"), r"Files - /: needs a window: .*"]),
    (keys_for("mkdir /tmp/dk") + ("ret",), [lit(f"{PROMPT}mkdir /tmp/dk")]),
    (keys_for("echo old > /tmp/dk/b.txt") + ("ret",), [lit(f"{PROMPT}echo old > /tmp/dk/b.txt")]),
    (keys_for("cp /bin/hello /tmp/dk/a") + ("ret",), [lit(f"{PROMPT}cp /bin/hello /tmp/dk/a")]),
    (keys_for("cd /tmp/dk") + ("ret",), [lit(f"{PROMPT}cd /tmp/dk")]),
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "ctrl-k", FrontCheck("Calculator"), "meta_l-e",
      FrontCheck("Files - /tmp/dk"), "down", "ret",
      FrontCheck("a 4 ended - any key closes it"), "x",
      FrontCheck("Files - /tmp/dk"), "down", "ret", FrontCheck("b.txt - Notepad"))
     + keys_for("new ") + (FrontCheck("* b.txt - Notepad"), "ctrl-s",
      FrontCheck("b.txt - Notepad"), "z", FrontCheck("* b.txt - Notepad"),
      "alt-f4", "esc", "alt-f4", "tab", "ret",
      FrontCheck("Files - /tmp/dk"), "up", "delete", "ret", "alt-f4",
      FrontCheck("Calculator"), "alt-f4", FrontCheck("sh 1"), "ctrl-q"), [
        lit("desk: 5 programs were open")]),
    (keys_for("cat b.txt") + ("ret",), [lit(f"{PROMPT}cat b.txt"), lit("new old")]),
    (keys_for("cat a") + ("ret",), [lit(f"{PROMPT}cat a"), r".*(not found|no such).*"]),
    # Copy and paste: a file in Files; its text in Notepad, doubled, and one line
    # chosen with Shift and cut; the same text typed into a terminal. The menu of
    # the desktop, with the right button.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "meta_l-e", FrontCheck("Files - /tmp/dk"), "down", "ctrl-c", "ctrl-v",
      "ret", FrontCheck("copy of b.txt - Notepad"), "ctrl-a", "ctrl-c", "end", "ctrl-v",
      "ctrl-v", FrontCheck("* copy of b.txt - Notepad"), "shift-up", "ctrl-x", "ctrl-s",
      FrontCheck("copy of b.txt - Notepad"), "alt-f4", FrontCheck("Files - /tmp/dk"), "alt-f4",
      FrontCheck("sh 1")) + keys_for("wc b.txt > /tmp/n; echo ") + ("ctrl-v",)
     + keys_for("exit") + ("ret", FrontCheck("the desktop"))
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 100",) * 6
     + ("mouse_button 2", FrontCheck("a menu"), "mouse_button 0", "down", "ret",
        FrontCheck("sh 4"), "ctrl-q"), [lit("desk: 4 programs were open")]),
    (keys_for('cat "copy of b.txt"') + ("ret",), [
        lit(f'{PROMPT}cat "copy of b.txt"'), lit("new old"), lit("new old")]),
    # Sheets: a formula filled down two rows, added up, one cell taken back; the
    # file has the formulas, and Files opens it with Sheets.
    (keys_for("desk /bin/sheets") + ("ret",), [lit(f"{PROMPT}desk /bin/sheets")]),
    ((FrontCheck("Untitled - Sheets"),) + keys_for("2") + ("tab",) + keys_for("=A1*1.5")
     + ("ret", "home") + keys_for("4") + ("ret",) + keys_for("6") + ("ret", "up", "up", "up",
      "right", "ctrl-c", "shift-down", "shift-down", "ctrl-v", "ret")
     + keys_for("=SUM(B1:B3)") + ("ret",) + keys_for("x,y") + ("ret",) + keys_for("no")
     + ("ret", "ctrl-z", FrontCheck("* Untitled - Sheets"), "ctrl-s")
     + ("backspace",) * 20 + keys_for("/tmp/dk/s") + ("ret", FrontCheck("s.csv - Sheets"),
      "alt-f4", FrontCheck("the desktop"), "ctrl-q"), [lit("desk: 1 program was open")]),
    (keys_for("cat s.csv") + ("ret",), [
        lit(f"{PROMPT}cat s.csv"), lit("2,=A1*1.5"), lit("4,=A2*1.5"), lit("6,=A3*1.5"),
        lit(',=SUM(B1:B3)'), lit(',"x,y"')]),
    (keys_for("cd /") + ("ret",), [lit(f"{PROMPT}cd /")]),
    # Settings: light windows and the second theme with the mouse, seen at once
    # and kept for the next start. Task Manager: it ends a program of the
    # desktop, and not one that desk did not start (the kernel's shell). The
    # icons: one opened with the keys, one with a double click.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "ctrl-s", FrontCheck("Settings"), PixelCheck(900, 520, 0x161a2a),
      PixelCheck(600, 143, 0x34e6a0))
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 100",) * 4
     + ("mouse_move 100 87", "mouse_move 100 0", "mouse_move 61 0", "mouse_button 1",
        "mouse_button 0", PixelCheck(900, 520, 0xffffff), "mouse_move 33 -100",
        "mouse_move 0 -100", "mouse_button 1", "mouse_button 0",
        PixelCheck(600, 143, 0xff9a4a), "alt-f4",
        FrontCheck("sh 1"), "ctrl-q"), [lit("desk: 2 programs were open")]),
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), PixelCheck(600, 93, 0xff9a4a), "ctrl-s", FrontCheck("Settings"),
      PixelCheck(900, 520, 0xffffff))
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 100",) * 4
     + ("mouse_move 100 87", "mouse_move 100 0", "mouse_move 100 0", "mouse_move 71 0",
        "mouse_button 1", "mouse_button 0", PixelCheck(900, 520, 0x161a2a), "alt-f4",
        FrontCheck("sh 1"), "meta_l", FrontCheck("Start")) + keys_for("task")
     + ("ret", FrontCheck("Task Manager")) + ("up",) * 3 + ("delete", "ret",
        FrontCheck("Task Manager")) + ("down",) * 12 + ("up", "delete", "ret", "alt-f4",
        FrontCheck("the desktop"), "down", "ret", FrontCheck("Files - /"), "alt-f4",
        FrontCheck("the desktop"))
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 86 100",) + ("mouse_move 0 100",) * 2
     + mouse_double_click() + (FrontCheck("Untitled - Notepad"), "alt-f4",
        FrontCheck("the desktop"))
     # The panel with the time opens the calendar; the graphs have an icon too.
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 100",) + ("mouse_move 100 0",) * 10
     + ("mouse_button 1", "mouse_button 0", FrontCheck("Calendar"), "left", "home", "alt-f4",
        FrontCheck("the desktop"), "up", "up", "right", "ret", FrontCheck("Monitor"), "alt-f4",
        FrontCheck("the desktop"), "ctrl-q"), [lit("desk: 7 programs were open")]),
    (keys_for("cat /proc/battery") + ("ret",), [
        lit(f"{PROMPT}cat /proc/battery"), lit("62 charging")]),
    (keys_for("shutdown") + ("ret",), [
        lit(f"{PROMPT}shutdown"), lit("[power] powering off")]),
]

# The office programs of desk: the charts of Sheets, Writer and Slides.
OFFICE_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("mkdir /tmp/of") + ("ret",), [lit(f"{PROMPT}mkdir /tmp/of")]),
    (keys_for("cd /tmp/of") + ("ret",), [lit(f"{PROMPT}cd /tmp/of")]),
    # Sheets: a column and a line chart of the chosen cells, the second taken back; the
    # column of B2, twice as high as that of B1, and a click on the chart chooses it.
    (keys_for("desk /bin/sheets") + ("ret",), [lit(f"{PROMPT}desk /bin/sheets")]),
    ((FrontCheck("Untitled - Sheets"),) + keys_for("a") + ("tab",) + keys_for("10")
     + ("ret", "home") + keys_for("b") + ("tab",) + keys_for("20") + ("ret", "ctrl-a")
     + mouse_click_at(611, 115) + ("down", "ret", PixelCheck(690, 290, 0x338ced),
      PixelCheck(540, 290, 0x161a2a), "up", "ctrl-a") + mouse_click_at(611, 115)
     + ("down", "down", "ret", "ctrl-z", "home") + mouse_click_at(600, 420)
     + ("ctrl-c", "down", "down", "down", "ctrl-v", "ctrl-s")
     + ("backspace",) * 20 + keys_for("/tmp/of/z") + ("ret", FrontCheck("z.csv - Sheets"),
      "alt-f4", FrontCheck("the desktop"), "ctrl-q"), [lit("desk: 1 program was open")]),
    (keys_for("cat z.csv") + ("ret",), [
        lit(f"{PROMPT}cat z.csv"), lit("a,10,=CHART(A1:B2)"), lit("b,20"),
        lit(",,=CHART(A4:B5)")]),
    (keys_for("rm z.csv") + ("ret",), [lit(f"{PROMPT}rm z.csv")]),
    # Writer: a title and a list with the buttons, bold with the keys; a word made
    # italic with the mouse, that taken back and done again.
    (keys_for("desk /bin/writer") + ("ret",), [lit(f"{PROMPT}desk /bin/writer")]),
    ((FrontCheck("Untitled - Writer"),) + keys_for("plan") + mouse_click_at(527, 152)
     + ("ret",) + keys_for("we ") + ("ctrl-b",) + keys_for("do") + ("ctrl-b",) + keys_for(" it*")
     + ("ret",) + mouse_click_at(409, 152) + keys_for("one") + ("ret",) + keys_for("two")
     + ("shift-home",) + mouse_click_at(273, 152) + ("ctrl-z", "ctrl-y", "ctrl-s")
     + ("backspace",) * 20 + keys_for("/tmp/of/a") + ("ret", FrontCheck("a.md - Writer"),
      "alt-f4", FrontCheck("the desktop"), "ctrl-q"), [lit("desk: 1 program was open")]),
    (keys_for("cat a.md") + ("ret",), [
        lit(f"{PROMPT}cat a.md"), lit("# plan"), lit("we **do** it\\*"), lit("- one"),
        lit("- *two*")]),
    # Slides: two, the second moved up, shown to the end, and a third one deleted.
    (keys_for("desk /bin/slides") + ("ret",), [lit(f"{PROMPT}desk /bin/slides")]),
    ((FrontCheck("Untitled - Slides"),) + keys_for("one") + ("ret",) + keys_for("first")
     + ("ctrl-d",) + keys_for("two") + ("ret",) + keys_for("second") + mouse_click_at(693, 152)
     + ("ctrl-p", "right", "spc", "ctrl-d") + keys_for("three") + mouse_click_at(626, 152)
     + ("ctrl-s",) + ("backspace",) * 20 + keys_for("/tmp/of/t")
     + ("ret", FrontCheck("t.slides.md - Slides"), "alt-f4", FrontCheck("the desktop"), "ctrl-q"),
     [lit("desk: 1 program was open")]),
    (keys_for("cat t.slides.md") + ("ret",), [
        lit(f"{PROMPT}cat t.slides.md"), lit("# two"), lit("second"), lit("# one"), lit("first")]),
    (keys_for("grep three t.slides.md") + ("ret",), [
        lit(f"{PROMPT}grep three t.slides.md"), lit("grep: no matching lines")]),
    # Files opens each with its program.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "meta_l-e", FrontCheck("Files - /tmp/of"), "down", "ret",
      FrontCheck("a.md - Writer"), "alt-f4", FrontCheck("Files - /tmp/of"), "down", "ret",
      FrontCheck("t.slides.md - Slides"), "alt-f4", FrontCheck("Files - /tmp/of"), "alt-f4",
      FrontCheck("sh 1"), "ctrl-q"), [lit("desk: 4 programs were open")]),
    SHUTDOWN_STEP,
]

DESK_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    # Windows in user space: shells in terminals, the system's state; the
    # console is back when desk leaves.
    (keys_for("sandbox desk") + ("ret",), [
        lit(f"{PROMPT}sandbox desk"), lit("desk: the screen: not allowed")]),
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    # The line under its title, and its inside.
    ((FrontCheck("sh 1"), PixelCheck(600, 93, 0x34e6a0), PixelCheck(700, 440, 0x0c0c0c))
     + keys_for("echo from the window > /tmp/w") + ("ret", "ctrl-s",
      FrontCheck("Settings"), "alt-f4", FrontCheck("sh 1"), "ctrl-t",
      FrontCheck("sh 3"), "ctrl-n",
      FrontCheck("sh 1")) + keys_for("exit")
     + ("ret", FrontCheck("sh 3"), "ctrl-w",
        FrontCheck("the desktop"), "ctrl-q"), [
        lit("desk: 3 programs were open")]),
    (keys_for("cat /tmp/w") + ("ret",), [lit(f"{PROMPT}cat /tmp/w"), lit("from the window")]),
    # Ctrl+C in a terminal ends the program there, which reads no keys, and all that
    # is left of the line; not the shell, nor the one a second shell waits for.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"),) + keys_for("spin 99; echo no > /tmp/no") + ("ret",)
     + ("shift",) * 6 + ("ctrl-c",) + keys_for("echo $? > /tmp/w") + ("ret",) + keys_for("sh") + ("ret",)
     + keys_for("spin 99") + ("ret",) + ("shift",) * 6 + ("ctrl-c",)
     + keys_for("echo in $? >> /tmp/w; exit") + ("ret",)
     + keys_for("ls /tmp/no >> /tmp/w || echo out >> /tmp/w") + ("ret", "ctrl-c", "ctrl-q"),
     [lit("desk: 1 program was open")]),
    (keys_for("cat /tmp/w") + ("ret",), [
        lit(f"{PROMPT}cat /tmp/w"), lit("130"), lit("in 130"), lit("out")]),
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    # Ctrl+C is a key there. With no password any key opens the locked screen.
    ((FrontCheck("sh 1"), "ctrl-c", "meta_l-l", FrontCheck("the lock screen"), "x",
      FrontCheck("sh 1"), "meta_l-a", FrontCheck("the quick settings"), "esc",
      FrontCheck("sh 1"), "ctrl-q"), [lit("desk: 1 program was open")]),
    # A program that has the screen and reads no key: the second Ctrl+C ends it.
    (keys_for("fault hang") + ("ret",), [
        lit(f"{PROMPT}fault hang"), lit("fault: about to break the rules (hang)"),
        lit("fault: password: not allowed")]),
    (("ctrl-c", "ctrl-c"), [r"\**\^C"]),
    # Two programs draw in windows of their own, in memory each shares with
    # desk: keys and the mouse go to the one in front, and closing it leaves
    # the other. The pointer goes to the corner first: where it was is unknown.
    (keys_for("paint") + ("ret",), [
        lit(f"{PROMPT}paint"), r"paint: needs a window: .*"]),
    (keys_for("memtest shared") + ("ret",), [
        lit(f"{PROMPT}memtest shared"),
        *[r"\[process\] memtest: page fault at rip=0x[0-9a-f]{16}, address 0x0{15}8; "
          r"process ended"] * 8,
        lit("memtest: shared memory: seen by both, kept for the last, then freed")]),
    (keys_for("desk /bin/paint") + ("ret",), [lit(f"{PROMPT}desk /bin/paint")]),
    ((FrontCheck("paint 1"), PixelCheck(200, 130, 0xf4f4f0), "2", "f",
      PixelCheck(200, 130, 0xe04040), "ctrl-t",
      FrontCheck("paint 2"), "3", "f",
      PixelCheck(510, 320, 0x40a040), PixelCheck(200, 130, 0xe04040), "5")
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 100",) * 3
     + ("mouse_move 100 20", "mouse_move 10 0", "mouse_button 1", "mouse_move 60 0",
        "mouse_button 0", PixelCheck(440, 320, 0x3070e0), PixelCheck(440, 340, 0x40a040), "ctrl-w",
        FrontCheck("paint 1"), PixelCheck(440, 320, 0xe04040), "q",
        FrontCheck("the desktop"), "ctrl-q"), [
         lit("desk: 2 programs were open")]),
    # Started in a terminal, its picture covers the terminal until it ends, and
    # the shell goes on. A program that writes nonsense to its window, prints a
    # lot and hangs does not stop desk: another terminal works beside it.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"),) + keys_for("paint") + ("ret",
      PixelCheck(200, 130, 0xf4f4f0), "4", "f", PixelCheck(200, 130, 0xe0b020), "q",
      PixelCheck(730, 440, 0x0c0c0c)) + keys_for("echo after paint > /tmp/w1") + ("ret",)
     + keys_for("fault window") + ("ret", FrontCheck("sh 1"),
      "a 100", "mouse_move 5 5", "ctrl-t", FrontCheck("sh 2"))
     + keys_for("echo beside it > /tmp/w2") + ("ret", "ctrl-n",
      FrontCheck("sh 1"), "ctrl-w",
      FrontCheck("sh 2"), "ctrl-q"), [
         lit("desk: 2 programs were open")]),
    (keys_for("cat /tmp/w1 /tmp/w2") + ("ret",), [
        lit(f"{PROMPT}cat /tmp/w1 /tmp/w2"), lit("after paint"), lit("beside it")]),
    # Only the program in front has the screen and the keys, with what it
    # started; the screen is back when it ends, whoever had it.
    (keys_for("desk &") + ("ret",), [
        lit(f"{PROMPT}desk &"), r"\[[0-9]+\] desk started in the background",
        rf"({re.escape(PROMPT)})?desk: the screen: not allowed"]),
    (("ret",) + keys_for('sh -c "fault hang"') + ("ret",), [
        lit(f'{PROMPT}sh -c "fault hang"'), lit("fault: about to break the rules (hang)"),
        lit("fault: password: not allowed")]),
    (("ctrl-c", "ctrl-c"), [r"\**\^C"]),
    # Only what has the screen may turn the machine off.
    (keys_for("cat /proc/date") + ("ret",), [
        lit(f"{PROMPT}cat /proc/date"), r"20[0-9]{2}-[0-9]{2}-[0-9]{2} [0-9:]{8} [A-Z+0-9:-]+"]),
    (keys_for("fault power") + ("ret",), [
        lit(f"{PROMPT}fault power"), lit("fault: about to break the rules (power)"),
        lit("fault: power: not allowed")]),
    # Places: a half, a quarter, all of the screen, and back; Alt+Tab; the title's
    # buttons, the bar and an edge, with the mouse. What a window covers is read
    # from the pixels, a program's picture too.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "meta_l-right", PixelCheck(1000, 700, 0x0c0c0c), "ctrl-f",
      FrontCheck("Files - /"), "meta_l-left", "meta_l-up", PixelCheck(600, 360, 0x161a2a),
      "meta_l-up", PixelCheck(1000, 700, 0x161a2a), PixelCheck(1000, 797, 0x161a2a), "meta_l-down", "alt-tab",
      FrontCheck("sh 1")) + keys_for("paint")
     + ("ret", PixelCheck(1000, 740, 0xf4f4f0), "2", "f", PixelCheck(1000, 740, 0xe04040),
        "meta_l-up", "meta_l-up", PixelCheck(100, 740, 0xe04040))
     # The button that restores it, then its right edge 100 pixels on.
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 0",) * 12
     + ("mouse_move 34 50", "mouse_button 1", "mouse_button 0", PixelCheck(200, 420, 0xe04040),
        PixelCheck(980, 520, 0x161a2a))
     + ("mouse_move -100 0",) * 3 + ("mouse_move -9 100", "mouse_move 0 84", "mouse_button 1",
        "mouse_move 100 0", "mouse_button 0", PixelCheck(1000, 250, 0xe04040), "q")
     # Its button on the bar minimizes it.
     + ("mouse_move -100 0",) * 8 + ("mouse_move -62 -100", "mouse_move 0 -100")
     + ("mouse_move 0 -17", "mouse_button 1", "mouse_button 0", FrontCheck("Files - /"),
        "meta_l-d", FrontCheck("the desktop"), "alt-tab", FrontCheck("Files - /"), "alt-f4",
        FrontCheck("the desktop"), "meta_l-d", FrontCheck("sh 1"), "alt-f4",
        FrontCheck("the desktop"), "ctrl-q"), [
         lit("desk: 2 programs were open")]),
    # Start: a program found by its name, a window brought back from the bar, and
    # the machine turned off with the mouse.
    (keys_for("desk") + ("ret",), [lit(f"{PROMPT}desk")]),
    ((FrontCheck("sh 1"), "meta_l", FrontCheck("Start"), "esc", FrontCheck("sh 1"), "meta_l",
      FrontCheck("Start"), "p", "a", "ret", FrontCheck("paint 2"))
     + ("mouse_move -120 -120",) * 12 + ("mouse_move 100 17",)
     + ("mouse_move 63 0", "mouse_button 1", "mouse_button 0", FrontCheck("sh 1"), "meta_l",
        FrontCheck("Start")) + ("mouse_move 100 100",) * 3 + ("mouse_move 59 100", "mouse_move 0 65")
     + ("mouse_button 1", "mouse_button 0", "mouse_move -63 -100", "mouse_move 0 -30",
        "mouse_button 1"), [lit("[power] powering off")]),  # QEMU is gone before a release
]
INSTALL_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("format disk") + ("ret",), [
        lit(f"{PROMPT}format disk"), lit("formatting the disk as FAT32..."),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    (keys_for("install") + ("ret",), [
        lit(f"{PROMPT}install"), lit("installing AUREON OS on the disk..."),
        r"  /disk/boot/aureon-kernel\.elf \([1-9][0-9]* bytes\)",
        r"  /disk/EFI/BOOT/BOOTX64\.EFI \([1-9][0-9]* bytes\)",
        r"  /disk/boot/limine/limine\.conf \([1-9][0-9]* bytes\)",
        lit("installed: the disk now starts AUREON OS by itself (UEFI)")]),
    SHUTDOWN_STEP,
]
NOT_EMPTY = [
    lit(f"{PROMPT}format disk"),
    lit("format: the disk (64 MiB) is not empty, and ALL that is on it would be lost."),
    lit("format: to erase it anyway, type 'format disk erase'")]
INSTALLED_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("ls /disk/boot") + ("ret",), [
        lit(f"{PROMPT}ls /disk/boot"), r"aureon-kernel\.elf +[1-9][0-9]* bytes", lit("limine/")]),
    (keys_for("checkfs") + ("ret",), [
        lit(f"{PROMPT}checkfs"), lit("checking /disk..."), lit("no problems found")]),
    # A disk with something on it is only erased when told so twice.
    (keys_for("format disk") + ("ret",), NOT_EMPTY),
    (keys_for("checkfs") + ("ret",), [
        lit(f"{PROMPT}checkfs"), lit("checking /disk..."), lit("no problems found")]),
    (keys_for("format disk erase new") + ("ret",), [
        lit(f"{PROMPT}format disk erase new"), lit("formatting the disk as FAT32..."),
        r'\[fs\] /disk: FAT32 volume "(NEW|new)", 6[0-3] MiB, 6[0-3] MiB free']),
    SHUTDOWN_STEP,
]
SMP_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("sleep 1") + ("ret",), [lit(f"{PROMPT}sleep 1")]),
    (keys_for('sh -c "echo four cpus | wc"') + ("ret",), [
        lit(f'{PROMPT}sh -c "echo four cpus | wc"'), r"^ +1 +2 +10$"]),
    # Four programs at once (busy, with a system call per loop), then
    # memtest alone: no page was lost while they ran on every CPU.
    (keys_for(f'sh -c "{SMP_BUSY}; wait"') + ("ret",), [
        # Past 4 CPUs the spins print '*' (the line has no room for
        # "> /dev/null"): one that starts early lands before a job id, which
        # sh writes whole.
        lit(f'{PROMPT}sh -c "{SMP_BUSY}; wait"'), *[r"^\**\[[0-9]+\]$" for _ in range(SMP_BUSY_COUNT)]]),
    # Nine programs made and ended at once on every CPU: three spawn a
    # spawn that runs hello.
    (keys_for(f'sh -c "{SMP_SPAWNS}; wait"') + ("ret",), [
        lit(f'{PROMPT}sh -c "{SMP_SPAWNS}; wait"'), *[r"^\[[0-9]+\]$" for _ in range(3)]]),
    (keys_for("fault many") + ("ret",), [
        lit(f"{PROMPT}fault many"), lit("fault: 40 programs at once, 40 ended as they should")]),
    (keys_for("memtest") + ("ret",), [
        lit(f"{PROMPT}memtest"),
        lit("memtest: 20 rounds of 8 MiB zeroed, kept and freed; no page lost; 16 regions")]),
    (keys_for("grep cpu /proc/cpuinfo") + ("ret",), [
        lit(f"{PROMPT}grep cpu /proc/cpuinfo"),
        r"^cpu 0: +[0-9]+ thread switches, [0-9]+ system calls from programs$",
        # Every CPU switched threads; each ran programs' system calls when
        # there was a busy program for every CPU (not on 16 CPUs, 8 programs).
        *[rf"^cpu {i}: +[1-9][0-9]* thread switches, "
          rf"{'[1-9][0-9]*' if SMP_BUSY_COUNT == SMP_CPUS else '[0-9]+'} system calls from programs$"
          for i in range(1, SMP_CPUS)]]),
    SHUTDOWN_STEP,
]
FALLBACK_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("sleep 1") + ("ret",), [lit(f"{PROMPT}sleep 1")]),
    (keys_for("uptime") + ("ret",), [
        lit(f"{PROMPT}uptime"), r"up [0-9]+\.[0-9]{2} s \([1-9][0-9]* timer ticks\)"]),
    # A 4-second DHCP lease: more than one passes, and the address stays.
    (keys_for("sleep 5") + ("ret",), [lit(f"{PROMPT}sleep 5")]),
    (keys_for("ifconfig") + ("ret",), [
        lit(f"{PROMPT}ifconfig"),
        lit("      address 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3"),
        r"      DHCP lease: [1-4] s left, renewed [1-9][0-9]* times?"]),
    SHUTDOWN_STEP,
]


# A disk that fails one read, one write and one flush (disk_errors.conf):
# the driver restarts the port and tries each again, and nothing is lost.
DISKERROR_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("format disk") + ("ret",), [
        lit(f"{PROMPT}format disk"),
        lit("formatting the disk as FAT32..."),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    (keys_for("cp readme.txt /disk/copy.txt") + ("ret",), [
        lit(f"{PROMPT}cp readme.txt /disk/copy.txt")]),
    (keys_for("mount") + ("ret",), [
        lit(f"{PROMPT}mount"),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    (keys_for("cat /disk/copy.txt") + ("ret",), [
        lit(f"{PROMPT}cat /disk/copy.txt"),
        lit("Welcome to AUREON OS."),
        lit("This filesystem lives in memory: what you write is gone after a reboot."),
        lit("Try: ls, cd, mkdir, edit, cat, rm. Type 'help' for every command.")]),
    (keys_for("disk") + ("ret",), [
        lit(f"{PROMPT}disk"),
        lit('"QEMU HARDDISK" on AHCI port 0: 131072 sectors of 512 bytes, 64 MiB'),
        r"[1-9][0-9]* interrupts, 3 failed commands"]),
    SHUTDOWN_STEP,
]


# An NVMe disk: the installation written to it, read back after mounting it
# afresh, and checked.
NVME_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    *INSTALL_SESSION[:-1],
    (keys_for("mount") + ("ret",), [
        lit(f"{PROMPT}mount"),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, [56][0-9] MiB free']),
    (keys_for("cp /bin/worm /disk/worm") + ("ret",), [lit(f"{PROMPT}cp /bin/worm /disk/worm")]),
    (keys_for("/disk/worm") + ("ret", "q"), [
        lit(f"{PROMPT}/disk/worm"), lit("worm: quit, score 0")]),
    (keys_for("checkfs") + ("ret",), [
        lit(f"{PROMPT}checkfs"), lit("checking /disk..."), lit("no problems found")]),
    (keys_for("disk") + ("ret",), [
        lit(f"{PROMPT}disk"),
        lit('nvme0: "QEMU NVMe Ctrl", 131072 sectors of 512 bytes, 64 MiB')]),
    SHUTDOWN_STEP,
]


# Every device behind the IOMMU: the disk and the network still work.
IOMMU_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    *INSTALL_SESSION[:-1],
    (keys_for("checkfs") + ("ret",), [
        lit(f"{PROMPT}checkfs"), lit("checking /disk..."), lit("no problems found")]),
    (keys_for("ping 10.0.2.2 2") + ("ret",), [
        lit(f"{PROMPT}ping 10.0.2.2 2"),
        r"reply from 10\.0\.2\.2: seq=2 .*"]),
    SHUTDOWN_STEP,
]


# The keyboard and the mouse on USB, and no PS/2 controller at all: typing with
# Shift, a held key, Ctrl+C, the mouse in the desktop, then the keyboard
# unplugged with a key down and another plugged in.
USB_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("echo ") + ("shift-u", "shift-s", "shift-b", "shift-1", "ret"), [
        lit(f"{PROMPT}echo USB!"), lit("USB!")]),
    (keys_for("echo ") + ("a 900", "ret"), [
        rf"{re.escape(PROMPT)}echo a{{5,40}}", r"a{5,40}"]),
    (keys_for("pci") + ("ret",), [
        lit(f"{PROMPT}pci"), lit("00:05.0 1b36:000d USB controller (xhci)")]),
    (keys_for("spin 1000") + ("ret", "ctrl-c"), [lit(f"{PROMPT}spin 1000"), r"\**\^C"]),
    (keys_for("desktop") + ("ret",), [
        lit(f"{PROMPT}desktop"),
        lit("[desktop] mouse: click selects, double-click opens")]),
    (("down", "ret"), [lit("[desktop] Files: /")]),
    (("mouse_move 0 -105", "mouse_move 0 -105") + mouse_double_click(),
     [lit("[desktop] Files: /bin")]),
    (("esc", "esc", "device_del kbd0"), [r".*\[usb\] port 5: unplugged"]),
    (("device_add usb-kbd,id=kbd1,port=3",), [r".*\[usb\] port [0-9]+: keyboard"]),
    (keys_for("echo back") + ("ret",), [r"(aureon> )?echo back", lit("back")]),
    SHUTDOWN_STEP,
]


# User accounts: root makes alice and becomes her; she is kept from root's
# files, by the shell's commands, by programs and on the disk under any
# spelling, and from root's commands. Her program and alias end with her
# session. Then, from the same disk, the machine asks who is there.
ALICE = f"alice@{PROMPT}"
ROOT_PASSWORD, ALICE_PASSWORD = "r00t pw", "wonder"


def type_line(text: str) -> tuple[str, ...]:
    return keys_for(text) + ("ret",)


def refused(prompt: str, line: str, answer: str) -> tuple[tuple[str, ...], list[str]]:
    return (type_line(line), [lit(prompt + line), lit(answer)])


USERS_SETUP: list[tuple[tuple[str, ...], list[str]]] = [
    (type_line("format disk"), [
        lit(f"{PROMPT}format disk"),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
    refused(PROMPT, "logout", "logout: there are no accounts; give root a password first: passwd"),
    refused(PROMPT, "adduser alice", "adduser: give root a password first: passwd"),
    (type_line("passwd") + type_line(ROOT_PASSWORD) + type_line("other"), [
        lit("passwd: not the same twice; nothing changed")]),
    (type_line("passwd") + type_line(ROOT_PASSWORD) * 2, [lit("passwd: new password for root")]),
    (type_line("adduser alice") + type_line(ALICE_PASSWORD) * 2, [lit("adduser: added alice")]),
    (type_line("adduser bob") + type_line("b") * 2, [lit("adduser: added bob")]),
    (type_line("write /tmp/mine secret"), [lit(f"{PROMPT}write /tmp/mine secret")]),
    (type_line("chmod 600 /tmp/mine"), [lit(f"{PROMPT}chmod 600 /tmp/mine")]),
    (type_line("ls -l /tmp"), [
        lit(f"{PROMPT}ls -l /tmp"), r"-rw-------  root +7  mine"]),
    (type_line("ls -l /disk"), [
        lit(f"{PROMPT}ls -l /disk"), r"drwx------  root +0  etc/"]),
]
# The machine reports a failure while a program runs: the kernel stops, and
# does not end the program for it and go on.
NMI_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (keys_for("fault loop") + ("ret",), [
        lit(f"{PROMPT}fault loop"), lit("fault: about to break the rules (loop)")]),
    (("nmi",), [lit("[exception] NMI Non-Maskable Interrupt (vector 0x02)"),
                r"\[exception\] rip=.* cs=0x0000000000000023 .*",  # in the program
                lit("[panic] KERNEL PANIC: unhandled CPU exception"),
                lit("[panic] system halted")]),
]
USERS_REFUSED_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    *USERS_SETUP,
    (type_line("login alice"), [lit(f"{PROMPT}login alice")]),
    refused(ALICE, "cat /tmp/mine", "cat: /tmp/mine: not allowed"),
    refused(ALICE, "append /tmp/mine x", "append: /tmp/mine: not allowed"),
    refused(ALICE, "rm /tmp/mine", "rm: /tmp/mine: not allowed"),
    refused(ALICE, "chmod 666 /tmp/mine", "chmod: /tmp/mine: not allowed"),
    refused(ALICE, "chown alice /tmp/mine", "chown: only root may do that"),
    refused(ALICE, "write /readme.txt x", "write: /readme.txt: not allowed"),
    refused(ALICE, "rm /bin/sh", "rm: /bin/sh: not allowed"),
    refused(ALICE, "mkdir /home/bob", "mkdir: /home/bob: not allowed"),
    refused(ALICE, "cat /disk/etc/accounts", "cat: /disk/etc/accounts: not allowed"),
    refused(ALICE, "cat /disk/ETC/Accounts", "cat: /disk/ETC/Accounts: not allowed"),
    refused(ALICE, "write /disk/x y", "write: /disk/x: not allowed"),
    refused(ALICE, "mkdir /disk/home/bob", "mkdir: /disk/home/bob: not allowed"),
    refused(ALICE, "chmod 755 .", "chmod: .: permissions are fixed here"),
    refused(ALICE, "format disk", "format: only root may do that"),
    refused(ALICE, "umount", "umount: only root may do that"),
    refused(ALICE, "adduser eve", "adduser: only root may do that"),
    refused(ALICE, "passwd root", "passwd: only root may change the password of root"),
    refused(ALICE, "kill 27", "kill: no thread 27 to end (not the shell)"),
    # Programs are held to the same, through the system calls.
    refused(ALICE, 'sh -c "whoami"', "alice"),
    refused(ALICE, 'sh -c "cat /tmp/mine"', "cat: /tmp/mine: not allowed"),
    refused(ALICE, 'sh -c "rm /tmp/mine"', "rm: /tmp/mine: not allowed"),
    refused(ALICE, 'sh -c "cp /bin/sh /bin/ls"', "cp: /bin/ls: not allowed"),
    refused(ALICE, 'sh -c "chmod 666 /tmp/mine"', "chmod: /tmp/mine: not allowed"),
    refused(ALICE, 'sh -c "ls /disk/etc"', "ls: /disk/etc: not allowed"),
    (type_line("shutdown"), [lit(f"{ALICE}shutdown"), *SHUTDOWN_STEP[1][1:]]),
]
USERS_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    *USERS_SETUP,
    (type_line("login alice"), [lit(f"{PROMPT}login alice")]),
    (type_line("whoami"), [lit(f"{ALICE}whoami"), lit("alice")]),
    (type_line("pwd"), [lit(f"{ALICE}pwd"), lit("/disk/home/alice")]),
    # Her locked screen: a wrong password leaves it so, and Ctrl+C does not end
    # desk, even while the password is looked at.
    (type_line("desk"), [lit(f"{ALICE}desk")]),
    ((FrontCheck("sh 1"), "meta_l-l", FrontCheck("the lock screen")) + type_line("wrong")
     + ("ctrl-c",) * 4 + ("esc",) * 25 + (FrontCheck("the lock screen"),)
     + type_line(ALICE_PASSWORD) + (FrontCheck("sh 1"), "ctrl-q"), [
        lit("desk: 1 program was open")]),
    # What is hers works: files at home and in /tmp, pipes, notes.
    (type_line("note remember"), [lit(f"{ALICE}note remember"), lit("remember")]),
    (type_line("write /tmp/hers a b"), [lit(f"{ALICE}write /tmp/hers a b")]),
    (type_line("cat /tmp/hers | wc"), [
        lit(f"{ALICE}cat /tmp/hers | wc"), r" +1 +2 +4 /run/alice/\.pipe0"]),
    (type_line("ls -l /tmp/hers"), [
        lit(f"{ALICE}ls -l /tmp/hers"), r"-rw-r--r--  alice +4  hers"]),
    (type_line("alias whoarethey echo stolen"), [lit(f"{ALICE}alias whoarethey echo stolen")]),
    # Her share of the machine is limited, and hers again afterwards.
    (type_line("memtest share"), [
        r"\[process\] memtest: page fault .*",
        lit("memtest: 15 of 26 files with a gap of 1 MiB written"),
        r"memtest: 2 of 3 programs held 30 MiB, 15 of 24 started, 1[45] of 26 files .*"]),
    (type_line("memtest disk"), [
        lit(f"{ALICE}memtest disk"),
        lit("memtest: the disk is shared: a second file of 16 MiB was refused")]),
    (type_line("memtest"), [lit(f"{ALICE}memtest"), r"memtest: 20 rounds of 8 MiB .*"]),
    # A kernel job, and a program whose parent is gone.
    (type_line("primes 999999999 &"), [r"\[[0-9]+\] primes started in the background"]),
    (type_line('sh -c "spin 1000 > /dev/null &"'), [r"^\[[0-9]+\]$"]),
    (type_line("ps | grep spin"), [r" *[0-9]+ .*spin"]),
    (type_line("ps | grep primes"), [r" *[0-9]+ .*primes"]),
    # Her script's last line runs as her, not as whoever logs in next.
    (type_line("write s login"), [lit(f"{ALICE}write s login")]),
    (type_line("append s write /readme.txt x"), [lit(f"{ALICE}append s write /readme.txt x")]),
    (type_line("run s"), [lit(f"{ALICE}run s"), lit("write: /readme.txt: not allowed")]),
    (type_line("root") + type_line("wrong"), [lit("login: wrong name or password")]),
    (type_line("nobody") + type_line(ROOT_PASSWORD), [lit("login: wrong name or password")]),
    (type_line("root") + type_line(ROOT_PASSWORD) + type_line("whoami"), [
        lit(f"{PROMPT}whoami"), lit("root")]),
    refused(PROMPT, "whoarethey", "unknown command: whoarethey (type 'help' for a list)"),
    (type_line("ps > /tmp/ps"), [lit(f"{PROMPT}ps > /tmp/ps")]),
    refused(PROMPT, "grep primes /tmp/ps", "grep: no matching lines"),
    refused(PROMPT, "grep spin /tmp/ps", "grep: no matching lines"),
    (type_line("cat /disk/home/alice/notes.txt"), [
        lit(f"{PROMPT}cat /disk/home/alice/notes.txt"), lit("remember")]),
    (type_line("memtest share"), [ # root's is not limited
        lit("memtest: 26 of 26 files with a gap of 1 MiB written"),
        r"memtest: 3 of 3 programs held 30 MiB, 24 of 24 started, 26 of 26 files .*"]),
    (type_line("deluser bob"), [r"deluser: removed; .*: bob"]),
    SHUTDOWN_STEP,
]
USERS_AGAIN_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (type_line("bob") + type_line("b"), [lit("login: wrong name or password")]),
    (type_line("alice") + type_line(ALICE_PASSWORD) + type_line("cat notes.txt"), [
        lit(f"{ALICE}cat notes.txt"), lit("remember")]),
    (type_line("passwd") + type_line("no"), [lit("passwd: wrong password")]),
    (type_line("passwd") + type_line(ALICE_PASSWORD) + type_line("new") * 2, [
        lit("passwd: new password for alice")]),
    (type_line("logout") + type_line("alice") + type_line(ALICE_PASSWORD), [
        lit("login: wrong name or password")]),
    (type_line("alice") + type_line("new") + type_line("whoami"), [
        lit(f"{ALICE}whoami"), lit("alice")]),
    (type_line("shutdown"), [lit(f"{ALICE}shutdown"), *SHUTDOWN_STEP[1][1:]]),
]

# An ext2 disk from mke2fs, written by the shell, by programs and as another
# user, whose files are kept from each other by the disk's own bits.
EXT2_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    refused(PROMPT, "cat /disk/hello.txt", "hello ext2"),
    (type_line("/bin/ls /disk"), [lit(f"{PROMPT}/bin/ls /disk"), r"z{200}"]),
    refused(PROMPT, "install",
            "install: no FAT disk at /disk (type 'format disk' to make one)"),
    (type_line("mkdir /disk/d"), [lit(f"{PROMPT}mkdir /disk/d")]),
    (type_line("cp /bin/sh /disk/d/sh"), [lit(f"{PROMPT}cp /bin/sh /disk/d/sh")]),
    refused(PROMPT, '/disk/d/sh -c "echo from ext2 > /disk/d/x; cat /disk/d/x"', "from ext2"),
    (type_line("append /disk/d/x more"), [lit(f"{PROMPT}append /disk/d/x more")]),
    (type_line("cat /disk/d/x"), [
        lit(f"{PROMPT}cat /disk/d/x"), lit("from ext2"), lit("more")]),
    refused(PROMPT, "filetest disk",
            "filetest: on the disk, a removed file is never the next one of its name"),
    refused(PROMPT, "rm /disk/d", "rm: /disk/d: directory not empty"),
    (type_line("write /disk/hello.txt changed"), [
        lit(f"{PROMPT}write /disk/hello.txt changed")]),
    (type_line("chmod 600 /disk/hello.txt"), [lit(f"{PROMPT}chmod 600 /disk/hello.txt")]),
    (type_line("passwd") + type_line(ROOT_PASSWORD) * 2, [lit("passwd: new password for root")]),
    (type_line("adduser alice") + type_line(ALICE_PASSWORD) * 2, [lit("adduser: added alice")]),
    (type_line("ls -l /disk/etc"), [
        lit(f"{PROMPT}ls -l /disk/etc"), r"-rw-------  root +[0-9]+  accounts"]),
    (type_line("login alice"), [lit(f"{PROMPT}login alice")]),
    refused(ALICE, "pwd", "/disk/home/alice"),
    refused(ALICE, "cat /disk/etc/accounts", "cat: /disk/etc/accounts: not allowed"),
    refused(ALICE, "cat /disk/hello.txt", "cat: /disk/hello.txt: not allowed"),
    refused(ALICE, "rm /disk/hello.txt", "rm: /disk/hello.txt: not allowed"),
    refused(ALICE, "chmod 666 /disk/hello.txt", "chmod: /disk/hello.txt: not allowed"),
    refused(ALICE, "write /disk/x y", "write: /disk/x: not allowed"),
    (type_line("write mine text"), [lit(f"{ALICE}write mine text")]),
    (type_line("chmod 640 mine"), [lit(f"{ALICE}chmod 640 mine")]),
    (type_line("ls -l"), [lit(f"{ALICE}ls -l"), r"-rw-r-----  alice +5  mine"]),
    (type_line("ls -l /disk/home"), [
        lit(f"{ALICE}ls -l /disk/home"), r"drwx------  alice +[0-9]+  alice/"]),
    # Half of 64 MiB is all a user gets, whatever is free.
    (type_line("memtest fill"), [
        lit(f"{ALICE}memtest fill"),
        r"memtest: the disk took 3[01] MiB, and more when they were gone"]),
    (type_line("shutdown"), [lit(f"{ALICE}shutdown"), *SHUTDOWN_STEP[1][1:]]),
]
# The same disk, as after a change cut short: read only, but the accounts on
# it still count.
EXT2_MARKED_SESSION: list[tuple[tuple[str, ...], list[str]]] = [
    (type_line("root") + type_line("wrong"), [lit("login: wrong name or password")]),
    (type_line("root") + type_line(ROOT_PASSWORD) + type_line("cat /disk/home/alice/mine"), [
        lit(f"{PROMPT}cat /disk/home/alice/mine"), lit("text")]),
    refused(PROMPT, "write /disk/x y", "write: /disk/x: read-only"),
    refused(PROMPT, "rm /disk/d/x", "rm: /disk/d/x: read-only"),
    (type_line("format disk"), NOT_EMPTY),
    SHUTDOWN_STEP,
]


def session_for(case: str) -> list[tuple[tuple[str, ...], list[str]]]:
    return {"virtio": VIRTIO_SESSION, "install": INSTALL_SESSION,
            "installed": INSTALLED_SESSION, "fallback": FALLBACK_SESSION,
            "smp": SMP_SESSION, "diskerror": DISKERROR_SESSION, "nvme": NVME_SESSION,
            "iommu": IOMMU_SESSION, "iommu-nvme": NVME_SESSION, "usb": USB_SESSION,
            "users": USERS_SESSION, "users-refused": USERS_REFUSED_SESSION,
            "users-again": USERS_AGAIN_SESSION, "nmi": NMI_SESSION, "ext2": EXT2_SESSION,
            "ext2-marked": EXT2_MARKED_SESSION,
            "desk": DESK_SESSION, "apps": APPS_SESSION,
            "office": OFFICE_SESSION, **PARTS}[case]


def cpus_for(case: str) -> int:
    """The virtual CPUs QEMU gives `case`."""
    return SMP_CPUS if case == "smp" else 2 if case == "lock-deadlock" else 1


def expected_lines(case: str) -> list[str]:
    """Patterns, in order, that the serial output must match for `case`."""
    name = read_define(VERSION_HEADER, "AUREON_NAME")
    version = read_define(VERSION_HEADER, "AUREON_VERSION_STRING")
    cmdline = (f"selftest={case}" if case in SELFTEST_CASES else
               FALLBACK_CMDLINE if case == "fallback" else
               os.environ.get("AUREON_CMDLINE", "") if case == "smp" else "")
    common = [
        lit(f"{name} {version}"),
        lit("[boot] Limine base revision 6 accepted"),
        lit(f'[boot] command line: "{cmdline}"'),
        lit("[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10"),
        lit("[tss] loaded: tr=0x28 type=busy"),
        lit("[idt] loaded: 32 exception gates, 23 IRQ gates, limit=0x0fff"),
        lit("[pic] IRQ 0-15 remapped to vectors 0x20-0x2f, all masked"),
        lit("[idt] self-test: int3 handled, execution resumed, registers preserved"),
        rf"\[boot\] HHDM offset {HEX64}",
        # The region list depends on the firmware; the summary must exist and
        # report some usable memory (the kernel panics on none).
        r"\[memmap\] [1-9][0-9]* regions, usable [1-9][0-9]* KiB",
        # Sizes depend on the firmware's map. The bitmap is never at page 0.
        rf"\[pmm\] tracking [1-9][0-9]* pages, bitmap [1-9][0-9]* KiB at (?!0x0{{16}}){HEX64}, "
        r"free [1-9][0-9]* KiB",
        lit("[pmm] self-test: 2 pages allocated, written, verified and freed"),
        rf"\[vmm\] switched to kernel page tables, cr3={HEX64}",
        # QEMU's CPU model supports NX, so it must be in use.
        r"\[vmm\] kernel image [1-9][0-9]* KiB mapped W\^X, HHDM [1-9][0-9]* pages, "
        r"[1-9][0-9]* page tables, NX on",
        lit("[vmm] self-test: CR3 in use, sections W^X, page mapped, written, read back and "
            "unmapped"),
        # The first allocation in the area sits right above one guard page.
        lit("[vmm] allocator self-test: 3 pages at 0xffffd00000001000 zeroed, guarded, "
            "written, freed and reused"),
        # Kernel stack slots 1-3, 16 KiB each above a guard page.
        lit("[cpu] SMEP on: ring 0 cannot run code in user pages"),
        lit("[cpu] SMAP on: ring 0 reaches user pages only through usercopy"),
        lit("[cpu] UMIP on: programs cannot read where the kernel's tables are"),
        lit("[cpu] FPU and SSE on for programs: saved and restored at every thread switch"),
        lit("[tss] IST stacks moved to guarded mappings: 0xffffe00000025000 "
            "0xffffe00000045000 0xffffe00000065000"),
        # The 100000-byte block needs a second chunk, freed again; one 64 KiB
        # chunk stays.
        lit("[heap] self-test: blocks of 24 to 100000 bytes written, checked and freed, "
            "large chunk returned, 64 KiB kept"),
        # The firmware picks the resolution; the cells are 12x18 pixels.
        r"\[fb\] [1-9][0-9]*x[1-9][0-9]*, 32 bpp: text console of [1-9][0-9]*x[1-9][0-9]* "
        r"cells, 12x18 pixels each, at \(12, 36\)",
        lit("[vmm] running on the kernel stack 0xffffe00000001000-0xffffe00000011000, "
            "guard page below"),
        # The LAPIC's registers are at the architectural default address;
        # it is mapped in the MMIO area, after the framebuffer.
        rf"\[lapic\] registers at 0x00000000fee00000 mapped at 0xffffd8[0-9a-f]{{10}}, "
        r"virtual wire mode: LINT0 ExtINT, LINT1 NMI",
        # The other CPUs leave the bootloader's memory before it is reclaimed.
        lit(f"[smp] {cpus_for(case)} CPUs online (LAPIC ids "
            f"{' '.join(map(str, range(cpus_for(case))))}); the others idle until given work"
            if cpus_for(case) > 1 else "[smp] 1 CPU: the bootloader reported no others"),
        # Limine always leaves some reclaimable memory (at least its page
        # tables), so something must be reclaimed.
        r"\[pmm\] reclaimed [1-9][0-9]* KiB of bootloader memory from [1-9][0-9]* regions, "
        r"free [1-9][0-9]* KiB",
        # 1193182 Hz / 100 = 11931.82, rounded to 11932; 11932 / 1193182 s.
        lit("[pit] channel 0 at 100 Hz: divisor 11932, tick 10000151 ns, IRQ 0 unmasked"),
        lit("[pit] self-test: 10 ticks received with interrupts enabled"),
        r"\[sched\] self-test: 2 threads ran, slept, were preempted and exited; [0-9]+ "
        r"switches; a thread killed holding a mutex ended when it let go; killed "
        r"threads freed their heap memory",
        lit("[pipe] self-test: 12288 bytes through a 4096-byte pipe in order; the end "
            "seen when the writer left; a write with no reader failed"),
        lit("[random] ChaCha20, seeded and reseeded from RDRAND"),
        r"\[kbd\] not available: .*" if case == "usb" else
        lit("[kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout"),
        # QEMU's q35 machine: the chipset's host bridge, ISA (LPC) bridge,
        # SATA and SMBus controllers, the standard VGA and the e1000e NIC.
        lit(f"[pci] {6 + case.endswith('nvme') + case.startswith(('iommu', 'usb'))} functions found"),
        lit("[pci]   00:00.0 8086:29c0 host bridge"),
        lit("[pci]   00:01.0 1234:1111 VGA controller"),
        lit("[pci]   00:02.0 1af4:1000 Ethernet controller" if case == "virtio"
            else "[pci]   00:02.0 8086:10d3 Ethernet controller"),
        *([lit("[pci]   00:03.0 1b36:0010 NVMe controller")] if case.endswith("nvme") else []),
        *([lit("[pci]   00:04.0 1234:11e8 unknown device")] if case.startswith("iommu") else []),
        *([lit("[pci]   00:05.0 1b36:000d USB controller")] if case == "usb" else []),
        lit("[pci]   00:1f.0 8086:2918 ISA bridge"),
        lit("[pci]   00:1f.2 8086:2922 SATA controller"),
        lit("[pci]   00:1f.3 8086:2930 SMBus controller"),
        *([r"\[iommu\] VT-d on: devices reach only the memory their drivers give them "
           r"\([34][98]-bit addresses, 0 ranges reserved by firmware\)"]
          if case.startswith("iommu") else []),
    ]
    if case in PARTS or case == "virtio":
        lines = [
            *common,
            # The empty disk the test attaches, on the AHCI controller.
            lit('[ahci] port 0: "QEMU HARDDISK", 64 MiB'),
            lit("[block] ahci0: the AHCI disk, 512-byte sectors"),
            # QEMU's q35 network card (or a virtio one), on its user-mode
            # network.
            lit("[net] 00:02.0 1af4:1000 Ethernet controller (virtio-net), "
                "MAC 52:54:00:12:34:56, link up" if case == "virtio" else
                "[net] 00:02.0 8086:10d3 Ethernet controller, MAC 52:54:00:12:34:56, link up"),
            r"\[net\] DHCP: address 10\.0\.2\.15/24, gateway 10\.0\.2\.2, "
            r"DNS 10\.0\.2\.3, lease [1-9][0-9]* s",
            lit("[fs] /disk: no FAT filesystem on the disk "
                "(type 'format disk' to make one)"),
            # QEMU's MADT: one CPU, one I/O APIC at the usual address.
            r"\[acpi\] MADT: 1 CPU, 1 I/O APIC \(first at 0xfec00000\), [0-9]+ IRQ "
            r"overrides; local APIC at 0xfee00000",
            # QEMU's DSDT and the test's SSDT, with its battery.
            r"\[acpi\] DSDT and 1 SSDT: [1-9][0-9]* objects",
            lit("[irq] interrupts through the I/O APIC; PICs masked"),
            r"\[lapic\] timer: [1-9][0-9]* kHz \(bus clock / 16\), measured over 100 ms "
            r"of PIT ticks",
            r"\[lapic\] timer drives the clock and the scheduler: [1-9][0-9]* counts a tick; "
            r"PIT IRQ masked",
            lit("[battery] \\_SB_.BAT0"),
            # Frames are handled as they arrive: on the e1000e's MSI, or
            # the virtio-net card's MSI-X.
            lit("[net] receiver: interrupts (MSI, vector 0x31)"),
            lit("[ahci] commands complete by interrupt (MSI, vector 0x32)"),
            lit("[boot] early initialization complete"),
            lit("[shell] AUREON OS shell; type 'help' for commands"),
        ]
        for _keys, step_lines in session_for(case):
            lines.extend(step_lines)
        return lines
    if case in SESSION_CASES:
        lines = [*common]
        if case == "installed":
            # Booted from the disk: its filesystem is there from the start.
            # The kernel is on it: what is free depends on its size.
            lines.append(r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, '
                         r'(5[5-9]|6[0-3]) MiB free')
        blocked = [
            r"\[iommu\] blocked: device 0x0020 writing 0x[0-9a-f]{16}, reason 0x05",
            lit("[iommu] self-test: a device wrote where it may, and nowhere else"),
            r"\[net\] DHCP: address 10\.0\.2\.15/24, .*",
        ] if case.startswith("iommu") else []
        if case == "iommu":
            lines += [lit('[ahci] port 0: "QEMU HARDDISK", 64 MiB'), *blocked]
        if case.endswith("nvme"):
            lines += [lit("[ahci] no SATA disk attached"),
                      lit('[block] nvme0: "QEMU NVMe Ctrl", 64 MiB'), *blocked,
                      lit("[fs] /disk: no FAT filesystem on the disk "
                          "(type 'format disk' to make one)")]
        if case.startswith("ext2"):
            lines += [r'\[fs\] /disk: ext2 volume "AUREON-EXT2", 64 MiB, [56][0-9] MiB free']
        if case == "ext2-marked":
            lines += [lit("[fs] /disk: not cleanly unmounted (a change was cut short): "
                          "read-only until e2fsck has checked it")]
        if case == "fallback":
            lines += [lit("[irq] ioapic=off: interrupts stay on the PICs"),
                      r"\[lapic\] timer: [1-9][0-9]* kHz \(bus clock / 16\), measured over "
                      r"100 ms of PIT ticks",
                      lit("[lapic] lapictimer=off: the PIT keeps the tick")]
        if case == "smp":
            lines += [lit(f"[smp] stress: {SMP_CPUS} CPUs x 3000 rounds of kmalloc, kfree and "
                          f"page allocation; {SMP_CPUS * 3000} locked increments, none lost"),
                      lit(f"[smp] TLB shootdown: {SMP_CPUS - 1} of {SMP_CPUS - 1} other CPUs "
                          "read the remapped page (1 shootdown)"),
                      lit(f"[sched] threads run on {SMP_CPUS} CPUs, each with its own LAPIC "
                          "timer tick"),
                      rf"^\[sched\] SMP self-test: {SMP_PINNED + 3} threads \({SMP_PINNED} "
                      rf"pinned, one per CPU\) x 200 rounds of kmalloc, kfree and pages on "
                      rf"{SMP_PINNED if SMP_CPUS == SMP_PINNED else '[0-9]+'} "
                      rf"CPUs; {(SMP_PINNED + 3) * 4} child threads started and ended; "
                      rf"{(SMP_PINNED + 3) * 200} locked increments, none lost; [0-3] of 3 free "
                      r"threads moved between CPUs; [0-9]+ stolen from other run queues$",
                      lit("[sched] user TLB shootdown: CPU 1 read the remapped user page (1 "
                          "shootdown); the space was freed after its thread ended there"),
                      rf"^\[sched\] SMP stress \(seed [0-9]+, [0-9]+ rounds\): 5 threads on "
                      rf"{SMP_CPUS} CPUs; [0-9]+ kernel mappings, [0-9]+ user spaces made and "
                      r"destroyed \([0-9]+ pinned, all ran where pinned\), [0-9]+ wake-ups while 3 "
                      r"sleepers ended, [0-9]+ shootdowns, [0-9]+ steals; nothing lost$"]
        if case.endswith("nvme"):
            lines += [lit("[nvme] commands complete by interrupt (MSI-X, vector 0x36)")]
        if case == "usb":
            lines += [r"\[usb\] xHCI controller, [1-9][0-9]* ports",
                      r"\[usb\] port [0-9]+: keyboard", r"\[usb\] port [0-9]+: mouse"]
        lines += [lit("[boot] early initialization complete"),
                  lit("[shell] AUREON OS shell; type 'help' for commands")]
        for _keys, step_lines in session_for(case):
            lines.extend(step_lines)
        return lines
    if case in POWER_CASES:
        return [
            *common,
            lit("[boot] early initialization complete"),
            lit("[shell] AUREON OS shell; type 'help' for commands"),
            lit(f"{PROMPT}{case}"),
            lit(POWER_CASES[case]),
        ]
    return [
        *common,
        lit(f"[selftest] triggering {case}"),
        *SELFTEST_CASES[case],
        lit("[panic] system halted"),
    ]


def typing_points(case: str) -> dict[int, tuple[str, ...]]:
    """Keys to type just before waiting for the expected line at each index:
    the start of every shell session step, in a normal boot."""
    if case in POWER_CASES:
        return {len(expected_lines(case)) - 2: keys_for(case) + ("ret",)}
    if case not in (*PARTS, "virtio", *SESSION_CASES):
        return {}
    points = {}
    session = session_for(case)
    index = len(expected_lines(case)) - sum(len(lines) for _keys, lines in session)
    for keys, step_lines in session:
        points[index] = keys
        index += len(step_lines)
    return points


def build_command(args: argparse.Namespace) -> list[str]:
    return [
        *shlex.split(args.qemu),
        "-machine", {"usb": "q35,i8042=off", "virtio": "q35,vmport=off"}.get(args.case, "q35"),
        *(["-device", "intel-iommu", "-device", "qemu-xhci,addr=05.0", "-device", "usb-kbd,id=kbd0",
           "-device", "usb-mouse"] if args.case == "usb" else []),
        # QEMU's default processor, plus SMEP, SMAP and UMIP, which the kernel
        # turns on, and RDRAND, to seed the random generator.
        "-cpu", "qemu64,+smep,+smap,+umip,+rdrand",
        "-m", "256M",
        *(["-smp", str(cpus_for(args.case))] if cpus_for(args.case) > 1 else []),
        "-no-reboot",
        # An IOMMU, before the devices it is for, and a device to test it with.
        *(["-device", "intel-iommu", "-device", "edu,addr=04.0"]
          if args.case.startswith("iommu") else []),
        "-display", "none",
        # A battery, in an extra ACPI table (battery_ssdt.py).
        *(["-acpitable", f"file={args.ssdt}"] if getattr(args, "ssdt", None) else []),
        # The monitor, on a Unix socket, is how the test types on the
        # virtual keyboard.
        "-monitor", f"unix:{args.monitor},server=on,wait=off",
        "-serial", "stdio",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={args.ovmf_vars}",
        # The installed system boots from its disk alone.
        *(["-cdrom", str(args.iso)] if args.case != "installed" else []),
        # The disk, if given: SATA on the AHCI controller's first port, or NVMe.
        *(["-drive", f"if=none,format=raw,id=disk0,file={args.disk}",
            "-device", "nvme,drive=disk0,serial=aureon,addr=03.0" if args.case.endswith("nvme") else
            "ide-hd,drive=disk0,bus=ide.0"] if args.disk else []),
        # The network card q35 has by default, with a port forwarded in.
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{HTTPD_HOST_PORT}-:8080,"
                   f"hostfwd=udp:127.0.0.1:{UDP_LISTEN_HOST_PORT}-:7777",
        "-device", ("virtio-net-pci" if args.case == "virtio" else "e1000e")
        + ",netdev=net0,addr=02.0,mac=52:54:00:12:34:56",
        # The PC speaker, recorded (only while it sounds): limoncho's shots.
        *(["-audiodev", f"wav,id=sound0,path={args.sound}", "-machine", "pcspk-audiodev=sound0"]
          if args.case == "desktop" and getattr(args, "sound", None) else []),
    ]


def check_sound(wav: Path) -> str | None:
    """None if the recording holds a loud sample (16-bit PCM after the
    44-byte header QEMU writes)."""
    if not wav.is_file():
        return "QEMU recorded no sound file"
    data = wav.read_bytes()[44:]
    loud = any(abs(int.from_bytes(data[i:i + 2], "little", signed=True)) > 1000
               for i in range(0, len(data) - 1, 2))
    return None if loud else "the PC speaker made no sound (limoncho's shot)"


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

    wanted = [re.compile(pattern) for pattern in expected_lines(args.case)]
    to_type = typing_points(args.case)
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
    held: list[str] = []  # read, but not looked at yet
    checks = (DesktopCheck, FrontCheck, PixelCheck)
    screen_rows: list[str] = []
    next_index = 0
    failure: str | None = None
    deadline = time.monotonic() + args.timeout

    try:
        while next_index < len(wanted):
            keys = to_type.pop(next_index, None)
            if keys is not None and isinstance(keys[0], ScreenCheck):
                check = keys[0]
                if check.keys:
                    type_keys(args.monitor, check.keys)
                time.sleep(1)  # for the drawing to finish
                failure, screen_rows = check_screen(args.monitor, captured, check.pending,
                                                    check.keys)
                if failure is not None:
                    failure = f"mid-session screen check ({check}): {failure}"
                    break
                keys = keys[1:]
            while keys and failure is None:
                n = next((i for i, key in enumerate(keys) if isinstance(key, checks)),
                         len(keys))
                type_keys(args.monitor, keys[:n])
                if n < len(keys):
                    time.sleep(2)  # for the drawing to finish
                    failure = (check_pixel(args.monitor, keys[n])
                               if isinstance(keys[n], PixelCheck)
                               else check_front(keys[n].title, captured, held, lines)
                               if isinstance(keys[n], FrontCheck)
                               else check_desktop(args.monitor, captured, keys[n].status))
                keys = keys[n + 1:]
            if failure is not None:
                failure = f"desktop check: {failure}"
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                failure = (f"timed out after {args.timeout}s waiting for: "
                       f"{wanted[next_index].pattern!r}")
                break
            try:
                line = held.pop(0) if held else lines.get(timeout=remaining)
            except queue.Empty:
                continue
            if line is None:
                failure = (f"QEMU exited (status {process.wait()}) before printing: "
                           f"{wanted[next_index].pattern!r}")
                break
            captured.append(line)
            if line.startswith("httpd: serving"):
                HTTPD_SERVING.set()
            if line.startswith("listening on UDP port 7777"):
                UDP_LISTENING.set()
            if wanted[next_index].fullmatch(as_shown(line).rstrip()):
                next_index += 1
            elif any(marker in line for marker in FATAL_MARKERS):
                # An expected panic was matched above; any other is a failure.
                failure = f"kernel reported an unexpected fatal error: {line!r}"
                break

        if failure is None and args.case != "nmi" and (args.case in POWER_CASES or
                                                       args.case in SESSION_CASES):
            try:
                status = process.wait(timeout=POWER_EXIT_SECONDS)
                if status != 0:
                    failure = f"QEMU exited with status {status} after {args.case}"
            except subprocess.TimeoutExpired:
                failure = (f"QEMU still running {POWER_EXIT_SECONDS}s after {args.case}: "
                           "the machine did not turn off or restart")
        elif failure is None:
            time.sleep(HALT_STABILITY_SECONDS)
            if process.poll() is not None:
                failure = (f"QEMU exited (status {process.returncode}) after the final line; "
                           "the kernel did not keep running (possible triple fault)")
            if failure is None:
                # Lines printed while waiting are on screen too.
                while not lines.empty():
                    line = lines.get_nowait()
                    if line is not None:
                        captured.append(line)
                pending = PROMPT if args.case in (*PARTS, "virtio") else ""
                on_screen = captured
                if args.case == "fb-fault":
                    # Drawing stopped working after this line: the screen
                    # must show the log up to it and nothing after.
                    last = captured.index("[selftest] triggering fb-fault")
                    on_screen = captured[:last + 1]
                failure, screen_rows = check_screen(args.monitor, on_screen, pending)
    finally:
        stop(process)

    if failure is None and args.case == "desktop" and getattr(args, "sound", None):
        failure = check_sound(Path(args.sound))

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
    if screen_rows:
        print("---- screen ----")
        for row in screen_rows:
            print(row)
        print("----------------")

    if failure is not None:
        print(f"FAIL [{args.case}]: {failure}")
        return 1
    if args.case in POWER_CASES:
        print(f"PASS [{args.case}]: all {len(wanted)} expected lines seen; QEMU exited")
    else:
        print(f"PASS [{args.case}]: all {len(wanted)} expected lines seen; VM kept running; "
              "screen matches serial")
    return 0


def run_with_fresh_vars(args: argparse.Namespace) -> int:
    """Run the test on a private copy of the OVMF variable store.

    The firmware writes to its variable store on every boot. Sharing one file
    between runs means a QEMU stopped in the middle of a write can leave it
    corrupt, and every later boot then hangs in the firmware. A fresh copy
    per run, deleted afterwards, makes each boot independent.
    """
    template = Path(args.ovmf_vars)
    if not template.is_file():
        print(f"error: required file not found: {template}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="aureon-boot-test-") as scratch:
        private_vars = Path(scratch) / "ovmf_vars.fd"
        shutil.copyfile(template, private_vars)
        monitor = Path(scratch) / "monitor.sock"
        ssdt = Path(scratch) / "battery.aml"
        ssdt.write_bytes(battery_ssdt.ssdt())
        return run(argparse.Namespace(**{**vars(args), "ovmf_vars": private_vars,
                                         "monitor": monitor, "ssdt": ssdt,
                                         "sound": Path(scratch) / "speaker.wav"}))


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--qemu", default="qemu-system-x86_64",
                        help="QEMU command (may include extra arguments)")
    parser.add_argument("--case", choices=CASES, default="shell",
                        help="what the boot is expected to do (default: shell)")
    parser.add_argument("--iso", required=True, type=Path, help="bootable ISO image")
    parser.add_argument("--ovmf-code", required=True, type=Path, help="OVMF code firmware")
    parser.add_argument("--ovmf-vars", required=True, type=Path,
                        help="OVMF variable store to start from; it is never modified, "
                             "each run boots with a private copy")
    parser.add_argument("--disk", default="",
                        help="raw disk image to attach as a SATA disk (default: none)")
    parser.add_argument("--timeout", type=float, default=900.0,
                        help="seconds to wait for all expected lines (default: 900)")
    parser.add_argument("--log", default=None,
                        help="file to save the captured serial output to "
                             "(default: build/boot_test_<case>.log; '' to disable)")
    args = parser.parse_args(argv)
    if args.log is None:
        args.log = f"build/boot_test_{args.case}.log"
    return args


if __name__ == "__main__":
    sys.exit(run_with_fresh_vars(parse_args(sys.argv[1:])))
