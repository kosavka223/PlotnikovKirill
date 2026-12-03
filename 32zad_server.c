/* Homework 32: Unix domain socket, multiple clients, POSIX AIO.
 * The server reads asynchronously (aio_read), without select/poll.
 * Received bytes from all clients are printed immediately in one common stream.
 * Client newline separators visually delimit 4/5-character chunks.
 * Stops automatically after the specified number of clients disconnect.
 * On exit: only total execution time and average receiving speed are shown.
 *
 * Solaris: gcc -std=c99 -Wall -Wextra 32zad_server.c -o 32zad_server -lsocket -lnsl -lrt
 */
#if defined(__sun)
#define __EXTENSIONS__ 1
#endif
#define _POSIX_C_SOURCE 200809L

#include <aio.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#if defined(__sun)
#include <sys/file.h>
#define SOCKET_ASYNC FASYNC
#else
#define SOCKET_ASYNC O_ASYNC
#endif

#define MAX_CLIENTS 32
#define MAX_LINE_BYTES 256

typedef struct {
    int fd;
    int reading;
    unsigned char byte;
    char line[MAX_LINE_BYTES + 1];
    size_t line_used;
    struct aiocb request;
} Client;

static Client clients[MAX_CLIENTS];
static char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static volatile sig_atomic_t notified = 1;
static volatile sig_atomic_t stopping = 0;
static unsigned long ones = 0, twos = 0, chars_received = 0;
static unsigned long lines_printed = 0;
static unsigned int connected_clients = 0, finished_clients = 0;
static unsigned int expected_clients = 2;
static struct timespec started_at;
static struct timespec first_byte_at;
static struct timespec last_byte_at;
static int has_bytes = 0;
/* Wall-clock span of output and cumulative time actually spent in write(). */
static struct timespec first_output_at;
static struct timespec last_output_at;
static int has_output = 0;
static double write_seconds = 0.0;

static double elapsed_seconds(const struct timespec *from,
                              const struct timespec *to)
{
    return (double)(to->tv_sec - from->tv_sec) +
           (double)(to->tv_nsec - from->tv_nsec) / 1000000000.0;
}

static void on_ready(int sig)
{
    (void)sig;
    notified = 1;
}

static void on_stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static void remove_socket(void)
{
    if (socket_path[0])
        unlink(socket_path);
}

static int handler(int signo, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = fn;
    return sigaction(signo, &sa, NULL);
}

/* Print complete client lines in one write, so output rows remain 1111 / 22222. */
static void flush_client_line(Client *c)
{
    size_t done = 0;
    struct timespec before, after;
    int timed = 0;
    if (c->line_used == 0)
        return;

    timed = clock_gettime(CLOCK_MONOTONIC, &before) == 0;
    while (done < c->line_used) {
        ssize_t n = write(STDOUT_FILENO, c->line + done,
                          c->line_used - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            perror("stdout");
            break;
        }
        done += (size_t)n;
    }
    if (timed && clock_gettime(CLOCK_MONOTONIC, &after) == 0) {
        write_seconds += elapsed_seconds(&before, &after);
        if (done == c->line_used) {
            if (!has_output) {
                first_output_at = before;
                has_output = 1;
            }
            last_output_at = after;
            ++lines_printed;
        }
    }
    c->line_used = 0;
}

static void close_client(Client *c)
{
    if (c->line_used) {
        if (c->line[c->line_used - 1] != '\n')
            c->line[c->line_used++] = '\n';
        flush_client_line(c);
    }
    if (c->fd >= 0) {
        close(c->fd);
        ++finished_clients;
    }
    c->fd = -1;
    c->reading = 0;
}

/* THIS IS THE MAIN ASYNCHRONOUS OPERATION. */
static int queue_read(Client *c)
{
    memset(&c->request, 0, sizeof(c->request));
    c->request.aio_fildes = c->fd;
    c->request.aio_buf = &c->byte;
    c->request.aio_nbytes = 1;
    c->request.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
    c->request.aio_sigevent.sigev_signo = SIGUSR1;

    if (aio_read(&c->request) == -1) {
        perror("aio_read");
        return -1;
    }
    c->reading = 1;
    return 0;
}

static void accept_all(int listener)
{
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        int i;

        if (fd < 0) {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                perror("accept");
            return;
        }

        if (connected_clients >= expected_clients) {
            close(fd);
            continue;
        }

        for (i = 0; i < MAX_CLIENTS && clients[i].fd != -1; ++i)
            ;
        if (i == MAX_CLIENTS) {
            fprintf(stderr, "Too many clients\n");
            close(fd);
            continue;
        }

        /* The listening socket is nonblocking; the connected one is used by AIO. */
        {
            int flags = fcntl(fd, F_GETFL, 0);
            if (flags == -1 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == -1) {
                perror("client fcntl");
                close(fd);
                continue;
            }
        }
        clients[i].fd = fd;
        ++connected_clients;
        clients[i].reading = 0;
        clients[i].line_used = 0;
        if (queue_read(&clients[i]) == -1)
            close_client(&clients[i]);
    }
}

