/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <errno.h>
#include <sys/fcntl.h>
#include <sys/lock.h>
#include "esp_vfs_fat.h"
#ifdef CONFIG_VFS_SUPPORT_DIR
#include <sys/queue.h>
#endif
#include "vfs_fat_internal.h"
#include "esp_vfs.h"
#include "esp_log.h"
#include "ff.h"
#include "diskio_impl.h"
#include "private_include/diskio_private.h"
#if CONFIG_FATFS_HEAP_CAPS_INTERNAL || CONFIG_FATFS_HEAP_CAPS_SPIRAM
#include "esp_heap_caps.h"
#endif

#define F_WRITE_MALLOC_ZEROING_BUF_SIZE_LIMIT 512

#if !defined(FILENAME_MAX)
#define FILENAME_MAX 255
#endif

#ifdef CONFIG_VFS_SUPPORT_DIR
struct cached_data {
    FILINFO cached_fileinfo;
    char *cached_file_path;
    size_t cached_file_path_size;
};

typedef struct vfs_fat_dir_t {
    DIR dir;
    long offset;
    FF_DIR ffdir;
    FILINFO filinfo;
    struct dirent cur_dirent;
    const char *dir_path;
    struct cached_data cached_data;
    SLIST_ENTRY(vfs_fat_dir_t) open_dirs_entry;
    char path_buf[]; /* dir_path, then room for one cached entry path */
} vfs_fat_dir_t;
#endif // CONFIG_VFS_SUPPORT_DIR

#define FAT_FILE(fat_ctx, fd)       (&(fat_ctx)->files[fd].priv.fil)
#define FAT_FILE_FLAGS(fat_ctx, fd) ((fat_ctx)->files[fd].priv.flags)

/* Date and time storage formats in FAT */
typedef union {
    struct {
        uint16_t mday : 5;  /* Day of month, 1 - 31 */
        uint16_t mon : 4;   /* Month, 1 - 12 */
        uint16_t year : 7;  /* Year, counting from 1980. E.g. 37 for 2017 */
    };
    uint16_t as_int;
} fat_date_t;

typedef union {
    struct {
        uint16_t sec : 5;   /* Seconds divided by 2. E.g. 21 for 42 seconds */
        uint16_t min : 6;   /* Minutes, 0 - 59 */
        uint16_t hour : 5;  /* Hour, 0 - 23 */
    };
    uint16_t as_int;
} fat_time_t;

static const char* TAG = "vfs_fat";

static size_t sector_size_of_drive(const char* fat_drive);

static ssize_t vfs_fat_write(void* p, int fd, const void * data, size_t size);
static off_t vfs_fat_lseek(void* p, int fd, off_t size, int mode);
static ssize_t vfs_fat_read(void* ctx, int fd, void * dst, size_t size);
static ssize_t vfs_fat_pread(void *ctx, int fd, void *dst, size_t size, off_t offset);
static ssize_t vfs_fat_pwrite(void *ctx, int fd, const void *src, size_t size, off_t offset);
static int vfs_fat_open(void* ctx, const char * path, int flags, int mode);
static int vfs_fat_close(void* ctx, int fd);
static int vfs_fat_fstat(void* ctx, int fd, struct stat * st);
static int vfs_fat_fsync(void* ctx, int fd);
static int vfs_fat_fcntl(void* ctx, int fd, int cmd, int arg);
#ifdef CONFIG_VFS_SUPPORT_DIR
static int vfs_fat_stat(void* ctx, const char * path, struct stat * st);
static int vfs_fat_link(void* ctx, const char* n1, const char* n2);
static int vfs_fat_unlink(void* ctx, const char *path);
static int vfs_fat_rename(void* ctx, const char *src, const char *dst);
static DIR* vfs_fat_opendir(void* ctx, const char* name);
static struct dirent* vfs_fat_readdir(void* ctx, DIR* pdir);
static int vfs_fat_readdir_r(void* ctx, DIR* pdir, struct dirent* entry, struct dirent** out_dirent);
static long vfs_fat_telldir(void* ctx, DIR* pdir);
static void vfs_fat_seekdir(void* ctx, DIR* pdir, long offset);
static int vfs_fat_closedir(void* ctx, DIR* pdir);
static int vfs_fat_mkdir(void* ctx, const char* name, mode_t mode);
static int vfs_fat_rmdir(void* ctx, const char* name);
static int vfs_fat_access(void* ctx, const char *path, int amode);
static int vfs_fat_truncate(void* ctx, const char *path, off_t length);
static int vfs_fat_ftruncate(void* ctx, int fd, off_t length);
static int vfs_fat_utime(void* ctx, const char *path, const struct utimbuf *times);
#endif // CONFIG_VFS_SUPPORT_DIR
static int fresult_to_errno(FRESULT fr);

/* Instances registered with VFS by path, for the path-based public API */
static vfs_fat_ctx_t* s_fat_ctxs[FF_VOLUMES] = { NULL };

static size_t find_context_index(const vfs_fat_ctx_t* fat_ctx)
{
    for (size_t i = 0; i < FF_VOLUMES; i++) {
        if (s_fat_ctxs[i] == fat_ctx) {
            return i;
        }
    }
    return FF_VOLUMES;
}

vfs_fat_ctx_t* vfs_fat_find_by_path(const char* base_path)
{
    for (size_t i = 0; i < FF_VOLUMES; i++) {
        if (s_fat_ctxs[i] && !strcmp(s_fat_ctxs[i]->base_path, base_path)) {
            return s_fat_ctxs[i];
        }
    }
    return NULL;
}

#ifdef CONFIG_VFS_SUPPORT_DIR
static const esp_vfs_dir_ops_t s_vfs_fat_dir = {
    .stat_p = &vfs_fat_stat,
    .link_p = &vfs_fat_link,
    .unlink_p = &vfs_fat_unlink,
    .rename_p = &vfs_fat_rename,
    .opendir_p = &vfs_fat_opendir,
    .closedir_p = &vfs_fat_closedir,
    .readdir_p = &vfs_fat_readdir,
    .readdir_r_p = &vfs_fat_readdir_r,
    .seekdir_p = &vfs_fat_seekdir,
    .telldir_p = &vfs_fat_telldir,
    .mkdir_p = &vfs_fat_mkdir,
    .rmdir_p = &vfs_fat_rmdir,
    .access_p = &vfs_fat_access,
    .truncate_p = &vfs_fat_truncate,
    .ftruncate_p = &vfs_fat_ftruncate,
    .utime_p = &vfs_fat_utime,
};
#endif // CONFIG_VFS_SUPPORT_DIR

static const esp_vfs_fs_ops_t s_vfs_fat = {
    .write_p = &vfs_fat_write,
    .lseek_p = &vfs_fat_lseek,
    .read_p = &vfs_fat_read,
    .pread_p = &vfs_fat_pread,
    .pwrite_p = &vfs_fat_pwrite,
    .open_p = &vfs_fat_open,
    .close_p = &vfs_fat_close,
    .fstat_p = &vfs_fat_fstat,
    .fcntl_p = &vfs_fat_fcntl,
    .fsync_p = &vfs_fat_fsync,
#ifdef CONFIG_VFS_SUPPORT_DIR
    .dir = &s_vfs_fat_dir,
#endif // CONFIG_VFS_SUPPORT_DIR
};

/* Heap layout used by esp_vfs_fat_create() and esp_vfs_fat_register() */
typedef struct {
    esp_vfs_fat_ctx_t ctx;
    esp_vfs_fat_file_t files[];
} vfs_fat_block_t;

esp_vfs_fat_ctx_t* vfs_fat_alloc(size_t max_files, esp_vfs_fat_file_t** out_files)
{
    vfs_fat_block_t* block = ff_memalloc(sizeof(*block) + max_files * sizeof(esp_vfs_fat_file_t));
    if (block == NULL) {
        return NULL;
    }
    *out_files = block->files;
    return &block->ctx;
}

void vfs_fat_free(esp_vfs_fat_ctx_t* ctx)
{
    ff_memfree(ctx);
}

void vfs_fat_ctx_setup(vfs_fat_ctx_t* fat_ctx, esp_vfs_fat_file_t* files, size_t max_files, const char* fat_drive)
{
    memset(fat_ctx, 0, sizeof(*fat_ctx));
    memset(files, 0, max_files * sizeof(*files));
    fat_ctx->files = files;
    fat_ctx->max_files = max_files;
    strlcpy(fat_ctx->fat_drive, fat_drive, sizeof(fat_ctx->fat_drive));
#ifdef CONFIG_VFS_SUPPORT_DIR
    SLIST_INIT(&fat_ctx->open_dirs);
#endif
    _lock_init(&fat_ctx->lock);
}

/* A file slot's FIL is cleared between uses, so a caller-provided sector buffer is re-attached every time */
static void file_attach_buffer(vfs_fat_ctx_t* fat_ctx, size_t fd)
{
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    FIL* file = FAT_FILE(fat_ctx, fd);
    file->buf = fat_ctx->files[fd].priv.buf;
#else
    (void) fat_ctx;
    (void) fd;
#endif
}

