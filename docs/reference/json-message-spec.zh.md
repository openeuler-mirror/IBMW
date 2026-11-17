# JSON 消息类别规范（v1）

本文规定自研应用层（只链接 `selfdev-core` 构建的 IBMW 运行时，不依赖 Fast DDS、
Fast CDR、ROS2、IDL）使用的消息类型，以及它与生态网关（另一份链接 ROS2 的 IBMW
运行时）之间的约定。

## 1. 两层与通信

| 层 | 构建 | 依赖 | 消息 |
| --- | --- | --- | --- |
| 自研应用层 | preset `selfdev-core` | IBMW 核心、selfdev（shm/crash/concurrent/coro）、nlohmann_json | 本文的 JSON 类别 |
| 生态网关层 | 链接 ROS2 的独立构建 | IBMW + ROS2/Fast DDS | ROS2 消息，与 JSON 类别互转 |

两层是独立的进程，通过 selfdev shm 通信：

- **共用一个 shm 域。** 两边使用相同的 `IBMW_SHM_ROOT` 和 `IBMW_SHM_DOMAIN`。
- **话题前缀。** 自研应用层的话题以 `/ibmw/` 开头，其余话题归 ROS2 侧。
- **网关白名单。** 网关只桥接配置中列出的话题，同时校验消息类别和 schema 哈希，见第 5 节。

`scripts/audit_core_deps.sh`（CTest `ibmw_core_dependency_audit`）检查核心构建和应用
产物中不出现上述依赖。

## 2. 类型定义

类型在 ibmw_gen 项目 YAML 的 `json_types` 段里描述，由生成器生成 C++ 结构体和 JSON
Schema：

```yaml
json_types:
  messages:
    - name: PointCloud
      bulk: true            # 大消息头部（第 4 节）
      fields:
        - {name: frame_id, type: string}
        - {name: width, type: uint32_t}
        - {name: fields, type: vector<PointField>}
```

生成的每个类型都包含以下成员：

- `kTypeName`：取值为 `"<C++ 命名空间>.<类型名>"`。
- `kJsonSchema`：规范化后的 JSON Schema 文本，用 `sort_keys` 加紧凑分隔符生成。
- 若声明了 `bulk: true`，还会生成 `kJsonBulk = true`，并在 schema 中加上 `"x-ibmw-bulk": true`。
- nlohmann 的 `to_json` / `from_json`。

**类型身份。** 由 `JsonBulkSchemaHash<T>()` 决定：它对 `kTypeName` 和 `kJsonSchema` 计算
FNV-1a 64 哈希。修改字段会改变哈希，旧版本的对端会被拒绝，而不是被误读。

已有 ROS2 接口可以用 `ros2_interface_import.py --target json` 导入，导入后再写成
`json_types`，这样才会带上 `kJsonSchema`。

## 3. 小消息：`json:<kTypeName>`

控制、状态、参数这类小消息整条按 JSON 编码，走 `cpp/util/json_transport.h` 中的
`SenderAccess<T>` / `ReceiverAccess<T>`。shm 传输把序列化类型 `json` 写进帧头。

## 4. 大消息：`jsonbin:<kTypeName>`

点云、扫描、地图、图像等数据，元数据放在 JSON 头部类型 H 里，二进制数据紧随其后，
二者放在同一个零拷贝 loan 中（`cpp/util/json_bulk.h`）：

```
偏移 0   JsonBulkFrame（64 字节，小端）
           magic u32 = 0x424A4249 ("IBJB") | version u16 = 1 | flags u16 = 0
           header_offset u32 = 64 | header_len u32
           payload_offset u64（64 的倍数）| payload_len u64
           schema_hash u64 = JsonBulkSchemaHash<H>() | reserved[24]
偏移 64  头部 JSON（header_len 字节，不含结尾 NUL）
         填充，直到 payload_offset
         payload（payload_len 字节，64 字节对齐）
```

**发送端。**

- 在 Init 阶段调用 `JsonBulkPublisher<H>::Register(典型大小)`。
- 运行时调用 `Borrow(字节数)` 拿到 shm 中的可写 payload，填写后调用 `Publish(loan, header)`。
- 头部 JSON 的空间在构造时预留，默认 4096 字节。超出预留时拒绝发布，并归还 chunk。
- 若数据已经在内存缓冲区中，可用 `Publish(header, span)`，只做一次拷贝。

**接收端。**

- 调用 `JsonBulkSubscriber<H>::Attach(receiver, cb, stats)`。
- 回调参数为 `(const H&, std::span<const std::byte>)`。span 直接指向 shm chunk，回调返回后即失效。
- 出现以下情况的帧会被丢弃，并计入 `JsonBulkStats`：magic 或版本不符、schema 哈希不符、偏移越界、头部 JSON 无法解析。

**限制（v1）。**

- 大消息需要支持 loaned POD 话题的传输，即 shm，没有静默拷贝回退。
- loan API 不报告传输层最终是否投递成功：`Publish` 返回 true 只表示已交给传输层。接收侧可通过统计数据核对。
- 单个 loan 最大为 256 MB，由 selfdev shm 的最大块类决定。

## 5. 生态网关约定

网关是生态层进程，同时链接 IBMW 和 ROS2，对每条白名单路由做如下处理：

- **话题。** shm 侧话题必须以 `/ibmw/` 开头。ROS 侧话题名、方向（shm→ROS 或 ROS→shm）和 QoS 都由配置指定。
- **类型。** 配置写明 JSON 类型名和对应的 ROS2 类型，网关内置这对类型的转换器。网关编译时使用的 `JsonBulkSchemaHash` 必须与发送端一致，不一致的帧计数后丢弃。
- **白名单。** 不在白名单中的话题不会被订阅，也不会被发布。

## 6. 版本演进

- `JsonBulkFrame.version` 只在帧布局改变时递增。递增后，旧接收端会以 `bad version` 拒收新帧。
- 类型演进通过 schema 哈希体现。两端需要使用同一份 `json_types` 定义重新生成代码。
