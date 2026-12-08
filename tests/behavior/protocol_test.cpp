/**
 * \file            protocol_test.cpp
 * \brief           Cross-format framing, recovery and service authority tests.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "uff/protocol.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <vector>

namespace {
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::MockFunction;
using ::testing::Return;

// Independent Python struct.pack / binascii.crc32 vector, including byte order.
const std::vector<uint8_t> kWire = {0x55, 0x46, 0x46, 0x31, 4,    0,   3,
                                    0,    0x44, 0x33, 0x22, 0x11, 'a', 'b',
                                    'c',  0x64, 0x6e, 0x6d, 0x63};

TEST(Protocol, MatchesStandardCrcVectorAndRejectsTruncationAndTrailingData) {
    uff_frame_t f{};
    ASSERT_EQ(uff_frame_decode(kWire.data(), kWire.size(), &f), UFF_OK);
    EXPECT_EQ(f.request_id, UINT32_C(0x11223344));
    EXPECT_THAT(std::vector<uint8_t>(f.body, f.body + f.body_size),
                ElementsAre('a', 'b', 'c'));
    std::array<uint8_t, 128> encoded{};
    size_t n = 0;
    EXPECT_EQ(uff_frame_encode(&f, encoded.data(), kWire.size() - 1, &n),
              UFF_ERR_CAPACITY);
    ASSERT_EQ(uff_frame_encode(&f, encoded.data(), encoded.size(), &n), UFF_OK);
    EXPECT_THAT(std::vector<uint8_t>(encoded.begin(), encoded.begin() + n),
                ElementsAreArray(kWire));
    for (size_t length = 0; length < n; ++length) {
        EXPECT_EQ(uff_frame_decode(encoded.data(), length, &f), UFF_ERR_FORMAT);
    }
    EXPECT_EQ(uff_frame_decode(encoded.data(), n + 1, &f), UFF_ERR_FORMAT);
    for (size_t i = 0; i < n; ++i) {
        encoded[i] ^= 1;
        EXPECT_EQ(uff_frame_decode(encoded.data(), n, &f), UFF_ERR_FORMAT);
        encoded[i] ^= 1;
    }
}

TEST(Protocol, StreamResynchronizesAfterNoiseOversizeAndIdleTimeout) {
    uff_stream_t rx{};
    uff_frame_t f{};
    bool complete = false;
    for (uint8_t c : std::vector<uint8_t>{0, 'U', 'U', 'F', 'F', '1', 2, 0,
                                          0xff, 0xff, 0, 0, 0, 0}) {
        (void)uff_stream_feed(&rx, c, &f, &complete);
        EXPECT_FALSE(complete);
    }
    EXPECT_EQ(rx.used, 0u);
    for (size_t i = 0; i < 14; ++i) {
        EXPECT_EQ(uff_stream_feed(&rx, kWire[i], &f, &complete), UFF_OK);
    }
    uff_stream_reset(&rx);
    for (size_t i = 0; i < kWire.size(); ++i) {
        ASSERT_EQ(uff_stream_feed(&rx, kWire[i], &f, &complete), UFF_OK);
        EXPECT_EQ(complete, i + 1 == kWire.size());
    }
}

TEST(Protocol, ClassicAndFdHandleBoundsPaddingAndOutOfOrder) {
    std::array<uint8_t, UFF_WIRE_BODY_MAX> payload{};
    std::array<uint8_t, UFF_WIRE_FRAME_MAX> wire{};
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<uint8_t>(i);
    }
    for (size_t mtu : {8u, 64u}) {
        for (size_t size : {0u, 7u, 12u, 13u, 35u, 51u, 60u, 1021u, 2048u}) {
            uff_frame_t f{3, 69, payload.data(), size};
            size_t length;
            ASSERT_EQ(uff_frame_encode(&f, wire.data(), wire.size(), &length),
                      UFF_OK);
            uff_can_rx_t rx{};
            uff_frame_t decoded{};
            bool complete;
            for (size_t offset = 0; offset < length;) {
                std::array<uint8_t, 64> data{};
                size_t n, next;
                ASSERT_EQ(uff_can_fragment(wire.data(), length, offset, 17, mtu,
                                           data.data(), &n, &next),
                          UFF_OK);
                if (offset) {
                    uff_can_rx_t empty{};
                    EXPECT_EQ(uff_can_feed(&empty, data.data(), n, &decoded,
                                           &complete),
                              UFF_ERR_CONFLICT);
                }
                ASSERT_EQ(
                    uff_can_feed(&rx, data.data(), n, &decoded, &complete),
                    UFF_OK);
                EXPECT_EQ(complete, next == length);
                offset = next;
            }
            EXPECT_EQ(decoded.body_size, size);
            EXPECT_TRUE(std::equal(payload.begin(), payload.begin() + size,
                                   decoded.body));
        }
    }
    std::array<uint8_t, 64> invalid{};
    invalid[1] = 5;
    invalid[11] = 1;  // Padding for 9 useful bytes rounds to 12.
    uff_can_rx_t rx{};
    uff_frame_t decoded{};
    bool complete;
    EXPECT_EQ(uff_can_feed(&rx, invalid.data(), 12, &decoded, &complete),
              UFF_ERR_FORMAT);
}

bool authorize(void* ctx, uff_command_t cmd, uint64_t tid) {
    return static_cast<MockFunction<bool(uff_command_t, uint64_t)>*>(ctx)->Call(
        cmd, tid);
}

class ProtocolService : public ::testing::Test {
  protected:
    std::array<uint8_t, 3072> bytes{};
    const uint32_t sectors[3] = {1024, 1024, 1024};
    uff_flash_model_t flash{};
    uff_partition_t pages[3]{};
    const uff_partition_t* members[3] = {&pages[0], &pages[1], &pages[2]};
    uff_slot_t slot = {UFF_SLOT_PRIMARY, &pages[2]};
    uff_layout_t layout = {members, 3, &slot, 1};
    uff_engine_config_t config{};
    uff_image_key_t key{};
    uff_engine_t engine{};

    void SetUp() override {
        bytes.fill(255);
        ASSERT_EQ(uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                       sectors, 3, 8, 255, nullptr),
                  UFF_OK);
        flash.device.info.memory_mapped = true;
        flash.device.info.executable = true;
        const uint32_t state = UFF_PARTITION_STATE | UFF_PARTITION_WRITABLE;
        pages[0] = {&flash.device, 0, 1024, state};
        pages[1] = {&flash.device, 1024, 1024, state};
        pages[2] = {&flash.device, 2048, 1024, UFF_PARTITION_WRITABLE};
        config.layout = &layout;
        config.state = {{&pages[0], &pages[1]}};
        config.strategy = UFF_INSTALL_DIRECT;
        config.max_attempts = 3;
        config.policy.kind = UFF_IMAGE_APP;
        config.policy.boot_version = "1.0.0";
        key.public_key[0] = 4;
        config.policy.keys = &key;
        config.policy.key_count = 1;
        ASSERT_EQ(uff_engine_open(&engine, &config), UFF_OK);
    }
};

TEST_F(ProtocolService, OptionalBoardIdentityIsReadOnlyAndBounded) {
    uff_service_t service{};
    ASSERT_EQ(uff_service_init(&service, &engine, nullptr, nullptr), UFF_OK);
    uff_frame_t req{UFF_CMD_DEVICE_UID, 0, nullptr, 0};
    std::array<uint8_t, UFF_SERVICE_REPLY_MAX> reply{};
    size_t size;
    bool reset;
    uint8_t uid[] = {0xab, 0xcd};
    size_t uid_size = 0;
    auto query = [&]() {
        req.request_id++;
        EXPECT_EQ(uff_service_dispatch_with_uid(&service, &req, reply.data(),
                                                reply.size(), &size, &reset,
                                                uid, uid_size),
                  UFF_OK);
        uff_frame_t result{};
        EXPECT_EQ(uff_frame_decode(reply.data(), size, &result), UFF_OK);
        EXPECT_FALSE(reset);
        return result;
    };
    EXPECT_EQ(static_cast<int8_t>(query().body[0]), UFF_ERR_UNSUPPORTED);
    uid_size = 2;
    auto response = query();
    ASSERT_EQ(response.body_size, 6u);
    EXPECT_EQ(response.body[4], 0xab);
    EXPECT_EQ(response.body[5], 0xcd);
    uid_size = UFF_DEVICE_UID_MAX + 1;
    EXPECT_EQ(static_cast<int8_t>(query().body[0]), UFF_ERR_UNSUPPORTED);
}

TEST_F(ProtocolService, GattRequiresSubscriptionAndFragmentsAtNegotiatedMtu) {
    uff_service_t service{};
    ASSERT_EQ(uff_service_init(&service, &engine, nullptr, nullptr), UFF_OK);
    uff_gatt_t link{};
    EXPECT_EQ(uff_gatt_open(&link, &service, 23, false), UFF_ERR_ACCESS);
    EXPECT_EQ(uff_gatt_open(&link, &service, 22, true), UFF_ERR_RANGE);
    ASSERT_EQ(uff_gatt_open(&link, &service, 23, true), UFF_OK);
    uff_frame_t request{UFF_CMD_STATUS, 91, nullptr, 0};
    uint8_t wire[32];
    size_t n;
    ASSERT_EQ(uff_frame_encode(&request, wire, sizeof(wire), &n), UFF_OK);
    std::vector<uint8_t> reply;
    auto notify = [](void* context, const uint8_t* data, size_t size) {
        EXPECT_LE(size, 20u);
        auto* received = static_cast<std::vector<uint8_t>*>(context);
        received->insert(received->end(), data, data + size);
        return UFF_OK;
    };
    bool reset;
    ASSERT_EQ(uff_gatt_write(&link, wire, 8, notify, &reply, &reset), UFF_OK);
    EXPECT_TRUE(reply.empty());
    uff_gatt_close(&link);
    EXPECT_EQ(uff_gatt_write(&link, wire, 8, notify, &reply, &reset),
              UFF_ERR_ACCESS);
    ASSERT_EQ(uff_gatt_open(&link, &service, 23, true), UFF_OK);
    ASSERT_EQ(uff_gatt_write(&link, wire + 8, n - 8, notify, &reply, &reset),
              UFF_OK);
    EXPECT_TRUE(reply.empty());
    ASSERT_EQ(uff_gatt_write(&link, wire, n, notify, &reply, &reset), UFF_OK);
    EXPECT_FALSE(reset);
    uff_frame_t response{};
    ASSERT_EQ(uff_frame_decode(reply.data(), reply.size(), &response), UFF_OK);
    EXPECT_EQ(response.request_id, 91u);
    EXPECT_EQ(response.body_size, 120u);
    EXPECT_EQ(response.body[4], UFF_PHASE_IDLE);
    EXPECT_EQ(uff_gatt_write(&link, wire, 21, notify, &reply, &reset),
              UFF_ERR_RANGE);
    uff_gatt_close(&link);
}

TEST_F(ProtocolService, ResetIsGatedByAuthorizationAndPersistentTrialDebit) {
    engine.status.transaction_id = 5;
    engine.status.phase = UFF_PHASE_TRIAL;
    uff_service_t service{};
    MockFunction<bool(uff_command_t, uint64_t)> gate;
    ASSERT_EQ(uff_service_init(&service, &engine, authorize, &gate), UFF_OK);
    uint8_t transaction[8] = {5};
    uff_frame_t req{UFF_CMD_REBOOT, 1, transaction, sizeof(transaction)};
    std::array<uint8_t, UFF_SERVICE_REPLY_MAX> reply{};
    bool reset;
    size_t size;
    auto call = [&]() {
        EXPECT_EQ(uff_service_dispatch(&service, &req, reply.data(),
                                       reply.size(), &size, &reset),
                  UFF_OK);
        uff_frame_t f{};
        EXPECT_EQ(uff_frame_decode(reply.data(), size, &f), UFF_OK);
        EXPECT_EQ(f.command, UFF_CMD_REBOOT | UFF_WIRE_RESPONSE);
        return static_cast<int8_t>(f.body[0]);
    };
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 5)).WillOnce(Return(false));
    EXPECT_EQ(call(), UFF_ERR_ACCESS);
    EXPECT_FALSE(reset);
    req.request_id++;
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 5)).WillOnce(Return(true));
    EXPECT_EQ(call(), UFF_OK);
    EXPECT_TRUE(reset);
    // The maintenance latch can change before the initial ACK drained.
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 5)).WillOnce(Return(false));
    EXPECT_EQ(call(), UFF_ERR_ACCESS);
    EXPECT_FALSE(reset);
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 5)).WillOnce(Return(true));
    EXPECT_EQ(call(), UFF_OK);
    EXPECT_TRUE(reset);
    // A fresh service instance represents the reset after the recorded debit.
    engine.status.attempts = 1;
    ASSERT_EQ(uff_service_init(&service, &engine, authorize, &gate), UFF_OK);
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 5)).WillOnce(Return(true));
    EXPECT_EQ(call(), UFF_OK);
    EXPECT_FALSE(reset);
    transaction[0]++;
    EXPECT_EQ(call(), UFF_ERR_CONFLICT);
    EXPECT_FALSE(reset);
    req.request_id++;
    EXPECT_CALL(gate, Call(UFF_CMD_REBOOT, 6)).WillOnce(Return(true));
    EXPECT_EQ(call(), UFF_ERR_CONFLICT);
    EXPECT_FALSE(reset);
}
}  // namespace
