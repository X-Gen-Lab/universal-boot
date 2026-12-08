/**
 * \file            protocol.h
 * \brief           Bounded UFF service frames, stream and CAN adapters.
 * \author          X-Gen-Lab
 */
#ifndef UFF_PROTOCOL_H
#define UFF_PROTOCOL_H

#include "uff/boot.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UFF_WIRE_BODY_MAX 2048u
#define UFF_WIRE_HEADER_SIZE 12u
#define UFF_WIRE_FRAME_MAX (UFF_WIRE_HEADER_SIZE + UFF_WIRE_BODY_MAX + 4u)
#define UFF_WIRE_RESPONSE 0x80u

/** Logical service operations. Application confirmation is local to the SDK. */
typedef enum {
    UFF_CMD_DEVICE_INFO = 1,
    UFF_CMD_CAPABILITIES,
    UFF_CMD_SLOT_INFO,
    UFF_CMD_STATUS,
    UFF_CMD_BEGIN,
    UFF_CMD_WRITE,
    UFF_CMD_END,
    UFF_CMD_ACTIVATE,
    UFF_CMD_ABORT,
    UFF_CMD_REBOOT,
    UFF_CMD_RESULT,
    UFF_CMD_IMAGE_INFO,
    UFF_CMD_DEVICE_UID
} uff_command_t;

typedef struct {
    uint8_t command;
    uint32_t request_id;
    const uint8_t* body;
    size_t body_size;
} uff_frame_t;

typedef struct {
    uint8_t bytes[UFF_WIRE_FRAME_MAX];
    size_t used;
} uff_stream_t;

typedef struct {
    uint8_t bytes[UFF_WIRE_FRAME_MAX];
    size_t used;
    uint8_t tag;
    bool active;
} uff_can_rx_t;

/** Encode one request or response. Body and output must not overlap. */
uff_status_t uff_frame_encode(const uff_frame_t* frame, uint8_t* output,
                              size_t capacity, size_t* written);
/** Borrow a frame body until the caller reuses its input buffer. */
uff_status_t uff_frame_decode(const uint8_t* bytes, size_t length,
                              uff_frame_t* frame);
/** Feed one UART/stdio byte. Zero-initialize the parser before first use.
 * A completed frame borrows parser storage until the next call. Malformed
 * frames reset the parser. Continue feeding to find the next frame. */
uff_status_t uff_stream_feed(uff_stream_t* stream, uint8_t byte,
                             uff_frame_t* frame, bool* complete);
/** Discard an incomplete UART frame on an interbyte timeout or disconnect. */
void uff_stream_reset(uff_stream_t* stream);
/** Fragment a complete wire frame for one directional CAN ID. Pass MTU 8 or
 * 64, the local tag and the offset returned by the preceding call. The output
 * length is a representable CAN DLC in bytes, including zero padding. */
uff_status_t uff_can_fragment(const uint8_t* frame, size_t length,
                              size_t offset, uint8_t tag, size_t mtu,
                              uint8_t* data, size_t* data_size,
                              size_t* next_offset);
/** Reassemble one CAN ID's fragments. An offset-zero fragment starts a new
 * frame. On gap/conflict discard the incomplete frame and retry from zero.
 * `frame` borrows rx storage until the next call. */
uff_status_t uff_can_feed(uff_can_rx_t* rx, const uint8_t* data, size_t length,
                          uff_frame_t* frame, bool* complete);

/** Product gate for physical service mode, transport authentication or ACL.
 * Mutations require a grant. Access to a signed image alone does not grant a
 * peer permission to abort a download, interrupt service or reset a device. */
typedef bool (*uff_authorize_fn)(void* context, uff_command_t command,
                                 uint64_t transaction);

#define UFF_DEVICE_UID_MAX 32u

#define UFF_SERVICE_REPLY_MAX 192u

typedef struct {
    uff_engine_t* engine;
    uff_authorize_fn authorize;
    void* context;
    bool cached;
    bool last_reset_requested;
    uint32_t last_id;
    uint8_t last_command;
    size_t last_size;
    size_t reply_size;
    uint8_t last_body[UFF_WIRE_BODY_MAX];
    uint8_t reply[UFF_SERVICE_REPLY_MAX];
} uff_service_t;

/** Attach an open engine. A null authorization function permits queries only.
 */
uff_status_t uff_service_init(uff_service_t* service, uff_engine_t* engine,
                              uff_authorize_fn authorize, void* context);
/** Execute on the serialized owner thread and return one complete reply frame.
 * Use a response buffer of at least UFF_SERVICE_REPLY_MAX bytes. The caller
 * must drain the response transport before honoring reset_after_tx. A
 * well-formed request carries its operation result in the response body. */
uff_status_t uff_service_dispatch(uff_service_t* service,
                                  const uff_frame_t* request, uint8_t* output,
                                  size_t capacity, size_t* written,
                                  bool* reset_after_tx);

/** Dispatch with a board-supplied, read-only identity on this serialized
 * connection. UID bytes must remain stable for its lifetime. Pass NULL, 0
 * when unavailable. Up to UFF_DEVICE_UID_MAX bytes are copied into a reply.
 * A UID alone does not authenticate a peer. */
uff_status_t uff_service_dispatch_with_uid(uff_service_t* service,
                                           const uff_frame_t* request,
                                           uint8_t* output, size_t capacity,
                                           size_t* written,
                                           bool* reset_after_tx,
                                           const uint8_t* uid, size_t uid_size);

/** Per-connection GATT byte stream. One serialized service owns a link. */
typedef struct {
    uff_stream_t stream;
    uff_service_t* service;
    uint16_t att_payload;
} uff_gatt_t;

/** Copy/consume a notification before returning. A failed enqueue can be
 * recovered by retransmitting the request on a clean stream. */
typedef uff_status_t (*uff_gatt_notify_fn)(void* context, const uint8_t* data,
                                           size_t length);
/** Open after the peer subscribed to the transmit characteristic. MTU is ATT
 * MTU, including its 3-byte write/notification header. */
uff_status_t uff_gatt_open(uff_gatt_t* link, uff_service_t* service,
                           uint16_t mtu, bool notifications_enabled);
/** Discard partial frames and the connection's replay cache on disconnect. */
void uff_gatt_close(uff_gatt_t* link);
/** Receive one characteristic write on the serialized owner thread. Device
 * authorization is supplied by the service's authenticated-peer policy.
 * Only reset after all acknowledged notifications have drained. */
uff_status_t uff_gatt_write(uff_gatt_t* link, const uint8_t* data,
                            size_t length, uff_gatt_notify_fn notify,
                            void* context, bool* reset_after_flush);

#ifdef __cplusplus
}
#endif
#endif
