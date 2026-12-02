/**
 * \file            image_test.cpp
 * \brief           Signed-image, policy and flash-read contracts.
 * \author          X-Gen-Lab
 */
#include "image_vector.h"
#include "uff/image.h"
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace {
using ::testing::_;
using ::testing::Invoke;
using ::testing::Return;
using ::testing::StrictMock;

class ImageContract : public ::testing::Test {
  protected:
    uff_image_key_t key{};
    uff_image_policy_t policy{};
    uff_image_t info{};
    void SetUp() override {
        key.key_id = 19;
        std::copy(std::begin(kPublicPoint), std::end(kPublicPoint),
                  key.public_key);
        policy = {7,          9,     2,    4, 42, "1.0.0", UFF_IMAGE_APP,
                  0x080200e0, false, &key, 1};
    }
    uff_status_t check() {
        return uff_image_preflight(&policy, kSignedEnvelope,
                                   sizeof(kSignedEnvelope), &info);
    }
};

TEST_F(ImageContract, IndependentOpenSslVector) {
    ASSERT_EQ(UFF_OK, check());
    EXPECT_EQ(224u, info.envelope_size);
    EXPECT_EQ(381u, info.payload_size);
    EXPECT_STREQ("1.2.3-alpha.2+g123", info.version);
    EXPECT_STREQ("1.0.0-rc.2", info.minimum_boot);
    EXPECT_EQ(42u, info.security_counter);
}

TEST_F(ImageContract, AuthorizationCompatibilityAndSecurityFloor) {
    info.component_id = 111;
    key.revoked = true;
    EXPECT_EQ(UFF_ERR_AUTH, check());
    key.revoked = false;
    key.key_id = 99;
    EXPECT_EQ(UFF_ERR_AUTH, check());
    key.key_id = 19;
    std::array<uff_image_key_t, 2> duplicate{key, key};
    policy.keys = duplicate.data();
    policy.key_count = 2;
    EXPECT_EQ(UFF_ERR_AUTH, check());
    policy.keys = &key;
    policy.key_count = 1;
    policy.security_floor++;
    EXPECT_EQ(UFF_ERR_ROLLBACK, check());
    policy.security_floor--;
    policy.hardware_revision = 0;
    EXPECT_EQ(UFF_ERR_COMPAT, check());
    policy.hardware_revision = 1;
    policy.boot_version = "1.0.0-rc.1";
    EXPECT_EQ(UFF_ERR_COMPAT, check());
    policy.boot_version = "1.0.0-rc.2+other";
    policy.kind = UFF_IMAGE_STAGE1;
    EXPECT_EQ(UFF_ERR_COMPAT, check());
    policy.kind = UFF_IMAGE_APP;
    policy.execution_address++;
    EXPECT_EQ(UFF_ERR_COMPAT, check());
    EXPECT_EQ(111u, info.component_id);
}

TEST_F(ImageContract, RejectsTamperedAndTruncatedEnvelope) {
    std::array<uint8_t, sizeof(kSignedEnvelope)> envelope{};
    for (size_t offset : {16u, 20u, 36u, 40u, 48u, 56u, 100u, 159u, 223u}) {
        std::copy(std::begin(kSignedEnvelope), std::end(kSignedEnvelope),
                  envelope.begin());
        envelope[offset] ^= 1u;
        EXPECT_NE(UFF_OK, uff_image_preflight(&policy, envelope.data(),
                                              envelope.size(), &info));
    }
    for (size_t length = 0; length < sizeof(kSignedEnvelope); ++length) {
        ASSERT_NE(UFF_OK,
                  uff_image_preflight(&policy, kSignedEnvelope, length, &info));
    }
}

TEST_F(ImageContract, RejectsAmbiguousMetadataBeforePublishing) {
    std::array<uint8_t, sizeof(kSignedEnvelope)> envelope{};
    auto decode = [&](size_t offset, uint8_t value) {
        std::copy(std::begin(kSignedEnvelope), std::end(kSignedEnvelope),
                  envelope.begin());
        envelope[offset] = value;
        return uff_image_preflight(&policy, envelope.data(), envelope.size(),
                                   &info);
    };
    info.component_id = 113;
    EXPECT_EQ(UFF_ERR_UNSUPPORTED, decode(UFF_IMAGE_FIXED_HEADER, 3));
    EXPECT_EQ(UFF_ERR_FORMAT, decode(UFF_IMAGE_FIXED_HEADER + 2, 0xff));
    EXPECT_EQ(UFF_ERR_FORMAT, decode(UFF_IMAGE_FIXED_HEADER + 4, 0));
    EXPECT_EQ(UFF_ERR_FORMAT, decode(159, 1));
    EXPECT_EQ(UFF_ERR_FORMAT, decode(92, 1));
    EXPECT_EQ(113u, info.component_id);
}

TEST_F(ImageContract, FailedSizingDoesNotChangeOutput) {
    uint32_t length = 777;
    EXPECT_EQ(UFF_ERR_ARGUMENT, uff_image_envelope_size(nullptr, 0, &length));
    EXPECT_EQ(UFF_ERR_FORMAT,
              uff_image_envelope_size(kSignedEnvelope,
                                      UFF_IMAGE_FIXED_HEADER - 1, &length));
    EXPECT_EQ(777u, length);
    EXPECT_EQ(UFF_OK, uff_image_envelope_size(kSignedEnvelope,
                                              UFF_IMAGE_FIXED_HEADER, &length));
    EXPECT_EQ(sizeof(kSignedEnvelope), length);
}

TEST(SemVer, OrdersPrereleaseBuildAndUnboundedNumericComponents) {
    const char* ordered[] = {"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
                             "1.0.0-beta",  "1.0.0-beta.2",  "1.0.0-beta.11",
                             "1.0.0-rc.1",  "1.0.0",         "99999999999.0.0"};
    int order = 100;
    for (size_t i = 1; i < std::size(ordered); ++i) {
        ASSERT_EQ(UFF_OK,
                  uff_semver_compare(ordered[i - 1], ordered[i], &order));
        EXPECT_LT(order, 0);
    }
    EXPECT_EQ(UFF_OK, uff_semver_compare("0.0.0+42", "0.0.0+x", &order));
    EXPECT_EQ(0, order);
    for (const auto* invalid : {"00.0.0", "v1.2.3", "1.2.3-alpha.01", "1.2.3-",
                                "1.2.3+build..1", "1.2.3\n"}) {
        EXPECT_NE(UFF_OK, uff_semver_compare(invalid, "1.0.0", &order));
    }
}

class FlashReader {
  public:
    MOCK_METHOD(uff_status_t, read, (uint64_t, void*, size_t));
    static uff_status_t readPort(void* ctx, uint64_t offset, void* out,
                                 size_t len) {
        return static_cast<FlashReader*>(ctx)->read(offset, out, len);
    }
};

TEST_F(ImageContract, SlotAuthenticationRereadsExactPayloadAndPropagatesIo) {
    std::vector<uint8_t> bytes(std::begin(kSignedEnvelope),
                               std::end(kSignedEnvelope));
    for (unsigned i = 0; i < 381; ++i) {
        bytes.push_back(static_cast<uint8_t>(i % 127u));
    }
    StrictMock<FlashReader> flash;
    const uff_storage_ops_t ops{
        FlashReader::readPort, nullptr, nullptr, nullptr,
        [](void*, uint64_t, uff_sector_t*) { return UFF_ERR_IO; }};
    const uff_storage_t dev{
        &ops, &flash, {bytes.size(), 1, 255, true, true, false}};
    const uff_partition_t slot{&dev, 0, bytes.size(), UFF_PARTITION_READ_ONLY};
    auto read = [&](uint64_t offset, void* out, size_t length) {
        if (offset > bytes.size() || length > bytes.size() - offset) {
            return UFF_ERR_RANGE;
        }
        std::memcpy(out, bytes.data() + offset, length);
        return UFF_OK;
    };
    EXPECT_CALL(flash, read(_, _, _)).WillRepeatedly(Invoke(read));
    EXPECT_EQ(UFF_OK, uff_image_verify_slot(&policy, &slot, &info));
    bytes.back() ^= 1u;
    EXPECT_EQ(UFF_ERR_AUTH, uff_image_verify_slot(&policy, &slot, &info));
    testing::Mock::VerifyAndClearExpectations(&flash);
    EXPECT_CALL(flash, read(_, _, _)).WillOnce(Return(UFF_ERR_IO));
    EXPECT_EQ(UFF_ERR_IO, uff_image_verify_slot(&policy, &slot, &info));
}
}  // namespace
