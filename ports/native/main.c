/**
 * \file            main.c
 * \brief           Native device with durable flash and a binary stdio link.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "can_link.h"
#include "file_flash.h"
#include "ota.h"
#include "uff/app.h"
#include "uff/protocol.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum { APP_MANUAL, APP_PASS, APP_ROLLBACK } app_mode_t;
typedef struct {
    const char* flash_path;
    const char* key_path;
    const char* ota_path;
    const char* fixture_uid;
    const char* can_iface;
    uint32_t can_rx, can_tx, can_mtu, can_socket;
    uint32_t vendor, product, component, hardware, key_id;
    bool maintenance;
    app_mode_t self_test;
    uff_strategy_t strategy;
} options_t;

typedef struct {
    uff_file_flash_t flash;
    uff_image_key_t key;
    uff_partition_t parts[6];
    const uff_partition_t* table[6];
    uff_slot_t slots[3];
    uff_layout_t layout;
    uff_engine_config_t config;
    uff_engine_t engine;
    uff_stream_t parser;
    uff_can_rx_t can_parser;
    int can_fd;
    uint8_t can_tag;
    uff_service_t service;
    options_t options;
} device_t;

static bool parse_number(const char* text, uint32_t* output) {
    char* end = NULL;
    errno = 0;
    unsigned long n = strtoul(text, &end, 0);
    if (errno || text == end || *end || *text == '-' || n > UINT32_MAX) {
        return false;
    }
    *output = (uint32_t)n;
    return true;
}

static bool parse(int argc, char** argv, options_t* o) {
    *o = (options_t){.vendor = 1,
                     .product = 1,
                     .component = 1,
                     .hardware = 1,
                     .key_id = 1,
                     .strategy = UFF_INSTALL_COPY,
                     .can_rx = 0x601,
                     .can_tx = 0x581,
                     .can_mtu = 8};
    const char* strategies[] = {"direct", "copy", "swap", "xip"};
    for (int i = 1; i < argc; i++) {
        const char* key = argv[i];
        if (!strcmp(key, "--maintenance")) {
            o->maintenance = true;
            continue;
        }
        if (++i >= argc) {
            return false;
        }
        const char* val = argv[i];
        if (!strcmp(key, "--flash")) {
            o->flash_path = val;
        } else if (!strcmp(key, "--public-key")) {
            o->key_path = val;
        } else if (!strcmp(key, "--fixture-uid")) {
            if (!*val || strlen(val) > UFF_DEVICE_UID_MAX) {
                return false;
            }
            o->fixture_uid = val;
        } else if (!strcmp(key, "--app-ota")) {
            o->ota_path = val;
        } else if (!strcmp(key, "--can")) {
            o->can_iface = val;
        } else if (!strcmp(key, "--self-test")) {
            if (!strcmp(val, "manual")) {
                o->self_test = APP_MANUAL;
            } else if (!strcmp(val, "pass")) {
                o->self_test = APP_PASS;
            } else if (!strcmp(val, "rollback")) {
                o->self_test = APP_ROLLBACK;
            } else {
                return false;
            }
        } else if (!strcmp(key, "--strategy")) {
            size_t j = 0;
            while (j < 4 && strcmp(strategies[j], val)) {
                j++;
            }
            if (j == 4) {
                return false;
            }
            o->strategy = (uff_strategy_t)j;
        } else {
            uint32_t* field = NULL;
            if (!strcmp(key, "--vendor")) {
                field = &o->vendor;
            } else if (!strcmp(key, "--product")) {
                field = &o->product;
            } else if (!strcmp(key, "--component")) {
                field = &o->component;
            } else if (!strcmp(key, "--hardware")) {
                field = &o->hardware;
            } else if (!strcmp(key, "--tx-id")) {
                field = &o->can_tx;
            } else if (!strcmp(key, "--rx-id")) {
                field = &o->can_rx;
            } else if (!strcmp(key, "--mtu")) {
                field = &o->can_mtu;
            } else if (!strcmp(key, "--can-socket-fd")) {
                field = &o->can_socket;
            } else if (!strcmp(key, "--key-id")) {
                field = &o->key_id;
            }
            if (!field || !parse_number(val, field)) {
                return false;
            }
        }
    }
    return o->flash_path && o->key_path && !(o->can_iface && o->can_socket) &&
           (!o->can_socket ||
            (o->can_socket >= 3 && o->can_socket <= INT_MAX)) &&
           (o->can_mtu == 8 || o->can_mtu == 64) && o->can_rx <= 0x1fffffffu &&
           o->can_tx <= 0x1fffffffu && o->can_rx != o->can_tx;
}

static bool load_key(device_t* d) {
    FILE* fp = fopen(d->options.key_path, "rb");
    if (!fp) {
        return false;
    }
    size_t n = sizeof(d->key.public_key);
    bool ok = fread(d->key.public_key, 1, n, fp) == n && fgetc(fp) == EOF &&
              !ferror(fp) && d->key.public_key[0] == 4;
    fclose(fp);
    d->key.key_id = d->options.key_id;
    return ok;
}

static void configure(device_t* d) {
    const uint32_t sizes[] = {1, 1, 1, 16, 16, 1};
    const uint32_t state = UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE;
    const uint32_t flags[] = {UFF_PARTITION_PROTECTED,
                              state,
                              state,
                              UFF_PARTITION_WRITABLE,
                              UFF_PARTITION_WRITABLE,
                              UFF_PARTITION_WRITABLE};
    uint64_t offset = 0;
    for (size_t i = 0; i < 6; i++) {
        d->parts[i] = (uff_partition_t){&d->flash.device, offset,
                                        sizes[i] * UFF_NATIVE_SECTOR, flags[i]};
        offset += d->parts[i].size;
        d->table[i] = &d->parts[i];
    }
    d->slots[0] = (uff_slot_t){UFF_SLOT_PRIMARY, &d->parts[3]};
    d->slots[1] = (uff_slot_t){UFF_SLOT_SECONDARY, &d->parts[4]};
    d->slots[2] = (uff_slot_t){UFF_SLOT_SCRATCH, &d->parts[5]};
    d->layout = (uff_layout_t){d->table, 6, d->slots, 3};
    d->config.layout = &d->layout;
    d->config.state = (uff_state_t){{&d->parts[1], &d->parts[2]}};
    d->config.policy =
        (uff_image_policy_t){.vendor_id = d->options.vendor,
                             .product_id = d->options.product,
                             .component_id = d->options.component,
                             .hardware_revision = d->options.hardware,
                             .boot_version = UFF_BOOT_VERSION,
                             .kind = UFF_IMAGE_APP,
                             .allow_relocatable = true,
                             .keys = &d->key,
                             .key_count = 1};
    d->config.strategy = d->options.strategy;
    d->config.max_attempts = 3;
    d->config.slot_base[0] = d->parts[3].offset;
    d->config.slot_base[1] = d->parts[4].offset;
}

static bool authorized(void* context, uff_command_t cmd, uint64_t transaction) {
    (void)cmd;
    (void)transaction;
    const options_t* options = context;
    return options->maintenance;
}

static uff_status_t drain(uff_engine_t* e) {
    uff_status_t r;
    do {
        r = uff_engine_step(e);
    } while (r == UFF_ERR_AGAIN);
    return r;
}

static uff_status_t reset_device(device_t* d) {
    memset(&d->engine, 0, sizeof(d->engine));
    memset(&d->parser, 0, sizeof(d->parser));
    memset(&d->can_parser, 0, sizeof(d->can_parser));
    uff_status_t r = uff_engine_open(&d->engine, &d->config);
    if (r != UFF_OK) {
        return r;
    }
    uff_boot_target_t target;
    do {
        r = drain(&d->engine);
        if (r != UFF_OK) {
            return r;
        }
        r = uff_boot_select(&d->engine, &target);
    } while (r == UFF_ERR_AGAIN);
    if (r == UFF_OK && target.trial) {
        if (d->options.self_test == APP_PASS) {
            r = uff_app_confirm_running(&d->engine, &target, true);
        } else if (d->options.self_test == APP_ROLLBACK) {
            r = uff_app_request_rollback(&d->engine);
        }
        if (r != UFF_OK && r != UFF_ERR_AGAIN) {
            return r;
        }
        r = drain(&d->engine);
        if (r != UFF_OK) {
            return r;
        }
    }
    /* Missing or rejected application images retain the independent service. */
    return uff_service_init(&d->service, &d->engine, authorized, &d->options);
}

