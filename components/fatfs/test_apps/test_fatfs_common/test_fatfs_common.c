/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <sys/time.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <utime.h>
#include "unity.h"
#include "esp_vfs.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "test_fatfs_common.h"
#include "ff.h"

const char* fatfs_test_hello_str = "Hello, World!\n";
const char* fatfs_test_hello_str_utf = "世界，你好！\n";

void test_fatfs_create_file_with_text(const char* name, const char* text)
{
    FILE* f = fopen(name, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_TRUE(fputs(text, f) != EOF);
    TEST_ASSERT_EQUAL(0, fclose(f));
}

void test_fatfs_create_file_with_o_creat_flag(const char* filename)
{
    const int fd = open(filename, O_CREAT|O_WRONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    const int r = pwrite(fd, fatfs_test_hello_str, strlen(fatfs_test_hello_str), 0); //offset=0
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str), r);

    TEST_ASSERT_EQUAL(0, close(fd));
}

void test_fatfs_open_file_with_o_creat_flag(const char* filename)
{
    char buf[32] = { 0 };
    const int fd = open(filename, O_CREAT|O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    int r = pread(fd, buf, sizeof(buf), 0); // it is a regular read() with offset==0
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str), r);

    TEST_ASSERT_EQUAL(0, close(fd));
}

void test_fatfs_overwrite_append(const char* filename)
{
    /* Create new file with 'aaaa' */
    test_fatfs_create_file_with_text(filename, "aaaa");

    /* Append 'bbbb' to file */
    FILE *f_a = fopen(filename, "a");
    TEST_ASSERT_NOT_NULL(f_a);
    TEST_ASSERT_NOT_EQUAL(EOF, fputs("bbbb", f_a));
    TEST_ASSERT_EQUAL(0, fclose(f_a));

    /* Read back 8 bytes from file, verify it's 'aaaabbbb' */
    char buf[10] = { 0 };
    FILE *f_r = fopen(filename, "r");
    TEST_ASSERT_NOT_NULL(f_r);
    TEST_ASSERT_EQUAL(8, fread(buf, 1, 8, f_r));
    TEST_ASSERT_EQUAL_STRING_LEN("aaaabbbb", buf, 8);

    /* Be sure we're at end of file */
    TEST_ASSERT_EQUAL(0, fread(buf, 1, 8, f_r));

    TEST_ASSERT_EQUAL(0, fclose(f_r));

    /* Overwrite file with 'cccc' */
    test_fatfs_create_file_with_text(filename, "cccc");

    /* Verify file now only contains 'cccc' */
    f_r = fopen(filename, "r");
    TEST_ASSERT_NOT_NULL(f_r);
    bzero(buf, sizeof(buf));
    TEST_ASSERT_EQUAL(4, fread(buf, 1, 8, f_r)); // trying to read 8 bytes, only expecting 4
    TEST_ASSERT_EQUAL_STRING_LEN("cccc", buf, 4);
    TEST_ASSERT_EQUAL(0, fclose(f_r));
}

void test_fatfs_fcntl_setfl(const char* filename)
{
    unlink(filename);
    int fd = open(filename, O_RDWR | O_CREAT | O_TRUNC);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    int flags = fcntl(fd, F_GETFL);
    TEST_ASSERT_NOT_EQUAL(-1, flags);
    TEST_ASSERT_EQUAL(O_RDWR, flags & O_ACCMODE);
    TEST_ASSERT_EQUAL(0, flags & O_APPEND);

    /* F_SETFL must not clobber O_ACCMODE when arg is only a status flag. */
    TEST_ASSERT_EQUAL(0, fcntl(fd, F_SETFL, O_APPEND));
    flags = fcntl(fd, F_GETFL);
    TEST_ASSERT_EQUAL(O_RDWR, flags & O_ACCMODE);
    TEST_ASSERT_NOT_EQUAL(0, flags & O_APPEND);

    TEST_ASSERT_EQUAL(4, write(fd, "AAAA", 4));
    TEST_ASSERT_NOT_EQUAL(-1, lseek(fd, 0, SEEK_SET));
    TEST_ASSERT_EQUAL(4, write(fd, "BBBB", 4));
    TEST_ASSERT_EQUAL(0, close(fd));

    char buf[10] = { 0 };
    FILE *f_r = fopen(filename, "r");
    TEST_ASSERT_NOT_NULL(f_r);
    TEST_ASSERT_EQUAL(8, fread(buf, 1, 8, f_r));
    TEST_ASSERT_EQUAL_STRING_LEN("AAAABBBB", buf, 8);
    TEST_ASSERT_EQUAL(0, fclose(f_r));
    unlink(filename);
}

void test_fatfs_read_file(const char* filename)
{
    FILE* f = fopen(filename, "r");
    TEST_ASSERT_NOT_NULL(f);
    char buf[32] = { 0 };
    int cb = fread(buf, 1, sizeof(buf), f);
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str), cb);
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str, buf));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

void test_fatfs_read_file_utf_8(const char* filename)
{
    FILE* f = fopen(filename, "r");
    TEST_ASSERT_NOT_NULL(f);
    char buf[64] = { 0 };   //Doubled buffer size to allow for longer UTF-8 strings
    int cb = fread(buf, 1, sizeof(buf), f);
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str_utf), cb);
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str_utf, buf));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

void test_fatfs_pread_file(const char* filename)
{
    char buf[32] = { 0 };
    const int fd = open(filename, O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    int r = pread(fd, buf, sizeof(buf), 0); // it is a regular read() with offset==0
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str), r);

    memset(buf, 0, sizeof(buf));
    r = pread(fd, buf, sizeof(buf), 1); // offset==1
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str + 1, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str) - 1, r);

    memset(buf, 0, sizeof(buf));
    r = pread(fd, buf, sizeof(buf), 5); // offset==5
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str + 5, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str) - 5, r);

    // regular read() should work now because pread() should not affect the current position in file

    memset(buf, 0, sizeof(buf));
    r = read(fd, buf, sizeof(buf)); // note that this is read() and not pread()
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str), r);

    memset(buf, 0, sizeof(buf));
    r = pread(fd, buf, sizeof(buf), 10); // offset==10
    TEST_ASSERT_EQUAL(0, strcmp(fatfs_test_hello_str + 10, buf));
    TEST_ASSERT_EQUAL(strlen(fatfs_test_hello_str) - 10, r);

    memset(buf, 0, sizeof(buf));
    r = pread(fd, buf, sizeof(buf), strlen(fatfs_test_hello_str) + 1); // offset to EOF
    TEST_ASSERT_EQUAL(0, r);

    TEST_ASSERT_EQUAL(0, close(fd));
}

static void test_pwrite(const char *filename, off_t offset, const char *msg)
{
    const int fd = open(filename, O_WRONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    const off_t current_pos = lseek(fd, 0, SEEK_END); // O_APPEND is not the same - jumps to the end only before write()

    const int r = pwrite(fd, msg, strlen(msg), offset);
    TEST_ASSERT_EQUAL(strlen(msg), r);

    TEST_ASSERT_EQUAL(current_pos, lseek(fd, 0, SEEK_CUR)); // pwrite should not move the pointer

    TEST_ASSERT_EQUAL(0, close(fd));
}

static void test_file_content(const char *filename, const char *msg)
{
    char buf[32] = { 0 };
    const int fd = open(filename, O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    int r = read(fd, buf, sizeof(buf));
    TEST_ASSERT_NOT_EQUAL(-1, r);
    TEST_ASSERT_EQUAL(0, strcmp(msg, buf));

    TEST_ASSERT_EQUAL(0, close(fd));
}

void test_fatfs_pwrite_file(const char *filename)
{
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC);
    TEST_ASSERT_NOT_EQUAL(-1, fd);
    TEST_ASSERT_EQUAL(0, close(fd));

    test_pwrite(filename, 0, "Hello");
    test_file_content(filename, "Hello");

    test_pwrite(filename, strlen("Hello"), ", world!");
    test_file_content(filename, "Hello, world!");
    test_pwrite(filename, strlen("Hello, "), "Dolly");
    test_file_content(filename, "Hello, Dolly!");
}

void test_fatfs_open_max_files(const char* filename_prefix, size_t files_count)
{
    FILE** files = calloc(files_count, sizeof(FILE*));
    for (size_t i = 0; i < files_count; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "%s_%d.txt", filename_prefix, i);
        files[i] = fopen(name, "w");
        TEST_ASSERT_NOT_NULL(files[i]);
    }
    /* close everything and clean up */
    for (size_t i = 0; i < files_count; ++i) {
        fclose(files[i]);
    }
    free(files);
}

