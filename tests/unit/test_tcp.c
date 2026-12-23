/*
 * tests/unit/test_tcp.c - Host-side test of kernel/tcp.c against a hostile
 * peer, with the network below it replaced: segments with random flags,
 * sizes, numbers and windows, most of them near what the connection
 * expects, arrive whenever TCP looks for frames. Under AddressSanitizer and
 * UndefinedBehaviorSanitizer, so a byte outside a buffer ends the test.
 *
 * Every byte the peer sends is a function of its sequence number, so what
 * tcp_receive() hands out shows whether bytes were lost, doubled or moved.
 */
#include "kernel/tcp.c"

#include "tests/unit/unit_test.h"

#include <stdlib.h>

#define US   0x0a00020fu
#define PEER 0x0a000202u
#define PORT 80

static uint64_t state = 88172645463325252ull, now;
static uint8_t out[NIC_FRAME_MAX], reply[NIC_FRAME_MAX];
static bool honest; /* the peer only answers as it should */
static unsigned long sent, received, established;
static int allocated;

static uint64_t next_random(void)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

/* ---- What tcp.c calls ---------------------------------------------------- */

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
    return US;
}
uint8_t *net_frame_out(void)
{
    return out;
}
uint8_t *net_frame_reply(void)
{
    return reply;
}
void net_wait_locked(void)
{
    now += 1 + next_random() % 200;
}
bool net_info(uint8_t mac[6], struct net_config *config)
{
    memset(mac, 2, 6);
    memset(config, 0, sizeof *config);
    config->address = US;
    return true;
}
bool net_next_hop_locked(net_ip ip, uint8_t mac[6])
{
    (void)ip;
    memset(mac, 4, 6);
    return true;
}
uint32_t random_u32(void)
{
    /* Near the end of the numbers often, so that they wrap. */
    return next_random() % 2 == 0 ? 0xffffffffu - (uint32_t)(next_random() % 5000)
                                  : (uint32_t)next_random();
}
uint32_t random_below(uint32_t bound)
{
    return (uint32_t)(next_random() % bound);
}
void *kmalloc(size_t size)
{
    if (next_random() % 64 == 0) {
        return NULL;
    }
    allocated++;
    return malloc(size);
}
void kfree(void *pointer)
{
    allocated -= pointer != NULL;
    free(pointer);
}

bool net_send_ip_frame(uint8_t *frame, const uint8_t mac[6], net_ip destination, uint8_t protocol,
                       size_t payload_size)
{
    (void)mac;
    struct net_tcp segment;
    CHECK_EQ(protocol, NET_PROTO_TCP);
    CHECK_EQ(payload_size <= NIC_FRAME_MAX - NET_ETH_HEADER - NET_IP_HEADER, 1);
    CHECK_EQ(net_tcp_parse(frame + NET_ETH_HEADER + NET_IP_HEADER, payload_size, US, destination,
                           &segment),
             1);
    sent++;
    return next_random() % 32 != 0;
}

/* ---- The peer ------------------------------------------------------------ */

static uint8_t byte_at(uint32_t sequence)
{
    return (uint8_t)(sequence * 31 + (sequence >> 8));
}

static uint32_t near(uint32_t value)
{
    switch (next_random() % 8) {
    case 0:
        return (uint32_t)next_random();
    case 1:
        return value + (uint32_t)(next_random() % 3000) - 1500;
    case 2:
        return value + (uint32_t)(next_random() % 3) - 1;
    default:
        return value;
    }
}

static void deliver(uint16_t from, uint16_t to, uint8_t flags, uint32_t sequence,
                    uint32_t acknowledgment, uint16_t window_size, uint16_t mss, size_t size)
{
    /* A buffer of the exact size: a read past it is caught. */
    const size_t header = net_tcp_header_size(flags);
    uint8_t *bytes = malloc(header + size);
    for (size_t i = 0; i < size; i++) {
        bytes[header + i] = byte_at(sequence + (uint32_t)i + ((flags & NET_TCP_SYN) != 0));
    }
    const struct net_tcp segment = {.source_port = from,
                                    .destination_port = to,
                                    .sequence = sequence,
                                    .acknowledgment = acknowledgment,
                                    .flags = flags,
                                    .window = window_size};
    const size_t n = net_tcp_build(bytes, header + size, PEER, US, &segment, mss, size);
    CHECK_EQ(n, header + size);
    if (!honest && next_random() % 32 == 0) {
        bytes[next_random() % n] ^= (uint8_t)(1u << next_random() % 8);
    }
    static const uint8_t mac[6] = {4, 4, 4, 4, 4, 4};
    const struct net_ip_packet ip = {.protocol = NET_PROTO_TCP,
                                     .source = PEER,
                                     .destination = US,
                                     .payload = bytes,
                                     .payload_size = n};
    tcp_input(mac, &ip);
    free(bytes);
}

