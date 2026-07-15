/* RECEIVER (design B) — block RAID-6 erasure decode over GF(256).
 *
 * In from relay (47002):
 *     'D' | u32 BE seq   | 160B payload
 *     'P' | u32 BE block | 160B parity   (P = XOR of block's K frames)
 *     'Q' | u32 BE block | 160B parity   (Q = XOR of g^i * frame_i)
 * Out to player (47020): u32 BE seq | 160B payload   (harness format)
 *
 * Every data frame is forwarded to the player the instant it arrives (the
 * player keeps first-arrival and judges timing, so holding frames back only
 * risks the deadline). Frames and parities are stored in seq/block-keyed ring
 * buffers with dedup. Whenever a block gains a symbol we try to decode:
 *   - 1 missing data frame, P present  -> XOR reconstruction
 *   - 1 missing data frame, only Q      -> divide out g^i via GF inverse
 *   - 2 missing data frames, P and Q    -> RAID-6 two-erasure formula
 *     Pxy = d_x ^ d_y ; Qxy = g^x d_x ^ g^y d_y
 *     d_x = A*Pxy ^ B*Qxy, d_y = Pxy ^ d_x,
 *     A = g^{y-x}/(g^{y-x} ^ 1), B = g^{-x}/(g^{y-x} ^ 1)   (all in GF(256))
 * Recovered frames are forwarded immediately. >=3 losses in a block of K are
 * unrecoverable by design (a (K+2,K) code corrects at most 2 erasures).
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define PAYLOAD 160
#define K 4
#define FRING 8192          /* frame ring (seq-indexed) */
#define BRING 2048          /* block ring (block-indexed) */

/* GF(256), primitive poly 0x11d, generator g = 2 */
static uint8_t gexp[512], glog[256];
static void gf_init(void) {
    uint16_t x = 1;
    for (int i = 0; i < 255; i++) {
        gexp[i] = (uint8_t)x; glog[x] = (uint8_t)i;
        x <<= 1; if (x & 0x100) x ^= 0x11d;
    }
    for (int i = 255; i < 512; i++) gexp[i] = gexp[i - 255];
    glog[0] = 0;
}
static inline uint8_t gmul(uint8_t a, uint8_t b) {
    if (!a || !b) return 0;
    return gexp[glog[a] + glog[b]];
}
static inline uint8_t ginv(uint8_t a) { return gexp[255 - glog[a]]; } /* a!=0 */

static unsigned char frame_data[FRING][PAYLOAD];
static int64_t frame_tag[FRING];

static unsigned char blk_P[BRING][PAYLOAD], blk_Q[BRING][PAYLOAD];
static int64_t blk_P_tag[BRING], blk_Q_tag[BRING];

static int out_fd;
static struct sockaddr_in player;

static int have_frame(int64_t seq) {
    return seq >= 0 && frame_tag[seq & (FRING - 1)] == seq;
}
static void deliver(int64_t seq, const unsigned char *payload) {
    if (seq < 0 || have_frame(seq)) return;
    int i = seq & (FRING - 1);
    frame_tag[i] = seq;
    memcpy(frame_data[i], payload, PAYLOAD);
    unsigned char out[4 + PAYLOAD];
    uint32_t be = htonl((uint32_t)seq);
    memcpy(out, &be, 4);
    memcpy(out + 4, payload, PAYLOAD);
    sendto(out_fd, out, sizeof out, 0, (struct sockaddr *)&player,
           sizeof player);
}

static int have_P(int64_t blk) { return blk_P_tag[blk & (BRING - 1)] == blk; }
static int have_Q(int64_t blk) { return blk_Q_tag[blk & (BRING - 1)] == blk; }

