/**
 * \file            state_test.cpp
 * \brief           Exhaustive journal interruption and corrupt-media behavior.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "uff/state.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace {

class Journal : public ::testing::Test {
  protected:
    static constexpr size_t kPage = 1152;
    std::array<uint8_t, 2 * kPage> bytes{};
    const std::array<uint32_t, 2> sectors{kPage, kPage};
    std::array<uint64_t, 2> wear{};
    uff_flash_model_t flash{};
    uff_partition_t pages[2]{};
    uff_state_t state{};
    void SetUp() override {
        bytes.fill(0xff);
        ASSERT_EQ(UFF_OK, uff_flash_model_init(&flash, bytes.data(),
                                               bytes.size(), sectors.data(), 2,
                                               8, 0xff, wear.data()));
        for (unsigned i = 0; i < 2; ++i) {
            pages[i] = {&flash.device, i * kPage, kPage,
                        UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE |
                            UFF_PARTITION_STATE_APPEND_SAFE};
            state.pages[i] = &pages[i];
        }
    }
    void Store(uint8_t value) {
        std::array<uint8_t, 40> payload{};
        payload.fill(value);
        ASSERT_EQ(UFF_OK,
                  uff_state_store(&state, payload.data(), payload.size()));
    }
    void CheckValue(uint8_t value, uint64_t expected_sequence) {
        std::array<uint8_t, 40> payload{};
        size_t length{};
        uint64_t seq{};
        ASSERT_EQ(UFF_OK, uff_state_load(&state, payload.data(), payload.size(),
                                         &length, &seq));
        EXPECT_EQ(payload.size(), length);
        EXPECT_EQ(expected_sequence, seq);
        EXPECT_TRUE(std::all_of(payload.begin(), payload.end(),
                                [=](uint8_t b) { return b == value; }));
    }
    uint64_t Events() const {
        return flash.programmed_bytes + flash.erased_bytes + flash.sync_count;
    }
    // Traverse every byte in the NOR mutation stream and both barrier edges.
    void ExerciseAllCuts(uint8_t old, uint8_t next, uint64_t sequence) {
        const auto baseline = bytes;
        std::array<uint8_t, 40> replacement{};
        replacement.fill(next);
        uint64_t before = Events();
        Store(next);
        const uint64_t events = Events() - before;
        ASSERT_GT(events, 1U);
        for (uint64_t cut = 0; cut <= events; ++cut) {
            SCOPED_TRACE(cut);
            bytes = baseline;
            uff_flash_model_reset(&flash);
            uff_flash_model_cut_after(&flash, UFF_FLASH_MUTATION, cut);
            uff_status_t result =
                uff_state_store(&state, replacement.data(), replacement.size());
            EXPECT_EQ(cut == events ? UFF_OK : UFF_ERR_IO, result);
            uff_flash_model_reset(&flash);
            std::array<uint8_t, 40> recovered{};
            uint64_t seq = 0;
            size_t length = 0;
            ASSERT_EQ(UFF_OK, uff_state_load(&state, recovered.data(),
                                             recovered.size(), &length, &seq));
            ASSERT_EQ(recovered.size(), length);
            ASSERT_TRUE(seq == sequence || seq == sequence + 1);
            uint8_t expected = seq == sequence ? old : next;
            ASSERT_TRUE(std::all_of(recovered.begin(), recovered.end(),
                                    [=](uint8_t b) { return b == expected; }));
            Store(next);
            CheckValue(next, sequence + 1);
        }
    }
};

TEST_F(Journal, BlankAndCorruptAndReadErrorsStayDistinct) {
    uint64_t seq{};
    size_t length{};
    uint8_t data{};
    EXPECT_EQ(UFF_ERR_NOT_FOUND,
              uff_state_load(&state, &data, 1, &length, &seq));
    ASSERT_EQ(UFF_OK, uff_flash_model_corrupt(&flash, bytes.size() - 1, 1));
    EXPECT_EQ(UFF_ERR_FORMAT, uff_state_load(&state, &data, 1, &length, &seq));
    EXPECT_EQ(UFF_ERR_FORMAT, uff_state_store(&state, &data, 1));
    uff_flash_model_cut_after(&flash, UFF_FLASH_READ, 0);
    EXPECT_EQ(UFF_ERR_IO, uff_state_load(&state, &data, 1, &length, &seq));
}

TEST_F(Journal, RepeatedCommitIsIdempotentAndLengthIsExplicit) {
    std::array<uint8_t, UFF_STATE_MAX_PAYLOAD> payload{};
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<uint8_t>(i);
    }
    ASSERT_EQ(UFF_OK, uff_state_store(&state, payload.data(), payload.size()));
    uint64_t events = Events();
    EXPECT_EQ(UFF_OK, uff_state_store(&state, payload.data(), payload.size()));
    EXPECT_EQ(events, Events());
    uint8_t tiny{};
    uint64_t seq{};
    size_t length{};
    EXPECT_EQ(UFF_ERR_CAPACITY,
              uff_state_load(&state, &tiny, 1, &length, &seq));
    EXPECT_EQ(payload.size(), length);
    EXPECT_EQ(1U, seq);
    EXPECT_EQ(UFF_ERR_CAPACITY,
              uff_state_store(&state, payload.data(), payload.size() + 1));
    std::array<uint8_t, UFF_STATE_MAX_PAYLOAD> loaded{};
    ASSERT_EQ(UFF_OK, uff_state_load(&state, loaded.data(), loaded.size(),
                                     &length, &seq));
    EXPECT_EQ(payload, loaded);
}

TEST_F(Journal, EveryAppendCutKeepsOneCompleteSnapshotAndRetryConverges) {
    Store(1);
    ExerciseAllCuts(1, 2, 1);
}

TEST_F(Journal, EveryRecyclingCutPreservesTheOtherPageAcrossRepeatedResets) {
    for (uint8_t i = 1; i <= 4; ++i) {
        Store(i);
    }
    ExerciseAllCuts(4, 5, 4);
    EXPECT_GT(wear[0], 0U);
}

TEST_F(Journal, FallsBackWhenBodyOrMarkerIsCorruptAndRefusesAliasedPages) {
    Store(3);
    Store(4);
    auto fourth = std::search_n(bytes.begin(), bytes.end(), 40, 4);
    ASSERT_NE(bytes.end(), fourth);
    *fourth ^= 0x10;
    CheckValue(3, 1);
    state.pages[1] = state.pages[0];
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_state_validate(&state));
}

TEST_F(Journal, RejectsDifferentBytesOnFinalSnapshotRead) {
    std::array<uint8_t, 320> payload{};
    ASSERT_EQ(UFF_OK, uff_state_store(&state, payload.data(), payload.size()));
    auto inconsistent = *flash.device.ops;
    static const auto read_model = inconsistent.read;
    inconsistent.read = [](void* ctx, uint64_t offset, void* out, size_t size) {
        auto result = read_model(ctx, offset, out, size);
        // The scan has validated the on-media CRC in chunks. The separate
        // whole-payload read now returns different data with a success status.
        if (result == UFF_OK && offset == 20 && size == 320) {
            static_cast<uint8_t*>(out)[size - 1] ^= 1;
        }
        return result;
    };
    flash.device.ops = &inconsistent;
    uint64_t generation = 8;
    size_t length = 10;
    EXPECT_EQ(UFF_ERR_IO, uff_state_load(&state, payload.data(), payload.size(),
                                         &length, &generation));
    EXPECT_EQ(length, 0u);
    EXPECT_EQ(generation, 0u);
    EXPECT_EQ(UFF_ERR_CAPACITY,
              uff_state_load(&state, nullptr, 0, &length, &generation));
    EXPECT_EQ(length, payload.size());
    EXPECT_EQ(generation, 1u);
}

TEST_F(Journal, RotationPolicyCanLoadEarlierAppendedSnapshots) {
    Store(1);
    Store(2);
    for (auto& page : pages) {
        page.flags = UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE;
    }
    CheckValue(2, 2);
    Store(3);
    CheckValue(3, 3);
}

TEST_F(Journal, RejectsAnIncompleteEraseAtTheEndOfADefaultPage) {
    for (auto& page : pages) {
        page.flags = UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE;
    }
    Store(1);
    auto incorrect = *flash.device.ops;
    static const auto erase_model = incorrect.erase;
    incorrect.erase = [](void* ctx, uint64_t offset, uint64_t size) {
        auto result = erase_model(ctx, offset, size);
        if (result == UFF_OK) {
            static_cast<uff_flash_model_t*>(ctx)->bytes[offset + size - 1] = 0;
        }
        return result;
    };
    flash.device.ops = &incorrect;
    const auto programmed = flash.programmed_bytes;
    uint8_t next = 2;
    EXPECT_EQ(UFF_ERR_IO, uff_state_store(&state, &next, sizeof(next)));
    EXPECT_EQ(programmed, flash.programmed_bytes);
    CheckValue(1, 1);
}

TEST_F(Journal, APortNotFoundErrorCannotAuthorizeFactoryProvisioning) {
    auto failing_ops = *flash.device.ops;
    failing_ops.read = [](void*, uint64_t, void*, size_t) {
        return UFF_ERR_NOT_FOUND;
    };
    flash.device.ops = &failing_ops;
    uint64_t seq{};
    size_t length{};
    uint8_t data = 9;
    EXPECT_EQ(UFF_ERR_IO, uff_state_load(&state, &data, 1, &length, &seq));
    EXPECT_EQ(UFF_ERR_IO, uff_state_store(&state, &data, 1));
    EXPECT_EQ(0U, flash.programmed_bytes);
}

TEST_F(Journal, AnInterruptedInitialProvisionIsRecoverableOnlyWithAuthority) {
    uint8_t value = 0x31;
    size_t length{};
    uint64_t seq{};
    uff_flash_model_cut_after(&flash, UFF_FLASH_PROGRAM, 1);
    EXPECT_EQ(UFF_ERR_IO, uff_state_store(&state, &value, 1));
    uff_flash_model_reset(&flash);
    EXPECT_EQ(UFF_ERR_FORMAT, uff_state_load(&state, &value, 1, &length, &seq));
    EXPECT_EQ(UFF_ERR_FORMAT, uff_state_store(&state, &value, 1));
    ASSERT_EQ(UFF_OK, uff_partition_erase(state.pages[0], 0, kPage));
    ASSERT_EQ(UFF_OK, uff_partition_sync(state.pages[0]));
    ASSERT_EQ(UFF_OK, uff_state_store(&state, &value, 1));
    ASSERT_EQ(UFF_OK, uff_state_load(&state, &value, 1, &length, &seq));
    EXPECT_EQ(1U, seq);
}

TEST(JournalGeometry, AcceptsNonPowerOfTwoAndLargeUnitsAndZeroErasedMedia) {
    for (uint32_t unit : {3U, 64U, 256U}) {
        SCOPED_TRACE(unit);
        std::array<uint8_t, 2 * 1536> bytes{};
        std::array<uint32_t, 2> sectors{1536, 1536};
        uff_flash_model_t flash{};
        ASSERT_EQ(UFF_OK,
                  uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                       sectors.data(), 2, unit, 0, nullptr));
        uff_partition_t a{&flash.device, 0, 1536,
                          UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE};
        uff_partition_t b{&flash.device, 1536, 1536,
                          UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE};
        uff_state_t state{{&a, &b}};
        const uint8_t data[] = {0xbf, 0xa0, 0x77};
        ASSERT_EQ(UFF_OK, uff_state_store(&state, data, sizeof(data)));
        ASSERT_EQ(UFF_OK, uff_state_store(&state, nullptr, 0));
        size_t length = 4;
        uint64_t seq = 0;
        EXPECT_EQ(UFF_OK, uff_state_load(&state, nullptr, 0, &length, &seq));
        EXPECT_EQ(0U, length);
        EXPECT_EQ(2U, seq);
    }
}

TEST_F(Journal, VerifiesTheBodyBeforePublishingAnUnwrittenSnapshot) {
    Store(7);
    auto faulty_ops = *flash.device.ops;
    faulty_ops.program = [](void*, uint64_t, const void*, size_t) {
        return UFF_OK;
    };
    flash.device.ops = &faulty_ops;
    const uint8_t changed = 8;
    EXPECT_EQ(UFF_ERR_IO, uff_state_store(&state, &changed, 1));
    CheckValue(7, 1);
}

TEST_F(Journal, RejectsEquallyNewCommittedHistories) {
    Store(1);
    const auto first = bytes;
    bytes.fill(0xff);
    Store(2);
    std::copy_n(bytes.begin(), kPage, bytes.begin() + kPage);
    std::copy_n(first.begin(), kPage, bytes.begin());
    std::array<uint8_t, 40> data{};
    uint64_t seq{};
    size_t length{};
    EXPECT_EQ(UFF_ERR_FORMAT,
              uff_state_load(&state, data.data(), data.size(), &length, &seq));
}

TEST_F(Journal, EveryDefaultPageRotationCutKeepsThePriorSnapshot) {
    for (auto& page : pages) {
        page.flags = UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE;
    }
    Store(1);
    Store(2);
    ExerciseAllCuts(2, 3, 2);
}

TEST_F(Journal, ReadsTheWireVectorAndRefusesToWrapTheGeneration) {
    // Independent IEEE CRC32 of UFS1 + LE32(1) + LE64(MAX) + 0xa5.
    const uint8_t wire[] = {'U', 'F', 'S',  '1',  1,    0,    0,
                            0,   255, 255,  255,  255,  255,  255,
                            255, 255, 0x7e, 0x38, 0x85, 0xf8, 0xa5};
    std::copy(std::begin(wire), std::end(wire), bytes.begin());
    std::fill_n(bytes.begin() + 536, 8, 0x5a);
    uint8_t data{};
    uint64_t seq{};
    size_t length{};
    ASSERT_EQ(UFF_OK, uff_state_load(&state, &data, 1, &length, &seq));
    EXPECT_EQ(UINT64_MAX, seq);
    EXPECT_EQ(0xa5, data);
    data = 3;
    EXPECT_EQ(UFF_ERR_CAPACITY, uff_state_store(&state, &data, 1));
    EXPECT_EQ(0U, flash.programmed_bytes);
}

TEST_F(Journal, RecoversWhenAnInterruptedProgramLeavesOnlyInvisibleEccBits) {
    for (auto& page : pages) {
        page.flags = UFF_PARTITION_WRITABLE | UFF_PARTITION_STATE;
    }
    std::array<uint8_t, 2 * kPage / 8> consumed{};
    ASSERT_EQ(UFF_OK, uff_flash_model_once_per_erase(&flash, consumed.data(),
                                                     consumed.size()));
    Store(1);
    const auto baseline = bytes;
    const uint8_t new_value = 2;
    uff_flash_model_cut_after(&flash, UFF_FLASH_PROGRAM, 0);
    ASSERT_EQ(UFF_ERR_IO, uff_state_store(&state, &new_value, 1));
    uff_flash_model_reset(&flash);
    EXPECT_EQ(baseline, bytes);
    ASSERT_EQ(UFF_OK, uff_state_store(&state, &new_value, 1));
    uint8_t read = 0;
    size_t length = 0;
    uint64_t seq = 0;
    EXPECT_EQ(UFF_OK, uff_state_load(&state, &read, 1, &length, &seq));
    EXPECT_EQ(2, read);
    EXPECT_EQ(2U, seq);
}

}  // namespace
