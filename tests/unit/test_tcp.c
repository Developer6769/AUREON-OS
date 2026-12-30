/*
 * tests/unit/test_tcp.c - The TCP state machine (kernel/net/tcp.c) under random
 * segments and random calls: a hostile peer that knows every sequence
 * number. The network below it is replaced by this file, whose "waits" move
 * the clock and deliver more segments. After every step the connection
 * table must be consistent, and what tcp_receive() returns must be the
 * bytes that belong at those sequence numbers. ASan and UBSan watch the
 * rest. Included, not linked, to see the table.
 */
#include "kernel/net/tcp.c"

#include "unit_test.h"

#include <stdlib.h>

#define OUR_IP  0x0a00020fu
#define PEER_IP 0x0a000202u

static uint64_t now, random_state = 88172645463325252ull;
static uint8_t out_frame[NIC_FRAME_MAX], reply_frame[NIC_FRAME_MAX];
static size_t blocks, segments_in, segments_out, bytes_checked, established;
static int depth; /* of net_poll_locked(): one level of segments is enough */

static uint32_t rnd(uint32_t below)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return (uint32_t)(random_state >> 20) % below;
}

/* The byte a peer sends at this sequence number. */
static uint8_t pattern(uint32_t sequence)
{
    return (uint8_t)(sequence * 31 + (sequence >> 8));
}

void *kmalloc(size_t size)
{
    if (rnd(50) == 0) {
        return NULL;
    }
    blocks++;
    return malloc(size);
}

void kfree(void *p)
{
    blocks -= p != NULL;
    free(p);
}

uint32_t random_u32(void)
{
    return rnd(4) == 0 ? 0xffffff00u + rnd(256) : rnd(UINT32_MAX); /* near the wrap, often */
}

uint32_t random_below(uint32_t limit)
{
    return rnd(limit);
}

bool net_info(uint8_t mac[6], struct net_config *config)
{
    memset(mac, 2, 6);
    *config = (struct net_config){.address = OUR_IP, .netmask = 0xffffff00u};
    return true;
}

void net_lock(void)
{
}

void net_unlock(void)
{
}

uint64_t net_now_ms(void)
{
    return now;
}

net_ip net_address(void)
{
    return OUR_IP;
}

bool net_next_hop_locked(net_ip ip, uint8_t mac[6])
{
    (void)ip;
    memset(mac, 4, 6);
    return rnd(20) != 0;
}

uint8_t *net_frame_out(void)
{
    return out_frame;
}

uint8_t *net_frame_reply(void)
{
    return reply_frame;
}

bool net_send_ip_frame(uint8_t *frame, const uint8_t mac[6], net_ip destination, uint8_t protocol,
                       size_t payload_size)
{
    (void)mac;
    CHECK_EQ(protocol, NET_PROTO_TCP);
    CHECK_EQ(payload_size <= NIC_FRAME_MAX - NET_ETH_HEADER - NET_IP_HEADER, 1);
    struct net_tcp sent;
    CHECK_EQ(net_tcp_parse(frame + NET_ETH_HEADER + NET_IP_HEADER, payload_size, OUR_IP,
                           destination, &sent),
             1);
    segments_out++;
    return rnd(10) != 0; /* the card is full sometimes */
}

/* What must hold between any two steps. */
static bool consistent(void)
{
    size_t buffers = 0;
    int waiting = 0;
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        const struct connection *c = &connections[i];
        const bool has_buffer = c->state != FREE && c->state != LISTEN;
        buffers += c->buffer != NULL;
        waiting += has_buffer && c->listener >= 0 && !c->accepted;
        if ((c->buffer != NULL) != has_buffer || c->count > BUFFER_SIZE || c->head >= BUFFER_SIZE ||
            seq_before(c->send_next, c->send_unacked) ||
            (has_buffer && c->listener >= 0 && !c->accepted &&
             connections[c->listener].state != LISTEN)) {
            return false;
        }
    }
    return buffers == blocks && waiting <= BACKLOG_MAX;
}

/* One segment from the peer: for a connection there is, mostly, with
 * numbers at or near the ones it expects. */
static void random_segment(void)
{
    static uint8_t segment[NIC_FRAME_MAX];
    struct net_tcp h = {.source_port = (uint16_t)(1000 + rnd(12)),
                        .destination_port = (uint16_t)(80 + rnd(3)),
                        .sequence = random_u32(),
                        .acknowledgment = random_u32(),
                        .window = (uint16_t)(rnd(4) == 0 ? rnd(3) : rnd(65536))};
    static const uint8_t usual[] = {NET_TCP_ACK,
                                    NET_TCP_ACK,
                                    NET_TCP_ACK | NET_TCP_PSH,
                                    NET_TCP_SYN,
                                    NET_TCP_ACK | NET_TCP_FIN,
                                    NET_TCP_SYN | NET_TCP_ACK,
                                    NET_TCP_RST};
    h.flags = rnd(8) == 0 ? (uint8_t)rnd(64) : usual[rnd(sizeof usual)];
    const struct connection *c = &connections[rnd(TCP_CONNECTIONS)];
    if (c->state == LISTEN) {
        h.destination_port = c->local_port;
    } else if (c->state != FREE) {
        h.source_port = c->remote_port;
        h.destination_port = c->local_port;
        static const int32_t off[] = {0, 0, 0, 0, 0, -1, 1, -700, 700, 70000};
        h.sequence = c->receive_next + (uint32_t)off[rnd(10)];
        h.acknowledgment = (rnd(2) != 0 ? c->send_next : c->send_unacked) + (uint32_t)off[rnd(10)];
        if (c->state == SYN_SENT && rnd(3) != 0) {
            h.flags = NET_TCP_SYN | NET_TCP_ACK;
            h.acknowledgment = c->send_next;
        }
    }
    const size_t size = rnd(2) == 0 ? 0 : rnd(OUR_MSS - 3); /* room for the option */
    const uint32_t first = h.sequence + ((h.flags & NET_TCP_SYN) != 0);
    const size_t header = net_tcp_header_size(h.flags); /* a SYN's has the MSS option */
    for (size_t i = 0; i < size; i++) {
        segment[header + i] = pattern(first + (uint32_t)i);
    }
    size_t n =
        net_tcp_build(segment, sizeof segment, PEER_IP, OUR_IP, &h, (uint16_t)rnd(65536), size);
    CHECK_EQ(n != 0, 1);
    if (rnd(30) == 0) {
        segment[rnd((uint32_t)n)] ^= (uint8_t)(1 + rnd(255)); /* damaged: dropped */
    }
    if (rnd(60) == 0) {
        n = rnd((uint32_t)n + 1); /* cut short */
    }
    static const uint8_t mac[6] = {4, 4, 4, 4, 4, 4};
    const struct net_ip_packet ip = {.source = PEER_IP,
                                     .destination = OUR_IP,
                                     .protocol = NET_PROTO_TCP,
                                     .payload = segment,
                                     .payload_size = n};
    segments_in++;
    tcp_input(mac, &ip);
}

