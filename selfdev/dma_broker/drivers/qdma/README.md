# QDMA NPU Passthrough Driver

IBMW uses [Zh155303/qdma-hbm-drivers](https://gitcode.com/Zh155303/qdma-hbm-drivers)
for the QDMA driver, user-space SDK, and `dma-ctl`. The repository publishes the
complete modified driver; IBMW does not vendor it or apply patches.

`source.cmake` pins the commit and the SHA-256 of its uncompressed Git archive.
The first CMake configuration that enables DMA Broker fetches that commit and
caches the verified archive in `_build/cache/`. The FPGA Publisher Manager
uses the SDK and UAPI from this version.

On the target Linux host, install the matching kernel build headers, Ascend
driver and toolkit, CMake, Git, and the libaio development package. From the
IBMW repository root, build the modules and tool with:

```sh
JOBS=2 bash selfdev/dma_broker/drivers/build_drivers.sh
```

The driver build reuses and verifies the same cached archive. It extracts a
fresh build tree so kernel build output does not modify the SDK source tree.
If running this script before configuring IBMW, it fetches the source itself.
`IBMW_QDMA_ARCHIVE_URL` can point to a mirror of the exact uncompressed archive
produced by `git -c tar.umask=0022 archive --format=tar <pinned-commit>`;
the same SHA-256 is required.

The script builds `dma_broker.ko`, the SDK static library, and the software
driver tests. It writes `qdma-pf.ko` and `dma-ctl` under `_build/bin/` and
does not load the modules. Downloaded sources and binaries are not tracked.
`dma_broker.ko` remains part of IBMW and is built before the QDMA module.
The separate QDMA repository documents the licenses that apply to its files.
For the end-to-end Profile6 demo, see the
[DMA Broker NPU Passthrough Demo](../../../../src/samples/cpp/dma_broker_npu_passthrough_demo/README.md).
