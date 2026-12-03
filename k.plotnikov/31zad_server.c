/* Task 31: several clients via Unix domain socket, multiplexed with poll().
 * Text is converted to uppercase and printed to stdout.
 * On Ctrl+C: time and speed for '1', then for '2'.
 * Solaris build: gcc -std=c99 -Wall -Wextra 31zad_server.c -o 31zad_server -lsocket -lnsl
 */
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 64
#define LINE_LIMIT 256

typedef struct {
    char line[LINE_LIMIT + 2];
    size_t used;
} ClientOutput;

static char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static volatile sig_atomic_t stopping = 0;
static unsigned long long count_1 = 0, count_2 = 0;
static int seen_1 = 0, seen_2 = 0;
static struct timespec first_1, last_1, first_2, last_2;

static double seconds_between(const struct timespec *a,
                              const struct timespec *b)
{
    return (double)(b->tv_sec - a->tv_sec) +
           (double)(b->tv_nsec - a->tv_nsec) / 1000000000.0;
}

static void on_stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static void cleanup(void)
{
    if (socket_path[0])
        unlink(socket_path);
}

static int make_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static int write_all(const char *data, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(STDOUT_FILENO, data + done, len - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

/* Keep each client's whole line together, including "1111\n" or "22222\n". */
static void flush_line(ClientOutput *c)
{
    if (!c->used)
        return;
    if (write_all(c->line, c->used) == -1) {
        perror("stdout write");
        stopping = 1;
    }
    c->used = 0;
}

static void push_character(ClientOutput *c, unsigned char byte)
{
    char ch = (char)toupper(byte);
    struct timespec now;

    if (ch == '1' || ch == '2') {
        if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
            if (ch == '1') {
                if (!seen_1) {
                    first_1 = now;
                    seen_1 = 1;
                }
                last_1 = now;
            } else {
                if (!seen_2) {
                    first_2 = now;
                    seen_2 = 1;
                }
                last_2 = now;
            }
        }
        if (ch == '1')
            ++count_1;
        else
            ++count_2;
    }

    c->line[c->used++] = ch;
    if (ch == '\n' || c->used == LINE_LIMIT) {
        if (ch != '\n')
            c->line[c->used++] = '\n';
        flush_line(c);
    }
}

static void disconnect_client(struct pollfd *p, ClientOutput *out)
{
    if (out->used && out->line[out->used - 1] != '\n')
        out->line[out->used++] = '\n';
    flush_line(out);
    if (p->fd >= 0)
        close(p->fd);
    p->fd = -1;
    p->revents = 0;
    out->used = 0;
}

static void read_client(struct pollfd *p, ClientOutput *out)
{
    unsigned char buf[4096];
    ssize_t n, j;

    for (;;) {
        n = read(p->fd, buf, sizeof(buf));
        if (n > 0) {
            for (j = 0; j < n; ++j)
                push_character(out, buf[j]);
            if (stopping)
                return;
        } else if (n == 0) {
            disconnect_client(p, out);
            return;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        } else {
            perror("client read");
            disconnect_client(p, out);
            return;
        }
    }
}

static void accept_clients(int server, struct pollfd *p, ClientOutput *out)
{
    for (;;) {
        int fd = accept(server, NULL, NULL);
        int i;
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                perror("accept");
            return;
        }
        for (i = 1; i <= MAX_CLIENTS && p[i].fd >= 0; ++i)
            ;
        if (i > MAX_CLIENTS || make_nonblocking(fd) == -1) {
            fprintf(stderr, "Client limit reached or fcntl failed\n");
            close(fd);
        } else {
            p[i].fd = fd;
            p[i].events = POLLIN;
            p[i].revents = 0;
            out[i].used = 0;
        }
    }
}

static void report_stats(void)
{
    double t1 = seen_1 ? seconds_between(&first_1, &last_1) : 0.0;
    double t2 = seen_2 ? seconds_between(&first_2, &last_2) : 0.0;

    printf("\n[SERVER] Time for 1: %.6f sec\n", t1);
    printf("[SERVER] Speed for 1: %.2f characters/sec\n",
           t1 > 0.0 ? (double)count_1 / t1 : 0.0);
    printf("[SERVER] Time for 2: %.6f sec\n", t2);
    printf("[SERVER] Speed for 2: %.2f characters/sec\n",
           t2 > 0.0 ? (double)count_2 / t2 : 0.0);
    fflush(stdout);
}

int main(void)
{
    struct sockaddr_un addr;
    struct sigaction sa;
    struct pollfd p[MAX_CLIENTS + 1];
    ClientOutput out[MAX_CLIENTS + 1];
    int server, i, rc;

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (snprintf(socket_path, sizeof(socket_path),
                 "/tmp/hw31_%lu.sock", (unsigned long)getuid()) >=
        (int)sizeof(socket_path)) {
        fprintf(stderr, "Socket path too long\n");
        return 1;
    }
    strcpy(addr.sun_path, socket_path);

    /* Do not silently replace another active task-31 server. */
    {
        int probe = socket(AF_UNIX, SOCK_STREAM, 0);
        if (probe >= 0) {
            if (connect(probe, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                fprintf(stderr, "Another task-31 server is already running\n");
                close(probe);
                return 1;
            }
            close(probe);
        }
    }

    server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0) {
        perror("socket");
        return 1;
    }
    unlink(socket_path);
    if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) == -1 ||
        listen(server, MAX_CLIENTS) == -1 || make_nonblocking(server) == -1) {
        perror("bind/listen/fcntl");
        close(server);
        return 1;
    }
    if (atexit(cleanup) != 0) {
        close(server);
        return 1;
    }

    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    for (i = 0; i <= MAX_CLIENTS; ++i) {
        p[i].fd = -1;
        p[i].events = POLLIN;
        p[i].revents = 0;
        out[i].used = 0;
    }
    p[0].fd = server;
    printf("[SERVER] Task 31 (poll): waiting for clients. Ctrl+C to stop.\n"
           "[SERVER] Incoming chunks (live):\n");
    fflush(stdout);

    while (!stopping) {
        rc = poll(p, MAX_CLIENTS + 1, -1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }
        if (p[0].revents & POLLIN)
            accept_clients(server, p, out);
        for (i = 1; i <= MAX_CLIENTS && !stopping; ++i) {
            if (p[i].fd >= 0 &&
                (p[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
                read_client(&p[i], &out[i]);
        }
    }
    for (i = 1; i <= MAX_CLIENTS; ++i)
        if (p[i].fd >= 0)
            disconnect_client(&p[i], &out[i]);
    close(server);
    report_stats();
    return 0;
}
