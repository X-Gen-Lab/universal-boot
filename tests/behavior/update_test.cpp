/**
 * \file            update_test.cpp
 * \brief           Reboot and transaction admission contracts.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "reference.h"
#include "uff/app.h"
#include "update_vectors.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <random>
#include <set>
#include <vector>

extern "C" {
#include "../../src/update/internal.h"
}

namespace {
class Update : public ::testing::Test {
  protected:
    std::array<uint8_t, 7168> bytes{};
    const std::array<uint32_t, 9> sectors{1024, 1024, 256,  768, 256,
                                          768,  1024, 1024, 1024};
    uff_flash_model_t flash{};
    std::array<uff_partition_t, 5> part{};
    std::array<const uff_partition_t*, 5> members{};
    std::array<uff_slot_t, 3> roles{};
    uff_layout_t layout{};
    uff_engine_config_t cfg{};
    uff_engine_t engine{};
    uff_image_key_t key{};

    std::vector<uint8_t> image(unsigned variant,
                               const uint8_t* envelope = nullptr) {
        if (envelope == nullptr) {
            envelope = variant == 1 ? kOld : kNew;
        }
        std::vector<uint8_t> data(envelope, envelope + sizeof kOld);
        for (unsigned i = 0; i < 303 + 83 * variant; ++i) {
            data.push_back(static_cast<uint8_t>((i + variant * 63) % 251));
        }
        return data;
    }

    void open(uff_strategy_t strategy) {
        cfg.strategy = strategy;
        ASSERT_EQ(uff_engine_open(&engine, &cfg), UFF_OK);
    }

    void factory() {
        auto data = image(1);
        const auto& media = part[2].device->info;
        data.resize((data.size() + media.program_unit - 1) /
                        media.program_unit * media.program_unit,
                    media.erased_value);
        ASSERT_EQ(uff_partition_program(&part[2], 0, data.data(), data.size()),
                  UFF_OK);
        ASSERT_EQ(uff_partition_sync(&part[2]), UFF_OK);
        ASSERT_EQ(uff_boot_enroll_factory(&engine, 1), UFF_OK);
        uff_boot_target_t run{};
        ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
        ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_OK);
        ASSERT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
    }

    void receive(const std::vector<uint8_t>& data, uint64_t id) {
        ASSERT_EQ(uff_update_begin(&engine, id, data.data(), sizeof kOld),
                  UFF_OK);
        ASSERT_EQ(uff_update_write(&engine, id, 0, data.data(), data.size()),
                  UFF_OK);
        ASSERT_EQ(uff_update_end(&engine, id), UFF_OK);
    }

    void settle() {
        uff_status_t r;
        unsigned steps = 0;
        do {
            r = uff_engine_step(&engine);
            ASSERT_LE(++steps, 16u);
        } while (r == UFF_ERR_AGAIN);
        ASSERT_EQ(r, UFF_OK);
    }

    void SetUp() override {
        bytes.fill(0xff);
        ASSERT_EQ(uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                       sectors.data(), sectors.size(), 8, 0xff,
                                       nullptr),
                  UFF_OK);
        const auto state = UFF_PARTITION_STATE | UFF_PARTITION_WRITABLE;
        part = {{{&flash.device, 0, 1024, static_cast<uint32_t>(state)},
                 {&flash.device, 1024, 1024, static_cast<uint32_t>(state)},
                 {&flash.device, 2048, 1024, UFF_PARTITION_WRITABLE},
                 {&flash.device, 3072, 1024, UFF_PARTITION_WRITABLE},
                 {&flash.device, 4096, 1024, UFF_PARTITION_WRITABLE}}};
        for (size_t i = 0; i < part.size(); ++i) {
            members[i] = &part[i];
        }
        roles = {{{UFF_SLOT_PRIMARY, &part[2]},
                  {UFF_SLOT_SECONDARY, &part[3]},
                  {UFF_SLOT_SCRATCH, &part[4]}}};
        layout = {members.data(), members.size(), roles.data(), roles.size()};
        flash.device.info.memory_mapped = true;
        flash.device.info.executable = true;
        cfg.layout = &layout;
        cfg.state = {{&part[0], &part[1]}};
        cfg.max_attempts = 2;
        cfg.policy = {};
        cfg.policy.boot_version = "1.0.0";
        cfg.policy.kind = UFF_IMAGE_APP;
        cfg.policy.allow_relocatable = true;
        cfg.policy.vendor_id = 7;
        cfg.policy.product_id = 9;
        cfg.policy.component_id = 2;
        cfg.policy.keys = &key;
        cfg.policy.key_count = 1;
        key.key_id = 19;
        std::copy_n(kUpdateKey, sizeof kUpdateKey, key.public_key);
        cfg.slot_base[0] = 0x08010000;
        cfg.slot_base[1] = 0x08020000;
    }
};

TEST_F(Update, ErasedJournalHasNoBootableOrConfirmedImage) {
    ASSERT_EQ(uff_engine_open(&engine, &cfg), UFF_OK);
    uff_boot_target_t target{};
    EXPECT_EQ(uff_boot_select(&engine, &target), UFF_ERR_NOT_FOUND);
    EXPECT_FALSE(engine.status.has_confirmed);
    EXPECT_EQ(flash.programmed_bytes, 0u);
}
TEST_F(Update, DamagedJournalCannotBeTreatedAsFactoryErased) {
    bytes[3] = 0;
    EXPECT_EQ(uff_engine_open(&engine, &cfg), UFF_ERR_FORMAT);
    EXPECT_FALSE(engine.open);
    EXPECT_EQ(flash.programmed_bytes, 0u);
}
TEST_F(Update, ValidJournalChecksumCannotCommitAnIncompleteReadyState) {
    open(UFF_INSTALL_COPY);
    ASSERT_EQ(uff_update_begin(&engine, 1, kNew, sizeof kNew), UFF_OK);
    std::array<uint8_t, UFF_STATE_MAX_PAYLOAD> record{};
    size_t length = 0;
    uint64_t seq = 0;
    ASSERT_EQ(
        uff_state_load(&cfg.state, record.data(), record.size(), &length, &seq),
        UFF_OK);
    constexpr size_t utx1_phase = 84;
    ASSERT_GT(length, utx1_phase);
    ASSERT_EQ(record[utx1_phase], UFF_PHASE_DOWNLOADING);
    record[utx1_phase] = UFF_PHASE_READY;
    ASSERT_EQ(uff_state_store(&cfg.state, record.data(), length), UFF_OK);

    const auto before = bytes;
    const auto fences = flash.sync_count;
    EXPECT_EQ(uff_engine_open(&engine, &cfg), UFF_ERR_FORMAT);
    EXPECT_FALSE(engine.open);
    EXPECT_EQ(uff_engine_step(&engine), UFF_ERR_STATE);
    EXPECT_EQ(bytes, before);
    EXPECT_EQ(flash.sync_count, fences);
}

TEST_F(Update, InconsistentReceiveProgressIsRejectedBeforeEraseOrCheckpoint) {
    open(UFF_INSTALL_DIRECT);
    auto data = image(2);
    ASSERT_EQ(uff_update_begin(&engine, 1, kNew, sizeof kNew), UFF_OK);
    const auto before = bytes;
    const auto erases = flash.erased_bytes;
    const auto writes = flash.programmed_bytes;
    engine.status.install_offset = 1;  // Model a damaged RAM mirror.
    EXPECT_NE(uff_update_write(&engine, 1, 0, data.data(), data.size()),
              UFF_OK);
    EXPECT_FALSE(engine.open);
    EXPECT_EQ(flash.erased_bytes, erases);
    EXPECT_EQ(flash.programmed_bytes, writes);
    EXPECT_EQ(bytes, before);
    open(UFF_INSTALL_DIRECT);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_DOWNLOADING);
    EXPECT_EQ(engine.status.durable_offset, 0u);
}

TEST_F(Update, InvalidProposedCheckpointKeepsThePreviousCommittedState) {
    open(UFF_INSTALL_DIRECT);
    ASSERT_EQ(uff_update_begin(&engine, 1, kNew, sizeof kNew), UFF_OK);
    engine.status.durable_offset = engine.status.received_offset = 1;
    const auto before = bytes;
    const auto fences = flash.sync_count;
    EXPECT_EQ(uff_update_abort(&engine, 1), UFF_ERR_FORMAT);
    EXPECT_FALSE(engine.open);
    EXPECT_EQ(bytes, before);
    EXPECT_EQ(flash.sync_count, fences);
    open(UFF_INSTALL_DIRECT);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_DOWNLOADING);
    EXPECT_EQ(engine.status.durable_offset, 0u);
    engine.status.total_size = UFF_IMAGE_MIN_ENVELOPE;
    EXPECT_EQ(uff_update_abort(&engine, 1), UFF_ERR_FORMAT);
    EXPECT_EQ(bytes, before);
}

TEST_F(Update, ReadyImageMustMatchTheImmutableFactsOfItsTransaction) {
    open(UFF_INSTALL_COPY);
    factory();
    receive(image(2), 2);
    const auto before = bytes;
    --engine.status.total_size;
    engine.status.durable_offset = engine.status.received_offset =
        engine.status.total_size;
    EXPECT_EQ(uff_update_activate(&engine, 2), UFF_ERR_FORMAT);
    EXPECT_EQ(bytes, before);
    open(UFF_INSTALL_COPY);
    ++engine.candidate_counter;
    EXPECT_EQ(uff_update_activate(&engine, 2), UFF_ERR_FORMAT);
    EXPECT_EQ(bytes, before);
    open(UFF_INSTALL_COPY);
    EXPECT_EQ(uff_update_activate(&engine, 2), UFF_OK);
}

TEST_F(Update, FactoryImageCanExceedTheCopyStagingCapacity) {
    part[3].size = sectors[4];
    open(UFF_INSTALL_COPY);
    factory();
    open(UFF_INSTALL_COPY);
    EXPECT_GT(engine.status.total_size, part[3].size);
    uff_boot_target_t running{};
    EXPECT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    EXPECT_FALSE(running.trial);
}

TEST_F(Update, XipImageCanFillItsLargerSecondaryExecutionSlot) {
    auto geometry = sectors;
    geometry[2] = 640;
    geometry[3] = 384;
    ASSERT_EQ(uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                   geometry.data(), geometry.size(), 8, 0xff,
                                   nullptr),
              UFF_OK);
    flash.device.info.memory_mapped = flash.device.info.executable = true;
    part[2].size = geometry[2];
    open(UFF_INSTALL_XIP);
    factory();
    auto next = image(2);
    ASSERT_GT(next.size(), part[2].size);
    receive(next, 2);
    open(UFF_INSTALL_XIP);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    uff_boot_target_t running{};
    ASSERT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    EXPECT_EQ(running.slot, UFF_SLOT_SECONDARY);
    ASSERT_EQ(uff_boot_confirm(&engine, &running), UFF_OK);
    open(UFF_INSTALL_XIP);
    EXPECT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    EXPECT_FALSE(running.trial);
}

TEST_F(Update, PreviousTrialDebitsSurviveASmallerProductRetryBudget) {
    open(UFF_INSTALL_XIP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    uff_boot_target_t running{};
    ASSERT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    ASSERT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    cfg.max_attempts = 1;
    open(UFF_INSTALL_XIP);
    ASSERT_EQ(uff_boot_select(&engine, &running), UFF_ERR_AGAIN);
    ASSERT_EQ(uff_boot_select(&engine, &running), UFF_OK);
    EXPECT_FALSE(running.trial);
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_ROLLED_BACK);
}

TEST_F(Update, FailedSwapCanRetainItsFirstScratchStepInATerminalSnapshot) {
    open(UFF_INSTALL_SWAP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    ASSERT_EQ(uff_engine_step(&engine), UFF_ERR_AGAIN);
    ASSERT_EQ(engine.swap_step, 1u);
    ASSERT_EQ(uff_flash_model_corrupt(&flash, part[3].offset + sizeof kNew, 1),
              UFF_OK);
    open(UFF_INSTALL_SWAP);
    settle();
    ASSERT_EQ(engine.status.last_result, UFF_RESULT_FAILED);
    open(UFF_INSTALL_SWAP);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_IDLE);
    uff_boot_target_t old{};
    ASSERT_EQ(uff_boot_select(&engine, &old), UFF_OK);
    EXPECT_STREQ(old.image.version, "1.1.0");
}

TEST_F(Update, UncertainFinalReadCanRetryTheSameSwapWithoutAnotherErase) {
    using Entry = ::testing::MockFunction<uff_status_t()>;
    open(UFF_INSTALL_SWAP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    while (engine.status.install_offset < part[2].size) {
        ASSERT_EQ(uff_engine_step(&engine), UFF_ERR_AGAIN);
    }
    EXPECT_GT(engine.status.install_offset, engine.status.total_size);
    Entry entry;
    cfg.entry_context = &entry;
    cfg.validate_entry = [](void* ctx, const uff_partition_t*,
                            const uff_image_t*) {
        return static_cast<Entry*>(ctx)->Call();
    };
    open(UFF_INSTALL_SWAP);
    EXPECT_CALL(entry, Call()).WillOnce(::testing::Return(UFF_ERR_IO));
    const auto before = bytes;
    EXPECT_EQ(uff_engine_step(&engine), UFF_ERR_IO);
    EXPECT_EQ(engine.status.confirmed_slot, UFF_SLOT_PRIMARY);
    EXPECT_EQ(bytes, before);
    EXPECT_CALL(entry, Call())
        .WillOnce(::testing::Return(UFF_ERR_COMPAT))
        .WillOnce(::testing::Return(UFF_ERR_IO));
    EXPECT_EQ(uff_engine_step(&engine), UFF_ERR_IO);
    EXPECT_EQ(engine.status.confirmed_slot, UFF_SLOT_PRIMARY);
    EXPECT_EQ(bytes, before);
    EXPECT_CALL(entry, Call()).WillOnce(::testing::Return(UFF_OK));
    EXPECT_EQ(uff_engine_step(&engine), UFF_OK);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_TRIAL);
    EXPECT_EQ(engine.status.confirmed_slot, UFF_SLOT_SECONDARY);
}

TEST_F(Update, InvalidEnvelopeCannotEraseOrInitializeAnApplication) {
    const auto product = cfg.policy.product_id;
    cfg.policy.product_id = product + 1;
    open(UFF_INSTALL_DIRECT);
    EXPECT_EQ(uff_update_begin(&engine, 1, kNew, sizeof kNew), UFF_ERR_COMPAT);
    cfg.policy.product_id = product;
    ASSERT_EQ(uff_engine_open(&engine, &cfg), UFF_OK);
    uint8_t invalid[UFF_IMAGE_FIXED_HEADER]{};
    EXPECT_NE(uff_update_begin(&engine, 1, invalid, sizeof invalid), UFF_OK);
    std::vector<uint8_t> damaged(std::begin(kNew), std::end(kNew));
    damaged.back() ^= 1;
    EXPECT_EQ(uff_update_begin(&engine, 1, damaged.data(), damaged.size()),
              UFF_ERR_AUTH);
    EXPECT_EQ(flash.erased_bytes, 0u);
    EXPECT_EQ(flash.programmed_bytes, 0u);
    EXPECT_EQ(flash.sync_count, 0u);
}
TEST_F(Update, ReceiveCheckpointsAreIndependentOfPacketAndProgramSizes) {
    open(UFF_INSTALL_COPY);
    factory();
    auto data = image(2);
    ASSERT_EQ(uff_update_begin(&engine, 2, data.data(), sizeof kNew), UFF_OK);
    ASSERT_EQ(uff_update_write(&engine, 2, 0, data.data(), 19), UFF_OK);
    EXPECT_EQ(engine.status.durable_offset, 0u);
    EXPECT_EQ(uff_update_write(&engine, 2, 0, data.data(), 19), UFF_OK);
    EXPECT_EQ(uff_update_write(&engine, 2, 18, data.data(), 2),
              UFF_ERR_CONFLICT);
    EXPECT_EQ(uff_update_write(&engine, 2, 21, data.data(), 1),
              UFF_ERR_CONFLICT);
    EXPECT_EQ(uff_update_write(&engine, 1, 19, data.data(), 1),
              UFF_ERR_CONFLICT);
    ASSERT_EQ(uff_update_write(&engine, 2, 19, data.data() + 19, 250), UFF_OK);
    EXPECT_EQ(engine.status.durable_offset, 256u);
    EXPECT_EQ(engine.status.received_offset, 269u);
    open(UFF_INSTALL_COPY);
    EXPECT_EQ(engine.status.received_offset, 256u);
    EXPECT_EQ(uff_update_end(&engine, 2), UFF_ERR_STATE);
    auto bad = data;
    bad[8] ^= 1;
    EXPECT_EQ(uff_update_write(&engine, 2, 0, bad.data(), 16),
              UFF_ERR_CONFLICT);
    ASSERT_EQ(
        uff_update_write(&engine, 2, 256, data.data() + 256, data.size() - 256),
        UFF_OK);
    ASSERT_EQ(uff_update_end(&engine, 2), UFF_OK);
    EXPECT_NE(engine.status.last_result, UFF_RESULT_CONFIRMED);
    uff_boot_target_t old{};
    ASSERT_EQ(uff_boot_select(&engine, &old), UFF_OK);
    EXPECT_STREQ(old.image.version, "1.1.0");
    EXPECT_FALSE(old.trial);
}

TEST_F(Update, FullAuthenticationRejectsDifferentSignedImageAfterBegin) {
    open(UFF_INSTALL_DIRECT);
    const auto first = image(1);
    auto next = image(2);
    ASSERT_EQ(uff_update_begin(&engine, 1, next.data(), sizeof kNew), UFF_OK);
    std::copy(first.begin(), first.end(), next.begin());
    ASSERT_EQ(uff_update_write(&engine, 1, 0, next.data(), next.size()),
              UFF_OK);
    EXPECT_EQ(uff_update_end(&engine, 1), UFF_ERR_AUTH);
    uff_boot_target_t out{};
    EXPECT_NE(uff_boot_select(&engine, &out), UFF_OK);
    ASSERT_EQ(uff_update_abort(&engine, 1), UFF_OK);
    EXPECT_EQ(uff_update_abort(&engine, 1), UFF_OK);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_RECOVERY);
}

TEST_F(Update, RequiresSignedXipAddressForInactiveSlot) {
    open(UFF_INSTALL_XIP);
    factory();
    auto fixed_a = image(2, kFixedA);
    auto before = bytes;
    EXPECT_EQ(uff_update_begin(&engine, 2, fixed_a.data(), sizeof kFixedA),
              UFF_ERR_COMPAT);
    EXPECT_EQ(bytes, before);
    cfg.slot_base[1] = cfg.slot_base[0];
    EXPECT_EQ(uff_engine_open(&engine, &cfg), UFF_ERR_LAYOUT);
}

TEST_F(Update, AppStagedImageIsRecheckedAtActivationAndEachBoot) {
    open(UFF_INSTALL_XIP);
    factory();
    auto next = image(2);
    auto slot = bytes.begin() + part[3].offset;
    std::copy(next.begin(), next.end(), slot);
    EXPECT_EQ(uff_update_set_pending(&engine, 2, UFF_SLOT_PRIMARY),
              UFF_ERR_ACCESS);
    ASSERT_EQ(uff_update_set_pending(&engine, 2, UFF_SLOT_SECONDARY), UFF_OK);
    slot[sizeof kNew] ^= 2;
    EXPECT_EQ(uff_update_activate(&engine, 2), UFF_ERR_AUTH);
    slot[sizeof kNew] ^= 2;
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    slot[sizeof kNew + 1] ^= 4;
    uff_boot_target_t run{};
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AGAIN);
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_FALSE(run.trial);
    EXPECT_STREQ(run.image.version, "1.1.0");
}

class StrategyTest : public Update,
                     public ::testing::WithParamInterface<uff_strategy_t> {};

TEST_P(StrategyTest, TransitionTableRejectsStrategyMismatchesBeforeCommit) {
    const auto strategy = GetParam();
    open(strategy);
    receive(image(2), 1);
    const auto before = bytes;
    const auto erases = flash.erased_bytes;
    const auto writes = flash.programmed_bytes;
    const auto fences = flash.sync_count;

    // Operations assemble the proposed fields before requesting a phase edge.
    // Exercise the commit gate itself in addition to the public lifecycle.
    auto reject = [&](uff_phase_t from, uff_phase_t to) {
        SCOPED_TRACE(::testing::Message() << from << " -> " << to);
        open(strategy);
        engine.status.phase = from;
        EXPECT_EQ(uff_tx_move(&engine, to), UFF_ERR_STATE);
        EXPECT_FALSE(engine.open);
        EXPECT_EQ(bytes, before);
        EXPECT_EQ(flash.erased_bytes, erases);
        EXPECT_EQ(flash.programmed_bytes, writes);
        EXPECT_EQ(flash.sync_count, fences);
    };
    if (strategy == UFF_INSTALL_DIRECT) {
        reject(UFF_PHASE_IDLE, UFF_PHASE_READY);
        reject(UFF_PHASE_RECOVERY, UFF_PHASE_READY);
    }
    if (strategy == UFF_INSTALL_COPY || strategy == UFF_INSTALL_SWAP) {
        reject(UFF_PHASE_READY, UFF_PHASE_TRIAL);
    } else {
        reject(UFF_PHASE_READY, UFF_PHASE_INSTALLING);
        reject(UFF_PHASE_INSTALLING, UFF_PHASE_TRIAL);
    }
    if (strategy != UFF_INSTALL_SWAP) {
        reject(UFF_PHASE_TRIAL, UFF_PHASE_REVERTING);
    }
    reject(UFF_PHASE_CONFIRMING, UFF_PHASE_REVERTING);
}

TEST_P(StrategyTest, SelfTestCommitsOnlyRunningIdentityAndRaisesFloor) {
    open(GetParam());
    factory();
    auto next = image(2);
    receive(next, 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    settle();
    ASSERT_EQ(engine.status.phase, UFF_PHASE_TRIAL);
    EXPECT_EQ(engine.status.security_floor, 1u);
    uff_boot_target_t run{};
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    ASSERT_TRUE(run.trial);
    auto stale = run;
    stale.image.manifest_digest[0] ^= 1;
    EXPECT_EQ(uff_boot_confirm(&engine, &stale), UFF_ERR_CONFLICT);
    --stale.transaction_id;
    EXPECT_EQ(uff_boot_confirm(&engine, &stale), UFF_ERR_CONFLICT);
    ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_OK);
    ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_OK);
    open(GetParam());
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_FALSE(run.trial);
    EXPECT_STREQ(run.image.version, "1.2.0");
    EXPECT_EQ(engine.status.security_floor, 2u);
    EXPECT_EQ(uff_update_begin(&engine, 3, kOld, sizeof kOld),
              UFF_ERR_ROLLBACK);
    auto active = engine.status.confirmed_slot;
    bytes[part[active + 2].offset + sizeof kNew] ^= 0x40;
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AUTH);
}

TEST_P(StrategyTest, DebitPersistsBeforeJumpAndUnconfirmedAttemptsAreBounded) {
    open(GetParam());
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    settle();
    uff_boot_target_t run{};
    for (unsigned attempt = 1; attempt <= 2; ++attempt) {
        open(GetParam());
        ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
        EXPECT_TRUE(run.trial);
        EXPECT_EQ(engine.status.attempts, attempt);
    }
    open(GetParam());
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AGAIN);
    settle();
    if (GetParam() == UFF_INSTALL_XIP || GetParam() == UFF_INSTALL_SWAP) {
        ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
        EXPECT_FALSE(run.trial);
        EXPECT_STREQ(run.image.version, "1.1.0");
        EXPECT_EQ(engine.status.last_result, UFF_RESULT_ROLLED_BACK);
    } else {
        EXPECT_EQ(engine.status.phase, UFF_PHASE_RECOVERY);
        EXPECT_NE(uff_boot_select(&engine, &run), UFF_OK);
        EXPECT_EQ(uff_boot_request_rollback(&engine), UFF_ERR_UNSUPPORTED);
        receive(image(2), 3);
        EXPECT_EQ(engine.status.phase, UFF_PHASE_READY);
    }
}
INSTANTIATE_TEST_SUITE_P(All, StrategyTest,
                         ::testing::Values(UFF_INSTALL_DIRECT, UFF_INSTALL_COPY,
                                           UFF_INSTALL_SWAP, UFF_INSTALL_XIP));

TEST_F(Update,
       PowerLostDuringIrreversibleCounterCommitResumesWithoutDowngrade) {
    struct Counter {
        uint32_t floor = 0;
        bool cut = false;
    } counter;
    uff_floor_t port{};
    port.context = &counter;
    port.read = [](void* ctx, uint32_t* out) {
        *out = static_cast<Counter*>(ctx)->floor;
        return UFF_OK;
    };
    port.advance = [](void* ctx, uint32_t value) {
        auto& c = *static_cast<Counter*>(ctx);
        c.floor = value;
        return c.cut ? UFF_ERR_IO : UFF_OK;
    };
    cfg.floor = &port;
    open(UFF_INSTALL_XIP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    uff_boot_target_t run{};
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    counter.cut = true;
    EXPECT_EQ(uff_boot_confirm(&engine, &run), UFF_ERR_IO);
    EXPECT_EQ(counter.floor, 2u);
    ASSERT_FALSE(engine.open);
    open(UFF_INSTALL_XIP);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_CONFIRMING);
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AGAIN);
    EXPECT_EQ(uff_boot_request_rollback(&engine), UFF_ERR_STATE);
    settle();
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_STREQ(run.image.version, "1.2.0");
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
}

TEST_F(Update, MalformedProductPolicyFailsAtOpen) {
    cfg.policy.boot_version = nullptr;
    EXPECT_NE(uff_engine_open(&engine, &cfg), UFF_OK);
    EXPECT_FALSE(engine.open);
}

TEST_F(Update, UnknownCriticalTrialMetadataRevertsToConfirmedImage) {
    open(UFF_INSTALL_XIP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    bytes[part[3].offset + UFF_IMAGE_FIXED_HEADER] = 0x5e;
    uff_boot_target_t run{};
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AGAIN);
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_STREQ(run.image.version, "1.1.0");
}

TEST_F(Update, ReopenedStagingCopyRechecksSourceBeforeOverwritingPrimary) {
    open(UFF_INSTALL_COPY);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    bytes[part[3].offset + sizeof kNew + 2] ^= 1;
    open(UFF_INSTALL_COPY);
    settle();
    EXPECT_EQ(engine.status.phase, UFF_PHASE_IDLE);
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_FAILED);
    uff_boot_target_t run{};
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_STREQ(run.image.version, "1.1.0");
}
/* Count physical mutations on a successful path. A reset discards the engine
 * and all RAM state, while the selected torn flash prefix survives. */
