/**
 * \file            spi_nor_test.cpp
 * \brief           Verify the flash port through actual SPI command sequences.
 * \author          X-Gen-Lab
 */
#include "uff/spi_nor.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace {
struct Nor {
    std::vector<uint8_t> data = std::vector<uint8_t>(8192, 0xff);
    std::vector<uint32_t> programs;
    uint32_t ticks = 0;
    uint8_t id = 0x17;
    bool write_enabled = false;
    bool busy = false;
    bool suspended = false;
    bool ignore_command = false;
    bool sr2_read_error = false;
    bool protected_media = false;
    unsigned erases = 0;

    static uint32_t time(void* ctx) {
        return static_cast<Nor*>(ctx)->ticks++;
    }
    static uff_status_t spi(void* ctx, const uint8_t* cmd, size_t n,
                            const uint8_t* tx, size_t nt, uint8_t* rx,
                            size_t nr) {
        auto& nor = *static_cast<Nor*>(ctx);
        uint32_t addr = 0;
        if (n == 4) {
            addr = (uint32_t(cmd[1]) << 16) | (uint32_t(cmd[2]) << 8) | cmd[3];
        }
        switch (cmd[0]) {
            case 0x05:
                rx[0] = (nor.busy ? 1 : 0) | (nor.write_enabled ? 2 : 0);
                return UFF_OK;
            case 0x35:
                if (nor.sr2_read_error)
                    return UFF_ERR_IO;
                rx[0] = nor.suspended ? 0x80 : 0;
                return UFF_OK;
            case 0x9f:
                rx[0] = 0xef;
                rx[1] = 0x40;
                rx[2] = nor.id;
                return UFF_OK;
            case 0x06:
                nor.write_enabled = true;
                return UFF_OK;
            case 0x04:
                nor.write_enabled = false;
                return UFF_OK;
            case 0x03:
                if (addr + nr > nor.data.size()) {
                    return UFF_ERR_RANGE;
                }
                std::copy_n(nor.data.begin() + addr, nr, rx);
                return UFF_OK;
            case 0x02:
                if (!nor.write_enabled || nt == 0 ||
                    addr + nt > nor.data.size() ||
                    addr / 256 != (addr + nt - 1) / 256) {
                    return UFF_ERR_IO;
                }
                nor.programs.push_back(addr);
                if (!nor.protected_media) {
                    for (size_t i = 0; i < nt; ++i) {
                        nor.data[addr + i] &= tx[i];
                    }
                }
                nor.write_enabled = false;
                return UFF_OK;
            case 0x20:
                if (nor.ignore_command)
                    return UFF_OK;
                if (!nor.write_enabled || addr % 4096 ||
                    addr + 4096 > nor.data.size()) {
                    return UFF_ERR_IO;
                }
                if (!nor.protected_media) {
                    std::fill_n(nor.data.begin() + addr, 4096, 0xff);
                }
                nor.write_enabled = false;
                ++nor.erases;
                return UFF_OK;
            default:
                return UFF_ERR_IO;
        }
    }
};

TEST(SpiNor, SplitsPagesAndVerifiesEraseOnTheWire) {
    Nor nor;
    uff_spi_bus_t bus{Nor::spi, Nor::time, nullptr, &nor};
    uff_spi_nor_t port{};
    ASSERT_EQ(uff_spi_nor_open(&port, &bus, 20), UFF_OK);
    uff_partition_t slot{&port.device, 0, 8192, UFF_PARTITION_WRITABLE};
    std::array<uint8_t, 26> data{};
    ASSERT_EQ(uff_partition_program(&slot, 250, data.data(), data.size()),
              UFF_OK);
    EXPECT_EQ(nor.programs, (std::vector<uint32_t>{250, 256}));
    uint8_t ones = 0xff;
    EXPECT_EQ(uff_partition_program(&slot, 250, &ones, 1), UFF_ERR_PROGRAM);
    EXPECT_EQ(uff_partition_erase(&slot, 128, 4096), UFF_ERR_ALIGNMENT);
    EXPECT_EQ(nor.erases, 0u);
    EXPECT_EQ(uff_partition_erase(&slot, 0, 4096), UFF_OK);
    EXPECT_EQ(nor.data[250], 0xff);
    EXPECT_EQ(nor.erases, 1u);
}

TEST(SpiNor, RefusesUnknownDeviceBusyDeadlinesAndIgnoredWrites) {
    Nor nor;
    uff_spi_bus_t bus{Nor::spi, Nor::time, nullptr, &nor};
    uff_spi_nor_t port{};
    nor.id = 0x18;
    EXPECT_EQ(uff_spi_nor_open(&port, &bus, 10), UFF_ERR_UNSUPPORTED);
    nor.id = 0x17;
    nor.busy = true;
    nor.ticks = UINT32_MAX - 3;
    EXPECT_EQ(uff_spi_nor_open(&port, &bus, 10), UFF_ERR_IO);
    nor.busy = false;
    ASSERT_EQ(uff_spi_nor_open(&port, &bus, 10), UFF_OK);
    nor.protected_media = true;
    uff_partition_t slot{&port.device, 0, 4096, UFF_PARTITION_WRITABLE};
    const uint8_t zero = 0;
    EXPECT_EQ(uff_partition_program(&slot, 0, &zero, 1), UFF_ERR_PROGRAM);
}
TEST(SpiNor, SuspendedMediaAndAnIgnoredIdenticalEraseCannotReportSuccess) {
    Nor nor;
    uff_spi_bus_t bus{Nor::spi, Nor::time, nullptr, &nor};
    uff_spi_nor_t port{};
    nor.suspended = true;
    EXPECT_EQ(uff_spi_nor_open(&port, &bus, 20), UFF_ERR_STATE);
    nor.suspended = false;
    ASSERT_EQ(uff_spi_nor_open(&port, &bus, 20), UFF_OK);
    uff_partition_t slot{&port.device, 0, 4096, UFF_PARTITION_WRITABLE};
    nor.suspended = true;
    EXPECT_EQ(uff_partition_sync(&slot), UFF_ERR_STATE);
    nor.suspended = false;
    nor.sr2_read_error = true;
    EXPECT_EQ(uff_partition_sync(&slot), UFF_ERR_IO);
    nor.sr2_read_error = false;
    nor.ignore_command = true;
    EXPECT_EQ(uff_partition_erase(&slot, 0, 4096), UFF_ERR_ACCESS);
    EXPECT_FALSE(nor.write_enabled);
}
}  // namespace
