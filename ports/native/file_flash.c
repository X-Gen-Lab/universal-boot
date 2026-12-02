/**
 * \file            file_flash.c
 * \brief           POSIX durable NOR model for repeatable device restarts.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "file_flash.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MEDIA_SIZE = UFF_NATIVE_SECTOR * UFF_NATIVE_SECTORS };

static bool in_bounds(uint64_t offset, uint64_t n) {
    return offset <= MEDIA_SIZE && n <= MEDIA_SIZE - offset;
}

static uff_status_t file_read(void* ctx, uint64_t offset, void* out, size_t n) {
    uff_file_flash_t* flash = ctx;
    uint8_t* p = out;
    if (!in_bounds(offset, n)) {
        return UFF_ERR_RANGE;
    }
    while (n) {
        ssize_t count = pread(flash->fd, p, n, (off_t)offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return UFF_ERR_IO;
        }
        n -= (size_t)count;
        p += count;
        offset += (uint64_t)count;
    }
    return UFF_OK;
}

static uff_status_t file_write(int fd, uint64_t offset, const uint8_t* p,
                               size_t n) {
    while (n) {
        ssize_t count = pwrite(fd, p, n, (off_t)offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return UFF_ERR_IO;
        }
        n -= (size_t)count;
        p += count;
        offset += (uint64_t)count;
    }
    return UFF_OK;
}

static uff_status_t file_program(void* ctx, uint64_t offset, const void* data,
                                 size_t n) {
    uff_file_flash_t* flash = ctx;
    const uint8_t* p = data;
    uint8_t old[256];
    if (!in_bounds(offset, n)) {
        return UFF_ERR_RANGE;
    }
    if (offset % 8u || n % 8u) {
        return UFF_ERR_ALIGNMENT;
    }
    for (size_t done = 0; done < n;) {
        size_t count = n - done;
        if (count > sizeof(old)) {
            count = sizeof(old);
        }
        uff_status_t r = file_read(ctx, offset + done, old, count);
        if (r != UFF_OK) {
            return r;
        }
        for (size_t i = 0; i < count; i++) {
            if ((old[i] & p[done + i]) != p[done + i]) {
                return UFF_ERR_PROGRAM;
            }
        }
        done += count;
    }
    return file_write(flash->fd, offset, p, n);
}

static uff_status_t file_erase(void* ctx, uint64_t offset, uint64_t n) {
    uff_file_flash_t* flash = ctx;
    uint8_t erased[256];
    if (!in_bounds(offset, n)) {
        return UFF_ERR_RANGE;
    }
    if (offset % UFF_NATIVE_SECTOR || n % UFF_NATIVE_SECTOR) {
        return UFF_ERR_ALIGNMENT;
    }
    memset(erased, 255, sizeof(erased));
    while (n) {
        size_t block = n < sizeof(erased) ? (size_t)n : sizeof(erased);
        uff_status_t r = file_write(flash->fd, offset, erased, block);
        if (r != UFF_OK) {
            return r;
        }
        offset += block;
        n -= block;
    }
    return UFF_OK;
}

static uff_status_t file_sync(void* ctx) {
    uff_file_flash_t* flash = ctx;
    int rc;
    do {
        rc = fsync(flash->fd);
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? UFF_OK : UFF_ERR_IO;
}

static uff_status_t file_sector(void* ctx, uint64_t offset, uff_sector_t* s) {
    (void)ctx;
    if (offset >= MEDIA_SIZE) {
        return UFF_ERR_RANGE;
    }
    s->offset = offset - offset % UFF_NATIVE_SECTOR;
    s->size = UFF_NATIVE_SECTOR;
    return UFF_OK;
}

static const uff_storage_ops_t s_ops = {file_read, file_program, file_erase,
                                        file_sync, file_sector};

static void bind_device(uff_file_flash_t* flash, int fd) {
    flash->fd = fd;
    flash->device =
        (uff_storage_t){&s_ops, flash, {MEDIA_SIZE, 8, 255, true, true, false}};
}

static uff_status_t open_existing(uff_file_flash_t* flash, const char* path) {
    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        return errno == ENOENT ? UFF_ERR_NOT_FOUND : UFF_ERR_IO;
    }
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return UFF_ERR_CONFLICT;
    }
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size != MEDIA_SIZE) {
        close(fd);
        return UFF_ERR_FORMAT;
    }
    bind_device(flash, fd);
    return UFF_OK;
}

/* Persist creation of the flash filename as well as the file contents. */
static uff_status_t sync_directory(char* temporary_path) {
    char* slash = strrchr(temporary_path, '/');
    const char* directory = ".";
    if (slash) {
        *slash = '\0';
        directory = *temporary_path ? temporary_path : "/";
    }
    int fd = open(directory, O_RDONLY);
    if (fd < 0) {
        return UFF_ERR_IO;
    }
    int rc;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    close(fd);
    return rc == 0 ? UFF_OK : UFF_ERR_IO;
}

uff_status_t uff_file_open(uff_file_flash_t* flash, const char* path) {
    if (!flash || !path || !*path) {
        return UFF_ERR_ARGUMENT;
    }
    uff_status_t r = open_existing(flash, path);
    if (r != UFF_ERR_NOT_FOUND) {
        return r;
    }
    static const char suffix[] = ".new.XXXXXX";
    size_t n = strlen(path);
    if (n > SIZE_MAX - sizeof(suffix)) {
        return UFF_ERR_RANGE;
    }
    char* temporary = malloc(n + sizeof(suffix));
    if (!temporary) {
        return UFF_ERR_CAPACITY;
    }
    memcpy(temporary, path, n);
    memcpy(temporary + n, suffix, sizeof(suffix));
    int fd = mkstemp(temporary);
    if (fd < 0) {
        free(temporary);
        return UFF_ERR_IO;
    }
    bind_device(flash, fd);
    r = flock(fd, LOCK_EX | LOCK_NB) ? UFF_ERR_CONFLICT : UFF_OK;
    if (r == UFF_OK) {
        r = file_erase(flash, 0, MEDIA_SIZE);
    }
    if (r == UFF_OK) {
        r = file_sync(flash);
    }
    bool raced = false;
    if (r == UFF_OK && link(temporary, path)) {
        raced = errno == EEXIST;
        r = UFF_ERR_IO;
    }
    /* A concurrent creator sees either no device or fully erased media. */
    if (unlink(temporary) && r == UFF_OK) {
        r = UFF_ERR_IO;
    }
    if (r == UFF_OK) {
        r = sync_directory(temporary);
    }
    free(temporary);
    if (r != UFF_OK) {
        uff_file_close(flash);
    }
    return raced ? open_existing(flash, path) : r;
}

void uff_file_close(uff_file_flash_t* flash) {
    if (flash && flash->fd >= 0) {
        close(flash->fd);
        flash->fd = -1;
    }
}
