/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Cooperative syscall interposition for Linux/macOS FreeRTOS simulator.
 *
 * FreeRTOS tasks are pthreads of which only one runs at a time, so a task
 * blocked in the kernel would stall the whole scheduler. The wrappers in this
 * file turn the calls which may block into a cooperative wait: when the call
 * would block, the task yields to the scheduler until the FD is ready.
 *
 * The file status flags of the FDs are never modified: whether a call is
 * blocking is decided per call, from the kernel O_NONBLOCK flag of the FD (as
 * set by the user, whichever way it was set) and MSG_DONTWAIT. Calls made from
 * threads which are not FreeRTOS tasks are passed to libc as-is.
 *
 * This file provides:
 *  - Cooperative I/O primitives (freertos_linux_coop_read/write/recv/...)
 *  - Weak POSIX symbol definitions (read/write/recv/select/poll/...) that VFS
 *    can override with strong definitions
 *  - Sleep wrappers
 *
 * Real libc entry points are resolved via dlsym(RTLD_NEXT, …).
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <poll.h>
#include <dlfcn.h>

#include "linux_port_coop_internal.h"
#include "esp_private/freertos_linux_coop_syscalls.h"

static ssize_t  (*real_read)(int, void *, size_t);
static ssize_t  (*real_write)(int, const void *, size_t);
static ssize_t  (*real_pread)(int, void *, size_t, off_t);
static ssize_t  (*real_pwrite)(int, const void *, size_t, off_t);
static ssize_t  (*real_readv)(int, const struct iovec *, int);
static ssize_t  (*real_writev)(int, const struct iovec *, int);
static ssize_t  (*real_recv)(int, void *, size_t, int);
static ssize_t  (*real_send)(int, const void *, size_t, int);
static ssize_t  (*real_recvfrom)(int, void *, size_t, int,
                                 struct sockaddr *, socklen_t *);
static ssize_t  (*real_sendto)(int, const void *, size_t, int,
                               const struct sockaddr *, socklen_t);
static ssize_t  (*real_recvmsg)(int, struct msghdr *, int);
static ssize_t  (*real_sendmsg)(int, const struct msghdr *, int);
static int      (*real_connect)(int, const struct sockaddr *, socklen_t);
static int      (*real_accept)(int, struct sockaddr *, socklen_t *);
static int      (*real_select)(int, fd_set *, fd_set *, fd_set *,
                               struct timeval *);
static int      (*real_pselect)(int, fd_set *, fd_set *, fd_set *,
                                const struct timespec *, const sigset_t *);
static int      (*real_poll)(struct pollfd *, nfds_t, int);
static int      (*real_nanosleep)(const struct timespec *, struct timespec *);
static int      (*real_fcntl)(int, int, ...);
static off_t    (*real_lseek)(int, off_t, int);

static void __attribute__((constructor)) linux_coop_resolve_all(void)
{
    LINUX_COOP_RESOLVE(read);
    LINUX_COOP_RESOLVE(write);
    LINUX_COOP_RESOLVE(pread);
    LINUX_COOP_RESOLVE(pwrite);
    LINUX_COOP_RESOLVE(readv);
    LINUX_COOP_RESOLVE(writev);
    LINUX_COOP_RESOLVE(recv);
    LINUX_COOP_RESOLVE(send);
    LINUX_COOP_RESOLVE(recvfrom);
    LINUX_COOP_RESOLVE(sendto);
    LINUX_COOP_RESOLVE(recvmsg);
    LINUX_COOP_RESOLVE(sendmsg);
    LINUX_COOP_RESOLVE(connect);
    LINUX_COOP_RESOLVE(accept);
    LINUX_COOP_RESOLVE(select);
    LINUX_COOP_RESOLVE(pselect);
    LINUX_COOP_RESOLVE(poll);
    LINUX_COOP_RESOLVE(nanosleep);
    LINUX_COOP_RESOLVE(fcntl);
    LINUX_COOP_RESOLVE(lseek);
}

