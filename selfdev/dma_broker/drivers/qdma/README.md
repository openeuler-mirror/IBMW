# QDMA NPU Passthrough Driver

The QDMA source archive is pinned by upstream commit and SHA-256 in
`source.cmake`. The patch listed in `patches/series.txt` and the files in
`local/` reproduce the driver previously shipped in `QDMADriver/`, based on the
QDMA NPU passthrough snapshot packaged on 2026-09-29 (integration revision
`fef0dee4c9e4376a15a843ce3a0a727d7abb74cb`). The FPGA Publisher Manager
builds against the UAPI and SDK in `local/` without fetching the archive.

On the target Linux host, install the matching kernel build headers, Ascend
driver and toolkit, CMake, Git, and the libaio development package. From the
IBMW repository root, build the modules and tool with:

```sh
JOBS=2 bash selfdev/dma_broker/drivers/build_drivers.sh
```

The first build downloads and verifies the archive. Subsequent builds reuse
the verified archive in `_build/cache/` and apply patches to a fresh extraction.
`IBMW_QDMA_ARCHIVE_URL` may point to a mirror of the exact pinned archive;
the same SHA-256 is required.

The script builds `dma_broker.ko`, the SDK static library, and the software
driver tests. It writes `qdma-pf.ko` and `dma-ctl` under `_build/bin/` and
does not load the modules. Downloaded sources and binaries are not tracked.
For the end-to-end Profile6 demo, see the
[DMA Broker NPU Passthrough Demo](../../../../src/samples/cpp/dma_broker_npu_passthrough_demo/README.md).
