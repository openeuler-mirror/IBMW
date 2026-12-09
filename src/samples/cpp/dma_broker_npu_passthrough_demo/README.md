# dma_broker_npu_passthrough_demo

[中文](README.zh.md)

This sample validates a **direct-to-NPU path for three image streams from
an FPGA to an IBMW subscriber**. The FPGA writes Q0-Q2 frames directly into
Ascend NPU HBM over PCIe QDMA, without staging the image data in CPU DDR.
The IBMW subscriber receives the HBM frames through DMA Broker.

## What this demo proves

- QDMA writes image data into Broker-managed HBM. The FPGA Publisher Manager
  publishes completed frames, and the IBMW Driver delivers them to the
  subscriber registered with `AttachDeviceFrames()`.
- The subscriber copies each frame into a separate HBM buffer (D2D) and
  returns the source Chunk after the copy completes. Each image is float32
  with shape `[1, 3, 224, 224]`.

## Hardware requirements

This sample requires the matching SensorHub FPGA hardware running
`Profile6` firmware, connected over PCIe to a host with an Ascend NPU.
It is not a generic demo for arbitrary QDMA-capable FPGA boards. The board
must implement the Profile6 upload-control protocol and the image queue and
frame layout configured for this sample.

The supplied configuration expects the QDMA device at PCI address
`0000:01:00.0` (device ID `10ee:9038`) and the board's upload-control
service at `192.168.12.60`. A deployment with a different hardware layout
requires corresponding changes to the host configuration and launch checks.

## Validated environment

The following combination passed the 60-second, three-stream FPGA test on
`npuh`:

| Component | Validated version or model |
| --- | --- |
| Host OS | openEuler 24.03 LTS-SP4 (AArch64) |
| Linux kernel | `6.6.0-159.4.3.154.oe2403sp4.aarch64` |
| Ascend NPU | Ascend 910B4-1 (logical device 0 for this run) |
| CANN Toolkit (`Ascend-cann-toolkit`) | `9.2.0-beta.1` |
| CANN operator package (`Ascend-cann-910b-ops`) | `9.2.0-beta.1` |
| Ascend driver (`Ascend910B-driver`) | `26.0.rc1` |
| NPU firmware | `7.7.0.10.220` |
| `npu-smi` | `26.0.rc1` |

These versions describe the tested setup, not minimum requirements.
The toolkit provides the ACL headers and `libascendcl.so`. The operator
package was installed on the test host and is not a separate build dependency
of this sample.

## Layout

| Path | Role |
| --- | --- |
| [`managed/subscriber_module/`](managed/subscriber_module/) | Three subscriptions, D2D, and Chunk return |
| [`standalone/subscriber_app/main.cpp`](standalone/subscriber_app/main.cpp) | Engine startup and Module registration |
| [`config/linux/bin/cfg/`](config/linux/bin/cfg/) | Broker and Publisher Manager TOML, IBMW YAML |
| [`scripts/`](scripts/) | Hardware launcher and process cleanup |
| [`tools/`](tools/) | Profile6 upload control |

## Build

Use an AArch64 Linux SensorHub host with CMake 3.24+, a C++20 toolchain,
Git, Python 3, CANN, and kernel build headers matching the running kernel.
The Ascend kernel driver and its HAL headers must also be installed.
Run the following commands from the IBMW source root in the same Bash shell.

### 1. Build the user-space targets

The `minimal` preset is used with DMA Broker and samples enabled. On first
configuration, CMake fetches the pinned QDMA source from
[Zh155303/qdma-hbm-drivers](https://gitcode.com/Zh155303/qdma-hbm-drivers)
and verifies its SHA-256. The FPGA Publisher Manager uses the user-space SDK
from that source. No manual driver download, ROS 2, Fast DDS, or external
DMA Broker SDK is required.

```bash
BUILD="$PWD/build-dma-broker-demo"
source /usr/local/Ascend/ascend-toolkit/set_env.sh

cmake -S "$PWD" -B "$BUILD" --preset minimal \
  -DCMAKE_BUILD_TYPE=Release \
  -DIBMW_BUILD_EXAMPLES=ON \
  -DIBMW_BUILD_DMA_BROKER_EXTENSION=ON \
  -DIBMW_BUILD_PROTOCOLS=OFF \
  -DIBMW_BUILD_ROS2_TYPES=OFF \
  -DIBMW_TARGET_ROS2_TIER=none

cmake --build "$BUILD" --parallel 2 --target \
  dma_broker_npu_passthrough_app ibmw_extensions_dma_broker_ext \
  dma_broker_daemon dma-data-manager
```

The build directory contains `dma_broker_npu_passthrough_app`,
`libibmw_dma_broker_transport.so`, `dma-broker`, `dma-data-manager`,
and the three configuration files under `cfg/`.

### 2. Build the kernel modules and dma-ctl

Install the libaio development package before compiling `dma-ctl`.

```bash
JOBS=2 bash "$PWD/selfdev/dma_broker/drivers/build_drivers.sh"
```

The Selfdev script loads CANN, checks the running kernel and Ascend exports,
and builds IBMW's `dma_broker.ko` first. It then reuses the verified QDMA source
cache from step 1 to build `qdma-pf.ko` and `dma-ctl` and run the driver model
tests. It does not load drivers or start FPGA upload. `dma_broker.ko` is
under `selfdev/dma_broker/drivers/dma_broker/`. The generated `qdma-pf.ko`
and `dma-ctl` are under `selfdev/dma_broker/drivers/qdma/_build/bin/`.

## Run

Run as root with the FPGA idle, the image source ready, and the QDMA
device available for exclusive use. Keep the same `BUILD` path as in
step 1. The launcher uses the `dma-ctl` built in step 2 by default.
Use `--dma-ctl PATH` only to select another verified executable.
This cold-start example uses
`--cold-bootstrap`, which requires an empty QDMA device and checks
board quiescence before issuing CLEAR.

```bash
bash "$PWD/src/samples/cpp/dma_broker_npu_passthrough_demo/scripts/start_dma_broker_npu_passthrough.sh" \
  --build-dir "$BUILD" --seconds 60 --cold-bootstrap
```

The launcher loads the two modules, starts the Broker, Manager, and
IBMW receiver, and enables FPGA upload only after the subscriptions
are ready. It stops upload, drains queued frames, and releases resources
before exiting.

## Expected behavior

Look for `FIRST_VALID_QUEUE 0`, `1`, and `2` in `receiver.log`.
For a healthy 30 fps source, a 60-second window has about 1,800 frames
per image queue. The launcher writes `result.json` in its result
directory under `$BUILD/results/` by default, or at `--out` when specified.
A successful run has `passed: true` and `clean: true`, with no sequence
gaps and all received Chunks returned.
