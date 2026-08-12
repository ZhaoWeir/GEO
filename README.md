# Vanetza + NS-3.40 集成环境

在 `/root/CodeBuddy/GEO` 下从零搭建的 **Vanetza（ETSI ITS-G5 协议栈）** 与 **NS-3.40（网络仿真器）** 集成环境，用于 **GeoNetworking 地理路由协议研究**。

> **仓库说明**：本仓库仅包含本工程的**原创代码**（`vanetza-ns3/` 集成模块、试验文档 `docs/`、`setup.sh`）。第三方依赖源码（完整 NS-3.40 与 Vanetza，体积约 188MB）不纳入仓库，由 `setup.sh` 下载/解压/编译获取，请参考下方"环境搭建"。

## 目录结构

```
GEO/
├── setup.sh                  # 一键环境搭建脚本（依赖 + 下载 + 编译）
├── README.md                 # 本文档
├── third_party/              # 第三方源码
│   ├── vanetza/              # Vanetza v26.06 源码（已编译安装）
│   └── ns-allinone-3.40/     # NS-3.40 源码（已编译，含构建产物）
└── vanetza-ns3/              # Out-of-tree 集成模块
    ├── CMakeLists.txt        # 模块构建配置
    ├── model/
    │   ├── geo-router.h/.cc  # GeoRouter：协议栈装配 + SHB/GBC 发送 + 接收
    │   ├── link-layer.h/.cc  # LinkLayer：与 NS-3 NetDevice 的以太网桥接
    │   └── gps-service.h/.cc # GpsService：NS-3 坐标 → 经纬度 PositionProvider
    ├── examples/
    │   └── geo-routing-example.cc  # 多节点 802.11p GeoNetworking 示例
    └── test/
        └── geo-router-test.cc      # 双节点自环验证（链路打通）
```

## 已安装环境

| 组件 | 版本 | 状态 |
|------|------|------|
| Ubuntu | 24.04 | ✓ |
| g++ | 13.3.0 | ✓ |
| CMake | 3.28+ | ✓ |
| Boost | 1.83 | ✓ |
| Crypto++ | 系统包 | ✓（编译期必需） |
| ninja | 1.11.1 | ✓（可选加速） |
| ccache | 4.9.1 | ✓（可选加速） |
| **Vanetza** | v26.06 | ✓ 已安装到 `/usr/local`（16 个 `libvanetza_*.so`） |
| **NS-3.40** | 3.40 | ✓ 已编译（65 个共享库） |

> 注意：Vanetza 使用**日期版本**（v26.06），并非旧版 `v3.2`。构建选项为 `-DBUILD_TESTS=OFF`。

## 架构设计

```
┌─────────────────────────────────────────────────────┐
│ NS-3 应用层                                          │
│   GeoRoutingExample / GeoRouterTest                 │
└───────────────┬───────────────────┬─────────────────┘
                │ RequestShb/Gbc     │ 接收回调(ReceiveCallback)
┌───────────────▼───────────────────▼─────────────────┐
│ vanetza-ns3 桥接层 (Out-of-tree)                      │
│   GeoRouter (MIB+Router+ManualRuntime+PortDispatcher)│
│   GpsService (PositionProvider 坐标换算)             │
└───────────────┬───────────────────┬─────────────────┘
                │ Ethernet 帧        │ 802.11p 帧
┌───────────────▼───────────────────▼─────────────────┐
│ NS-3 底层                                            │
│   WifiNetDevice (802.11p, AdhocWifiMac)             │
│   YansWifiPhy + LogDistance 传播模型                 │
└─────────────────────────────────────────────────────┘
```

- **发送路径**：应用 `RequestShb/Gbc` → BTP-B 头封装 → GeoNetworking Router → `LinkLayer`（Ethernet-II 帧）→ NS-3 NetDevice 发送
- **接收路径**：NS-3 NetDevice 收到帧 → `LinkLayer::Receive`（解析以太网头）→ `Router::indicate` → `PortDispatcher` 按 BTP 端口分发 → 应用接收回调
- **位置服务**：`GpsService` 将 NS-3 直角坐标 `(x,y)` 经等距圆柱近似换算为经纬度，供 GeoNetworking 路由决策

## 构建与验证

### 1. 环境搭建（已执行完成）

```bash
# 依赖 + 下载 + 编译 Vanetza + 编译 NS-3
sudo bash setup.sh
```

**NS-3 需以非 root 用户编译**（`./ns3` 拒绝 root）。`/root` 家目录对普通用户不可访问，已将 NS-3 源码复制到 `/home/zhao/ns-allinone-3.40/` 并以 `zhao` 用户编译：

