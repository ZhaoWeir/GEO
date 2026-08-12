# GEO 项目技术报告

> 基于 NS-3.40 + Vanetza v26.06 的 GeoNetworking（地理网络）路由验证平台
>
> 编写日期：2026-08-12
> 适用版本：当前仓库 `main` 分支（本地领先 `origin/main` 4 个提交）

---

## 1. 项目概述

GEO 是一个面向车联网（V2X）地理路由协议的研究与验证平台。它在 NS-3 网络仿真器上桥接
Vanetza ETSI ITS-G5 协议栈，提供一整套可复现的验证用例，覆盖：

- **模态生命周期**：部署（Load）/ 配置（Configure）/ 卸载（Unload）闭环
- **地理区域广播（GBC）**：矩形广播域内的 100% 覆盖与区域外的边界零泄漏
- **应用层任播（Anycast）**：就近/负载分担的服务发现与回执
- **多轮指标采集**：覆盖率 / 命中率 / 时延 / 接收信号强度（RSS）
- **稳定性观测**：30 分钟持续运行 + 运行时配置变更不中断
- **系统压测**：CPU 与内存压力测试

平台使用 C++ 编写，`vanetza-ns3` 作为 NS-3 模块编译，第三方依赖（NS-3.40、Vanetza 源码）通过
`setup.sh` 拉取并置于 `third_party/`，不纳入版本库（见 `.gitignore`）。

---

## 2. 系统架构

### 2.1 总体分层

```
┌─────────────────────────────────────────────────────────────┐
│                     验证用例层 (test / examples)              │
│  geo-deployment-test  geo-broadcast-test  geo-anycast-test   │
│  geo-metrics-test  geo-verification-test  geo-stability-test │
│  geo-routing-example  geo-routing-simple-example             │
└───────────────────────────┬─────────────────────────────────┘
                            │ 使用
┌───────────────────────────┴─────────────────────────────────┐
│                       NS-3 仿真框架层                         │
│  Node / Mobility / Wifi(802.11p Adhoc) / YansChannel / Sim   │
└───────────────────────────┬─────────────────────────────────┘
                            │ 桥接
┌───────────────────────────┴─────────────────────────────────┐
│                  vanetza-ns3 模块 (model/)                   │
│  geo-deployment  │  geo-router  │  geo-metrics  │  gps-service│
│  link-layer  │  geo-area  │  ...                                │
└───────────────────────────┬─────────────────────────────────┘
                            │ 调用
┌───────────────────────────┴─────────────────────────────────┐
│                  Vanetza 协议栈（third_party）                │
│  GeoNetworking / BTP / GBC-CBF / MIB / Facilities            │
└─────────────────────────────────────────────────────────────┘
```

### 2.2 数据面与控制面

- **控制面**：`GeoDeployment` 完成节点的加载、MIB 参数下发、广播域定义；`GeoRouter` 驱动
  Vanetza 运行时（信标、CBF 重复抑制、地理转发决策）。
- **数据面**：`LinkLayer` 作为 NS-3 `NetDevice` 与 Vanetza 媒体接入的双向适配层，负责 MAC 帧的
  收发与地址转换；`GpsService` 将 NS-3 节点坐标映射为经纬度，供地理寻址使用。
- **指标面**：`GeoMetrics` 在接收/响应回调中采集覆盖率、命中率、时延、RSS，按轮次分桶统计。

### 2.3 关键设计决策

| 设计点 | 方案 | 原因 |
|--------|------|------|
| 802.11p 广播丢包 | 业务载荷冗余重传 3 次（kReps=3） | 802.11p 广播无 MAC 确认，实测随机丢包约 10% |
| 重复计数 | 按 `(round, seq)` / 按节点去重 | 避免重传导致覆盖率被重复计入 |
| 任播 | 应用层 GBC 请求 + SHB 回执 | Vanetza 原生任播受限，应用层实现更可控 |
| 配置热变更 | 运行时重建广播域不重建节点 | 支持稳定性测试中的"不中断变更" |

---

## 3. 各模块功能介绍

### 3.1 model/geo-router —— 地理路由器

- **职责**：封装 Vanetza `GeoRouter`，对外提供单跳广播（`RequestShb`）、地理广播
  （`RequestGbc`）、运行时驱动（`TriggerRuntime`）、本地地址与链路层绑定。
- **关键接口**：
  - `SetLocalAddress(vanetza::MacAddress)`：设置本节点 GN 地址。
  - `SetLinkLayer(LinkLayer*)` / `SetGpsService(GpsService*)`：绑定数据面与定位源。
  - `RequestShb(port, payload)` / `RequestGbc(port, area, payload)`：发起发送。
  - `TriggerRuntime(duration)`：推进 Vanetza 内部调度（信标、CBF 计时器）。
  - `SetReceiveCallback(...)`：注册上层接收回调。
- **用途**：所有发送/接收路径的统一入口，验证用例与示例均通过它收发。

### 3.2 model/geo-deployment —— 模态生命周期管理

