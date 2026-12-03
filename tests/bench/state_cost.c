/**
 * \file            state_cost.c
 * \brief           Count storage operations on generated STM32 layouts in
 * native NOR. \author          X-Gen-Lab
 */
#include "board_config.h"
#include "flash_model.h"
#include "stm32_port.h"
#include "uff/boot.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t reads, read_bytes, programs, program_bytes, erases, erase_bytes,
        syncs;
} counts_t;

static uff_flash_model_t medium;
static uint8_t bytes[UFF_BOARD_FLASH_SIZE];
static const uint32_t runs[][2] = {UFF_BOARD_SECTOR_RUNS};
static const char* const scopes[] = {"state0", "state1", "other"};
static counts_t counts[3];
static unsigned last_mutation;

static void require(bool ok, const char* message) {
    if (!ok) {
        fprintf(stderr, "%s\n", message);
        exit(1);
    }
}

static void check(uff_status_t status, const char* operation) {
    if (status != UFF_OK) {
        fprintf(stderr, "%s: %d\n", operation, (int)status);
        exit(1);
    }
}

static unsigned scope(uint64_t offset, uint64_t size) {
    for (unsigned index = 0; index < 2; ++index) {
        const uff_partition_t* page = uff_board_engine.state.pages[index];
        if (offset >= page->offset && offset - page->offset < page->size) {
            require(size <= page->size - (offset - page->offset),
                    "I/O crossing journal boundary");
            return index;
        }
    }
    return 2;
}

static uff_status_t read_media(void* ctx, uint64_t off, void* data,
                               size_t len) {
    (void)ctx;
    counts_t* c = &counts[scope(off, len)];
    ++c->reads;
    c->read_bytes += len;
    return medium.device.ops->read(&medium, off, data, len);
}

static uff_status_t program(void* ctx, uint64_t off, const void* data,
                            size_t len) {
    (void)ctx;
    last_mutation = scope(off, len);
    ++counts[last_mutation].programs;
    counts[last_mutation].program_bytes += len;
    return medium.device.ops->program(&medium, off, data, len);
}

static uff_status_t erase(void* ctx, uint64_t off, uint64_t len) {
    (void)ctx;
    last_mutation = scope(off, len);
    ++counts[last_mutation].erases;
    counts[last_mutation].erase_bytes += len;
    return medium.device.ops->erase(&medium, off, len);
}

static uff_status_t sync_media(void* ctx) {
    (void)ctx;
    ++counts[last_mutation].syncs;
    return medium.device.ops->sync(&medium);
}

static uff_status_t sector(void* ctx, uint64_t offset, uff_sector_t* found) {
    (void)ctx;
    return medium.device.ops->sector(&medium, offset, found);
}

const uff_storage_ops_t uff_stm32_flash_ops = {read_media, program, erase,
                                               sync_media, sector};

/* Model entry inspection reads the signed test fixture's four vectors and
 * three Thumb instructions. Hardware transfer and timing have separate gates.
 */
uff_status_t uff_stm32_validate_image(void* ctx, const uff_partition_t* source,
                                      const uff_image_t* image) {
    (void)ctx;
    uint8_t encoded[16];
    uff_status_t result = uff_partition_read(source, image->envelope_size,
                                             encoded, sizeof(encoded));
    uint32_t expected[] = {
        UFF_BOARD_RAM_BASE + 4096, (uint32_t)image->link_address + 17,
        (uint32_t)image->link_address + 19, (uint32_t)image->link_address + 21};
    for (unsigned i = 0; result == UFF_OK && i < 4; ++i) {
        for (unsigned b = 0; b < 4; ++b) {
            if (encoded[i * 4 + b] != (uint8_t)(expected[i] >> (8 * b))) {
                return UFF_ERR_FORMAT;
            }
        }
    }
    for (unsigned i = 0; result == UFF_OK && i < 3; ++i) {
        uint8_t instruction[2];
        result = uff_partition_read(source, image->envelope_size + 16 + 2 * i,
                                    instruction, 2);
        if (result == UFF_OK &&
            (instruction[0] != 0 || instruction[1] != 0xbf)) {
            return UFF_ERR_FORMAT;
        }
    }
    return result;
}

static void report(const char* phase) {
    for (unsigned i = 0; i < 3; ++i) {
        counts_t c = counts[i];
        printf("%s,%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
               ",%" PRIu64 ",%" PRIu64 "\n",
               phase, scopes[i], c.reads, c.read_bytes, c.programs,
               c.program_bytes, c.erases, c.erase_bytes, c.syncs);
    }
    memset(counts, 0, sizeof(counts));
}

