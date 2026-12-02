/**
 * \file            stage0_test.cpp
 * \brief           Protected Stage 1 authorization and recovery contracts.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "stage0_vectors.h"
#include "uff/stage0.h"
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace {
using ::testing::_;
using ::testing::InSequence;
using ::testing::StrictMock;

struct Platform {
    uint32_t floor = 0;
    int caller = -1;
    bool cut_floor = false;
    bool writes = true;
    MOCK_METHOD(void, handoff, (uint64_t), ());
};

const uff_stage0_ops_t ops = {
    [](void* c, uint32_t* out) {
        *out = static_cast<Platform*>(c)->floor;
        return UFF_OK;
    },
    [](void* c, uint32_t value) {
        auto* p = static_cast<Platform*>(c);
        p->floor = std::max(p->floor, value);
        if (p->cut_floor) {
            p->cut_floor = false;
            return UFF_ERR_IO;
        }
        return UFF_OK;
    },
    [](void* c, uint8_t bank) {
        return static_cast<Platform*>(c)->caller == bank ? UFF_OK
                                                         : UFF_ERR_ACCESS;
    },
    [](void*, uint64_t entry, uint64_t end) {
        return end == entry + 65 ? UFF_OK : UFF_ERR_RANGE;
    },
    [](void* c, uint64_t entry) { static_cast<Platform*>(c)->handoff(entry); },
    [](void* c, uint8_t bank) {
        auto* p = static_cast<Platform*>(c);
        return p->writes && p->caller != bank ? UFF_OK : UFF_ERR_ACCESS;
    }};

class Stage0 : public ::testing::Test {
  protected:
    static constexpr size_t sector = 1024;
    static constexpr uint64_t entry_a = 0x08020100, entry_b = 0x08021100;
    std::array<uint8_t, 5 * sector> bytes{};
    std::array<uint32_t, 5> sectors{};
    std::array<uint64_t, 5> wear{};
    uff_flash_model_t flash{};
    uff_partition_t part[5]{};
    uff_image_key_t key{};
    StrictMock<Platform> hardware;
    uff_stage0_t config{};

    void SetUp() override {
        bytes.fill(0xff);
        sectors.fill(sector);
        ASSERT_EQ(UFF_OK,
                  uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                       sectors.data(), sectors.size(), 4, 0xff,
                                       wear.data()));
        flash.device.info.memory_mapped = true;
        flash.device.info.executable = true;
        for (size_t i = 0; i < 5; ++i) {
            const auto flags = i == 2 || i == 3 ? UFF_PARTITION_STATE : 0;
            part[i] = {&flash.device, i * sector, sector,
                       static_cast<uint32_t>(UFF_PARTITION_WRITABLE | flags)};
        }
        key.key_id = 7;
        std::copy(std::begin(kStage0Key), std::end(kStage0Key), key.public_key);
        config = {{{&part[0], entry_a - 256, entry_a},
                   {&part[1], entry_b - 256, entry_b}},
                  {1, 4, 9, 3, 0, "1.0.0", UFF_IMAGE_STAGE1, 0, false, &key, 1},
                  {{&part[2], &part[3]}},
                  2,
                  &ops,
                  &hardware,
                  UINT32_MAX};
        std::memcpy(bytes.data(), kStage1A, sizeof(kStage1A));
        std::memcpy(bytes.data() + 4 * sector, kStage1B, sizeof(kStage1B));
    }
    void enroll() {
        ASSERT_EQ(UFF_OK, uff_stage0_provision(&config, 0));
        ASSERT_EQ(hardware.floor, 2u);
    }
    void trial() {
        ASSERT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
        EXPECT_CALL(hardware, handoff(entry_b));
        ASSERT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    }
};

TEST_F(Stage0, NoImplicitEnrollmentAndEveryHandoffRequiresAuthentication) {
    EXPECT_EQ(UFF_ERR_NOT_FOUND, uff_stage0_boot(&config));
    enroll();
    EXPECT_CALL(hardware, handoff(entry_a));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    bytes[256] ^= 1;
    EXPECT_EQ(UFF_ERR_AUTH, uff_stage0_boot(&config));
}

TEST_F(Stage0, ReplayedOfferNeverRenewsTheTrialBudget) {
    enroll();
    ASSERT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
    InSequence order;
    EXPECT_CALL(hardware, handoff(entry_b)).Times(2);
    EXPECT_CALL(hardware, handoff(entry_a));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    EXPECT_EQ(UFF_OK, uff_stage0_offer(&config, 1));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    EXPECT_EQ(2u, hardware.floor);
}

TEST_F(Stage0, RunningBankIdentityAndAttemptsGuardConfirmation) {
    enroll();
    ASSERT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
    hardware.caller = 1;
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_confirm(&config, 1));
    EXPECT_CALL(hardware, handoff(entry_b));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    hardware.caller = 0;
    EXPECT_EQ(UFF_ERR_ACCESS, uff_stage0_confirm(&config, 1));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_confirm(&config, 0));
    hardware.caller = 1;
    hardware.cut_floor = true;
    EXPECT_EQ(UFF_ERR_IO, uff_stage0_confirm(&config, 1));
    EXPECT_EQ(3u, hardware.floor);
    EXPECT_CALL(hardware, handoff(entry_b));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    EXPECT_EQ(UFF_OK, uff_stage0_confirm(&config, 1));
    EXPECT_EQ(UFF_ERR_ROLLBACK, uff_stage0_offer(&config, 0));
}

TEST_F(Stage0,
       PinnedImageRepairsInterruptedFloorCommitWithoutOpeningDowngrade) {
    enroll();
    trial();
    hardware.caller = 1;
    hardware.cut_floor = true;
    ASSERT_EQ(UFF_ERR_IO, uff_stage0_confirm(&config, 1));
    bytes[sector + 256] ^= 1;
    EXPECT_EQ(UFF_ERR_AUTH, uff_stage0_boot(&config));
    std::memcpy(bytes.data() + 4 * sector, kAnotherB, sizeof(kAnotherB));
    EXPECT_EQ(UFF_ERR_CONFLICT, uff_stage0_install(&config, &part[4]));
    std::memcpy(bytes.data() + 4 * sector, kStage1B, sizeof(kStage1B));
    EXPECT_EQ(UFF_ERR_ACCESS, uff_stage0_install(&config, &part[4]));
    hardware.caller = -1;
    EXPECT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
    EXPECT_CALL(hardware, handoff(entry_b));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
}

TEST_F(Stage0,
       PartialCopyPreservesConfirmedBankAndRetriesFromAuthenticatedSource) {
    enroll();
    uff_flash_model_cut_after(&flash, UFF_FLASH_PROGRAM, 71);
    EXPECT_EQ(UFF_ERR_IO, uff_stage0_install(&config, &part[4]));
    uff_flash_model_reset(&flash);
    EXPECT_CALL(hardware, handoff(entry_a));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
    EXPECT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
    EXPECT_EQ(0, std::memcmp(bytes.data(), kStage1A, sizeof(kStage1A)));
    EXPECT_EQ(0,
              std::memcmp(bytes.data() + sector, kStage1B, sizeof(kStage1B)));
}

TEST_F(Stage0, FloorCapacityIsCheckedBeforeEraseAndPublication) {
    config.max_security_counter = 1;
    EXPECT_EQ(UFF_ERR_RANGE, uff_stage0_provision(&config, 0));
    EXPECT_EQ(UFF_ERR_NOT_FOUND, uff_stage0_boot(&config));
    config.max_security_counter = 2;
    enroll();
    EXPECT_EQ(UFF_ERR_RANGE, uff_stage0_install(&config, &part[4]));
    EXPECT_EQ(0u, wear[1]);
    EXPECT_CALL(hardware, handoff(entry_a));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
}

TEST_F(Stage0, RepeatedStagedInstallDoesNotWearOrRefreshAnIntactTrial) {
    enroll();
    trial();
    auto writes = flash.programmed_bytes;
    auto erases = flash.erased_bytes;
    EXPECT_EQ(UFF_OK, uff_stage0_install(&config, &part[4]));
    EXPECT_EQ(flash.programmed_bytes, writes);
    EXPECT_EQ(flash.erased_bytes, erases);
}

TEST_F(Stage0, StaleDifferentAuthenticInactiveImageCannotSatisfyCopy) {
    enroll();
    std::memcpy(bytes.data() + sector, kAnotherB, sizeof(kAnotherB));
    auto dishonest = *flash.device.ops;
    dishonest.erase = [](void*, uint64_t, uint64_t) { return UFF_OK; };
    dishonest.program = [](void*, uint64_t, const void*, size_t) {
        return UFF_OK;
    };
    flash.device.ops = &dishonest;
    EXPECT_EQ(UFF_ERR_AUTH, uff_stage0_install(&config, &part[4]));
    EXPECT_CALL(hardware, handoff(entry_a));
    EXPECT_EQ(UFF_ERR_STATE, uff_stage0_boot(&config));
}

TEST_F(Stage0, LayoutErrorNeverGrantsFactoryEnrollmentOrErasePrivilege) {
    enroll();
    auto original = flash.device.ops;
    auto broken = *original;
    broken.sector = [](void*, uint64_t, uff_sector_t*) {
        return UFF_ERR_NOT_FOUND;
    };
    flash.device.ops = &broken;
    EXPECT_EQ(UFF_ERR_IO, uff_stage0_provision(&config, 1));
    flash.device.ops = original;
    EXPECT_NE(UFF_OK, uff_stage0_install(&config, &part[0]));
    hardware.writes = false;
    EXPECT_EQ(UFF_ERR_ACCESS, uff_stage0_install(&config, &part[4]));
    EXPECT_EQ(0u, wear[1]);
    key.revoked = true;
    EXPECT_EQ(UFF_ERR_AUTH, uff_stage0_boot(&config));
}
}  // namespace
