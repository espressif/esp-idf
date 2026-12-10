/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Public API for the FreeRTOS Linux cooperative syscall layer.
 *
 * This header is included by the VFS component (and any other component
 * that needs to call the cooperative I/O functions directly).
 *
 * The functions behave like their libc counterpart. When called from a
 * FreeRTOS task, a call which would block (blocking FD, i.e. O_NONBLOCK not
 * set, and no MSG_DONTWAIT) waits cooperatively for the FD to be ready
 * instead of blocking the scheduler. The file status flags of the FD are
 * never modified.
 *
 * Internal helpers live in linux_port_coop_internal.h.
 */

#pragma once

#include <stddef.h>
#include <sys/types.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <poll.h>
#include <signal.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Cooperative read — waits cooperatively while the FD is not ready.
 *
 * @param fd    File descriptor to read from.
 * @param buf   Destination buffer.
 * @param count Maximum number of bytes to read.
 * @return Number of bytes read on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_read(int fd, void *buf, size_t count);

/**
 * @brief Cooperative write — on a blocking FD, waits cooperatively until all the data is written.
 *
 * @param fd    File descriptor to write to.
 * @param buf   Source buffer.
 * @param count Number of bytes to write.
 * @return Number of bytes written on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_write(int fd, const void *buf, size_t count);

/**
 * @brief Cooperative pread — waits cooperatively while the FD is not ready.
 *
 * @param fd     File descriptor to read from.
 * @param buf    Destination buffer.
 * @param count  Maximum number of bytes to read.
 * @param offset File offset to read from.
 * @return Number of bytes read on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_pread(int fd, void *buf, size_t count, off_t offset);

/**
 * @brief Cooperative pwrite — waits cooperatively while the FD is not ready.
 *
 * @param fd     File descriptor to write to.
 * @param buf    Source buffer.
 * @param count  Number of bytes to write.
 * @param offset File offset to write at.
 * @return Number of bytes written on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_pwrite(int fd, const void *buf, size_t count, off_t offset);

/**
 * @brief Cooperative readv — waits cooperatively while the FD is not ready.
 *
 * @param fd     File descriptor to read from.
 * @param iov    Array of iovec structures describing the buffers.
 * @param iovcnt Number of elements in the iov array.
 * @return Number of bytes read on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_readv(int fd, const struct iovec *iov, int iovcnt);

/**
 * @brief Cooperative writev — on a blocking FD, waits cooperatively until all the data is written.
 *
 * @param fd     File descriptor to write to.
 * @param iov    Array of iovec structures describing the buffers.
 * @param iovcnt Number of elements in the iov array.
 * @return Number of bytes written on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_writev(int fd, const struct iovec *iov, int iovcnt);

/**
 * @brief Cooperative recv — waits cooperatively while the FD is not ready.
 *
 * @param sockfd Socket file descriptor.
 * @param buf    Destination buffer.
 * @param len    Maximum number of bytes to receive.
 * @param flags  recv flags (MSG_PEEK, etc.).
 * @return Number of bytes received on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_recv(int sockfd, void *buf, size_t len, int flags);

/**
 * @brief Cooperative send — on a blocking FD, waits cooperatively until all the data is written.
 *
 * @param sockfd Socket file descriptor.
 * @param buf    Source buffer.
 * @param len    Number of bytes to send.
 * @param flags  send flags (MSG_NOSIGNAL, etc.).
 * @return Number of bytes sent on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_send(int sockfd, const void *buf, size_t len, int flags);

/**
 * @brief Cooperative recvfrom — waits cooperatively while the FD is not ready.
 *
 * @param sockfd   Socket file descriptor.
 * @param buf      Destination buffer.
 * @param len      Maximum number of bytes to receive.
 * @param flags    recv flags.
 * @param src_addr Source address (may be NULL).
 * @param addrlen  Length of source address (may be NULL).
 * @return Number of bytes received on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_recvfrom(int sockfd, void *buf, size_t len, int flags,
                                     struct sockaddr *src_addr, socklen_t *addrlen);

/**
 * @brief Cooperative sendto — on a blocking FD, waits cooperatively until all the data is written.
 *
 * @param sockfd    Socket file descriptor.
 * @param buf       Source buffer.
 * @param len       Number of bytes to send.
 * @param flags     send flags.
 * @param dest_addr Destination address.
 * @param addrlen   Length of destination address.
 * @return Number of bytes sent on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_sendto(int sockfd, const void *buf, size_t len, int flags,
                                   const struct sockaddr *dest_addr, socklen_t addrlen);

/**
 * @brief Cooperative recvmsg — waits cooperatively while the FD is not ready.
 *
 * @param sockfd Socket file descriptor.
 * @param msg    Message header describing buffers and ancillary data.
 * @param flags  recv flags.
 * @return Number of bytes received on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_recvmsg(int sockfd, struct msghdr *msg, int flags);

/**
 * @brief Cooperative sendmsg — on a blocking FD, waits cooperatively until all the data is written.
 *
 * @param sockfd Socket file descriptor.
 * @param msg    Message header describing buffers and ancillary data.
 * @param flags  send flags.
 * @return Number of bytes sent on success, or -1 on error (errno is set).
 */