/* Whether the user has put the FD in non-blocking mode */
static bool linux_coop_fd_nonblocking(int fd)
{
    const int saved_errno = errno;
    const int flags = real_fcntl(fd, F_GETFL);
    errno = saved_errno;
    return flags >= 0 && (flags & O_NONBLOCK) != 0;
}

/* Whether a call waiting for @p events on the FD would return without blocking */
static bool linux_coop_fd_ready(int fd, short events)
{
    struct pollfd pfd = { .fd = fd, .events = events };
    const int saved_errno = errno;
    const int ret = real_poll(&pfd, 1, 0);
    const bool interrupted = (ret < 0 && errno == EINTR);
    errno = saved_errno;
    /* On error (other than EINTR), let the actual call report it */
    return ret != 0 && !interrupted;
}

static void linux_coop_wait_fd(int fd, short events)
{
    while (!linux_coop_fd_ready(fd, events)) {
        linux_coop_yield(LINUX_COOP_TICK_MS);
    }
}

/*
 * Before a call which may block on the FD: if called from a FreeRTOS task on a
 * blocking FD which is not ready, wait cooperatively until it is ready.
 */
static void linux_coop_wait_if_blocking(int fd, short events)
{
    if (!linux_port_in_freertos_task() ||
            linux_coop_fd_ready(fd, events) ||
            linux_coop_fd_nonblocking(fd)) {
        return;
    }
    linux_coop_wait_fd(fd, events);
}

/*
 * Socket calls can be made non-blocking per call (MSG_DONTWAIT), so they are
 * attempted without blocking and only waited for if they would block.
 */
static bool linux_coop_socket_call_direct(int flags)
{
    return !linux_port_in_freertos_task() || (flags & MSG_DONTWAIT) != 0;
}

/* After a socket call made with MSG_DONTWAIT: returns true if it must be retried */
static bool linux_coop_socket_retry(int sockfd, ssize_t ret, short events)
{
    if (ret >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK) ||
            linux_coop_fd_nonblocking(sockfd)) {
        return false;
    }
    linux_coop_wait_fd(sockfd, events);
    return true;
}

static size_t linux_coop_iov_len(const struct iovec *iov, int iovcnt)
{
    size_t len = 0;
    for (int i = 0; i < iovcnt; i++) {
        len += iov[i].iov_len;
    }
    return len;
}

/* Socket type (SOCK_STREAM, ...) of the FD, or -1 if it is not a socket */
static int linux_coop_socket_type(int fd)
{
    int type;
    socklen_t len = sizeof(type);
    const int saved_errno = errno;
    const int ret = getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len);
    errno = saved_errno;
    return ret == 0 ? type : -1;
}

/*
 * A blocking write returns once all the data is written, which may require the
 * reader to run, while the free space reported by poll() may be smaller than
 * the data. Writes the data following the first @p done bytes in steps which
 * cannot block, waiting cooperatively for free space in between:
 * - stream socket: send() with MSG_DONTWAIT, which sends what fits
 * - pipe, FIFO, terminal: at most PIPE_BUF bytes once poll() reports POLLOUT
 *   (a pipe reports POLLOUT when a whole buffer page is free)
 * Returns the number of bytes written, or -1 if none could be written.
 */
static ssize_t linux_coop_write_steps(int fd, bool stream_socket, const struct iovec *iov, int iovcnt,
                                      size_t done, int flags)
{
    size_t total = done;
    size_t skip = done;
    for (int i = 0; i < iovcnt; i++) {
        if (skip >= iov[i].iov_len) {
            skip -= iov[i].iov_len;
            continue;
        }
        const char *base = (const char *) iov[i].iov_base + skip;
        size_t len = iov[i].iov_len - skip;
        skip = 0;
        while (len > 0) {
            ssize_t n;
            if (stream_socket) {
                n = real_send(fd, base, len, flags | MSG_DONTWAIT);
            } else {
                linux_coop_wait_fd(fd, POLLOUT);
                n = real_write(fd, base, len < PIPE_BUF ? len : PIPE_BUF);
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    linux_coop_wait_fd(fd, POLLOUT);
                    continue;
                }
                return total > 0 ? (ssize_t) total : -1;
            }
            base += n;
            len -= n;
            total += n;
        }
    }
    return (ssize_t) total;
}

