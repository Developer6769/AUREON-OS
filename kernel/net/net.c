/*
 * kernel/net/net.c - The IPv4 stack. See net.h.
 */
#include "kernel/net/net.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/lapic.h"
#include "drivers/net/nic.h"
#include "drivers/timer/pit.h"
#include "kernel/net/net_internal.h"
#include "kernel/random.h"
#include "kernel/sched/sched.h"
#include "kernel/sched/waitq.h"
#include "kernel/ui/console.h"
#include "lib/format.h"
#include "lib/net/dhcp.h"
#include "lib/net/dns.h"
#include "lib/net/net.h"
#include "lib/string.h"
#include "mm/kheap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MS_PER_TICK     10
#define ARP_ENTRIES     16
#define ARP_TIMEOUT_MS  1000
#define ARP_KEEP_MS     300000 /* a host may get another card, or be replaced */
#define UDP_SLOTS       16
#define UDP_OPEN_MAX    8 /* of them for programs; the rest are left for DNS and DHCP */
#define UDP_QUEUE       4 /* datagrams kept for each port */
#define UDP_PAYLOAD_MAX (NIC_FRAME_MAX - NET_ETH_HEADER - NET_IP_HEADER - NET_UDP_HEADER)

static const uint8_t broadcast_mac[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static bool present;
static uint8_t our_mac[6];
static struct net_config config;
static uint16_t next_ip_id = 1;
static struct mutex stack_mutex = MUTEX_INIT("net");

static struct {
    net_ip ip;
    uint8_t mac[6];
    uint64_t until; /* now_ms(); then it is asked for again */
} arp_cache[ARP_ENTRIES];
static unsigned int arp_next;
static struct net_stats stats;

/* The echo replies net_ping() calls wait for, each with an id of its own, so
 * that pings at the same time do not take each other's. A slot whose thread
 * was ended while it waited is free again once its time is up. */
#define PING_SLOTS 8
#define PING_ID    0xa0e0u /* and the slot */
static struct {
    uint64_t until; /* now_ms(); in use before this */
    net_ip ip;
    uint16_t sequence;
    bool arrived;
    uint8_t ttl;
} pings[PING_SLOTS];

/* Datagrams kept for net_udp_receive(), by bound port. A port stays bound
 * until it is closed (a program's), or UDP_KEEP_MS after a send from it or a receive on it, so a
 * reply the receiver thread handles before the next net_udp_receive() is kept. */
#define UDP_KEEP_MS 5000
static struct {
    uint16_t port;       /* 0: free */
    uint64_t kept_until; /* free after this; UINT64_MAX while received on or open */
    bool open;           /* by net_udp_open() */
    size_t head, count;
    struct {
        net_ip from;
        uint16_t from_port;
        size_t size;
        uint8_t data[UDP_PAYLOAD_MAX];
    } queue[UDP_QUEUE];
} udp_slots[UDP_SLOTS];

static uint8_t frame_in[NIC_FRAME_MAX];
static uint8_t frame_out[NIC_FRAME_MAX];
/* For what is sent while frames are handled (replies, ACKs), so that a
 * frame being put together in frame_out is left alone. */
static uint8_t frame_reply[NIC_FRAME_MAX];

/* ---- Taking turns -------------------------------------------------------- */

static void lock(void)
{
    mutex_lock(&stack_mutex);
}

static void unlock(void)
{
    mutex_unlock(&stack_mutex); /* may end a killed thread: it holds nothing now */
}

/* Let other threads run (or the timer tick) before polling again. */
/* Threads waiting for a frame: the card's interrupt wakes them. */
static struct wait_queue frame_wait = WAIT_QUEUE_INIT("net: frame_wait lock taken twice");

/* Until a frame may have come: the card's interrupt, or the next tick
 * (a card without interrupts, or one that came before the wait began).
 * The CPU runs other threads meanwhile. */
static void pause_briefly(void)
{
    wait_prepare(&frame_wait);
    wait_sleep(1);
    wait_finish(&frame_wait);
}

static uint64_t now_ms(void)
{
    return pit_ticks() * MS_PER_TICK;
}

/* ---- Sending ------------------------------------------------------------- */

static void copy_mac(uint8_t *to, const uint8_t *from)
{
    for (int i = 0; i < 6; i++) {
        to[i] = from[i];
    }
}

static bool arp_lookup(net_ip ip, uint8_t mac[6])
{
    for (unsigned int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_cache[i].ip == ip && ip != 0 && now_ms() < arp_cache[i].until) {
            copy_mac(mac, arp_cache[i].mac);
            return true;
        }
    }
    return false;
}

