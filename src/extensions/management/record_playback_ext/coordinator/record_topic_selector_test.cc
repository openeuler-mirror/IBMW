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

#include "record_playback_ext/coordinator/record_topic_selector.h"

#include <string>

#include "gtest/gtest.h"

namespace ibmw::extensions::record_playback_extension {
namespace {

CaptureEndpoint MakeAdvertisement(
    std::string topic,
    bool published = true,
    bool hidden = false) {
  CaptureEndpoint advertisement;
  advertisement.topic.topic = std::move(topic);
  advertisement.topic.msg_type = "example/Message";
  advertisement.topic.serialization_type = "cdr";
  advertisement.published = published;
  advertisement.hidden = hidden;
  return advertisement;
}

CaptureGraph MakeGraph() {
  CaptureGraph graph;
  graph.Add(MakeAdvertisement("/camera/raw"));
  graph.Add(MakeAdvertisement("/camera/debug"));
  graph.Add(MakeAdvertisement("/hidden", true, true));
  graph.Add(MakeAdvertisement("/leaf", false));
  return graph;
}

TEST(RecordTopicSelectorTest, RegexAndExcludeFiltersAreApplied) {
  RecordTopicSelector selector({
      .regex = "^/camera/",
      .exclude_regex = "debug$"});

  EXPECT_EQ(selector.Select(MakeGraph()),
            (std::set<std::string>{"/camera/raw"}));
}

TEST(RecordTopicSelectorTest, AllHonorsHiddenAndUnpublishedOptions) {
  RecordTopicSelector default_selector({.all = true});
  EXPECT_EQ(
      default_selector.Select(MakeGraph()),
      (std::set<std::string>{"/camera/debug", "/camera/raw"}));

  RecordTopicSelector inclusive_selector({
      .all = true,
      .include_hidden_topics = true,
      .include_unpublished_topics = true});
  EXPECT_EQ(
      inclusive_selector.Select(MakeGraph()),
      (std::set<std::string>{
          "/camera/debug", "/camera/raw", "/hidden", "/leaf"}));
}

TEST(RecordTopicSelectorTest, ExplicitTopicsAreAuthoritativeExceptForExcludes) {
  RecordTopicSelector selector({
      .explicit_topics = {"/missing", "/hidden"},
      .exclude_regex = "hidden$"});

  EXPECT_EQ(selector.Select(MakeGraph()),
            (std::set<std::string>{"/missing"}));
}

}  // namespace
}  // namespace ibmw::extensions::record_playback_extension