struct MutationTrace {
    uff_flash_model_t* flash;
    uff_storage_t view{};
    std::vector<uint64_t> lengths;
    bool collecting = false;

    void record(uint64_t size) {
        if (collecting) {
            lengths.push_back(size);
        }
    }

    explicit MutationTrace(uff_flash_model_t* target) : flash(target) {
        static const uff_storage_ops_t ops = {
            [](void* ctx, uint64_t off, void* data, size_t n) {
                auto* t = static_cast<MutationTrace*>(ctx);
                return t->flash->device.ops->read(t->flash, off, data, n);
            },
            [](void* ctx, uint64_t off, const void* data, size_t n) {
                auto* t = static_cast<MutationTrace*>(ctx);
                t->record(n);
                return t->flash->device.ops->program(t->flash, off, data, n);
            },
            [](void* ctx, uint64_t off, uint64_t n) {
                auto* t = static_cast<MutationTrace*>(ctx);
                t->record(n);
                return t->flash->device.ops->erase(t->flash, off, n);
            },
            [](void* ctx) {
                auto* t = static_cast<MutationTrace*>(ctx);
                t->record(1);
                return t->flash->device.ops->sync(t->flash);
            },
            [](void* ctx, uint64_t off, uff_sector_t* sector) {
                auto* t = static_cast<MutationTrace*>(ctx);
                return t->flash->device.ops->sector(t->flash, off, sector);
            }};
        view = {&ops, this, flash->device.info};
    }
};