- **职责**：管理单个 GEO 模态的部署闭环。
- **三阶段 API**：
  - `Load(device, mobility, mac, lat, lon) -> DeploymentResult`：实例化
    `GeoRouter` + `GpsService` + `LinkLayer`，绑定 `NetDevice` 接收回调，配置本地 GN 地址。
  - `Configure(domain, hopLimit, beacon, passUpOutside) -> DeploymentResult`：下发 MIB
    （hop limit、信标周期、GBC 去重容量、越界透传开关），并以 `area_size()` 校验广播域是否超过
    `itsGnMaxGeoAreaSize`，超限返回 `ok=false`。
  - `Unload() -> DeploymentResult`：反注册回调、断开链路层、释放协议栈对象。
- **状态查询**：`IsLoaded()` / `IsConfigured()` / `Router()` / `Gps()` / `Mib()`。
- **用途**：任务 1 验证模态可加载、可配置（含拒绝非法配置）、可卸载。

### 3.3 model/geo-metrics —— 指标采集

- **职责**：在接收/响应回调中记录并统计验证指标。
- **采集维度**：覆盖率（目标节点收到数 / 总数）、命中率（任播命中 / 请求数）、时延（发送时刻到
  接收时刻的 NS-3 仿真时钟差）、RSS（来自 NS-3 `WifiPhy` 的接收功率）。
- **统计能力**：按轮次（`round`）/ 序列号（`seq`）分桶去重，支持稳定性测试的分钟级聚合
  （`minStats[30]` 桶）。
- **用途**：任务 3 及稳定性测试的指标来源，输出 CSV 供后续分析。

### 3.4 model/gps-service —— 定位服务

- **职责**：将 NS-3 `MobilityModel` 的笛卡尔坐标映射为 ETSI 地理坐标（经纬度），作为地理寻址的
  位置源。验证用例以柏林（52.52°N, 13.405°E）为参考原点。
- **用途**：GeoNetworking 的地理转发依赖节点自身位置，本模块提供该位置。

### 3.5 model/link-layer —— 链路层适配

- **职责**：NS-3 `NetDevice` 与 Vanetza 媒体接入之间的双向桥接。
- **功能**：将 NS-3 收到的帧投递给 Vanetza 路由器；将 Vanetza 待发帧写入 NS-3 设备；
  `Mac48Address` ↔ `vanetza::MacAddress` 转换。
- **用途**：协议栈与仿真器之间的"网卡驱动"，所有节点的收发都经过它。

### 3.6 model/geo-area / geo-types —— 地理类型与工具

- **职责**：定义矩形广播域（`BroadcastDomain`，含 `a`/`b` 半轴、经纬度中心）、面积计算
  （`area_size()`）等地理类型与辅助函数。
- **用途**：配置校验与边界控制的基础类型。

### 3.7 验证用例（test/）

| 程序 | 验证场景 |
|------|----------|
| `geo-deployment-test` | 模态生命周期 Load/Configure/Unload 闭环（任务 1） |
| `geo-broadcast-test` | 矩形区域内广播 100% + 区域外 0 接收（任务 2-1） |
| `geo-anycast-test` | 应用层任播：就近 / 负载分担 + 路径可达（任务 2-2/2-3） |
| `geo-metrics-test` | 多轮指标采集：覆盖/命中/时延/RSS（任务 3） |
| `geo-verification-test` | 三场景闭环验证：区域广播 / 边界控制 / 任播，输出 CSV + 日志 |
| `geo-stability-test` | 30 分钟持续观测 + 运行时配置变更不中断 |

### 3.8 示例（examples/）

- `geo-routing-example.cc`：单行多节点 SHB 演示，生成 `/tmp` 下带时间戳的 pcap。
- `geo-routing-simple-example.cc`：最小可运行示例，快速验证桥接是否工作。

### 3.9 辅助脚本

- `setup.sh`：拉取并配置 NS-3.40 与 Vanetza 到 `third_party/`。
- `stress-test.sh`：CPU（按核数/百分比）+ 内存（按 MB）压测，含实时采样与汇总表。

---

## 4. 编译与运行环境

### 4.1 依赖

- NS-3.40（含 `build/` 已编译产物，路径如 `/home/zhao/ns-allinone-3.40/ns-3.40`）
- Vanetza v26.06（含 Boost 等依赖）
- CMake ≥ 3.16、C++17 编译器、Python3（压测脚本）
- 运行时库路径：`$NS3_BUILD/lib:/usr/local/lib`

### 4.2 构建

```bash
# 1. 拉取第三方依赖（首次）
bash setup.sh

# 2. 配置（指向 NS-3 的 build 目录）
cmake -S . -B build -DNS3_BUILD_DIR=/home/zhao/ns-allinone-3.40/ns-3.40/build

# 3. 编译（并行）
cmake --build build -j

# 4. 运行（需设置动态库路径）
export LD_LIBRARY_PATH=/home/zhao/ns-allinone-3.40/ns-3.40/build/lib:/usr/local/lib
./build/geo-deployment-test
```

