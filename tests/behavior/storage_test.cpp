/**
 * \file            storage_test.cpp
 * \brief           Check storage geometry, partition rights and NOR failures.
 * \author          X-Gen-Lab
 */
#include "native/flash_model.h"
#include "uff/storage.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace {

class Storage : public ::testing::Test {
  protected:
    std::array<uint8_t, 128> bytes{};
    const std::array<uint32_t, 4> sectors{16, 16, 32, 64};
    std::array<uint64_t, 4> wear{};
    uff_flash_model_t flash{};
    uff_partition_t boot{}, app{};
    void SetUp() override {
        bytes.fill(0xff);
        ASSERT_EQ(UFF_OK,
                  uff_flash_model_init(&flash, bytes.data(), bytes.size(),
                                       sectors.data(), sectors.size(), 4, 0xff,
                                       wear.data()));
        boot = {&flash.device, 0, 16, UFF_PARTITION_PROTECTED};
        app = {&flash.device, 16, 112, UFF_PARTITION_WRITABLE};
    }
};

TEST_F(Storage, ResolvesAnImmutableSlotAndRejectsProtectedWrites) {
    const uff_partition_t* partitions[]{&app, &boot};
    uff_slot_t slots[]{{UFF_SLOT_PRIMARY, &app}};
    uff_layout_t layout{partitions, 2, slots, 1};
    const uff_partition_t* result = nullptr;
    EXPECT_EQ(UFF_OK, uff_slot_find(&layout, UFF_SLOT_PRIMARY, &result));
    EXPECT_EQ(&app, result);
    EXPECT_EQ(UFF_ERR_NOT_FOUND,
              uff_slot_find(&layout, UFF_SLOT_SECONDARY, &result));
    EXPECT_EQ(nullptr, result);
    EXPECT_EQ(UFF_ERR_ACCESS, uff_partition_erase(&boot, 0, 16));
    EXPECT_EQ(UFF_ERR_ACCESS, uff_partition_program(&boot, 0, bytes.data(), 4));
    EXPECT_EQ(0U, flash.erased_bytes);
    EXPECT_EQ(0U, flash.programmed_bytes);
}

TEST_F(Storage, ValidatesPhysicalSectorBeforeAnyMutation) {
    std::fill(bytes.begin(), bytes.end(), 0);
    uff_sector_t sector{};
    EXPECT_EQ(UFF_OK, uff_partition_sector(&app, 31, &sector));
    EXPECT_EQ(16U, sector.offset);
    EXPECT_EQ(32U, sector.size);
    EXPECT_EQ(UFF_ERR_ALIGNMENT, uff_partition_erase(&app, 0, 32));
    EXPECT_EQ(0U, flash.erased_bytes);
    ASSERT_EQ(UFF_OK, uff_partition_erase(&app, 0, 48));
    EXPECT_THAT(wear, ::testing::ElementsAre(0, 1, 1, 0));
    EXPECT_EQ(0, bytes[15]);
    EXPECT_EQ(0xff, bytes[63]);
    EXPECT_EQ(0, bytes[64]);
}

TEST_F(Storage, RejectsOverflowOverlapsAliasesAndDuplicateRoles) {
    uff_partition_t bad = app;
    bad.offset = UINT64_MAX - 2U;
    const uff_partition_t* parts[]{&boot, &bad};
    EXPECT_EQ(UFF_ERR_RANGE, uff_partitions_validate(parts, 2));
    bad = app;
    bad.flags |= UFF_PARTITION_STATE_APPEND_SAFE;
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_partitions_validate(parts, 2));
    bad = app;
    bad.offset = 0;
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_partitions_validate(parts, 2));
    uff_storage_t alias = flash.device;
    bad = app;
    bad.device = &alias;
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_partitions_validate(parts, 2));
    parts[1] = &app;
    uff_slot_t slots[]{{UFF_SLOT_PRIMARY, &app}, {UFF_SLOT_PRIMARY, &app}};
    uff_layout_t layout{parts, 2, slots, 2};
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_layout_validate(&layout));
    slots[1].role = UFF_SLOT_SECONDARY;
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_layout_validate(&layout));
    EXPECT_EQ(UFF_ERR_RANGE, uff_partition_read(&app, UINT64_MAX, &bad, 1));
    EXPECT_EQ(UFF_ERR_RANGE, uff_partition_erase(&app, 4, UINT64_MAX));
}

TEST_F(Storage, EnforcesNorDirectionAlignmentAndEmptyBounds) {
    const uint8_t word[]{0xf0, 0xff, 0, 1};
    const uint8_t erased[]{0xff, 0xff, 0xff, 0xff};
    EXPECT_EQ(UFF_ERR_ALIGNMENT, uff_partition_program(&app, 1, word, 4));
    EXPECT_EQ(UFF_ERR_ALIGNMENT, uff_partition_program(&app, 0, word, 3));
    EXPECT_EQ(UFF_OK, uff_partition_program(&app, 0, word, 4));
    EXPECT_EQ(UFF_ERR_PROGRAM, uff_partition_program(&app, 0, erased, 4));
    EXPECT_EQ(UFF_OK, uff_partition_read(&app, app.size, nullptr, 0));
    EXPECT_EQ(UFF_OK, uff_partition_erase(&app, app.size, 0));
    EXPECT_EQ(UFF_ERR_RANGE,
              uff_partition_program(&app, app.size + 1, nullptr, 0));
}