class UpdatePowerCut : public StrategyTest {
  protected:
    size_t observed_cuts = 0;

    static bool same(const uff_engine_t& e, const uff_engine_t& expected) {
        const auto& a = e.status;
        const auto& b = expected.status;
        return a.phase == b.phase && a.last_result == b.last_result &&
               a.transaction_id == b.transaction_id &&
               a.total_size == b.total_size &&
               a.durable_offset == b.durable_offset &&
               a.install_offset == b.install_offset &&
               a.attempts == b.attempts &&
               a.security_floor == b.security_floor &&
               a.has_confirmed == b.has_confirmed &&
               a.confirmed_slot == b.confirmed_slot &&
               a.download_slot == b.download_slot &&
               e.swap_step == expected.swap_step &&
               std::memcmp(e.confirmed_digest, expected.confirmed_digest,
                           UFF_IMAGE_DIGEST_SIZE) == 0 &&
               std::memcmp(e.candidate_digest, expected.candidate_digest,
                           UFF_IMAGE_DIGEST_SIZE) == 0;
    }

    void cuts(MutationTrace& trace, const char* action,
              const std::function<uff_status_t()>& run) {
        SCOPED_TRACE(action);
        const auto start = bytes;
        open(GetParam());
        trace.collecting = true;
        trace.lengths.clear();
        auto baseline = run();
        trace.collecting = false;
        ASSERT_TRUE(baseline == UFF_OK || baseline == UFF_ERR_AGAIN);
        ASSERT_FALSE(trace.lengths.empty());
        const auto after_bytes = bytes;
        const auto after = engine;
        uint64_t cursor = 0;
        std::set<uint64_t> positions;
        for (auto n : trace.lengths) {
            positions.insert(cursor);
            positions.insert(cursor + n / 2);
            positions.insert(cursor + n - 1);
            cursor += n;
            positions.insert(cursor);
        }
        for (auto position : positions) {
            SCOPED_TRACE(position);
            bytes = start;
            uff_flash_model_reset(&flash);
            open(GetParam());
            uff_flash_model_cut_after(&flash, UFF_FLASH_MUTATION, position);
            auto r = run();
            if (position < cursor) {
                ASSERT_EQ(r, UFF_ERR_IO);
            } else {
                ASSERT_EQ(r, baseline);
            }
            uff_flash_model_reset(&flash);
            open(GetParam());
            if (!same(engine, after)) {
                r = run();
                ASSERT_TRUE(r == UFF_OK || r == UFF_ERR_AGAIN);
                open(GetParam());
            }
            ASSERT_TRUE(same(engine, after));
            /* Journal placement can legitimately differ after a torn record. */
            ASSERT_TRUE(std::equal(bytes.begin() + 2048, bytes.end(),
                                   after_bytes.begin() + 2048));
            ++observed_cuts;
        }
        bytes = after_bytes;
        open(GetParam());
    }
};