void net_poll_locked(void)
{
    if (depth == 0) {
        depth++;
        for (uint32_t n = rnd(4); n > 0; n--) {
            random_segment();
        }
        depth--;
    }
}

void net_wait_locked(void)
{
    now += 1 + rnd(200);
}

static void receive_and_check(int slot)
{
    static uint8_t data[BUFFER_SIZE];
    const struct connection *c = &connections[slot];
    if (c->state == FREE || c->state == LISTEN) {
        return;
    }
    const uint32_t end = c->receive_next - c->fin_received;
    const uint32_t start = end - (uint32_t)c->count; /* the next byte's number */
    const long got = tcp_receive(slot, data, 1 + rnd(sizeof data), rnd(3) * 50);
    bool right = true;
    for (long i = 0; i < got; i++) {
        right &= data[i] == pattern(start + (uint32_t)i);
    }
    CHECK_EQ(right, 1);
    bytes_checked += got > 0 ? (size_t)got : 0;
}

/* A SYN, good but for its addresses, gets no answer and no connection. */
static void test_only_between_hosts(void)
{
    static const net_ip addresses[][2] = {
        {PEER_IP, 0xffffffffu}, {0xffffffffu, OUR_IP}, {0xe0000001u, OUR_IP},
        {OUR_IP, OUR_IP},       {0, OUR_IP},           {PEER_IP, OUR_IP}, /* the last one is good */
    };
    static const uint8_t mac[6] = {4, 4, 4, 4, 4, 4};
    const size_t count = sizeof addresses / sizeof addresses[0];
    const int listener = tcp_listen(80);
    CHECK_EQ(listener >= 0, 1);
    for (size_t i = 0; i < count; i++) {
        for (uint16_t port = 80; port <= 81; port++) { /* 81: closed, so a reset */
            uint8_t segment[64];
            const struct net_tcp h = {
                .source_port = 1000, .destination_port = port, .flags = NET_TCP_SYN};
            const struct net_ip_packet ip = {
                .source = addresses[i][0],
                .destination = addresses[i][1],
                .protocol = NET_PROTO_TCP,
                .payload = segment,
                .payload_size = net_tcp_build(segment, sizeof segment, addresses[i][0],
                                              addresses[i][1], &h, 1460, 0)};
            const size_t before = segments_out;
            tcp_input(mac, &ip);
            CHECK_EQ(segments_out - before, i == count - 1 ? 1u : 0u);
        }
    }
    tcp_close(listener);
}

int main(void)
{
    static uint8_t data[8000];
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        connections[i].listener = -1;
    }
    test_only_between_hosts();
    bool sound = true;
    for (int step = 0; step < 300000 && sound; step++) {
        const int slot = (int)rnd(TCP_CONNECTIONS);
        const bool stream = connections[slot].state != FREE && connections[slot].state != LISTEN &&
                            (connections[slot].listener < 0 || connections[slot].accepted);
        const uint32_t action = rnd(100);
        if (action < 80) {
            random_segment();
        } else if (action < 90) {
            if (stream) {
                receive_and_check(slot);
            }
        } else if (action < 92) {
            if (stream) {
                tcp_send(slot, data, rnd(sizeof data), 500);
            }
        } else if (action < 94) {
            tcp_listen((uint16_t)(80 + rnd(3)));
        } else if (action < 97) {
            established += tcp_accept(slot, rnd(2) * 50) >= 0;
        } else if (action < 98) {
            established += tcp_connect(PEER_IP, (uint16_t)(1000 + rnd(12)), 800) >= 0;
        } else if (stream || rnd(8) == 0) {
            tcp_close(slot);
        }
        now += rnd(20);
        sound = consistent();
        if (!sound) {
            fprintf(stderr, "step %d (action %u): the connection table is inconsistent\n", step,
                    action);
        }
    }
    CHECK_EQ(sound, 1);
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        tcp_close(i);
    }
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        tcp_close(i); /* what a listener's end released */
    }
    CHECK_EQ(blocks, 0u);
    /* The run reached the states it is meant to test. */
    CHECK_EQ(established > 100 && bytes_checked > 100000 && segments_out > 10000, 1);
    fprintf(stderr, "tcp: %zu segments in, %zu out, %zu connections, %zu bytes checked\n",
            segments_in, segments_out, established, bytes_checked);
    UNIT_TEST_MAIN_END("tcp");
}
