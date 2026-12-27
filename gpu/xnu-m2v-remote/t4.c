// SPDX-License-Identifier: GPL-2.0-or-later
// t4: a renderer that answers with what is not the protocol (proto.h). The library says the renderer is gone, and writes
// and reads no memory that is not an answer's. With client.c, under AddressSanitizer (build.sh check).
//
// Each case is a process of its own (a process has one renderer): it opens a device on a renderer that takes the
// message and sends the case's bytes for an answer. The first case's answer is the protocol's, and gives a device.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "xnu_m2v.h"
#include "proto.h"

enum { DEVICE = 10, NO_DEVICE = 20 };
static int fails;

static void run(const char *what, int want, uint64_t req, uint64_t len, const void *bytes, size_t n) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }; socklen_t sl = sizeof sa;
    if (ls < 0 || bind(ls, (void *)&sa, sizeof sa) || listen(ls, 1) || getsockname(ls, (void *)&sa, &sl)) { perror("t4: listen"); exit(2); }
    pid_t pid = fork();
    if (pid < 0) { perror("t4: fork"); exit(2); }
    if (!pid) {
        char addr[32]; snprintf(addr, sizeof addr, "127.0.0.1:%u", ntohs(sa.sin_port));
        setenv("XM2V_REMOTE", addr, 1);
        _exit(xm2v_device_open("", "", "") ? DEVICE : NO_DEVICE);
    }
    int c = accept(ls, 0, 0);
    uint8_t msg[sizeof(struct xr_hdr) + 16]; struct xr_hdr h;	// device_open: the device's id and the version
    if (c < 0 || recv(c, msg, sizeof msg, MSG_WAITALL) != sizeof msg) { perror("t4: the library's message"); exit(2); }
    memcpy(&h, msg, sizeof h);
    struct xr_ans a = { req ? req : h.req, len };
    if (send(c, &a, sizeof a, 0) != sizeof a || send(c, bytes, n, 0) != (ssize_t)n) { perror("t4: send"); exit(2); }
    int st; waitpid(pid, &st, 0);	// the connection stays open: the process ends by what it made of the answer
    close(c); close(ls);
    bool ok = WIFEXITED(st) && WEXITSTATUS(st) == want;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { fails++; printf("      the process ended with %s %d\n", WIFEXITED(st) ? "status" : "signal", WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st)); }
}

int main(void) {
    uint64_t one = 1; uint8_t b[64]; memset(b, 'B', sizeof b);
    run("an answer of the protocol opens the device", DEVICE, 0, 8, &one, 8);
    run("an answer whose length wraps the size of its memory", NO_DEVICE, 0, ~0ull - 6, b, sizeof b);
    run("a notification without token and value", NO_DEVICE, XR_CALLBACK, 0, b, 0);
    return fails != 0;
}