> 注：`NS3_BUILD_DIR` 与 `LD_LIBRARY_PATH` 需按实际安装路径调整。仓库内已注册的测试目标见
> `vanetza-ns3/CMakeLists.txt`。

---

## 5. 运维操作员手册

本手册面向系统运维与现场验证人员，给出常用操作的标准步骤、预期结果与异常处理。

### 5.1 日常操作清单

| 操作 | 命令 | 预期 |
|------|------|------|
| 全量构建 | `cmake --build build -j` | 所有测试/示例可执行文件生成于 `build/` |
| 模态生命周期验证 | `./build/geo-deployment-test` | 输出 `[PASS] GEO modality lifecycle closed loop verified`，exit=0 |
| 区域广播验证 | `./build/geo-broadcast-test` | 区域内覆盖 100%、区域外 GBC=0 |
| 任播验证 | `./build/geo-anycast-test` | 任播命中 100% 且收到回执 |
| 指标采集验证 | `./build/geo-metrics-test` | 输出覆盖/命中/时延/RSS 统计表 |
| 全流程闭环验证 | `./build/geo-verification-test` | 生成 `geo-verification-data.csv` + `.log` |
| 稳定性观测 | `./build/geo-stability-test` | 30 分钟运行，每分钟输出统计，变更后 B1 生效 |
| 系统压测（CPU） | `bash stress-test.sh --cpu 100 --time 30` | CPU 使用率接近目标值，输出采样表 |
| 系统压测（内存） | `bash stress-test.sh --mem 2048 --time 30` | 内存占用增长约 2GB，释放后回落 |
| 组合压测 | `bash stress-test.sh --cpu 50 --mem 1024 --time 60` | CPU+内存同时受压，输出汇总 |

### 5.2 压测脚本参数说明（stress-test.sh）

| 参数 | 含义 | 默认值 |
|------|------|--------|
| `--cpu PCT` | CPU 目标利用率（0-100） | 100 |
| `--cpu-n N` | 占用 N 个 CPU 核（优先于 `--cpu`） | 全部核 |
| `--mem SIZE` | 内存压测大小（MB，0=不压） | 0 |
| `--time T` | 压测时长（秒） | 30 |
| `--sample I` | 采样间隔（秒） | 1 |
| `--no-report` | 仅实时日志，不输出汇总表 | 关闭 |
| `-h/--help` | 帮助 | — |

**示例**：

```bash
# 打满全部核 30 秒
bash stress-test.sh --cpu 100 --time 30

# 分配 2GB 内存 30 秒
bash stress-test.sh --mem 2048 --time 30

# 50% CPU + 1GB 内存，持续 60 秒，每 2 秒采样
bash stress-test.sh --cpu 50 --mem 1024 --time 60 --sample 2
```

> 脚本通过 `trap` 保证异常退出时清理后台压测进程，避免残留负载。

### 5.3 常见异常与处理

| 现象 | 可能原因 | 处理 |
|------|----------|------|
| `error while loading shared libraries` | `LD_LIBRARY_PATH` 未设置或路径错误 | 检查 NS-3 `build/lib` 实际路径并导出 |
| CMake 报找不到 NS3 | `NS3_BUILD_DIR` 指向错误 | 改为 NS-3 的 `build` 目录绝对路径 |
| 区域覆盖率 < 100% | 802.11p 随机丢包 | 确认发送端已开启 kReps=3 冗余重传；或增大节点间距/降低发射功率外的干扰 |
| 配置变更后新区域节点未接收 | 广播域面积超过 `itsGnMaxGeoAreaSize` | 调大 MIB `itsGnMaxGeoAreaSize` 或缩小广播域 |
| 压测进程残留 | 脚本被强杀（未走 trap） | `pkill -f stress-test` 清理 `yes` / python 子进程 |

### 5.4 日志与产物

- **验证日志**：`geo-verification-test` 输出 `geo-verification-result.log` 与
  `geo-verification-data.csv`（均被 `.gitignore` 忽略，属运行产物）。
- **稳定性日志**：`geo-stability-test` 输出运行期逐分钟统计与配置变更前后对比日志。
- **pcap**：`geo-routing-example` 在 `/tmp/geo-routing-example_<时间戳>` 下生成抓包，用于离线
  分析。
- **归档报告**：`docs/` 下存放各验证报告（见 `geo-verification-report.md`、
  `geo-stability-report.md` 等）。

### 5.5 版本与发布

- 仓库不纳入第三方源码（`third_party/` 在 `.gitignore` 中），拉取依赖请运行 `setup.sh`。
- 运行产物（`*.log`、`*.csv`、`build/`）均被忽略，不随仓库提交。
- 发布到远程：当前本地领先 `origin/main`，推送请执行 `git push origin main`（需联网与相应权限）。

---

## 6. 结论

GEO 平台以模块化、可复现的方式实现了 GeoNetworking 路由的完整验证链路：从模态生命周期管理、
地理区域广播与边界控制、应用层任播，到多轮指标采集与长时间稳定性观测，并配套压测与运维手册。
所有模块职责清晰、接口稳定，可作为车联网地理路由研究的基线验证环境。
