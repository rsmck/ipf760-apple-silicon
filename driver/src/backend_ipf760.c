/*
 * ipf760 CUPS backend: deliver the filter's CPCA+GARO stream the way Canon's IOS direct mode does.
 *
 * Canon's own network path (docs/re/spec-transport.md, MIECommonLib.framework):
 *   JobStart @2ebf0 -> caioOpen(mode 0, port flag 0) -> caiolibOpen @13459 -> TCP port 515 -> zJobOpen @13e96,
 *   an RFC 1179 "receive job" with the control file first and the data file sent as a stream of unknown length
 *   (fixed size 125899906843000), then the job bytes unchanged, then close(). Canon never uses port 9100.
 *
 * URI:  ipf760://host[:port][/queue]      defaults: port 515, queue "Canon" (zJobOpen @13f5e)
 * Test hooks: IPF760_TEST_HOST and IPF760_TEST_PID replace gethostname() and getpid().
 *
 * Differences from Canon, on purpose:
 *   - a non-zero LPD ack is an error here (Canon reads the byte and ignores it);
 *   - connect failures and a refused "receive job" are retried every 10 s until the job is cancelled
 *     (Canon retries IOS_JobOpen while the error is not fatal, startJob_ForGARODirectMode @ac30);
 *   - no CPCA status polling over UDP 47545 (Canon polls when a 500 ms send times out); a send here blocks.
 */
#include <cups/backend.h>
#include <cups/cups.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define LPD_PORT 515
#define QUEUE_DEFAULT "Canon"
#define FAKE_SIZE "125899906843000"

static volatile sig_atomic_t canceled;

static void on_term(int sig)
{
    (void)sig;
    canceled = 1;
}

