/* SENDER (design B) — block Reed-Solomon FEC, RAID-6 P+Q over GF(256).
 *
 * Consecutive frames are grouped into blocks of K. Each frame is forwarded
 * immediately as a data packet; after a block's K-th frame the sender emits
 * two parity packets:
 *     P = XOR of the K payloads                 (coefficient g^0 for all)
 *     Q = XOR of g^i * payload_i                 (i = index within block)
 * P and Q together form a (K+2, K) MDS code, so the receiver can rebuild
 * ANY two lost frames of the block. This is fundamentally different from the
 * pairwise-XOR-piggyback design: recovery is per-block and handles two
 * arbitrary erasures, at the cost of parity latency (a block's parity is only
 * available K frames after the block began).
 *
 * Wire format to relay (47001), all our own design:
 *     'D' | u32 BE seq   | 160B payload            (165 bytes)
 *     'P' | u32 BE block | 160B parity             (165 bytes)
 *     'Q' | u32 BE block | 160B parity             (165 bytes)
 * Overhead: (K+2)/K packets of equal size = 1.55x raw at K=4 (cap 2.0x).
 *
 * build: make    (harness kills us at run end; forever loop is fine)
 */
#include <arpa/inet.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define PAYLOAD 160
#define K 4 /* frames per FEC block */

/* GF(256) with primitive polynomial 0x11d, generator g = 2 */
static uint8_t gexp[512], glog[256];
static void gf_init(void) {
    uint16_t x = 1;
    for (int i = 0; i < 255; i++) {
        gexp[i] = (uint8_t)x;
        glog[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11d;
    }
    for (int i = 255; i < 512; i++) gexp[i] = gexp[i - 255];
    glog[0] = 0;
}
static inline uint8_t gmul(uint8_t a, uint8_t b) {
    if (!a || !b) return 0;
    return gexp[glog[a] + glog[b]];
}

int main(void) {
    gf_init();

    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in in_addr = {0};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47010);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(in_fd, (struct sockaddr *)&in_addr, sizeof in_addr) < 0) {
        perror("bind 47010");
        return 1;
    }

    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in relay = {0};
    relay.sin_family = AF_INET;
    relay.sin_port = htons(47001);
    relay.sin_addr.s_addr = inet_addr("127.0.0.1");

    unsigned char in_buf[2048];
    unsigned char block[K][PAYLOAD]; /* payloads of the current block */
    unsigned char pkt[1 + 4 + PAYLOAD];

    for (;;) {
        ssize_t n = recvfrom(in_fd, in_buf, sizeof in_buf, 0, NULL, NULL);
        if (n < 4 + PAYLOAD) continue;

        uint32_t seq_be;
        memcpy(&seq_be, in_buf, 4);
        uint32_t seq = ntohl(seq_be);
        const unsigned char *cur = in_buf + 4;
        uint32_t blk = seq / K;
        int idx = (int)(seq % K);

        /* forward the data frame immediately */
        pkt[0] = 'D';
        memcpy(pkt + 1, in_buf, 4); /* seq, big-endian passthrough */
        memcpy(pkt + 5, cur, PAYLOAD);
        sendto(out_fd, pkt, 5 + PAYLOAD, 0, (struct sockaddr *)&relay,
               sizeof relay);

        memcpy(block[idx], cur, PAYLOAD);

        if (idx == K - 1) {
            /* block complete: emit P and Q */
            unsigned char P[PAYLOAD], Q[PAYLOAD];
            memcpy(P, block[0], PAYLOAD);
            for (int b = 0; b < PAYLOAD; b++) Q[b] = block[0][b]; /* g^0 = 1 */
            for (int i = 1; i < K; i++)
                for (int b = 0; b < PAYLOAD; b++) {
                    P[b] ^= block[i][b];
                    Q[b] ^= gmul(gexp[i], block[i][b]);
                }
            uint32_t blk_be = htonl(blk);
            pkt[0] = 'P';
            memcpy(pkt + 1, &blk_be, 4);
            memcpy(pkt + 5, P, PAYLOAD);
            sendto(out_fd, pkt, 5 + PAYLOAD, 0, (struct sockaddr *)&relay,
                   sizeof relay);
            pkt[0] = 'Q';
            memcpy(pkt + 5, Q, PAYLOAD);
            sendto(out_fd, pkt, 5 + PAYLOAD, 0, (struct sockaddr *)&relay,
                   sizeof relay);
        }
    }
    return 0;
}