static void try_decode(int64_t blk) {
    if (blk < 0) return;
    int64_t base = blk * K;
    int miss[K], nmiss = 0;
    for (int i = 0; i < K; i++)
        if (!have_frame(base + i)) miss[nmiss++] = i;
    if (nmiss == 0) return;

    int bi = blk & (BRING - 1);
    if (nmiss == 1) {
        int x = miss[0];
        unsigned char rec[PAYLOAD];
        if (have_P(blk)) {
            memcpy(rec, blk_P[bi], PAYLOAD);
            for (int i = 0; i < K; i++)
                if (i != x)
                    for (int b = 0; b < PAYLOAD; b++)
                        rec[b] ^= frame_data[(base + i) & (FRING - 1)][b];
            deliver(base + x, rec);
        } else if (have_Q(blk)) {
            unsigned char t[PAYLOAD];
            memcpy(t, blk_Q[bi], PAYLOAD);
            for (int i = 0; i < K; i++)
                if (i != x)
                    for (int b = 0; b < PAYLOAD; b++)
                        t[b] ^= gmul(gexp[i],
                                     frame_data[(base + i) & (FRING - 1)][b]);
            uint8_t inv = ginv(gexp[x]); /* multiply by g^{-x} */
            for (int b = 0; b < PAYLOAD; b++) rec[b] = gmul(inv, t[b]);
            deliver(base + x, rec);
        }
    } else if (nmiss == 2 && have_P(blk) && have_Q(blk)) {
        int x = miss[0], y = miss[1]; /* x < y */
        unsigned char Pxy[PAYLOAD], Qxy[PAYLOAD];
        memcpy(Pxy, blk_P[bi], PAYLOAD);
        memcpy(Qxy, blk_Q[bi], PAYLOAD);
        for (int i = 0; i < K; i++) {
            if (i == x || i == y) continue;
            const unsigned char *d = frame_data[(base + i) & (FRING - 1)];
            for (int b = 0; b < PAYLOAD; b++) {
                Pxy[b] ^= d[b];               /* -> d_x ^ d_y */
                Qxy[b] ^= gmul(gexp[i], d[b]); /* -> g^x d_x ^ g^y d_y */
            }
        }
        uint8_t denom = gexp[y - x] ^ 1;      /* nonzero: y-x in 1..K-1 */
        uint8_t A = gmul(gexp[y - x], ginv(denom));
        uint8_t B = gmul(ginv(gexp[x]), ginv(denom));
        unsigned char dx[PAYLOAD], dy[PAYLOAD];
        for (int b = 0; b < PAYLOAD; b++) {
            dx[b] = gmul(A, Pxy[b]) ^ gmul(B, Qxy[b]);
            dy[b] = Pxy[b] ^ dx[b];
        }
        deliver(base + x, dx);
        deliver(base + y, dy);
    }
}

int main(void) {
    gf_init();
    memset(frame_tag, -1, sizeof frame_tag);
    memset(blk_P_tag, -1, sizeof blk_P_tag);
    memset(blk_Q_tag, -1, sizeof blk_Q_tag);

    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in in_addr = {0};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47002);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, (struct sockaddr *)&in_addr, sizeof in_addr) < 0) {
        perror("bind 47002");
        return 1;
    }

    out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&player, 0, sizeof player);
    player.sin_family = AF_INET;
    player.sin_port = htons(47020);
    player.sin_addr.s_addr = inet_addr("127.0.0.1");

    unsigned char buf[2048];
    for (;;) {
        ssize_t n = recvfrom(in_fd, buf, sizeof buf, 0, NULL, NULL);
        if (n < 5 + PAYLOAD) continue;
        uint8_t type = buf[0];
        uint32_t id_be;
        memcpy(&id_be, buf + 1, 4);
        int64_t id = (int64_t)ntohl(id_be);

        if (type == 'D') {
            deliver(id, buf + 5);
            try_decode(id / K);
        } else if (type == 'P') {
            int bi = id & (BRING - 1);
            blk_P_tag[bi] = id;
            memcpy(blk_P[bi], buf + 5, PAYLOAD);
            try_decode(id);
        } else if (type == 'Q') {
            int bi = id & (BRING - 1);
            blk_Q_tag[bi] = id;
            memcpy(blk_Q[bi], buf + 5, PAYLOAD);
            try_decode(id);
        }
    }
    return 0;
}
