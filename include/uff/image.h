/**
 * \file            image.h
 * \brief           UFI1 signed firmware image and trust policy.
 * \author          Universal Boot contributors
 */
#ifndef UFF_IMAGE_H
#define UFF_IMAGE_H

#include "uff/storage.h"
#include "uff/types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UFF_IMAGE_FIXED_HEADER 96u
#define UFF_IMAGE_SIGNATURE_SIZE 64u
/* Two mandatory TLVs each carry at least the five-byte SemVer "0.0.0". */
#define UFF_IMAGE_MIN_ENVELOPE                                                 \
    (UFF_IMAGE_FIXED_HEADER + UFF_IMAGE_SIGNATURE_SIZE + 2u * (4u + 5u))
#define UFF_IMAGE_MAX_ENVELOPE 1024u
#define UFF_IMAGE_DIGEST_SIZE 32u
#define UFF_IMAGE_VERSION_MAX 63u
#define UFF_IMAGE_RELOCATABLE UINT64_MAX
#define UFF_IMAGE_APP 1u
#define UFF_IMAGE_STAGE1 2u

/** Trusted SEC1 uncompressed P-256 public key, provisioned out of band. */
typedef struct {
    uint32_t key_id;
    uint8_t public_key[65];
    bool revoked;
} uff_image_key_t;

/** Immutable product policy; keys and version string are borrowed per call. */
typedef struct {
    uint32_t vendor_id;
    uint32_t product_id;
    uint32_t component_id;
    uint32_t hardware_revision;
    uint32_t security_floor;
    const char* boot_version;
    uint16_t kind;
    uint64_t
        execution_address; /**< Exact payload link address for this slot. */
    bool allow_relocatable;
    const uff_image_key_t* keys;
    size_t key_count;
} uff_image_policy_t;

/** Authenticated image identity, returned by value in caller-owned storage. */
typedef struct {
    uint32_t envelope_size;
    uint32_t payload_size;
    uint32_t vendor_id;
    uint32_t product_id;
    uint32_t component_id;
    uint32_t hardware_min;
    uint32_t hardware_max;
    uint32_t security_counter;
    uint32_t key_id;
    uint64_t link_address;
    uint16_t kind;
    char version[UFF_IMAGE_VERSION_MAX + 1u];
    char minimum_boot[UFF_IMAGE_VERSION_MAX + 1u];
    uint8_t payload_digest[UFF_IMAGE_DIGEST_SIZE];
    uint8_t manifest_digest[UFF_IMAGE_DIGEST_SIZE];
} uff_image_t;

/**
 * \brief           Decode the bounded envelope length from a UFI1 prefix.
 * \details         Requires at least 96 bytes. This sizing result is untrusted.
 */
uff_status_t uff_image_envelope_size(const uint8_t* header, size_t length,
                                     uint32_t* size);

/**
 * \brief           Authenticate an exact envelope before any target mutation.
 * \details         Verify ES256, permissions, hardware range, minimum boot
 *                  SemVer, counter floor and execution address. Failure leaves
 *                  the output untouched. The payload has yet to be read.
 */
uff_status_t uff_image_preflight(const uff_image_policy_t* policy,
                                 const uint8_t* envelope, size_t length,
                                 uff_image_t* image);

/**
 * \brief           Authenticate an installed image and hash its exact payload.
 * \details         Envelope starts at relative slot offset zero. Only success
 *                  publishes the image. Caller serializes writers while
 *                  verifying and through transfer of execution.
 */
uff_status_t uff_image_verify_slot(const uff_image_policy_t* policy,
                                   const uff_partition_t* slot,
                                   uff_image_t* image);

/** Compare bounded SemVer 2.0.0 strings, ignoring build metadata. */
uff_status_t uff_semver_compare(const char* first, const char* second,
                                int* order);

#ifdef __cplusplus
}
#endif
#endif
