/**
 * \file            types.h
 * \brief           Common synchronous firmware operation results.
 * \author          X-Gen-Lab
 */
#ifndef UFF_TYPES_H
#define UFF_TYPES_H

#ifdef __cplusplus
extern "C" {
#endif

/** Stable result codes shared by device ports, core and host diagnostics. */
typedef enum {
    UFF_OK = 0,
    UFF_ERR_ARGUMENT = -1,
    UFF_ERR_RANGE = -2,
    UFF_ERR_ALIGNMENT = -3,
    UFF_ERR_ACCESS = -4,
    UFF_ERR_LAYOUT = -5,
    UFF_ERR_NOT_FOUND = -6,
    UFF_ERR_IO = -7,
    UFF_ERR_PROGRAM = -8,
    UFF_ERR_FORMAT = -9,
    UFF_ERR_AUTH = -10,
    UFF_ERR_COMPAT = -11,
    UFF_ERR_ROLLBACK = -12,
    UFF_ERR_STATE = -13,
    UFF_ERR_UNSUPPORTED = -14,
    UFF_ERR_CONFLICT = -15,
    UFF_ERR_AGAIN = -16,
    UFF_ERR_CAPACITY = -17
} uff_status_t;

#ifdef __cplusplus
}
#endif
#endif
