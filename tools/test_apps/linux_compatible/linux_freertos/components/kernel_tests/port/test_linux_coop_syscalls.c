/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the cooperative syscall layer of the FreeRTOS Linux port:
 * - calls which are non-blocking from the caller's point of view (O_NONBLOCK,
 *   however it was set, or MSG_DONTWAIT) must return EAGAIN instead of waiting
 *   (see https://github.com/espressif/esp-idf/issues/19321)
 * - blocking calls made from a task must let the other tasks run while waiting
 * - the file status flags of the FDs must not be modified
 */

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/un.h>
#include <sys/uio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

typedef int (*fcntl_fn_t)(int, int, ...);

static ssize_t recvmsg_one_byte(int fd, int flags)
{
    char byte;
    struct iovec iov = { .iov_base = &byte, .iov_len = 1 };
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
    return recvmsg(fd, &msg, flags);
}

TEST_CASE("Linux coop: MSG_DONTWAIT on a blocking socket returns EAGAIN", "[freertos][linux_coop]")
{
    int sv[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));
    char byte;

    errno = 0;
    TEST_ASSERT_EQUAL(-1, recvmsg_one_byte(sv[0], MSG_DONTWAIT | MSG_CMSG_CLOEXEC));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    errno = 0;
    TEST_ASSERT_EQUAL(-1, recv(sv[0], &byte, 1, MSG_DONTWAIT));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    errno = 0;
    TEST_ASSERT_EQUAL(-1, recvfrom(sv[0], &byte, 1, MSG_DONTWAIT, NULL, NULL));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    /* The socket stays blocking for calls without MSG_DONTWAIT */
    TEST_ASSERT_EQUAL(0, fcntl(sv[0], F_GETFL) & O_NONBLOCK);

    close(sv[0]);
    close(sv[1]);
}

TEST_CASE("Linux coop: O_NONBLOCK set with fcntl64 is honoured", "[freertos][linux_coop]")
{
    /* Host libraries built with _FILE_OFFSET_BITS=64 (e.g. libdbus) call fcntl64().
     * Resolve it the way a shared library does to check that it is interposed. */
    fcntl_fn_t fcntl64_fn = (fcntl_fn_t) dlsym(RTLD_DEFAULT, "fcntl64");
    if (fcntl64_fn == NULL) {
        TEST_IGNORE_MESSAGE("fcntl64 not available (glibc < 2.28)");
    }

    int sv[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));

    const int flags = fcntl64_fn(sv[1], F_GETFL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, flags);
    TEST_ASSERT_EQUAL(0, flags & O_NONBLOCK);
    TEST_ASSERT_EQUAL(0, fcntl64_fn(sv[1], F_SETFL, flags | O_NONBLOCK));
    TEST_ASSERT_NOT_EQUAL(0, fcntl(sv[1], F_GETFL) & O_NONBLOCK);

    errno = 0;
    TEST_ASSERT_EQUAL(-1, recvmsg_one_byte(sv[1], MSG_CMSG_CLOEXEC));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    close(sv[0]);
    close(sv[1]);
}

TEST_CASE("Linux coop: non-blocking FD created by a non-interposed call returns EAGAIN", "[freertos][linux_coop]")
{
    /* eventfd() is not interposed, its FD is only known by the kernel */
    const int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    TEST_ASSERT_GREATER_OR_EQUAL(0, efd);

    uint64_t value;
    errno = 0;
    TEST_ASSERT_EQUAL(-1, read(efd, &value, sizeof(value)));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    value = 7;
    TEST_ASSERT_EQUAL(sizeof(value), write(efd, &value, sizeof(value)));
    value = 0;
    TEST_ASSERT_EQUAL(sizeof(value), read(efd, &value, sizeof(value)));
    TEST_ASSERT_EQUAL(7, value);

    close(efd);
}

TEST_CASE("Linux coop: F_DUPFD duplicate keeps the blocking mode", "[freertos][linux_coop]")
{
    int sv[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));
    TEST_ASSERT_EQUAL(0, fcntl(sv[0], F_GETFL) & O_NONBLOCK);

    const int dup_fd = fcntl(sv[0], F_DUPFD_CLOEXEC, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, dup_fd);
    TEST_ASSERT_EQUAL(0, fcntl(dup_fd, F_GETFL) & O_NONBLOCK);

    /* Blocking read on the duplicate: wait cooperatively until data arrives */
    const char out = 'x';
    TEST_ASSERT_EQUAL(1, write(sv[1], &out, 1));
    char in = 0;
    TEST_ASSERT_EQUAL(1, read(dup_fd, &in, 1));
    TEST_ASSERT_EQUAL(out, in);

    close(dup_fd);
    close(sv[0]);
    close(sv[1]);
}