/* RFC 826's rule: an address already known is updated from any ARP
 * packet, but a new one is added only from a packet addressed to us (a
 * request for our address, or the reply to ours). Otherwise any host could
 * flood the cache with made-up addresses until the gateway's entry is
 * pushed out, then answer for the gateway. */
static void arp_remember(net_ip ip, const uint8_t mac[6], bool for_us)
{
    for (unsigned int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_cache[i].ip == ip) {
            copy_mac(arp_cache[i].mac, mac);
            arp_cache[i].until = now_ms() + ARP_KEEP_MS;
            return;
        }
    }
    if (!for_us) {
        return;
    }
    arp_cache[arp_next].ip = ip;
    copy_mac(arp_cache[arp_next].mac, mac);
    arp_cache[arp_next].until = now_ms() + ARP_KEEP_MS;
    arp_next = (arp_next + 1) % ARP_ENTRIES;
}

static void send_arp(uint16_t operation, const uint8_t eth_to[6], const uint8_t target_mac[6],
                     net_ip target_ip)
{
    struct net_arp arp = {
        .operation = operation, .sender_ip = config.address, .target_ip = target_ip};
    copy_mac(arp.sender_mac, our_mac);
    copy_mac(arp.target_mac, target_mac);
    uint8_t frame[NET_ETH_HEADER + NET_ARP_SIZE];
    size_t n = net_eth_build(frame, sizeof frame, eth_to, our_mac, NET_ETHERTYPE_ARP);
    n += net_arp_build(frame + n, sizeof frame - n, &arp);
    stats.frames_out++;
    nic_send(frame, n);
}

static void handle_frame(const uint8_t *frame, size_t size);

/* Take every frame that has arrived. Called with the lock held. */
static void poll_locked(void)
{
    size_t size;
    while ((size = nic_receive(frame_in)) != 0) {
        handle_frame(frame_in, size);
    }
}

/* The MAC address to send to for `ip`: itself on our subnet, otherwise
 * the gateway's; broadcast for the broadcast address. Asks with ARP and
 * waits, giving up the lock while it waits. */
static bool next_hop_mac(net_ip ip, uint8_t mac[6])
{
    if (ip == 0xffffffffu) {
        copy_mac(mac, broadcast_mac);
        return true;
    }
    const net_ip hop =
        (ip & config.netmask) == (config.address & config.netmask) ? ip : config.gateway;
    if (arp_lookup(hop, mac)) {
        return true;
    }
    const uint64_t until = now_ms() + ARP_TIMEOUT_MS;
    uint64_t next_request = 0;
    while (now_ms() < until) {
        if (now_ms() >= next_request) {
            static const uint8_t zero[6] = {0};
            send_arp(NET_ARP_REQUEST, broadcast_mac, zero, hop);
            next_request = now_ms() + 250;
        }
        poll_locked();
        if (arp_lookup(hop, mac)) {
            return true;
        }
        unlock();
        pause_briefly();
        lock();
    }
    return false;
}

bool net_send_ip_frame(uint8_t *frame, const uint8_t mac[6], net_ip destination, uint8_t protocol,
                       size_t payload_size)
{
    net_eth_build(frame, NIC_FRAME_MAX, mac, our_mac, NET_ETHERTYPE_IP);
    net_ip_build(frame + NET_ETH_HEADER, NIC_FRAME_MAX - NET_ETH_HEADER, protocol, config.address,
                 destination, next_ip_id++, payload_size);
    stats.frames_out++;
    return nic_send(frame, NET_ETH_HEADER + NET_IP_HEADER + payload_size);
}

/* Send the `payload_size` bytes at frame_out[NET_ETH_HEADER +
 * NET_IP_HEADER ...] as an IPv4 packet. The lock is held. */
static bool send_ip(net_ip destination, uint8_t protocol, size_t payload_size)
{
    uint8_t mac[6];
    if (!next_hop_mac(destination, mac)) {
        return false;
    }
    return net_send_ip_frame(frame_out, mac, destination, protocol, payload_size);
}

/* ---- Receiving ----------------------------------------------------------- */