void test_fatfs_lseek(const char* filename)
{
    FILE* f = fopen(filename, "wb+");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(11, fprintf(f, "0123456789\n"));
    TEST_ASSERT_EQUAL(0, fseek(f, -2, SEEK_CUR));
    TEST_ASSERT_EQUAL('9', fgetc(f));
    TEST_ASSERT_EQUAL(0, fseek(f, 3, SEEK_SET));
    TEST_ASSERT_EQUAL('3', fgetc(f));
    TEST_ASSERT_EQUAL(0, fseek(f, -3, SEEK_END));
    TEST_ASSERT_EQUAL('8', fgetc(f));
    TEST_ASSERT_EQUAL(0, fseek(f, 3, SEEK_END));
    TEST_ASSERT_EQUAL(14, ftell(f));
    TEST_ASSERT_EQUAL(4, fprintf(f, "abc\n"));
    TEST_ASSERT_EQUAL(0, fseek(f, 0, SEEK_END));
    TEST_ASSERT_EQUAL(18, ftell(f));
    TEST_ASSERT_EQUAL(0, fseek(f, 0, SEEK_SET));
    char buf[20];

    TEST_ASSERT_EQUAL(18, fread(buf, 1, sizeof(buf), f));
    const char ref_buf[] = "0123456789\n\0\0\0abc\n";
    TEST_ASSERT_EQUAL_INT8_ARRAY(ref_buf, buf, sizeof(ref_buf) - 1);
    TEST_ASSERT_EQUAL(0, fclose(f));

#ifdef CONFIG_FATFS_USE_FASTSEEK
    f = fopen(filename, "rb+");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(0, fseek(f, 0, SEEK_END));
    TEST_ASSERT_EQUAL(18, ftell(f));
    TEST_ASSERT_EQUAL(0, fseek(f, -4, SEEK_CUR));
    TEST_ASSERT_EQUAL(14, ftell(f));
    TEST_ASSERT_EQUAL(0, fseek(f, -14, SEEK_CUR));
    TEST_ASSERT_EQUAL(0, ftell(f));

    TEST_ASSERT_EQUAL(18, fread(buf, 1, sizeof(buf), f));
    TEST_ASSERT_EQUAL_INT8_ARRAY(ref_buf, buf, sizeof(ref_buf) - 1);
    TEST_ASSERT_EQUAL(0, fclose(f));
#endif

}