static uff_status_t answer(device_t* d, const uff_frame_t* frame) {
    uint8_t output[UFF_SERVICE_REPLY_MAX];
    size_t n;
    bool reset;
    const char* uid = d->options.fixture_uid;
    uff_status_t r = uff_service_dispatch_with_uid(
        &d->service, frame, output, sizeof(output), &n, &reset,
        (const uint8_t*)uid, uid ? strlen(uid) : 0);
    if (r != UFF_OK) {
        /* Malformed frames with no trustworthy command have no reply. */
        return UFF_OK;
    }
    if (d->can_fd >= 0) {
        r = uff_native_can_send(d->can_fd, d->options.can_tx,
                                d->options.can_mtu, ++d->can_tag, output, n);
    } else if (fwrite(output, 1, n, stdout) != n || fflush(stdout)) {
        r = UFF_ERR_IO;
    }
    return r == UFF_OK && reset ? reset_device(d) : r;
}

static uff_status_t serve(device_t* d) {
    uff_status_t r = reset_device(d);
    if (r != UFF_OK) {
        return r;
    }
    if (d->options.ota_path) {
        r = uff_native_app_ota(&d->engine, d->options.ota_path);
        if (r != UFF_OK) {
            return r;
        }
    }
    struct pollfd port = {.fd = d->can_fd >= 0 ? d->can_fd : STDIN_FILENO,
                          .events = POLLIN};
    for (;;) {
        uff_phase_t phase = d->engine.status.phase;
        bool working = phase == UFF_PHASE_INSTALLING ||
                       phase == UFF_PHASE_REVERTING ||
                       phase == UFF_PHASE_CONFIRMING;
        if (working) {
            r = uff_engine_step(&d->engine);
            if (r != UFF_OK && r != UFF_ERR_AGAIN) {
                return r;
            }
        }
        bool partial = d->parser.used || d->can_parser.active;
        int timeout = working ? 0 : (partial ? 1000 : -1);
        int ready = poll(&port, 1, timeout);
        if (!ready) {
            if (!working) {
                uff_stream_reset(&d->parser);
                d->can_parser.active = false;
            }
            continue;
        }
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return UFF_ERR_IO;
        }
        if (d->can_fd >= 0) {
            uff_frame_t frame;
            bool complete;
            r = uff_native_can_receive(d->can_fd, d->options.can_rx,
                                       d->options.can_mtu == 64, &d->can_parser,
                                       &frame, &complete);
            if (r == UFF_ERR_IO) {
                return r;
            }
            if (r == UFF_OK && complete && (r = answer(d, &frame)) != UFF_OK) {
                return r;
            }
            continue;
        }
        uint8_t input[512];
        ssize_t count = read(STDIN_FILENO, input, sizeof(input));
        if (count == 0) {
            return UFF_OK;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return UFF_ERR_IO;
        }
        for (ssize_t i = 0; i < count; i++) {
            uff_frame_t frame;
            bool complete;
            r = uff_stream_feed(&d->parser, input[i], &frame, &complete);
            if (r != UFF_OK || !complete) {
                continue;
            }
            r = answer(d, &frame);
            if (r != UFF_OK) {
                return r;
            }
        }
    }
}