TEST_CASE("Linux coop: O_NONBLOCK set with ioctl(FIONBIO) is honoured", "[freertos][linux_coop]")
{
    int sv[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));

    int on = 1;
    TEST_ASSERT_EQUAL(0, ioctl(sv[0], FIONBIO, &on));
    char byte;
    errno = 0;
    TEST_ASSERT_EQUAL(-1, recv(sv[0], &byte, 1, 0));
    TEST_ASSERT_EQUAL(EAGAIN, errno);

    close(sv[0]);
    close(sv[1]);
}

TEST_CASE("Linux coop: file status flags of new FDs are not modified", "[freertos][linux_coop]")
{
    int fds[2];
    TEST_ASSERT_EQUAL(0, pipe(fds));
    TEST_ASSERT_EQUAL(0, fcntl(fds[0], F_GETFL) & O_NONBLOCK);
    TEST_ASSERT_EQUAL(0, fcntl(fds[1], F_GETFL) & O_NONBLOCK);
    close(fds[0]);
    close(fds[1]);

    const int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, sock);
    TEST_ASSERT_EQUAL(0, fcntl(sock, F_GETFL) & O_NONBLOCK);
    close(sock);

    const int nb_sock = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, nb_sock);
    TEST_ASSERT_NOT_EQUAL(0, fcntl(nb_sock, F_GETFL) & O_NONBLOCK);
    close(nb_sock);
}

typedef struct {
    int pipe_wr;
    int sock_wr;
    volatile int runs;
} writer_args_t;

static void writer_task(void *arg)
{
    writer_args_t *args = (writer_args_t *) arg;
    /* Only runs if the reader waits cooperatively */
    args->runs++;
    vTaskDelay(pdMS_TO_TICKS(20));
    const char byte = 'p';
    if (write(args->pipe_wr, &byte, 1) == 1) {
        vTaskDelay(pdMS_TO_TICKS(20));
        send(args->sock_wr, "s", 1, 0);
    }
    vTaskDelete(NULL);
}

TEST_CASE("Linux coop: blocking read and recv let other tasks run", "[freertos][linux_coop]")
{
    int pipe_fds[2];
    int sv[2];
    TEST_ASSERT_EQUAL(0, pipe(pipe_fds));
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));
    writer_args_t args = { .pipe_wr = pipe_fds[1], .sock_wr = sv[1], .runs = 0 };

    /* Lower priority than the test task: it only runs while the test task is blocked */
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(writer_task, "writer", 4096, &args,
                                          uxTaskPriorityGet(NULL) - 1, NULL));
    char byte = 0;
    TEST_ASSERT_EQUAL(1, read(pipe_fds[0], &byte, 1));
    TEST_ASSERT_EQUAL('p', byte);
    TEST_ASSERT_EQUAL(1, recv(sv[0], &byte, 1, 0));
    TEST_ASSERT_EQUAL('s', byte);
    TEST_ASSERT_EQUAL(1, args.runs);

    vTaskDelay(pdMS_TO_TICKS(10));
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    close(sv[0]);
    close(sv[1]);
}

static void connect_task(void *arg)
{
    const struct sockaddr_un *addr = (const struct sockaddr_un *) arg;
    vTaskDelay(pdMS_TO_TICKS(20));
    const int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (connect(sock, (const struct sockaddr *) addr, sizeof(*addr)) == 0) {
        send(sock, "c", 1, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    close(sock);
    vTaskDelete(NULL);
}

TEST_CASE("Linux coop: blocking accept and connect let other tasks run", "[freertos][linux_coop]")
{
    /* Abstract socket address: nothing is created on the file system */
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1, "idf_coop_test_%d", (int) getpid());

    const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_ASSERT_GREATER_OR_EQUAL(0, listener);
    TEST_ASSERT_EQUAL(0, bind(listener, (struct sockaddr *) &addr, sizeof(addr)));
    TEST_ASSERT_EQUAL(0, listen(listener, 1));

    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(connect_task, "connect", 4096, &addr,
                                          uxTaskPriorityGet(NULL) - 1, NULL));
    const int conn = accept(listener, NULL, NULL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, conn);
    TEST_ASSERT_EQUAL(0, fcntl(conn, F_GETFL) & O_NONBLOCK);
    char byte = 0;
    TEST_ASSERT_EQUAL(1, recv(conn, &byte, 1, 0));
    TEST_ASSERT_EQUAL('c', byte);

    vTaskDelay(pdMS_TO_TICKS(50));
    close(conn);
    close(listener);
}