```bash
cp -a third_party/ns-allinone-3.40 /home/zhao/
chown -R zhao:zhao /home/zhao/ns-allinone-3.40
sudo -u zhao bash -c 'cd /home/zhao/ns-allinone-3.40/ns-3.40 && ./ns3 configure --enable-examples --enable-tests && ./ns3 build'
```

NS-3 构建产物位于 `/home/zhao/ns-allinone-3.40/ns-3.40/build/`。

> **踩坑记录**：早期从 tar 解压的 NS-3 源码不完整（缺 `utils/` 及大量 `src/` 模块），导致 `add_subdirectory(utils)` 报错。修复方式：从备份 tar（`/home/zw/ns-allinone-3.40.tar.bz2`）完整重新解压。

### 2. 编译 vanetza-ns3 模块（已执行完成）

```bash
cd /root/CodeBuddy/GEO/vanetza-ns3
cmake -S . -B build \
    -DNS3_BUILD_DIR=/home/zhao/ns-allinone-3.40/ns-3.40/build \
    -DVANETZA_PREFIX=/usr/local
cmake --build build -j$(nproc)
```

产物：`libvanetza-ns3.a`、`geo-router-test`、`geo-routing-example`

### 3. 运行最小测试（链路打通验证）

```bash
export LD_LIBRARY_PATH=/home/zhao/ns-allinone-3.40/ns-3.40/build/lib:/usr/local/lib

# 双节点 802.11p 自环测试
./build/geo-router-test
# 输出（已验证）：
#   [PASS] node 0 fix lat=52.52 lon=13.405
#   node 0 SHB accepted=1
#   [PASS] node 1 received payload of 9 bytes on port 0x3412
#   [PASS] end-to-end GeoNetworking link verified

# 多节点 802.11p 示例
./build/geo-routing-example --nodes=3 --distance=50
# 输出（已验证）：
#   Node 0 sent SHB, accepted=1
#   Node 1 received 9 bytes on port 13330 from 00:00:00:00:00:01
```

## 关键实现说明

### GeoRouter（`model/geo-router.cc`）
- 装配 Vanetza 协议栈：`MIB` + `Router` + `ManualRuntime` + `btp::PortDispatcher`
- MIB 设 `itsGnSecurity = false`（路由研究场景，降低运行时开销）
- `RequestShb`（单跳广播）/ `RequestGbc`（地理区域广播）
- `TriggerRuntime(duration)` 驱动 Router 定时器（beacon / CBF / 位置更新）
- 接收链路：`Router::indicate` → BTP 端口分发 → `ReceiveCallback`

### LinkLayer（`model/link-layer.cc`）
- 实现 `vanetza::dcc::RequestInterface`（Router 下行）与 `vanetza::access::Interface`
- 发送：将 GeoNetworking PDU 封装为 Ethernet-II 帧（`create_ethernet_header`）经 NS-3 NetDevice 发送
- 接收：解析以太网头（`decode_ethernet_header`），过滤 `0x8947`（GeoNetworking ethertype），上调 Router

### GpsService（`model/gps-service.cc`）
- 继承 `vanetza::PositionProvider`
- 等距圆柱近似换算：`Δlat = y / 111320.0`，`Δlon = x / (111320.0 * cos(ref_lat))`
- 以柏林（52.52°N, 13.405°E）为参考原点，保证节点间**相对距离**正确（GeoNetworking 路由依赖）

## GeoNetworking 路由研究切入点

桥接层将路由参数集中在 `GeoRouter::m_mib`（`MIB`），可调节：

| MIB 参数 | 作用 |
|----------|------|
| `itsGnDefaultHopLimit` | 默认跳数限制 |
| `itsGnPaiInterval` | 位置更新周期 |
| `itsGnMaxGeoAreaSize` | GBC 最大地理区域 |
| `itsGnSecurity` | 安全模块开关（研究路由建议 false） |

修改 `m_mib` 后重编译模块即可开展路由协议研究。

## 已知注意事项

1. **BTP 端口字节序**：`DataIndication::destination_port.get()` 返回网络序存储值（如发送 `0x1234` 得到 `0x3412`）。应用层匹配端口时可用 `PortDispatcher` 内部一致性（`set_non_interactive_handler` 与接收分发使用同一 `EndianType` 约定）。
2. **NS-3.40 无 wave 模块**（自 3.35 移除），802.11p 用 `WifiHelper` + `WIFI_STANDARD_80211p` + `AdhocWifiMac` 配置。
3. **NS-3.40 无 `ChannelNumber` 属性**，802.11p 信道由 `WIFI_STANDARD_80211p` 自动配置。
4. **CohesivePacket 层边界**：BTP 接收后 Application 层边界不可靠，桥接层从 `Transport..Application` 范围跳过固定长度 BTP-B 头提取 payload。
