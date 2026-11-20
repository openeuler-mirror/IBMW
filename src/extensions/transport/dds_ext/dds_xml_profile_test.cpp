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

#include <atomic>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "dds_ext/dds_bus.h"

namespace ibmw::extensions::dds_extension {
namespace {

// Pieces of the written profile; the profile and participant names go between them.
constexpr const char* PROFILE_HEAD_XML = R"xml(<?xml version="1.0"?>
<dds xmlns="http://www.eprosima.com">
  <profiles>
    <transport_descriptors>
      <transport_descriptor>
        <transport_id>)xml";
constexpr const char* SHM_DESCRIPTOR_TAIL_XML = R"xml(_shm</transport_id>
        <type>SHM</type>
      </transport_descriptor>
      <transport_descriptor>
        <transport_id>)xml";
constexpr const char* UDP_DESCRIPTOR_TAIL_XML = R"xml(_udp</transport_id>
        <type>UDPv4</type>
      </transport_descriptor>
    </transport_descriptors>
    <participant profile_name=")xml";
constexpr const char* PARTICIPANT_TAIL_XML = R"xml(" is_default_profile="false">
      <rtps>
        <name>)xml";
constexpr const char* NAME_TAIL_XML = R"xml(</name>
)xml";
constexpr const char* USER_TRANSPORTS_HEAD_XML = R"xml(        <useBuiltinTransports>false</useBuiltinTransports>
        <userTransports>
          <transport_id>)xml";
constexpr const char* SHM_TRANSPORT_TAIL_XML = R"xml(_shm</transport_id>
          <transport_id>)xml";
constexpr const char* PROFILE_TAIL_XML = R"xml(_udp</transport_id>
        </userTransports>
      </rtps>
    </participant>
  </profiles>
</dds>
)xml";

// Fixed locator lists written when a profile asks for them.
constexpr const char* LOCATOR_LISTS_XML = R"xml(        <defaultUnicastLocatorList>
          <locator>
            <udpv4>
              <address>192.168.1.2</address>
              <port>2019</port>
            </udpv4>
          </locator>
        </defaultUnicastLocatorList>
        <defaultMulticastLocatorList>
          <locator>
            <udpv4>
              <address>239.255.0.1</address>
              <port>2021</port>
            </udpv4>
          </locator>
        </defaultMulticastLocatorList>
        <builtin>
          <metatrafficUnicastLocatorList>
            <locator>
              <udpv4>
                <address>192.168.1.5</address>
                <port>9999</port>
              </udpv4>
            </locator>
          </metatrafficUnicastLocatorList>
          <metatrafficMulticastLocatorList>
            <locator>
              <udpv4>
                <address>239.255.0.2</address>
                <port>32</port>
              </udpv4>
            </locator>
          </metatrafficMulticastLocatorList>
          <initialPeersList>
            <locator>
              <udpv4>
                <address>192.168.1.6</address>
                <port>21120</port>
              </udpv4>
            </locator>
          </initialPeersList>
        </builtin>
)xml";

class TemporaryXmlProfile {
public:
    explicit TemporaryXmlProfile(std::string profileName)
        : path_(std::filesystem::temp_directory_path() / ("ibmw_dds_profile_" + profileName + ".xml"))
    {}