static ssize_t linux_coop_writev_blocking(int fd, const struct iovec *iov, int iovcnt)
{
    const size_t total_len = linux_coop_iov_len(iov, iovcnt);
    if (total_len == 0 || !linux_port_in_freertos_task() || linux_coop_fd_nonblocking(fd)) {
        return real_writev(fd, iov, iovcnt);
    }

    const int sock_type = linux_coop_socket_type(fd);
    if (sock_type == SOCK_STREAM) {
        return linux_coop_write_steps(fd, true, iov, iovcnt, 0, 0);
    }
    if (sock_type >= 0) {
        /* Datagram or seqpacket: the message is sent whole or not at all */
        struct msghdr msg = { .msg_iov = (struct iovec *) iov, .msg_iovlen = iovcnt };
        ssize_t ret;
        do {
            ret = real_sendmsg(fd, &msg, MSG_DONTWAIT);
        } while (linux_coop_socket_retry(fd, ret, POLLOUT));
        return ret;
    }

    const int saved_errno = errno;
    const bool seekable = real_lseek(fd, 0, SEEK_CUR) >= 0;
    errno = saved_errno;
    if (seekable || total_len <= PIPE_BUF) {
        /* Seekable FDs (files, block devices) do not wait for a reader. Writes of
         * at most PIPE_BUF bytes are atomic and fit in the space reported by POLLOUT. */
        linux_coop_wait_fd(fd, POLLOUT);
        return real_writev(fd, iov, iovcnt);
    }
    return linux_coop_write_steps(fd, false, iov, iovcnt, 0, 0);
}

/* After a send on a blocking stream socket which sent part of the data: send the rest */
static ssize_t linux_coop_send_rest(int sockfd, const struct iovec *iov, int iovcnt, ssize_t sent, int flags)
{
    if (sent < 0 || (size_t) sent >= linux_coop_iov_len(iov, iovcnt) ||
            linux_coop_socket_type(sockfd) != SOCK_STREAM || linux_coop_fd_nonblocking(sockfd)) {
        return sent;
    }
    return linux_coop_write_steps(sockfd, true, iov, iovcnt, (size_t) sent, flags);
}

ssize_t freertos_linux_coop_read(int fd, void *buf, size_t count)
{
    linux_coop_wait_if_blocking(fd, POLLIN);
    return real_read(fd, buf, count);
}

ssize_t freertos_linux_coop_write(int fd, const void *buf, size_t count)
{
    const struct iovec iov = { .iov_base = (void *) buf, .iov_len = count };
    return linux_coop_writev_blocking(fd, &iov, 1);
}

ssize_t freertos_linux_coop_pread(int fd, void *buf, size_t count, off_t offset)
{
    linux_coop_wait_if_blocking(fd, POLLIN);
    return real_pread(fd, buf, count, offset);
}

ssize_t freertos_linux_coop_pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    linux_coop_wait_if_blocking(fd, POLLOUT);
    return real_pwrite(fd, buf, count, offset);
}

ssize_t freertos_linux_coop_readv(int fd, const struct iovec *iov, int iovcnt)
{
    linux_coop_wait_if_blocking(fd, POLLIN);
    return real_readv(fd, iov, iovcnt);
}

ssize_t freertos_linux_coop_writev(int fd, const struct iovec *iov, int iovcnt)
{
    return linux_coop_writev_blocking(fd, iov, iovcnt);
}

ssize_t freertos_linux_coop_recv(int sockfd, void *buf, size_t len, int flags)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_recv(sockfd, buf, len, flags);
    }
    ssize_t ret;
    do {
        ret = real_recv(sockfd, buf, len, flags | MSG_DONTWAIT);
    } while (linux_coop_socket_retry(sockfd, ret, POLLIN));
    return ret;
}

ssize_t freertos_linux_coop_send(int sockfd, const void *buf, size_t len, int flags)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_send(sockfd, buf, len, flags);
    }
    ssize_t ret;
    do {
        ret = real_send(sockfd, buf, len, flags | MSG_DONTWAIT);
    } while (linux_coop_socket_retry(sockfd, ret, POLLOUT));
    const struct iovec iov = { .iov_base = (void *) buf, .iov_len = len };
    return linux_coop_send_rest(sockfd, &iov, 1, ret, flags);
}