void vfs_fat_ctx_attach_buffers(vfs_fat_ctx_t* fat_ctx, uint8_t* sector_buffers, size_t sector_size)
{
#if FF_USE_DYN_BUFFER
    fat_ctx->fs.win = sector_buffers;
#if !FF_FS_TINY
    for (size_t i = 0; i < fat_ctx->max_files; ++i) {
        fat_ctx->files[i].priv.buf = sector_buffers + (1 + i) * sector_size;
        file_attach_buffer(fat_ctx, i);
    }
#endif
#else
    (void) fat_ctx;
    (void) sector_buffers;
    (void) sector_size;
#endif
}

static void* fat_heap_alloc(size_t size)
{
#if CONFIG_FATFS_HEAP_CAPS_INTERNAL
    return heap_caps_calloc(1, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#elif CONFIG_FATFS_HEAP_CAPS_SPIRAM
    void* buffer = heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        buffer = heap_caps_calloc(1, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return buffer;
#else
    return ff_memalloc(size);
#endif
}

esp_err_t vfs_fat_alloc_sector_buffers(vfs_fat_ctx_t* fat_ctx, size_t sector_size)
{
#if FF_USE_DYN_BUFFER
    uint8_t* win = fat_heap_alloc(sector_size);
    if (win == NULL) {
        return ESP_ERR_NO_MEM;
    }
    fat_ctx->fs.win = win;
    fat_ctx->heap_win = win;
    fat_ctx->heap_sector_size = sector_size;
#else
    (void) fat_ctx;
    (void) sector_size;
#endif
    return ESP_OK;
}

esp_err_t vfs_fat_attach_lfn_buffer(vfs_fat_ctx_t* fat_ctx, void* lfn_buffer)
{
#if FF_USE_LFN == 3
    if (lfn_buffer == NULL) {
        lfn_buffer = fat_heap_alloc(FF_LFN_WORK_SIZE);
        if (lfn_buffer == NULL) {
            return ESP_ERR_NO_MEM;
        }
        fat_ctx->heap_lfn_buffer = lfn_buffer;
    }
    fat_ctx->fs.lfnwork = lfn_buffer;
#else
    (void) fat_ctx;
    (void) lfn_buffer;
#endif
    return ESP_OK;
}

void vfs_fat_ctx_teardown(vfs_fat_ctx_t* fat_ctx)
{
#if FF_USE_LFN == 3
    fat_ctx->fs.lfnwork = NULL;
    ff_memfree(fat_ctx->heap_lfn_buffer);
    fat_ctx->heap_lfn_buffer = NULL;
#endif
#if FF_USE_DYN_BUFFER
#if !FF_FS_TINY
    for (size_t i = 0; i < fat_ctx->max_files; ++i) {
        if (fat_ctx->heap_win != NULL) {
            ff_memfree(fat_ctx->files[i].priv.buf);
        }
        FAT_FILE(fat_ctx, i)->buf = NULL;
        fat_ctx->files[i].priv.buf = NULL;
    }
#endif
    ff_memfree(fat_ctx->heap_win);
    fat_ctx->heap_win = NULL;
    fat_ctx->fs.win = NULL;
#endif
    _lock_close(&fat_ctx->lock);
}

esp_vfs_fs_t esp_vfs_fat_get_fs(esp_vfs_fat_ctx_t* ctx)
{
    assert(ctx);
    return (esp_vfs_fs_t) {
        .ops = &s_vfs_fat,
        .ctx = &ctx->priv,
        .flags = ctx->priv.vfs_flags,
    };
}

esp_err_t vfs_fat_register_path(vfs_fat_ctx_t* fat_ctx, const char* base_path)
{
    if (strlen(base_path) >= sizeof(fat_ctx->base_path)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t index = find_context_index(NULL);
    if (index == FF_VOLUMES) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_vfs_register_fs_instance(base_path, esp_vfs_fat_get_fs(vfs_fat_outer(fat_ctx)));
    if (err != ESP_OK) {
        return err;
    }
    strlcpy(fat_ctx->base_path, base_path, sizeof(fat_ctx->base_path));
    s_fat_ctxs[index] = fat_ctx;
    return ESP_OK;
}

esp_err_t vfs_fat_unregister_path(vfs_fat_ctx_t* fat_ctx)
{
    size_t index = find_context_index(fat_ctx);
    if (index == FF_VOLUMES) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_vfs_unregister(fat_ctx->base_path);
    s_fat_ctxs[index] = NULL;
    fat_ctx->base_path[0] = '\0';
    return err;
}

esp_err_t esp_vfs_fat_register(const esp_vfs_fat_conf_t* conf, FATFS** out_fs)
{
    vfs_fat_ctx_t* existing = vfs_fat_find_by_path(conf->base_path);
    if (existing) {
        if (out_fs) {
            *out_fs = &existing->fs;
        }
        return ESP_ERR_INVALID_STATE;
    }

    size_t max_files = conf->max_files;
    if (max_files < 1) {
        max_files = 1;
    }

    esp_vfs_fat_file_t* files = NULL;
    esp_vfs_fat_ctx_t* ctx = vfs_fat_alloc(max_files, &files);
    if (ctx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    vfs_fat_ctx_t* fat_ctx = &ctx->priv;
    vfs_fat_ctx_setup(fat_ctx, files, max_files, conf->fat_drive);
    fat_ctx->legacy = true;

    esp_err_t err = vfs_fat_attach_lfn_buffer(fat_ctx, NULL);
    if (err != ESP_OK) {
        vfs_fat_ctx_teardown(fat_ctx);
        vfs_fat_free(ctx);
        return err;
    }

    err = vfs_fat_alloc_sector_buffers(fat_ctx, sector_size_of_drive(conf->fat_drive));
    if (err != ESP_OK) {
        vfs_fat_ctx_teardown(fat_ctx);
        vfs_fat_free(ctx);
        return err;
    }

    err = vfs_fat_register_path(fat_ctx, conf->base_path);
    if (err != ESP_OK) {
        vfs_fat_ctx_teardown(fat_ctx);
        vfs_fat_free(ctx);
        return err;
    }

    if (out_fs) {
        *out_fs = &fat_ctx->fs;
    }
    return ESP_OK;
}

#ifndef CONFIG_IDF_TARGET_LINUX
esp_err_t esp_vfs_fat_register_cfg(const esp_vfs_fat_conf_t* conf, FATFS** out_fs) __attribute__((alias("esp_vfs_fat_register")));
#else
// Avoid using __attribute__((alias)) here since linux target builds on macOS fail to compile.
esp_err_t esp_vfs_fat_register_cfg(const esp_vfs_fat_conf_t* conf, FATFS** out_fs)
{
    return esp_vfs_fat_register(conf, out_fs);
}
#endif

esp_err_t esp_vfs_fat_unregister_path(const char* base_path)
{
    vfs_fat_ctx_t* fat_ctx = vfs_fat_find_by_path(base_path);
    if (fat_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!fat_ctx->legacy) {
        ESP_LOGE(TAG, "%s was not registered by esp_vfs_fat_register, unmount it with the matching function", base_path);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = vfs_fat_unregister_path(fat_ctx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_vfs_unregister failed (0x%x), cleaning up anyway", err); // should not happen, but if it does, we don't want to leak memory and keep the VFS in a broken state
    }
    vfs_fat_ctx_teardown(fat_ctx);
    vfs_fat_free(vfs_fat_outer(fat_ctx));
    return err;
}

static esp_err_t fat_info(vfs_fat_ctx_t* fat_ctx, uint64_t* out_total_bytes, uint64_t* out_free_bytes);

esp_err_t esp_vfs_fat_info(const char* base_path,
                           uint64_t* out_total_bytes,
                           uint64_t* out_free_bytes)
{
    vfs_fat_ctx_t* fat_ctx = vfs_fat_find_by_path(base_path);
    if (fat_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return fat_info(fat_ctx, out_total_bytes, out_free_bytes);
}

esp_err_t esp_vfs_fat_ctx_info(esp_vfs_fat_ctx_t* ctx, uint64_t* out_total_bytes, uint64_t* out_free_bytes)
{
    if (ctx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return fat_info(&ctx->priv, out_total_bytes, out_free_bytes);
}

static esp_err_t fat_info(vfs_fat_ctx_t* fat_ctx, uint64_t* out_total_bytes, uint64_t* out_free_bytes)
{
    char* path = fat_ctx->fat_drive;

    FATFS* fs;
    DWORD free_clusters;
    int res = f_getfree(path, &free_clusters, &fs);
    if (res != FR_OK) {
        ESP_LOGE(TAG, "Failed to get number of free clusters (%d)", res);
        errno = fresult_to_errno(res);
        return ESP_FAIL;
    }
    uint64_t total_sectors = ((uint64_t)(fs->n_fatent - 2)) * fs->csize;
    uint64_t free_sectors = ((uint64_t)free_clusters) * fs->csize;
    WORD sector_size = FF_MIN_SS; // 512
#if FF_MAX_SS != FF_MIN_SS
    sector_size = fs->ssize;
#endif

    // Assuming the total size is < 4GiB, should be true for SPI Flash
    if (out_total_bytes != NULL) {
        *out_total_bytes = total_sectors * sector_size;
    }
    if (out_free_bytes != NULL) {
        *out_free_bytes = free_sectors * sector_size;
    }
    return ESP_OK;
}

static int get_next_fd(vfs_fat_ctx_t* fat_ctx)
{
    for (size_t i = 0; i < fat_ctx->max_files; ++i) {
        if (FAT_FILE(fat_ctx, i)->obj.fs == NULL) {
            return (int) i;
        }
    }
    return -1;
}

static int fat_mode_conv(int m)
{
    int res = 0;
    int acc_mode = m & O_ACCMODE;
    if (acc_mode == O_RDONLY) {
        res |= FA_READ;
    } else if (acc_mode == O_WRONLY) {
        res |= FA_WRITE;
    } else if (acc_mode == O_RDWR) {
        res |= FA_READ | FA_WRITE;
    }
    if ((m & O_CREAT) && (m & O_EXCL)) {
        res |= FA_CREATE_NEW;
    } else if ((m & O_CREAT) && (m & O_TRUNC)) {
        res |= FA_CREATE_ALWAYS;
    } else if ((m & O_APPEND) || (m & O_CREAT)) {
        res |= FA_OPEN_ALWAYS;
    } else {
        res |= FA_OPEN_EXISTING;
    }
    return res;
}

static int fresult_to_errno(FRESULT fr)
{
    switch(fr) {
        case FR_DISK_ERR:       return EIO;
        case FR_INT_ERR:        return EIO;
        case FR_NOT_READY:      return ENODEV;
        case FR_NO_FILE:        return ENOENT;
        case FR_NO_PATH:        return ENOENT;
        case FR_INVALID_NAME:   return EINVAL;
        case FR_DENIED:         return EACCES;
        case FR_EXIST:          return EEXIST;
        case FR_INVALID_OBJECT: return EBADF;
        case FR_WRITE_PROTECTED: return EACCES;
        case FR_INVALID_DRIVE:  return ENXIO;
        case FR_NOT_ENABLED:    return ENODEV;
        case FR_NO_FILESYSTEM:  return ENODEV;
        case FR_MKFS_ABORTED:   return EINTR;
        case FR_TIMEOUT:        return ETIMEDOUT;
        case FR_LOCKED:         return EACCES;
        case FR_NOT_ENOUGH_CORE: return ENOMEM;
        case FR_TOO_MANY_OPEN_FILES: return ENFILE;
        case FR_INVALID_PARAMETER: return EINVAL;
        case FR_OK: return 0;
    }
    assert(0 && "unhandled FRESULT");
    return ENOTSUP;
}

#if !FF_FS_TINY && FF_USE_DYN_BUFFER
/* Sector size of a mounted volume, or FF_MAX_SS when it is not known yet */
static size_t mounted_sector_size(const FATFS* fs)
{
#if FF_MAX_SS != FF_MIN_SS
    if (fs->ssize != 0) {
        return fs->ssize;
    }
#else
    (void) fs;
#endif
    return FF_MAX_SS;
}
#endif

/* Sector size of the drive named by fat_drive ("0:"), or FF_MAX_SS if it cannot be queried */
static size_t sector_size_of_drive(const char* fat_drive)
{
    if (fat_drive == NULL || fat_drive[0] < '0' || fat_drive[0] > '9') {
        return FF_MAX_SS;
    }
    UINT sector_size = 0;
    if (ff_diskio_get_sector_size((BYTE)(fat_drive[0] - '0'), &sector_size) != RES_OK
            || sector_size == 0 || sector_size > FF_MAX_SS) {
        return FF_MAX_SS;
    }
    return sector_size;
}

/* A FIL that is not an instance file slot needs its own sector window when buffers are dynamic */
static bool fil_prepare(FIL* file, const vfs_fat_ctx_t* fat_ctx)
{
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    file->buf = fat_heap_alloc(mounted_sector_size(&fat_ctx->fs));
    return file->buf != NULL;
#else
    (void) file;
    (void) fat_ctx;
    return true;
#endif
}

static void fil_release(FIL* file)
{
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    if (file != NULL) {
        ff_memfree(file->buf);
        file->buf = NULL;
    }
#else
    (void) file;
#endif
}

/* A wrapper-allocated file window lives only while the file is open */
static bool file_alloc_buffer(vfs_fat_ctx_t* ctx, int fd)
{
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    if (ctx->heap_win != NULL) {
        ctx->files[fd].priv.buf = fat_heap_alloc(ctx->heap_sector_size);
        if (ctx->files[fd].priv.buf == NULL) {
            return false;
        }
        file_attach_buffer(ctx, fd);
    }
#else
    (void) ctx;
    (void) fd;
#endif
    return true;
}

static void file_cleanup(vfs_fat_ctx_t* ctx, int fd)
{
    memset(FAT_FILE(ctx, fd), 0, sizeof(FIL));
#if !FF_FS_TINY && FF_USE_DYN_BUFFER
    if (ctx->heap_win != NULL) {
        ff_memfree(ctx->files[fd].priv.buf);
        ctx->files[fd].priv.buf = NULL;
    }
#endif
    file_attach_buffer(ctx, fd);
}

/**
 * @brief Prepend drive letters to path names
 * This function returns new path path pointers, pointing to a temporary buffer
 * inside ctx.
 * @note Call this function with ctx->lock acquired. Paths are valid while the
 *       lock is held.
 * @param ctx vfs_fat_ctx_t context
 * @param[inout] path as input, pointer to the path; as output, pointer to the new path
 * @param[inout] path2 as input, pointer to the path; as output, pointer to the new path
 */
static void prepend_drive_to_path(vfs_fat_ctx_t * ctx, const char ** path, const char ** path2){
    snprintf(ctx->tmp_path_buf, sizeof(ctx->tmp_path_buf), "%s%s", ctx->fat_drive, *path);
    *path = ctx->tmp_path_buf;
    if(path2){
        snprintf(ctx->tmp_path_buf2, sizeof(ctx->tmp_path_buf2), "%s%s", ((vfs_fat_ctx_t*)ctx)->fat_drive, *path2);
        *path2 = ctx->tmp_path_buf2;
    }
}

static int vfs_fat_open(void* ctx, const char * path, int flags, int mode)
{
    ESP_LOGV(TAG, "%s: path=\"%s\", flags=%x, mode=%x", __func__, path, flags, mode);
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    int fd = -1;
    int ret = -1;

    _lock_acquire(&fat_ctx->lock);
    do {
        prepend_drive_to_path(fat_ctx, &path, NULL);
        fd = get_next_fd(fat_ctx);
        if (fd < 0) {
            ESP_LOGE(TAG, "open: no free file descriptors");
            errno = ENFILE;
            break;
        }

        if (!file_alloc_buffer(fat_ctx, fd)) {
            errno = ENOMEM;
            fd = -1;
            break;
        }

        FRESULT res = f_open(FAT_FILE(fat_ctx, fd), path, fat_mode_conv(flags));
        if (res != FR_OK) {
            file_cleanup(fat_ctx, fd);
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            fd = -1;
            break;
        }

#ifdef CONFIG_FATFS_USE_FASTSEEK
        FIL* file = FAT_FILE(fat_ctx, fd);
        //fast-seek is only allowed in read mode, since file cannot be expanded
        //to use it.
        if (!(fat_mode_conv(flags) & (FA_WRITE))) {
            file->cltbl = fat_ctx->files[fd].priv.clmt;
            file->cltbl[0] = CONFIG_FATFS_FAST_SEEK_BUFFER_SIZE;
            res = f_lseek(file, CREATE_LINKMAP);
            ESP_LOGD(TAG, "%s: fast-seek has: %s",
                    __func__,
                    (res == FR_OK) ? "activated" : "failed");
            if (res != FR_OK) {
                ESP_LOGW(TAG, "%s: fast-seek not activated reason code: %d",
                        __func__, res);
                //If linkmap creation fails, fallback to the non fast seek.
                file->cltbl = NULL;
            }
        } else {
            file->cltbl = NULL;
        }
#endif

        // O_APPEND need to be stored because it is not compatible with FA_OPEN_APPEND:
        //  - FA_OPEN_APPEND means to jump to the end of file only after open()
        //  - O_APPEND means to jump to the end only before each write()
        // Other VFS drivers handles O_APPEND well (to the best of my knowledge),
        // therefore this flag is stored here (at this VFS level) in order to save
        // memory.
        FAT_FILE_FLAGS(fat_ctx, fd) = (flags & (O_APPEND | O_ACCMODE));
        ret = fd;
    } while (0);
    _lock_release(&fat_ctx->lock);
    return ret;
}

static ssize_t vfs_fat_write(void* ctx, int fd, const void * data, size_t size)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FIL* file = FAT_FILE(fat_ctx, fd);
    FRESULT res = FR_OK;
    UINT written = 0;
    ssize_t ret = -1;

    _lock_acquire(&fat_ctx->lock);
    do {
        if (FAT_FILE_FLAGS(fat_ctx, fd) & O_APPEND) {
            res = f_lseek(file, f_size(file));
            if (res != FR_OK) {
                ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
                errno = fresult_to_errno(res);
                break;
            }
        }
        res = f_write(file, data, size, &written);
        if (((written == 0) && (size != 0)) && (res == 0)) {
            errno = ENOSPC;
            break;
        }
        if (res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            if (written == 0) {
                break;
            }
        }

#if CONFIG_FATFS_IMMEDIATE_FSYNC
        if (written > 0) {
            res = f_sync(file);
            if (res != FR_OK) {
                ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
                errno = fresult_to_errno(res);
                break;
            }
        }
#endif
        ret = written;
    } while (0);
    _lock_release(&fat_ctx->lock);
    return ret;
}

static ssize_t vfs_fat_read(void* ctx, int fd, void * dst, size_t size)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FIL* file = FAT_FILE(fat_ctx, fd);
    UINT read = 0;

    _lock_acquire(&fat_ctx->lock);
    FRESULT res = f_read(file, dst, size, &read);
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        if (read == 0) {
            _lock_release(&fat_ctx->lock);
            return -1;
        }
    }
    _lock_release(&fat_ctx->lock);
    return read;
}

static ssize_t vfs_fat_pread(void *ctx, int fd, void *dst, size_t size, off_t offset)
{
    ssize_t ret = -1;
    vfs_fat_ctx_t *fat_ctx = (vfs_fat_ctx_t *) ctx;
    _lock_acquire(&fat_ctx->lock);
    FIL *file = FAT_FILE(fat_ctx, fd);
    const off_t prev_pos = f_tell(file);

    do {
        FRESULT f_res = f_lseek(file, offset);
        if (f_res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            errno = fresult_to_errno(f_res);
            break;
        }

        UINT read = 0;
        f_res = f_read(file, dst, size, &read);
        if (f_res == FR_OK) {
            ret = read;
        } else {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            errno = fresult_to_errno(f_res);
            // No return yet - need to restore previous position
        }

        f_res = f_lseek(file, prev_pos);
        if (f_res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            if (ret >= 0) {
                errno = fresult_to_errno(f_res);
            } // else f_read failed so errno shouldn't be overwritten
            ret = -1; // in case the read was successful but the seek wasn't
        }
    } while (0);

    _lock_release(&fat_ctx->lock);
    return ret;
}

static ssize_t vfs_fat_pwrite(void *ctx, int fd, const void *src, size_t size, off_t offset)
{
    ssize_t ret = -1;
    vfs_fat_ctx_t *fat_ctx = (vfs_fat_ctx_t *) ctx;
    _lock_acquire(&fat_ctx->lock);
    FIL *file = FAT_FILE(fat_ctx, fd);
    const off_t prev_pos = f_tell(file);

    do {
        FRESULT f_res = f_lseek(file, offset);
        if (f_res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            errno = fresult_to_errno(f_res);
            break;
        }

        UINT wr = 0;
        f_res = f_write(file, src, size, &wr);
        if (((wr == 0) && (size != 0)) && (f_res == 0)) {
            errno = ENOSPC;
            ret = -1;
            FRESULT seek_res = f_lseek(file, prev_pos);
            if (seek_res != FR_OK) {
                ESP_LOGE(TAG, "%s: f_lseek restore after ENOSPC write failed (fresult=%d)", __func__, seek_res);
            }
            break;
        }
        if (f_res == FR_OK) {
            ret = wr;
        } else {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            errno = fresult_to_errno(f_res);
            // No return yet - need to restore previous position
        }

        f_res = f_lseek(file, prev_pos);
        if (f_res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res);
            if (ret >= 0) {
                errno = fresult_to_errno(f_res);
            } // else f_write failed so errno shouldn't be overwritten
            ret = -1; // in case the write was successful but the seek wasn't
        }

#if CONFIG_FATFS_IMMEDIATE_FSYNC
        if (wr > 0) {
            FRESULT f_res2 = f_sync(file); // We need new result to check whether we can overwrite errno
            if (f_res2 != FR_OK) {
                ESP_LOGD(TAG, "%s: fresult=%d", __func__, f_res2);
                if (f_res == FR_OK) {
                    errno = fresult_to_errno(f_res2);
                }
                ret = -1;
            }
        }
#endif
    } while (0);

    _lock_release(&fat_ctx->lock);
    return ret;
}

static int vfs_fat_fsync(void* ctx, int fd)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FIL* file = FAT_FILE(fat_ctx, fd);
    _lock_acquire(&fat_ctx->lock);
    FRESULT res = f_sync(file);
    _lock_release(&fat_ctx->lock);
    int rc = 0;
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        rc = -1;
    }
    return rc;
}

static int vfs_fat_close(void* ctx, int fd)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    FIL* file = FAT_FILE(fat_ctx, fd);

#ifdef CONFIG_FATFS_USE_FASTSEEK
    file->cltbl = NULL;
#endif

    FRESULT res = f_close(file);
    file_cleanup(fat_ctx, fd);
    _lock_release(&fat_ctx->lock);
    int rc = 0;
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        rc = -1;
    }
    return rc;
}

