# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Profile5/StatusV3 and Profile6/StatusV4; byte offsets are CPU offsets."""

from dataclasses import dataclass
import struct

PROFILE = 5
WIDTH, VALID_HEIGHT, HEIGHT, PAD = 224, 126, 224, 49
ROW_BYTES = WIDTH * 4
PLANE_BYTES = WIDTH * HEIGHT * 4
PIXEL_BYTES = WIDTH * VALID_HEIGHT * 3 * 4
RECORD_BYTES = PIXEL_BYTES + 64
TENSOR_BYTES = PLANE_BYTES * 3
BLOCK_STARTS = (0, 4, 20, 36, 52, 68, 84, 100, 116)
BLOCK_ROWS = (4, 16, 16, 16, 16, 16, 16, 16, 10)

# Static capability aliases must agree as well as the primary Profile5 tuple.
CAPABILITIES = {
    0x8BC: 0x60000, 0x8B0: 3, 0x8B4: 1, 0x8B8: 0x1000000,
    0xF00: PROFILE, 0xF04: RECORD_BYTES, 0xF08: PIXEL_BYTES,
    0xF0C: 0x007E00E0, 0xF10: 0x00E000E0, 0xF14: 0x04101C1B,
    0xF18: 16384, 0xF1C: 64, 0xF24: 0xBF800000, 0xF28: PLANE_BYTES,
    0x808: PROFILE, 0x888: 28, 0x8AC: 28, 0x88C: 0x01C01C15,
    0x890: TENSOR_BYTES, 0x894: 0x200000, 0x898: 4147200,
    0x89C: RECORD_BYTES, 0x8A0: 64, 0x8A4: 64, 0x8A8: 10586,
    0xF2C: 32, 0xF30: 4096, 0xF34: 448, 0xF38: 8, 0xF3C: 0x04380780,
}


class ProtocolError(ValueError):
    """A record cannot be trusted; do not search its payload to resynchronize."""