TEST_P(UpdatePowerCut, EveryMutationBoundaryAndTornMiddleReachesSameOutcome) {
    MutationTrace trace(&flash);
    for (auto& partition : part) {
        partition.device = &trace.view;
    }
    open(GetParam());
    factory();
    const auto next = image(2);
    cuts(trace, "begin", [&] {
        return uff_update_begin(&engine, 2, next.data(), sizeof kNew);
    });
    cuts(trace, "download", [&] {
        size_t off = static_cast<size_t>(engine.status.received_offset);
        return uff_update_write(&engine, 2, off, next.data() + off,
                                next.size() - off);
    });
    cuts(trace, "verify", [&] { return uff_update_end(&engine, 2); });
    cuts(trace, "activate", [&] { return uff_update_activate(&engine, 2); });
    while (engine.status.phase == UFF_PHASE_INSTALLING) {
        cuts(trace, "install", [&] { return uff_engine_step(&engine); });
        ASSERT_FALSE(HasFatalFailure());
    }
    uff_boot_target_t run{};
    cuts(trace, "trial debit", [&] { return uff_boot_select(&engine, &run); });
    ASSERT_TRUE(run.trial);
    auto before_confirmation = bytes;
    cuts(trace, "confirm", [&] { return uff_boot_confirm(&engine, &run); });
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
    if (GetParam() == UFF_INSTALL_SWAP || GetParam() == UFF_INSTALL_XIP) {
        bytes = before_confirmation;
        open(GetParam());
        cuts(trace, "revert request",
             [&] { return uff_boot_request_rollback(&engine); });
        while (engine.status.phase == UFF_PHASE_REVERTING) {
            cuts(trace, "recover previous slot",
                 [&] { return uff_engine_step(&engine); });
            ASSERT_FALSE(HasFatalFailure());
        }
        ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
        EXPECT_STREQ(run.image.version, "1.1.0");
    }
    EXPECT_GT(observed_cuts, 80u);
    RecordProperty("reboot_positions", std::to_string(observed_cuts));
}