static off_t vfs_fat_lseek(void* ctx, int fd, off_t offset, int mode)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FIL* file = FAT_FILE(fat_ctx, fd);
    off_t ret = -1;

    _lock_acquire(&fat_ctx->lock);
    do {
        off_t new_pos;
        if (mode == SEEK_SET) {
            new_pos = offset;
        } else if (mode == SEEK_CUR) {
            off_t cur_pos = f_tell(file);
            new_pos = cur_pos + offset;
        } else if (mode == SEEK_END) {
            off_t size = f_size(file);
            new_pos = size + offset;
        } else {
            errno = EINVAL;
            break;
        }

#if FF_FS_EXFAT
        ESP_LOGD(TAG, "%s: offset=%ld, filesize:=%" PRIu64, __func__, new_pos, f_size(file));
#else
        ESP_LOGD(TAG, "%s: offset=%ld, filesize:=%" PRIu32, __func__, new_pos, f_size(file));
#endif
        FRESULT res = f_lseek(file, new_pos);
        if (res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            break;
        }
        ret = new_pos;
    } while (0);
    _lock_release(&fat_ctx->lock);
    return ret;
}

static int vfs_fat_fstat(void* ctx, int fd, struct stat * st)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FIL* file = FAT_FILE(fat_ctx, fd);
    _lock_acquire(&fat_ctx->lock);
    memset(st, 0, sizeof(*st));
    st->st_size = f_size(file);
    st->st_mode = S_IRWXU | S_IRWXG | S_IRWXO | S_IFREG;
    st->st_mtime = 0;
    st->st_atime = 0;
    st->st_ctime = 0;
    st->st_blksize = CONFIG_FATFS_VFS_FSTAT_BLKSIZE;
    _lock_release(&fat_ctx->lock);
    return 0;
}

