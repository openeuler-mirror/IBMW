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

"""Verify that a second manager cannot replace a live control socket."""

import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile


def main(manager):
    """Check the rejection and reconnect to the original socket."""
    with tempfile.TemporaryDirectory(prefix="dma-manager-socket-") as directory:
        path = str(Path(directory) / "manager.sock")
        with socket.socket(socket.AF_UNIX) as owner:
            owner.bind(path)
            owner.listen(1)
            identity = os.stat(path).st_ino
            result = subprocess.run(
                [manager, "--config", "unused", "--broker-socket", "unused",
                 "--control-socket", path], capture_output=True, text=True, timeout=10, check=False)
            assert result.returncode == 1, result
            assert "cannot create exclusive manager socket" in result.stderr, result.stderr
            assert os.stat(path).st_ino == identity
            with socket.socket(socket.AF_UNIX) as client:
                client.connect(path)
                connection, _ = owner.accept()
                connection.close()
    print("PASS duplicate manager preserves the live owner's control socket")


if __name__ == "__main__":
    main(sys.argv[1])