INSTANTIATE_TEST_SUITE_P(PhysicalWriteEraseAndSync, UpdatePowerCut,
                         ::testing::Values(UFF_INSTALL_DIRECT, UFF_INSTALL_COPY,
                                           UFF_INSTALL_SWAP, UFF_INSTALL_XIP));

/* Keep one medium for an entire sequence, including the program-once mask.
 * Only a newly opened engine sees that medium after each interruption. */
class RepeatedPowerLoss : public StrategyTest {
  protected:
    using Action = std::function<uff_status_t()>;
    std::minstd_rand generator;
    std::array<unsigned, UFF_PHASE_RECOVERY + 1> cuts{};
    std::vector<uint8_t> consumed;
    uff_floor_t floor_port{};
    uint32_t protected_floor = 1;
    unsigned counter_advances = 0;
    unsigned counter_ack_losses = 0;
    bool lose_counter_ack = false;

    void start(uint32_t seed) {
        seed += static_cast<unsigned>(GetParam());
        generator.seed(seed);
        RecordProperty("seed", std::to_string(seed));
        consumed.resize(bytes.size() / flash.device.info.program_unit);
        ASSERT_EQ(uff_flash_model_once_per_erase(&flash, consumed.data(),
                                                 consumed.size()),
                  UFF_OK);
        floor_port.context = this;
        floor_port.read = [](void* ctx, uint32_t* value) {
            *value = static_cast<RepeatedPowerLoss*>(ctx)->protected_floor;
            return UFF_OK;
        };
        floor_port.advance = [](void* ctx, uint32_t value) {
            auto& t = *static_cast<RepeatedPowerLoss*>(ctx);
            if (value < t.protected_floor) {
                return UFF_ERR_ROLLBACK;
            }
            if (value > t.protected_floor) {
                ++t.counter_advances;
                t.protected_floor = value;
            }
            if (t.lose_counter_ack) {
                t.lose_counter_ack = false;
                ++t.counter_ack_losses;
                return UFF_ERR_IO;
            }
            return UFF_OK;
        };
        cfg.floor = &floor_port;
        open(GetParam());
        factory();
    }

    void TearDown() override {
        const char* names[] = {"idle",  "download", "ready",   "install",
                               "trial", "revert",   "confirm", "recovery"};
        unsigned total = 0;
        for (size_t i = 0; i < cuts.size(); ++i) {
            RecordProperty(std::string("flash_cuts_") + names[i], cuts[i]);
            total += cuts[i];
        }
        RecordProperty("flash_cuts", total);
        RecordProperty("counter_ack_losses", counter_ack_losses);
        RecordProperty("counter_advances", counter_advances);
        uff_update_status_t status{};
        if (uff_update_status(&engine, &status) == UFF_OK) {
            const char* results[] = {"none", "confirmed", "aborted",
                                     "rolled_back", "failed"};
            RecordProperty("final_phase", names[status.phase]);
            RecordProperty("final_result", results[status.last_result]);
            RecordProperty("final_transaction",
                           std::to_string(status.transaction_id));
            RecordProperty("security_floor", status.security_floor);
        }
    }

    void reopen() {
        uff_flash_model_reset(&flash);
        ASSERT_EQ(uff_engine_open(&engine, &cfg), UFF_OK);
    }

    void cut_before_checkpoint(uff_flash_event_t event, uint64_t permitted,
                               const Action& action) {
        uff_update_status_t before{}, after{};
        ASSERT_EQ(uff_update_status(&engine, &before), UFF_OK);
        SCOPED_TRACE(::testing::Message()
                     << "phase " << before.phase << ", committed "
                     << before.durable_offset << ", installed "
                     << before.install_offset << ", event " << event
                     << " after " << permitted);
        uff_flash_model_cut_after(&flash, event, permitted);
        ASSERT_EQ(action(), UFF_ERR_IO);
        ASSERT_FALSE(flash.powered);
        ++cuts[before.phase];
        ASSERT_NO_FATAL_FAILURE(reopen());
        ASSERT_EQ(uff_update_status(&engine, &after), UFF_OK);
        EXPECT_EQ(after.phase, before.phase);
        EXPECT_EQ(after.transaction_id, before.transaction_id);
        EXPECT_EQ(after.install_offset, before.install_offset);
        EXPECT_EQ(after.durable_offset, before.durable_offset);
        EXPECT_EQ(after.received_offset, after.durable_offset);
        EXPECT_EQ(after.attempts, before.attempts);
        EXPECT_EQ(after.security_floor, before.security_floor);
    }

    void interrupt_twice(const Action& action) {
        ASSERT_NO_FATAL_FAILURE(
            cut_before_checkpoint(UFF_FLASH_ERASE, generator() % 128, action));
        ASSERT_NO_FATAL_FAILURE(
            cut_before_checkpoint(UFF_FLASH_PROGRAM, generator() % 32, action));
    }

    void expect_replay(const Action& action) {
        const auto programmed = flash.programmed_bytes;
        const auto erased = flash.erased_bytes;
        const auto synced = flash.sync_count;
        ASSERT_EQ(action(), UFF_OK);
        EXPECT_EQ(flash.programmed_bytes, programmed);
        EXPECT_EQ(flash.erased_bytes, erased);
        EXPECT_EQ(flash.sync_count, synced);
    }

