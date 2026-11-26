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

#pragma once

#include <set>
#include <string>
#include <vector>

#include "record_playback_ext/coordinator/bag_capture_planner.h"

namespace ibmw::extensions::record_playback_extension {

class RecordTopicSelector {
public:
    struct Options {
        std::vector<std::string> explicit_topics;
        bool all = false;
        std::string regex;
        std::string exclude_regex;
        bool include_hidden_topics = false;
        bool include_unpublished_topics = false;
        bool ignore_leaf_topics = false;
    };

    explicit RecordTopicSelector(Options options);

    std::set<std::string> Select(const CaptureGraph& graph) const;

private:
    Options options_;
};

} // namespace ibmw::extensions::record_playback_extension
