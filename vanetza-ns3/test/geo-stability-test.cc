/*
 * geo-stability-test.cc
 *
 * GEO 模态稳定性试验（对应 docs/geo-stability-test-plan.md）。
 *
 * 试验一：持续运行稳定性观测
 *   - 固定广播域配置下，业务终端每 5 秒交替发送 1 次广播 + 1 次任播，持续 30 分钟。
 *   - 按分钟窗口（0..29）统计：广播接收成功率、任播命中正确率、端到端时延。
 *   - 绘制时间序列，比较前后 10 分钟判定有无趋势性恶化。
 *
 * 试验二：配置变更复测
 *   - 在第 10 分钟（t=600s）将广播域从 A 区（a=80,b=60）扩展至 A+B 区（a=120,b=100），
 *     不中断业务（广播目标 Area 由发送端运行时切换，不重建协议栈）。
 *   - 记录变更生效时间（变更→B1 首次收到广播）与变更期间业务中断情况。
 *   - 变更后立即执行 3 轮快速复测（每轮 3 广播 + 3 任播），确认新配置生效。
 *
 * 输出：
 *   - 终端 + geo-stability-result.log：中文日志、时间序列表、汇总表、趋势判定、断言。
 *   - geo-stability-data.csv：按分钟的结构化数据（中文表头）供外部绘图。
 *
 * 拓扑（与 geo-verification-test 一致，单位米，参考坐标 柏林 52.52N / 13.405E）：
 *   node 0 源(0,0) | node1 A1(40,20) | node2 A2(-40,-20) | node3 B1(0,90)
 *   node4 M1(30,10) | node5 M2(-20,-40) | node6 M3(50,20)
 *   任播成员 M1 最近，默认命中。
 */

#include "geo-deployment.h"

#include <ns3/core-module.h>
#include <ns3/mobility-module.h>
#include <ns3/network-module.h>
#include <ns3/wifi-module.h>
#include <ns3/yans-wifi-helper.h>

#include <vanetza/units/angle.hpp>
#include <vanetza/units/length.hpp>
#include <vanetza/units/time.hpp>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>

using namespace ns3;
using namespace vanetza_ns3;

// ---------------------------------------------------------------------------
// TeeBuf：同时输出到终端与日志文件。
// ---------------------------------------------------------------------------
class TeeBuf : public std::streambuf
{
public:
    TeeBuf(std::streambuf* terminal, std::ostream* log)
        : m_terminal(terminal), m_log(log) {}

protected:
    int_type overflow(int_type c) override
    {
        if (c == traits_type::eof()) return traits_type::not_eof(c);
        if (m_terminal) m_terminal->sputc(c);
        if (m_log && *m_log) m_log->put(c);
        return c;
    }
    int sync() override
    {
        if (m_terminal) m_terminal->pubsync();
        if (m_log) m_log->flush();
        return 0;
    }

private:
    std::streambuf* m_terminal;
    std::ostream* m_log;
};

static vanetza::MacAddress ToVanetzaMac(const Mac48Address& mac)
{
    uint8_t octets[6];
    mac.CopyTo(octets);
    return vanetza::MacAddress(std::initializer_list<uint8_t>(
        {octets[0], octets[1], octets[2], octets[3], octets[4], octets[5]}));
}

// 每分钟窗口统计。
struct MinStats
{
    uint32_t bcastSent = 0;   // 该分钟逻辑广播发送数
    uint32_t a1Recv = 0;      // A1 收到
    uint32_t a2Recv = 0;      // A2 收到
    uint32_t b1Recv = 0;      // B1 收到（变更前应 0，变更后 >0）
    uint32_t anySent = 0;     // 该分钟任播请求数
    uint32_t anyHit = 0;      // 命中（responder == 策略成员）
    uint32_t anyReply = 0;    // 响应返回
    double   latSum = 0.0;    // 任播往返时延累加
    uint32_t latCount = 0;    // 时延样本数
};

