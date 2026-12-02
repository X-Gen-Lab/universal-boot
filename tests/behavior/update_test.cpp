/**
 * \file            update_test.cpp
 * \brief           Reboot and transaction admission contracts.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "uff/boot.h"
#include "update_vectors.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <set>
#include <vector>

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
        std::copy(data.begin(), data.end(), bytes.begin() + part[2].offset);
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
TEST_F(Update, InvalidEnvelopeCannotEraseOrInitializeAnApplication) {
    ASSERT_EQ(uff_engine_open(&engine, &cfg), UFF_OK);
    uint8_t invalid[UFF_IMAGE_FIXED_HEADER]{};
    EXPECT_NE(uff_update_begin(&engine, 1, invalid, sizeof invalid), UFF_OK);
    EXPECT_EQ(flash.erased_bytes, 0u);
    EXPECT_EQ(flash.programmed_bytes, 0u);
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
}  // namespace
