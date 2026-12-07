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

"""SensorHub Profile6 image-control UDP transport."""
from __future__ import annotations

from dataclasses import dataclass
import fcntl
import os
from pathlib import Path
import socket
import time


HEADER = bytes((0x55, 0xAA))
DEVICE_ID = 0x01
RESPONSE_FUNCTION = 0xFF
EXTENDED_RESPONSE_FUNCTION = 0xFE
RESPONSE_LENGTH = 21

FUNCTIONS = {
    "start": 0x11,
    "stop": 0x12,
    "status": 0x13,
    "clear": 0x15,
    "csr-read": 0x20,
    "csr-write": 0x21,
    "module-status": 0x25,
}


RESULT_NAMES = {
    0x00: "OK_DONE",
    0x01: "ACCEPTED_PENDING",
    0x02: "ALREADY_TARGET",
    0x10: "BAD_FRAME",
    0x11: "UNKNOWN_COMMAND",
    0x12: "BAD_PAYLOAD",
    0x13: "SEQ_CONFLICT",
    0x14: "UNSUPPORTED_MODE",
    0x20: "NOT_INITIALIZED",
    0x21: "BUSY",
    0x22: "INVALID_STATE",
    0x23: "HOST_NOT_READY",
    0x24: "CAN_NOT_READY",
    0x25: "SUPERSEDED_BY_STOP",
    0x26: "PROFILE_NOT_READY",
    0x27: "TARGET_NOT_READY",
    0x28: "COMMIT_BUSY",
    0x29: "CRC_MISMATCH",
    0x2A: "MODE_MISMATCH",
    0x30: "QDMA_FAULT",
    0x31: "CAN_FAULT",
    0x32: "STOP_DRAIN_TIMEOUT",
    0x33: "START_SEQUENCE_TIMEOUT",
    0x34: "WATCHDOG_EXPIRED",
    0x35: "INTERNAL_ERROR",
    0x36: "CONTROL_DEADLINE_MISSED",
    0x37: "SAFE_ACTION_TIMEOUT",
    0x40: "CSR_BAD_SPACE",
    0x41: "CSR_BAD_OFFSET",
    0x42: "CSR_NOT_READY",
    0x43: "CSR_ACCESS_FAILED",
}


class ProtocolError(RuntimeError):
    """A request failed or its response did not match the wire contract."""


@dataclass(frozen=True)
class Status:  # pylint: disable=too-many-instance-attributes
    """The flat legacy response schema, also exposed as a dictionary."""

    request_sequence: int
    request_function: int
    result: int
    system_state: int
    joystick_state: int
    upload_state: int
    queue_ready_mask: int
    warning_mask: int
    fault_mask: int
    active_flags: int
    joystick_epoch: int
    upload_epoch: int
    response_sequence: int

    @property
    def result_name(self) -> str:
        """Return the symbolic PS result, including unknown values."""
        return RESULT_NAMES.get(self.result, f"UNKNOWN_0x{self.result:02X}")


@dataclass(frozen=True)
class CsrResponse:  # pylint: disable=too-many-instance-attributes
    """The fields of a single CSR response, kept in its wire schema."""

    transaction_id: int
    result: int
    request_function: int
    space: int
    flags: int
    offset: int
    value: int
    response_sequence: int


def _allocate_id(path: Path, mask: int) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+", encoding="ascii") as stream:
        fcntl.flock(stream, fcntl.LOCK_EX)
        stream.seek(0)
        text = stream.read().strip()
        previous = int(text, 0) if text else time.time_ns() & mask
        value = (previous + 1) & mask
        stream.seek(0)
        stream.truncate()
        stream.write(f"{value}\n")
        stream.flush()
        os.fsync(stream.fileno())
        return value


def allocate_sequence(path: Path) -> int:
    """Allocate the next persistent 8-bit request sequence."""
    return _allocate_id(path, 0xFF)


def allocate_transaction(path: Path) -> int:
    """Allocate the next persistent 32-bit CSR transaction ID."""
    return _allocate_id(path, 0xFFFFFFFF)