ssize_t freertos_linux_coop_recvfrom(int sockfd, void *buf, size_t len, int flags,
                                     struct sockaddr *src_addr, socklen_t *addrlen)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_recvfrom(sockfd, buf, len, flags, src_addr, addrlen);
    }
    ssize_t ret;
    do {
        ret = real_recvfrom(sockfd, buf, len, flags | MSG_DONTWAIT, src_addr, addrlen);
    } while (linux_coop_socket_retry(sockfd, ret, POLLIN));
    return ret;
}

ssize_t freertos_linux_coop_sendto(int sockfd, const void *buf, size_t len, int flags,
                                   const struct sockaddr *dest_addr, socklen_t addrlen)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_sendto(sockfd, buf, len, flags, dest_addr, addrlen);
    }
    ssize_t ret;
    do {
        ret = real_sendto(sockfd, buf, len, flags | MSG_DONTWAIT, dest_addr, addrlen);
    } while (linux_coop_socket_retry(sockfd, ret, POLLOUT));
    const struct iovec iov = { .iov_base = (void *) buf, .iov_len = len };
    return linux_coop_send_rest(sockfd, &iov, 1, ret, flags);
}

ssize_t freertos_linux_coop_recvmsg(int sockfd, struct msghdr *msg, int flags)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_recvmsg(sockfd, msg, flags);
    }
    ssize_t ret;
    do {
        ret = real_recvmsg(sockfd, msg, flags | MSG_DONTWAIT);
    } while (linux_coop_socket_retry(sockfd, ret, POLLIN));
    return ret;
}

ssize_t freertos_linux_coop_sendmsg(int sockfd, const struct msghdr *msg, int flags)
{
    if (linux_coop_socket_call_direct(flags)) {
        return real_sendmsg(sockfd, msg, flags);
    }
    ssize_t ret;
    do {
        ret = real_sendmsg(sockfd, msg, flags | MSG_DONTWAIT);
    } while (linux_coop_socket_retry(sockfd, ret, POLLOUT));
    /* Ancillary data, if any, was sent with the first part */
    return linux_coop_send_rest(sockfd, msg->msg_iov, (int) msg->msg_iovlen, ret, flags);
}

int freertos_linux_coop_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    linux_coop_wait_if_blocking(sockfd, POLLIN);
    return real_accept(sockfd, addr, addrlen);
}

int freertos_linux_coop_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen)
{
    const int flags = real_fcntl(sockfd, F_GETFL);
    if (!linux_port_in_freertos_task() || flags < 0 || (flags & O_NONBLOCK) != 0) {
        return real_connect(sockfd, addr, addrlen);
    }

    /* A blocking connect() cannot be made non-blocking per call: the socket is
     * switched to non-blocking mode for the duration of the call only. */
    while (1) {
        real_fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);
        const int ret = real_connect(sockfd, addr, addrlen);
        const int saved_errno = errno;
        real_fcntl(sockfd, F_SETFL, flags);
        errno = saved_errno;

        if (ret == 0) {
            return 0;
        }
        if (errno == EAGAIN) {
            /* AF_UNIX: the listen backlog is full, a blocking connect() waits */
            linux_coop_yield(LINUX_COOP_TICK_MS);
            continue;
        }
        if (errno != EINPROGRESS) {
            return -1;
        }
        break;
    }

    linux_coop_wait_fd(sockfd, POLLOUT);
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0) {
        return -1;
    }
    if (so_err != 0) {
        errno = so_err;
        return -1;
    }
    return 0;
}