static void output_byte(Client *c, unsigned char ch)
{
    struct timespec now;
    ch = (unsigned char)toupper(ch);

    if (ch != '\n') {
        if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
            if (!has_bytes) {
                first_byte_at = now;
                has_bytes = 1;
            }
            last_byte_at = now;
        }
        if (ch == '1') ++ones;
        if (ch == '2') ++twos;
        ++chars_received;
    }

    /* Keep different clients' rows separate, even if AIO completions interleave. */
    if (c->line_used < MAX_LINE_BYTES)
        c->line[c->line_used++] = (char)ch;
    if (ch == '\n' || c->line_used == MAX_LINE_BYTES) {
        if (ch != '\n' && c->line_used <= MAX_LINE_BYTES)
            c->line[c->line_used++] = '\n';
        flush_client_line(c);
    }
}

static void collect_completed(void)
{
    int i;
    for (i = 0; i < MAX_CLIENTS; ++i) {
        Client *c = &clients[i];
        int err;
        ssize_t n;

        if (c->fd < 0 || !c->reading)
            continue;

        err = aio_error(&c->request);
        if (err == EINPROGRESS)
            continue;
        if (err < 0) {
            perror("aio_error");
            close_client(c);
            continue;
        }

        n = aio_return(&c->request);
        c->reading = 0;
        if (err != 0 || n <= 0) {
            if (err != 0)
                fprintf(stderr, "AIO error: %s\n", strerror(err));
            close_client(c);
            continue;
        }

        output_byte(c, c->byte);
        if (queue_read(c) == -1)
            close_client(c);
    }
}

int main(int argc, char **argv)
{
    struct sockaddr_un addr;
    sigset_t blocked, original, waitmask;
    int listener, flags, i;
    struct timespec finished_at;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [number-of-clients: 1..32]\n", argv[0]);
        return 1;
    }
    if (argc == 2) {
        char *end;
        long n;
        errno = 0;
        n = strtol(argv[1], &end, 10);
        if (errno || *end || n < 1 || n > MAX_CLIENTS) {
            fprintf(stderr, "Clients count must be 1..32\n");
            return 1;
        }
        expected_clients = (unsigned int)n;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &started_at) != 0) {
        perror("clock_gettime");
        return 1;
    }

    for (i = 0; i < MAX_CLIENTS; ++i)
        clients[i].fd = -1;

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (snprintf(socket_path, sizeof(socket_path),
                 "/tmp/hw32_%lu.sock", (unsigned long)getuid()) >=
        (int)sizeof(socket_path)) {
        fprintf(stderr, "Socket path is too long\n");
        return 1;
    }
    strcpy(addr.sun_path, socket_path);

    sigemptyset(&blocked);
    sigaddset(&blocked, SIGIO);
    sigaddset(&blocked, SIGUSR1);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &blocked, &original) == -1) {
        perror("sigprocmask");
        return 1;
    }
    waitmask = original;
    sigdelset(&waitmask, SIGIO);
    sigdelset(&waitmask, SIGUSR1);
    sigdelset(&waitmask, SIGINT);
    sigdelset(&waitmask, SIGTERM);

    if (handler(SIGIO, on_ready) == -1 ||
        handler(SIGUSR1, on_ready) == -1 ||
        handler(SIGINT, on_stop) == -1 ||
        handler(SIGTERM, on_stop) == -1) {
        perror("sigaction");
        return 1;
    }

    listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 1;
    }

    /* Reject another copy of the server; clean only a stale socket file. */
    {
        int probe = socket(AF_UNIX, SOCK_STREAM, 0);
        if (probe >= 0) {
            if (connect(probe, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                fprintf(stderr, "Server already running. Stop it first.\n");
                close(probe);
                close(listener);
                return 1;
            }
            close(probe);
        }
    }
    unlink(socket_path);
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == -1 ||
        listen(listener, MAX_CLIENTS) == -1) {
        perror("bind/listen");
        close(listener);
        return 1;
    }
    if (atexit(remove_socket) != 0) {
        close(listener);
        return 1;
    }

    flags = fcntl(listener, F_GETFL, 0);
    if (flags < 0 ||
        fcntl(listener, F_SETOWN, getpid()) == -1 ||
        fcntl(listener, F_SETFL, flags | O_NONBLOCK | SOCKET_ASYNC) == -1) {
        perror("async listener fcntl");
        close(listener);
        return 1;
    }

    printf("[SERVER] AIO: waiting for %u clients. Chunks (live):\n",
           expected_clients);
    fflush(stdout);

    /* No poll() / select(): wake only when SIGIO / SIGUSR1 arrives. */
    while (!stopping && finished_clients < expected_clients) {
        if (notified) {
            notified = 0;
            accept_all(listener);
            collect_completed();
        }
        if (!notified && !stopping && finished_clients < expected_clients)
            sigsuspend(&waitmask);
    }

    for (i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].fd >= 0) {
            if (clients[i].reading)
                aio_cancel(clients[i].fd, &clients[i].request);
            close_client(&clients[i]);
        }
    }
    close(listener);
    if (clock_gettime(CLOCK_MONOTONIC, &finished_at) == 0) {
        double run_sec = elapsed_seconds(&started_at, &finished_at);
        /* Average speed = characters received / full execution time. */
        printf("\n[SERVER] Total execution time: %.3f sec\n", run_sec);
        printf("[SERVER] Average speed: %.2f characters/sec\n",
               run_sec > 0.0 ? chars_received / run_sec : 0.0);
    }
    fflush(stdout);
    sigprocmask(SIG_SETMASK, &original, NULL);
    return 0;
}
