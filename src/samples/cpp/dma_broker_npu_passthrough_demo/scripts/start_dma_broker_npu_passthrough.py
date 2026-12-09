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

"""Explicit Profile6 acceptance using this repository's build artifacts."""
import argparse
import ctypes
from dataclasses import dataclass
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import signal
import socket
import subprocess
import sys
import tempfile
import time
import traceback

sys.dont_write_bytecode = True
DEMO_ROOT = Path(__file__).resolve().parents[1]
QDMA_BIN = Path('selfdev/dma_broker/drivers/qdma/_build/bin')


def build_artifacts(build):
    """Resolve and validate the files required from this build directory."""
    build = build.resolve()
    paths = {name: (build / name).resolve() for name in
             ('dma-broker', 'dma-data-manager', 'dma_broker_npu_passthrough_app',
              'libibmw_dma_broker_transport.so', 'cfg/broker.toml',
              'cfg/fpga_publisher_manager.toml', 'cfg/dma_broker_npu_passthrough_cfg.yaml')}
    if any(not path.is_file() or not path.is_relative_to(build) for path in paths.values()):
        raise RuntimeError('build this repository first; artifacts must remain in its build directory')
    return paths


def command(argv, check=True):
    """Log a command and its output before enforcing its exit status."""
    argv = list(map(str, argv))
    done = subprocess.run(argv, capture_output=True, text=True, timeout=90, check=False)
    print('+', shlex.join(argv), done.stdout, done.stderr, flush=True)
    if check:
        done.check_returncode()
    return done


def fields(reply):
    """Parse an OK reply into a dictionary of integer status fields."""
    if not reply.startswith('OK '):
        raise RuntimeError(reply)
    return {key: int(value) for key, value in
            (part.split('=', 1) for part in reply.split()[1:])}


def reclaimed(reply):
    """Verify that every pool has been freed and detached from DMA."""
    values = fields(reply)
    for qid in range(5):
        for name, expected in (('free', 8), ('loaned', 0), ('refs', 0),
                               ('quarantine', 0), ('authorized', 0), ('attached', 0),
                               ('dma_users', 0), ('registered', 1), ('invalidated', 0)):
            if values.get(f'q{qid}_{name}') != expected:
                raise RuntimeError(f'pool not reclaimed: q{qid}_{name}')
    return values


def control(path, message):
    """Send one command to an owned UNIX socket and require an OK reply."""
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(45)
        client.connect(str(path))
        client.sendall((message + '\n').encode())
        data = bytearray()
        while not data.endswith(b'\n'):
            block = client.recv(65536)
            if not block:
                raise RuntimeError('control connection closed: ' + message)
            data.extend(block)
    reply = data.decode().strip()
    if not reply.startswith('OK'):
        raise RuntimeError(reply)
    print(message, reply, flush=True)
    return reply