void test_fatfs_truncate_file(const char* filename, bool allow_expanding_files)
{
    int read = 0;
    int truncated_len = 0;

    const char input[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    char output[sizeof(input)];

    FILE* f = fopen(filename, "wb");

    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL(strlen(input), fprintf(f, input));

    TEST_ASSERT_EQUAL(0, fclose(f));

    struct stat st;
    size_t size;

    stat(filename, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(strlen(input), size);

    if (allow_expanding_files) {
        size_t trunc_add = 2;
        size_t new_size = strlen(input) + trunc_add;
        TEST_ASSERT_EQUAL(0, truncate(filename, new_size));

        stat(filename, &st);
        size = st.st_size;
        TEST_ASSERT_EQUAL(new_size, size);

        f = fopen(filename, "rb");
        TEST_ASSERT_NOT_NULL(f);

        char expanded_output[sizeof(input) + trunc_add];
        memset(expanded_output, 42, sizeof(expanded_output)); // set to something else than 0 (42)

        read = fread(expanded_output, 1, sizeof(input) + trunc_add, f);
        TEST_ASSERT_EQUAL(new_size, read);

        TEST_ASSERT_EQUAL('Z',  expanded_output[strlen(input) - 1]); // 'Z' character
        TEST_ASSERT_EQUAL('\0', expanded_output[sizeof(input) + trunc_add - 3]); // zeroed expanded space
        TEST_ASSERT_EQUAL('\0', expanded_output[sizeof(input) + trunc_add - 2]); // zeroed expanded space
        TEST_ASSERT_EQUAL(42,   expanded_output[sizeof(input) + trunc_add - 1]); // 42 set with memset, end of the array

        TEST_ASSERT_EQUAL(0, fclose(f));
    } else {
        TEST_ASSERT_EQUAL(-1, truncate(filename, strlen(input) + 1));
        TEST_ASSERT_EQUAL(errno, EPERM);

        TEST_ASSERT_EQUAL(-1, truncate(filename, -1));
        TEST_ASSERT_EQUAL(errno, EINVAL);
    }

    // Truncating should succeed
    const char truncated_1[] = "ABCDEFGHIJ";
    truncated_len = strlen(truncated_1);

    TEST_ASSERT_EQUAL(0, truncate(filename, truncated_len));

    stat(filename, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(strlen(truncated_1), size);

    f = fopen(filename, "rb");
    TEST_ASSERT_NOT_NULL(f);

    memset(output, 0, sizeof(output));
    read = fread(output, 1, sizeof(output), f);

    TEST_ASSERT_EQUAL(truncated_len, read);
    TEST_ASSERT_EQUAL_STRING_LEN(truncated_1, output, truncated_len);

    TEST_ASSERT_EQUAL(0, fclose(f));

    if (allow_expanding_files) {
        TEST_ASSERT_EQUAL(0, truncate(filename, truncated_len + 1));
    } else {
        // Once truncated, the new file size should be the basis
        // whether truncation should succeed or not when `allow_expanding_files == false`
        TEST_ASSERT_EQUAL(-1, truncate(filename, truncated_len + 1));
        TEST_ASSERT_EQUAL(EPERM, errno);

        TEST_ASSERT_EQUAL(-1, truncate(filename, strlen(input)));
        TEST_ASSERT_EQUAL(EPERM, errno);

        TEST_ASSERT_EQUAL(-1, truncate(filename, strlen(input) + 1));
        TEST_ASSERT_EQUAL(EPERM, errno);
    }

    TEST_ASSERT_EQUAL(-1, truncate(filename, -1));
    TEST_ASSERT_EQUAL(EINVAL, errno);

    // Truncating a truncated file should succeed
    const char truncated_2[] = "ABCDE";
    truncated_len = strlen(truncated_2);

    TEST_ASSERT_EQUAL(0, truncate(filename, truncated_len));

    stat(filename, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(strlen(truncated_2), size);

    f = fopen(filename, "rb");
    TEST_ASSERT_NOT_NULL(f);

    memset(output, 0, sizeof(output));
    read = fread(output, 1, sizeof(output), f);

    TEST_ASSERT_EQUAL(truncated_len, read);
    TEST_ASSERT_EQUAL_STRING_LEN(truncated_2, output, truncated_len);

    TEST_ASSERT_EQUAL(0, fclose(f));
}

void test_fatfs_ftruncate_file(const char* filename, bool allow_expanding_files)
{
    int truncated_len = 0;

    const char input[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    char output[sizeof(input)];

    int fd = open(filename, O_RDWR | O_CREAT | O_TRUNC);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    TEST_ASSERT_EQUAL(strlen(input), write(fd, input, strlen(input)));

    struct stat st;
    size_t size;

    fstat(fd, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(strlen(input), size);

    if (allow_expanding_files) {
        size_t trunc_add = 2;
        size_t new_size = strlen(input) + trunc_add;
        TEST_ASSERT_EQUAL(0, ftruncate(fd, new_size));

        fstat(fd, &st);
        size = st.st_size;
        TEST_ASSERT_EQUAL(new_size, size);

        char expanded_output[sizeof(input) + trunc_add];
        memset(expanded_output, 42, sizeof(expanded_output)); // set to something else than 0 (42)

        lseek(fd, 0, SEEK_SET);
        int r = read(fd, expanded_output, sizeof(input) + trunc_add);
        TEST_ASSERT_NOT_EQUAL(-1, r);
        TEST_ASSERT_EQUAL(new_size, r);

        TEST_ASSERT_EQUAL('Z',  expanded_output[strlen(input) - 1]); // 'Z' character
        TEST_ASSERT_EQUAL('\0', expanded_output[sizeof(input) + trunc_add - 3]);   // zeroed expanded space
        TEST_ASSERT_EQUAL('\0', expanded_output[sizeof(input) + trunc_add - 2]); // zeroed expanded space
        TEST_ASSERT_EQUAL(42,   expanded_output[sizeof(input) + trunc_add - 1]); // 42 set with memset, end of the array
    } else {
        TEST_ASSERT_EQUAL(-1, ftruncate(fd, strlen(input) + 1));
        TEST_ASSERT_EQUAL(errno, EPERM);

        TEST_ASSERT_EQUAL(-1, ftruncate(fd, -1));
        TEST_ASSERT_EQUAL(errno, EINVAL);
    }

    // Truncating should succeed
    const char truncated_1[] = "ABCDEFGHIJ";
    truncated_len = strlen(truncated_1);
    TEST_ASSERT_EQUAL(0, ftruncate(fd, truncated_len));

    fstat(fd, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(truncated_len, size);

    TEST_ASSERT_EQUAL(0, close(fd));

    // open file for reading and validate the content
    fd = open(filename, O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    memset(output, 0, sizeof(output));

    TEST_ASSERT_EQUAL(truncated_len, read(fd, output, sizeof(output)));

    TEST_ASSERT_EQUAL_STRING_LEN(truncated_1, output, truncated_len);

    TEST_ASSERT_EQUAL(0, close(fd));

    // further truncate the file
    fd = open(filename, O_WRONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    if (allow_expanding_files) {
        TEST_ASSERT_EQUAL(0, ftruncate(fd, truncated_len + 1));
    } else {
        // Once truncated, the new file size should be the basis
        // whether truncation should succeed or not when `allow_expanding_files == false`
        TEST_ASSERT_EQUAL(-1, ftruncate(fd, truncated_len + 1));
        TEST_ASSERT_EQUAL(EPERM, errno);

        TEST_ASSERT_EQUAL(-1, ftruncate(fd, strlen(input)));
        TEST_ASSERT_EQUAL(EPERM, errno);

        TEST_ASSERT_EQUAL(-1, ftruncate(fd, strlen(input) + 1));
        TEST_ASSERT_EQUAL(EPERM, errno);

        TEST_ASSERT_EQUAL(-1, ftruncate(fd, -1));
        TEST_ASSERT_EQUAL(EINVAL, errno);
    }

    // Truncating a truncated file should succeed
    const char truncated_2[] = "ABCDE";
    truncated_len = strlen(truncated_2);

    TEST_ASSERT_EQUAL(0, ftruncate(fd, truncated_len));

    fstat(fd, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(truncated_len, size);

    TEST_ASSERT_EQUAL(0, close(fd));

    // open file for reading and validate the content
    fd = open(filename, O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    memset(output, 0, sizeof(output));

    TEST_ASSERT_EQUAL(truncated_len, read(fd, output, sizeof(output)));
    TEST_ASSERT_EQUAL_STRING_LEN(truncated_2, output, truncated_len);

    TEST_ASSERT_EQUAL(0, close(fd));
}

void test_fatfs_stat(const char* filename, const char* root_dir)
{
    struct tm tm = {
        .tm_year = 2017 - 1900,
        .tm_mon = 11,
        .tm_mday = 8,
        .tm_hour = 19,
        .tm_min = 51,
        .tm_sec = 10
    };
    time_t t = mktime(&tm);
    printf("Setting time: %s", asctime(&tm));
    struct timeval now = { .tv_sec = t };
    settimeofday(&now, NULL);

    test_fatfs_create_file_with_text(filename, "foo\n");

    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(filename, &st));
    time_t mtime = st.st_mtime;
    struct tm mtm;
    localtime_r(&mtime, &mtm);
    printf("File time: %s", asctime(&mtm));
    TEST_ASSERT(llabs(mtime - t) < 2);    // fatfs library stores time with 2 second precision

    TEST_ASSERT(st.st_mode & S_IFREG);
    TEST_ASSERT_FALSE(st.st_mode & S_IFDIR);

    memset(&st, 0, sizeof(st));
    TEST_ASSERT_EQUAL(0, stat(root_dir, &st));
    TEST_ASSERT(st.st_mode & S_IFDIR);
    TEST_ASSERT_FALSE(st.st_mode & S_IFREG);
}

void test_fatfs_size(const char* filename, const char* content) {
    size_t expected_size = strlen(content);

    int fd = open(filename, O_CREAT | O_WRONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);

    ssize_t wr = write(fd, content, expected_size);
    TEST_ASSERT_NOT_EQUAL(-1, wr);

    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(filename, &st));
    TEST_ASSERT_EQUAL(wr, st.st_size);

    ssize_t wr2 = pwrite(fd, content, expected_size, expected_size);
    TEST_ASSERT_NOT_EQUAL(-1, wr2);

    TEST_ASSERT_EQUAL(0, stat(filename, &st));
    TEST_ASSERT_EQUAL(wr + wr2, st.st_size);

    TEST_ASSERT_EQUAL(0, ftruncate(fd, wr));

    TEST_ASSERT_EQUAL(0, stat(filename, &st));
    TEST_ASSERT_EQUAL(wr, st.st_size);

    TEST_ASSERT_EQUAL(0, close(fd));

    wr /= 2;

    TEST_ASSERT_EQUAL(0, truncate(filename, wr));

    TEST_ASSERT_EQUAL(0, stat(filename, &st));
    TEST_ASSERT_EQUAL(wr, st.st_size);
}

static char *set_test_timezone(const char *tz)
{
    const char *current = getenv("TZ");
    char *saved_tz = NULL;
    if (current) {
        saved_tz = strdup(current);
        TEST_ASSERT_NOT_NULL(saved_tz);
    }
    TEST_ASSERT_EQUAL(0, setenv("TZ", tz, 1));
    tzset();
    return saved_tz;
}

static void restore_test_timezone(char *saved_tz)
{
    if (saved_tz) {
        const int ret = setenv("TZ", saved_tz, 1);
        free(saved_tz);
        TEST_ASSERT_EQUAL(0, ret);
    } else {
        TEST_ASSERT_EQUAL(0, unsetenv("TZ"));
    }
    tzset();
}

void test_fatfs_mtime_dst(const char* filename, const char* root_dir)
{
    struct timeval tv = { 1653638041, 0 };
    settimeofday(&tv, NULL);
    char *saved_tz = set_test_timezone("MST7MDT,M3.2.0,M11.1.0");

    struct tm tm;
    time_t sys_time = tv.tv_sec;
    localtime_r(&sys_time, &tm);
    printf("Setting time: %s", asctime(&tm));

    test_fatfs_create_file_with_text(filename, "foo\n");

    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(filename, &st));

    time_t mtime = st.st_mtime;
    struct tm mtm;
    localtime_r(&mtime, &mtm);
    printf("File time: %s", asctime(&mtm));

    TEST_ASSERT(llabs(mtime - sys_time) < 2);    // fatfs library stores time with 2 second precision

    restore_test_timezone(saved_tz);
}

static time_t make_local_time(int year, int month, int day, int hour, int minute, int second)
{
    struct tm date = {
        .tm_year = year - 1900,
        .tm_mon = month - 1,
        .tm_mday = day,
        .tm_hour = hour,
        .tm_min = minute,
        .tm_sec = second,
        .tm_isdst = -1,
    };
    time_t result = mktime(&date);
    TEST_ASSERT_TRUE(result != (time_t)-1);
    return result;
}

static struct timeval set_test_clock(time_t mtime)
{
    struct timeval saved_time;
    const struct timeval now = { .tv_sec = mtime };
    TEST_ASSERT_EQUAL(0, gettimeofday(&saved_time, NULL));
    TEST_ASSERT_EQUAL(0, settimeofday(&now, NULL));
    return saved_time;
}

static void check_automatic_timestamps(void)
{
    const struct {
        time_t mtime;
        DWORD packed;
    } cases[] = {
        { make_local_time(1979, 12, 31, 23, 59, 58), 0x019FBF7D }, // Preserve month/day/time with year clamped to 1980
        { make_local_time(2000, 1, 2, 3, 4, 6), 0x28221883 },
        { make_local_time(2107, 12, 31, 23, 59, 58), 0xFF9FBF7D },
        { make_local_time(2108, 1, 1, 0, 0, 0), 0xFF9FBF7D },
        { make_local_time(2108, 2, 29, 0, 0, 0), 0xFF9FBF7D },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct timeval saved_time = set_test_clock(cases[i].mtime);
        const DWORD packed = get_fattime();
        TEST_ASSERT_EQUAL(0, settimeofday(&saved_time, NULL));
        TEST_ASSERT_EQUAL_HEX32(cases[i].packed, packed);
    }
}

static void check_utime(const char *filename)
{
    test_fatfs_create_file_with_text(filename, "");
    struct stat achieved_stat;
    const time_t test_now = make_local_time(2018, 10, 31, 10, 35, 22);
    const struct timeval saved_time = set_test_clock(test_now);
    const int current_ret = utime(filename, NULL);
    TEST_ASSERT_EQUAL(0, settimeofday(&saved_time, NULL));
    TEST_ASSERT_EQUAL(0, current_ret);
    TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
    TEST_ASSERT_EQUAL_INT64(test_now, achieved_stat.st_mtime);

    const time_t latest_fat_time = make_local_time(2107, 12, 31, 23, 59, 58);
    const time_t valid_times[] = {
        make_local_time(1980, 1, 1, 0, 0, 0),
        latest_fat_time,
        make_local_time(2037, 12, 31, 23, 59, 8),
        latest_fat_time + 1,
        make_local_time(2050, 1, 1, 0, 0, 0),
    };
    for (size_t i = 0; i < sizeof(valid_times) / sizeof(valid_times[0]); ++i) {
        const time_t mtime = valid_times[i];
        const struct utimbuf desired_time = { .actime = 0, .modtime = mtime };
        TEST_ASSERT_EQUAL(0, utime(filename, &desired_time));
        TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
        TEST_ASSERT_EQUAL_INT64(mtime - (mtime % 2), achieved_stat.st_mtime);
    }

    const time_t after_fat_range = make_local_time(2108, 1, 1, 0, 0, 0);
    const time_t invalid_times[] = {
        make_local_time(1970, 1, 1, 0, 0, 0),
        make_local_time(1979, 12, 31, 23, 59, 58),
        after_fat_range,
    };
    for (size_t i = 0; i < sizeof(invalid_times) / sizeof(invalid_times[0]); ++i) {
        TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
        const time_t previous_mtime = achieved_stat.st_mtime;
        const struct utimbuf desired_time = { .actime = 0, .modtime = invalid_times[i] };
        const int ret = utime(filename, &desired_time);
        const int saved_errno = errno;
        TEST_ASSERT_EQUAL(-1, ret);
        TEST_ASSERT_EQUAL(EINVAL, saved_errno);
        TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
        TEST_ASSERT_EQUAL_INT64(previous_mtime, achieved_stat.st_mtime);
    }

    TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
    const time_t previous_mtime = achieved_stat.st_mtime;
    const struct timeval previous_time = set_test_clock(after_fat_range);
    const int invalid_ret = utime(filename, NULL);
    const int saved_errno = errno;
    TEST_ASSERT_EQUAL(0, settimeofday(&previous_time, NULL));
    TEST_ASSERT_EQUAL(-1, invalid_ret);
    TEST_ASSERT_EQUAL(EINVAL, saved_errno);
    TEST_ASSERT_EQUAL(0, stat(filename, &achieved_stat));
    TEST_ASSERT_EQUAL_INT64(previous_mtime, achieved_stat.st_mtime);
}

void test_fatfs_utime(const char* filename, const char* root_dir)
{
    char *saved_tz = set_test_timezone("UTC0");
    check_automatic_timestamps();
    check_utime(filename);
    restore_test_timezone(saved_tz);
}

void test_fatfs_unlink(const char* filename)
{
    test_fatfs_create_file_with_text(filename, "unlink\n");

    TEST_ASSERT_EQUAL(0, unlink(filename));

    TEST_ASSERT_NULL(fopen(filename, "r"));
}

void test_fatfs_link_rename(const char* filename_prefix)
{
    char name_copy[64];
    char name_dst[64];
    char name_src[64];
    snprintf(name_copy, sizeof(name_copy), "%s_cpy.txt", filename_prefix);
    snprintf(name_dst, sizeof(name_dst), "%s_dst.txt", filename_prefix);
    snprintf(name_src, sizeof(name_src), "%s_src.txt", filename_prefix);

    unlink(name_copy);
    unlink(name_dst);
    unlink(name_src);

    FILE* f = fopen(name_src, "w+");
    TEST_ASSERT_NOT_NULL(f);
#if CONFIG_FATFS_VFS_FSTAT_BLKSIZE > 0
    TEST_ASSERT_EQUAL(0, setvbuf(f, NULL, _IOFBF, CONFIG_FATFS_VFS_FSTAT_BLKSIZE));
#endif
    const char* str = "0123456789";
    for (int i = 0; i < 4000; ++i) {
        TEST_ASSERT_NOT_EQUAL(EOF, fputs(str, f));
    }
    TEST_ASSERT_EQUAL(0, fclose(f));
    TEST_ASSERT_EQUAL(0, link(name_src, name_copy));
    FILE* fcopy = fopen(name_copy, "r");
    TEST_ASSERT_NOT_NULL(fcopy);
    TEST_ASSERT_EQUAL(0, fseek(fcopy, 0, SEEK_END));
    TEST_ASSERT_EQUAL(40000, ftell(fcopy));
    TEST_ASSERT_EQUAL(0, fclose(fcopy));
    TEST_ASSERT_EQUAL(0, rename(name_copy, name_dst));
    TEST_ASSERT_NULL(fopen(name_copy, "r"));
    FILE* fdst = fopen(name_dst, "r");
    TEST_ASSERT_NOT_NULL(fdst);
    TEST_ASSERT_EQUAL(0, fseek(fdst, 0, SEEK_END));
    TEST_ASSERT_EQUAL(40000, ftell(fdst));
    TEST_ASSERT_EQUAL(0, fclose(fdst));
}

void test_fatfs_mkdir_rmdir(const char* filename_prefix)
{
    char name_dir1[64];
    char name_dir2[64];
    char name_dir2_file[64];
    snprintf(name_dir1, sizeof(name_dir1), "%s1", filename_prefix);
    snprintf(name_dir2, sizeof(name_dir2), "%s2", filename_prefix);
    snprintf(name_dir2_file, sizeof(name_dir2_file), "%s2/1.txt", filename_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(name_dir1, 0755));
    struct stat st;
    TEST_ASSERT_EQUAL(0, stat(name_dir1, &st));
    TEST_ASSERT_TRUE(st.st_mode & S_IFDIR);
    TEST_ASSERT_FALSE(st.st_mode & S_IFREG);
    TEST_ASSERT_EQUAL(0, rmdir(name_dir1));
    TEST_ASSERT_EQUAL(-1, stat(name_dir1, &st));

    TEST_ASSERT_EQUAL(0, mkdir(name_dir2, 0755));
    test_fatfs_create_file_with_text(name_dir2_file, "foo\n");
    TEST_ASSERT_EQUAL(0, stat(name_dir2, &st));
    TEST_ASSERT_TRUE(st.st_mode & S_IFDIR);
    TEST_ASSERT_FALSE(st.st_mode & S_IFREG);
    TEST_ASSERT_EQUAL(0, stat(name_dir2_file, &st));
    TEST_ASSERT_FALSE(st.st_mode & S_IFDIR);
    TEST_ASSERT_TRUE(st.st_mode & S_IFREG);
    TEST_ASSERT_EQUAL(-1, rmdir(name_dir2));
    TEST_ASSERT_EQUAL(0, unlink(name_dir2_file));
    TEST_ASSERT_EQUAL(0, rmdir(name_dir2));
}

void test_fatfs_can_opendir(const char* path)
{
    char name_dir_file[64];
    const char * file_name = "test_opd.txt";
    snprintf(name_dir_file, sizeof(name_dir_file), "%s/%s", path, file_name);
    unlink(name_dir_file);
    test_fatfs_create_file_with_text(name_dir_file, "test_opendir\n");
    DIR* dir = opendir(path);
    TEST_ASSERT_NOT_NULL(dir);
    bool found = false;
    while (true) {
        struct dirent* de = readdir(dir);
        if (!de) {
            break;
        }
        if (strcasecmp(de->d_name, file_name) == 0) {
            found = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(found);
    TEST_ASSERT_EQUAL(0, closedir(dir));
    unlink(name_dir_file);
}

void test_fatfs_readdir_stat(const char* dir_prefix)
{
    char name_dir_file[64];
    /* Full path = dir_prefix + "/" + d_name; LFN entries can be ~255 bytes, so 64
     * was unsafe. Use sizeof() as snprintf bound. */
    char name_dir_stat[320];
    int file_num = 25;

    rmdir(dir_prefix);
    TEST_ASSERT_EQUAL(0, mkdir(dir_prefix, 0755));

    for(int i=0;i<file_num;i++) {
        snprintf(name_dir_file, sizeof(name_dir_file), "%s/boo_%d.bin", dir_prefix,i);
        test_fatfs_create_file_with_text(name_dir_file, fatfs_test_hello_str);
    }

    printf("Start counting\n");
    int64_t start = esp_timer_get_time();
    DIR* dir = opendir(dir_prefix);
    TEST_ASSERT_NOT_NULL(dir);
    struct stat st;
    struct dirent* de;
    uint32_t dir_size = 0;

    // Call readdir before stat function and record the time needed to calculate the directory size
    while(1) {
        de = readdir(dir);
        if (!de) {
            break;
        }
        snprintf(name_dir_stat, sizeof(name_dir_stat), "%s/%s", dir_prefix, de->d_name);
        TEST_ASSERT_EQUAL(0, stat(name_dir_stat, &st));
        dir_size += st.st_size;
    }
    TEST_ASSERT_EQUAL(0, closedir(dir));
    int64_t end = esp_timer_get_time();
    int64_t total_time_readdir = end-start;
    printf("Time in us for calculating directory size by calling readdir first and then stat func:  %lld \n",total_time_readdir);
    printf("Size of the directory %s is %"PRIu32"bytes\n", dir_prefix, dir_size);
    TEST_ASSERT_EQUAL(file_num*14, dir_size); //each file size is 14 bytes

    // Call stat function directly and record the time needed to calculate the directory size
    dir_size = 0;
    start = esp_timer_get_time();
    for(int i=0;i<file_num;i++) {
        snprintf(name_dir_file, sizeof(name_dir_file), "%s/boo_%d.bin", dir_prefix, i);
        TEST_ASSERT_EQUAL(0, stat(name_dir_file, &st));
        dir_size += st.st_size;
    }
    end = esp_timer_get_time();
    int64_t total_time_stat = end-start;
    printf("Time in us for calculating directory size by calling stat func:  %lld \n",total_time_stat);
    printf("Size of the directory %s is %"PRIu32"bytes\n", dir_prefix, dir_size);
    TEST_ASSERT_EQUAL(file_num*14, dir_size); //each file size is 14 bytes

    for(int i=0;i<file_num;i++) {
        snprintf(name_dir_file, sizeof(name_dir_file), "%s/boo_%d.bin", dir_prefix,i);
        unlink(name_dir_file);
    }
}

void test_fatfs_readdir_stat_dual_opendir(const char* base_prefix)
{
    char dir_a[128];
    char dir_b[128];
    char file_a[320];
    char file_b[320];

    snprintf(dir_a, sizeof(dir_a), "%s/dirA", base_prefix);
    snprintf(dir_b, sizeof(dir_b), "%s/dirB", base_prefix);
    snprintf(file_a, sizeof(file_a), "%s/same_name.txt", dir_a);
    snprintf(file_b, sizeof(file_b), "%s/same_name.txt", dir_b);

    unlink(file_a);
    unlink(file_b);
    rmdir(dir_a);
    rmdir(dir_b);
    rmdir(base_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(base_prefix, 0755));
    TEST_ASSERT_EQUAL(0, mkdir(dir_a, 0755));
    TEST_ASSERT_EQUAL(0, mkdir(dir_b, 0755));

    test_fatfs_create_file_with_text(file_a, "AAAA");
    test_fatfs_create_file_with_text(file_b, "BBBBBBBB");

    DIR* dir_a_handle = opendir(dir_a);
    DIR* dir_b_handle = opendir(dir_b);
    TEST_ASSERT_NOT_NULL(dir_a_handle);
    TEST_ASSERT_NOT_NULL(dir_b_handle);

    struct dirent* de = NULL;
    bool found = false;
    while ((de = readdir(dir_a_handle)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        TEST_ASSERT_EQUAL_STRING("same_name.txt", de->d_name);
        found = true;
        break;
    }
    TEST_ASSERT_TRUE(found);

    struct stat st = {0};
    TEST_ASSERT_EQUAL(0, stat(file_b, &st));
    TEST_ASSERT_EQUAL(8, st.st_size);

    TEST_ASSERT_EQUAL(0, closedir(dir_a_handle));
    TEST_ASSERT_EQUAL(0, closedir(dir_b_handle));

    unlink(file_a);
    unlink(file_b);
    rmdir(dir_a);
    rmdir(dir_b);
    rmdir(base_prefix);
}

void test_fatfs_resize_on_full_volume(const char* target_path, const char* filler_path)
{
    const char input[] = "ABCDE";
    const off_t grown_len = 64 * 1024; // more than one cluster, so growing needs free clusters

    // Start from an empty volume even if an earlier run of this case stopped with the volume full
    unlink(filler_path);
    unlink(target_path);

    int fd = open(target_path, O_RDWR | O_CREAT | O_TRUNC);
    TEST_ASSERT_NOT_EQUAL(-1, fd);
    TEST_ASSERT_EQUAL(strlen(input), write(fd, input, strlen(input)));
    TEST_ASSERT_EQUAL(2, lseek(fd, 2, SEEK_SET));

    // Fill the rest of the volume
    int filler = open(filler_path, O_WRONLY | O_CREAT | O_TRUNC);
    TEST_ASSERT_NOT_EQUAL(-1, filler);
    char buf[512];
    memset(buf, 0xAA, sizeof(buf));
    ssize_t written;
    do {
        written = write(filler, buf, sizeof(buf));
    } while (written > 0);
    TEST_ASSERT_EQUAL(-1, written);
    TEST_ASSERT_EQUAL(ENOSPC, errno);
    TEST_ASSERT_EQUAL(0, close(filler));

    // Growing the file must fail with ENOSPC and leave it unaffected
    errno = 0;
    TEST_ASSERT_EQUAL(-1, ftruncate(fd, grown_len));
    TEST_ASSERT_EQUAL(ENOSPC, errno);

    struct stat st;
    TEST_ASSERT_EQUAL(0, fstat(fd, &st));
    TEST_ASSERT_EQUAL(strlen(input), st.st_size);
    TEST_ASSERT_EQUAL(2, lseek(fd, 0, SEEK_CUR));
    TEST_ASSERT_EQUAL(0, close(fd));

    errno = 0;
    TEST_ASSERT_EQUAL(-1, truncate(target_path, grown_len));
    TEST_ASSERT_EQUAL(ENOSPC, errno);
    TEST_ASSERT_EQUAL(0, stat(target_path, &st));
    TEST_ASSERT_EQUAL(strlen(input), st.st_size);

    // The clusters a failed resize allocated were freed: freeing the filler lets the file grow
    TEST_ASSERT_EQUAL(0, unlink(filler_path));
    TEST_ASSERT_EQUAL(0, truncate(target_path, grown_len));
    TEST_ASSERT_EQUAL(0, stat(target_path, &st));
    TEST_ASSERT_EQUAL(grown_len, st.st_size);

    // A descriptor not open for writing cannot resize the file, and leaves it and its position as they were
    fd = open(target_path, O_RDONLY);
    TEST_ASSERT_NOT_EQUAL(-1, fd);
    TEST_ASSERT_EQUAL(2, lseek(fd, 2, SEEK_SET));
    errno = 0;
    TEST_ASSERT_EQUAL(-1, ftruncate(fd, 2 * grown_len));
    TEST_ASSERT_EQUAL(EINVAL, errno);
    errno = 0;
    TEST_ASSERT_EQUAL(-1, ftruncate(fd, 1));
    TEST_ASSERT_EQUAL(EINVAL, errno);
    TEST_ASSERT_EQUAL(0, fstat(fd, &st));
    TEST_ASSERT_EQUAL(grown_len, st.st_size);
    TEST_ASSERT_EQUAL(2, lseek(fd, 0, SEEK_CUR));
    TEST_ASSERT_EQUAL(0, close(fd));

    TEST_ASSERT_EQUAL(0, unlink(target_path));
}

void test_fatfs_readdir_stat_stale_after_truncate(const char* dir_prefix)
{
    char filepath[320];

    snprintf(filepath, sizeof(filepath), "%s/stale_truncate.txt", dir_prefix);

    unlink(filepath);
    rmdir(dir_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(dir_prefix, 0755));
    test_fatfs_create_file_with_text(filepath, "0123456789");

    DIR* dir = opendir(dir_prefix);
    TEST_ASSERT_NOT_NULL(dir);

    struct dirent* de = NULL;
    bool found = false;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        TEST_ASSERT_EQUAL_STRING("stale_truncate.txt", de->d_name);
        found = true;
        break;
    }
    TEST_ASSERT_TRUE(found);

    TEST_ASSERT_EQUAL(0, truncate(filepath, 4));

    struct stat st = {0};
    TEST_ASSERT_EQUAL(0, stat(filepath, &st));
    TEST_ASSERT_EQUAL(4, st.st_size);

    TEST_ASSERT_EQUAL(0, closedir(dir));
    unlink(filepath);
    rmdir(dir_prefix);
}

void test_fatfs_readdir_stat_stale_after_unlink(const char* dir_prefix)
{
    char filepath[320];

    snprintf(filepath, sizeof(filepath), "%s/stale_unlink.txt", dir_prefix);

    unlink(filepath);
    rmdir(dir_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(dir_prefix, 0755));
    test_fatfs_create_file_with_text(filepath, "gone");

    DIR* dir = opendir(dir_prefix);
    TEST_ASSERT_NOT_NULL(dir);

    struct dirent* de = NULL;
    bool found = false;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        TEST_ASSERT_EQUAL_STRING("stale_unlink.txt", de->d_name);
        found = true;
        break;
    }
    TEST_ASSERT_TRUE(found);

    TEST_ASSERT_EQUAL(0, unlink(filepath));

    struct stat st = {0};
    TEST_ASSERT_EQUAL(-1, stat(filepath, &st));
    TEST_ASSERT_EQUAL(ENOENT, errno);

    TEST_ASSERT_EQUAL(0, closedir(dir));
    rmdir(dir_prefix);
}

typedef struct {
    const char* dir_path;
    size_t expected_size;
    SemaphoreHandle_t done;
    esp_err_t result;
} readdir_stat_task_arg_t;

static void readdir_stat_task(void* param)
{
    readdir_stat_task_arg_t* arg = (readdir_stat_task_arg_t*) param;
    char filepath[320];
    struct stat st = {0};
    struct dirent* de;

    DIR* dir = opendir(arg->dir_path);
    if (dir == NULL) {
        arg->result = ESP_FAIL;
        xSemaphoreGive(arg->done);
        vTaskDelete(NULL);
        return;
    }

    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }

        snprintf(filepath, sizeof(filepath), "%s/%s", arg->dir_path, de->d_name);
        if (stat(filepath, &st) != 0) {
            arg->result = ESP_FAIL;
            closedir(dir);
            xSemaphoreGive(arg->done);
            vTaskDelete(NULL);
            return;
        }

        if ((size_t) st.st_size != arg->expected_size) {
            arg->result = ESP_FAIL;
            closedir(dir);
            xSemaphoreGive(arg->done);
            vTaskDelete(NULL);
            return;
        }
    }

    closedir(dir);
    arg->result = ESP_OK;
    xSemaphoreGive(arg->done);
    vTaskDelete(NULL);
}

void test_fatfs_readdir_stat_concurrent_dual_opendir(const char* base_prefix)
{
    char dir_a[128];
    char dir_b[128];
    char file_a[320];
    char file_b[320];

    snprintf(dir_a, sizeof(dir_a), "%s/conc_dirA", base_prefix);
    snprintf(dir_b, sizeof(dir_b), "%s/conc_dirB", base_prefix);
    snprintf(file_a, sizeof(file_a), "%s/same_name.txt", dir_a);
    snprintf(file_b, sizeof(file_b), "%s/same_name.txt", dir_b);

    unlink(file_a);
    unlink(file_b);
    rmdir(dir_a);
    rmdir(dir_b);
    rmdir(base_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(base_prefix, 0755));
    TEST_ASSERT_EQUAL(0, mkdir(dir_a, 0755));
    TEST_ASSERT_EQUAL(0, mkdir(dir_b, 0755));

    test_fatfs_create_file_with_text(file_a, "AAAA");
    test_fatfs_create_file_with_text(file_b, "BBBBBBBB");

    readdir_stat_task_arg_t args_a = {
        .dir_path = dir_a,
        .expected_size = 4,
        .done = xSemaphoreCreateBinary(),
        .result = ESP_FAIL,
    };
    readdir_stat_task_arg_t args_b = {
        .dir_path = dir_b,
        .expected_size = 8,
        .done = xSemaphoreCreateBinary(),
        .result = ESP_FAIL,
    };
    TEST_ASSERT_NOT_NULL(args_a.done);
    TEST_ASSERT_NOT_NULL(args_b.done);

    const int stack_size = 4096;
    const int cpuid_0 = 0;
    const int cpuid_1 = CONFIG_FREERTOS_NUMBER_OF_CORES - 1;

    xTaskCreatePinnedToCore(readdir_stat_task, "readdir_stat_a", stack_size, &args_a, 3, NULL, cpuid_0);
    xTaskCreatePinnedToCore(readdir_stat_task, "readdir_stat_b", stack_size, &args_b, 3, NULL, cpuid_1);

    xSemaphoreTake(args_a.done, portMAX_DELAY);
    xSemaphoreTake(args_b.done, portMAX_DELAY);

    TEST_ASSERT_EQUAL(ESP_OK, args_a.result);
    TEST_ASSERT_EQUAL(ESP_OK, args_b.result);

    vSemaphoreDelete(args_a.done);
    vSemaphoreDelete(args_b.done);

    unlink(file_a);
    unlink(file_b);
    rmdir(dir_a);
    rmdir(dir_b);
    rmdir(base_prefix);
}

void test_fatfs_opendir_readdir_rewinddir(const char* dir_prefix)
{
    char name_dir_inner_file[64];
    char name_dir_inner[64];
    char name_dir_file3[64];
    char name_dir_file2[64];
    char name_dir_file1[64];

    snprintf(name_dir_inner_file, sizeof(name_dir_inner_file), "%s/inner/3.txt", dir_prefix);
    snprintf(name_dir_inner, sizeof(name_dir_inner), "%s/inner", dir_prefix);
    snprintf(name_dir_file3, sizeof(name_dir_file2), "%s/boo.bin", dir_prefix);
    snprintf(name_dir_file2, sizeof(name_dir_file2), "%s/2.txt", dir_prefix);
    snprintf(name_dir_file1, sizeof(name_dir_file1), "%s/1.txt", dir_prefix);

    unlink(name_dir_inner_file);
    rmdir(name_dir_inner);
    unlink(name_dir_file1);
    unlink(name_dir_file2);
    unlink(name_dir_file3);
    rmdir(dir_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(dir_prefix, 0755));
    test_fatfs_create_file_with_text(name_dir_file1, "1\n");
    test_fatfs_create_file_with_text(name_dir_file2, "2\n");
    test_fatfs_create_file_with_text(name_dir_file3, "\01\02\03");
    TEST_ASSERT_EQUAL(0, mkdir(name_dir_inner, 0755));
    test_fatfs_create_file_with_text(name_dir_inner_file, "3\n");

    DIR* dir = opendir(dir_prefix);
    TEST_ASSERT_NOT_NULL(dir);
    int count = 0;
    const char* names[4];
    while(count < 4) {
        struct dirent* de = readdir(dir);
        if (!de) {
            break;
        }
        printf("found '%s'\n", de->d_name);
        if (strcasecmp(de->d_name, "1.txt") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "1.txt";
            ++count;
        } else if (strcasecmp(de->d_name, "2.txt") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "2.txt";
            ++count;
        } else if (strcasecmp(de->d_name, "inner") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_DIR);
            names[count] = "inner";
            ++count;
        } else if (strcasecmp(de->d_name, "boo.bin") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "boo.bin";
            ++count;
        } else {
            TEST_FAIL_MESSAGE("unexpected directory entry");
        }
    }
    TEST_ASSERT_EQUAL(count, 4);

    rewinddir(dir);
    struct dirent* de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[0]));
    seekdir(dir, 3);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[3]));
    seekdir(dir, 1);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[1]));
    seekdir(dir, 2);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[2]));

    TEST_ASSERT_EQUAL(0, closedir(dir));
}

