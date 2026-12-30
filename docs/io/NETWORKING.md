# Networking

AUREON OS has a small IPv4 stack in the kernel: Ethernet, ARP, IPv4,
ICMP echo, UDP and TCP, with a DHCP client, a DNS stub resolver and an
HTTP/1.0 client and server built on them. It is tested under QEMU's
user-mode network (`-netdev user`), with an Intel e1000e card and with
virtio-net. It has not been tested on real network hardware.

| Part | Where | Status |
|---|---|---|
| Card drivers | `drivers/net/e1000.c`, `drivers/net/virtio_net.c`, behind `drivers/net/nic.c` | e1000/e1000e (MSI) and legacy virtio-net (MSI-X) |
| Packet building and parsing | `lib/net/net.c` | Unit-tested (`tests/unit/test_net.c`) |
| ARP, IPv4, ICMP, UDP | `kernel/net/net.c` | Implemented |
| TCP | `kernel/net/tcp.c` | Implemented, simple (see limitations) |
| DHCP | `lib/net/dhcp.c`, `net_dhcp()` | Unit-tested; at boot, then the lease is renewed (boot test) |
| DNS | `lib/net/dns.c`, `net_lookup()` | Unit-tested; A records, following CNAMEs |
| HTTP | `lib/net/http.c`; `wget` in `kernel/ui/shell.c`, `httpd` in `user/net/httpd.c` | HTTP/1.0, no TLS |
| Random identifiers | `kernel/random.c` | ChaCha20 seeded from RDRAND where present, otherwise TSC timing |
| TCP sockets for programs (`connect`, `listen`, `accept`, then `read`, `write_fd`, `close`) | `kernel/process/syscall.c` over `kernel/net/tcp.c` | Implemented; `fetch` (user/net/fetch.c) uses them; boot test |
| IPv6, TLS, UDP sockets for programs | | Not implemented |

## Cards

The first supported card that a driver starts is used ([PCI.md](../hardware/PCI.md)):
an Intel e1000 or e1000e, or a legacy (transitional) virtio-net device.
Each driver registers its functions as a `struct nic` (`nic_register()`),
which `nic_send()` and `nic_receive()` call. Frames are at most
`NIC_FRAME_MAX` (1514) bytes, without the CRC.

A kernel thread, `net` (`net_start_receiver()`), handles whatever arrives
while no command waits on the network, so pings, ARP requests and SYNs are
answered at any time. On an e1000e it sleeps until the card's MSI (vector
0x31: a received frame, the ring running low or full, a link change)
wakes it, on virtio-net until its MSI-X (received frames only), and also
every second in case an interrupt was lost; the 82540EM (no MSI) is polled
every 10 ms. The
stack also polls the ring itself whenever it waits for something (an ARP
reply, a TCP acknowledgement, a datagram). `netstat` counts the card's
interrupts.

Each driver checks the length the card reports against its buffer before
copying a frame out, and drops frames the card marks bad.

## Taking turns

The whole stack (ARP cache, UDP slots, TCP connections, frame buffers) is
guarded by one mutex, `stack_mutex` in `kernel/net/net.c`. Every public
function takes it. While waiting, the stack gives it up between polls
(`pause_briefly()`), so a long download does not stop other threads from
using the network.

## ARP

The cache holds 16 entries (`ARP_ENTRIES`), replaced round-robin. Sending
to an address on our subnet resolves that address; anything else goes to
the gateway's MAC. An unknown address is asked for every 250 ms, for up to
1 s (`ARP_TIMEOUT_MS`). An entry is used for 5 minutes after the last ARP
packet that confirmed it (`ARP_KEEP_MS`), then asked for again.

The cache follows RFC 826's rule: an address already in it is updated
from any ARP packet, but a new address is added only from a packet
addressed to us (a request for our address, or the reply to our request).
A claim to our own address or to the broadcast address, or from a
broadcast or multicast MAC, is never stored. This keeps another host from
filling the cache with made-up entries until the gateway's is pushed out.
A host on the same network can still answer a request for the gateway
before the gateway does: ARP has no authentication.

