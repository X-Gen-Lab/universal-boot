/**
 * \file            ota.h
 * \brief           Native example for a trusted running application's OTA path.
 * \author          X-Gen-Lab
 */
#ifndef UFF_NATIVE_OTA_H
#define UFF_NATIVE_OTA_H
#include "uff/app.h"

/** Stage a signed file in the inactive slot and ask Boot to verify it again. */
uff_status_t uff_native_app_ota(uff_engine_t* engine, const char* path);
#endif