static void check_connections(void)
{
    int buffers = 0;
    for (int i = 0; i < TCP_CONNECTIONS; i++) {
        const struct connection *c = &connections[i];
        buffers += c->buffer != NULL;
        if (c->state == FREE || c->state == LISTEN) {
            continue;
        }
        CHECK_EQ(c->buffer != NULL, 1);
        CHECK_EQ(c->count <= BUFFER_SIZE && c->head < BUFFER_SIZE, 1);
        CHECK_EQ(seq_after_or_equal(c->send_next, c->send_unacked), 1);
    }
    CHECK_EQ(buffers, allocated);
}

void net_poll_locked(void)
{
    for (unsigned int n = (unsigned int)(next_random() % 4); n > 0; n--) {
        const struct connection *c = &connections[next_random() % TCP_CONNECTIONS];
        const uint16_t mss = honest ? 1460 : (uint16_t)next_random();
        if (c->state == FREE) {
            continue;
        }
        if (c->state == LISTEN) {
            deliver((uint16_t)(1024 + next_random() % 16), c->local_port, NET_TCP_SYN, random_u32(),
                    0, 8192, mss, 0);
            continue;
        }
        uint8_t flags = NET_TCP_ACK;
        size_t size = next_random() % 2 == 0 ? next_random() % 1400 : 0;
        uint32_t sequence = c->receive_next;
        uint32_t acknowledgment = c->send_next;
        if (c->state == SYN_SENT) {
            flags |= NET_TCP_SYN;
            sequence = random_u32();
            size = 0;
        }
        uint16_t window_size = 8192;
        if (!honest) {
            if (next_random() % 8 == 0) {
                flags = (uint8_t)next_random();
            }
            flags |= next_random() % 64 == 0 ? NET_TCP_FIN : 0;
            sequence = near(sequence);
            acknowledgment = near(next_random() % 2 == 0 ? c->send_next : c->send_unacked);
            window_size =
                next_random() % 4 == 0 ? (uint16_t)(next_random() % 4) : (uint16_t)next_random();
        }
        deliver(c->remote_port, c->local_port, flags, sequence, acknowledgment, window_size, mss,
                size);
        check_connections();
    }
}

/* ---- The programs above --------------------------------------------------- */

/* The connection's next byte to hand out has this sequence number. */
static uint32_t position(int id)
{
    const struct connection *c = &connections[id];
    return c->receive_next - (uint32_t)c->count - (c->fin_received ? 1 : 0);
}

static void use_connection(int id)
{
    static uint8_t data[20000];
    established++;
    for (unsigned int i = (unsigned int)(next_random() % 12); i > 0; i--) {
        if (next_random() % 3 == 0) {
            const int result = tcp_send(id, data, next_random() % sizeof data, 3000);
            CHECK_EQ(result == TCP_OK || result == TCP_TIMEOUT || result == TCP_RESET ||
                         result == TCP_CLOSED,
                     1);
            if (honest) {
                CHECK_EQ(result == TCP_OK || result == TCP_TIMEOUT, 1);
            }
            continue;
        }
        const size_t size = 1 + next_random() % 9000;
        uint8_t *buffer = malloc(size);
        const uint32_t at = position(id);
        const long got = tcp_receive(id, buffer, size, 500);
        CHECK_EQ(got <= (long)size, 1);
        long wrong = 0;
        for (long k = 0; k < got; k++) {
            wrong += buffer[k] != byte_at(at + (uint32_t)k);
        }
        CHECK_EQ(wrong, 0);
        received += got > 0 ? (unsigned long)got : 0;
        free(buffer);
    }
}

static void rounds(int count)
{
    for (int round = 0; round < count; round++) {
        const int listener = tcp_listen(PORT);
        for (int i = 0; i < 4; i++) {
            const int id =
                next_random() % 2 == 0 ? tcp_connect(PEER, 443, 3000) : tcp_accept(listener, 3000);
            if (id >= 0) {
                use_connection(id);
                tcp_close(id);
            }
        }
        if (listener >= 0) {
            tcp_close(listener);
        }
        check_connections();
        for (int i = 0; i < TCP_CONNECTIONS; i++) {
            CHECK_EQ(connections[i].state, FREE);
        }
        CHECK_EQ(allocated, 0);
    }
}

int main(void)
{
    honest = true;
    rounds(300);
    CHECK_EQ(established > 100 && received > 100000 && sent > 1000, 1);
    honest = false;
    established = received = 0;
    rounds(3000);
    CHECK_EQ(established > 1000 && received > 100000, 1);

    UNIT_TEST_MAIN_END("tcp");
}