#define BIG_WRITE_SIZE  (4 * 1024 * 1024)   /* larger than pipe and socket buffers */

typedef struct {
    int fd;
    size_t expected;
    volatile size_t received;
    volatile bool done;
} drain_args_t;

static void drain_task(void *arg)
{
    drain_args_t *args = (drain_args_t *) arg;
    static char buf[4096];
    while (args->received < args->expected) {
        const ssize_t n = read(args->fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        args->received += n;
    }
    args->done = true;
    vTaskDelete(NULL);
}

typedef enum {
    BIG_WRITE_WRITE,
    BIG_WRITE_WRITEV,
    BIG_WRITE_SEND,
} big_write_call_t;

/*
 * A blocking write larger than the free space of the FD must wait cooperatively,
 * so that a lower-priority reader can drain it, and return once all data is written.
 */
static void test_big_write(int rd, int wr, big_write_call_t call)
{
    char *big = calloc(1, BIG_WRITE_SIZE);
    TEST_ASSERT_NOT_NULL(big);
    drain_args_t args = { .fd = rd, .expected = BIG_WRITE_SIZE };
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(drain_task, "drain", 4096, &args,
                                          uxTaskPriorityGet(NULL) - 1, NULL));
    ssize_t ret = -1;
    switch (call) {
    case BIG_WRITE_WRITE:
        ret = write(wr, big, BIG_WRITE_SIZE);
        break;
    case BIG_WRITE_WRITEV: {
        const struct iovec iov[] = {
            { .iov_base = big, .iov_len = 1000 },
            { .iov_base = big + 1000, .iov_len = BIG_WRITE_SIZE - 1000 },
        };
        ret = writev(wr, iov, 2);
        break;
    }
    case BIG_WRITE_SEND:
        ret = send(wr, big, BIG_WRITE_SIZE, 0);
        break;
    }
    TEST_ASSERT_EQUAL(BIG_WRITE_SIZE, ret);
    while (!args.done) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    TEST_ASSERT_EQUAL(BIG_WRITE_SIZE, args.received);
    free(big);
}

TEST_CASE("Linux coop: blocking write larger than a pipe lets a lower-priority reader drain it", "[freertos][linux_coop]")
{
    for (int call = BIG_WRITE_WRITE; call <= BIG_WRITE_WRITEV; call++) {
        int fds[2];
        TEST_ASSERT_EQUAL(0, pipe(fds));
        test_big_write(fds[0], fds[1], call);
        close(fds[0]);
        close(fds[1]);
    }
}

TEST_CASE("Linux coop: blocking write larger than a socket buffer lets a lower-priority reader drain it", "[freertos][linux_coop]")
{
    for (int call = BIG_WRITE_WRITE; call <= BIG_WRITE_SEND; call++) {
        int sv[2];
        TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv));
        test_big_write(sv[0], sv[1], call);
        close(sv[0]);
        close(sv[1]);
    }
}

TEST_CASE("Linux coop: write on a datagram socket sends a single message", "[freertos][linux_coop]")
{
    int sv[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, sv));
    const struct iovec iov[] = {
        { .iov_base = "ab", .iov_len = 2 },
        { .iov_base = "cd", .iov_len = 2 },
    };
    TEST_ASSERT_EQUAL(4, writev(sv[1], iov, 2));
    char buf[8] = { 0 };
    TEST_ASSERT_EQUAL(4, recv(sv[0], buf, sizeof(buf), 0));
    TEST_ASSERT_EQUAL_STRING("abcd", buf);
    close(sv[0]);
    close(sv[1]);
}

TEST_CASE("Linux coop: zero-length write on a full pipe returns immediately", "[freertos][linux_coop]")
{
    int fds[2];
    TEST_ASSERT_EQUAL(0, pipe(fds));

    /* Fill the pipe */
    const int flags = fcntl(fds[1], F_GETFL);
    TEST_ASSERT_EQUAL(0, fcntl(fds[1], F_SETFL, flags | O_NONBLOCK));
    static char buf[4096];
    while (write(fds[1], buf, sizeof(buf)) > 0) {
    }
    TEST_ASSERT_EQUAL(0, fcntl(fds[1], F_SETFL, flags));

    TEST_ASSERT_EQUAL(0, write(fds[1], buf, 0));

    close(fds[0]);
    close(fds[1]);
}