    void download() {
        const auto data = image(2);
        const auto begin = [&] {
            return uff_update_begin(&engine, 2, data.data(), sizeof kNew);
        };
        ASSERT_NO_FATAL_FAILURE(interrupt_twice(begin));
        ASSERT_EQ(begin(), UFF_OK);
        ASSERT_EQ(engine.status.last_result, UFF_RESULT_NONE);
        const auto* slot = roles[engine.status.download_slot].partition;
        for (size_t off = 0; off < data.size();) {
            uff_sector_t sector{};
            ASSERT_EQ(uff_partition_sector(slot, off, &sector), UFF_OK);
            const size_t count =
                std::min<size_t>(sector.size, data.size() - off);
            const auto write = [&] {
                return uff_update_write(&engine, 2, off, data.data() + off,
                                        count);
            };
            ASSERT_NO_FATAL_FAILURE(interrupt_twice(write));
            /* The lost connection had already received bytes beyond the last
             * durable ACK. Discarding that RAM makes this offset a gap. */
            constexpr size_t fragment = 19;
            ASSERT_LT(fragment, count);
            ASSERT_EQ(
                uff_update_write(&engine, 2, off, data.data() + off, fragment),
                UFF_OK);
            const auto suffix = [&] {
                return uff_update_write(&engine, 2, off + fragment,
                                        data.data() + off + fragment,
                                        count - fragment);
            };
            ASSERT_NO_FATAL_FAILURE(
                cut_before_checkpoint(UFF_FLASH_SYNC, 0, suffix));
            ASSERT_EQ(suffix(), UFF_ERR_CONFLICT);
            ASSERT_EQ(write(), UFF_OK);
            ASSERT_NO_FATAL_FAILURE(reopen());
            ASSERT_EQ(engine.status.durable_offset, off + count);
            ASSERT_NO_FATAL_FAILURE(expect_replay(write));
            off += count;
        }
        const auto end = [&] { return uff_update_end(&engine, 2); };
        ASSERT_NO_FATAL_FAILURE(interrupt_twice(end));
        ASSERT_EQ(end(), UFF_OK);
        ASSERT_NO_FATAL_FAILURE(expect_replay(end));
    }

    void run_steps(uff_phase_t phase) {
        unsigned steps = 0;
        while (engine.status.phase == phase) {
            ASSERT_LT(steps++, 10u);
            uff_boot_target_t run{};
            ASSERT_EQ(uff_boot_select(&engine, &run), UFF_ERR_AGAIN);
            const auto step = [&] { return uff_engine_step(&engine); };
            ASSERT_NO_FATAL_FAILURE(interrupt_twice(step));
            const auto result = step();
            ASSERT_TRUE(result == UFF_OK || result == UFF_ERR_AGAIN);
            ASSERT_NO_FATAL_FAILURE(reopen());
            ASSERT_EQ(protected_floor, 1u);
        }
        if (GetParam() == UFF_INSTALL_SWAP) {
            /* Two nonuniform sectors, three durable substeps each, followed
             * by the authentication and lifecycle commit. */
            EXPECT_EQ(steps, 7u);
        }
    }

    void install() {
        ASSERT_NO_FATAL_FAILURE(download());
        const auto activate = [&] { return uff_update_activate(&engine, 2); };
        ASSERT_NO_FATAL_FAILURE(interrupt_twice(activate));
        ASSERT_EQ(activate(), UFF_OK);
        ASSERT_NO_FATAL_FAILURE(reopen());
        ASSERT_NO_FATAL_FAILURE(expect_replay(activate));
        ASSERT_NO_FATAL_FAILURE(run_steps(UFF_PHASE_INSTALLING));
        ASSERT_EQ(engine.status.phase, UFF_PHASE_TRIAL);
        EXPECT_EQ(engine.status.attempts, 0u);
        EXPECT_EQ(protected_floor, 1u);
    }
};

TEST_P(RepeatedPowerLoss, LostCounterAcknowledgementCompletesExactlyOnce) {
    ASSERT_NO_FATAL_FAILURE(start(24001));
    ASSERT_NO_FATAL_FAILURE(install());
    uff_boot_target_t run{};
    const auto select = [&] { return uff_boot_select(&engine, &run); };
    ASSERT_NO_FATAL_FAILURE(interrupt_twice(select));
    ASSERT_EQ(select(), UFF_OK);
    ASSERT_TRUE(run.trial);
    ASSERT_EQ(engine.status.attempts, 1u);
    lose_counter_ack = true;
    ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_ERR_IO);
    ASSERT_EQ(protected_floor, 2u);
    ASSERT_NO_FATAL_FAILURE(reopen());
    ASSERT_EQ(engine.status.phase, UFF_PHASE_CONFIRMING);
    ASSERT_EQ(engine.status.last_result, UFF_RESULT_NONE);
    uff_boot_target_t other{};
    EXPECT_EQ(uff_boot_select(&engine, &other), UFF_ERR_AGAIN);
    EXPECT_NE(uff_boot_request_rollback(&engine), UFF_OK);
    const auto finish = [&] { return uff_engine_step(&engine); };
    ASSERT_NO_FATAL_FAILURE(interrupt_twice(finish));
    ASSERT_EQ(finish(), UFF_OK);
    ASSERT_NO_FATAL_FAILURE(reopen());
    ASSERT_NO_FATAL_FAILURE(
        expect_replay([&] { return uff_boot_confirm(&engine, &run); }));
    ASSERT_NO_FATAL_FAILURE(
        expect_replay([&] { return uff_update_activate(&engine, 2); }));
    EXPECT_EQ(counter_advances, 1u);
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
    ASSERT_EQ(uff_boot_select(&engine, &other), UFF_OK);
    EXPECT_FALSE(other.trial);
    EXPECT_STREQ(other.image.version, "1.2.0");
    EXPECT_EQ(uff_update_begin(&engine, 3, kOld, sizeof kOld),
              UFF_ERR_ROLLBACK);
}

TEST_P(RepeatedPowerLoss, ExhaustedTrialRevertsOrReinstallsThroughRecovery) {
    ASSERT_NO_FATAL_FAILURE(start(43103));
    ASSERT_NO_FATAL_FAILURE(install());
    uff_boot_target_t run{};
    const auto select = [&] { return uff_boot_select(&engine, &run); };
    for (unsigned attempt = 1; attempt <= cfg.max_attempts; ++attempt) {
        ASSERT_NO_FATAL_FAILURE(interrupt_twice(select));
        ASSERT_EQ(select(), UFF_OK);
        ASSERT_TRUE(run.trial);
        ASSERT_EQ(engine.status.attempts, attempt);
        ASSERT_NO_FATAL_FAILURE(reopen());
        ASSERT_NO_FATAL_FAILURE(
            expect_replay([&] { return uff_update_activate(&engine, 2); }));
        EXPECT_EQ(engine.status.attempts, attempt);
    }
    const auto stale = run;
    ASSERT_NO_FATAL_FAILURE(interrupt_twice(select));
    ASSERT_EQ(select(), UFF_ERR_AGAIN);
    ASSERT_NO_FATAL_FAILURE(reopen());
    EXPECT_EQ(protected_floor, 1u);
    if (GetParam() == UFF_INSTALL_SWAP || GetParam() == UFF_INSTALL_XIP) {
        ASSERT_NO_FATAL_FAILURE(run_steps(UFF_PHASE_REVERTING));
        ASSERT_NO_FATAL_FAILURE(
            expect_replay([&] { return uff_boot_request_rollback(&engine); }));
        ASSERT_EQ(select(), UFF_OK);
        EXPECT_FALSE(run.trial);
        EXPECT_STREQ(run.image.version, "1.1.0");
        EXPECT_EQ(engine.status.last_result, UFF_RESULT_ROLLED_BACK);
        EXPECT_NE(uff_boot_confirm(&engine, &stale), UFF_OK);
        EXPECT_EQ(counter_advances, 0u);
    } else {
        ASSERT_EQ(engine.status.phase, UFF_PHASE_RECOVERY);
        ASSERT_EQ(engine.status.last_result, UFF_RESULT_FAILED);
        ASSERT_EQ(select(), UFF_ERR_STATE);
        ASSERT_NO_FATAL_FAILURE(receive(image(2), 3));
        ASSERT_EQ(uff_update_activate(&engine, 3), UFF_OK);
        ASSERT_NO_FATAL_FAILURE(settle());
        ASSERT_EQ(select(), UFF_OK);
        ASSERT_TRUE(run.trial);
        EXPECT_EQ(uff_boot_confirm(&engine, &stale), UFF_ERR_CONFLICT);
        ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_OK);
        ASSERT_NO_FATAL_FAILURE(reopen());
        ASSERT_EQ(select(), UFF_OK);
        EXPECT_FALSE(run.trial);
        EXPECT_STREQ(run.image.version, "1.2.0");
        EXPECT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
        EXPECT_EQ(counter_advances, 1u);
    }
}