static void handle_arp(const struct net_eth *eth)
{
    struct net_arp arp;
    if (!net_arp_parse(eth->payload, eth->payload_size, &arp)) {
        return;
    }
    const bool for_us = config.address != 0 && arp.target_ip == config.address;
    /* Never believe a claim to our own address, to the broadcast address,
     * or from a multicast or broadcast MAC (its low first bit set). */
    if (arp.sender_ip != 0 && arp.sender_ip != config.address && arp.sender_ip != 0xffffffffu &&
        (arp.sender_mac[0] & 1) == 0) {
        arp_remember(arp.sender_ip, arp.sender_mac, for_us);
    }
    if (arp.operation == NET_ARP_REQUEST && for_us) {
        send_arp(NET_ARP_REPLY, arp.sender_mac, arp.sender_mac, arp.sender_ip);
    }
}

static void handle_icmp(const struct net_eth *eth, const struct net_ip_packet *ip)
{
    struct net_icmp_echo echo;
    if (!net_icmp_echo_parse(ip->payload, ip->payload_size, &echo)) {
        return;
    }
    if (echo.type == NET_ICMP_ECHO_REPLY) {
        const unsigned int slot = echo.id - PING_ID;
        if (slot < PING_SLOTS && now_ms() < pings[slot].until && pings[slot].ip == ip->source &&
            pings[slot].sequence == echo.sequence) {
            pings[slot].arrived = true;
            pings[slot].ttl = ip->ttl;
        }
        return;
    }
    /* Only a ping to our own address is answered: one to the broadcast
     * address would make every host answer at once, and can be sent with a
     * forged source to flood it. */
    if (config.address == 0 || ip->destination != config.address || ip->source == 0 ||
        ip->source == 0xffffffffu) {
        return;
    }
    /* Someone pings us: answer with the same data, to where it came from. */
    uint8_t *icmp = frame_reply + NET_ETH_HEADER + NET_IP_HEADER;
    const size_t room = sizeof frame_reply - NET_ETH_HEADER - NET_IP_HEADER;
    const size_t n = net_icmp_echo_build(icmp, room, NET_ICMP_ECHO_REPLY, echo.id, echo.sequence,
                                         echo.data, echo.data_size);
    if (n != 0) {
        net_send_ip_frame(frame_reply, eth->source, ip->source, NET_PROTO_ICMP, n);
    }
}

static void handle_udp(const struct net_ip_packet *ip)
{
    struct net_udp udp;
    if (!net_udp_parse(ip->payload, ip->payload_size, ip->source, ip->destination, &udp)) {
        return;
    }
    for (unsigned int i = 0; i < UDP_SLOTS; i++) {
        if (udp_slots[i].port == udp.destination_port && udp_slots[i].count < UDP_QUEUE &&
            udp.payload_size <= UDP_PAYLOAD_MAX) {
            const size_t at = (udp_slots[i].head + udp_slots[i].count) % UDP_QUEUE;
            memcpy(udp_slots[i].queue[at].data, udp.payload, udp.payload_size);
            udp_slots[i].queue[at].size = udp.payload_size;
            udp_slots[i].queue[at].from = ip->source;
            udp_slots[i].queue[at].from_port = udp.source_port;
            udp_slots[i].count++;
            return;
        }
    }
}

static void handle_frame(const uint8_t *frame, size_t size)
{
    stats.frames_in++;
    struct net_eth eth;
    if (!net_eth_parse(frame, size, &eth)) {
        stats.ignored++;
        return;
    }
    if (eth.type == NET_ETHERTYPE_ARP) {
        stats.arp_in++;
        handle_arp(&eth);
        return;
    }
    struct net_ip_packet ip;
    if (eth.type != NET_ETHERTYPE_IP || !net_ip_parse(eth.payload, eth.payload_size, &ip)) {
        stats.ignored++;
        return;
    }
    /* Ours, broadcast, or (before an address) anything. */
    if (ip.destination != config.address && ip.destination != 0xffffffffu && config.address != 0) {
        stats.ignored++;
        return;
    }
    if (ip.protocol == NET_PROTO_ICMP) {
        stats.icmp_in++;
        handle_icmp(&eth, &ip);
    } else if (ip.protocol == NET_PROTO_UDP) {
        stats.udp_in++;
        handle_udp(&ip);
    } else if (ip.protocol == NET_PROTO_TCP && config.address != 0) {
        stats.tcp_in++;
        tcp_input(eth.source, &ip);
    } else {
        stats.ignored++;
    }
}

void net_get_stats(struct net_stats *out)
{
    *out = stats;
}

