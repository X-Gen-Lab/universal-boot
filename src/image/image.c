/**
 * \file            image.c
 * \brief           Authenticate a bounded UFI1 envelope and streamed payload.
 * \author          X-Gen-Lab
 * \version         1.0.0
 * \date            2026-12-03
 * \copyright       Copyright (c) 2026 X-Gen-Lab
 */
#include "uff/image.h"

#include "bearssl_ec.h"
#include "bearssl_hash.h"

#include <string.h>

enum { VERSION_TLV = 0x8001, MIN_BOOT_TLV = 0x8002 };

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16);
}

static uint64_t le64(const uint8_t* p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static bool zero_bytes(const uint8_t* data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

uff_status_t uff_image_envelope_size(const uint8_t* header, size_t length,
                                     uint32_t* size) {
    if (!header || !size) {
        return UFF_ERR_ARGUMENT;
    }
    if (length < UFF_IMAGE_FIXED_HEADER || memcmp(header, "UFI1", 4) ||
        le16(header + 4) != 1 || le16(header + 6) != UFF_IMAGE_FIXED_HEADER) {
        return UFF_ERR_FORMAT;
    }
    uint32_t extent = le32(header + 8);
    if (extent < UFF_IMAGE_FIXED_HEADER + UFF_IMAGE_SIGNATURE_SIZE ||
        extent > UFF_IMAGE_MAX_ENVELOPE) {
        return UFF_ERR_FORMAT;
    }
    *size = extent;
    return UFF_OK;
}

static bool copy_version(char* out, const uint8_t* value, size_t len) {
    if (len == 0 || len > UFF_IMAGE_VERSION_MAX || out[0]) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!value[i]) {
            return false;
        }
    }
    memcpy(out, value, len);
    out[len] = '\0';
    int order;
    return uff_semver_compare(out, "0.0.0", &order) == UFF_OK;
}

static uff_status_t decode_manifest(const uint8_t* envelope, size_t signed_size,
                                    uff_image_t* info) {
    uint32_t metadata_size = le32(envelope + 44);
    if (metadata_size > signed_size - UFF_IMAGE_FIXED_HEADER) {
        return UFF_ERR_FORMAT;
    }
    const size_t end = UFF_IMAGE_FIXED_HEADER + metadata_size;
    if (!zero_bytes(envelope + end, signed_size - end) ||
        !zero_bytes(envelope + 90, 6)) {
        return UFF_ERR_FORMAT;
    }
    info->payload_size = le32(envelope + 12);
    info->vendor_id = le32(envelope + 16);
    info->product_id = le32(envelope + 20);
    info->component_id = le32(envelope + 24);
    info->hardware_min = le32(envelope + 28);
    info->hardware_max = le32(envelope + 32);
    info->security_counter = le32(envelope + 36);
    info->key_id = le32(envelope + 40);
    info->link_address = le64(envelope + 48);
    memcpy(info->payload_digest, envelope + 56, UFF_IMAGE_DIGEST_SIZE);
    info->kind = le16(envelope + 88);
    if (info->payload_size == 0 || info->hardware_min > info->hardware_max ||
        (info->kind != UFF_IMAGE_APP && info->kind != UFF_IMAGE_STAGE1)) {
        return UFF_ERR_FORMAT;
    }
    size_t cursor = UFF_IMAGE_FIXED_HEADER;
    while (cursor < end) {
        if (end - cursor < 4) {
            return UFF_ERR_FORMAT;
        }
        uint16_t tag = le16(envelope + cursor);
        size_t size = le16(envelope + cursor + 2);
        cursor += 4;
        if (size > end - cursor) {
            return UFF_ERR_FORMAT;
        }
        if (tag == VERSION_TLV || tag == MIN_BOOT_TLV) {
            char* version =
                tag == VERSION_TLV ? info->version : info->minimum_boot;
            if (!copy_version(version, envelope + cursor, size)) {
                return UFF_ERR_FORMAT;
            }
        } else if (tag & 0x8000u) {
            return UFF_ERR_UNSUPPORTED;
        }
        cursor += size;
    }
    return info->version[0] && info->minimum_boot[0] ? UFF_OK : UFF_ERR_FORMAT;
}

