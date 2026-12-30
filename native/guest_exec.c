#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0x414c5202u
#define FILTER 0x80000000u
#define LIMIT (2u * 1024 * 1024)

static char args[65536];
static char *argv[257];
static unsigned char input[LIMIT], output[2][LIMIT + 1];

static void transfer(int fd, void *memory, size_t size, int sending) {
    unsigned char *p = memory;
    while (size) {
        ssize_t n = sending ? write(fd, p, size) : read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(1);
        p += n;
        size -= n;
    }
}

static int64_t now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) _exit(1);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void respond(int port, uint32_t reason, uint32_t code, const uint32_t sizes[2]) {
    uint32_t response[] = {htonl(MAGIC), htonl(reason), htonl(code), htonl(sizes[0]), htonl(sizes[1])};
    transfer(port, response, sizeof response, 1);
    for (int i = 0; i < 2; i++) transfer(port, output[i], sizes[i], 1);
}

static void execute(int port, uint32_t length, uint32_t timeout, int filter) {
    int in, writer = -1;
    if (filter) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) || fcntl(fds[1], F_SETFL, O_NONBLOCK)) _exit(1);
        in = fds[0];
        writer = fds[1];
    } else {
        in = memfd_create("stdin", MFD_CLOEXEC);
        if (in < 0) _exit(1);
        transfer(in, input, length, 1);
        if (lseek(in, 0, SEEK_SET) != 0) _exit(1);
    }
    int pipes[2][2];
    if (pipe2(pipes[0], O_CLOEXEC) || pipe2(pipes[1], O_CLOEXEC)) _exit(1);
    int64_t deadline = now() + timeout;
    pid_t child = fork();
    if (child < 0) _exit(1);
    if (!child) {
        signal(SIGPIPE, SIG_DFL);
        if (setsid() < 0 || dup2(in, 0) < 0 || dup2(pipes[0][1], 1) < 0 ||
            dup2(pipes[1][1], 2) < 0) _exit(126);
        execv(argv[0], argv);
        int err = errno;
        const char *message = strerror(err);
        write(2, message, strlen(message));
        _exit(err == ENOENT ? 127 : 126);
    }
    close(in);
    int pidfd = syscall(SYS_pidfd_open, child, 0);
    if (pidfd < 0) _exit(1);
    struct pollfd watch[3] = {{pipes[0][0], POLLIN, 0}, {pipes[1][0], POLLIN, 0}, {pidfd, POLLIN, 0}};
    uint32_t sizes[2] = {0, 0}, reason = 0;
    for (int i = 0; i < 2; i++) close(pipes[i][1]);
    if (filter && write(writer, input, length) != (ssize_t)length) reason = 4;
    while (!reason && (watch[0].fd >= 0 || watch[1].fd >= 0 || watch[2].fd >= 0)) {
        int64_t remaining = deadline - now();
        if (remaining <= 0) {
            reason = 1;
            break;
        }
        if (poll(watch, 3, remaining) < 0) {
            if (errno == EINTR) continue;
            _exit(1);
        }
        if (watch[2].revents) {
            kill(-child, SIGKILL);
            watch[2].fd = -1;
        }
        for (int i = 0; i < 2; i++) {
            if (!watch[i].revents) continue;
            ssize_t n = read(watch[i].fd, output[i] + sizes[i], LIMIT + 1 - sizes[i]);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) _exit(1);
            if (!n) watch[i].fd = -1;
            sizes[i] += n;
            if (sizes[i] > LIMIT) {
                sizes[i] = LIMIT;
                reason = 2;
            }
        }
        if (reason || writer < 0) continue;
        if (sizes[1] || watch[0].fd < 0 || watch[2].fd < 0) {
            reason = 4;
            break;
        }
        if (!watch[0].revents) continue;
        unsigned char *end = memchr(output[0], '\n', sizes[0]);
        if (!end) continue;
        if (end != output[0] + sizes[0] - 1) {
            reason = 4;
            break;
        }
        respond(port, 3, 0, sizes);
        sizes[0] = 0;
        uint32_t header[4];
        for (;;) {
            transfer(port, header, sizeof header, 0);
            if (ntohl(header[0]) != MAGIC || header[1]) _exit(1);
            if (header[2] || ntohl(header[3]) != UINT32_MAX) break;
            sync();
            respond(port, 0, 0, sizes);
        }
        length = ntohl(header[2]);
        timeout = ntohl(header[3]);
        if (ntohl(header[0]) != MAGIC || header[1] || length > 4096 || !timeout || timeout > 900000) _exit(1);
        deadline = now() + timeout;
        if (!length) {
            close(writer);
            writer = -1;
        } else {
            transfer(port, input, length, 0);
            if (write(writer, input, length) != (ssize_t)length) reason = 4;
        }
    }
    if (writer >= 0) close(writer);
    if (reason) {
        kill(-child, SIGKILL);
        kill(child, SIGKILL);
    }
    close(pidfd);
    for (int i = 0; i < 2; i++) close(pipes[i][0]);
    int status;
    while (waitpid(child, &status, 0) < 0) if (errno != EINTR) _exit(1);
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    uint32_t code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    respond(port, reason, code, sizes);
}

int frame_server(void);

int main(int argc, char **parameters) {
    if (argc != 2) return 2;
    if (!strcmp(parameters[1], "--frame")) return frame_server();
    signal(SIGPIPE, SIG_IGN);
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0)) return 1;
    int port = -1;
    for (int i = 0; i < 100 && port < 0; i++) {
        port = open(parameters[1], O_RDWR | O_CLOEXEC);
        if (port < 0) usleep(20000);
    }
    if (port < 0) return errno;
    uint32_t hello = htonl(MAGIC);
    transfer(port, &hello, sizeof hello, 1);
    for (;;) {
        uint32_t header[4];
        transfer(port, header, sizeof header, 0);
        if (ntohl(header[0]) != MAGIC) return 1;
        uint32_t size = ntohl(header[1]), length = ntohl(header[2]), timeout = ntohl(header[3]);
        int filter = (size & FILTER) != 0;
        size &= ~FILTER;
        if (filter && (!length || length > 4096)) return 1;
        if (!size && !length && !timeout) return 0;
        if (!size || size > sizeof args || length > LIMIT || !timeout || timeout > 900000) return 1;
        transfer(port, args, size, 0);
        if (args[0] != '/' || args[size - 1]) return 1;
        size_t count = 0;
        for (char *p = args; p < args + size; p += strlen(p) + 1) {
            if (count == 256) return 1;
            argv[count++] = p;
        }
        argv[count] = NULL;
        transfer(port, input, length, 0);
        execute(port, length, timeout, filter);
    }
}
