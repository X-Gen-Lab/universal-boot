/**
 * \file            probe_policy.c
 * \brief           Exercise actual linked flash-domain boundaries on MPS2.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "board_config.h"
#include "semihost.h"
#include "stm32_port.h"

/* No peripheral is accessed. The generated physical descriptor needs an
 * instance for its read-only region table. */
const uff_storage_ops_t uff_stm32_flash_ops = {0};

void uff_firmware_main(void) {
    bool ok =
        !uff_stm32_write_allowed(0, 1, false) &&
        !uff_stm32_write_allowed(0, 1, true) &&
        !uff_stm32_write_allowed(UINT64_MAX, 2, true) &&
        !uff_stm32_write_allowed(uff_board_primary.offset, UINT64_MAX, false);
#ifdef UFF_STAGE0_BUILD
    ok = ok && !uff_stm32_write_allowed(uff_board_primary.offset, 4, false) &&
         !uff_stm32_write_allowed(uff_board_state0.offset, 4, true) &&
         uff_stm32_write_allowed(uff_board_stage1b.offset,
                                 uff_board_stage1b.size, true) &&
         uff_stm32_write_allowed(uff_board_root_state0.offset, 1, false) &&
         uff_stm32_write_allowed(uff_board_root_floor.offset, 1, false) &&
         !uff_stm32_write_allowed(uff_board_root_floor.offset, 1, true);
#else
    ok = ok && uff_stm32_write_allowed(uff_board_primary.offset, 4, false) &&
         uff_stm32_write_allowed(uff_board_state0.offset, uff_board_state0.size,
                                 true) &&
         !uff_stm32_write_allowed(uff_board_state0.offset,
                                  uff_board_state0.size + 1, false);
#if UFF_BOARD_TWO_STAGE
    ok = ok && !uff_stm32_write_allowed(uff_board_stage1a.offset, 1, true) &&
         !uff_stm32_write_allowed(uff_board_root_state0.offset, 1, false) &&
         !uff_stm32_write_allowed(uff_board_root_floor.offset, 1, false);
#endif
#endif
#if UFF_BOARD_TWO_STAGE
    ok = ok &&
         !uff_stm32_write_allowed(uff_board_stage1_staging.offset, 4, false);
#endif
    uff_test_exit(ok ? "UFF_QEMU_FLASH_DOMAIN_PASS\n"
                     : "UFF_QEMU_FLASH_DOMAIN_FAIL\n",
                  ok ? 0u : 8u);
}