int freertos_linux_coop_select(int nfds, fd_set *readfds, fd_set *writefds,
                               fd_set *exceptfds, struct timeval *timeout)
{
    long timeout_ms = -1;
    if (timeout != NULL) {
        timeout_ms = (long)timeout->tv_sec * 1000 +
                     (timeout->tv_usec + 999) / 1000;
    }
    if (!linux_port_in_freertos_task() || timeout_ms == 0) {
        return real_select(nfds, readfds, writefds, exceptfds, timeout);
    }

    /* real_select() mutates the fd_sets in place (clears them, then sets bits
     * for ready descriptors). To keep polling the same descriptors across
     * iterations we must snapshot the caller's sets and restore them on every
     * loop. */
    fd_set rfds_in, wfds_in, efds_in;
    if (readfds != NULL) {
        rfds_in = *readfds;
    }
    if (writefds != NULL) {
        wfds_in = *writefds;
    }
    if (exceptfds != NULL) {
        efds_in = *exceptfds;
    }

    long waited_ms = 0;
    while (1) {
        if (readfds != NULL) {
            *readfds = rfds_in;
        }
        if (writefds != NULL) {
            *writefds = wfds_in;
        }
        if (exceptfds != NULL) {
            *exceptfds = efds_in;
        }

        struct timeval zero_tv = {0, 0};
        int ret = real_select(nfds, readfds, writefds, exceptfds, &zero_tv);
        if (ret != 0) {
            return ret;
        }
        if (timeout_ms > 0 && waited_ms >= timeout_ms) {
            return 0;
        }
        linux_coop_yield(LINUX_COOP_TICK_MS);
        waited_ms += LINUX_COOP_TICK_MS;
    }
}

int freertos_linux_coop_pselect(int nfds, fd_set *readfds, fd_set *writefds,
                                fd_set *exceptfds, const struct timespec *timeout,
                                const sigset_t *sigmask)
{
    long timeout_ms = -1;
    if (timeout != NULL) {
        timeout_ms = (long)timeout->tv_sec * 1000 +
                     (timeout->tv_nsec + 999999) / 1000000;
    }
    if (!linux_port_in_freertos_task() || timeout_ms == 0) {
        return real_pselect(nfds, readfds, writefds, exceptfds, timeout, sigmask);
    }

    /* See freertos_linux_coop_select() */
    fd_set rfds_in, wfds_in, efds_in;
    if (readfds != NULL) {
        rfds_in = *readfds;
    }
    if (writefds != NULL) {
        wfds_in = *writefds;
    }
    if (exceptfds != NULL) {
        efds_in = *exceptfds;
    }

    long waited_ms = 0;
    while (1) {
        if (readfds != NULL) {
            *readfds = rfds_in;
        }
        if (writefds != NULL) {
            *writefds = wfds_in;
        }
        if (exceptfds != NULL) {
            *exceptfds = efds_in;
        }

        struct timespec zero_ts = {0, 0};
        int ret = real_pselect(nfds, readfds, writefds, exceptfds, &zero_ts, sigmask);
        if (ret != 0) {
            return ret;
        }
        if (timeout_ms > 0 && waited_ms >= timeout_ms) {
            return 0;
        }
        linux_coop_yield(LINUX_COOP_TICK_MS);
        waited_ms += LINUX_COOP_TICK_MS;
    }
}

int freertos_linux_coop_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    if (!linux_port_in_freertos_task() || timeout == 0) {
        return real_poll(fds, nfds, timeout);
    }

    long waited_ms = 0;
    while (1) {
        int ret = real_poll(fds, nfds, 0);
        if (ret < 0 && errno == EINTR) {
            continue;
        }
        if (ret != 0) {
            return ret;
        }
        if (timeout > 0 && waited_ms >= timeout) {
            return 0;
        }
        linux_coop_yield(LINUX_COOP_TICK_MS);
        waited_ms += LINUX_COOP_TICK_MS;
    }
}

/* These are overridden by strong definitions in VFS when that component
 * is linked.  When VFS is absent the weak versions provide cooperative
 * behaviour directly via real libc. */

__attribute__((weak)) ssize_t read(int fd, void *buf, size_t count)
{
    return freertos_linux_coop_read(fd, buf, count);
}

__attribute__((weak)) ssize_t write(int fd, const void *buf, size_t count)
{
    return freertos_linux_coop_write(fd, buf, count);
}

__attribute__((weak)) ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    return freertos_linux_coop_pread(fd, buf, count, offset);
}