void test_fatfs_opendir_readdir_rewinddir_utf_8(const char* dir_prefix)
{
    char name_dir_inner_file[64];
    char name_dir_inner[64];
    char name_dir_file3[64];
    char name_dir_file2[64];
    char name_dir_file1[64];

    snprintf(name_dir_inner_file, sizeof(name_dir_inner_file), "%s/内部目录/内部文件.txt", dir_prefix);
    snprintf(name_dir_inner, sizeof(name_dir_inner), "%s/内部目录", dir_prefix);
    snprintf(name_dir_file3, sizeof(name_dir_file3), "%s/文件三.bin", dir_prefix);
    snprintf(name_dir_file2, sizeof(name_dir_file2), "%s/文件二.txt", dir_prefix);
    snprintf(name_dir_file1, sizeof(name_dir_file1), "%s/文件一.txt", dir_prefix);

    unlink(name_dir_inner_file);
    rmdir(name_dir_inner);
    unlink(name_dir_file1);
    unlink(name_dir_file2);
    unlink(name_dir_file3);
    rmdir(dir_prefix);

    TEST_ASSERT_EQUAL(0, mkdir(dir_prefix, 0755));
    test_fatfs_create_file_with_text(name_dir_file1, "一号\n");
    test_fatfs_create_file_with_text(name_dir_file2, "二号\n");
    test_fatfs_create_file_with_text(name_dir_file3, "\0一\0二\0三");
    TEST_ASSERT_EQUAL(0, mkdir(name_dir_inner, 0755));
    test_fatfs_create_file_with_text(name_dir_inner_file, "三号\n");

    DIR* dir = opendir(dir_prefix);
    TEST_ASSERT_NOT_NULL(dir);
    int count = 0;
    const char* names[4];
    while(count < 4) {
        struct dirent* de = readdir(dir);
        if (!de) {
            break;
        }
        printf("found '%s'\n", de->d_name);
        if (strcasecmp(de->d_name, "文件一.txt") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "文件一.txt";
            ++count;
        } else if (strcasecmp(de->d_name, "文件二.txt") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "文件二.txt";
            ++count;
        } else if (strcasecmp(de->d_name, "内部目录") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_DIR);
            names[count] = "内部目录";
            ++count;
        } else if (strcasecmp(de->d_name, "文件三.bin") == 0) {
            TEST_ASSERT_TRUE(de->d_type == DT_REG);
            names[count] = "文件三.bin";
            ++count;
        } else {
            TEST_FAIL_MESSAGE("unexpected directory entry");
        }
    }
    TEST_ASSERT_EQUAL(count, 4);

    rewinddir(dir);
    struct dirent* de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[0]));
    seekdir(dir, 3);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[3]));
    seekdir(dir, 1);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[1]));
    seekdir(dir, 2);
    de = readdir(dir);
    TEST_ASSERT_NOT_NULL(de);
    TEST_ASSERT_EQUAL(0, strcasecmp(de->d_name, names[2]));

    TEST_ASSERT_EQUAL(0, closedir(dir));
}

