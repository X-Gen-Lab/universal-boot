/**
 * \file            main.c
 * \brief           Link an independently installed SDK as a C11 consumer.
 * \author          X-Gen-Lab
 * \version         1.0.0-rc.1
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include <uff/app.h>
#include <uff/image.h>
#include <uff/state.h>

int main(void) {
    int order = 0;
    if (uff_semver_compare("1.0.0-rc.1", "1.0.0", &order) != UFF_OK ||
        order >= 0) {
        return 1;
    }
    if (uff_app_cancel_update_request(NULL) != UFF_ERR_STATE) {
        return 1;
    }
    return uff_state_validate(NULL) == UFF_OK;
}
