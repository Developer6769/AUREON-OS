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

--case selects what is expected. "normal" is a regular boot, which ends in
the kernel shell: the test types a session of commands (SHELL_SESSION)
through the QEMU monitor (a Unix socket) and checks each output. The
fault-* cases, and the other self-test cases, boot an image whose kernel
command line contains selftest=<case> (see kernel/selftest.h): they expect
the matching report and kernel panic, and still require the VM to keep
running afterwards.

Exit status: 0 on success, 1 on test failure, 2 on usage/setup errors.
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime
import queue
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
    "heap-bad-free": [lit("[panic] KERNEL PANIC: kfree: not a heap pointer")],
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

CASES = ("normal", *POWER_CASES, *SELFTEST_CASES)


def keys_for(text: str) -> tuple[str, ...]:
    """QEMU `sendkey` names that type `text` (lowercase letters, digits and
    the few symbols the session uses) on a US keyboard."""
    names = {" ": "spc", ",": "comma", ".": "dot", "-": "minus",
             '"': "shift-apostrophe", "!": "shift-1", ":": "shift-semicolon",
             "/": "slash", "&": "shift-7", "*": "shift-8", "(": "shift-9",
             ")": "shift-0", "+": "shift-equal", "<": "shift-comma", ">": "shift-dot",
             "=": "equal", "%": "shift-5", "|": "shift-backslash",
             "$": "shift-4", "#": "shift-3", "{": "shift-bracket_left",
             "}": "shift-bracket_right", "[": "bracket_left", "]": "bracket_right"}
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
with socket.socket() as _probe:
    _probe.bind(("127.0.0.1", 0))
    HTTPD_HOST_PORT = _probe.getsockname()[1]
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
    get("/nope")


threading.Thread(target=fetch_from_httpd, daemon=True).start()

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
    ("date", "", "the date and time from the CMOS clock"),
    ("cal", "[month [year]]", "a month's calendar"),
    ("history", "", "the lines typed so far"),
    ("ls", "[path]", "list a directory"),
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
    ("diff", "file1 file2", "lines that differ between files"),
    ("hexdump", "file ...", "bytes in hex and ASCII"),
    ("edit", "file", "edit a file on the full screen"),
    ("rm", "path ...", "remove files and empty directories"),
    ("ps", "", "list the threads"),
    ("kill", "id", "end a thread"),
    ("sleep", "seconds", "wait (with & : in the background)"),
    ("primes", "limit", "count primes, to keep the CPU busy"),
    ("set", "[name value ...]", "set a variable, used as $name"),
    ("unset", "name ...", "forget variables"),
    ("find", "[dir] [-name pattern]", "files under a directory"),
    ("run", "file [args ...]", "run a file's lines as commands"),
    ("calc", "expression", "integer arithmetic, as in C"),
    ("disk", "", "the SATA disk, if there is one"),
    ("mount", "", "mount the disk's FAT32 at /disk"),
    ("format", "disk [label]", "erase the disk: new FAT32"),
    ("df", "", "space used and free"),
    ("ifconfig", "", "the network card and addresses"),
    ("ping", "host [count]", "send ICMP echo requests"),
    ("host", "name [server]", "look a name up in DNS"),
    ("wget", "url [file]", "download a file over HTTP"),
    ("sha256", "file ...", "SHA-256 digests of files"),
    ("base64", "[-d] file [out]", "encode a file as text, or decode it"),
    ("httpd", "[dir] [port]", "serve files over HTTP"),
    ("crc32", "file ...", "CRC-32 and size of files"),
    ("clear", "", "clear the screen"),
    ("about", "", "about this system"),
    ("reboot", "", "restart the computer"),
    ("shutdown", "", "power the computer off"),
]
HELP_COLUMN = 18


def help_line(name: str, usage: str, summary: str) -> str:
    left = f"  {name} {usage}" if usage else f"  {name}"
    return lit(left + " " * max(1, HELP_COLUMN - len(left)) + summary)


HELP_LINES = [help_line(*command) for command in COMMANDS]

# The file /readme.txt the shell starts with, and a file listing's line.
README = ["Welcome to AUREON OS.",
          "This filesystem lives in memory: what you write is gone after a reboot.",
          "Try: ls, cd, mkdir, edit, cat, rm. Type 'help' for every command."]