static int vfs_fat_fcntl(void* ctx, int fd, int cmd, int arg)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    int result;
    switch (cmd) {
        case F_GETFL:
            result = FAT_FILE_FLAGS(fat_ctx, fd);
            break;
        case F_SETFL: {
            /* POSIX: F_SETFL changes status flags only; access mode is immutable.
             * FatFS honors O_APPEND on write(). O_NONBLOCK is stored for F_GETFL
             * round-trip but does not make I/O non-blocking. */
            const uint32_t setfl_mask = (uint32_t)(O_APPEND | O_NONBLOCK);
            FAT_FILE_FLAGS(fat_ctx, fd) = (FAT_FILE_FLAGS(fat_ctx, fd) & ~setfl_mask) | ((uint32_t)arg & setfl_mask);
            result = 0;
            break;
        }
        // no-ops:
        case F_SETLK:
        case F_SETLKW:
        case F_GETLK:
            result = 0;
            break;
        default:
            errno = EINVAL;
            result = -1;
            break;
    }
    _lock_release(&fat_ctx->lock);
    return result;
}

#ifdef CONFIG_VFS_SUPPORT_DIR

static inline mode_t get_stat_mode(bool is_dir)
{
    return S_IRWXU | S_IRWXG | S_IRWXO |
            ((is_dir) ? S_IFDIR : S_IFREG);
}

static void update_stat_struct(struct stat *st, FILINFO *info)
{
    memset(st, 0, sizeof(*st));
    st->st_size = info->fsize;
    st->st_mode = get_stat_mode((info->fattrib & AM_DIR) != 0);
    fat_date_t fdate = { 0 };
    fdate.as_int = info->fdate;
    fat_time_t ftime = { 0 };
    ftime.as_int = info->ftime;
    struct tm tm = { 0 };
    tm.tm_mday = fdate.mday;
    tm.tm_mon = fdate.mon - 1;    /* unlike tm_mday, tm_mon is zero-based */
    tm.tm_year = fdate.year + 80;
    tm.tm_sec = ftime.sec * 2;
    tm.tm_min = ftime.min;
    tm.tm_hour = ftime.hour;
    /* FAT doesn't keep track if the time was DST or not, ask the C library
     * to try to figure this out. Note that this may yield incorrect result
     * in the hour before the DST comes in effect, when the local time can't
     * be converted to UTC uniquely.
     */
    tm.tm_isdst = -1;
    st->st_mtime = mktime(&tm);
    st->st_atime = 0;
    st->st_ctime = 0;
}

static vfs_fat_dir_t *vfs_fat_dir_alloc(const char *dir_path)
{
    const size_t dir_len = strlen(dir_path);
#if FF_USE_LFN
    const size_t buf_size = dir_len + 1 + FF_LFN_BUF + 2;
#else
    const size_t buf_size = dir_len + 1 + FF_SFN_BUF + 2;
#endif
    vfs_fat_dir_t *fat_dir = ff_memalloc(sizeof(vfs_fat_dir_t) + buf_size);
    if (fat_dir == NULL) {
        return NULL;
    }
    memset(fat_dir, 0, sizeof(*fat_dir));
    strcpy(fat_dir->path_buf, dir_path);
    fat_dir->dir_path = fat_dir->path_buf;
    fat_dir->cached_data.cached_file_path = fat_dir->path_buf + dir_len + 1;
    fat_dir->cached_data.cached_file_path_size = buf_size - (dir_len + 1);
    return fat_dir;
}