int main(int argc, char** argv) {
    device_t d = {.can_fd = -1};
    if (!parse(argc, argv, &d.options)) {
        fprintf(
            stderr,
            "usage: uff_native --flash FILE --public-key SEC1_FILE "
            "[--maintenance] [--strategy direct|copy|swap|xip] "
            "[--fixture-uid TEXT] [--self-test manual|pass|rollback] "
            "[--app-ota FILE] "
            "[--can IFACE --rx-id N --tx-id N --mtu 8|64] "
            "[--vendor N --product N --component N --hardware N --key-id N]\n");
        return 2;
    }
    if (!load_key(&d)) {
        fprintf(stderr, "invalid 65-byte SEC1 P-256 public key file\n");
        return 2;
    }
    if (d.options.can_iface || d.options.can_socket) {
        d.can_fd =
            d.options.can_socket
                ? dup((int)d.options.can_socket)
                : uff_native_can_open(d.options.can_iface, d.options.can_rx,
                                      d.options.can_mtu == 64);
        if (d.can_fd < 0) {
            fprintf(stderr, "cannot open requested CAN connection\n");
            return 2;
        }
    }
    uff_status_t r = uff_file_open(&d.flash, d.options.flash_path);
    if (r == UFF_OK) {
        configure(&d);
        r = serve(&d);
        uff_file_close(&d.flash);
    }
    if (d.can_fd >= 0) {
        close(d.can_fd);
    }
    if (r != UFF_OK) {
        fprintf(stderr, "native device failed, UFF status %d\n", (int)r);
    }
    return r == UFF_OK ? 0 : 1;
}