size_t net_arp_entries(net_ip *ips, uint8_t (*macs)[6], size_t max)
{
    size_t n = 0;
    for (unsigned int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_cache[i].ip != 0 && now_ms() < arp_cache[i].until) {
            if (n < max) {
                ips[n] = arp_cache[i].ip;
                copy_mac(macs[n], arp_cache[i].mac);
            }
            n++;
        }
    }
    return n;
}

/* ---- For kernel/net/tcp.c (net_internal.h) ------------------------------------------ */

void net_lock(void)
{
    lock();
}

void net_unlock(void)
{
    unlock();
}

void net_poll_locked(void)
{
    poll_locked();
}

void net_wait_locked(void)
{
    unlock();
    pause_briefly();
    lock();
}

uint64_t net_now_ms(void)
{
    return now_ms();
}

net_ip net_address(void)
{
    return config.address;
}

bool net_next_hop_locked(net_ip ip, uint8_t mac[6])
{
    return next_hop_mac(ip, mac);
}

uint8_t *net_frame_out(void)
{
    return frame_out;
}

uint8_t *net_frame_reply(void)
{
    return frame_reply;
}

/* ---- The interface ---------------------------------------------------- */

void net_init(void)
{
    if (!nic_present(our_mac)) {
        return;
    }
    /* QEMU's user network: us, its gateway and its DNS server. */
    net_parse_ip("10.0.2.15", &config.address);
    net_parse_ip("255.255.255.0", &config.netmask);
    net_parse_ip("10.0.2.2", &config.gateway);
    net_parse_ip("10.0.2.3", &config.dns);
    present = true;
}

bool net_info(uint8_t mac[6], struct net_config *out)
{
    if (present) {
        copy_mac(mac, our_mac);
        *out = config;
    }
    return present;
}

void net_poll(void)
{
    if (!present) {
        return;
    }
    lock();
    poll_locked();
    unlock();
}

/* ---- The receiver thread ---------------------------------------------- */

static volatile uint32_t receiver_id;
static volatile uint64_t interrupts;
static uint64_t receiver_sleep_ticks;

static void nic_interrupt(struct interrupt_frame *frame)
{
    (void)frame;
    nic_interrupt_ack();
    interrupts++;
    if (receiver_id != 0) {
        sched_wake(receiver_id);
    }
    wait_wake_all(&frame_wait);
}

static void renew_lease_if_due(void);

static void receiver(void *argument)
{
    (void)argument;
    while (!sched_exit_requested()) {
        /* A frame that comes while net_poll() runs, after it emptied the
         * card, wakes nothing that sleeps yet: the flag set now keeps that
         * wake-up for the sleep below (which waited up to 1 s for it). */
        sched_wait_prepare();
        net_poll();
        renew_lease_if_due();
        sched_sleep_unless_woken(receiver_sleep_ticks);
    }
    receiver_id = 0;
}

void net_start_receiver(void)
{
    if (!present) {
        return;
    }
    irq_register(IDT_IRQ_NIC, nic_interrupt);
    const bool msi = nic_enable_interrupts(lapic_id(), IDT_IRQ_BASE + IDT_IRQ_NIC);
    /* With interrupts, the timer only covers one that was lost. */
    receiver_sleep_ticks = msi ? 100 : 1;
    receiver_id = sched_spawn("net", receiver, NULL);
    if (receiver_id == 0) {
        console_write("[net] cannot start the receiver thread\n");
    } else {
        console_write(msi ? "[net] receiver: interrupts (MSI, vector 0x31)\n"
                          : "[net] receiver: polling every 10 ms (no MSI)\n");
    }
}

uint64_t net_interrupt_count(void)
{
    return interrupts;
}