static void vfs_fat_clear_dir_stat_cache(vfs_fat_dir_t *fat_dir)
{
    memset(&fat_dir->cached_data.cached_fileinfo, 0, sizeof(fat_dir->cached_data.cached_fileinfo));
    if (fat_dir->cached_data.cached_file_path != NULL) {
        fat_dir->cached_data.cached_file_path[0] = '\0';
    }
}

static void vfs_fat_invalidate_stat_cache(vfs_fat_ctx_t *fat_ctx, const char *path)
{
    vfs_fat_dir_t *fat_dir;
    SLIST_FOREACH(fat_dir, &fat_ctx->open_dirs, open_dirs_entry) {
        if (fat_dir->cached_data.cached_file_path != NULL &&
                fat_dir->cached_data.cached_file_path[0] != '\0' &&
                strcmp(path, fat_dir->cached_data.cached_file_path) == 0) {
            vfs_fat_clear_dir_stat_cache(fat_dir);
        }
    }
}

static bool vfs_fat_consume_stat_cache(vfs_fat_ctx_t *fat_ctx, const char *path, struct stat *st)
{
    vfs_fat_dir_t *fat_dir;
    SLIST_FOREACH(fat_dir, &fat_ctx->open_dirs, open_dirs_entry) {
        if (fat_dir->cached_data.cached_file_path != NULL &&
                fat_dir->cached_data.cached_file_path[0] != '\0' &&
                strcmp(path, fat_dir->cached_data.cached_file_path) == 0) {
            update_stat_struct(st, &fat_dir->cached_data.cached_fileinfo);
            vfs_fat_clear_dir_stat_cache(fat_dir);
            return true;
        }
    }
    return false;
}

static void vfs_fat_cache_readdir_entry(vfs_fat_dir_t *fat_dir)
{
    vfs_fat_clear_dir_stat_cache(fat_dir);
    if (strcmp(fat_dir->dir_path, "/") == 0) {
        snprintf(fat_dir->cached_data.cached_file_path, fat_dir->cached_data.cached_file_path_size,
                 "/%s", fat_dir->filinfo.fname);
    } else {
        snprintf(fat_dir->cached_data.cached_file_path, fat_dir->cached_data.cached_file_path_size,
                 "%s/%s", fat_dir->dir_path, fat_dir->filinfo.fname);
    }
    fat_dir->cached_data.cached_fileinfo = fat_dir->filinfo;
}

static int vfs_fat_stat(void* ctx, const char * path, struct stat * st)
{
    if (strcmp(path, "/") == 0) {
        /* FatFS f_stat function does not work for the drive root.
         * Just pretend that this is a directory.
         */
        memset(st, 0, sizeof(*st));
        st->st_mode = get_stat_mode(true);
        return 0;
    }

    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FILINFO info;
    FRESULT res = FR_OK;
    int ret = -1;
    bool use_cache = false;

    _lock_acquire(&fat_ctx->lock);
    do {
        if (vfs_fat_consume_stat_cache(fat_ctx, path, st)) {
            use_cache = true;
            ret = 0;
            break;
        }

        prepend_drive_to_path(fat_ctx, &path, NULL);
        res = f_stat(path, &info);
        if (res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            break;
        }
        ret = 0;
    } while (0);
    _lock_release(&fat_ctx->lock);

    if (ret == 0 && !use_cache) {
        update_stat_struct(st, &info);
    }
    return ret;
}

static int vfs_fat_unlink(void* ctx, const char *path)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    vfs_fat_invalidate_stat_cache(fat_ctx, path);
    prepend_drive_to_path(fat_ctx, &path, NULL);
    FRESULT res = f_unlink(path);
    _lock_release(&fat_ctx->lock);
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }
    return 0;
}

/* Copy whole file from src into dst. Callers open src at offset 0. */
static FRESULT vfs_fat_copy_contents(FIL *src, FIL *dst, void *buf, size_t buf_size)
{
    size_t size_left = f_size(src);

    while (size_left > 0) {
        UINT will_copy = (UINT) ((size_left < buf_size) ? size_left : buf_size);
        UINT read = 0;
        FRESULT res = f_read(src, buf, will_copy, &read);
        if (res != FR_OK) {
            return res;
        }
        if (read != will_copy) {
            return FR_DISK_ERR;
        }

        UINT written = 0;
        res = f_write(dst, buf, will_copy, &written);
        if (res != FR_OK) {
            return res;
        }
        if (written != will_copy) {
            return FR_DISK_ERR;
        }

        size_left -= will_copy;
    }

    return FR_OK;
}

static int vfs_fat_link(void* ctx, const char* n1, const char* n2)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    FRESULT res = FR_OK;
    int ret = 0;
    bool opened_old = false;
    bool opened_new = false;
    bool lock_held = true;
    FIL* pf1 = NULL;
    FIL* pf2 = NULL;
    void* buf = NULL;

    _lock_acquire(&fat_ctx->lock);
    prepend_drive_to_path(fat_ctx, &n1, &n2);

    const size_t copy_buf_size = fat_ctx->fs.csize;
    pf1 = (FIL*) ff_memalloc(sizeof(FIL));
    pf2 = (FIL*) ff_memalloc(sizeof(FIL));
    if (pf1 != NULL) {
        memset(pf1, 0, sizeof(*pf1));
    }
    if (pf2 != NULL) {
        memset(pf2, 0, sizeof(*pf2));
    }

    buf = ff_memalloc(copy_buf_size);
    if (buf == NULL || pf1 == NULL || pf2 == NULL) {
        ESP_LOGD(TAG, "alloc failed, pf1=%p, pf2=%p, buf=%p", pf1, pf2, buf);
        errno = ENOMEM;
        ret = -1;
        goto cleanup;
    }

    if (!fil_prepare(pf1, fat_ctx) || !fil_prepare(pf2, fat_ctx)) {
        ESP_LOGD(TAG, "link sector buffer alloc failed");
        errno = ENOMEM;
        ret = -1;
        goto cleanup;
    }

    res = f_open(pf1, n1, FA_READ | FA_OPEN_EXISTING);
    if (res != FR_OK) {
        goto cleanup;
    }
    opened_old = true;

    res = f_open(pf2, n2, FA_WRITE | FA_CREATE_NEW);
#if !CONFIG_FATFS_LINK_LOCK
    _lock_release(&fat_ctx->lock);
    lock_held = false;
#endif
    if (res != FR_OK) {
        goto cleanup;
    }
    opened_new = true;

    res = vfs_fat_copy_contents(pf1, pf2, buf, copy_buf_size);

cleanup:
    if (opened_new) {
        f_close(pf2);
    }
    if (opened_old) {
        f_close(pf1);
    }
    if (lock_held) {
        _lock_release(&fat_ctx->lock);
    }

    free(buf);
    if (pf2 != NULL) {
        fil_release(pf2);
        free(pf2);
    }
    if (pf1 != NULL) {
        fil_release(pf1);
        free(pf1);
    }
    if (ret == 0 && res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }

    return ret;
}


#ifdef CONFIG_FATFS_VFS_RENAME_REJECTS_SELF_NESTING
/*
 * Start cluster of the directory named by `path`, or 0 if `path` does not name
 * a directory. A FAT12/FAT16 root directory has no cluster and reports 0 as
 * well, so a zero result carries no identity and must not be compared.
 */
static DWORD fat_dir_start_cluster(const char *path)
{
    FF_DIR dir;
    if (f_opendir(&dir, path) != FR_OK) {
        return 0;
    }
    DWORD start_cluster = dir.obj.sclust;
    f_closedir(&dir);
    return start_cluster;
}

/*
 * Reject moving a directory into its own subtree. f_rename() does not check for
 * this and would leave the directory reachable only from inside itself, which
 * corrupts the volume. Called with the context lock held and with paths that
 * already carry the drive prefix. Returns 0 if the rename may proceed, or the
 * errno to report.
 *
 * FatFs resolves names through directory entries, so a destination spelled
 * differently from the source, through an 8.3 alias or a case difference FatFs
 * folds, still leads back to the same directory. Each ancestor of `dst` is
 * therefore resolved and compared by start cluster rather than by path bytes.
 */
static int vfs_fat_check_self_nesting(const char *src, const char *dst)
{
    DWORD src_cluster = fat_dir_start_cluster(src);
    if (src_cluster == 0) {
        /* Only a directory has a subtree to be moved into. */
        return 0;
    }

    char dst_buf[FILENAME_MAX + 3];
    size_t dst_len = strlen(dst);
    if (dst_len >= sizeof(dst_buf)) {
        return ENAMETOOLONG;
    }
    memcpy(dst_buf, dst, dst_len + 1);

    char *cursor = dst_buf;
    if (cursor[0] != '\0' && cursor[1] == ':') {
        cursor += 2;
    }
    while (*cursor == '/') {
        cursor++;
    }

    /* Each separator ends an ancestor of `dst`. `dst` itself is not examined:
     * renaming an entry onto itself is not nesting. */
    for (char *sep = strchr(cursor, '/'); sep != NULL; sep = strchr(sep + 1, '/')) {
        *sep = '\0';
        DWORD ancestor_cluster = fat_dir_start_cluster(dst_buf);
        *sep = '/';
        if (ancestor_cluster != 0 && ancestor_cluster == src_cluster) {
            return EINVAL;
        }
    }

    return 0;
}
#endif // CONFIG_FATFS_VFS_RENAME_REJECTS_SELF_NESTING