def checksum(payload: bytes | bytearray) -> int:
    """Return the protocol's low-byte sum."""
    return sum(payload) & 0xFF


def build_request(function: int, sequence: int, data: bytes | None = None) -> bytes:
    """Encode a request using the default payload for its function if needed."""
    if data is None:
        data = b"" if function in (FUNCTIONS["status"], FUNCTIONS["clear"],
                                   FUNCTIONS["module-status"]) else b"\x00"
    if len(data) > 64:
        raise ProtocolError(f"request payload {len(data)} exceeds 64 bytes")
    frame = bytearray(HEADER)
    frame.extend((DEVICE_ID, function, len(data)))
    frame.extend(data)
    frame.append(sequence)
    frame.append(checksum(frame))
    return bytes(frame)


def parse_response(frame: bytes, request_function: int, request_sequence: int) -> Status:
    """Validate the legacy reply envelope and match it to its request."""
    if len(frame) != RESPONSE_LENGTH:
        raise ProtocolError(f"response length {len(frame)} != {RESPONSE_LENGTH}")
    if frame[:2] != HEADER or frame[2] != DEVICE_ID:
        raise ProtocolError("response header or device ID mismatch")
    if frame[3] != RESPONSE_FUNCTION or frame[4] != 14:
        raise ProtocolError("response function or data length mismatch")
    if checksum(frame[:-1]) != frame[-1]:
        raise ProtocolError("response checksum mismatch")
    if frame[5] != request_sequence or frame[6] != request_function:
        raise ProtocolError("response does not match request")

    return Status(
        request_sequence=frame[5],
        request_function=frame[6],
        result=frame[7],
        system_state=frame[8],
        joystick_state=frame[9],
        upload_state=frame[10],
        queue_ready_mask=frame[11],
        warning_mask=frame[12],
        fault_mask=frame[13],
        active_flags=frame[14],
        joystick_epoch=int.from_bytes(frame[15:17], "little"),
        upload_epoch=int.from_bytes(frame[17:19], "little"),
        response_sequence=frame[19],
    )


def parse_extended_response(frame: bytes) -> tuple[bytes, int]:
    """Validate an extended reply and return its payload and sequence."""
    if len(frame) < 7:
        raise ProtocolError("extended response is shorter than 7 bytes")
    if frame[:2] != HEADER or frame[2] != DEVICE_ID:
        raise ProtocolError("extended response header or device ID mismatch")
    if frame[3] != EXTENDED_RESPONSE_FUNCTION:
        raise ProtocolError("extended response function mismatch")
    data_length = frame[4]
    if data_length > 64 or len(frame) != 7 + data_length:
        raise ProtocolError("extended response data length mismatch")
    if checksum(frame[:-1]) != frame[-1]:
        raise ProtocolError("extended response checksum mismatch")
    return frame[5:5 + data_length], frame[-2]


def parse_csr_response(frame: bytes, transaction_id: int, request_function: int,
                       offset: int) -> CsrResponse:
    """Decode a CSR reply and verify the transaction and address."""
    data, response_sequence = parse_extended_response(frame)
    if len(data) != 14:
        raise ProtocolError(f"CSR response data length {len(data)} != 14")
    response = CsrResponse(
        transaction_id=int.from_bytes(data[0:4], "little"),
        result=data[4],
        request_function=data[5],
        space=data[6],
        flags=data[7],
        offset=int.from_bytes(data[8:10], "little"),
        value=int.from_bytes(data[10:14], "little"),
        response_sequence=response_sequence,
    )
    if (response.transaction_id != transaction_id or
            response.request_function != request_function or
            response.space != 0 or response.offset != offset):
        raise ProtocolError("CSR response does not match request")
    return response


