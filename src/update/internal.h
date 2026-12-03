/**
 * \file            internal.h
 * \brief           Shared transaction invariants for install and boot.
 * \author          X-Gen-Lab
 */
#ifndef UFF_UPDATE_INTERNAL_H
#define UFF_UPDATE_INTERNAL_H

#include "uff/boot.h"

bool uff_tx_invalid_image(uff_status_t status);
uff_status_t uff_tx_validate_state(const uff_engine_t* engine);
uff_status_t uff_tx_check_live(uff_engine_t* engine);
uff_status_t uff_tx_move(uff_engine_t* engine, uff_phase_t to);
uff_status_t uff_tx_save(uff_engine_t* engine);
uff_status_t uff_tx_verify(const uff_engine_t* engine, uff_slot_role_t stored,
                           uff_slot_role_t executing, const uint8_t* identity,
                           uff_image_t* image);
uff_status_t uff_tx_verify_candidate(const uff_engine_t* engine,
                                     uff_slot_role_t stored,
                                     uff_image_t* image);
uff_status_t uff_tx_check_floor(const uff_engine_t* engine, uint32_t* floor);
uff_slot_role_t uff_tx_execution(const uff_engine_t* engine);
uff_status_t uff_tx_program(uff_engine_t* engine, const uff_partition_t* part,
                            uint64_t offset, const uint8_t* data, size_t count);
uff_status_t uff_tx_mutation(uff_engine_t* engine, uff_status_t status);
uff_status_t uff_tx_finish_confirmation(uff_engine_t* engine);
uff_status_t uff_tx_fallback(uff_engine_t* engine);
uff_status_t uff_tx_validate_install(const uff_engine_t* engine);
uff_status_t uff_tx_install_step(uff_engine_t* engine);

#endif