#ifdef CONFIG_FATFS_VFS_RENAME_REPLACES_DESTINATION
/*
 * Handle f_rename() refusing an existing destination, applying the POSIX rules
 * for what may replace what. Called with the context lock held and with paths
 * that already carry the drive prefix. Returns 0 once the rename has been
 * carried out, or the errno to report.
 *
 * f_rename() reports FR_EXIST only when the destination resolves to a
 * different directory entry than the source, so renaming an entry to itself,
 * including through another spelling of the same name, never gets here and
 * succeeds on its own.
 */
static int vfs_fat_replace_destination(const char *src, const char *dst)
{
    FILINFO src_info;
    FRESULT fr = f_stat(src, &src_info);
    if (fr != FR_OK) {
        return fresult_to_errno(fr);
    }
    FILINFO dst_info;
    fr = f_stat(dst, &dst_info);
    if (fr != FR_OK) {
        return fresult_to_errno(fr);
    }

    bool src_is_dir = (src_info.fattrib & AM_DIR) != 0;
    bool dst_is_dir = (dst_info.fattrib & AM_DIR) != 0;

    /* POSIX only allows an entry to be replaced by one of the same kind. This
     * has to be checked before removing anything: f_unlink() would happily
     * delete an empty directory to make way for a file. */
    if (src_is_dir && !dst_is_dir) {
        return ENOTDIR;
    }
    if (!src_is_dir && dst_is_dir) {
        return EISDIR;
    }
    if (dst_info.fattrib & AM_RDO) {
        return EACCES;
    }

    fr = f_unlink(dst);
    if (fr == FR_DENIED && dst_is_dir) {
        /* A writable directory is only denied removal while it still has
         * entries. */
        return ENOTEMPTY;
    }
    if (fr != FR_OK) {
        return fresult_to_errno(fr);
    }

    fr = f_rename(src, dst);
    return (fr == FR_OK) ? 0 : fresult_to_errno(fr);
}
#endif // CONFIG_FATFS_VFS_RENAME_REPLACES_DESTINATION

/*
 * Carry out the rename itself. Called with the context lock held and with paths
 * that already carry the drive prefix. Returns 0 on success, or the errno to
 * report.
 */
static int vfs_fat_rename_locked(const char *src, const char *dst)
{
#ifdef CONFIG_FATFS_VFS_RENAME_REJECTS_SELF_NESTING
    int nesting_errno = vfs_fat_check_self_nesting(src, dst);
    if (nesting_errno != 0) {
        return nesting_errno;
    }
#endif

    FRESULT res = f_rename(src, dst);
#ifdef CONFIG_FATFS_VFS_RENAME_REPLACES_DESTINATION
    if (res == FR_EXIST) {
        return vfs_fat_replace_destination(src, dst);
    }
#endif
    return (res == FR_OK) ? 0 : fresult_to_errno(res);
}

static int vfs_fat_rename(void* ctx, const char *src, const char *dst)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    vfs_fat_invalidate_stat_cache(fat_ctx, src);
    vfs_fat_invalidate_stat_cache(fat_ctx, dst);
    prepend_drive_to_path(fat_ctx, &src, &dst);

    int posix_errno = vfs_fat_rename_locked(src, dst);

    _lock_release(&fat_ctx->lock);

    if (posix_errno != 0) {
        ESP_LOGD(TAG, "%s: errno=%d", __func__, posix_errno);
        errno = posix_errno;
        return -1;
    }
    return 0;
}

static DIR* vfs_fat_opendir(void* ctx, const char* name)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    vfs_fat_dir_t* fat_dir = NULL;
    DIR* ret = NULL;

    _lock_acquire(&fat_ctx->lock);
    do {
        fat_dir = vfs_fat_dir_alloc(name);
        if (!fat_dir) {
            errno = ENOMEM;
            break;
        }

        prepend_drive_to_path(fat_ctx, &name, NULL);
        FRESULT res = f_opendir(&fat_dir->ffdir, name);
        if (res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            free(fat_dir);
            fat_dir = NULL;
            break;
        }

        SLIST_INSERT_HEAD(&fat_ctx->open_dirs, fat_dir, open_dirs_entry);
        ret = (DIR*) fat_dir;
    } while (0);
    _lock_release(&fat_ctx->lock);
    return ret;
}

static int vfs_fat_closedir(void* ctx, DIR* pdir)
{
    assert(pdir);
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    vfs_fat_dir_t* fat_dir = (vfs_fat_dir_t*) pdir;

    _lock_acquire(&fat_ctx->lock);
    SLIST_REMOVE(&fat_ctx->open_dirs, fat_dir, vfs_fat_dir_t, open_dirs_entry);
    vfs_fat_clear_dir_stat_cache(fat_dir);
    _lock_release(&fat_ctx->lock);

    FRESULT res = f_closedir(&fat_dir->ffdir);
    free(pdir);
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }
    return 0;
}

static struct dirent* vfs_fat_readdir(void* ctx, DIR* pdir)
{
    assert(ctx);
    assert(pdir);
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    vfs_fat_dir_t* fat_dir = (vfs_fat_dir_t*) pdir;
    struct dirent* out_dirent;
    int err = vfs_fat_readdir_r(ctx, pdir, &fat_dir->cur_dirent, &out_dirent);
    if (err != 0) {
        errno = err;
        return NULL;
    }
    if (out_dirent == NULL) {
        return NULL;
    }

    /* Cache FILINFO per directory stream so a following stat() on the same path
     * can reuse data already obtained by readdir (see GH #10220). */
    _lock_acquire(&fat_ctx->lock);
    vfs_fat_cache_readdir_entry(fat_dir);
    _lock_release(&fat_ctx->lock);
    return out_dirent;
}

static int vfs_fat_readdir_r(void* ctx, DIR* pdir,
        struct dirent* entry, struct dirent** out_dirent)
{
    assert(pdir);
    vfs_fat_dir_t* fat_dir = (vfs_fat_dir_t*) pdir;
    FRESULT res = f_readdir(&fat_dir->ffdir, &fat_dir->filinfo);
    if (res != FR_OK) {
        *out_dirent = NULL;
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        return fresult_to_errno(res);
    }
    if (fat_dir->filinfo.fname[0] == 0) {
        // end of directory
        *out_dirent = NULL;
        return 0;
    }
    entry->d_ino = 0;
    if (fat_dir->filinfo.fattrib & AM_DIR) {
        entry->d_type = DT_DIR;
    } else {
        entry->d_type = DT_REG;
    }
    strlcpy(entry->d_name, fat_dir->filinfo.fname,
            sizeof(entry->d_name));
    fat_dir->offset++;
    *out_dirent = entry;
    return 0;
}

static long vfs_fat_telldir(void* ctx, DIR* pdir)
{
    assert(pdir);
    vfs_fat_dir_t* fat_dir = (vfs_fat_dir_t*) pdir;
    return fat_dir->offset;
}

static void vfs_fat_seekdir(void* ctx, DIR* pdir, long offset)
{
    assert(pdir);
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    vfs_fat_dir_t* fat_dir = (vfs_fat_dir_t*) pdir;
    FRESULT res;

    _lock_acquire(&fat_ctx->lock);
    do {
        if (offset < fat_dir->offset) {
            res = f_rewinddir(&fat_dir->ffdir);
            if (res != FR_OK) {
                ESP_LOGD(TAG, "%s: rewinddir fresult=%d", __func__, res);
                errno = fresult_to_errno(res);
                break;
            }
            fat_dir->offset = 0;
        }
        while (fat_dir->offset < offset) {
            res = f_readdir(&fat_dir->ffdir, &fat_dir->filinfo);
            if (res != FR_OK) {
                ESP_LOGD(TAG, "%s: f_readdir fresult=%d", __func__, res);
                errno = fresult_to_errno(res);
                break;
            }
            fat_dir->offset++;
        }
    } while (0);
    _lock_release(&fat_ctx->lock);
}

static int vfs_fat_mkdir(void* ctx, const char* name, mode_t mode)
{
    (void) mode;
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    prepend_drive_to_path(fat_ctx, &name, NULL);
    FRESULT res = f_mkdir(name);
    _lock_release(&fat_ctx->lock);
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }
    return 0;
}

static int vfs_fat_rmdir(void* ctx, const char* name)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;
    _lock_acquire(&fat_ctx->lock);
    prepend_drive_to_path(fat_ctx, &name, NULL);
    FRESULT res = f_unlink(name);
    _lock_release(&fat_ctx->lock);
    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }
    return 0;
}

static int vfs_fat_access(void* ctx, const char *path, int amode)
{
    FILINFO info;
    int ret = 0;
    FRESULT res;

    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;

    _lock_acquire(&fat_ctx->lock);
    prepend_drive_to_path(fat_ctx, &path, NULL);
    res = f_stat(path, &info);
    _lock_release(&fat_ctx->lock);

    if (res == FR_OK) {
        if (((amode & W_OK) == W_OK) && ((info.fattrib & AM_RDO) == AM_RDO)) {
            ret = -1;
            errno = EACCES;
        }
        // There is no flag to test readable or executable: we assume that if
        // it exists then it is readable and executable
    } else {
        ret = -1;
        errno = fresult_to_errno(res);
    }

    return ret;
}