def parse_module_status(frame: bytes, request_sequence: int) -> dict:
    """Decode and validate an ABI1 MODULE_STATUS reply."""
    if len(frame) > 3 and frame[3] == RESPONSE_FUNCTION:
        legacy = parse_response(frame, FUNCTIONS["module-status"], request_sequence)
        raise ProtocolError("incompatible PS: MODULE_STATUS ABI1 required; legacy reply " + legacy.result_name)
    data, response_sequence = parse_extended_response(frame)
    if (len(data) != 64 or tuple(data[1:4]) != (1, request_sequence, FUNCTIONS["module-status"]) or
            data[4] & ~7 or any(data[56:64])):
        raise ProtocolError("incompatible MODULE_STATUS layout/ABI or request mismatch")
    if data[0] != 0:
        raise ProtocolError(f"MODULE_STATUS failed: result=0x{data[0]:02X}")
    if data[9] != data[8] & 0xF3:
        raise ProtocolError("MODULE_STATUS image fault mapping mismatch")
    names = ("result", "status_abi", "request_sequence", "request_function", "validity",
             "motor_lifecycle", "motor_phase", "motor_pending_opcode", "pl_fault_mask",
             "image_blocking_fault", "pl_warning_mask", "upload_state", "queue_ready_mask",
             "active_flags", "motor_mode", "motor_result")
    result = dict(zip(names, data[:16]))
    words = ("run_snapshot_generation", "run_state_raw", "run_flags_raw", "queue_status_raw",
             "warning_fault_raw", "motor_fault_raw", "motor_errno", "motor_link_mask",
             "motor_operation_tag", "motor_operation_generation")
    result.update({name: int.from_bytes(data[16+i*4:20+i*4], "little") for i, name in enumerate(words)})
    result["response_sequence"] = response_sequence
    return result


def require_image_status(status: dict) -> dict:
    """Image policy uses only the run/QDMA snapshot, never legacy mixed faults."""
    if status.get("status_abi") != 1 or status.get("validity", 0) & 5 != 5:
        raise ProtocolError("MODULE_STATUS requires valid run and QDMA snapshots")
    if status["image_blocking_fault"] != status["pl_fault_mask"] & 0xF3:
        raise ProtocolError("MODULE_STATUS image fault mapping mismatch")
    return status


class Client:
    """Send scoped UDP requests to one SensorHub endpoint."""

    def __init__(self, host: str, port: int = 6000, timeout: float = 0.5) -> None:
        self.address = (socket.gethostbyname(host), port)
        self.timeout = timeout

    def _exchange(self, function: int, sequence: int, data: bytes | None = None,
                  attempts: int = 1) -> bytes:
        request = build_request(function, sequence, data)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
            udp.settimeout(self.timeout)
            last_error: Exception | None = None
            for _ in range(attempts):
                try:
                    udp.sendto(request, self.address)
                    response, peer = udp.recvfrom(256)
                    if peer != self.address:
                        raise ProtocolError(f"response peer {peer!r} != {self.address!r}")
                    return response
                except (OSError, ProtocolError) as exc:
                    last_error = exc
            raise ProtocolError(f"UDP request failed: {last_error}")

    def command(self, function: int, sequence: int) -> Status:
        """Send an image run-control command and decode the reply."""
        if function not in (FUNCTIONS["status"], FUNCTIONS["start"],
                            FUNCTIONS["stop"], FUNCTIONS["clear"]):
            raise ProtocolError("not an image run-control command")
        return parse_response(self._exchange(function, sequence), function, sequence)

    def module_status(self, sequence: int) -> dict:
        """Fetch the extended module status snapshot."""
        function = FUNCTIONS["module-status"]
        return parse_module_status(self._exchange(function, sequence), sequence)

    def csr_command(self, sequence: int, transaction_id: int, offset: int,
                    value: int | None = None) -> CsrResponse:
        """Read or write one CSR and confirm the matching transaction."""
        function = FUNCTIONS["csr-read" if value is None else "csr-write"]
        data = transaction_id.to_bytes(4, "little") + b"\x00\x00" + offset.to_bytes(2, "little")
        if value is not None:
            data += value.to_bytes(4, "little")
        # Preserve the same socket, request sequence and transaction ID on retry.
        response = self._exchange(function, sequence, data, attempts=2)
        return parse_csr_response(response, transaction_id, function, offset)