class Child:
    """An owned subprocess whose readiness markers are written to a log."""

    def __init__(self, argv, path, *, env=None, cwd=None):
        self.path = path
        # The child retains its own descriptor; the parent only reads the log.
        with self.path.open('w', encoding='utf-8') as stream:
            # Popen's context would wait here; ordered teardown owns the wait.
            # pylint: disable-next=consider-using-with
            self.process = subprocess.Popen(list(map(str, argv)), stdin=subprocess.DEVNULL,
                                            stdout=stream, stderr=subprocess.STDOUT,
                                            text=True, env=env, cwd=cwd)

    def text(self):
        """Read progress from the child log without failing on bad bytes."""
        return self.path.read_text(encoding='utf-8', errors='replace')

    def wait_ready(self, marker, timeout=90):
        """Wait for a log marker, failing if the child exits or times out."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if marker in self.text():
                return
            if self.process.poll() is not None:
                raise RuntimeError(self.path.name + ' exited before ' + marker)
            time.sleep(.1)
        raise TimeoutError(self.path.name + ' ' + marker)


def receive_for(host, owner, manager, receiver, seconds):
    """Observe the three children and board state throughout capture."""
    begin = time.monotonic()
    while True:
        if any(child.process.poll() is not None for child in (owner, manager, receiver)):
            raise RuntimeError('broker, manager or receiver exited during capture')
        if 'THREE_ERROR' in receiver.text():
            raise RuntimeError('receiver failed during capture')
        elapsed = time.monotonic() - begin
        if elapsed >= seconds:
            return elapsed
        status = host.image_status()
        if status['upload_state'] != 2 or status['image_blocking_fault'] or status['motor_mode'] != 0:
            raise RuntimeError('unexpected board state: ' + repr(status))
        time.sleep(min(.2, seconds - elapsed))


def stop_receiver(receiver, manager_socket, timeout=30):
    """Prove frame references are drained before signaling the receiver."""
    reply = None
    if receiver.process.poll() is None:
        end = time.monotonic() + timeout
        while True:
            if receiver.process.poll() is not None:
                raise RuntimeError('receiver exited before queues drained')
            reply = control(manager_socket, 'STATUS')
            status = fields(reply)
            if status.get('running') != 0:
                raise RuntimeError('stop QDMA before signaling receiver')
            # Each unpublished DMA loan owns one reference until UNBIND. Only
            # references beyond those loans belong to queued/received frames.
            try:
                drained = all(status[f'q{qid}_refs'] == status[f'q{qid}_loaned'] >= 0
                              for qid in range(5))
            except KeyError as error:
                raise RuntimeError('missing queue drain counters') from error
            if drained:
                break
            if time.monotonic() >= end:
                raise TimeoutError('receiver queues did not drain; resources retained')
            time.sleep(.1)
        receiver.process.send_signal(signal.SIGTERM)
    return reply, receiver.process.wait(timeout=90)


def _matches_pf(pci, queues):
    return ((pci / 'driver').resolve().name == 'qdma-pf' and
            int((pci / 'qdma/qmax').read_text(encoding='ascii')) == queues and
            int((pci / 'vendor').read_text(encoding='ascii'), 0) == 0x10ee and
            int((pci / 'device').read_text(encoding='ascii'), 0) == 0x9038)


def cold_bootstrap(host, dma_ctl):
    """Clear only after proving the PF is empty and the board is quiescent."""
    listing = command([dma_ctl, 'qdma01000', 'q', 'list', '0', '5'])
    if 'No active H2C/C2H queue found' not in listing.stdout + listing.stderr:
        raise RuntimeError('cold CLEAR requires a proven empty PF')
    devices = command([dma_ctl, 'dev', 'list'], check=False)
    # Vendor dev-list can return 255 for an unavailable optional VF query.
    rows = [line for line in devices.stdout.splitlines() if line.strip()]
    match = re.fullmatch(r'\s*qdma01000\s+0000:01:00\.0\s+max QP:\s*(\d+),\s*0~(\d+)\s*',
                         rows[0]) if len(rows) == 1 else None
    pci = Path('/sys/bus/pci/devices/0000:01:00.0')
    if devices.returncode not in (0, 255) or devices.stderr.strip() or not match:
        raise RuntimeError('cold CLEAR PF identity/binding/allocation mismatch')
    if int(match[1]) < 5 or int(match[2]) != int(match[1]) - 1 or not _matches_pf(pci, int(match[1])):
        raise RuntimeError('cold CLEAR PF identity/binding/allocation mismatch')
    before = host.preflight(required_queue_mask=0, cold_start=True)
    run = host.io.read(0x024)
    sources = [{'status': host.io.read(0xFA0 + pair * 0x20),
                'session': host.io.read(0xFBC + pair * 0x20)} for pair in range(3)]
    if (before['modules']['motor_mode'] != 0 or run & 0x1C000 != 0x1C000 or
            run & 0x300F00 or
            any(s['status'] & 0x17CF != 0x8F or not s['session'] for s in sources)):
        raise RuntimeError('cold CLEAR requires physical quiescence and free source slots')
    reply = host.io.cold_clear()
    end = time.monotonic() + 8
    while True:
        status = host.image_status()
        if status['motor_mode'] != 0:
            raise RuntimeError('motor mode changed during cold bootstrap')
        if not (status['upload_state'] or status['image_blocking_fault'] or
                status['active_flags'] & 3 or status['queue_ready_mask']):
            break
        if time.monotonic() >= end:
            raise RuntimeError('cold CLEAR did not reach image-fault-free idle')
        time.sleep(.1)
    return {'empty_pf': listing.stdout + listing.stderr, 'allocation': devices.stdout,
            'before': before, 'run_state_raw': run, 'source_slots': sources,
            'reply': reply, 'after': host.preflight(required_queue_mask=0)}


def _load_upload_controller(root):
    spec = importlib.util.spec_from_file_location('fpga_upload_control', root / 'control.py')
    upload = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = upload
    spec.loader.exec_module(upload)
    return upload


def _npu_mapping(out):
    (out / 'npu_before.txt').write_text(command(['npu-smi', 'info']).stdout, encoding='utf-8')
    acl = ctypes.CDLL('libascendcl.so')
    if acl.aclInit(None) != 0:
        raise RuntimeError('ACL initialization failed')
    try:
        physical = ctypes.c_int32(-1)
        if acl.aclrtGetPhyDevIdByLogicDevId(0, ctypes.byref(physical)) != 0:
            raise RuntimeError('NPU logical/physical mapping query failed')
        return {'logical': 0, 'physical': physical.value}
    finally:
        if acl.aclFinalize() != 0:
            raise RuntimeError('ACL finalize failed')


def _staged_modules(source, report):
    drivers = source / 'selfdev/dma_broker/drivers'
    modules = (('dma_broker', drivers / 'dma_broker/dma_broker.ko'),
               ('qdma_pf', source / QDMA_BIN / 'qdma-pf.ko'))
    stage_parent = Path('/lib/modules') / os.uname().release / 'extra'
    stage_parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix='ibmw-pool-', dir=stage_parent))
    for name, path in modules:
        if command(['modinfo', '-F', 'vermagic', path]).stdout.split()[0] != os.uname().release:
            raise RuntimeError('module kernel mismatch: ' + name)
        target = stage / path.name
        command(['install', '-m', '0644', path, target])
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        if hashlib.sha256(target.read_bytes()).hexdigest() != digest:
            raise RuntimeError('module staging checksum mismatch')
        report[name] = {'path': str(path), 'loaded_from': str(target), 'sha256': digest}
    command(['restorecon', '-R', stage])
    return [(name, stage / path.name) for name, path in modules]


def _interrupted(number, _frame):
    raise KeyboardInterrupt(f'safe stop requested: {number}')


@dataclass(frozen=True)
class SessionNames:
    """Socket paths and shared-memory name owned by this run."""

    owner_socket: str
    manager_socket: str
    shm: str


class CaptureSession:  # pylint: disable=too-few-public-methods
    """Own one FPGA image capture; run is the only lifecycle entry point."""

    def __init__(self, args):
        self.args = args
        controller_root = args.controller.resolve(strict=True)
        upload = _load_upload_controller(controller_root)
        self.host = upload.make_host(args.ps)
        self.controller = upload.ImageControl(self.host, args.out / 'control_session.json', args.ps)
        self.result = {
            'passed': False, 'clean': False, 'full_engine_module_application': True,
            'model_loaded': False, 'motor_commands_sent': 0, 'seconds_requested': args.seconds,
            'source': str(args.source), 'build': str(args.build), 'controller': str(controller_root), 'children': {},
            'dma_ctl': {'path': str(args.dma_ctl), 'sha256': hashlib.sha256(args.dma_ctl.read_bytes()).hexdigest()},
        }
        self.children = {}
        self.loaded = []
        pid = os.getpid()
        self.names = SessionNames(f'/tmp/ibmw-pool-owner-{pid}.sock', f'/tmp/ibmw-pool-manager-{pid}.sock',
                                  f'/ibmw_pool_{pid}')

    def _save(self, phase):
        self.result['phase'] = phase
        temporary = self.args.out / 'result.json.tmp'
        temporary.write_text(json.dumps(self.result, indent=2), encoding='utf-8')
        temporary.replace(self.args.out / 'result.json')
        print('PHASE', phase, flush=True)

    def _preflight(self):
        self._save('read_only_preflight')
        self.result['initial_status'] = self.controller.status()
        if self.result['initial_status']['modules']['motor_mode'] != 0:
            raise RuntimeError('image-only acceptance requires motor OFF')
        self.host.preflight(required_queue_mask=0, cold_start=self.args.cold_bootstrap)
        for name in ('qdma_pf', 'dma_broker'):
            if Path('/sys/module', name).exists():
                raise RuntimeError('refuse replacement of existing module: ' + name)
        if Path('/sys/bus/pci/devices/0000:01:00.0/driver').exists():
            raise RuntimeError('refuse unbind of existing PCI owner')
        binaries = build_artifacts(self.args.build)
        self.result['artifacts'] = {
            name: {'path': str(path), 'sha256': hashlib.sha256(path.read_bytes()).hexdigest()}
            for name, path in binaries.items()
        }
        self.result['npu_mapping'] = _npu_mapping(self.args.out)
        return binaries

    def _load_drivers(self):
        self.result['modules'] = {}
        modules = _staged_modules(self.args.source, self.result['modules'])
        self._save('loading_new_qdma_and_broker_modules')
        for name, target in modules:
            options = ['sensorhub_raw3=1', 'broker_trace=0'] if name == 'qdma_pf' else []
            try:
                command(['insmod', target, *options])
            finally:
                if Path('/sys/module', name).exists():
                    self.loaded.append(name)
        qmax = Path('/sys/bus/pci/devices/0000:01:00.0/qdma/qmax')
        if int(qmax.read_text(encoding='ascii')) < 5:
            qmax.write_text('5\n', encoding='ascii')
        if self.args.cold_bootstrap:
            self._save('empty_pf_cold_bootstrap')
            self.result['cold_bootstrap'] = cold_bootstrap(self.host, self.args.dma_ctl)
        self.result['image_source_ready'] = self.host.image_preflight()

    def _launch(self, name, argv, env=None, cwd=None):
        child = Child(argv, self.args.out / (name + '.log'), env=env, cwd=cwd)
        self.children[name] = child
        self.result['children'][name] = child.process.pid
        return child

    def _start_stack(self, binaries):
        self._save('starting_new_broker_manager_and_engine')
        owner = self._launch(
            'owner', [binaries['dma-broker'], '--socket', self.names.owner_socket,
                      '--shm', self.names.shm, '--config', binaries['cfg/broker.toml']]
        )
        owner.wait_ready('OWNER_READY')
        registrations = [line for line in owner.text().splitlines() if line.startswith('POOL_DMA_READY ')]
        if len(registrations) != 5:
            raise RuntimeError('expected five registered DMA pools')
        self.result['pool_registrations'] = registrations
        manager = self._launch(
            'manager', [binaries['dma-data-manager'], '--broker-socket', self.names.owner_socket,
                        '--control-socket', self.names.manager_socket, '--config',
                        binaries['cfg/fpga_publisher_manager.toml']]
        )
        manager.wait_ready('MANAGER_READY')
        self._start_receiver(binaries)

    def _start_receiver(self, binaries):
        build = str(self.args.build)
        env = {**os.environ, 'DMA_BROKER_SOCKET_PATH': self.names.owner_socket}
        env['LD_LIBRARY_PATH'] = build + ':' + env.get('LD_LIBRARY_PATH', '')
        for key in ('LD_PRELOAD', 'RCLPY_SUBSCRIPTION_TAKE_TRACE', 'RCLPY_EXECUTOR_TRACE',
                    'RMW_DMA_DELIVERY_TRACE', 'RMW_DMA_PUBLISH_TRACE'):
            env.pop(key, None)
        receiver = self._launch(
            'receiver', [binaries['dma_broker_npu_passthrough_app'], '--config',
                         binaries['cfg/dma_broker_npu_passthrough_cfg.yaml']], env, self.args.out
        )
        for marker in ('THREE_SUBSCRIPTIONS_READY', 'FRAMEWORK_ENGINE_STARTED',
                       'FRAMEWORK_MODULE_SETUP_OK', 'FRAMEWORK_MODULE_RUN_OK'):
            receiver.wait_ready(marker, 180)
        maps = Path(f'/proc/{receiver.process.pid}/maps').read_text(encoding='utf-8')
        plugin_maps = [line for line in maps.splitlines() if 'libibmw_dma_broker_transport.so' in line]
        self.result['loaded_plugin_maps'] = plugin_maps
        if not plugin_maps or any(build not in line for line in plugin_maps):
            raise RuntimeError('receiver did not load the new in-tree plugin')

    def _capture(self):
        manager_socket = self.names.manager_socket
        self.result['manager_started'] = control(manager_socket, 'START')
        self._save('preparing_profile6_upload')
        self.result['control_prepare'] = self.controller.prepare()
        self.result['control_start'] = self.controller.start()
        receiver = self.children['receiver']
        for qid in range(3):
            receiver.wait_ready(f'FIRST_VALID_QUEUE {qid}', 15)
        self.result['manager_capture_begin'] = control(manager_socket, 'STATUS')
        capture_begin = time.monotonic()
        self._save('capture')
        receive_for(self.host, self.children['owner'], self.children['manager'], receiver, self.args.seconds)
        self.result['manager_capture_end'] = control(manager_socket, 'STATUS')
        self.result['capture_seconds'] = time.monotonic() - capture_begin
        before, after = map(fields, (self.result['manager_capture_begin'], self.result['manager_capture_end']))
        deltas = [after[f'q{q}_published'] - before[f'q{q}_published'] for q in range(5)]
        self.result['manager_capture_deltas'] = deltas
        if not all(count > 0 for count in deltas):
            raise RuntimeError('not all five queues published during capture')
        rates = [count / self.result['capture_seconds'] for count in deltas]
        self.result['manager_capture_fps'] = rates
        self.result['capture_scope'] = 'Manager publication deltas during the script-controlled measurement window'
        if not all(rate >= 25 for rate in rates[:3]):
            raise RuntimeError('image publication rate below 25 fps')
        self.result['capture_completed'] = True

    def _shutdown_owner(self, owner):
        end = time.monotonic() + 10
        while True:
            try:
                self.result['owner_shutdown'] = control(self.names.owner_socket, 'SHUTDOWN')
                break
            except RuntimeError:
                if time.monotonic() >= end:
                    raise
                time.sleep(.2)
        if owner.process.wait(timeout=30) != 0:
            raise RuntimeError('broker shutdown failed')
        Path('/dev/shm' + self.names.shm).unlink(missing_ok=True)

    def _teardown(self):
        manager = self.children.get('manager')
        receiver = self.children.get('receiver')
        owner = self.children.get('owner')
        manager_socket = self.names.manager_socket
        if self.controller.state_file.exists():
            self.result['control_stop'] = self.controller.stop()
        if manager and manager.process.poll() is None:
            self.result['manager_stopped'] = control(manager_socket, 'STOP')
        if receiver:
            self.result['receiver_drained'], self.result['receiver_exit'] = stop_receiver(receiver, manager_socket)
        if manager:
            if manager.process.poll() is not None:
                raise RuntimeError('manager exited before reclamation proof')
            self.result['all_pools_reclaimed'] = reclaimed(control(manager_socket, 'SHUTDOWN'))
            if manager.process.wait(timeout=30) != 0:
                raise RuntimeError('manager shutdown failed')
        if owner:
            self._shutdown_owner(owner)
        for name in reversed(self.loaded):
            command(['rmmod', name])
        self.loaded.clear()
        self.result['final_status'] = self.controller.status()
        final = self.result['final_status']['modules']
        if final['upload_state'] != 0 or final['motor_mode'] != 0:
            raise RuntimeError('board did not remain stopped')
        self.result['clean'] = True

    def _finalize_report(self):
        result = self.result
        result['remaining_owned_children'] = {
            name: child.process.pid
            for name, child in self.children.items() if child.process.poll() is None
        }
        summary = self.args.out / 'dma_broker_npu_passthrough_summary.json'
        if summary.exists():
            result['receiver'] = json.loads(summary.read_text(encoding='utf-8'))
        if 'receiver' in result and 'manager_stopped' in result:
            values, counts = fields(result['manager_stopped']), result['receiver'].get('counts', [])
            result['callback_counter_matches_manager'] = len(counts) == 3 and all(
                values[f'q{q}_published'] == counts[q] for q in range(3))
            result['minimum_frames_met'] = len(counts) == 3 and all(count >= 60 for count in counts)
            gaps = result['receiver'].get('sequence_gaps', [])
            result['no_sequence_gaps'] = len(gaps) == 3 and all(count == 0 for count in gaps)
            cleanup = result['receiver'].get('cleanup', {})
            result['npu_cleanup_completed'] = bool(
                cleanup.get('completed')
                and cleanup.get('remaining_buffers') == 0
                and cleanup.get('context_remaining') is False
            )
        result['passed'] = bool(
            result.get('capture_completed')
            and result['clean']
            and not result.get('error')
            and result.get('receiver_exit') == 0
            and result.get('receiver', {}).get('passed')
            and result.get('callback_counter_matches_manager')
            and result.get('minimum_frames_met')
            and result.get('no_sequence_gaps')
            and result.get('npu_cleanup_completed')
            and result.get('all_pools_reclaimed')
            and not result['remaining_owned_children']
        )
        self._save('complete' if result['passed'] else 'failed')

    def run(self):
        """Capture images and always attempt the ordered teardown."""
        signal.signal(signal.SIGINT, _interrupted)
        signal.signal(signal.SIGTERM, _interrupted)
        try:
            binaries = self._preflight()
            self._load_drivers()
            self._start_stack(binaries)
            self._capture()
        # At the session boundary, keep a report even on interruption.
        except BaseException:  # pylint: disable=broad-exception-caught
            self.result['error'] = traceback.format_exc()
            print(self.result['error'], flush=True)
        finally:
            self._save('safe_teardown')
            try:
                self._teardown()
            # If any teardown step fails or is interrupted, do not force cleanup.
            except BaseException:  # pylint: disable=broad-exception-caught
                self.result['cleanup_error'] = traceback.format_exc()
                print('RETAINED: do not force-kill Broker or unload resources', flush=True)
            self._finalize_report()
        return 0 if self.result['passed'] else 1


def main(args):
    """Validate parameters and hold the board lock for the full session."""
    if sys.platform != 'linux' or os.geteuid() != 0 or not args.run or not 10 <= args.seconds <= 60:
        raise RuntimeError('requires Linux, root, --run and 10..60 seconds')
    args.source, args.build, args.out = args.source.resolve(), args.build.resolve(), args.out.resolve()
    if args.dma_ctl is None:
        args.dma_ctl = args.source / QDMA_BIN / 'dma-ctl'
    args.dma_ctl = args.dma_ctl.resolve()
    if not args.dma_ctl.is_file() or not os.access(args.dma_ctl, os.X_OK):
        raise RuntimeError(f'dma-ctl not executable: {args.dma_ctl}; run selfdev/dma_broker/drivers/build_drivers.sh')
    if not (args.source / QDMA_BIN / 'qdma-pf.ko').is_file():
        raise RuntimeError('qdma-pf.ko not found; run selfdev/dma_broker/drivers/build_drivers.sh')
    args.out.mkdir(parents=True, exist_ok=False)
    with open('/run/sensorhub-fork-session.lock', 'a', encoding='ascii') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return CaptureSession(args).run()


def parse_arguments(argv=None):
    """Parse the hardware runner's command-line options."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run', action='store_true')
    parser.add_argument('--cold-bootstrap', action='store_true',
                        help='one CLEAR before queues exist, with empty-PF/quiescence checks')
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[5])
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--controller', type=Path, default=DEMO_ROOT / 'tools/dma_control')
    parser.add_argument('--dma-ctl', type=Path, help='override the dma-ctl built by build_drivers.sh')
    parser.add_argument('--ps', default='192.168.12.60')
    parser.add_argument('--seconds', type=int, default=60)
    return parser.parse_args(argv)


if __name__ == '__main__':
    raise SystemExit(main(parse_arguments()))