static FRESULT f_write_zero_mem(FIL* fp, FSIZE_t data_size, FSIZE_t buf_size, UINT* bytes_written)
{
    if (fp == NULL || data_size <= 0 || buf_size <= 0) {
        return FR_INVALID_PARAMETER;
    }

    void* buf = ff_memalloc(buf_size);
    if (buf == NULL) {
        return FR_DISK_ERR;
    }
    memset(buf, 0, buf_size);

    FRESULT res = FR_OK;
    UINT bw = 0;
    FSIZE_t i = 0;
    if (bytes_written != NULL) {
        *bytes_written = 0;
    }

    if (data_size > buf_size) { // prevent unsigned underflow
        for (; i < (data_size - buf_size); i += buf_size) { // write chunks of buf_size
            res = f_write(fp, buf, (UINT) buf_size, &bw);
            if (res != FR_OK) {
                goto cleanup;
            }
            if (bytes_written != NULL) {
                *bytes_written += bw;
            }
        }
    }

    if (i < data_size) { // write the remaining data
        res = f_write(fp, buf, (UINT) (data_size - i), &bw);
        if (res == FR_OK && bytes_written != NULL) {
            *bytes_written += bw;
        }
    }

cleanup:
    ff_memfree(buf);
    return res;
}

/* Whether FatFs can represent a file of `length` bytes on this volume: FAT12/16/32 stop at 4 GiB - 1. */
static bool fits_in_file_size(const FIL* fp, off_t length)
{
#if FF_FS_EXFAT
    if (fp->obj.fs->fs_type == FS_EXFAT) {
        return true;
    }
#endif
    return (uint64_t) length <= 0xFFFFFFFFu;
}

/*
 * In write mode f_lseek() past the end of the file stretches the cluster chain and, when the volume
 * runs out of free clusters, stops short of the requested offset while returning FR_OK, leaving the
 * file extended up to where it stopped. Shrink the file back to `size` and restore the file pointer,
 * so a failed resize leaves the file unaffected, as POSIX requires.
 */
static void undo_partial_stretch(FIL* fp, FSIZE_t size, FSIZE_t pos, const char* func_name)
{
    FRESULT res = f_lseek(fp, size);
    if (res == FR_OK) {
        res = f_truncate(fp);
    }
    if (res == FR_OK) {
        res = f_lseek(fp, pos);
    }
    if (res != FR_OK) {
        ESP_LOGE(TAG, "%s: restoring the file after a failed resize failed (fresult=%d)", func_name, res);
    }
}

/**
 * Resize an already-open FIL to `length` (extend with zeros or truncate).
 * Caller must hold fat_ctx->lock. Sets errno on failure.
 */
static int vfs_fat_resize_file(FIL *file, off_t length, const char *func_name)
{
    FRESULT res = FR_OK;
    int ret = 0;
    bool map_fresult_to_errno = true;
    FSIZE_t seek_ptr_pos = (FSIZE_t) f_tell(file); // current seek pointer position
    FSIZE_t sz = (FSIZE_t) f_size(file); // current file size (end of file position)

    do {
        if (!(file->flag & FA_WRITE)) {
            /* A descriptor not open for writing cannot be resized (POSIX lists EBADF or EINVAL; Linux
             * returns EINVAL). Checked first: f_lseek() would clip a read-only seek past the end of the
             * file and f_truncate() would refuse, which the checks below would misreport. */
            errno = EINVAL;
            map_fresult_to_errno = false;
            ret = -1;
            break;
        }
        if (!fits_in_file_size(file, length)) {
            errno = EFBIG;
            map_fresult_to_errno = false;
            ret = -1;
            break;
        }
        res = f_lseek(file, length);
        if (res != FR_OK) {
            ret = -1;
            break;
        }
        if (f_tell(file) != length) {
            /* The volume ran out of free clusters before the chain reached `length` */
            undo_partial_stretch(file, sz, seek_ptr_pos, func_name);
            errno = ENOSPC;
            map_fresult_to_errno = false;
            ret = -1;
            break;
        }

        if (sz < length) {
            res = f_lseek(file, sz); // go to the previous end of file
            if (res != FR_OK) {
                ret = -1;
                break;
            }

            FSIZE_t new_free_space = ((FSIZE_t) length) - sz;
            UINT written;

            if (new_free_space > UINT32_MAX) {
                ESP_LOGE(TAG, "%s: Cannot extend the file more than 4GB at once", func_name);
                errno = EFBIG;
                map_fresult_to_errno = false;
                ret = -1;
                break;
            }

            FSIZE_t buf_size_limit = F_WRITE_MALLOC_ZEROING_BUF_SIZE_LIMIT;
            FSIZE_t buf_size = new_free_space < buf_size_limit ? new_free_space : buf_size_limit;
            res = f_write_zero_mem(file, new_free_space, buf_size, &written);
            if (res != FR_OK) {
                ret = -1;
                break;
            }
            if (written != (UINT) new_free_space) {
                res = FR_DISK_ERR;
                ret = -1;
                break;
            }

            res = f_lseek(file, seek_ptr_pos); // return to the original position
            if (res != FR_OK) {
                ret = -1;
                break;
            }
        } else {
            res = f_truncate(file);
            if (res != FR_OK) {
                ret = -1;
                break;
            }
        }

#if CONFIG_FATFS_IMMEDIATE_FSYNC
        res = f_sync(file);
        if (res != FR_OK) {
            ret = -1;
            break;
        }
#endif
    } while (0);

    if (ret != 0 && map_fresult_to_errno) {
        ESP_LOGD(TAG, "%s: fresult=%d", func_name, res);
        errno = fresult_to_errno(res);
    }

    return ret;
}

static int vfs_fat_truncate(void* ctx, const char *path, off_t length)
{
    FRESULT res = FR_OK;
    FIL* file = NULL;
    bool file_opened = false;
    int ret = 0;
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;

    if (length < 0) {
        errno = EINVAL;
        return -1;
    }

    _lock_acquire(&fat_ctx->lock);
    do {
        vfs_fat_invalidate_stat_cache(fat_ctx, path);
        prepend_drive_to_path(fat_ctx, &path, NULL);

        file = (FIL*) ff_memalloc(sizeof(FIL));
        if (file == NULL) {
            ESP_LOGD(TAG, "truncate alloc failed");
            errno = ENOMEM;
            ret = -1;
            break;
        }
        memset(file, 0, sizeof(*file));
        if (!fil_prepare(file, fat_ctx)) {
            ESP_LOGD(TAG, "truncate sector buffer alloc failed");
            errno = ENOMEM;
            ret = -1;
            break;
        }

        res = f_open(file, path, FA_WRITE);
        if (res != FR_OK) {
            ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
            errno = fresult_to_errno(res);
            ret = -1;
            break;
        }
        file_opened = true;

        ret = vfs_fat_resize_file(file, length, __func__);
    } while (0);
    _lock_release(&fat_ctx->lock);

    if (file_opened) {
        res = f_close(file);
        if (res != FR_OK) {
            ESP_LOGE(TAG, "closing file opened for truncate failed");
            // Overwrite previous errors, since not being able to close
            // an opened file is a more critical issue.
            errno = fresult_to_errno(res);
            ret = -1;
        }
    }

    fil_release(file);
    free(file);
    return ret;
}

static int vfs_fat_ftruncate(void* ctx, int fd, off_t length)
{
    vfs_fat_ctx_t* fat_ctx = (vfs_fat_ctx_t*) ctx;

    if (length < 0) {
        errno = EINVAL;
        return -1;
    }

    _lock_acquire(&fat_ctx->lock);
    int ret = vfs_fat_resize_file(FAT_FILE(fat_ctx, fd), length, __func__);
    _lock_release(&fat_ctx->lock);
    return ret;
}

static int vfs_fat_utime(void *ctx, const char *path, const struct utimbuf *times)
{
    FILINFO filinfo_time;

    {
        struct tm tm_time = { 0 };

        if (times) {
            localtime_r(&times->modtime, &tm_time);
        } else {
            // use current time
            struct timeval tv;
            gettimeofday(&tv, NULL);
            localtime_r(&tv.tv_sec, &tm_time);
        }

        if (tm_time.tm_year < 80) {
            // FATFS cannot handle years before 1980
            errno = EINVAL;
            return -1;
        }

        fat_date_t fdate;
        fat_time_t ftime;

        // this time transformation is essentially the reverse of the one in vfs_fat_stat()
        fdate.mday = tm_time.tm_mday;
        fdate.mon = tm_time.tm_mon + 1;     // January in fdate.mon is 1, and 0 in tm_time.tm_mon
        fdate.year = tm_time.tm_year - 80;  // tm_time.tm_year=0 is 1900, tm_time.tm_year=0 is 1980
        ftime.sec = tm_time.tm_sec / 2;     // ftime.sec counts seconds by 2
        ftime.min = tm_time.tm_min;
        ftime.hour = tm_time.tm_hour;

        filinfo_time.fdate = fdate.as_int;
        filinfo_time.ftime = ftime.as_int;
    }

    vfs_fat_ctx_t *fat_ctx = (vfs_fat_ctx_t *) ctx;
    _lock_acquire(&fat_ctx->lock);
    prepend_drive_to_path(fat_ctx, &path, NULL);
    FRESULT res = f_utime(path, &filinfo_time);
    _lock_release(&fat_ctx->lock);

    if (res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
        return -1;
    }

    return 0;
}