__attribute__((weak)) ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    return freertos_linux_coop_pwrite(fd, buf, count, offset);
}

__attribute__((weak)) ssize_t readv(int fd, const struct iovec *iov, int iovcnt)
{
    return freertos_linux_coop_readv(fd, iov, iovcnt);
}

__attribute__((weak)) ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
{
    return freertos_linux_coop_writev(fd, iov, iovcnt);
}

__attribute__((weak)) ssize_t recv(int sockfd, void *buf, size_t len, int flags)
{
    return freertos_linux_coop_recv(sockfd, buf, len, flags);
}

__attribute__((weak)) ssize_t send(int sockfd, const void *buf, size_t len, int flags)
{
    return freertos_linux_coop_send(sockfd, buf, len, flags);
}

__attribute__((weak)) ssize_t recvfrom(int sockfd, void *buf, size_t len, int flags,
                                       struct sockaddr *src_addr, socklen_t *addrlen)
{
    return freertos_linux_coop_recvfrom(sockfd, buf, len, flags, src_addr, addrlen);
}

__attribute__((weak)) ssize_t sendto(int sockfd, const void *buf, size_t len, int flags,
                                     const struct sockaddr *dest_addr, socklen_t addrlen)
{
    return freertos_linux_coop_sendto(sockfd, buf, len, flags, dest_addr, addrlen);
}

__attribute__((weak)) ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags)
{
    return freertos_linux_coop_recvmsg(sockfd, msg, flags);
}

__attribute__((weak)) ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags)
{
    return freertos_linux_coop_sendmsg(sockfd, msg, flags);
}

__attribute__((weak)) int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen)
{
    return freertos_linux_coop_connect(sockfd, addr, addrlen);
}

__attribute__((weak)) int accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    return freertos_linux_coop_accept(sockfd, addr, addrlen);
}

__attribute__((weak)) int select(int nfds, fd_set *readfds, fd_set *writefds,
                                 fd_set *exceptfds, struct timeval *timeout)
{
    return freertos_linux_coop_select(nfds, readfds, writefds, exceptfds, timeout);
}

__attribute__((weak)) int pselect(int nfds, fd_set *readfds, fd_set *writefds,
                                  fd_set *exceptfds, const struct timespec *timeout,
                                  const sigset_t *sigmask)
{
    return freertos_linux_coop_pselect(nfds, readfds, writefds, exceptfds, timeout, sigmask);
}

__attribute__((weak)) int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    return freertos_linux_coop_poll(fds, nfds, timeout);
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    if (req == NULL) {
        errno = EFAULT;
        return -1;
    }
    if (!linux_port_in_freertos_task()) {
        return real_nanosleep(req, rem);
    }
    if (req->tv_sec < 0 || req->tv_nsec < 0 || req->tv_nsec >= 1000000000) {
        errno = EINVAL;
        return -1;
    }
    if (req->tv_sec == 0 && req->tv_nsec == 0) {
        taskYIELD();
    } else {
        /* Whole ticks, rounded up, plus one for the tick already under way, so the sleep is
         * never shorter than asked. */
        uint64_t ticks = (uint64_t)req->tv_sec * configTICK_RATE_HZ
                         + ((uint64_t)req->tv_nsec * configTICK_RATE_HZ + 999999999) / 1000000000
                         + 1;
        vTaskDelay(ticks < portMAX_DELAY ? (TickType_t)ticks : portMAX_DELAY);
    }
    if (rem) {
        rem->tv_sec = 0;
        rem->tv_nsec = 0;
    }
    return 0;
}

unsigned int sleep(unsigned int seconds)
{
    struct timespec req = { .tv_sec = seconds };
    struct timespec rem = { 0 };
    if (nanosleep(&req, &rem) == 0) {
        return 0;
    }
    return rem.tv_sec + (rem.tv_nsec > 0);
}

int usleep(useconds_t usec)
{
    struct timespec req = {
        .tv_sec = usec / 1000000,
        .tv_nsec = (long)(usec % 1000000) * 1000,
    };
    return nanosleep(&req, NULL);
}