bool net_ping(net_ip ip, uint16_t sequence, uint64_t timeout_ms, uint64_t *rtt_ms, uint8_t *ttl)
{
    if (!present) {
        return false;
    }
    lock();
    static const char data[] = "AUREON OS ping: 0123456789abcdefghijklmnopqrstuvwxyz";
    uint8_t *icmp = frame_out + NET_ETH_HEADER + NET_IP_HEADER;
    const size_t room = sizeof frame_out - NET_ETH_HEADER - NET_IP_HEADER;
    /* Resolve first: building the packet after ARP keeps frame_out intact. */
    uint8_t mac[6];
    unsigned int slot = PING_SLOTS;
    if (next_hop_mac(ip, mac)) {
        for (slot = 0; slot < PING_SLOTS && now_ms() < pings[slot].until; slot++) {
        }
    }
    if (slot == PING_SLOTS) {
        unlock();
        return false; /* no answer to ARP, or too many at once */
    }
    const uint64_t sent = now_ms();
    pings[slot].until = sent + timeout_ms;
    pings[slot].ip = ip;
    pings[slot].sequence = sequence;
    pings[slot].arrived = false;
    const size_t n =
        net_icmp_echo_build(icmp, room, NET_ICMP_ECHO_REQUEST, (uint16_t)(PING_ID + slot), sequence,
                            data, sizeof data - 1);
    const bool ok = send_ip(ip, NET_PROTO_ICMP, n);
    while (ok && !pings[slot].arrived && now_ms() < sent + timeout_ms && !sched_exit_requested()) {
        poll_locked();
        if (!pings[slot].arrived) {
            unlock();
            pause_briefly();
            lock();
        }
    }
    const bool arrived = ok && pings[slot].arrived;
    *rtt_ms = now_ms() - sent;
    *ttl = pings[slot].ttl;
    pings[slot].until = 0;
    unlock();
    return arrived;
}

/* The slot bound to `port`, binding a free (or expired) one if none is;
 * UDP_SLOTS if all are in use. */
static unsigned int udp_bind_locked(uint16_t port)
{
    unsigned int free_slot = UDP_SLOTS;
    for (unsigned int i = 0; i < UDP_SLOTS; i++) {
        if (udp_slots[i].port == port) {
            if (now_ms() >= udp_slots[i].kept_until) {
                udp_slots[i].count = 0; /* expired: what it kept is stale */
            }
            return i;
        }
        if (free_slot == UDP_SLOTS &&
            (udp_slots[i].port == 0 || now_ms() >= udp_slots[i].kept_until)) {
            free_slot = i;
        }
    }
    if (free_slot != UDP_SLOTS) {
        udp_slots[free_slot].port = port;
        udp_slots[free_slot].count = 0;
        udp_slots[free_slot].kept_until = now_ms() + UDP_KEEP_MS;
    }
    return free_slot;
}

bool net_udp_send(net_ip ip, uint16_t source_port, uint16_t destination_port, const void *data,
                  size_t size)
{
    if (!present || size > UDP_PAYLOAD_MAX) {
        return false;
    }
    lock();
    /* Bound before sending: the reply may come before anyone asks for it. */
    const unsigned int slot = udp_bind_locked(source_port);
    if (slot != UDP_SLOTS && udp_slots[slot].kept_until != UINT64_MAX) {
        udp_slots[slot].kept_until = now_ms() + UDP_KEEP_MS;
    }
    uint8_t mac[6];
    bool ok = next_hop_mac(ip, mac);
    if (ok) {
        uint8_t *udp = frame_out + NET_ETH_HEADER + NET_IP_HEADER;
        const uint8_t *bytes = data;
        for (size_t i = 0; i < size; i++) {
            udp[NET_UDP_HEADER + i] = bytes[i];
        }
        const size_t n = net_udp_build(udp, sizeof frame_out - NET_ETH_HEADER - NET_IP_HEADER,
                                       config.address, ip, source_port, destination_port, size);
        ok = send_ip(ip, NET_PROTO_UDP, n);
    }
    unlock();
    return ok;
}

/* Wait for a datagram in `slot`, which cannot be given to another port
 * meanwhile: its kept_until is UINT64_MAX. */
static long udp_wait_locked(unsigned int slot, void *buffer, size_t size, uint64_t timeout_ms,
                            net_ip *from, uint16_t *from_port)
{
    const uint64_t until = now_ms() + timeout_ms;
    for (;;) {
        poll_locked();
        if (udp_slots[slot].count > 0) {
            const size_t at = udp_slots[slot].head;
            const size_t kept = udp_slots[slot].queue[at].size;
            const size_t n = kept < size ? kept : size;
            memcpy(buffer, udp_slots[slot].queue[at].data, n);
            *from = udp_slots[slot].queue[at].from;
            *from_port = udp_slots[slot].queue[at].from_port;
            udp_slots[slot].head = (at + 1) % UDP_QUEUE;
            udp_slots[slot].count--;
            return (long)n;
        }
        if (now_ms() >= until) {
            return -1;
        }
        unlock();
        pause_briefly();
        lock();
    }
}

