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

"""Minimal Profile6 image-upload control. No actuator or automatic CLEAR API."""
import argparse
from contextlib import contextmanager, nullcontext
from dataclasses import asdict
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import sys
import threading
import time


class ControlError(RuntimeError):
    """A board state, reply, or command violates the image-control contract."""


class PsCommandError(ControlError):
    """A definite PS rejection, distinct from an unknown UDP outcome."""
    def __init__(self, command, result, result_name):
        super().__init__(f"PS {command!s}: {result_name!s}")
        self.command, self.result = command, result


def _load_sibling(name):
    # The launcher uses Python -I, so the sibling directory is not on sys.path.
    path = Path(__file__).resolve().with_name(name + ".py")
    spec = importlib.util.spec_from_file_location(f"{__name__}.{name}", path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


_profile = _load_sibling("protocol_reference")
_udp = _load_sibling("udp_reference")


class ImageIo:
    """Exchange image-control requests and allow only image register writes."""

    # Only image enable and RAW HostArm registers may be written.
    PAIR_ENABLE = frozenset((0x100, 0x200, 0x300))
    HOST_WRITES = frozenset(0xF40 + q * 0x20 + offset
                            for q in range(3) for offset in (0, 4, 8, 0x10))

    def __init__(self, protocol, client,
                 sequence_file="/run/sensorhub-udp-ctl.seq",
                 transaction_file="/run/sensorhub-udp-ctl.txid"):
        self.protocol, self.client = protocol, client
        self.sequence_file, self.transaction_file = Path(sequence_file), Path(transaction_file)
        self.lock = threading.RLock()
        self.last_reply = None

    def _csr(self, address, value=None):
        with self.lock:
            reply = self.client.csr_command(
                self.protocol.allocate_sequence(self.sequence_file),
                self.protocol.allocate_transaction(self.transaction_file), address, value)
        expected_flags = 1 if value is None else 2
        if reply.result != 0 or reply.flags != expected_flags:
            raise ControlError(f"CSR 0x{address:03X} failed: result={reply.result} flags={reply.flags}")
        return reply.value

    def read(self, address):
        """Read one control/status register."""
        return self._csr(address)

    def write(self, address, value):
        """Write a permitted image register after validating the value."""
        if address not in self.PAIR_ENABLE | self.HOST_WRITES:
            raise ControlError(f"write outside image register allowlist: {address:#x}")
        if address in self.PAIR_ENABLE and value != self.read(address) | 1:
            raise ControlError("image enable must preserve every other control bit")
        for q in range(3):
            base = 0xF40 + q * 0x20
            if address == base and value != 6:
                raise ControlError("HostArm profile must be 6")
            if address == base + 8 and value not in (1, 2):
                raise ControlError("only image HostArm/disarm commands are permitted")
        self._csr(address, value)

    def _request(self, name):
        with self.lock:
            seq = self.protocol.allocate_sequence(self.sequence_file)
            return self.client.command(self.protocol.FUNCTIONS[name], seq)

    def command(self, name):
        """Send status, start, or stop and retain the latest PS reply."""
        if name not in ("status", "start", "stop"):
            raise ControlError(f"command is not allowed: {name}")
        reply = self._request(name)
        self.last_reply = asdict(reply)
        if reply.result not in (0, 1, 2):
            result_name = self.protocol.RESULT_NAMES.get(reply.result, f"{reply.result:#x}")
            raise PsCommandError(name, reply.result, result_name)
        return self.last_reply

    def module_status(self):
        """Return the validated ABI1 run and QDMA snapshots."""
        with self.lock:
            seq = self.protocol.allocate_sequence(self.sequence_file)
            return self.protocol.require_image_status(self.client.module_status(seq))

    def cold_clear(self):
        """Clear the boot fault after the caller proves cold-start quiescence."""
        reply = self._request("clear")
        if reply.result not in (0, 1, 2):
            raise ControlError("PS rejected cold CLEAR: " + repr(reply))
        return asdict(reply)


class HostControl:
    """Check image prerequisites and sequence host-side control operations."""

    def __init__(self, io, timeout=8.0):
        self.io, self.timeout = io, timeout
        self.profile = _profile.profile_spec()

    def start_upload(self, ready_timeout=10.0):
        """Wait for the PS source-session gate; keep armed readers in place.

        Only an explicit HOST_NOT_READY rejection is safe to retry here. UDP
        timeouts and other failures retain the existing stop/drain handling.
        Each call to command allocates a fresh request sequence, so a cached
        not-ready reply cannot hide a newly prepared RK source session.
        """
        deadline = time.monotonic() + ready_timeout
        while True:
            try:
                self.io.command("start")
                break
            except PsCommandError as exc:
                if exc.command != "start" or exc.result != 0x23:
                    raise
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise
                time.sleep(min(.1, remaining))
        return self.wait_upload(2)

    def image_status(self):
        """Check the PS ABI, snapshot validity, and image fault mask."""
        query = getattr(self.io, "module_status", None)
        if query is None:
            raise ControlError("incompatible PS/control interface: MODULE_STATUS ABI1 required")
        status = query()
        if status.get("status_abi") != 1 or status.get("validity", 0) & 5 != 5:
            raise ControlError("MODULE_STATUS requires valid run and QDMA snapshots")
        if status["image_blocking_fault"] != status["pl_fault_mask"] & 0xF3:
            raise ControlError("MODULE_STATUS image fault mapping mismatch")
        return status

    def transport(self):
        """Return the current transport epoch while the transport is valid."""
        word = self.io.read(0xF20)
        if word & 0xC0000000:
            raise ControlError(f"transport not ready or sequence exhausted: 0x{word:08X}")
        return word & 0xFFFF

    def preflight(self, required_queue_mask=0x18, cold_start=False):
        """Validate the profile and take a stable snapshot of unarmed owners."""
        before = self.transport()
        try:
            selected = _profile.profile_spec(self.io.read(0xF00))
        except _profile.ProtocolError as exc:
            raise ControlError(str(exc)) from exc
        expected = selected.capabilities
        actual = {a: self.io.read(a) for a in expected}
        mismatches = [f"0x{a:03X}=0x{actual[a]:X} expected 0x{v:X}"
                      for a, v in expected.items() if actual[a] != v]
        if mismatches:
            raise ControlError("r0.10 capability mismatch: " + "; ".join(mismatches))
        self.profile = selected
        ps = self.io.command("status")
        modules = self.image_status()
        if cold_start:
            # Only the explicit empty-PF cold bootstrap may acknowledge a boot
            # fault. Queue setup proves emptiness before it issues CLEAR.
            if (modules["upload_state"] not in (0, 15) or
                    modules["active_flags"] & 3 or modules["queue_ready_mask"]):
                raise ControlError(
                    "cold start requires U OFF/FAULT, no active engines or ready queues: " + str(modules)
                )
        # RAW ready bits are Host ARM/epoch predicates in the product RTL,
        # not queue-credit bits. This preflight requires unarmed RAW owners;
        # only CAN Q3/Q4 can already be ready before ARM (and after DISARM).
        elif (modules["upload_state"] != 0 or modules["image_blocking_fault"] or
              modules["queue_ready_mask"] & 0x07 or
              modules["queue_ready_mask"] & required_queue_mask != required_queue_mask):
            raise ControlError(
                "require upload OFF, no image-blocking PL faults, RAW unarmed and "
                f"CAN ready mask 0x{required_queue_mask:X}; actual={modules}"
            )
        arms = self._clean_host_arms()
        if self.transport() != before:
            raise ControlError("epoch changed during preflight")
        return {"epoch": before, "arms": arms, "ps": ps, "modules": modules, "profile": selected.profile,
                "capabilities": {f"0x{k:03X}": v for k, v in actual.items()}}

    def _clean_host_arms(self):
        arms = []
        for qid in range(3):
            base = 0xF40 + qid * 0x20
            status = self.io.read(base + 0x0C)
            error = self.io.read(base + 0x1C)
            if status != 0 or error:
                raise ControlError(
                    f"Q{qid} Host state not clean: status=0x{status:X} error={error}; "
                    "previous session requires explicit recovery"
                )
            seq = self.io.read(base + 0x14)
            if seq == 0xFFFFFFFF:
                raise ControlError(f"Q{qid} sequence exhausted")
            arms.append({"qid": qid, "next_record": seq, "status": status, "error": error})
        return arms

    def host_command(self, qid, epoch, next_record, arm):
        """Arm or disarm one image queue and verify the matching ACK."""
        if self.transport() != epoch:
            raise ControlError("epoch changed before Host ARM command")
        base = 0xF40 + qid * 0x20
        old_ack = self.io.read(base + 0x18)
        self.io.write(base, self.profile.profile)
        self.io.write(base + 4, epoch)
        self.io.write(base + 0x10, next_record)
        self.io.write(base + 8, 1 if arm else 2)
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            ack = self.io.read(base + 0x18)
            status = self.io.read(base + 0x0C)
            if ack != old_ack and not status & 2:
                error = self.io.read(base + 0x1C)
                if status & 4 or error:
                    action = "ARM" if arm else "DISARM"
                    raise ControlError(f"Q{qid} Host {action} rejected: error={error}")
                if bool(status & 1) != arm:
                    raise ControlError("Host command ACK disagrees with armed state")
                if self.transport() != epoch:
                    raise ControlError("epoch changed while waiting for Host command ACK")
                return
            time.sleep(0.002)  # Control-only bounded ACK polling, never a data-path delay.
        raise ControlError(f"Q{qid} Host command ACK timeout; command outcome unknown")

    def image_preflight(self, expected_configuration=None, require_enabled=False):
        """Read the live-image prerequisites; queue bootstrap remains separate."""
        modules = self.image_status()
        if modules["image_blocking_fault"]:
            raise ControlError("image-blocking PL fault: " + str(modules))
        run = self.io.read(0x024)
        # U OFF, current core/physical quiet, and a valid QDMA snapshot. These
        # predicates are stable in the stopped phase, unlike its generation.
        if run & 0x1C000 != 0x1C000 or run & 0x300F00:
            raise ControlError(f"image start requires U OFF and core/QDMA physical quiescence: 0x{run:X}")
        ready, config_status = self.io.read(0x838), self.io.read(0x840)
        if ready != 7 or config_status & 0x0F:
            raise ControlError(
                f"three active, idle Plan configurations required: ready=0x{ready:X} status=0x{config_status:X}"
            )
        pairs = [self._pair_readiness(pair, expected_configuration, require_enabled) for pair in range(3)]
        return {"run_status": run, "config_status": config_status, "pairs": pairs, "modules": modules}

    def _pair_readiness(self, pair, expected_configuration, require_enabled):
        source = self.io.read(0xFA0 + pair * 0x20)
        generation = self.io.read(0x8CC + pair * 4)
        calibration = self.io.read(0x910 + pair * 0x40)
        session = self.io.read(0xFBC + pair * 0x20)
        control = self.io.read(0x100 + pair * 0x100)
        # All four slots must be free and the producer must have opened its source session.
        if source & 0x17CF != 0x8F or not session:
            raise ControlError(f"pair{pair} SourceV3 not READY/free: status=0x{source:X} session={session}")
        if not generation or not calibration:
            raise ControlError(f"pair{pair} has no active configuration identity")
        if expected_configuration is not None:
            expected_generation, expected_calibrations = expected_configuration
            if (generation, calibration) != (expected_generation, expected_calibrations[pair]):
                raise ControlError(f"pair{pair} active configuration does not match requested generation/calibration")
        if require_enabled and not control & 1:
            raise ControlError(f"pair{pair} processing enable is still clear")
        return {"pair": pair, "source_status": source, "source_session": session,
                "generation": generation, "calibration": calibration, "control": control}

    def prepare_images(self, epoch, expected_configuration=None):
        """Enable the three configured pairs while upload is stopped."""
        before = self.image_preflight(expected_configuration)
        if self.transport() != epoch:
            raise ControlError("epoch changed before enabling image pairs")
        # Repeat the stable OFF/quiet check immediately before the writes.
        run = self.io.read(0x024)
        if run & 0x1C000 != 0x1C000 or run & 0x300F00:
            raise ControlError("run state changed before enabling image pairs")
        for pair in before["pairs"]:
            if not pair["control"] & 1:
                self.io.write(0x100 + pair["pair"] * 0x100, pair["control"] | 1)
        after = self.image_preflight(expected_configuration, require_enabled=True)
        if self.transport() != epoch:
            raise ControlError("epoch changed while enabling image pairs")
        for old, new in zip(before["pairs"], after["pairs"]):
            if any(old[k] != new[k] for k in ("source_session", "generation", "calibration")):
                raise ControlError("image configuration/source session changed during preparation")
            if new["control"] != old["control"] | 1:
                raise ControlError("pair control readback changed unrelated bits")
        return {"before": before, "after": after}

    def wait_upload(self, target):
        """Wait for a run-control state and, if running, all ready queues."""
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            status = self.image_status()
            if status["image_blocking_fault"] or status["upload_state"] == 15:
                raise ControlError("PS image run-control fault: " + str(status))
            if status["upload_state"] == target:
                if target == 2 and status["queue_ready_mask"] & 0x1F != 0x1F:
                    # RUNNING and the queue-ready snapshot can settle on different polls.
                    time.sleep(0.02)
                    continue
                return status
            time.sleep(0.02)
        raise ControlError(f"PS upload transition timeout, wanted state {target}")

    def next_records(self, epoch):
        """Read the next sequence on each queue without crossing an epoch."""
        if self.transport() != epoch:
            raise ControlError("epoch changed during drain")
        records = [self.io.read(0xF54 + p * 0x20) for p in range(3)]
        if self.transport() != epoch:
            raise ControlError("epoch changed during NEXT_RECORD snapshot")
        return records


def make_host(ps):
    """Construct an image controller for a SensorHub PS address."""
    return HostControl(ImageIo(_udp, _udp.Client(ps)))


class ImageControl:
    """Persist and validate the lifecycle of one image-upload session."""

    def __init__(self, host, state_file, ps, timeout=10):
        self.host, self.state_file, self.ps, self.timeout = host, Path(state_file), ps, timeout

    def save(self, state):
        """Replace the session file atomically with its new state."""
        self.state_file.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.state_file.with_suffix(".tmp")
        temporary.write_text(json.dumps(state, indent=2), encoding="utf-8")
        temporary.replace(self.state_file)

    def state(self):
        """Read session state and reject a different board, profile, or epoch."""
        state = json.loads(self.state_file.read_text(encoding="utf-8"))
        if state.get("ps") != self.ps or state.get("profile") != 6:
            raise ControlError("session belongs to another board or protocol")
        if self.host.transport() != state["epoch"]:
            raise ControlError("session epoch changed; refuse stale image commands")
        return state

    def status(self):
        """Query live status with a diagnostic if images are not ready."""
        result = {"profile": self.host.io.read(0xF00),
                  "epoch": self.host.transport(), "modules": self.host.image_status(),
                  "legacy_status": self.host.io.command("status"),
                  "actuator_commands_available": False}
        try:
            result["image_readiness"] = self.host.image_preflight()
        except (RuntimeError, OSError, ValueError) as error:
            result["image_readiness_error"] = str(error)
        return result

    def require_stopped(self):
        """Verify upload is stopped, motors are OFF, and images are fault-free."""
        status = self.host.image_status()
        if (status["upload_state"] != 0 or status["active_flags"] & 3 or
                status["image_blocking_fault"] or status.get("motor_mode") != 0):
            raise ControlError(f"image setup requires upload stopped, no image fault and motor OFF: {status}")
        return status

    def prepare(self):
        """Enable image pairs and arm the three queues with recovery state."""
        if self.state_file.exists() and self.state().get("phase") != "stopped":
            raise ControlError("this session already exists; stop it before preparing again")
        self.require_stopped()
        baseline = self.host.preflight(required_queue_mask=0x18)
        if baseline.get("profile") != 6:
            raise ControlError("Profile6 is required")
        epoch = baseline["epoch"]
        state = {"ps": self.ps, "profile": 6, "epoch": epoch, "phase": "preparing",
                 "armed": [], "attempted": [], "baseline": baseline}
        self.save(state)
        try:
            state["image_enable"] = self.host.prepare_images(epoch)
            for qid in range(3):
                state["attempted"].append(qid)
                self.save(state)
                self.host.host_command(qid, epoch, baseline["arms"][qid]["next_record"], True)
                state["armed"].append(qid)
                self.save(state)
            state["phase"] = "prepared"
            self.save(state)
            return state
        except BaseException:
            state["phase"] = "prepare_failed"
            self.save(state)
            raise

    def wait_upload(self, target):
        """Wait for the target upload state while enforcing motor OFF."""
        deadline = time.monotonic() + self.timeout
        while True:
            status = self.host.image_status()
            if status["motor_mode"] != 0:
                raise ControlError("motor mode changed; image-only session aborted")
            if status["upload_state"] == target:
                if target == 2 and (status["image_blocking_fault"] or status["queue_ready_mask"] & 7 != 7):
                    raise ControlError(f"image upload is not healthy: {status}")
                return status
            if status["image_blocking_fault"] or status["upload_state"] == 15:
                raise ControlError(f"image run-control fault: {status}")
            if time.monotonic() >= deadline:
                raise ControlError(f"upload did not reach state {target}; command outcome must be inspected")
            time.sleep(0.02)

    def start(self):
        """Start the previously prepared image session."""
        state = self.state()
        if state["phase"] != "prepared":
            raise ControlError("start requires this session's completed prepare")
        self.require_stopped()
        self.host.image_preflight(require_enabled=True)
        for qid in range(3):
            if self.host.io.read(0xF4C + qid * 0x20) != 1:
                raise ControlError(f"Q{qid} HostArm is not stable")
        state["phase"] = "start_requested"
        self.save(state)
        self.host.start_upload(ready_timeout=self.timeout)
        status = self.wait_upload(2)
        state.update(phase="running", start_reply=self.host.io.last_reply, running_status=status)
        self.save(state)
        return state

    def stop(self):
        """Stop upload and disarm queues in reverse order."""
        state = self.state()
        status = self.host.image_status()
        if status["motor_mode"] != 0:
            raise ControlError("image tool cannot stop an external motor session")
        if state["phase"] == "stopped":
            if status["upload_state"] != 0:
                raise ControlError("a different upload session has started")
            return state
        if status["upload_state"] != 0 or state["phase"] in ("start_requested", "running"):
            state["stop_reply"] = self.host.io.command("stop")
        stopped = self.wait_upload(0)
        for qid in reversed(state["attempted"]):
            next_record = self.host.io.read(0xF54 + qid * 0x20)
            self.host.host_command(qid, state["epoch"], next_record, False)
        state.update(phase="stopped", stopped_status=stopped,
                     next_records=self.host.next_records(state["epoch"]))
        self.save(state)
        return state


@contextmanager
def _mutation_lock(parser):
    if os.geteuid() != 0:
        parser.error("mutations require the hardware test owner")
    with open("/run/sensorhub-fork-session.lock", "a", encoding="ascii") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            parser.error("another hardware session owns the board")
        yield


def main():
    """Run a status query or an exclusively owned upload command."""
    root = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("status", "prepare", "start", "stop"))
    parser.add_argument("--ps", default="192.168.12.60")
    parser.add_argument("--state", type=Path, default=root / "state/image_control_session.json")
    args = parser.parse_args()
    with nullcontext() if args.command == "status" else _mutation_lock(parser):
        host = make_host(args.ps)
        control = ImageControl(host, args.state, args.ps)
        try:
            result = getattr(control, args.command)()
            print(json.dumps({"ok": True, "command": args.command, "result": result}, indent=2))
        except Exception as error:
            print(json.dumps({"ok": False, "command": args.command, "error": str(error)}), file=sys.stderr)
            raise SystemExit(1) from error


if __name__ == "__main__":
    main()