## IPv4 and ICMP

`net_ip_parse()` accepts only IPv4 with a valid header checksum, a header
length of at least 20 bytes and a total length within the frame.
Fragments are dropped: nothing is reassembled. Packets are kept if they
are for our address, for the broadcast address, or (before DHCP has given
us an address) for anyone. TCP takes only those for our own address, from an
address that can be one host's.

Echo requests to our own address are answered with the same data. Echo
requests to the broadcast address are not answered, so a forged source
cannot use this machine to flood a victim. `ping` sends echo requests and
times the replies.

## UDP

There is no socket table: `net_udp_receive()` and `net_udp_send()` bind
a port (4 slots, `UDP_SLOTS`) until 5 s after the last of them, and keep
one datagram per slot; others that arrive for the port meanwhile are
dropped. A datagram's checksum is
checked when the sender set one.

## DHCP

At boot, `net_dhcp()` broadcasts DISCOVER and REQUEST up to three times
and takes the address, netmask, router and DNS server from the ACK. The
transaction id is random (see below), and a reply must match it and our
MAC.

The `net` thread renews the lease (RFC 2131, 4.4.5): after half of it, it
asks the server that gave it; after seven eighths, any server; each time
again after half of what is left. If the server refuses or the lease ends,
the address is given up and a new one asked for, every minute until a
server answers. `ifconfig` shows the time left and how often the lease was
renewed. `dhcplease=SECONDS` on the kernel's command line shortens every
lease; `make test-fallback` boots with 4 seconds.

## DNS

`net_lookup()` sends one A query to the configured server (or one named by
the caller), twice at most, and waits 2 s for each. The answer must come
from that server's address and port and carry the query's id, and the
query id and local port (49152-65535) are each chosen at random, so a
forged answer has to guess 32 bits. `lib/net/dns.c` follows CNAME records
within the answer, bounds compression pointers, and checks every length
against the message.

## TCP

`kernel/net/tcp.c` keeps up to 8 connections (`TCP_CONNECTIONS`), listeners
included, each with a 64 KiB receive ring.

- **Opening:** `tcp_connect()` sends SYN every second until the timeout,
  from a random local port (40000-60999) not in use, with a random
  initial sequence number.
- **Listening:** `tcp_listen()` claims a port; a SYN for it takes a free
  slot and is answered with SYN-ACK. A slot whose handshake has not
  finished within 5 s is freed when a slot is next needed, and at most
  half the slots may hold connections not yet taken by `tcp_accept()`.
  Beyond that, a SYN is answered with RST. Without these limits, any host
  could keep every slot half-open and stop outgoing connections.