long net_udp_receive(uint16_t port, void *buffer, size_t size, uint64_t timeout_ms, net_ip *from,
                     uint16_t *from_port)
{
    if (!present) {
        return -1;
    }
    lock();
    const unsigned int slot = udp_bind_locked(port);
    if (slot == UDP_SLOTS || udp_slots[slot].kept_until == UINT64_MAX) {
        unlock();
        return -1; /* no slot, or someone else receives on the port */
    }
    udp_slots[slot].kept_until = UINT64_MAX;
    const long result = udp_wait_locked(slot, buffer, size, timeout_ms, from, from_port);
    udp_slots[slot].kept_until = now_ms() + UDP_KEEP_MS;
    unlock();
    return result;
}

static bool udp_port_used_locked(uint16_t port)
{
    for (unsigned int i = 0; i < UDP_SLOTS; i++) {
        if (udp_slots[i].port == port && now_ms() < udp_slots[i].kept_until) {
            return true;
        }
    }
    return false;
}

uint16_t net_udp_open(uint16_t port)
{
    if (!present || port == DHCP_CLIENT_PORT) {
        return 0;
    }
    lock();
    size_t open = 0;
    for (unsigned int i = 0; i < UDP_SLOTS; i++) {
        open += udp_slots[i].open;
    }
    while (port == 0) {
        port = (uint16_t)(49152 + random_below(16384));
        port = udp_port_used_locked(port) ? 0 : port;
    }
    unsigned int slot = UDP_SLOTS;
    if (open < UDP_OPEN_MAX && !udp_port_used_locked(port)) {
        slot = udp_bind_locked(port);
    }
    if (slot != UDP_SLOTS) {
        udp_slots[slot].open = true;
        udp_slots[slot].kept_until = UINT64_MAX;
    }
    unlock();
    return slot != UDP_SLOTS ? port : 0;
}

/* The slot of a port that net_udp_open() gave. */
static unsigned int udp_open_slot_locked(uint16_t port)
{
    unsigned int slot = 0;
    while (slot < UDP_SLOTS && !(udp_slots[slot].open && udp_slots[slot].port == port)) {
        slot++;
    }
    return slot;
}

long net_udp_receive_open(uint16_t port, void *buffer, size_t size, uint64_t timeout_ms,
                          net_ip *from, uint16_t *from_port)
{
    lock();
    const unsigned int slot = udp_open_slot_locked(port);
    const long result =
        slot == UDP_SLOTS ? -1 : udp_wait_locked(slot, buffer, size, timeout_ms, from, from_port);
    unlock();
    return result;
}

void net_udp_close(uint16_t port)
{
    lock();
    const unsigned int slot = udp_open_slot_locked(port);
    if (slot != UDP_SLOTS) {
        udp_slots[slot].open = false;
        udp_slots[slot].port = 0;
        udp_slots[slot].count = 0;
    }
    unlock();
}

/* ---- DHCP ------------------------------------------------------------------ */

/* Wait for a reply of one of the two types to transaction `xid`. */
static bool dhcp_wait(uint32_t xid, enum dhcp_type wanted, enum dhcp_type or_this,
                      struct dhcp_reply *reply)
{
    static uint8_t message[DHCP_MESSAGE_MAX];
    const uint64_t until = now_ms() + 1000;
    while (now_ms() < until) {
        net_ip from;
        uint16_t from_port;
        const long n = net_udp_receive(DHCP_CLIENT_PORT, message, sizeof message, until - now_ms(),
                                       &from, &from_port);
        if (n > 0 && from_port == DHCP_SERVER_PORT &&
            dhcp_parse(message, (size_t)n, xid, our_mac, reply) &&
            (reply->type == wanted || reply->type == or_this)) {
            return true;
        }
    }
    return false;
}

static void log_ip(net_ip ip)
{
    char text[NET_IP_TEXT_SIZE];
    net_format_ip(ip, text);
    console_write(text);
}

/* One exchange at a time: the shell, the desktop and the receiver thread. */
static struct mutex dhcp_mutex = MUTEX_INIT("dhcp");
/* The lease in use, under dhcp_mutex; no lease: address 0. */
static struct {
    net_ip address, server;
    uint64_t start, renew_at, end; /* now_ms() */
    uint32_t renewals;
} lease;
static uint32_t lease_limit = UINT32_MAX;
/* The address had to be given up: ask for another, every LEASE_RETRY_MS. */
static bool lease_was_lost;
#define LEASE_RETRY_MS 60000

