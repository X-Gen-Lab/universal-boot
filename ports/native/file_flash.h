/**
 * \file            file_flash.h
 * \brief           Exclusively owned, file-backed Native NOR storage.
 * \author          X-Gen-Lab
 */
#ifndef UFF_NATIVE_FILE_FLASH_H
#define UFF_NATIVE_FILE_FLASH_H

#include "uff/storage.h"

enum { UFF_NATIVE_SECTOR = 4096, UFF_NATIVE_SECTORS = 36 };
typedef struct {
    int fd;
    uff_storage_t device;
} uff_file_flash_t;

/** Create erased media or reopen an existing exact-sized flash file. */
uff_status_t uff_file_open(uff_file_flash_t* flash, const char* path);
/** Release the exclusive device lock and underlying descriptor. */
void uff_file_close(uff_file_flash_t* flash);
#endif