@dataclass(frozen=True)
class ProfileSpec:
    """Identity, dimensions, and register capabilities of an image profile."""

    profile: int
    version: int
    magic: int
    status_bytes: int
    regmap: int

    @property
    def record_bytes(self):
        """Return the pixel payload size plus the status trailer."""
        return PIXEL_BYTES + self.status_bytes

    @property
    def capabilities(self):
        """Return the expected register values for this profile."""
        values = dict(CAPABILITIES)
        values.update({0x808: self.profile, 0xF00: self.profile, 0x8BC: self.regmap,
                       0x89C: self.record_bytes, 0xF04: self.record_bytes,
                       0x8A0: self.status_bytes, 0x8A4: self.status_bytes, 0xF1C: self.status_bytes,
                       0x8A8: self.record_bytes // 32})
        if self.profile == 6:
            values[0xAF0] = 0x31465248
        return values


PROFILES = {5: ProfileSpec(5, 3, 0x33464950, 64, 0x60000),
            6: ProfileSpec(6, 4, 0x34464950, 96, 0x70000)}


def profile_spec(value=5):
    """Resolve a supported profile number or validate a supplied spec."""
    if isinstance(value, ProfileSpec):
        if PROFILES.get(value.profile) != value:
            raise ProtocolError("unrecognized profile specification")
        return value
    try:
        return PROFILES[value]
    except KeyError as exc:
        raise ProtocolError(f"unsupported image profile: {value!s}") from exc


@dataclass(frozen=True)
class Packet:
    """Offset, shape, and tensor destination of a wire packet."""

    index: int
    channel: int
    row: int
    rows: int
    wire_offset: int
    size: int
    cpu_tensor_offset: int


def packet_table():
    """Build the packet descriptors in on-wire order."""
    offset = 0
    result = []
    for block, (row, rows) in enumerate(zip(BLOCK_STARTS, BLOCK_ROWS)):
        for channel in range(3):
            size = rows * ROW_BYTES
            result.append(Packet(block * 3 + channel, channel, row, rows, offset,
                                 size, channel * PLANE_BYTES + (PAD + row) * ROW_BYTES))
            offset += size
    assert offset == PIXEL_BYTES
    return tuple(result)


PACKETS = packet_table()
PACKET_SIZES = tuple(p.size for p in PACKETS) + (64,)


@dataclass(frozen=True)
class Status:  # pylint: disable=too-many-instance-attributes
    """The flat decoded StatusV3/StatusV4 schema used by callers."""

    wire_record_seq: int
    source_frame_seq: int
    pair: int
    qid: int
    source_timestamp_ns: int
    status_code: int
    flags: int
    calibration_version: int
    map_generation: int
    source_slot: int
    available_timestamp_ns: int
    available_valid: bool
    transport_epoch: int
    profile: int = 5
    host_time_valid: bool = False
    host_available_timestamp_ns: int = 0
    model_version: int = 0
    host_instance: str = ""
    host_error_ns: int = 0xFFFFFFFF
    time_quality: int = 4
    time_reason: int = 2

    @property
    def source_valid(self):
        """Return whether the source timestamp is valid."""
        return bool(self.flags & 1)

    @property
    def successful(self):
        """Return whether processing succeeded without the fault flag."""
        return self.status_code == 0 and not self.flags & 2


def _record_identity(data, qid):
    seq, source_seq, pair, actual_qid = struct.unpack_from("<IHBB", data, 0x10)
    slot, rows, count, total = struct.unpack_from("<BBBB", data, 0x2C)
    if pair not in range(3) or actual_qid != pair or (qid is not None and actual_qid != qid):
        raise ProtocolError("pair/QID mismatch")
    if slot not in range(4) or (rows, count, total) != (16, 27, 28):
        raise ProtocolError("source slot or packet geometry mismatch")
    return {"wire_record_seq": seq, "source_frame_seq": source_seq, "pair": pair,
            "qid": actual_qid, "source_slot": slot}


def _host_time_fields(data, profile, available_flags):
    if profile == 5:
        if any(data[0x39:0x3E]):
            raise ProtocolError("nonzero reserved StatusV3 bits")
        return {}
    budget, state = struct.unpack_from("<IB", data, 0x39)
    host_ns, version = struct.unpack_from("<QQ", data, 0x40)
    instance = bytes(data[0x50:0x60])
    valid = bool(available_flags & 2)
    quality, reason = state & 15, state >> 4
    model_present = bool(version and any(instance))
    if valid:
        if not available_flags & 1 or quality not in (1, 2, 3) or reason or not model_present or budget > 6001003:
            raise ProtocolError("invalid Host time mapping fields")
    elif quality != 4 or reason not in range(1, 9) or budget != 0xFFFFFFFF or any((host_ns, version, any(instance))):
        raise ProtocolError("invalid unavailable Host time encoding")
    if not available_flags & 1 and reason != 1:
        raise ProtocolError("missing permission must use reason 1")
    return {"host_time_valid": valid, "host_available_timestamp_ns": host_ns, "model_version": version,
            "host_instance": instance.hex(), "host_error_ns": budget, "time_quality": quality, "time_reason": reason}


def parse_status(data, qid=None, profile=None):
    """Validate a status trailer and decode its fields for the given queue."""
    if len(data) not in (64, 96):
        raise ProtocolError("status must be exactly 64 or 96 bytes")
    spec = profile_spec(struct.unpack_from("<I", data, 8)[0] if profile is None else profile)
    if (
        len(data) != spec.status_bytes
        or struct.unpack_from("<IHHII", data) != (
            spec.magic, spec.version, spec.status_bytes, spec.profile, PIXEL_BYTES
        )
    ):
        raise ProtocolError(f"Status identity mismatch: expected Profile{spec.profile} / StatusV{spec.version}")
    identity = _record_identity(data, qid)
    source_ns, code, flags, calibration, generation = struct.unpack_from("<QHHII", data, 0x18)
    available_ns, available_flags = struct.unpack_from("<QB", data, 0x30)
    epoch, = struct.unpack_from("<H", data, 0x3E)
    if flags & ~7 or available_flags & ~(3 if spec.profile == 6 else 1):
        raise ProtocolError("nonzero reserved status bits")
    host = _host_time_fields(data, spec.profile, available_flags)
    if code & 0xFF00:
        raise ProtocolError("nonzero reserved statusCode high byte")
    if not flags & 1 and source_ns != 0:
        raise ProtocolError("invalid source timestamp must encode zero")
    if not available_flags & 1 and available_ns != 0:
        raise ProtocolError("invalid available timestamp must encode zero")
    status = Status(source_timestamp_ns=source_ns, status_code=code, flags=flags,
                    calibration_version=calibration, map_generation=generation,
                    available_timestamp_ns=available_ns, available_valid=bool(available_flags & 1),
                    transport_epoch=epoch, profile=spec.profile, **identity, **host)
    if status.successful and not status.available_valid:
        raise ProtocolError("successful record lacks consumption permission timestamp")
    return status
