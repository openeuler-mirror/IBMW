/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>

#include <cstdlib>
#include <limits>
#include <string>

#include <yaml-cpp/yaml.h>

#include "dds_ext/dds_transport_driver.h"

namespace ibmw::extensions::dds_extension {

class DdsQosTest : public ::testing::Test {
protected:
    static constexpr uint32_t TEST_DOMAIN_ID = 31;
    // Writer extra_samples used when the environment gives no valid value.
    static constexpr int32_t SAFE_DEFAULT_EXTRA_SAMPLES = 100;

    DdsQosTest() : bus_(TEST_DOMAIN_ID, "ibmw_dds_qos_test"), driver_(bus_) {}
    void SetUp() override { bus_.Initialize(); }

    void Configure(const char* yaml) { driver_.Initialize(YAML::Load(yaml)); }
    auto WriterQos() const { return driver_.GetWriterQos("topic", "topic"); }
    auto ReaderQos() const { return driver_.GetReaderQos("topic", "topic"); }

    DdsBus bus_;
    DdsTransportDriver driver_;
};

TEST_F(DdsQosTest, SerializedDiscoverySubscriptionUsesNativeNamesWithoutRemapping)
{
    Configure("{}");
    const auto handle = driver_.AttachSerializedSubscriber(
        {.topic = {.topic = "/logical", .msg_type = "dds:Example", .serialization_type = "cdr"},
         .wire_topic_name = "/native_discovery",
         .wire_type_name = "Example"},
        [](auto&&) {});
    ASSERT_TRUE(handle);
    auto* topic = bus_.GetParticipant()->lookup_topicdescription("/native_discovery");
    ASSERT_NE(topic, nullptr);
    EXPECT_EQ(topic->get_type_name(), "Example");
    EXPECT_EQ(bus_.GetParticipant()->lookup_topicdescription("/logical_native_dds_Example"), nullptr);
    EXPECT_TRUE(driver_.DetachSerializedSubscriber(handle));

    const auto legacy = driver_.AttachSerializedSubscriber(
        {.topic = {.topic = "/logical", .msg_type = "dds:Example", .serialization_type = "cdr"}}, [](auto&&) {});
    ASSERT_TRUE(legacy);
    EXPECT_NE(bus_.GetParticipant()->lookup_topicdescription("/logical_native_dds_Example"), nullptr);
    EXPECT_TRUE(driver_.DetachSerializedSubscriber(legacy));
}

TEST_F(DdsQosTest, SerializedDiscoverySubscriptionRejectsIncompleteNativeNames)
{
    Configure("{}");
    EXPECT_FALSE(driver_.AttachSerializedSubscriber(
        {.topic = {.topic = "/logical", .msg_type = "dds:Example", .serialization_type = "cdr"},
         .wire_topic_name = "/native_discovery"},
        [](auto&&) {}));
}

class ScopedExtraSamplesEnv {
public:
    explicit ScopedExtraSamplesEnv(const char* value)
    {
        const char* previous = std::getenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES");
        if (previous != nullptr) {
            previous_ = previous;
            had_previous_ = true;
        }
        if (value == nullptr) {
            unsetenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES");
        } else {
            setenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES", value, 1);
        }
    }

    ~ScopedExtraSamplesEnv()
    {
        if (had_previous_) {
            setenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES", previous_.c_str(), 1);
        } else {
            unsetenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES");
        }
    }

private:
    bool had_previous_ = false;
    std::string previous_;
};

namespace {

TEST_F(DdsQosTest, ExplicitHeadroomAppliesToReliableKeepLastWriterOnly)
{
    ScopedExtraSamplesEnv env("23");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos:
      history: keep_last
      depth: 7
      reliability: reliable
 )yaml");

    ASSERT_EQ(driver_.GetOptions().pub_topics_options.size(), 1u);
    EXPECT_EQ(WriterQos().resource_limits().extra_samples, 23);
}

TEST_F(DdsQosTest, DefaultHeadroomUsesSafeWriterValueAndReaderIsUnchanged)
{
    ScopedExtraSamplesEnv env(nullptr);
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, depth: 4, reliability: reliable}
subscribers:
  - topic: topic
    qos: {history: keep_last, depth: 4, reliability: reliable}
)yaml");

    const auto writer = WriterQos();
    const auto reader = ReaderQos();
    const eprosima::fastdds::dds::DataReaderQos default_reader;
    EXPECT_EQ(writer.resource_limits().extra_samples, SAFE_DEFAULT_EXTRA_SAMPLES);
    EXPECT_EQ(reader.resource_limits().extra_samples, default_reader.resource_limits().extra_samples);
}

TEST_F(DdsQosTest, BestEffortWriterDoesNotForceHeadroom)
{
    ScopedExtraSamplesEnv env("37");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: best_effort}
)yaml");

    const auto qos = WriterQos();
    const eprosima::fastdds::dds::DataWriterQos default_writer;
    EXPECT_EQ(qos.reliability().kind, eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS);
    EXPECT_EQ(qos.resource_limits().extra_samples, default_writer.resource_limits().extra_samples);
}

TEST_F(DdsQosTest, KeepAllWriterDoesNotForceHeadroom)
{
    ScopedExtraSamplesEnv env("41");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_all, reliability: reliable}
)yaml");

    const auto qos = WriterQos();
    const eprosima::fastdds::dds::DataWriterQos default_writer;
    EXPECT_EQ(qos.history().kind, eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS);
    EXPECT_EQ(qos.resource_limits().extra_samples, default_writer.resource_limits().extra_samples);
}

TEST_F(DdsQosTest, MinusOnePreservesFastDdsDefault)
{
    ScopedExtraSamplesEnv env("-1");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: reliable}
)yaml");

    const eprosima::fastdds::dds::DataWriterQos default_writer;
    EXPECT_EQ(WriterQos().resource_limits().extra_samples, default_writer.resource_limits().extra_samples);
}

TEST_F(DdsQosTest, InvalidHeadroomUsesSafeDefault)
{
    ScopedExtraSamplesEnv env("-2");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: reliable}
)yaml");

    EXPECT_EQ(WriterQos().resource_limits().extra_samples, SAFE_DEFAULT_EXTRA_SAMPLES);
}

TEST_F(DdsQosTest, ZeroHeadroomIsAccepted)
{
    ScopedExtraSamplesEnv env("0");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: reliable}
)yaml");

    EXPECT_EQ(WriterQos().resource_limits().extra_samples, 0);
}

TEST_F(DdsQosTest, MaximumHeadroomIsAccepted)
{
    ScopedExtraSamplesEnv env("2147483647");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: reliable}
)yaml");

    EXPECT_EQ(WriterQos().resource_limits().extra_samples, std::numeric_limits<int32_t>::max());
}

TEST_F(DdsQosTest, MalformedHeadroomUsesSafeDefault)
{
    ScopedExtraSamplesEnv env("100samples");
    Configure(R"yaml(
publishers:
  - topic: topic
    qos: {history: keep_last, reliability: reliable}
)yaml");

    EXPECT_EQ(WriterQos().resource_limits().extra_samples, SAFE_DEFAULT_EXTRA_SAMPLES);
}

} // namespace
} // namespace ibmw::extensions::dds_extension