INSTANTIATE_TEST_SUITE_P(StrictNor, RepeatedPowerLoss,
                         ::testing::Values(UFF_INSTALL_DIRECT, UFF_INSTALL_COPY,
                                           UFF_INSTALL_SWAP, UFF_INSTALL_XIP));

TEST_F(Update, FixedBoardEnvelopeAndLayoutRevisionAreCheckedBeforeMutation) {
    cfg.required_envelope_size = 512;
    open(UFF_INSTALL_DIRECT);
    const auto original = bytes;
    EXPECT_EQ(uff_update_begin(&engine, 1, kOld, sizeof kOld), UFF_ERR_COMPAT);
    EXPECT_EQ(bytes, original);
    cfg.required_envelope_size = sizeof kOld;
    open(UFF_INSTALL_DIRECT);
    factory();
    ++cfg.layout_revision;
    EXPECT_EQ(uff_engine_open(&engine, &cfg), UFF_ERR_FORMAT);
}

TEST_F(Update, PortRejectsUnbootableCandidateBeforeDestructiveActivation) {
    struct Gate {
        const uff_partition_t* source = nullptr;
        bool deny = false;
    } gate;
    cfg.entry_context = &gate;
    cfg.validate_entry = [](void* ctx, const uff_partition_t* source,
                            const uff_image_t* image) {
        auto& port = *static_cast<Gate*>(ctx);
        port.source = source;
        return port.deny && image->security_counter == 2 ? UFF_ERR_COMPAT
                                                         : UFF_OK;
    };
    open(UFF_INSTALL_COPY);
    factory();
    receive(image(2), 2);
    gate.deny = true;
    const auto before = bytes;
    EXPECT_EQ(uff_update_activate(&engine, 2), UFF_ERR_COMPAT);
    EXPECT_EQ(gate.source, &part[3]);
    EXPECT_EQ(bytes, before);
    uff_boot_target_t run{};
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_STREQ(run.image.version, "1.1.0");
    EXPECT_EQ(gate.source, &part[2]);
}

TEST_F(Update, FiniteHardwareCounterRefusesUnconfirmableImageBeforeErase) {
    uff_floor_t counter{};
    counter.read = [](void*, uint32_t* value) {
        *value = 0;
        return UFF_OK;
    };
    counter.advance = [](void*, uint32_t) {
        ADD_FAILURE() << "an inadmissible image must not advance the counter";
        return UFF_ERR_CAPACITY;
    };
    counter.bounded = true;
    counter.maximum = 1;
    cfg.floor = &counter;
    open(UFF_INSTALL_DIRECT);
    auto before = bytes;
    EXPECT_EQ(uff_update_begin(&engine, 1, kNew, sizeof kNew),
              UFF_ERR_CAPACITY);
    EXPECT_EQ(bytes, before);
    const auto high = image(2);
    std::copy(high.begin(), high.end(), bytes.begin() + part[2].offset);
    EXPECT_EQ(uff_boot_enroll_factory(&engine, 1), UFF_ERR_CAPACITY);
    EXPECT_EQ(engine.status.transaction_id, 0u);
}

TEST_F(Update, StagedOtaRequiresDurableSourceAndCompletedReplayIsHarmless) {
    open(UFF_INSTALL_XIP);
    factory();
    auto next = image(2);
    ASSERT_EQ(uff_update_begin(&engine, 2, next.data(), sizeof kNew), UFF_OK);
    std::copy(next.begin(), next.end(), bytes.begin() + part[3].offset);
    uff_flash_model_cut_after(&flash, UFF_FLASH_SYNC, 0);
    EXPECT_EQ(uff_update_set_pending(&engine, 2, UFF_SLOT_SECONDARY),
              UFF_ERR_IO);
    uff_flash_model_reset(&flash);
    open(UFF_INSTALL_XIP);
    ASSERT_EQ(uff_update_set_pending(&engine, 2, UFF_SLOT_SECONDARY), UFF_OK);
    ASSERT_EQ(engine.status.phase, UFF_PHASE_READY);
    EXPECT_EQ(engine.status.durable_offset, next.size());
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    uff_boot_target_t run{};
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    ASSERT_EQ(uff_boot_confirm(&engine, &run), UFF_OK);
    const auto before = bytes;
    EXPECT_EQ(uff_update_set_pending(&engine, 2, UFF_SLOT_SECONDARY), UFF_OK);
    EXPECT_EQ(bytes, before);
}
TEST_F(Update, LocalMaintenanceCancelIsDurableAndIdempotent) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    open(UFF_INSTALL_DIRECT);
    uff_boot_target_t run{};
    EXPECT_EQ(uff_boot_select(&engine, &run), UFF_ERR_STATE);
    ASSERT_EQ(uff_app_cancel_update_request(&engine), UFF_OK);
    const auto writes = flash.programmed_bytes;
    open(UFF_INSTALL_DIRECT);
    EXPECT_EQ(uff_app_cancel_update_request(&engine), UFF_OK);
    EXPECT_EQ(flash.programmed_bytes, writes);
    ASSERT_EQ(uff_boot_select(&engine, &run), UFF_OK);
    EXPECT_FALSE(run.trial);
    EXPECT_EQ(run.transaction_id, 1u);
}

TEST_F(Update, MaintenanceCancelLeavesRecoveryAndActiveDirectUntouched) {
    open(UFF_INSTALL_DIRECT);
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    bool admitted = false;
    const auto blank = bytes;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_TRUE(engine.status.recovery_requested);
    EXPECT_EQ(uff_boot_cancel_update_request(&engine), UFF_ERR_NOT_FOUND);
    EXPECT_EQ(bytes, blank);
    ASSERT_EQ(uff_update_begin(&engine, 2, kNew, sizeof kNew), UFF_OK);
    const auto active = bytes;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_EQ(uff_app_cancel_update_request(&engine), UFF_ERR_STATE);
    EXPECT_EQ(bytes, active);
    ASSERT_EQ(uff_update_abort(&engine, 2), UFF_OK);
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    const auto rescue = bytes;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_EQ(uff_app_cancel_update_request(&engine), UFF_ERR_STATE);
    EXPECT_EQ(bytes, rescue);
    EXPECT_TRUE(engine.status.recovery_requested);
}

class BoardMaintenance : public Update {
  protected:
    static BoardMaintenance* running;
    ::testing::StrictMock<::testing::MockFunction<bool()>> button;
    unsigned since_tick = 0, tick_interval = 1;
    unsigned polls = 0, feeds = 0;
    bool timer_active = false;