TEST_F(Storage, ResetRetainsMediaAndFailedReadFencesPropagate) {
    const uint8_t word[]{1, 2, 3, 4};
    uff_flash_model_cut_after(&flash, UFF_FLASH_PROGRAM, 2);
    EXPECT_EQ(UFF_ERR_IO, uff_partition_program(&app, 0, word, 4));
    EXPECT_EQ(UFF_ERR_IO, uff_partition_sync(&app));
    uff_flash_model_reset(&flash);
    uint8_t result[4]{};
    ASSERT_EQ(UFF_OK, uff_partition_read(&app, 0, result, sizeof(result)));
    EXPECT_THAT(result, ::testing::ElementsAre(1, 2, 0xff, 0xff));
    uff_flash_model_cut_after(&flash, UFF_FLASH_READ, 0);
    EXPECT_EQ(UFF_ERR_IO, uff_partition_read(&app, 0, result, sizeof(result)));
    uff_flash_model_reset(&flash);
    uff_flash_model_cut_after(&flash, UFF_FLASH_SYNC, 0);
    EXPECT_EQ(UFF_ERR_IO, uff_partition_sync(&app));
}

class MediaCalls {
  public:
    MOCK_METHOD(uff_status_t, Sector, (uint64_t, uff_sector_t*));
    MOCK_METHOD(uff_status_t, Erase, (uint64_t, uint64_t));
};

TEST(StorageContract, RejectsBrokenInteriorGeometryBeforeCallingTheErasePort) {
    ::testing::StrictMock<MediaCalls> calls;
    uff_storage_ops_t ops{};
    ops.read = [](void*, uint64_t, void*, size_t) { return UFF_OK; };
    ops.program = [](void*, uint64_t, const void*, size_t) { return UFF_OK; };
    ops.sync = [](void*) { return UFF_OK; };
    ops.sector = [](void* c, uint64_t p, uff_sector_t* out) {
        return static_cast<MediaCalls*>(c)->Sector(p, out);
    };
    ops.erase = [](void* c, uint64_t p, uint64_t n) {
        return static_cast<MediaCalls*>(c)->Erase(p, n);
    };
    uff_storage_t device{&ops, &calls, {96, 4, 0xff, false, false, false}};
    uff_partition_t region{&device, 0, 96, UFF_PARTITION_WRITABLE};
    EXPECT_CALL(calls, Sector(0, ::testing::_))
        .WillOnce(
            ::testing::DoAll(::testing::SetArgPointee<1>(uff_sector_t{0, 32}),
                             ::testing::Return(UFF_OK)));
    EXPECT_CALL(calls, Sector(32, ::testing::_))
        .WillOnce(
            ::testing::DoAll(::testing::SetArgPointee<1>(uff_sector_t{32, 0}),
                             ::testing::Return(UFF_OK)));
    EXPECT_EQ(UFF_ERR_LAYOUT, uff_partition_erase(&region, 0, 96));
}

TEST(StorageContract, PreservesDeviceRelativeAddressesAboveFourGigabytes) {
    uff_storage_ops_t ops{};
    uint64_t captured = 0;
    ops.read = [](void* ctx, uint64_t address, void* out, size_t n) {
        *static_cast<uint64_t*>(ctx) = address;
        std::fill_n(static_cast<uint8_t*>(out), n, 0x55);
        return UFF_OK;
    };
    ops.sector = [](void*, uint64_t address, uff_sector_t* out) {
        *out = {address - address % 256U, 256U};
        return UFF_OK;
    };
    uff_storage_t device{
        &ops, &captured, {UINT64_MAX, 1, 0xff, false, false, false}};
    uff_partition_t area{&device, UINT64_MAX - 1023U, 512,
                         UFF_PARTITION_READ_ONLY};
    const uff_partition_t* map[]{&area};
    ASSERT_EQ(UFF_OK, uff_partitions_validate(map, 1));
    uint8_t byte = 0;
    EXPECT_EQ(UFF_OK, uff_partition_read(&area, 511, &byte, 1));
    EXPECT_EQ(UINT64_MAX - 512U, captured);
    EXPECT_EQ(0x55, byte);
    uff_sector_t sector{};
    EXPECT_EQ(UFF_OK, uff_partition_sector(&area, 511, &sector));
    EXPECT_EQ(256U, sector.offset);
    EXPECT_EQ(UFF_ERR_RANGE, uff_partition_read(&area, 512, &byte, 1));
}

}  // namespace