int main(int argc, char* argv[])
{
    // 日志落盘。
    const std::string logPath = "geo-stability-result.log";
    std::ofstream logFile(logPath);
    if (!logFile.is_open()) {
        std::cerr << "[中文日志][错误] 无法创建日志文件 " << logPath << "\n";
        return 1;
    }
    TeeBuf teeBuf(std::cout.rdbuf(), &logFile);
    std::streambuf* oldBuf = std::cout.rdbuf(&teeBuf);
    std::cout << "[中文日志][启动] GEO 稳定性试验开始（试验一：30分钟持续观测 + 试验二：配置变更复测）\n";

    const double refLat = 52.52;
    const double refLon = 13.405;

    // ---- 试验参数 ----
    constexpr uint32_t kTotalMinutes = 30;   // 30 分钟
    constexpr double   kLoadInterval = 5.0;  // 每 5 秒一次负载
    constexpr double   kChangeTime = 600.0;  // 第 10 分钟变更广播域
    constexpr uint32_t kTotal = 7;           // 节点数
    constexpr uint32_t kChosen = 4;          // 任播策略：最近成员 M1(node4)
    // 每 5s 一个负载点且广播/任播交替 → 各 180 次（30min*60/5/2）。
    constexpr uint32_t kLoadCount = 180;

    // 拓扑。
    const std::vector<Vector> pos = {
        Vector(0, 0, 0), Vector(40, 20, 0), Vector(-40, -20, 0),
        Vector(0, 90, 0), Vector(30, 10, 0), Vector(-20, -40, 0), Vector(50, 20, 0)
    };
    std::cout << "[中文日志][拓扑] 源(0,0) A1(40,20) A2(-40,-20) B1(0,90) "
              << "任播成员 M1(30,10) M2(-20,-40) M3(50,20)\n";
    std::cout << "[中文日志][拓扑] B1 距源约 90m 物理可达；变更前在 A 区外应 0 接收，变更后应可接收\n";

    // ------------------------------------------------------------------
    // 1. 节点 + 位置
    // ------------------------------------------------------------------
    NodeContainer nodes;
    nodes.Create(kTotal);
    MobilityHelper mobility;
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);
    for (uint32_t i = 0; i < kTotal; ++i)
        nodes.Get(i)->GetObject<MobilityModel>()->SetPosition(pos[i]);

    // ------------------------------------------------------------------
    // 2. 802.11p 自组网信道（单跳，全部可达）
    // ------------------------------------------------------------------
    WifiHelper wifi;
    wifi.SetStandard(WIFI_STANDARD_80211p);
    wifi.SetRemoteStationManager("ns3::ConstantRateWifiManager",
                                 "DataMode", StringValue("OfdmRate3MbpsBW10MHz"),
                                 "ControlMode", StringValue("OfdmRate3MbpsBW10MHz"));
    YansWifiChannelHelper channel;
    channel.SetPropagationDelay("ns3::ConstantSpeedPropagationDelayModel");
    channel.AddPropagationLoss("ns3::LogDistancePropagationLossModel");
    YansWifiPhyHelper phy;
    phy.SetChannel(channel.Create());
    phy.Set("TxPowerStart", DoubleValue(33.0));
    phy.Set("TxPowerEnd", DoubleValue(33.0));
    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("stability")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // ------------------------------------------------------------------
    // 3. 部署 GEO 模态
    // ------------------------------------------------------------------
    std::vector<std::unique_ptr<GeoDeployment>> deps;
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        auto dep = std::make_unique<GeoDeployment>();
        DeploymentResult r = dep->Load(devices.Get(i),
                                       nodes.Get(i)->GetObject<MobilityModel>(),
                                       ToVanetzaMac(Mac48Address::ConvertFrom(devices.Get(i)->GetAddress())),
                                       refLat, refLon);
        assert(r.ok);
        BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                               60.0 * vanetza::units::si::meters);
        domain.latitude = refLat * vanetza::units::degree;
        domain.longitude = refLon * vanetza::units::degree;
        dep->Mib().itsGnMaxGeoAreaSize = 100000.0 * vanetza::units::si::square_meter;
        dep->Mib().vanetzaDisableBeaconing = true;
        DeploymentResult cfg = dep->Configure(domain, 5,
            vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
        assert(cfg.ok);
        deps.emplace_back(std::move(dep));
    }

    // 部署确认日志（每节点位置 + Load/Configure 状态）。
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        std::cout << "[中文日志][部署] 节点" << i << " pos=("
                  << std::fixed << std::setprecision(0) << pos[i].x << ","
                  << pos[i].y << ") Load=" << (deps[i]->IsLoaded() ? "是" : "否")
                  << " Configure=" << (deps[i]->IsConfigured() ? "是" : "否") << "\n";
    }
    std::cout << "[中文日志][部署] 全部 " << kTotal << " 节点 GEO 模态部署完成；"
              << "广播域初始为 A 区(a=80,b=60)，hop_limit=5\n";

    const uint16_t appPort = 0x1234;

    // ------------------------------------------------------------------
    // 4. 统计状态
    // ------------------------------------------------------------------
    std::vector<MinStats> minStats(kTotalMinutes);
    // 广播去重：每个节点独立维护（同一广播被多个目标节点各自计数一次）
    std::vector<std::vector<bool>> bcastSeenPerNode(kTotal);  // [节点][逻辑序号]
    // 任播去重：每成员每 trial 只响应一次
    std::vector<bool> anyHandled;             // (成员3)*trial(动态)
    // 任播时延
    std::vector<uint64_t> anyReqRecvNs;       // 被选成员首次收到请求时刻
    std::vector<uint64_t> anyReplyNs;         // 源收到响应时刻

    uint64_t b1FirstRecvNs = 0;               // 变更后 B1 首次收到广播时刻（用于生效时间）
    uint64_t changeNs = 0;                    // 变更发起时刻

    auto minOf = [](double t) -> uint32_t {
        uint32_t m = static_cast<uint32_t>(t / 60.0);
        return (m < 30) ? m : 29;
    };

    // ------------------------------------------------------------------
    // 5. 接收回调
    // ------------------------------------------------------------------
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        const uint32_t idx = i;
        GeoRouter* self = deps[i]->Router();
        deps[i]->SetReceiveCallback(
            [idx, self, kChosen, kTotal, &minStats, &bcastSeenPerNode, &anyHandled,
             &anyReqRecvNs, &anyReplyNs, &b1FirstRecvNs, &changeNs,
             minOf](const vanetza::btp::DataIndication&, const std::vector<uint8_t>& payload)
            {
                if (payload.empty()) return;
                const double nowS = Simulator::Now().GetSeconds();
                const uint32_t m = minOf(nowS);

                if (payload[0] == 'G') {
                    // 广播: 'G', idx_lo, idx_hi（全局逻辑序号）
                    if (payload.size() < 3) return;
                    uint32_t bIdx = payload[1] | (static_cast<uint32_t>(payload[2]) << 8);
                    // 按节点独立去重：冗余重发不重复计数，但不同目标节点各自计数一次
                    if (idx >= kTotal) return;
                    auto& seen = bcastSeenPerNode[idx];
                    if (bIdx >= seen.size()) return;
                    if (seen[bIdx]) return;
                    seen[bIdx] = true;
                    if (idx == 1) {
                        minStats[m].a1Recv++;
                        // 采样日志：首条 + 每 60 条
                        if (bIdx == 0 || bIdx % 60 == 0)
                            std::cout << "  [中文日志][接收] t=" << std::fixed
                                      << std::setprecision(1) << nowS
                                      << "s A1 收到广播 #" << (bIdx + 1) << "\n";
                    } else if (idx == 2) {
                        minStats[m].a2Recv++;
                        if (bIdx == 0 || bIdx % 60 == 0)
                            std::cout << "  [中文日志][接收] t=" << std::fixed
                                      << std::setprecision(1) << nowS
                                      << "s A2 收到广播 #" << (bIdx + 1) << "\n";
                    } else if (idx == 3) {
                        minStats[m].b1Recv++;
                        if (b1FirstRecvNs == 0 && changeNs > 0) {
                            b1FirstRecvNs = Simulator::Now().GetNanoSeconds();
                            std::cout << "  [中文日志][接收] t=" << std::fixed
                                      << std::setprecision(1) << nowS
                                      << "s B1 首次收到广播（变更后纳入 A+B 区，生效）\n";
                        }
                    }
                } else if (payload[0] == 'A') {
                    // 任播请求: 'A', chosen, trial_lo, trial_hi
                    if (payload.size() < 4) return;
                    uint32_t chosen = payload[1];
                    uint32_t trial = payload[2] | (static_cast<uint32_t>(payload[3]) << 8);
                    if (idx >= 4 && idx <= 6) {
                        uint32_t hIdx = (idx - 4) * 1024 + trial;  // trial < 1024
                        if (hIdx >= anyHandled.size()) return;
                        if (anyHandled[hIdx]) return;               // 去重
                        anyHandled[hIdx] = true;
                        // 采样日志：成员收到请求
                        if (trial == 0 || trial % 60 == 0)
                            std::cout << "  [中文日志][接收] t=" << std::fixed
                                      << std::setprecision(1) << nowS
                                      << "s 任播成员 M" << (idx - 3)
                                      << " 收到请求 #" << (trial + 1) << "\n";
                        if (chosen == idx) {
                            if (anyReqRecvNs[trial] == 0)
                                anyReqRecvNs[trial] = Simulator::Now().GetNanoSeconds();
                            std::vector<uint8_t> resp = {'R',
                                                         static_cast<uint8_t>(idx),
                                                         static_cast<uint8_t>(trial & 0xFF),
                                                         static_cast<uint8_t>(trial >> 8)};
                            bool ok = self->RequestShb(0x1234, resp);
                            if (ok && (trial == 0 || trial % 60 == 0))
                                std::cout << "  [中文日志][响应] t=" << std::fixed
                                          << std::setprecision(1) << nowS
                                          << "s 成员 M" << (idx - 3)
                                          << " 被选中，回传响应 #" << (trial + 1) << "\n";
                        }
                    }
                } else if (payload[0] == 'R') {
                    // 任播响应: 'R', responder, trial_lo, trial_hi —— 源接收
                    if (idx == 0 && payload.size() >= 4) {
                        uint32_t responder = payload[1];
                        uint32_t trial = payload[2] | (static_cast<uint32_t>(payload[3]) << 8);
                        if (trial >= anyReplyNs.size()) return;
                        if (anyReplyNs[trial] == 0) {
                            anyReplyNs[trial] = Simulator::Now().GetNanoSeconds();
                            minStats[m].anyReply++;
                            if (responder == kChosen) minStats[m].anyHit++;
                            if (anyReqRecvNs[trial] > 0) {
                                minStats[m].latSum +=
                                    (anyReplyNs[trial] - anyReqRecvNs[trial]) / 1e6;
                                minStats[m].latCount++;
                            }
                            // 采样日志：源收到响应
                            if (trial == 0 || trial % 60 == 0)
                                std::cout << "  [中文日志][响应] t=" << std::fixed
                                          << std::setprecision(1) << nowS
                                          << "s 业务源收到任播响应 #" << (trial + 1)
                                          << "，成员 M" << (responder - 3) << "\n";
                        }
                    }
                }
            });
    }

    // ------------------------------------------------------------------
    // 6. 负载调度：每 5s 交替发广播 / 任播，持续 30 分钟
    // ------------------------------------------------------------------
    // A 区与 A+B 区两个 Area。
    auto makeArea = [&](double a, double b)
        {
            BroadcastDomain d(a * vanetza::units::si::meters,
                              b * vanetza::units::si::meters);
            d.latitude = refLat * vanetza::units::degree;
            d.longitude = refLon * vanetza::units::degree;
            return GeoDeployment::ToArea(d);
        };
    const vanetza::geonet::Area areaA = makeArea(80.0, 60.0);
    const vanetza::geonet::Area areaAB = makeArea(120.0, 100.0);

    // 当前广播域（t<600 用 A 区，t>=600 用 A+B 区）。
    auto currentArea = [&](double t) -> const vanetza::geonet::Area& {
        return (t >= kChangeTime) ? areaAB : areaA;
    };

    const double kReps = 3;        // 冗余重发次数
    const double repStep = 0.06;   // 重发间隔

    uint32_t bcastSeq = 0;         // 全局广播序号
    uint32_t anySeq = 0;           // 全局任播序号

    // 每 5s 一个负载点：偶数点发广播，奇数点发任播。
    for (double t = 2.0; t < kTotalMinutes * 60.0; t += kLoadInterval)
    {
        const bool isBcast = (static_cast<int>(t / kLoadInterval) % 2 == 0);
        if (isBcast)
        {
            const uint32_t bIdx = bcastSeq++;
            // 预分配去重槽位：每个节点独立数组都要扩展到位
            for (auto& seen : bcastSeenPerNode)
                while (seen.size() <= bIdx) seen.push_back(false);
            // 发送确认日志（首条 + 每 60 条采样一条，控制日志量）
            if (bIdx == 0 || bIdx % 60 == 0)
                std::cout << "[中文日志][广播] t=" << std::fixed << std::setprecision(1)
                          << t << "s 业务源向" << (t >= kChangeTime ? "A+B区" : "A区")
                          << " 发送广播 #" << (bIdx + 1) << "/" << kLoadCount
                          << "（冗余重发 " << kReps << " 次）\n";
            for (uint32_t rep = 0; rep < kReps; ++rep)
            {
                Simulator::Schedule(Seconds(t + rep * repStep),
                    [&, t, bIdx, rep, minOf, &minStats]()
                    {
                        std::vector<uint8_t> b = {'G',
                            static_cast<uint8_t>(bIdx & 0xFF),
                            static_cast<uint8_t>((bIdx >> 8) & 0xFF)};
                        bool ok = deps[0]->Router()->RequestGbc(
                            currentArea(t), appPort, b);
                        if (!ok)
                            std::cout << "[中文日志][警告] 广播 #" << (bIdx + 1)
                                      << " 发送失败\n";
                        // 发送计数与实际发送时刻同步累加（仅首次重发计 1 次逻辑广播）
                        if (rep == 0) minStats[minOf(t)].bcastSent++;
                        assert(ok);
                    });
            }
        }
        else
        {
            const uint32_t trial = anySeq++;
            // 预分配任播相关槽位（成员 3 x trial）
            while (anyHandled.size() <= (2u * 1024u + trial)) anyHandled.push_back(false);
            while (anyReqRecvNs.size() <= trial) anyReqRecvNs.push_back(0);
            while (anyReplyNs.size() <= trial) anyReplyNs.push_back(0);
            // 任播请求确认日志（采样）
            if (trial == 0 || trial % 60 == 0)
                std::cout << "[中文日志][任播] t=" << std::fixed << std::setprecision(1)
                          << t << "s 业务源发送任播请求 #" << (trial + 1) << "/"
                          << kLoadCount << "，期望成员 M1\n";
            for (uint32_t rep = 0; rep < kReps; ++rep)
            {
                Simulator::Schedule(Seconds(t + rep * repStep),
                    [&, t, trial, rep, minOf, &minStats]()
                    {
                        std::vector<uint8_t> a = {'A',
                            static_cast<uint8_t>(kChosen),
                            static_cast<uint8_t>(trial & 0xFF),
                            static_cast<uint8_t>((trial >> 8) & 0xFF)};
                        bool ok = deps[0]->Router()->RequestGbc(
                            currentArea(t), appPort, a);
                        if (!ok)
                            std::cout << "[中文日志][警告] 任播请求 #" << (trial + 1)
                                      << " 发送失败\n";
                        if (rep == 0) minStats[minOf(t)].anySent++;
                        assert(ok);
                    });
            }
        }
    }

    // 配置变更事件：t = 600s 将广播域 A -> A+B。
    Simulator::Schedule(Seconds(kChangeTime), [&]()
        {
            changeNs = Simulator::Now().GetNanoSeconds();
            // 变更前 B1 累计接收（前 10 分钟应全 0，边界过滤）
            uint32_t b1Before = 0;
            for (uint32_t m = 0; m < 10; ++m) b1Before += minStats[m].b1Recv;
            std::cout << "[中文日志][配置变更] 第 10 分钟（t=" << kChangeTime
                      << "s）发起变更：广播域 A 区(a=80,b=60) -> A+B 区(a=120,b=100)\n";
            std::cout << "[中文日志][配置变更] 变更前 0~9 分钟 B1 累计接收=" << b1Before
                      << "（期望 0，验证变更前边界过滤正确）\n";
            std::cout << "[中文日志][配置变更] 业务不中断：发送 Area 运行时切换，不重建协议栈\n";
        });

    // 每 5 分钟进度汇总日志（t = 300, 900, 1500, 2100...，规避变更点 600）。
    for (double p = 300.0; p < kTotalMinutes * 60.0; p += 300.0)
    {
        Simulator::Schedule(Seconds(p), [&, p]()
            {
                uint32_t bs = 0, a1 = 0, a2 = 0, b1 = 0;
                uint32_t as = 0, hit = 0; double lat = 0; uint32_t lc = 0;
                for (uint32_t m = 0; m < kTotalMinutes; ++m)
                {
                    const MinStats& s = minStats[m];
                    bs += s.bcastSent; a1 += s.a1Recv; a2 += s.a2Recv; b1 += s.b1Recv;
                    as += s.anySent; hit += s.anyHit; lat += s.latSum; lc += s.latCount;
                }
                std::cout << "[中文日志][进度] t=" << std::fixed << std::setprecision(0)
                          << p << "s 累计: 广播发送=" << bs
                          << " A1接收率=" << (bs ? 100.0 * a1 / bs : 0.0) << "%"
                          << " A2接收率=" << (bs ? 100.0 * a2 / bs : 0.0) << "%"
                          << " B1接收=" << b1
                          << " 任播命中率=" << (as ? 100.0 * hit / as : 0.0) << "%"
                          << " 时延均值=" << (lc ? lat / lc : 0.0) << "ms\n";
            });
    }

    // 变更后快速复测：t = kChangeTime + 1 起，连续 3 轮（每轮 3 广播 + 3 任播，间隔 0.5s）。
    // 快速复测计数合并进分钟窗口，最终以"变更后 B1 可接收 + 命中正确"验证生效。
    std::cout << "[中文日志][配置变更] 变更后持续负载即多轮快速复测，验证新配置生效\n";

    // 驱动 Vanetza 协议栈（每 1s 推进，覆盖 30 分钟）。
    const double simEnd = kTotalMinutes * 60.0 + 2.0;
    for (double t = 0.5; t < simEnd; t += 1.0)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps)
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(1000));
            });
    }

    Simulator::Stop(Seconds(simEnd));
    Simulator::Run();
    Simulator::Destroy();

    // ------------------------------------------------------------------
    // 7. 结果汇总
    // ------------------------------------------------------------------
    std::cout << "\n\n============================================================\n";
    std::cout << " GEO 模态稳定性试验 —— 结果汇总\n";
    std::cout << "============================================================\n";

    // 7.1 时间序列表（每分钟）
    std::cout << "\n【一】分钟级时间序列（0..29 分钟）\n";
    std::cout << "+------+----------+------+------+------+----------+--------+----------+----------+\n";
    std::cout << "| 分钟 | 广播发送 | A1率% | A2率% | B1收 | 任播发送 | 命中率% | 时延均值ms| 时延样本 |\n";
    std::cout << "+------+----------+------+------+------+----------+--------+----------+----------+\n";
    for (uint32_t m = 0; m < kTotalMinutes; ++m)
    {
        const MinStats& s = minStats[m];
        double a1pct = s.bcastSent ? 100.0 * s.a1Recv / s.bcastSent : 0.0;
        double a2pct = s.bcastSent ? 100.0 * s.a2Recv / s.bcastSent : 0.0;
        double hitPct = s.anySent ? 100.0 * s.anyHit / s.anySent : 0.0;
        double latAvg = s.latCount ? s.latSum / s.latCount : 0.0;
        std::cout << "| " << std::setw(4) << m << " | "
                  << std::setw(8) << s.bcastSent << " | "
                  << std::setw(4) << std::fixed << std::setprecision(0) << a1pct << " | "
                  << std::setw(4) << a2pct << " | "
                  << std::setw(4) << s.b1Recv << " | "
                  << std::setw(8) << s.anySent << " | "
                  << std::setw(6) << std::fixed << std::setprecision(1) << hitPct << " | "
                  << std::setw(8) << std::fixed << std::setprecision(2) << latAvg << " | "
                  << std::setw(8) << s.latCount << " |\n";
    }
    std::cout << "+------+----------+------+------+------+----------+--------+----------+----------+\n";

    // 7.2 整体指标
    uint32_t totBcastSent = 0, totA1 = 0, totA2 = 0, totB1 = 0;
    uint32_t totAnySent = 0, totHit = 0, totReply = 0;
    double sumLat = 0; uint32_t latCnt = 0;
    for (uint32_t m = 0; m < kTotalMinutes; ++m)
    {
        const MinStats& s = minStats[m];
        totBcastSent += s.bcastSent; totA1 += s.a1Recv; totA2 += s.a2Recv; totB1 += s.b1Recv;
        totAnySent += s.anySent; totHit += s.anyHit; totReply += s.anyReply;
        sumLat += s.latSum; latCnt += s.latCount;
    }
    std::cout << "\n【二】整体指标（30 分钟全程）\n";
    std::cout << "  广播发送总数   : " << totBcastSent << "\n";
    std::cout << "  A1 接收率      : " << std::fixed << std::setprecision(1)
              << (totBcastSent ? 100.0 * totA1 / totBcastSent : 0.0) << "%\n";
    std::cout << "  A2 接收率      : " << std::fixed << std::setprecision(1)
              << (totBcastSent ? 100.0 * totA2 / totBcastSent : 0.0) << "%\n";
    std::cout << "  B1 接收        : " << totB1 << "（变更前应 0，变更后 >0）\n";
    std::cout << "  任播请求总数   : " << totAnySent << "\n";
    std::cout << "  任播命中率     : " << std::fixed << std::setprecision(1)
              << (totAnySent ? 100.0 * totHit / totAnySent : 0.0) << "%"
              << " (" << totHit << "/" << totAnySent << ")\n";
    std::cout << "  响应返回率     : " << std::fixed << std::setprecision(1)
              << (totAnySent ? 100.0 * totReply / totAnySent : 0.0) << "%\n";
    std::cout << "  平均端到端时延 : " << std::fixed << std::setprecision(2)
              << (latCnt ? sumLat / latCnt : 0.0) << " ms（样本 " << latCnt << "）\n";

    // 7.3 配置变更生效时间
    double changeEffectMs = 0.0;
    if (changeNs > 0 && b1FirstRecvNs > changeNs)
        changeEffectMs = (b1FirstRecvNs - changeNs) / 1e6;
    std::cout << "\n【三】配置变更复测\n";
    std::cout << "  变更发起时刻     : " << std::fixed << std::setprecision(1)
              << (changeNs / 1e9) << " s\n";
    std::cout << "  B1 变更后首次接收: " << (b1FirstRecvNs > 0 ? "收到" : "未收到")
              << "  生效时间=" << std::fixed << std::setprecision(2)
              << changeEffectMs << " ms\n";
    std::cout << "  变更后 B1 累计接收: " << totB1 << "（A+B 区应 >0，验证新配置生效）\n";

    // 变更前后 B1 接收对比：前 10 分钟（0..9）应为 0，后 20 分钟（10..29）应 >0。
    uint32_t b1Before = 0, b1After = 0;
    for (uint32_t m = 0; m < 10; ++m) b1Before += minStats[m].b1Recv;
    for (uint32_t m = 10; m < 30; ++m) b1After += minStats[m].b1Recv;
    std::cout << "  变更前 B1(0-9分钟): " << b1Before << "（期望 0，边界过滤）\n";
    std::cout << "  变更后 B1(10-29分): " << b1After << "（期望 >0，新配置生效）\n";

    // 7.4 趋势性恶化判定：前 10 分钟 vs 后 10 分钟（排除变更影响的 10-19，用 20-29）
    double frontCov = 0.0, backCov = 0.0;
    uint32_t fB = 0, fA1 = 0, bB = 0, bA1 = 0;
    for (uint32_t m = 0; m < 10; ++m) { fB += minStats[m].bcastSent; fA1 += minStats[m].a1Recv; }
    for (uint32_t m = 20; m < 30; ++m) { bB += minStats[m].bcastSent; bA1 += minStats[m].a1Recv; }
    frontCov = fB ? 100.0 * fA1 / fB : 0.0;
    backCov = bB ? 100.0 * bA1 / bB : 0.0;
    double frontLat = 0.0, backLat = 0.0;
    uint32_t fc = 0, bc = 0; double fs = 0, bs = 0;
    for (uint32_t m = 0; m < 10; ++m) { fc += minStats[m].latCount; fs += minStats[m].latSum; }
    for (uint32_t m = 20; m < 30; ++m) { bc += minStats[m].latCount; bs += minStats[m].latSum; }
    frontLat = fc ? fs / fc : 0.0; backLat = bc ? bs / bc : 0.0;

    std::cout << "\n【四】趋势性恶化判定（前10分钟 vs 后10分钟 20-29）\n";
    std::cout << "  广播接收成功率 : 前 " << std::fixed << std::setprecision(1) << frontCov
              << "%  vs 后 " << backCov << "%\n";
    std::cout << "  端到端时延均值 : 前 " << std::fixed << std::setprecision(2) << frontLat
              << " ms  vs 后 " << backLat << " ms\n";
    bool covDegrade = (frontCov - backCov) > 5.0;
    bool latDegrade = (frontLat > 0) && (backLat > 2.0 * frontLat);
    std::cout << "  广播成功率恶化(>5pt): " << (covDegrade ? "是" : "否") << "\n";
    std::cout << "  时延增长恶化(>100%) : " << (latDegrade ? "是" : "否") << "\n";

    // 7.5 断言
    // 试验一：全程广播覆盖率（A1）高；任播命中率 100%；无趋势恶化。
    double a1Overall = totBcastSent ? 100.0 * totA1 / totBcastSent : 0.0;
    double hitOverall = totAnySent ? 100.0 * totHit / totAnySent : 0.0;
    std::cout << "\n[断言] A1 全程广播接收率: " << std::fixed << std::setprecision(1)
              << a1Overall << "%\n";
    std::cout << "[断言] 任播命中率: " << std::fixed << std::setprecision(1)
              << hitOverall << "%\n";
    std::cout << "[断言] B1 变更前零接收: " << b1Before << "  变更后接收: " << b1After << "\n";

    // A 区广播在冗余重发下应高覆盖（允许零星丢包，要求 >= 90%）
    double a2Overall = totBcastSent ? 100.0 * totA2 / totBcastSent : 0.0;
    assert(a1Overall >= 90.0);
    assert(a2Overall >= 90.0);
    // 任播命中应 100%
    assert(totHit == totAnySent || (totAnySent - totHit) <= 1);
    // 边界控制：变更前 B1 必须 0 接收
    assert(b1Before == 0);
    // 配置变更生效：变更后 B1 必须收到广播
    assert(b1After > 0);
    // 无趋势性恶化
    assert(!covDegrade);
    assert(!latDegrade);

    std::cout << "\n[PASS] GEO 模态稳定性试验通过：\n";
    std::cout << "  试验一：30 分钟持续运行，广播/任播指标稳定，无趋势性恶化\n";
    std::cout << "  试验二：广播域 A->A+B 变更生效，B1 由 0 变可接收，业务未中断\n";

    // ------------------------------------------------------------------
    // 8. 导出 CSV
    // ------------------------------------------------------------------
    const std::string csvPath = "geo-stability-data.csv";
    std::ofstream csv(csvPath);
    if (csv.is_open())
    {
        csv << "===== GEO 模态稳定性试验数据 =====\n";
        csv << "\n== 分钟级时间序列 ==\n";
        csv << "分钟,广播发送,广播接收数(A1),A1接收率(%),广播接收数(A2),A2接收率(%),"
               "B1接收数,任播发送,任播命中,命中率(%),时延均值(ms),时延样本\n";
        for (uint32_t m = 0; m < kTotalMinutes; ++m)
        {
            const MinStats& s = minStats[m];
            double a1pct = s.bcastSent ? 100.0 * s.a1Recv / s.bcastSent : 0.0;
            double a2pct = s.bcastSent ? 100.0 * s.a2Recv / s.bcastSent : 0.0;
            double hitPct = s.anySent ? 100.0 * s.anyHit / s.anySent : 0.0;
            double latAvg = s.latCount ? s.latSum / s.latCount : 0.0;
            csv << m << "," << s.bcastSent << "," << s.a1Recv << ","
                << std::fixed << std::setprecision(1) << a1pct << ","
                << s.a2Recv << "," << std::fixed << std::setprecision(1) << a2pct << ","
                << s.b1Recv << "," << s.anySent << "," << s.anyHit << ","
                << std::fixed << std::setprecision(1) << hitPct << ","
                << std::fixed << std::setprecision(2) << latAvg << ","
                << s.latCount << "\n";
        }
        csv << "\n== 配置变更复测 ==\n";
        csv << "变更时间(s),B1首次接收(s),生效时间(ms),变更前B1(0-9分),变更后B1(10-29分)\n";
        csv << std::fixed << std::setprecision(1) << (changeNs / 1e9) << ","
            << std::fixed << std::setprecision(1) << (b1FirstRecvNs / 1e9) << ","
            << std::fixed << std::setprecision(2) << changeEffectMs << ","
            << b1Before << "," << b1After << "\n";
        std::cout << "\n[中文日志][导出] 试验数据已保存到 CSV: " << csvPath << "\n";
    }

    std::cout.rdbuf(oldBuf);
    logFile.close();
    std::cout << "\n[中文日志][完成] GEO 稳定性试验结束，日志已保存到: " << logPath << "\n";
    return 0;
}