static int send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n > 0) {
        ssize_t w = send(fd, c, n, 0);
        if (w < 0) {
            if (errno == EINTR && !canceled)
                continue;
            return -1;
        }
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

/* One LPD command and its 1-byte ack (zCommand @153e9). Returns the ack, or -1 on a socket error. */
static int command(int fd, const char *buf, size_t len)
{
    unsigned char ack;
    if (send_all(fd, buf, len) < 0)
        return -1;
    for (;;) {
        ssize_t r = recv(fd, &ack, 1, 0);
        if (r == 1)
            return ack;
        if (r < 0 && errno == EINTR && !canceled)
            continue;
        return -1;
    }
}

static int connect_to(const char *host, int port)
{
    char service[16];
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *res, *ai;
    int fd = -1;
    snprintf(service, sizeof service, "%d", port);
    if (getaddrinfo(host, service, &hints, &res) != 0)
        return -1;
    for (ai = res; ai && fd < 0; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
    return fd;
}

int main(int argc, char *argv[])
{
    char scheme[32], user[64], host[256], resource[512];
    char name[32], cf[512], cmd[600];
    const char *uri, *env, *queue;
    int port, pid, fd, in = 0, ack, cflen;
    struct sigaction sa;
    static char buf[1 << 16];
    long long total = 0;
    ssize_t n;

    if (argc == 1) {
        puts("network ipf760 \"Unknown\" \"Canon iPF760 (LPD, Canon IOS order)\"");
        return CUPS_BACKEND_OK;
    }
    if (argc < 6 || argc > 7) {
        fprintf(stderr, "Usage: %s job-id user title copies options [file]\n", argv[0]);
        return CUPS_BACKEND_FAILED;
    }
    uri = cupsBackendDeviceURI(argv);
    if (!uri || httpSeparateURI(HTTP_URI_CODING_ALL, uri, scheme, sizeof scheme, user, sizeof user,
                                host, sizeof host, &port, resource, sizeof resource) < HTTP_URI_STATUS_OK
        || !host[0]) {
        fprintf(stderr, "ERROR: bad device URI \"%s\", expected ipf760://host[:port][/queue]\n", uri ? uri : "");
        return CUPS_BACKEND_STOP;
    }
    if (port <= 0)
        port = LPD_PORT;
    queue = resource[0] == '/' && resource[1] ? resource + 1 : QUEUE_DEFAULT;
    if (strlen(queue) > 128 || strpbrk(queue, " \t\n\r")) {
        fputs("ERROR: bad queue name in device URI\n", stderr);
        return CUPS_BACKEND_STOP;
    }

    if (argc == 7 && (in = open(argv[6], O_RDONLY)) < 0) {
        fprintf(stderr, "ERROR: cannot open %s: %s\n", argv[6], strerror(errno));
        return CUPS_BACKEND_FAILED;
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);   /* caiolibCreate @13391: sigaction(SIGPIPE, SIG_IGN) */

    /* zJobOpen @14026-14074: gethostname() cut to 31 chars, getpid() % 1000 */
    if ((env = getenv("IPF760_TEST_HOST")) != NULL)
        snprintf(name, sizeof name, "%s", env);
    else if (gethostname(name, sizeof name) != 0)
        snprintf(name, sizeof name, "localhost");
    name[31] = 0;
    pid = (env = getenv("IPF760_TEST_PID")) != NULL ? atoi(env) : (int)getpid();
    pid %= 1000;

    /* zJobOpen @140ab, @140dd, @14169, @141a0 */
    cflen = snprintf(cf, sizeof cf, "H%s\nPMacUser\nJuntitled\nldfA%03d%s\nUdfA%03d%s\nNuntitled\n",
                     name, pid, name, pid, name);

    for (;;) {
        if (canceled)
            return CUPS_BACKEND_OK;
        fprintf(stderr, "STATE: +connecting-to-device\nINFO: Connecting to %s:%d\n", host, port);
        fd = connect_to(host, port);
        if (fd >= 0) {
            int len = snprintf(cmd, sizeof cmd, "\002%s\n", queue);
            ack = command(fd, cmd, (size_t)len);
            if (ack == 0)
                break;
            fprintf(stderr, "INFO: printer did not accept the job (ack %d), retrying in 10 s\n", ack);
            close(fd);
        } else {
            fprintf(stderr, "INFO: cannot connect to %s:%d (%s), retrying in 10 s\n", host, port, strerror(errno));
        }
        sleep(10);
    }
    fputs("STATE: -connecting-to-device\n", stderr);

    {
        int len = snprintf(cmd, sizeof cmd, "\002%d cfA%03d%s\n", cflen, pid, name);
        if ((ack = command(fd, cmd, (size_t)len)) != 0 || (ack = command(fd, cf, (size_t)cflen + 1)) != 0) {
            fprintf(stderr, "ERROR: printer refused the control file (ack %d)\n", ack);
            close(fd);
            return CUPS_BACKEND_FAILED;
        }
        len = snprintf(cmd, sizeof cmd, "\003" FAKE_SIZE " dfA%03d%s\n", pid, name);
        if ((ack = command(fd, cmd, (size_t)len)) != 0) {
            fprintf(stderr, "ERROR: printer refused the data file (ack %d)\n", ack);
            close(fd);
            return CUPS_BACKEND_FAILED;
        }
    }

    fputs("INFO: Sending print data\n", stderr);
    while (!canceled && (n = read(in, buf, sizeof buf)) != 0) {
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "ERROR: reading print data: %s\n", strerror(errno));
            close(fd);
            return CUPS_BACKEND_FAILED;
        }
        if (send_all(fd, buf, (size_t)n) < 0) {
            if (canceled)
                break;
            fprintf(stderr, "ERROR: sending print data after %lld bytes: %s\n", total, strerror(errno));
            close(fd);
            return CUPS_BACKEND_FAILED;
        }
        total += n;
    }
    close(fd);   /* caiolibClose @145a5: the job ends with a plain close, no reply is read */
    if (canceled) {
        fputs("INFO: job canceled\n", stderr);
        return CUPS_BACKEND_OK;
    }
    fprintf(stderr, "INFO: Sent %lld bytes\n", total);
    return CUPS_BACKEND_OK;
}