typedef struct {
    const char* filename;
    bool write;
    size_t word_count;
    unsigned seed;
    SemaphoreHandle_t done;
    esp_err_t result;
} read_write_test_arg_t;

#define READ_WRITE_TEST_ARG_INIT(name, seed_) \
        { \
            .filename = name, \
            .seed = seed_, \
            .word_count = 8192, \
            .write = true, \
            .done = xSemaphoreCreateBinary() \
        }

static void read_write_task(void* param)
{
    read_write_test_arg_t* args = (read_write_test_arg_t*) param;
    FILE* f = fopen(args->filename, args->write ? "wb" : "rb");
    if (f == NULL) {
        args->result = ESP_ERR_NOT_FOUND;
        goto done;
    }

#if CONFIG_FATFS_VFS_FSTAT_BLKSIZE > 0
    if (setvbuf(f, NULL, _IOFBF, CONFIG_FATFS_VFS_FSTAT_BLKSIZE) != 0) {
        args->result = ESP_ERR_NO_MEM;
        goto close;
    }
#endif

    srand(args->seed);
    for (size_t i = 0; i < args->word_count; ++i) {
        unsigned val = rand();
        if (args->write) {
            int cnt = fwrite(&val, sizeof(val), 1, f);
            if (cnt != 1) {
                printf("E(w): i=%zu, cnt=%d val=0x%08x errno=%d ferror=%d\n", i, cnt, val, errno, ferror(f));
                args->result = ESP_FAIL;
                goto close;
            }
        } else {
            unsigned rval = 0;
            int cnt = fread(&rval, sizeof(rval), 1, f);
            if (cnt != 1 || rval != val) {
                printf("E(r): i=%zu, cnt=%d rval=0x%08x val=0x%08x errno=%d ferror=%d feof=%d\n",
                       i, cnt, rval, val, errno, ferror(f), feof(f));
                args->result = ESP_FAIL;
                goto close;
            }
        }
    }
    args->result = ESP_OK;

close:
    if (fclose(f) != 0 && args->result == ESP_OK) {
        printf("E(close): errno=%d\n", errno);
        args->result = ESP_FAIL;
    }

done:
    xSemaphoreGive(args->done);
    vTaskDelay(1);
    vTaskDelete(NULL);
}

