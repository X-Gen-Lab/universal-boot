/**
 * \file            write_policy.c
 * \brief           Gate physical flash ranges to their linked privilege domain.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "stm32_port.h"

static bool contains(const uff_partition_t* p, uint64_t offset,
                     uint64_t length) {
    return offset >= p->offset && offset - p->offset < p->size &&
           length <= p->size - (offset - p->offset);
}

bool uff_stm32_write_allowed(uint64_t offset, uint64_t length, bool erase) {
#ifdef UFF_STAGE0_BUILD
    const uff_partition_t* const root_writable[] = {
        &uff_board_root_state0, &uff_board_root_state1, &uff_board_stage1a,
        &uff_board_stage1b};
    if (!erase && contains(&uff_board_root_floor, offset, length)) {
        return true;
    }
    for (size_t i = 0; i < sizeof(root_writable) / sizeof(root_writable[0]);
         ++i) {
        if (contains(root_writable[i], offset, length)) {
            return true;
        }
    }
#else
    (void)erase;
    for (size_t i = 0; i < uff_board_app_writable_count; ++i) {
        if (contains(uff_board_app_writable[i], offset, length)) {
            return true;
        }
    }
#endif
    return false;
}
