// The hand mouse's hand, from UDP (handview.h).
#include "handview.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define SIZE (4 + 4 + 4 * 4 + 21 * 3 * 4)

static int sock = -1;
static HandView latest;
static int have;

void handview_init(int port) {
    if (port <= 0) return;
    sock = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (sock < 0 || bind(sock, (struct sockaddr *)&a, sizeof a) != 0) {
        fprintf(stderr, "hand view: UDP %d: %s; the hand mouse's hand isn't drawn\n", port, strerror(errno));
        if (sock >= 0) close(sock);
        sock = -1;
    }
}

const HandView *handview_latest(uint64_t now, uint64_t max_age_ns) {
    uint8_t b[512];
    ssize_t n;
    while (sock >= 0 && (n = recv(sock, b, sizeof b, 0)) > 0) {
        if (n != SIZE || memcmp(b, "XDK1", 4)) continue;
        latest.state = b[4], latest.flags = b[5];
        memcpy(&latest.pinch_i, b + 8, 4), memcpy(&latest.pinch_m, b + 12, 4);
        memcpy(&latest.pinch_on, b + 16, 4), memcpy(&latest.pinch_off, b + 20, 4);
        memcpy(latest.joints, b + 24, sizeof latest.joints);
        latest.at = now; // came since the last call: a frame at most
        have = 1;
    }
    if (!have || latest.state == HAND_OFF || now - latest.at > max_age_ns) return NULL;
    return &latest;
}