void test_fatfs_concurrent(const char* filename_prefix)
{
    char names[4][64];
    for (size_t i = 0; i < 4; ++i) {
        snprintf(names[i], sizeof(names[i]), "%s%d", filename_prefix, i + 1);
        unlink(names[i]);
    }

    read_write_test_arg_t args1 = READ_WRITE_TEST_ARG_INIT(names[0], 1);
    read_write_test_arg_t args2 = READ_WRITE_TEST_ARG_INIT(names[1], 2);

    printf("writing f1 and f2\n");

    const int cpuid_0 = 0;
    const int cpuid_1 = CONFIG_FREERTOS_NUMBER_OF_CORES - 1;
    const int stack_size = 4096;
    xTaskCreatePinnedToCore(&read_write_task, "rw1", stack_size, &args1, 3, NULL, cpuid_0);
    xTaskCreatePinnedToCore(&read_write_task, "rw2", stack_size, &args2, 3, NULL, cpuid_1);

    xSemaphoreTake(args1.done, portMAX_DELAY);
    printf("f1 done\n");
    xSemaphoreTake(args2.done, portMAX_DELAY);
    printf("f2 done\n");
    if (args1.result != ESP_OK || args2.result != ESP_OK) {
        vSemaphoreDelete(args1.done);
        vSemaphoreDelete(args2.done);
        TEST_ASSERT_EQUAL(ESP_OK, args1.result);
        TEST_ASSERT_EQUAL(ESP_OK, args2.result);
    }

    args1.write = false;
    args2.write = false;
    read_write_test_arg_t args3 = READ_WRITE_TEST_ARG_INIT(names[2], 3);
    read_write_test_arg_t args4 = READ_WRITE_TEST_ARG_INIT(names[3], 4);

    printf("reading f1 and f2, writing f3 and f4\n");

    xTaskCreatePinnedToCore(&read_write_task, "rw3", stack_size, &args3, 3, NULL, cpuid_1);
    xTaskCreatePinnedToCore(&read_write_task, "rw4", stack_size, &args4, 3, NULL, cpuid_0);
    xTaskCreatePinnedToCore(&read_write_task, "rw1", stack_size, &args1, 3, NULL, cpuid_0);
    xTaskCreatePinnedToCore(&read_write_task, "rw2", stack_size, &args2, 3, NULL, cpuid_1);

    xSemaphoreTake(args1.done, portMAX_DELAY);
    printf("f1 done\n");
    xSemaphoreTake(args2.done, portMAX_DELAY);
    printf("f2 done\n");
    xSemaphoreTake(args3.done, portMAX_DELAY);
    printf("f3 done\n");
    xSemaphoreTake(args4.done, portMAX_DELAY);
    printf("f4 done\n");

    vSemaphoreDelete(args1.done);
    vSemaphoreDelete(args2.done);
    vSemaphoreDelete(args3.done);
    vSemaphoreDelete(args4.done);

    TEST_ASSERT_EQUAL(ESP_OK, args1.result);
    TEST_ASSERT_EQUAL(ESP_OK, args2.result);
    TEST_ASSERT_EQUAL(ESP_OK, args3.result);
    TEST_ASSERT_EQUAL(ESP_OK, args4.result);
}