#endif // CONFIG_VFS_SUPPORT_DIR

static esp_err_t fat_create_contiguous_file(vfs_fat_ctx_t* fat_ctx, const char* file_path, uint64_t size, bool alloc_now);

esp_err_t esp_vfs_fat_create_contiguous_file(const char* base_path, const char* full_path, uint64_t size, bool alloc_now)
{
    if (base_path == NULL || full_path == NULL || size <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    vfs_fat_ctx_t* fat_ctx = vfs_fat_find_by_path(base_path);
    if (fat_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return fat_create_contiguous_file(fat_ctx, full_path + strlen(base_path), size, alloc_now);
}

esp_err_t esp_vfs_fat_ctx_create_contiguous_file(esp_vfs_fat_ctx_t* ctx, const char* path, uint64_t size, bool alloc_now)
{
    if (ctx == NULL || path == NULL || size <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return fat_create_contiguous_file(&ctx->priv, path, size, alloc_now);
}

static esp_err_t fat_create_contiguous_file(vfs_fat_ctx_t* fat_ctx, const char* file_path, uint64_t size, bool alloc_now)
{
    FIL* file = NULL;
    FRESULT res = FR_OK;
    esp_err_t ret = ESP_OK;

    _lock_acquire(&fat_ctx->lock);
    do {
        prepend_drive_to_path(fat_ctx, &file_path, NULL);

        file = (FIL*) ff_memalloc(sizeof(FIL));
        if (file == NULL) {
            ESP_LOGD(TAG, "esp_vfs_fat_create_contiguous_file alloc failed");
            errno = ENOMEM;
            ret = ESP_ERR_NO_MEM;
            break;
        }
        memset(file, 0, sizeof(*file));
        if (!fil_prepare(file, fat_ctx)) {
            ESP_LOGD(TAG, "esp_vfs_fat_create_contiguous_file sector buffer alloc failed");
            errno = ENOMEM;
            ret = ESP_ERR_NO_MEM;
            break;
        }

        res = f_open(file, file_path, FA_WRITE | FA_OPEN_ALWAYS);
        if (res != FR_OK) {
            ret = ESP_FAIL;
            break;
        }

        res = f_expand(file, size, alloc_now ? 1 : 0);
        if (res != FR_OK) {
            f_close(file);
            ret = ESP_FAIL;
            break;
        }

        res = f_close(file);
        if (res != FR_OK) {
            ret = ESP_FAIL;
            break;
        }
    } while (0);
    _lock_release(&fat_ctx->lock);
    fil_release(file);
    free(file);

    if (ret == ESP_FAIL && res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
    }
    return ret;
}

static FRESULT test_contiguous_file( // From FATFS examples
    FIL* fp,    /* [IN]  Open file object to be checked */
    int* cont   /* [OUT] 1:Contiguous, 0:Fragmented or zero-length */
) {
    DWORD clst, clsz, step;
    FSIZE_t fsz;
    FRESULT fr;

    *cont = 0;
    fr = f_rewind(fp);              /* Validates and prepares the file */
    if (fr != FR_OK) return fr;

#if FF_MAX_SS == FF_MIN_SS
    clsz = (DWORD)fp->obj.fs->csize * FF_MAX_SS;    /* Cluster size */
#else
    clsz = (DWORD)fp->obj.fs->csize * fp->obj.fs->ssize;
#endif
    fsz = f_size(fp);
    if (fsz > 0) {
        clst = fp->obj.sclust - 1;  /* A cluster leading the first cluster for first test */
        while (fsz) {
            step = (fsz >= clsz) ? clsz : (DWORD)fsz;
            fr = f_lseek(fp, f_tell(fp) + step);    /* Advances file pointer a cluster */
            if (fr != FR_OK) return fr;
            if (clst + 1 != fp->clust) break;       /* Is not the cluster next to previous one? */
            clst = fp->clust; fsz -= step;          /* Get current cluster for next test */
        }
        if (fsz == 0) *cont = 1;    /* All done without fail? */
    }

    return FR_OK;
}

static esp_err_t fat_test_contiguous_file(vfs_fat_ctx_t* fat_ctx, const char* file_path, bool* is_contiguous);

esp_err_t esp_vfs_fat_test_contiguous_file(const char* base_path, const char* full_path, bool* is_contiguous)
{
    if (base_path == NULL || full_path == NULL || is_contiguous == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    vfs_fat_ctx_t* fat_ctx = vfs_fat_find_by_path(base_path);
    if (fat_ctx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return fat_test_contiguous_file(fat_ctx, full_path + strlen(base_path), is_contiguous);
}

esp_err_t esp_vfs_fat_ctx_test_contiguous_file(esp_vfs_fat_ctx_t* ctx, const char* path, bool* is_contiguous)
{
    if (ctx == NULL || path == NULL || is_contiguous == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return fat_test_contiguous_file(&ctx->priv, path, is_contiguous);
}

static esp_err_t fat_test_contiguous_file(vfs_fat_ctx_t* fat_ctx, const char* file_path, bool* is_contiguous)
{
    FIL* file = NULL;
    FRESULT res = FR_OK;
    esp_err_t ret = ESP_OK;

    _lock_acquire(&fat_ctx->lock);
    do {
        prepend_drive_to_path(fat_ctx, &file_path, NULL);

        file = (FIL*) ff_memalloc(sizeof(FIL));
        if (file == NULL) {
            ESP_LOGD(TAG, "esp_vfs_fat_test_contiguous_file alloc failed");
            errno = ENOMEM;
            ret = ESP_ERR_NO_MEM;
            break;
        }
        memset(file, 0, sizeof(*file));
        if (!fil_prepare(file, fat_ctx)) {
            ESP_LOGD(TAG, "esp_vfs_fat_test_contiguous_file sector buffer alloc failed");
            errno = ENOMEM;
            ret = ESP_ERR_NO_MEM;
            break;
        }

        res = f_open(file, file_path, FA_WRITE | FA_OPEN_ALWAYS);
        if (res != FR_OK) {
            ret = ESP_FAIL;
            break;
        }

        int cont = 0;
        res = test_contiguous_file(file, &cont);
        if (res != FR_OK) {
            f_close(file);
            ret = ESP_FAIL;
            break;
        }
        *is_contiguous = cont != 0;

        res = f_close(file);
        if (res != FR_OK) {
            ret = ESP_FAIL;
            break;
        }
    } while (0);
    _lock_release(&fat_ctx->lock);
    fil_release(file);
    free(file);

    if (ret == ESP_FAIL && res != FR_OK) {
        ESP_LOGD(TAG, "%s: fresult=%d", __func__, res);
        errno = fresult_to_errno(res);
    }
    return ret;
}

esp_err_t esp_vfs_fat_format_drive(uint8_t ldrv, const esp_vfs_fat_mount_config_t* mount_config)
{
    if (mount_config == NULL || !ff_diskio_is_registered(ldrv)) {
        return ESP_ERR_INVALID_ARG;
    }

    FRESULT res = FR_OK;
    esp_err_t err = ESP_OK;
    const size_t workbuf_size = 4096;
    void* workbuf = NULL;

    workbuf = ff_memalloc(workbuf_size);
    if (workbuf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    size_t sector_size = 512; // default value
    ff_diskio_get_sector_size(ldrv, (UINT *)&sector_size);
    size_t alloc_unit_size = esp_vfs_fat_get_allocation_unit_size(sector_size, mount_config->allocation_unit_size);
    ESP_LOGW(TAG, "formatting drive, allocation unit size=%d", alloc_unit_size);
    const MKFS_PARM opt = {(BYTE)FM_ANY, (mount_config->use_one_fat ? 1 : 2), 0, 0, alloc_unit_size};
    char drv[3] = {(char)('0' + ldrv), ':', 0};
    res = f_mkfs(drv, &opt, workbuf, workbuf_size);
    if (res != FR_OK) {
        err = ESP_FAIL;
        ESP_LOGE(TAG, "f_mkfs failed (%d)", res);
    }

    free(workbuf);
    return err;
}

esp_err_t esp_vfs_fat_partition_drive(uint8_t pdrv, const esp_vfs_fat_drive_divide_arr_t drive_divide)
{
    if (!ff_diskio_is_registered(pdrv)) {
        return ESP_ERR_INVALID_ARG;
    }

    FRESULT res = FR_OK;
    esp_err_t err = ESP_OK;
    const size_t workbuf_size = 4096;
    void* workbuf = NULL;
    ESP_LOGD(TAG, "partitioning drive");

    workbuf = ff_memalloc(workbuf_size);
    if (workbuf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    LBA_t ptbl[4] = {drive_divide[0], drive_divide[1], drive_divide[2], drive_divide[3]};
    res = f_fdisk(pdrv, ptbl, workbuf);
    if (res != FR_OK) {
        err = ESP_FAIL;
        ESP_LOGE(TAG, "f_fdisk failed (%d)", res);
    }

    free(workbuf);
    return err;
}
