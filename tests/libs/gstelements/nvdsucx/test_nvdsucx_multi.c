/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public num-conns contract: one server sink broadcasts to both clients and
 * observes both completion acknowledgements over OSS UCX. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ucx_io.h"

typedef struct {
    guint16 port;
    gboolean ok;
} Client;

static guint16 free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    guint16 port = 0;
    if (fd < 0)
        return 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static gpointer client_main(gpointer data)
{
    Client *client = data;
    NvDsUcxIO *io = nvds_ucx_io_connect("127.0.0.1", client->port, NULL);
    char bytes[6] = {0};
    char done[5] = {0};
    if (!io)
        return NULL;
    client->ok =
        strcmp(nvds_ucx_io_backend(io), "ucx") == 0 &&
        nvds_ucx_io_recv(io, bytes, sizeof(bytes), NULL) &&
        memcmp(bytes, "frame", sizeof(bytes)) == 0 && nvds_ucx_io_send(io, "ACK", 4, NULL) &&
        nvds_ucx_io_recv(io, done, sizeof(done), NULL) && memcmp(done, "DONE", sizeof(done)) == 0;
    nvds_ucx_io_close(io);
    return NULL;
}

int main(void)
{
    NvDsUcxIO *server;
    Client clients[2] = {0};
    GThread *threads[2];
    char ack[4] = {0};
    GError *err = NULL;
    guint16 port;
    gboolean ok;
    if (!nvds_ucx_have_ucx()) {
        puts("SKIP OSS UCX unavailable");
        return 0;
    }
    g_setenv("MAINSTREAM_UCX_REQUIRE_UCX", "1", TRUE);
    g_setenv("UCX_TLS", "tcp,sm,self", FALSE);
    port = free_port();
    if (!port)
        return 1;
    server = nvds_ucx_io_listen("127.0.0.1", port, 2, NULL);
    if (!server)
        return 1;
    for (guint i = 0; i < 2; i++) {
        clients[i].port = port;
        threads[i] = g_thread_new("ucx-client", client_main, &clients[i]);
    }
    ok = strcmp(nvds_ucx_io_backend(server), "ucx") == 0 &&
         nvds_ucx_io_send(server, "frame", 6, &err) &&
         nvds_ucx_io_recv(server, ack, sizeof(ack), &err) && memcmp(ack, "ACK", sizeof(ack)) == 0 &&
         nvds_ucx_io_send(server, "DONE", 5, &err);
    if (!ok)
        fprintf(stderr, "UCX broadcast error: %s\n", err ? err->message : "ack mismatch");
    g_clear_error(&err);
    for (guint i = 0; i < 2; i++) {
        g_thread_join(threads[i]);
        ok = ok && clients[i].ok;
    }
    nvds_ucx_io_close(server);
    if (!ok)
        fprintf(stderr, "OSS UCX num-conns=2 did not deliver to and acknowledge both clients\n");
    return ok ? 0 : 1;
}