static uff_status_t authenticate(const uff_image_policy_t* policy,
                                 const uint8_t* envelope, size_t signed_size,
                                 uff_image_t* info) {
    const uff_image_key_t* key = NULL;
    for (size_t i = 0; i < policy->key_count; ++i) {
        if (policy->keys[i].key_id == info->key_id) {
            if (key || policy->keys[i].revoked) {
                return UFF_ERR_AUTH;
            }
            key = &policy->keys[i];
        }
    }
    const uint8_t* signature = envelope + signed_size;
    if (!key || key->public_key[0] != 4 || zero_bytes(signature, 32) ||
        zero_bytes(signature + 32, 32)) {
        return UFF_ERR_AUTH;
    }
    br_sha256_context hash;
    br_sha256_init(&hash);
    br_sha256_update(&hash, envelope, signed_size);
    br_sha256_out(&hash, info->manifest_digest);
    /* BearSSL's public-key descriptor accepts a mutable pointer. Keep the
     * trusted keyring immutable and pass an independent local public point. */
    unsigned char point[65];
    memcpy(point, key->public_key, sizeof(point));
    br_ec_public_key pk = {BR_EC_secp256r1, point, sizeof(point)};
    return br_ecdsa_i31_vrfy_raw(&br_ec_p256_m31, info->manifest_digest,
                                 sizeof(info->manifest_digest), &pk, signature,
                                 UFF_IMAGE_SIGNATURE_SIZE)
               ? UFF_OK
               : UFF_ERR_AUTH;
}

uff_status_t uff_image_preflight(const uff_image_policy_t* policy,
                                 const uint8_t* envelope, size_t length,
                                 uff_image_t* image) {
    if (!policy || !image || !policy->boot_version ||
        (policy->key_count && !policy->keys)) {
        return UFF_ERR_ARGUMENT;
    }
    uff_image_t parsed = {0};
    uff_status_t result =
        uff_image_envelope_size(envelope, length, &parsed.envelope_size);
    if (result != UFF_OK) {
        return result;
    }
    if (length != parsed.envelope_size) {
        return UFF_ERR_FORMAT;
    }
    size_t signed_size = length - UFF_IMAGE_SIGNATURE_SIZE;
    result = decode_manifest(envelope, signed_size, &parsed);
    if (result != UFF_OK) {
        return result;
    }
    result = authenticate(policy, envelope, signed_size, &parsed);
    if (result != UFF_OK) {
        return result;
    }
    bool link_ok = parsed.link_address == UFF_IMAGE_RELOCATABLE
                       ? policy->allow_relocatable
                       : policy->execution_address == parsed.link_address;
    int boot_order;
    result = uff_semver_compare(policy->boot_version, parsed.minimum_boot,
                                &boot_order);
    if (result != UFF_OK) {
        return UFF_ERR_ARGUMENT;
    }
    if (parsed.vendor_id != policy->vendor_id ||
        parsed.product_id != policy->product_id ||
        parsed.component_id != policy->component_id ||
        parsed.kind != policy->kind || !link_ok || boot_order < 0 ||
        policy->hardware_revision < parsed.hardware_min ||
        policy->hardware_revision > parsed.hardware_max) {
        return UFF_ERR_COMPAT;
    }
    if (parsed.security_counter < policy->security_floor) {
        return UFF_ERR_ROLLBACK;
    }
    *image = parsed;
    return UFF_OK;
}

uff_status_t uff_image_verify_slot(const uff_image_policy_t* policy,
                                   const uff_partition_t* slot,
                                   uff_image_t* image) {
    if (!policy || !slot || !image) {
        return UFF_ERR_ARGUMENT;
    }
    uint8_t buffer[UFF_IMAGE_MAX_ENVELOPE];
    uff_status_t result =
        uff_partition_read(slot, 0, buffer, UFF_IMAGE_FIXED_HEADER);
    if (result != UFF_OK) {
        return result;
    }
    uint32_t extent;
    result = uff_image_envelope_size(buffer, UFF_IMAGE_FIXED_HEADER, &extent);
    if (result != UFF_OK) {
        return result;
    }
    if (extent > slot->size ||
        le32(buffer + 12) > slot->size - (uint64_t)extent) {
        return UFF_ERR_RANGE;
    }
    result = uff_partition_read(slot, UFF_IMAGE_FIXED_HEADER,
                                buffer + UFF_IMAGE_FIXED_HEADER,
                                extent - UFF_IMAGE_FIXED_HEADER);
    if (result != UFF_OK) {
        return result;
    }
    uff_image_t verified;
    result = uff_image_preflight(policy, buffer, extent, &verified);
    if (result != UFF_OK) {
        return result;
    }
    br_sha256_context hash;
    br_sha256_init(&hash);
    uint32_t remaining = verified.payload_size;
    uint64_t offset = extent;
    while (remaining) {
        size_t count = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        result = uff_partition_read(slot, offset, buffer, count);
        if (result != UFF_OK) {
            return result;
        }
        br_sha256_update(&hash, buffer, count);
        offset += count;
        remaining -= (uint32_t)count;
    }
    uint8_t digest[UFF_IMAGE_DIGEST_SIZE];
    br_sha256_out(&hash, digest);
    if (memcmp(digest, verified.payload_digest, sizeof(digest))) {
        return UFF_ERR_AUTH;
    }
    *image = verified;
    return UFF_OK;
}
