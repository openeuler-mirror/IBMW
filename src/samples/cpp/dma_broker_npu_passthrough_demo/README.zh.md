# dma_broker_npu_passthrough_demo

[English](README.md)

本示例用于验证 **从 FPGA 到 IBMW 订阅者的三路图像 NPU 直通链路**。
FPGA 通过 PCIe QDMA 将 Q0–Q2 的图像直接写入 Ascend NPU 的 HBM，无需经
CPU DDR 中转。IBMW 订阅者通过 DMA Broker 接收 HBM 中的图像帧。

## 示例验证内容

- QDMA 将图像写入 Broker 管理的 HBM。FPGA Publisher Manager 发布完成的帧，
  IBMW Driver 把帧交给通过 `AttachDeviceFrames()` 注册的订阅者。
- 订阅者将每帧 D2D 复制到独立的 HBM 缓冲区，复制完成后归还源 Chunk。
  每帧是 `[1, 3, 224, 224]` 的 float32 图像。

## 硬件要求

本示例需要配套的 **SensorHub FPGA 硬件和 `Profile6` 固件**，并通过 PCIe
连接到配有 Ascend NPU 的主机。并不是任意支持 QDMA 的 FPGA 板卡都能直接运行；
板端还必须匹配本示例的 Profile6 上传控制协议、图像队列和帧布局。

当前配置预期 QDMA 设备位于 PCI 地址 `0000:01:00.0`（设备标识 `10ee:9038`），
板端上传控制服务地址为 `192.168.12.60`。如果硬件部署不同，需要相应适配
主机配置和启动检查。

## 已验证环境

以下版本组合已在 `npuh` 上通过 60 秒 FPGA 三路图像接收测试：

| 组件 | 实测版本或型号 |
| --- | --- |
| 主机系统 | openEuler 24.03 LTS-SP4（AArch64） |
| Linux 内核 | `6.6.0-159.4.3.154.oe2403sp4.aarch64` |
| Ascend NPU | Ascend 910B4-1（本轮使用逻辑设备 0） |
| CANN Toolkit（`Ascend-cann-toolkit`） | `9.2.0-beta.1` |
| CANN 算子包（`Ascend-cann-910b-ops`） | `9.2.0-beta.1` |
| Ascend 驱动（`Ascend910B-driver`） | `26.0.rc1` |
| NPU 固件 | `7.7.0.10.220` |
| `npu-smi` | `26.0.rc1` |

上表记录的是实测环境，不是最低版本要求。CANN Toolkit 提供 ACL 头文件和
`libascendcl.so`；算子包已安装在实测主机上，但不是本示例单独声明的构建依赖。

## 目录结构

| 路径 | 作用 |
| --- | --- |
| [`managed/subscriber_module/`](managed/subscriber_module/) | 三路订阅、D2D 和 Chunk 归还 |
| [`standalone/subscriber_app/main.cpp`](standalone/subscriber_app/main.cpp) | 启动 Engine、注册 Module |
| [`config/linux/bin/cfg/`](config/linux/bin/cfg/) | Broker、Publisher Manager 的 TOML 和 IBMW YAML |
| [`scripts/`](scripts/) | 实机启动及进程收尾 |
| [`tools/`](tools/) | Profile6 上传控制工具 |

## 环境与构建

使用 AArch64 Linux SensorHub 主机，准备 CMake 3.24+、支持 C++20 的工具链、
Git、Python 3、CANN，以及与当前内核匹配的构建头文件。主机还需要安装 Ascend
内核驱动和 HAL 头文件。在 **IBMW 源码根目录**的同一个 Bash 终端执行以下命令。

### 1. 编译用户态程序

基于官方 `minimal` 预设，开启 DMA Broker 扩展和示例。首次配置时，CMake
会自动从 [Zh155303/qdma-hbm-drivers](https://gitcode.com/Zh155303/qdma-hbm-drivers)
获取固定版本的 QDMA 源码并校验 SHA-256，FPGA Publisher Manager 使用其中的
用户态 SDK。无需手动下载驱动，也不需要 ROS 2、Fast DDS 或外部 DMA Broker SDK。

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

产物为 `dma_broker_npu_passthrough_app`、`libibmw_dma_broker_transport.so`、
`dma-broker` 和 `dma-data-manager`，三份运行配置会复制到构建目录的 `cfg/`。

### 2. 编译内核驱动和 dma-ctl

编译 `dma-ctl` 前需安装 libaio 开发包。

```bash
JOBS=2 bash "$PWD/selfdev/dma_broker/drivers/build_drivers.sh"
```

Selfdev 脚本加载 CANN，检查内核和 Ascend 导出符号，先编译 IBMW 的
`dma_broker.ko`，再复用步骤 1 的 QDMA 源码缓存编译 `qdma-pf.ko` 和
`dma-ctl`，并运行驱动模型测试。本步骤不加载驱动、不启动 FPGA 上传。
`dma_broker.ko` 位于
`selfdev/dma_broker/drivers/dma_broker/`，生成的 `qdma-pf.ko` 和 `dma-ctl`
位于 `selfdev/dma_broker/drivers/qdma/_build/bin/`。

## 运行

以 root 运行。启动前确认 FPGA 空闲、图像源已就绪，且 QDMA 设备可独占使用。
沿用第 1 步的 `BUILD`。脚本默认使用第 2 步生成的 `dma-ctl`；
如需指定另一个已验证的可执行文件，可传入 `--dma-ctl PATH`。下面是冷启动示例：
`--cold-bootstrap` 会在确认板端静止且 QDMA 队列为空后执行 CLEAR。

```bash
bash "$PWD/src/samples/cpp/dma_broker_npu_passthrough_demo/scripts/start_dma_broker_npu_passthrough.sh" \
  --build-dir "$BUILD" --seconds 60 --cold-bootstrap
```

脚本加载两个内核模块，启动 Broker、Manager 和 IBMW 订阅者，等订阅就绪后再开启
FPGA 上传。结束时先停止上传、排空队列，再释放资源。

## 预期结果

`receiver.log` 中应出现三路的 `FIRST_VALID_QUEUE`。图像源为 30 fps 时，
60 秒窗口内每路约 1,800 帧。默认在 `$BUILD/results/` 下为每轮生成
`result.json`，也可用 `--out` 指定结果目录。成功时 `passed: true`、
`clean: true`，无断序，收到的 Chunk 全部归还。