static size_t read_fixture(const char* path, uint8_t* data, size_t capacity) {
    FILE* file = fopen(path, "rb");
    require(file != NULL, "cannot open signed test fixture");
    size_t size = fread(data, 1, capacity, file);
    require(size > UFF_BOARD_ENVELOPE && !ferror(file) && fgetc(file) == EOF,
            "invalid fixture size");
    require(fclose(file) == 0, "fixture read failed");
    return size;
}

static void open_engine(uff_engine_t* engine) {
    memset(engine, 0, sizeof(*engine));
    uff_flash_model_reset(&medium);
    check(uff_engine_open(engine, &uff_board_engine), "open");
}

static void write_range(uff_engine_t* engine, const uint8_t* image,
                        size_t begin, size_t end) {
    while (begin < end) {
        size_t chunk = end - begin > 512 ? 512 : end - begin;
        check(uff_update_write(engine, 2, begin, image + begin, chunk),
              "write");
        begin += chunk;
    }
}

int main(int argc, char** argv) {
    require(argc == 3, "expected old.ufi new.ufi");
    size_t sector_count = 0;
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
        sector_count += runs[i][0];
    }
    uint32_t* sectors = calloc(sector_count, sizeof(*sectors));
    uint64_t* wear = calloc(sector_count, sizeof(*wear));
    uint8_t* candidate = malloc(UFF_BOARD_PRIMARY_SIZE);
    require(sectors && wear && candidate, "allocation failed");
    size_t index = 0;
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
        for (uint32_t j = 0; j < runs[i][0]; ++j) {
            sectors[index++] = runs[i][1];
        }
    }
    memset(bytes, 0xff, sizeof(bytes));
    check(uff_flash_model_init(&medium, bytes, sizeof(bytes), sectors,
                               sector_count, UFF_BOARD_PROGRAM_UNIT, 0xff,
                               wear),
          "init");
    read_fixture(argv[1], bytes + uff_board_primary.offset,
                 uff_board_primary.size);
    size_t total = read_fixture(argv[2], candidate, uff_board_primary.size);
    uff_engine_t engine;
    uff_boot_target_t target;
    open_engine(&engine);
    check(uff_boot_enroll_factory(&engine, 1), "enroll");
    check(uff_boot_select(&engine, &target), "select factory");
    check(uff_boot_confirm(&engine, &target), "confirm factory");
    memset(counts, 0, sizeof(counts));
    memset(wear, 0, sector_count * sizeof(*wear));

    open_engine(&engine);
    check(uff_boot_select(&engine, &target), "confirmed cold boot");
    require(!target.trial && target.transaction_id == 1,
            "unexpected cold boot target");
    report("cold_boot");

    check(uff_update_begin(&engine, 2, candidate, UFF_BOARD_ENVELOPE), "begin");
    uff_sector_t first;
    check(uff_partition_sector(engine.slots[engine.status.download_slot], 0,
                               &first),
          "first sector");
    require(total > first.size + 73, "fixture must cross a checkpoint");
    write_range(&engine, candidate, 0, first.size + 73);
    require(engine.status.durable_offset == first.size &&
                engine.status.received_offset == first.size + 73,
            "expected an uncommitted suffix");
    report("download_to_reset");
    open_engine(&engine);
    require(engine.status.received_offset == first.size &&
                engine.status.durable_offset == first.size,
            "unexpected resume offset");
    check(uff_update_begin(&engine, 2, candidate, UFF_BOARD_ENVELOPE),
          "resume same transaction");
    report("reopen_for_resume");
    write_range(&engine, candidate, engine.status.durable_offset, total);
    check(uff_update_end(&engine, 2), "end");
    report("resume_to_ready");

    check(uff_update_activate(&engine, 2), "activate");
    uff_status_t status;
    unsigned steps = 0;
    do {
        require(++steps <= 512, "install did not converge");
        status = uff_engine_step(&engine);
    } while (status == UFF_ERR_AGAIN);
    check(status, "install step");
    require(engine.status.phase == UFF_PHASE_TRIAL,
            "installation must enter trial");
    report("install");
    check(uff_boot_select(&engine, &target), "select trial");
    require(target.trial && target.transaction_id == 2,
            "expected candidate trial");
    report("trial");
    check(uff_boot_confirm(&engine, &target), "confirm");
    require(engine.status.last_result == UFF_RESULT_CONFIRMED &&
                engine.status.security_floor == 2,
            "candidate must be confirmed");
    report("confirm");

    uint64_t offset = 0;
    for (size_t n = 0; n < sector_count; ++n) {
        if (wear[n]) {
            printf("wear,%" PRIu64 ",%" PRIu64 "\n", offset, wear[n]);
        }
        offset += sectors[n];
    }
    free(candidate);
    free(wear);
    free(sectors);
    return 0;
}
