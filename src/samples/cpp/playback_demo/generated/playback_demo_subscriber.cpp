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

#include "generated/playback_demo_subscriber.h"

#include <memory>
#include <utility>

#include "Header.hpp"
#include "HeaderCdrAux.ipp"
#include "type_support/dds/dds_transport.h"

IBMW_DDS_TYPE_NAME(ibmw::protocols::common::Header, "ibmw::protocols::common::Header")

namespace ibmw::examples::cpp::playback_demo::generated {

using Header = ibmw::protocols::common::Header;

bool PlaybackSubscriber::Subscribe(ibmw::transport::ReceiverRef subscriber, Callback callback)
{
    return ibmw::transport::OnMessage<Header>(subscriber, [callback{std::move(callback)}](
                                                              const std::shared_ptr<const Header>& message) {
        const PlaybackMessage playback_message{
            .sequence = message->sequence_num(), .timestamp = message->time_stamp(), .frame_id = message->frame_id()};
        callback(playback_message);
    });
}

} // namespace ibmw::examples::cpp::playback_demo::generated
