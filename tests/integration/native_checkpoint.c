/**
 * \file            native_checkpoint.c
 * \brief           Synchronously advance one archived Native test device.
 * \author          X-Gen-Lab
 *
 * The qualification runner compiles this test against the frozen source and
 * library of the baseline release. Use its actual layout and file driver. No
 * transport service runs while this process owns a retained medium.
 */
#define main uff_archived_native_main
#include "ports/native/main.c"
#undef main

#include <inttypes.h>

static const uff_storage_ops_t* file_ops;
static uint64_t primary_offset;
static bool inject_read_error;
static bool observed_read_error;

static uff_status_t checkpoint_read(void* context, uint64_t offset, void* data,
                                    size_t length) {
    if (inject_read_error && offset == primary_offset) {
        observed_read_error = true;
        return UFF_ERR_IO;
    }
    return file_ops->read(context, offset, data, length);
}

static uff_status_t advance(device_t* d, const char* operation) {
    uff_engine_t* engine = &d->engine;
    if (!strcmp(operation, "read")) {
        return UFF_OK;
    }
    if (!strcmp(operation, "activate")) {
        return uff_update_activate(engine, engine->status.transaction_id);
    }
    if (!strcmp(operation, "step")) {
        uff_status_t status = uff_engine_step(engine);
        return status == UFF_ERR_AGAIN ? UFF_OK : status;
    }
    if (!strcmp(operation, "rollback")) {
        return uff_app_request_rollback(engine);
    }
    bool confirm = !strcmp(operation, "confirm-intent");
    if (!confirm && strcmp(operation, "trial")) {
        return UFF_ERR_ARGUMENT;
    }
    uff_boot_target_t target;
    uff_status_t status = drain(engine);
    if (status == UFF_OK) {
        status = uff_boot_select(engine, &target);
    }
    if (status != UFF_OK || !confirm) {
        return status;
    }
    /* The public confirm call journals its intent, then authenticates primary
     * again. Stop at this second read, with the baseline software floor and
     * all genuine journal sync/erase/program operations still in use. */
    inject_read_error = true;
    status = uff_app_confirm_running(engine, &target, true);
    inject_read_error = false;
    return status == UFF_ERR_IO && observed_read_error ? UFF_OK : UFF_ERR_STATE;
}

static uff_status_t describe(const uff_engine_t* engine) {
    uff_update_status_t state;
    uff_status_t status = uff_update_status(engine, &state);
    if (status == UFF_OK) {
        printf("{\"phase_id\":%u,\"transaction\":%" PRIu64
               ",\"committed\":%" PRIu64 ",\"received\":%" PRIu64
               ",\"install_offset\":%" PRIu64 ",\"attempts\":%" PRIu32
               ",\"security_floor\":%" PRIu32 ",\"swap_step\":%u}\n",
               (unsigned)state.phase, state.transaction_id,
               state.durable_offset, state.received_offset,
               state.install_offset, state.attempts, state.security_floor,
               (unsigned)engine->swap_step);
    }
    return status;
}

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) {
        return 2;
    }
    device_t device = {.can_fd = -1};
    char* options[] = {argv[0],
                       "--flash",
                       argv[1],
                       "--public-key",
                       argv[2],
                       "--strategy",
                       argc == 5 ? argv[4] : "swap"};
    if (!parse(7, options, &device.options) || !load_key(&device)) {
        return 2;
    }
    uff_status_t status =
        uff_file_open(&device.flash, device.options.flash_path);
    if (status != UFF_OK) {
        return 1;
    }
    configure(&device);
    /* Only this test operation can fail the read at the logical primary base.
     * All original callbacks share the same file-backed device context. */
    file_ops = device.flash.device.ops;
    uff_storage_ops_t observing = *file_ops;
    observing.read = checkpoint_read;
    device.flash.device.ops = &observing;
    primary_offset = device.slots[0].partition->offset;
    status = uff_engine_open(&device.engine, &device.config);
    if (status == UFF_OK) {
        status = advance(&device, argv[3]);
    }
    if (status == UFF_OK) {
        status = describe(&device.engine);
    }
    uff_file_close(&device.flash);
    if (status != UFF_OK) {
        fprintf(stderr, "checkpoint %s failed with status %d\n", argv[3],
                (int)status);
        return 1;
    }
    return 0;
}
