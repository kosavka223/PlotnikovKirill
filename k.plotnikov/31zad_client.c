/* Homework 31 client. Sends either arbitrary text or chunks like "1111\n" / "22222\n".
 * RANDOM mode pauses after chunks; FAST mode never pauses intentionally.
 * Example: ./31zad_client 1 4 50 random
 *          ./31zad_client 2 5 50 fast
 * Solaris: gcc -std=c99 -Wall -Wextra 31zad_client.c -o 31zad_client -lsocket -lnsl -lrt
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_CHUNK 80

static long get_number(const char *s, long min, long max)
{
    char *end;
    long val;
    errno = 0;
    val = strtol(s, &end, 10);
    if (errno || !*s || *end || val < min || val > max) {
        fprintf(stderr, "Expected number from %ld to %ld\n", min, max);
        exit(1);
    }
    return val;
}

static int write_all(int fd, const char *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

static void random_pause(void)
{
    struct timespec req, remain;
    int ms;

    /* Only RANDOM client sleeps. A few pauses are intentionally longer. */
    if (rand() % 18 == 0)
        ms = 60 + rand() % 111;  /* 60..170 ms */
    else
        ms = 1 + rand() % 25;    /* 1..25 ms */
    req.tv_sec = 0;
    req.tv_nsec = (long)ms * 1000000L;
    while (nanosleep(&req, &remain) == -1 && errno == EINTR)
        req = remain;
}

int main(int argc, char **argv)
{
    struct sockaddr_un addr;
    struct timespec now;
    char block[MAX_CHUNK + 2];
    char symbol;
    long size, count, i;
    int fd, use_random, chunk_mode, rc = 0, j;
    unsigned char input[4096];
    ssize_t n;
    unsigned int seed;

    chunk_mode = (argc == 5 &&
                  (strcmp(argv[4], "random") == 0 ||
                   strcmp(argv[4], "fast") == 0));
    size = 0;
    count = 0;
    symbol = 0;
    use_random = 0;

    if (chunk_mode) {
        if (strlen(argv[1]) != 1 || argv[1][0] < 32 || argv[1][0] > 126) {
            fprintf(stderr, "Specify one printable ASCII character\n");
            return 1;
        }
        symbol = argv[1][0];
        size = get_number(argv[2], 1, MAX_CHUNK);
        count = get_number(argv[3], 1, 100000);
        use_random = strcmp(argv[4], "random") == 0;
    }
    if (clock_gettime(CLOCK_REALTIME, &now) != 0)
        now.tv_nsec = 0;
    seed = (unsigned int)((unsigned long)now.tv_nsec ^ (unsigned long)getpid());
    srand(seed);
    signal(SIGPIPE, SIG_IGN);

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (snprintf(addr.sun_path, sizeof(addr.sun_path),
                 "/tmp/hw31_%lu.sock", (unsigned long)getuid()) >=
        (int)sizeof(addr.sun_path)) {
        fprintf(stderr, "Socket path too long\n");
        return 1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("connect (start server first)");
        close(fd);
        return 1;
    }

    if (chunk_mode) {
        memset(block, symbol, (size_t)size);
        block[size] = '\n';
        for (i = 0; i < count; ++i) {
            if (write_all(fd, block, (size_t)size + 1) == -1) {
                perror("send chunk");
                rc = 1;
                break;
            }
            if (use_random && i + 1 < count)
                random_pause();
        }
    } else if (argc > 1) {
        /* Original task-31 mode: send text as arguments. */
        for (j = 1; j < argc; ++j) {
            if (write_all(fd, argv[j], strlen(argv[j])) == -1 ||
                write_all(fd, j == argc - 1 ? "\n" : " ", 1) == -1) {
                perror("send text");
                rc = 1;
                break;
            }
        }
    } else {
        /* Original task-31 mode: stdin until Ctrl+D. */
        while ((n = read(STDIN_FILENO, input, sizeof(input))) != 0) {
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || write_all(fd, (const char *)input, (size_t)n) == -1) {
                perror("send stdin");
                rc = 1;
                break;
            }
        }
    }
    close(fd);
    return rc;
}