void test_leading_spaces(void){
    // fatfs should ignore leading and trailing whitespaces
    // and files "/spiflash/        thelongfile.txt    " and "/spiflash/thelongfile.txt" should be equivalent
    // this feature is currently not implemented
    FILE* f = fopen( "/spiflash/        thelongfile.txt    ", "wb");
    fclose(f);
    TEST_ASSERT_NULL(fopen("/spiflash/thelongfile.txt", "r"));
}

void test_fatfs_rw_speed(const char* filename, void* buf, size_t buf_size, size_t file_size, bool is_write)
{
    const size_t buf_count = file_size / buf_size;

    FILE* f = fopen(filename, (is_write) ? "wb" : "rb");
    TEST_ASSERT_NOT_NULL(f);

    struct timeval tv_start;
    gettimeofday(&tv_start, NULL);
    for (size_t n = 0; n < buf_count; ++n) {
        if (is_write) {
            TEST_ASSERT_EQUAL(buf_size, write(fileno(f), buf, buf_size));
        } else {
            if (read(fileno(f), buf, buf_size) != buf_size) {
                printf("reading at n=%d, eof=%d", n, feof(f));
                TEST_FAIL();
            }
        }
    }

    struct timeval tv_end;
    gettimeofday(&tv_end, NULL);

    TEST_ASSERT_EQUAL(0, fclose(f));

    float t_s = tv_end.tv_sec - tv_start.tv_sec + 1e-6f * (tv_end.tv_usec - tv_start.tv_usec);
    printf("%s %d bytes (block size %d) in %.3fms (%.3f MB/s)\n",
            (is_write)?"Wrote":"Read", file_size, buf_size, t_s * 1e3,
                    file_size / (1024.0f * 1024.0f * t_s));
}

