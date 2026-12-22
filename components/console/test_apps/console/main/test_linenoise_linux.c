/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "linenoise/linenoise.h"
#include "unity.h"

static ssize_t read_eof(int fd, void *buf, size_t len)
{
    return 0;
}

/* Run linenoise with stdin fed by a pipe pre-filled with `input` and stdout
 * discarded. Returns the time spent in linenoise(), in milliseconds. */
static int run_linenoise(const char *input, linenoise_read_bytes_fn read_fn)
{
    int in_pipe[2];
    TEST_ASSERT_EQUAL(0, pipe(in_pipe));
    TEST_ASSERT_EQUAL(strlen(input), write(in_pipe[1], input, strlen(input)));

    int saved_stdin = dup(STDIN_FILENO);
    int saved_stdout = dup(STDOUT_FILENO);
    int null_fd = open("/dev/null", O_WRONLY);
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(null_fd, STDOUT_FILENO);

    linenoiseSetDumbMode(0);
    linenoiseSetReadFunction(read_fn);

    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    linenoiseFree(linenoise("> "));
    clock_gettime(CLOCK_MONOTONIC, &end);

    linenoiseSetReadFunction(read);
    dup2(saved_stdin, STDIN_FILENO);
    dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdin);
    close(saved_stdout);
    close(null_fd);
    close(in_pipe[0]);
    close(in_pipe[1]);

    return (end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
}

TEST_CASE("console linenoise cursor position", "[console][ignore]")
{
    /* getColumns() sends two cursor queries. With both replies already
     * buffered, they must be consumed without per-byte delays. */
    const char *replies = "\x1b[2147483647;1R" "\x1b[2147483647;80R" "\n";
    TEST_ASSERT_LESS_THAN(250, run_linenoise(replies, read));

    /* With no reply (the pipe stays open but empty), getCursorPosition()
     * must give up after its 500 ms timeout instead of blocking forever.
     * read_eof only lets the subsequent line editing return immediately. */
    int elapsed = run_linenoise("", read_eof);
    TEST_ASSERT_INT_WITHIN(250, 700, elapsed);
}