    void SetUp() override {
        Update::SetUp();
        running = this;
    }
    void TearDown() override {
        running = nullptr;
    }

  public:
    static void start_timer() {
        ASSERT_FALSE(running->timer_active);
        running->timer_active = true;
        running->since_tick = 0;
    }
    static void stop_timer() {
        ASSERT_TRUE(running->timer_active);
        running->timer_active = false;
    }
    static bool tick() {
        EXPECT_TRUE(running->timer_active);
        ++running->polls;
        if (++running->since_tick == running->tick_interval) {
            running->since_tick = 0;
            return true;
        }
        return false;
    }
    static bool physical_button() {
        return running->button.Call();
    }
    static void feed() {
        ++running->feeds;
    }
};

BoardMaintenance* BoardMaintenance::running = nullptr;

TEST_F(BoardMaintenance, NoOperatorReturnsToVerifiedAppWithOneWindow) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    const auto before = flash.programmed_bytes;
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    EXPECT_EQ(flash.programmed_bytes, before);
    open(UFF_INSTALL_DIRECT);
    tick_interval = 3;
    EXPECT_CALL(button, Call())
        .Times(500)
        .WillRepeatedly(::testing::Return(false));
    bool admitted = false;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_EQ(polls, 1500u);
    EXPECT_EQ(feeds, 500u);
    EXPECT_FALSE(timer_active);
    open(UFF_INSTALL_DIRECT);
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_EQ(polls, 1500u);
    uff_boot_target_t target{};
    ASSERT_EQ(uff_boot_select(&engine, &target), UFF_OK);
    EXPECT_FALSE(target.trial);
    EXPECT_STREQ(target.image.version, "1.1.0");
}

TEST_F(BoardMaintenance, DebouncedButtonDuringWindowClaimsOnlyThisBoot) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    EXPECT_CALL(button, Call()).WillOnce([this] {
        // Reconstruct the exact reset outcome while the physical window is
        // open.
        uff_engine_t next_boot{};
        EXPECT_EQ(uff_engine_open(&next_boot, &cfg), UFF_OK);
        EXPECT_FALSE(next_boot.status.recovery_requested);
        uff_boot_target_t old{};
        EXPECT_EQ(uff_boot_select(&next_boot, &old), UFF_OK);
        return true;
    });
    bool admitted = false;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_TRUE(admitted);
    EXPECT_FALSE(timer_active);
    admitted = false;
    open(UFF_INSTALL_DIRECT);
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_EQ(polls, 1u);
}

TEST_F(BoardMaintenance, ButtonHeldAtResetConsumesRequestWithoutWaiting) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    bool admitted = true;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_TRUE(admitted);
    open(UFF_INSTALL_DIRECT);
    admitted = false;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_FALSE(admitted);
    EXPECT_FALSE(engine.status.recovery_requested);
    EXPECT_EQ(polls, 0u);
}

TEST_F(BoardMaintenance, TransientReadAndInterruptedCancelRetryAfterReset) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    bool admitted = false;
    for (auto event : {UFF_FLASH_READ, UFF_FLASH_ERASE}) {
        uff_flash_model_cut_after(&flash, event, 0);
        EXPECT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_ERR_IO);
        EXPECT_FALSE(admitted);
        EXPECT_EQ(polls, 0u);
        uff_flash_model_reset(&flash);
        open(UFF_INSTALL_DIRECT);
        EXPECT_TRUE(engine.status.recovery_requested);
    }
    EXPECT_CALL(button, Call())
        .Times(500)
        .WillRepeatedly(::testing::Return(false));
    const auto before_sync = flash.sync_count;
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    const auto fences = flash.sync_count - before_sync;
    ASSERT_GT(fences, 0u);
    uff_boot_target_t target{};
    EXPECT_EQ(uff_boot_select(&engine, &target), UFF_OK);
    EXPECT_FALSE(target.trial);
    // NOR has already programmed the final marker when its sync reply is lost.
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    uff_flash_model_cut_after(&flash, UFF_FLASH_SYNC, fences - 1);
    EXPECT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_ERR_IO);
    EXPECT_FALSE(engine.open);
    uff_flash_model_reset(&flash);
    open(UFF_INSTALL_DIRECT);
    EXPECT_FALSE(engine.status.recovery_requested);
    ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
    EXPECT_EQ(polls, 500u);
    EXPECT_EQ(uff_boot_select(&engine, &target), UFF_OK);
}

TEST_F(BoardMaintenance,
       UnavailableConfirmedImageRetainsRequestForPhysicalRescue) {
    open(UFF_INSTALL_DIRECT);
    factory();
    ASSERT_EQ(uff_app_request_update(&engine), UFF_OK);
    // Model lost application media, leaving the committed request intact.
    ASSERT_EQ(uff_partition_erase(&part[2], 0, part[2].size), UFF_OK);
    const auto lost = bytes;
    for (bool initial : {false, true}) {
        bool admitted = initial;
        ASSERT_EQ(uff_reference_maintenance(&engine, &admitted), UFF_OK);
        EXPECT_EQ(admitted, initial);
        EXPECT_TRUE(engine.status.recovery_requested);
        EXPECT_EQ(bytes, lost);
        EXPECT_EQ(polls, 0u);
    }
    uff_boot_target_t target{};
    EXPECT_EQ(uff_boot_select(&engine, &target), UFF_ERR_STATE);
}

TEST_F(BoardMaintenance,
       TrialConfirmationRequiresProgressOfTheProductTimebase) {
    open(UFF_INSTALL_SWAP);
    factory();
    receive(image(2), 2);
    ASSERT_EQ(uff_update_activate(&engine, 2), UFF_OK);
    settle();
    uff_boot_target_t target{};
    ASSERT_EQ(uff_boot_select(&engine, &target), UFF_OK);
    ASSERT_TRUE(target.trial);
    const auto floor = engine.status.security_floor;
    const auto trial = bytes;
    uff_mailbox_t handoff{UFF_MAIL_MAGIC, target};
    auto vectors = static_cast<uintptr_t>(target.image.link_address);
    EXPECT_EQ(
        uff_reference_start_app(&engine, &cfg, &handoff, vectors, vectors + 4u),
        UFF_ERR_STATE);
    EXPECT_EQ(polls, 0u);
    tick_interval = 0;
    EXPECT_EQ(
        uff_reference_start_app(&engine, &cfg, &handoff, vectors, vectors),
        UFF_ERR_STATE);
    EXPECT_FALSE(timer_active);
    EXPECT_EQ(bytes, trial);
    open(UFF_INSTALL_SWAP);
    EXPECT_EQ(engine.status.phase, UFF_PHASE_TRIAL);
    EXPECT_EQ(engine.status.security_floor, floor);
    ASSERT_EQ(uff_boot_select(&engine, &target), UFF_OK);
    handoff.target = target;
    tick_interval = 2;
    ASSERT_EQ(
        uff_reference_start_app(&engine, &cfg, &handoff, vectors, vectors),
        UFF_OK);
    EXPECT_FALSE(timer_active);
    EXPECT_EQ(feeds, 0u);
    open(UFF_INSTALL_SWAP);
    EXPECT_EQ(engine.status.last_result, UFF_RESULT_CONFIRMED);
}
}  // namespace

extern "C" void uff_stm32_ticks_start(void) {
    BoardMaintenance::start_timer();
}
extern "C" void uff_stm32_ticks_stop(void) {
    BoardMaintenance::stop_timer();
}
extern "C" bool uff_stm32_tick(void) {
    return BoardMaintenance::tick();
}
extern "C" bool uff_stm32_maintenance(void) {
    return BoardMaintenance::physical_button();
}
extern "C" void uff_stm32_watchdog_feed(void) {
    BoardMaintenance::feed();
}