def file_entry(name: str, size: int) -> str:
    return lit(name + " " * max(1, 33 - len(name)) + f"{size} byte" + ("" if size == 1 else "s"))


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
        lit("00:02.0 8086:10d3 Ethernet controller"),
        lit("00:1f.0 8086:2918 ISA bridge"),
        lit("00:1f.2 8086:2922 SATA controller"),
        lit("00:1f.3 8086:2930 SMBus controller"),
    ]),
    (keys_for("date") + ("ret",), [
        lit(f"{PROMPT}date"),
        # QEMU starts the clock at the host's time in UTC.
        rf"({'|'.join(HOST_DATES)}) [0-2][0-9]:[0-5][0-9]:[0-5][0-9] \(CMOS clock\)",
    ]),
    (keys_for("cpu") + ("ret",), [
        lit(f"{PROMPT}cpu"),
        r"vendor    [A-Za-z ]{12}",
        r"model     \S.*",
        r"family    [0-9]+, model [0-9]+, stepping [0-9]+",
        r"features  fpu( \S+)*",
    ]),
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
        file_entry("readme.txt", sum(len(line) + 1 for line in README)),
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
    # Threads: the boot self-test's took ids 1 and 2, so a background job
    # gets 3. ps lists it sleeping; kill ends it.
    (keys_for("primes 1000") + ("ret",), [
        lit(f"{PROMPT}primes 1000"), lit("168 primes below 1000")]),
    (keys_for("sleep 30 &") + ("ret",), [
        lit(f"{PROMPT}sleep 30 &"), lit("[3] sleep started in the background")]),
    (keys_for("ps") + ("ret",), [
        lit(f"{PROMPT}ps"),
        lit("  ID  STATE       TICKS  NAME"),
        r"   0  running  +[0-9]+  shell",
        r"   3  sleeping +[0-9]+  sleep",
    ]),
    (keys_for("kill 3") + ("ret",), [lit(f"{PROMPT}kill 3")]),
    (keys_for("kill 0") + ("ret",), [
        lit(f"{PROMPT}kill 0"), lit("kill: no thread 0 to end (not the shell)")]),
    (keys_for("ls &") + ("ret",), [
        lit(f"{PROMPT}ls &"), lit("ls: cannot run in the background")]),
    (keys_for("ps") + ("ret",), [
        lit(f"{PROMPT}ps"),
        lit("  ID  STATE       TICKS  NAME"),
        r"   0  running  +[0-9]+  shell",
    ]),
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
    (keys_for("fault kernel") + ("ret",), [
        lit(f"{PROMPT}fault kernel"),
        lit("fault: about to break the rules (kernel)"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0xffffffff80000000; "
        r"process ended",
    ]),
    (keys_for("fault code") + ("ret",), [
        lit(f"{PROMPT}fault code"),
        lit("fault: about to break the rules (code)"),
        rf"\[process\] fault: page fault at rip={HEX64}, address 0x00000000004[0-9a-f]{{5}}; "
        r"process ended",
    ]),
    (keys_for("spin") + ("ret",), [lit(f"{PROMPT}spin"), lit("***** spin done")]),
    # Ctrl+C stops a program that would spin for 200 s.
    (keys_for("spin 1000") + ("ret", "ctrl-c"), [lit(f"{PROMPT}spin 1000"), r"\**\^C"]),
    (keys_for("echo still here") + ("ret",), [lit(f"{PROMPT}echo still here"), lit("still here")]),
    (keys_for("disk") + ("ret",), [
        lit(f"{PROMPT}disk"),
        lit('"QEMU HARDDISK" on AHCI port 0: 131072 sectors of 512 bytes, 64 MiB')]),
    # The disk: format it, then the same commands work on it.
    (keys_for("format") + ("ret",), [
        lit(f"{PROMPT}format"),
        lit("format: this erases the whole disk; type 'format disk' to go ahead")]),
    (keys_for("format disk") + ("ret",), [
        lit(f"{PROMPT}format disk"),
        lit("formatting the disk as FAT32..."),
        r'\[fs\] /disk: FAT32 volume "AUREON", 6[0-3] MiB, 6[0-3] MiB free']),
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
    (keys_for("set") + ("ret",), [lit(f"{PROMPT}set"), r"PWD=/.*", lit("GREETING=hello there"),
                                  lit("N=21")]),
    (keys_for("unset GREETING") + ("ret",), [lit(f"{PROMPT}unset GREETING")]),
    (keys_for("echo [$GREETING]") + ("ret",), [lit(f"{PROMPT}echo [$GREETING]"), lit("[]")]),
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
    # The web server: the host fetches three pages (see fetch_from_httpd),
    # then Ctrl+C stops it.
    (keys_for("httpd / 8080") + ("ret",), [
        lit(f"{PROMPT}httpd / 8080"), lit("httpd: serving / on port 8080 (Ctrl+C stops)"),
        lit(f"httpd: 200 GET /readme.txt ({len(chr(10).join(README)) + 1} bytes)"),
        r"httpd: 200 GET / \([0-9]+ bytes\)",
        lit("httpd: 404 GET /nope (0 bytes)")]),
    (("ctrl-c",), [lit("httpd: stopped after 3 requests")]),
    # User programs with the file and screen system calls.
    (keys_for("tree /disk") + ("ret",), [
        lit(f"{PROMPT}tree /disk"), lit("/disk"), lit("  readme.txt"), lit("  My Projects/"),
        lit("    Meeting-Notes-2026.txt"), lit("  hello"), lit("  big.bin"),
        lit("1 directory, 4 files")]),
    (keys_for("note") + ("ret",), [lit(f"{PROMPT}note"), lit("no notes yet: note some text")]),
    (keys_for("note buy milk") + ("ret",), [lit(f"{PROMPT}note buy milk"), lit("buy milk")]),
    (keys_for("note fix the bike") + ("ret",), [
        lit(f"{PROMPT}note fix the bike"), lit("buy milk"), lit("fix the bike")]),
    # The game: q quits at once. It clears the screen when it ends.
    (keys_for("worm") + ("ret", "q"), [lit(f"{PROMPT}worm"), lit("worm: quit, score 0")]),
    (keys_for(f"wget {HTTP_URL}/missing") + ("ret",), [
        lit(f"{PROMPT}wget {HTTP_URL}/missing"),
        lit(f"connecting to {HTTP_URL[7:]}"),
        lit("HTTP 404: nothing saved")]),
    (keys_for("wget ftp://x/y") + ("ret",), [
        lit(f"{PROMPT}wget ftp://x/y"), lit("wget: not an http:// URL: ftp://x/y")]),
    (keys_for("ping bad..name") + ("ret",), [
        lit(f"{PROMPT}ping bad..name"), lit("ping: bad..name: not a valid name")]),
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


def as_shown(line: str) -> str:
    """The line as a terminal shows it, as the console draws it: a backspace
    moves the cursor one place left without erasing, and each character is
    written at the cursor, over what is there. The line editor erases with
    backspace, space, backspace, and redraws the rest of the line after an
    insertion or deletion in the middle. The clear command's ANSI sequence
    is left out."""
    shown: list[str] = []
    cursor = 0
    for c in line.replace(CLEAR, ""):
        if c == "\b":
            cursor = max(cursor - 1, 0)
        elif cursor < len(shown):
            shown[cursor] = c
            cursor += 1
        else:
            shown.append(c)
            cursor += 1
    return "".join(shown)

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
            connection.sendall(f"sendkey {key}\n".encode("ascii"))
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


def line_colors(text: str) -> list[tuple[int, int, int]]:
    """The color the console draws each character of a line in: all red for
    an exception report or panic; the prompt green; a leading tag such as
    "[pci]" (through its "]", or the whole line if unclosed) blue; the rest
    light gray. Mirrors kernel/console.c and lib/line_style.c."""
    if text.startswith(("[exception]", "[panic]")):
        return [ALERT_COLOR] * len(text)
    colors = [NORMAL_COLOR] * len(text)
    special, color = 0, NORMAL_COLOR
    if text.startswith(PROMPT.rstrip()):  # the line is right-stripped
        special, color = min(len(PROMPT), len(text)), PROMPT_COLOR
    elif text.startswith("["):
        special, color = TAG.match(text).end(), TAG_COLOR
    colors[:special] = [color] * special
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
    # After a clear, the screen holds only what was written after it.
    for index in range(len(lines) - 1, -1, -1):
        if CLEAR in lines[index]:
            after = lines[index][lines[index].rindex(CLEAR) + len(CLEAR):]
            lines = [after] + lines[index + 1:]
            break
    for line in lines:
        text = as_shown(line).rstrip()
        colors = line_colors(text)
        rows_text = screen_text.wrap_lines([text], columns)
        expected.extend((row, colors[i * columns:(i + 1) * columns])
                        for i, row in enumerate(rows_text))
    # PageUp moves the view back half a screen at a time, as far as the
    # scrollback goes; the cursor bar is not drawn while it is moved.
    oldest = min(max(len(expected) - rows, 0), SCROLLBACK_ROWS)
    back = 0
    for key in keys:
        step = {"pgup": rows // 2, "pgdn": -(rows // 2)}.get(key, 0)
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


def expected_lines(case: str) -> list[str]:
    """Patterns, in order, that the serial output must match for `case`."""
    name = read_define(VERSION_HEADER, "AUREON_NAME")
    version = read_define(VERSION_HEADER, "AUREON_VERSION_STRING")
    cmdline = f"selftest={case}" if case in SELFTEST_CASES else ""
    common = [
        lit(f"{name} {version}"),
        lit("[boot] Limine base revision 6 accepted"),
        lit(f'[boot] command line: "{cmdline}"'),
        lit("[gdt] loaded: cs=0x08 ds=0x10 es=0x10 fs=0x10 gs=0x10 ss=0x10"),
        lit("[tss] loaded: tr=0x28 type=busy"),
        lit("[idt] loaded: 32 exception gates, 16 IRQ gates, limit=0x0fff"),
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
        # Limine always leaves some reclaimable memory (at least its page
        # tables), so something must be reclaimed.
        r"\[pmm\] reclaimed [1-9][0-9]* KiB of bootloader memory from [1-9][0-9]* regions, "
        r"free [1-9][0-9]* KiB",
        # The LAPIC's registers are at the architectural default address;
        # it is mapped in the MMIO area, after the framebuffer.
        rf"\[lapic\] registers at 0x00000000fee00000 mapped at 0xffffd8[0-9a-f]{{10}}, "
        r"virtual wire mode: LINT0 ExtINT, LINT1 NMI",
        # 1193182 Hz / 100 = 11931.82, rounded to 11932; 11932 / 1193182 s.
        lit("[pit] channel 0 at 100 Hz: divisor 11932, tick 10000151 ns, IRQ 0 unmasked"),
        lit("[pit] self-test: 10 ticks received with interrupts enabled"),
        lit("[kbd] PS/2 keyboard on IRQ 1: scanning enabled, scancode set 1, US layout"),
        # QEMU's q35 machine: the chipset's host bridge, ISA (LPC) bridge,
        # SATA and SMBus controllers, the standard VGA and the e1000e NIC.
        lit("[pci] 6 functions found"),
        lit("[pci]   00:00.0 8086:29c0 host bridge"),
        lit("[pci]   00:01.0 1234:1111 VGA controller"),
        lit("[pci]   00:02.0 8086:10d3 Ethernet controller"),
        lit("[pci]   00:1f.0 8086:2918 ISA bridge"),
        lit("[pci]   00:1f.2 8086:2922 SATA controller"),
        lit("[pci]   00:1f.3 8086:2930 SMBus controller"),
    ]
    if case == "normal":
        lines = [
            *common,
            # The empty disk the test attaches, on the AHCI controller.
            lit('[ahci] port 0: "QEMU HARDDISK", 64 MiB'),
            # QEMU's q35 network card, on its user-mode network.
            lit("[net] 00:02.0 8086:10d3 Ethernet controller, MAC 52:54:00:12:34:56, link up"),
            r"\[net\] DHCP: address 10\.0\.2\.15/24, gateway 10\.0\.2\.2, "
            r"DNS 10\.0\.2\.3, lease [1-9][0-9]* s",
            lit("[fs] /disk: no FAT32 filesystem on the disk "
                "(type 'format disk' to make one)"),
            lit("[boot] early initialization complete"),
            lit("[shell] AUREON OS shell; type 'help' for commands"),
        ]
        for _keys, step_lines in SHELL_SESSION:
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
    if case != "normal":
        return {}
    points = {}
    index = len(expected_lines(case)) - sum(len(lines) for _keys, lines in SHELL_SESSION)
    for keys, step_lines in SHELL_SESSION:
        points[index] = keys
        index += len(step_lines)
    return points


def build_command(args: argparse.Namespace) -> list[str]:
    return [
        *shlex.split(args.qemu),
        "-machine", "q35",
        "-m", "256M",
        "-no-reboot",
        "-display", "none",
        # The monitor, on a Unix socket, is how the test types on the
        # virtual keyboard.
        "-monitor", f"unix:{args.monitor},server=on,wait=off",
        "-serial", "stdio",
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
        "-drive", f"if=pflash,format=raw,file={args.ovmf_vars}",
        "-cdrom", str(args.iso),
        # A SATA disk on the AHCI controller's first port, if given.
        *(["-drive", f"if=none,format=raw,id=disk0,file={args.disk}",
            "-device", "ide-hd,drive=disk0,bus=ide.0"] if args.disk else []),
        # The network card q35 has by default, with a port forwarded in.
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{HTTPD_HOST_PORT}-:8080",
        "-device", "e1000e,netdev=net0,addr=02.0,mac=52:54:00:12:34:56",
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
            if keys is not None:
                type_keys(args.monitor, keys)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                failure = (f"timed out after {args.timeout}s waiting for: "
                       f"{wanted[next_index].pattern!r}")
                break
            try:
                line = lines.get(timeout=remaining)
            except queue.Empty:
                continue
            if line is None:
                failure = (f"QEMU exited (status {process.wait()}) before printing: "
                           f"{wanted[next_index].pattern!r}")
                break
            captured.append(line)
            if line.startswith("httpd: serving"):
                HTTPD_SERVING.set()
            if wanted[next_index].fullmatch(as_shown(line).rstrip()):
                next_index += 1
            elif any(marker in line for marker in FATAL_MARKERS):
                # An expected panic was matched above; any other is a failure.
                failure = f"kernel reported an unexpected fatal error: {line!r}"
                break

        if failure is None and args.case in POWER_CASES:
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
                pending = PROMPT if args.case == "normal" else ""
                on_screen = captured
                if args.case == "fb-fault":
                    # Drawing stopped working after this line: the screen
                    # must show the log up to it and nothing after.
                    last = captured.index("[selftest] triggering fb-fault")
                    on_screen = captured[:last + 1]
                failure, screen_rows = check_screen(args.monitor, on_screen, pending)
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
        return run(argparse.Namespace(**{**vars(args), "ovmf_vars": private_vars,
                                         "monitor": monitor}))


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--qemu", default="qemu-system-x86_64",
                        help="QEMU command (may include extra arguments)")
    parser.add_argument("--case", choices=CASES, default="normal",
                        help="what the boot is expected to do (default: normal)")
    parser.add_argument("--iso", required=True, type=Path, help="bootable ISO image")
    parser.add_argument("--ovmf-code", required=True, type=Path, help="OVMF code firmware")
    parser.add_argument("--ovmf-vars", required=True, type=Path,
                        help="OVMF variable store to start from; it is never modified, "
                             "each run boots with a private copy")
    parser.add_argument("--disk", default="",
                        help="raw disk image to attach as a SATA disk (default: none)")
    parser.add_argument("--timeout", type=float, default=600.0,
                        help="seconds to wait for all expected lines (default: 600)")
    parser.add_argument("--log", default=None,
                        help="file to save the captured serial output to "
                             "(default: build/boot_test_<case>.log; '' to disable)")
    args = parser.parse_args(argv)
    if args.log is None:
        args.log = f"build/boot_test_{args.case}.log"
    return args


if __name__ == "__main__":
    sys.exit(run_with_fresh_vars(parse_args(sys.argv[1:])))