void test_fatfs_info(const char* base_path, const char* filepath)
{
    // Empty FS
    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_vfs_fat_info(base_path, &total_bytes, &free_bytes));
    ESP_LOGD("fatfs info", "total_bytes=%llu, free_bytes=%llu", total_bytes, free_bytes);
    TEST_ASSERT_NOT_EQUAL(0, total_bytes);

    // FS with a file
    FILE* f = fopen(filepath, "wb");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_TRUE(fputs(fatfs_test_hello_str, f) != EOF);
    TEST_ASSERT_EQUAL(0, fclose(f));

    uint64_t free_bytes_new = 0;
    TEST_ASSERT_EQUAL(ESP_OK, esp_vfs_fat_info(base_path, &total_bytes, &free_bytes_new));
    ESP_LOGD("fatfs info", "total_bytes=%llu, free_bytes_new=%llu", total_bytes, free_bytes_new);
    TEST_ASSERT_NOT_EQUAL(free_bytes, free_bytes_new);

    // File removed
    TEST_ASSERT_EQUAL(0, remove(filepath));
    TEST_ASSERT_EQUAL(ESP_OK, esp_vfs_fat_info(base_path, &total_bytes, &free_bytes_new));
    ESP_LOGD("fatfs info", "total_bytes=%llu, free_bytes_after_delete=%llu", total_bytes, free_bytes_new);
    TEST_ASSERT_EQUAL(free_bytes, free_bytes_new);
}

void test_fatfs_create_contiguous_file(const char* base_path, const char* full_path)
{
    size_t desired_file_size = 64;

    // Don't check for errors, file may not exist at first
    remove(full_path); // esp_vfs_fat_create_contiguous_file will fail if the file already exists

    esp_err_t err = esp_vfs_fat_create_contiguous_file(base_path, full_path, desired_file_size, true);
    TEST_ASSERT_EQUAL(ESP_OK, err);

    struct stat st;
    size_t size;

    stat(full_path, &st);
    size = st.st_size;
    TEST_ASSERT_EQUAL(desired_file_size, size);

    bool is_contiguous = false;
    err = esp_vfs_fat_test_contiguous_file(base_path, full_path, &is_contiguous);
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_TRUE(is_contiguous);
}