- **Sending:** `tcp_send()` sends while the unacknowledged bytes stay
  within the peer's advertised window and the congestion window
  (`lib/net/tcp_congestion.c`), in segments of at most the peer's MSS, then
  waits for acknowledgements. The congestion window starts at 10 segments
  and doubles each round trip (slow start) until a loss, then grows by
  about a segment a round trip. Three duplicate acknowledgements mean a
  lost segment: it alone is sent again at once and the window is halved
  (fast retransmit, with NewReno's recovery for several losses). If nothing
  is acknowledged for the retransmission timeout, measured from round trips
  (300 ms to 4 s, doubling each time), everything from the oldest
  unacknowledged byte is sent again, one segment at first. A zero window
  is probed with one byte every 500 ms, and a window update wakes the
  sender at once. The data stays in the caller's buffer until all of it is
  acknowledged, so `tcp_send()` returns only then; it gives up with
  `TCP_TIMEOUT` after its timeout with no progress.
- **Receiving:** only in-order data is kept; anything else is
  acknowledged with what we expect next, and the peer resends it. The
  advertised window is the free space in the ring.
- **Resets:** a RST is believed only if its sequence number is exactly the
  next one expected (or, while connecting, if it acknowledges our SYN).
- **Closing:** `tcp_close()` sends FIN and waits up to 2 s for its
  acknowledgement, then frees the slot. There is no TIME-WAIT state.

## Random identifiers

The numbers that other hosts must not guess (TCP initial sequence numbers
and local ports, DNS ids and ports, DHCP transaction ids) come from
`random_u32()` in `kernel/random.c`: a ChaCha20 generator (RFC 8439, fast
key erasure) seeded by SHA-256 over RDRAND output and time-stamp counter
samples, and reseeded from RDRAND every 1024 calls. Without RDRAND only the
TSC samples seed it: hard to predict from the network, but not
cryptographic. The boot log says which is in use:

```
[random] ChaCha20, seeded and reseeded from RDRAND
```

## HTTP

`wget url [file]` downloads over HTTP/1.0 (no HTTPS); redirects are
not followed. `httpd [dir] [port]` serves files from a directory: only GET
and HEAD, request heads up to 2048 bytes (413 beyond it), and paths are
resolved and refused (403) if they lead outside the served directory.
`httpd` is a user program (`user/net/httpd.c`) and answers one connection at a
time; a request has 5 s to arrive. Run by root, it serves only what every
user may read (403 for the rest); a user can serve their own home.

The desktop's weather widget fetches `http://wttr.in/?format=...` (see
`WEATHER_PATH` in `lib/net/weather.h`) by itself when the desktop opens and
every 30 minutes while it is open (5 after a failure), skipped without a
DHCP address, and on W or a click on the widget; the desktop waits for
it, a few seconds at most: one line, place|conditions|temperature|humidity, read by
`lib/net/weather.c` (unit-tested). The request names no place: wttr.in
guesses one from the address it comes from, so it learns roughly where
the machine is. Plain HTTP: anyone on the path can read or change the
answer. The boot test opens the desktop, so it fetches once (from QEMU's
user network, which reaches the internet where the host does); the
result is not checked, only that the desktop goes on working.

## Shell commands

| Command | Does |
|---|---|
| `ifconfig` | The card, MAC, address, netmask, gateway and DNS server |
| `ping host [count]` | ICMP echo, by address or name |
| `host name [server]` | A DNS lookup |
| `wget url [file]` | An HTTP download, to the screen or a file |
| `nc host port [line ...]` | A TCP connection by hand |
| `udp send host port text ...` | Send a UDP datagram, show a reply |
| `udp listen port [seconds]` | Show the UDP datagrams to a port |
| `httpd [dir] [port]` | A small file server |
| `netstat` | Counters, TCP connections and the ARP cache |

## Known limitations

- **Simple TCP:** no window scaling, no selective
  acknowledgement, no out-of-order buffering on receive.
- **No TIME-WAIT:** a closed connection's slot is reused at once.
- **No IP fragment reassembly**, and no IP options are interpreted.
- **One descriptor per socket:** no `dup`, and not passed to a child.
- **No IPv6, no TLS.**
- **One card.** The 82540EM (no MSI) is polled every 10 ms.
- **Without RDRAND, identifiers are not cryptographically random.**

## Testing

`tests/unit/test_net.c`, `test_dhcp.c`, `test_dns.c` and `test_http.c`
build and parse packets on the host, malformed ones included, under
AddressSanitizer and UBSan. The boot test (`make test`, and
`make test-virtio` for virtio-net) runs DHCP, `ping`, `host`, `wget`
(checked by CRC-32), `nc`, a UDP exchange, `netstat` and `httpd`, with
the host fetching pages through a QEMU port forward, among them a
200000-byte file compared byte for byte (many segments in flight). QEMU's user-mode
network completes TCP handshakes itself and cannot deliver forged ARP or
broadcast pings, so the SYN, ARP and broadcast protections above are not
exercised by a test.