void net_limit_lease(uint32_t seconds)
{
    lease_limit = seconds;
}

/* Use what the server gave. */
static void take_lease(const struct dhcp_reply *ack, net_ip server)
{
    lock();
    config.address = ack->address;
    config.netmask = ack->netmask != 0 ? ack->netmask : 0xffffff00u;
    config.gateway = ack->router;
    config.dns = ack->dns != 0 ? ack->dns : ack->router;
    unlock();
    /* 0xffffffff is a lease without an end. */
    const uint32_t seconds = ack->lease < lease_limit ? ack->lease : lease_limit;
    lease.address = seconds == 0 || seconds == UINT32_MAX ? 0 : ack->address;
    lease.server = server;
    lease.start = now_ms();
    lease.renew_at = lease.start + (uint64_t)seconds * 500;
    lease.end = lease.start + (uint64_t)seconds * 1000;
}

static void set_address(net_ip address)
{
    lock();
    config.address = address;
    unlock();
}

/* A new address, from any server. */
static bool get_lease(void)
{
    set_address(0);
    lease.address = 0;
    static uint8_t message[DHCP_BUILD_SIZE];
    for (int attempt = 0; attempt < 3; attempt++) {
        const uint32_t xid = random_u32(); /* a forged offer must not match */
        struct dhcp_reply offer, ack;
        size_t n = dhcp_build(message, sizeof message, DHCP_DISCOVER, xid, our_mac, 0, 0, "aureon");
        if (!net_udp_send(0xffffffffu, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, message, n) ||
            !dhcp_wait(xid, DHCP_OFFER, DHCP_OFFER, &offer) || offer.server == 0) {
            continue;
        }
        n = dhcp_build(message, sizeof message, DHCP_REQUEST, xid, our_mac, offer.address,
                       offer.server, "aureon");
        if (!net_udp_send(0xffffffffu, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, message, n) ||
            !dhcp_wait(xid, DHCP_ACK, DHCP_NAK, &ack) || ack.type != DHCP_ACK) {
            continue;
        }
        take_lease(&ack, offer.server);
        return true;
    }
    return false;
}

bool net_dhcp(void)
{
    if (!present) {
        return false;
    }
    mutex_lock(&dhcp_mutex);
    const struct net_config before = config;
    const uint64_t end_before = lease.address != 0 ? lease.end : 0;
    const bool ok = get_lease();
    if (ok) {
        lease_was_lost = false;
        unsigned int prefix = 0;
        for (net_ip m = config.netmask; (m & 0x80000000u) != 0; m <<= 1) {
            prefix++;
        }
        char number[FORMAT_DEC_U64_BUFFER_SIZE];
        console_write("[net] DHCP: address ");
        log_ip(config.address);
        format_dec_u64(number, sizeof number, prefix);
        console_putc('/');
        console_write(number);
        console_write(", gateway ");
        log_ip(config.gateway);
        console_write(", DNS ");
        log_ip(config.dns);
        format_dec_u64(number, sizeof number, (lease.end - lease.start) / 1000);
        console_write(", lease ");
        console_write(number);
        console_write(" s\n");
    } else {
        /* What we had, for as long as we had it. */
        set_address(before.address);
        lease.address = end_before != 0 ? before.address : 0;
        console_write("[net] DHCP: no answer; keeping address ");
        log_ip(config.address);
        console_putc('\n');
    }
    mutex_unlock(&dhcp_mutex);
    return ok;
}

/* RFC 2131, 4.4.5: from half of the lease on, ask the server that gave it
 * for more time; from seven eighths on, any server; at its end, or when
 * refused, the address is no longer ours. */