    ~TemporaryXmlProfile()
    {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    TemporaryXmlProfile(const TemporaryXmlProfile&) = delete;
    TemporaryXmlProfile& operator=(const TemporaryXmlProfile&) = delete;

    void Write(const std::string& profileName, const std::string& participantName, bool withLocators = false) const
    {
        std::ofstream output(path_);
        ASSERT_TRUE(output.is_open());
        output << PROFILE_HEAD_XML << profileName << SHM_DESCRIPTOR_TAIL_XML << profileName << UDP_DESCRIPTOR_TAIL_XML;
        output << profileName << PARTICIPANT_TAIL_XML << participantName << NAME_TAIL_XML;
        if (withLocators) {
            output << LOCATOR_LISTS_XML;
        }
        output << USER_TRANSPORTS_HEAD_XML << profileName << SHM_TRANSPORT_TAIL_XML << profileName << PROFILE_TAIL_XML;
        output.close();
        ASSERT_TRUE(output.good());
    }

    std::string Path() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

uint32_t UniqueDomain()
{
    static std::atomic_uint32_t nextDomain{180};
    return nextDomain.fetch_add(1);
}

std::string UniqueName(const char* suffix)
{
    static std::atomic_uint32_t nextName{0};
    return std::string("ibmw_dds_xml_") + suffix + "_" + std::to_string(nextName.fetch_add(1));
}

DdsBusXmlProfileConfig XmlConfig(const TemporaryXmlProfile& xml, const std::string& profileName)
{
    return {xml.Path(), profileName};
}

TEST(DdsXmlProfileTest, InitializeRejectsFileWithoutProfileName)
{
    DdsBusXmlProfileConfig xmlConfig;
    xmlConfig.file = "/tmp/ibmw_dds_missing_profile.xml";
    DdsBus bus(UniqueDomain(), UniqueName("file_only"), {}, xmlConfig);

    EXPECT_THROW(bus.Initialize(), std::runtime_error);
}

TEST(DdsXmlProfileTest, InitializeRejectsProfileNameWithoutFile)
{
    DdsBusXmlProfileConfig xmlConfig;
    xmlConfig.participant_profile = UniqueName("name_only");
    DdsBus bus(UniqueDomain(), UniqueName("name_only_bus"), {}, xmlConfig);

    EXPECT_THROW(bus.Initialize(), std::runtime_error);
}

TEST(DdsXmlProfileTest, InitializeRejectsMissingXmlFile)
{
    DdsBusXmlProfileConfig xmlConfig;
    xmlConfig.file = (std::filesystem::temp_directory_path() / UniqueName("missing") / "profile.xml").string();
    xmlConfig.participant_profile = UniqueName("missing_profile");
    DdsBus bus(UniqueDomain(), UniqueName("missing_bus"), {}, xmlConfig);

    EXPECT_THROW(bus.Initialize(), std::runtime_error);
}

TEST(DdsXmlProfileTest, InitializeRejectsUnknownProfileName)
{
    const std::string profileName = UniqueName("known");
    TemporaryXmlProfile xml(profileName);
    xml.Write(profileName, "xml_participant_name");

    DdsBus bus(UniqueDomain(), UniqueName("unknown_bus"), {}, XmlConfig(xml, UniqueName("unknown_profile")));

    EXPECT_THROW(bus.Initialize(), std::runtime_error);
}

TEST(DdsXmlProfileTest, InitializeUsesMixedXmlProfileAndOverridesParticipantName)
{
    const std::string profileName = UniqueName("mixed");
    const std::string participantName = UniqueName("participant");
    TemporaryXmlProfile xml(profileName);
    xml.Write(profileName, "name_from_xml");
    DdsBus bus(UniqueDomain(), participantName, {}, XmlConfig(xml, profileName));

    ASSERT_NO_THROW(bus.Initialize());
    ASSERT_NE(bus.GetParticipant(), nullptr);

    eprosima::fastdds::dds::DomainParticipantQos qos;
    bus.GetParticipant()->get_qos(qos);
    EXPECT_EQ(qos.name(), participantName);
    EXPECT_FALSE(qos.transport().use_builtin_transports);
    EXPECT_EQ(qos.transport().user_transports.size(), 2u);
}

TEST(DdsXmlProfileTest, ShmOnlyPolicyOverridesXmlTransports)
{
    const std::string profileName = UniqueName("policy");
    TemporaryXmlProfile xml(profileName);
    xml.Write(profileName, "name_from_xml", true);
    DdsBusTransportConfig config;
    config.policy = DdsBusTransportPolicy::kShmOnly;
    DdsBus bus(UniqueDomain(), UniqueName("policy_bus"), config, XmlConfig(xml, profileName));

    ASSERT_NO_THROW(bus.Initialize());
    ASSERT_NE(bus.GetParticipant(), nullptr);

    eprosima::fastdds::dds::DomainParticipantQos qos;
    bus.GetParticipant()->get_qos(qos);
    EXPECT_TRUE(qos.wire_protocol().builtin.metatrafficUnicastLocatorList.empty());
    EXPECT_TRUE(qos.wire_protocol().builtin.metatrafficMulticastLocatorList.empty());
    EXPECT_TRUE(qos.wire_protocol().builtin.initialPeersList.empty());
    EXPECT_TRUE(qos.wire_protocol().default_unicast_locator_list.empty());
    EXPECT_TRUE(qos.wire_protocol().default_multicast_locator_list.empty());
    EXPECT_FALSE(qos.transport().use_builtin_transports);
    EXPECT_EQ(qos.transport().user_transports.size(), 1u);
}

} // namespace
} // namespace ibmw::extensions::dds_extension
