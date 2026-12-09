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

#include "dma_data_manager/stream_config.h"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
std::string ReplaceFixtureField(std::string text, const std::string& from, const std::string& to)
{
    const auto at = text.find(from);
    if (at == std::string::npos) {
        throw std::runtime_error("missing fixture field");
    }
    text.replace(at, from.size(), to);
    return text;
}

template <class Check>
void CheckStreamFields(const std::string& good, const Check& check)
{
    check(good, true);
    check(good + "packet_stride=16384\n", true);
    check(good + "packet_stride=4096\n", false);
    check(good + "queue_id=1\n", false);
    check(good + "unknown=1\n", false);
    check(good + "record_format=\"old\"\n", false);
    check(good + "service=\"old\"\n", false);
    check(good + good, false);
    check("[[streams]]\nname=\"front\"\n", false);
    check("", false);
    check(ReplaceFixtureField(good, "packet_count=28", "packet_count=27"), false);
    check(ReplaceFixtureField(good, "packet_count=28", "packet_count=29"), false);
    check(ReplaceFixtureField(good, "packet_count=28", "packet_count=65"), false);
    check(ReplaceFixtureField(good, "packet_count=28", "packet_count=0"), false);
    check(ReplaceFixtureField(good, "count=3", "count=4294967296"), false);
    check(ReplaceFixtureField(good, "count=3", "count=-1"), false);
    check(ReplaceFixtureField(good, "count=3", "count=0"), false);
    check(ReplaceFixtureField(good, "length=64", "length=0"), false);
    check(ReplaceFixtureField(good, "length=64", "length=16385"), false);
    check(ReplaceFixtureField(good, "length=64", "length=64, extra=1"), false);
    check(ReplaceFixtureField(good, "irq_notify_latest", "unknown"), false);
    check(ReplaceFixtureField(good, "queue_id=0", "queue_id=5"), false);
    check(good + "ring_size_index=16\n", false);
    check(good + "ring_size_index=15\n", true);
    check(good + "packet_stride=12288\n", false);
}

template <class Check>
std::string CheckStreamCombinations(const std::string& good, const Check& check)
{
    const std::string motor =
        "[[streams]]\nname=\"arm\"\ndevice=\"/dev/qdma-test\"\n"
        "queue_id=3\ntopic=\"motor/3/snapshot\"\npacket_stride=4096\nbuffer_size_index=0\n"
        "frame_mode=\"completion\"\npacket_count=1\npacket_groups=[{count=1,length=160}]\n";
    check(motor, true);
    check(good + motor, true);
    check(ReplaceFixtureField(motor, "queue_id=3", "queue_id=0"), true);
    check(ReplaceFixtureField(motor, "packet_stride=4096", "packet_stride=16384"), true);
    auto second = ReplaceFixtureField(ReplaceFixtureField(ReplaceFixtureField(good, "name=\"front\"", "name=\"back\""),
                                                          "topic=\"camera/0/profile5\"", "topic=\"camera/1/profile5\""),
                                      "/dev/qdma-test", "/dev/qdma-other");
    check(good + second, true);
    check(good + ReplaceFixtureField(second, "/dev/qdma-other", "/dev/qdma-test"), false);
    check(ReplaceFixtureField(good, "length=64", "length=64.0"), false);
    check(good + "[streams.record_format]\nname=\"nested\"\n", false);
    return motor;
}

template <class Check>
void CheckPayloadLayouts(const std::string& good, const std::string& motor, const std::string& file, const Check& check)
{
    const auto nchw = good +
                      "payload_layout=\"nchw_fp32\"\nwidth=224\nheight=224\n"
                      "valid_height=126\npad_top=49\nstatus_offset=606208\n"
                      "block_rows=[4,16,16,16,16,16,16,16,10]\n";
    check(nchw, true);
    check(ReplaceFixtureField(nchw, "irq_notify_latest", "irq_notify"), true);
    check(ReplaceFixtureField(nchw, "irq_notify_latest", "completion"), true);
    check(ReplaceFixtureField(motor, "completion", "irq_notify"), false);
    check(ReplaceFixtureField(nchw, "width=224", "width=225"), false);
    check(ReplaceFixtureField(nchw, "height=224", "height=4294967295"), false);
    check(ReplaceFixtureField(nchw, "pad_top=49", "pad_top=100"), false);
    check(ReplaceFixtureField(nchw, "status_offset=606208", "status_offset=602112"), false);
    check(ReplaceFixtureField(nchw, "block_rows=[4", "block_rows=[0"), false);
    check(ReplaceFixtureField(nchw, "nchw_fp32", "packet_slots"), false);
    {
        std::ofstream out(file);
        out << nchw;
    }
    const auto dense = dma_data_manager::LoadStreamConfig(file).front();
    if (dense.packetOffsets.size() != 28 || dense.packetOffsets[0] != 43904 || dense.packetOffsets[1] != 244608 ||
        dense.packetOffsets[2] != 445312 || dense.packetOffsets[6] != 61824 || dense.packetOffsets[27] != 606208) {
        throw std::runtime_error("NCHW packet destinations changed");
    }
}

void CheckPacketExpansion(const std::string& good, const std::string& file)
{
    {
        std::ofstream out(file);
        out << good;
    }
    const auto parsed = dma_data_manager::LoadStreamConfig(file);
    if (parsed.size() != 1 || parsed[0].packetLengths.size() != 28 || parsed[0].packetLengths[2] != 3584 ||
        parsed[0].packetLengths[3] != 14336 || parsed[0].packetLengths[24] != 8960 ||
        parsed[0].packetLengths[27] != 64) {
        throw std::runtime_error("packet group order changed");
    }
}
} // namespace

int main()
{
    const auto file = "/tmp/dma-stream-config-" + std::to_string(getpid()) + ".toml";
    const std::string good =
        "[[streams]]\nname=\"front\"\ndevice=\"/dev/qdma-test\"\n"
        "queue_id=0\ntopic=\"camera/0/profile5\"\nframe_mode=\"irq_notify_latest\"\n"
        "packet_count=28\npacket_groups=[\n{count=3,length=3584},\n"
        "{count=21,length=14336}, {count=3,length=8960}, {count=1,length=64},\n]\n";
    unsigned cases = 0;
    auto check = [&file, &cases](const std::string& text, bool valid) {
        {
            std::ofstream out(file);
            out << text;
        }
        bool passed = true;
        try {
            (void)dma_data_manager::LoadStreamConfig(file);
        } catch (const std::exception&) {
            passed = false;
        }
        ++cases;
        if (passed != valid) {
            throw std::runtime_error("config case " + std::to_string(cases) + " mismatch");
        }
    };
    try {
        CheckStreamFields(good, check);
        const auto motor = CheckStreamCombinations(good, check);
        CheckPayloadLayouts(good, motor, file, check);
        CheckPacketExpansion(good, file);
        unlink(file.c_str());
        std::cout << "PASS " << cases << " stream config cases and packet expansion\n";
        return 0;
    } catch (const std::exception& error) {
        unlink(file.c_str());
        std::cerr << error.what() << '\n';
        return 1;
    }
}