static void renew_lease_if_due(void)
{
    if ((lease.address == 0 && !lease_was_lost) || now_ms() < lease.renew_at) {
        return;
    }
    mutex_lock(&dhcp_mutex);
    const uint64_t now = now_ms();
    if (lease.address != 0 && now >= lease.renew_at) {
        static uint8_t message[DHCP_BUILD_SIZE];
        const uint32_t xid = random_u32();
        const size_t n = dhcp_build(message, sizeof message, DHCP_REQUEST, xid, our_mac,
                                    lease.address, 0, "aureon");
        const bool any = now >= lease.start + (lease.end - lease.start) / 8 * 7;
        struct dhcp_reply reply = {0};
        const bool answered = now < lease.end &&
                              net_udp_send(any ? 0xffffffffu : lease.server, DHCP_CLIENT_PORT,
                                           DHCP_SERVER_PORT, message, n) &&
                              dhcp_wait(xid, DHCP_ACK, DHCP_NAK, &reply);
        if (answered && reply.type == DHCP_ACK && reply.address != 0) {
            take_lease(&reply, reply.server != 0 ? reply.server : lease.server);
            lease.renewals++;
        } else if (answered || now >= lease.end) {
            set_address(0);
            lease.address = 0;
            lease_was_lost = true;
            console_write("[net] DHCP: the lease ended; asking for a new address\n");
        } else {
            /* Again after half of what is left, a second at least. */
            const uint64_t left = lease.end - now;
            lease.renew_at = now + (left / 2 > 1000 ? left / 2 : 1000);
        }
    }
    if (lease_was_lost) {
        lease_was_lost = !get_lease();
        lease.renew_at = lease_was_lost ? now_ms() + LEASE_RETRY_MS : lease.renew_at;
    }
    mutex_unlock(&dhcp_mutex);
}

bool net_lease(uint32_t *seconds_left, uint32_t *renewals)
{
    mutex_lock(&dhcp_mutex);
    const uint64_t now = now_ms();
    const bool have = lease.address != 0 && now < lease.end;
    *seconds_left = have ? (uint32_t)((lease.end - now) / 1000) : 0;
    *renewals = lease.renewals;
    mutex_unlock(&dhcp_mutex);
    return have;
}

/* ---- DNS ------------------------------------------------------------------- */

/* One lookup, with `message` (DNS_MESSAGE_MAX bytes) for the query and the
 * answer. */
static enum net_lookup lookup(uint8_t *message, const char *name, net_ip server, uint16_t port,
                              net_ip *ip)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        /* Id and port each at random, and apart: a forged answer has to
         * guess both (32 bits, not the 16 of one number). */
        const uint16_t id = (uint16_t)random_u32();
        const uint16_t local_port = (uint16_t)(49152 + random_below(16384));
        const size_t n = dns_build_query(message, DNS_MESSAGE_MAX, id, name);
        if (n == 0) {
            return NET_LOOKUP_BAD_NAME;
        }
        if (!net_udp_send(server, local_port, port, message, n)) {
            continue;
        }
        const uint64_t until = now_ms() + 2000;
        while (now_ms() < until) {
            net_ip from;
            uint16_t from_port;
            const long got = net_udp_receive(local_port, message, DNS_MESSAGE_MAX, until - now_ms(),
                                             &from, &from_port);
            if (got <= 0 || from != server || from_port != port) {
                continue;
            }
            switch (dns_parse_answer(message, (size_t)got, id, ip)) {
            case DNS_FOUND:
                return NET_LOOKUP_FOUND;
            case DNS_NO_ADDRESS:
                return NET_LOOKUP_NO_ADDRESS;
            case DNS_NO_NAME:
                return NET_LOOKUP_NO_NAME;
            case DNS_FAILED:
                return NET_LOOKUP_FAILED;
            case DNS_MALFORMED:
                break; /* someone else's: keep waiting */
            }
        }
    }
    return NET_LOOKUP_NO_ANSWER;
}

enum net_lookup net_lookup(const char *name, net_ip server, uint16_t port, net_ip *ip)
{
    if (net_parse_ip(name, ip)) {
        return NET_LOOKUP_FOUND;
    }
    if (!present) {
        return NET_LOOKUP_NO_ANSWER;
    }
    /* Its own buffer for each caller: programs on several CPUs look names
     * up at once, and the stack's lock is let go between send and receive. */
    uint8_t *message = kmalloc(DNS_MESSAGE_MAX);
    if (message == NULL) {
        return NET_LOOKUP_NO_ANSWER;
    }
    const enum net_lookup result =
        lookup(message, name, server != 0 ? server : config.dns, port, ip);
    kfree(message);
    return result;
}

const char *net_lookup_error(enum net_lookup result)
{
    switch (result) {
    case NET_LOOKUP_FOUND:
        return "found";
    case NET_LOOKUP_NO_ADDRESS:
        return "no IPv4 address";
    case NET_LOOKUP_NO_NAME:
        return "no such name";
    case NET_LOOKUP_FAILED:
        return "the DNS server failed";
    case NET_LOOKUP_NO_ANSWER:
        return "no answer from the DNS server";
    case NET_LOOKUP_BAD_NAME:
        return "not a valid name";
    }
    return "unknown error";
}
