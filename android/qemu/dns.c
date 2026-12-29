/*
 * The T399's name server, 10.0.2.3, asks Android.
 *
 * libslirp would pass the guest's questions on to the server in /etc/resolv.conf, which Android does not
 * have. Instead they come here (android/support/slirp.patch), as they are, and go to Android's resolver. That one
 * knows the networks, a VPN and private DNS.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include <poll.h>
#include <sys/socket.h>
#include <android/multinetwork.h>
#include "qemu/thread.h"

#define MOST 64          /* questions at a time */
#define PATIENCE 15000   /* ms until one is given up */

typedef struct {
    struct sockaddr_in from;
    uint8_t id[2];
    int64_t until;
} Question;

static int server = -1;

static int64_t now(void) { return g_get_monotonic_time() / 1000; }

static void *serve(void *opaque)
{
    struct pollfd fds[MOST + 1] = { { .fd = server, .events = POLLIN } };
    Question asked[MOST + 1];
    uint8_t message[4096];
    int n = 1;

    for (;;) {
        int64_t t;

        poll(fds, n, n > 1 ? 1000 : -1);
        t = now();
        for (int i = n - 1; i > 0; i--) {
            int size = 0, code = 0;

            if (fds[i].revents) {
                size = android_res_nresult(fds[i].fd, &code, message, sizeof(message)); /* closes it */
                if (size >= 12) {
                    memcpy(message, asked[i].id, 2);
                    sendto(server, message, size, 0, (struct sockaddr *)&asked[i].from, sizeof(asked[i].from));
                }
            } else if (t > asked[i].until) {
                android_res_cancel(fds[i].fd);
            } else {
                continue;
            }
            /* Without an answer the guest asks again by itself. */
            fds[i] = fds[--n];
            asked[i] = asked[n];
        }
        if (fds[0].revents) {
            struct sockaddr_in from;
            socklen_t length = sizeof(from);
            ssize_t size = recvfrom(server, message, sizeof(message), MSG_DONTWAIT, (struct sockaddr *)&from, &length);

            if (size >= 12 && n <= MOST) {
                int fd = android_res_nsend(NETWORK_UNSPECIFIED, message, size, 0);

                if (fd >= 0) {
                    fds[n] = (struct pollfd) { .fd = fd, .events = POLLIN };
                    asked[n] = (Question) { .from = from, .id = { message[0], message[1] }, .until = t + PATIENCE };
                    n++;
                }
            }
        }
    }
    return NULL;
}

/* For libslirp: the UDP port on 127.0.0.1 where questions are taken, or 0. */
int lightemu_dns_port(void);
int lightemu_dns_port(void)
{
    static int port;
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t length = sizeof(at);
    QemuThread thread;

    if (server < 0) {
        server = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (server < 0 || bind(server, (struct sockaddr *)&at, sizeof(at)) < 0 ||
            getsockname(server, (struct sockaddr *)&at, &length) < 0) {
            fprintf(stderr, "no name server: %s\n", strerror(errno));
            return 0;
        }
        port = ntohs(at.sin_port);
        qemu_thread_create(&thread, "dns", serve, NULL, QEMU_THREAD_DETACHED);
    }
    return port;
}