ssize_t freertos_linux_coop_sendmsg(int sockfd, const struct msghdr *msg, int flags);

/**
 * @brief Cooperative connect — waits cooperatively for the connection to complete.
 *
 * @param sockfd  Socket file descriptor.
 * @param addr    Destination address.
 * @param addrlen Length of destination address.
 * @return 0 on success, or -1 on error (errno is set).
 */
int freertos_linux_coop_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen);

/**
 * @brief Cooperative accept — waits cooperatively while the FD is not ready.
 *
 * @param sockfd  Listening socket file descriptor.
 * @param addr    Peer address (may be NULL).
 * @param addrlen Length of peer address (may be NULL).
 * @return New socket file descriptor on success, or -1 on error (errno is set).
 */
int freertos_linux_coop_accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen);

/**
 * @brief Cooperative select — polls with cooperative yield.
 *
 * @param nfds      Highest-numbered file descriptor plus one.
 * @param readfds   Set of file descriptors to watch for readability (may be NULL).
 * @param writefds  Set of file descriptors to watch for writability (may be NULL).
 * @param exceptfds Set of file descriptors to watch for exceptions (may be NULL).
 * @param timeout   Maximum wait time (NULL for infinite).
 * @return Number of ready descriptors, 0 on timeout, or -1 on error (errno is set).
 */
int freertos_linux_coop_select(int nfds, fd_set *readfds, fd_set *writefds,
                               fd_set *exceptfds, struct timeval *timeout);

/**
 * @brief Cooperative pselect — polls with cooperative yield and signal mask.
 *
 * @param nfds      Highest-numbered file descriptor plus one.
 * @param readfds   Set of file descriptors to watch for readability (may be NULL).
 * @param writefds  Set of file descriptors to watch for writability (may be NULL).
 * @param exceptfds Set of file descriptors to watch for exceptions (may be NULL).
 * @param timeout   Maximum wait time (NULL for infinite).
 * @param sigmask   Signal mask to apply during the wait (may be NULL).
 * @return Number of ready descriptors, 0 on timeout, or -1 on error (errno is set).
 */
int freertos_linux_coop_pselect(int nfds, fd_set *readfds, fd_set *writefds,
                                fd_set *exceptfds, const struct timespec *timeout,
                                const sigset_t *sigmask);

/**
 * @brief Cooperative poll — polls with cooperative yield.
 *
 * @param fds     Array of pollfd structures describing the FDs to watch.
 * @param nfds    Number of elements in the fds array.
 * @param timeout Timeout in milliseconds (-1 for infinite, 0 for non-blocking).
 * @return Number of ready descriptors, 0 on timeout, or -1 on error (errno is set).
 */
int freertos_linux_coop_poll(struct pollfd *fds, nfds_t nfds, int timeout);

#ifdef __cplusplus
}
#endif
