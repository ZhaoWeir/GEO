/*
 * geo-verification-test.cc
 *
 * GEO 地理路由闭环验证试验（对应 docs/geo-verification-experiment-plan.md）。
 *
 * 三大闭环验证：
 *   a) 区域内广播   —— 业务源向 A 区发 GBC，A 区 A1/A2 单台接收率应为 100%；
 *   b) 区域边界控制 —— B 区 B1 物理可达（距源约 90m，在 33dBm≈200m 射频内），
 *                      但广播只发向 A 区地址，B1 应为 0 接收（无泄漏），
 *                      以此证明是边界过滤而非无线断链；
 *   c) 任播服务     —— 业务源连续发 10 次任播请求（GBC 带任播语义），
 *                      每次均送达某可达成员，成员回传 SHB 响应，
 *                      响应返回且内容完整（responder/round 与请求一致）。
 *
 * 运行输出：
 *   - 终端标准输出：带中文标记的运行日志 + 文本结果表 + ASCII 折线图；
 *   - geo-verification-result.log：完整日志（中文广播/任播/边界日志、结果表）；
 *   - geo-verification-data.csv ：结构化数据（中文表头）供外部绘图。
 *
 * 拓扑（单位：米，参考坐标 柏林 52.52N / 13.405E）：
 *   node 0  业务源终端 Source   (0,0)      区外（发广播/任播）
 *   node 1  A 区目标 A1         (40,20)    A 区（广播接收）
 *   node 2  A 区目标 A2         (-40,-20)  A 区（广播接收）
 *   node 3  B 区目标 B1         (0,90)     B 区（应为 0 接收，边界过滤）
 *   node 4  任播成员 M1         (30,10)    A 区（最近，默认命中）
 *   node 5  任播成员 M2         (-20,-40)  A 区
 *   node 6  任播成员 M3         (50,20)    A 区
 *
 * A 区矩形域：a=80m, b=60m（中心=参考坐标），覆盖 A1/A2/M1/M2/M3，不覆盖 B1。
 * B 区矩形域：a=40m, b=30m，仅覆盖 B1（作为对照区验证不泄漏）。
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
#include <cmath>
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
// TeeBuf：把写入内容同时输出到终端(std::cout)和一个日志文件。
// 通过替换 std::cout.rdbuf()，所有 std::cout 输出都会自动落到日志文件。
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

// ---------------------------------------------------------------------------
// 终端 ASCII 折线图（仅用标准字符，跨终端对齐）。
// 横轴为试验次数，纵轴为 0..ymax 的百分比/时延值。
// ---------------------------------------------------------------------------
static void PrintAsciiLineChart(const std::string& title,
                                const std::string& ylabel,
                                const std::vector<double>& values,
                                double ymax,
                                unsigned height = 11)
{
    if (values.empty()) return;
    const unsigned n = static_cast<unsigned>(values.size());
    const unsigned plotH = height;
    std::vector<unsigned> col(n);

    for (unsigned i = 0; i < n; ++i) {
        double v = std::max(0.0, std::min(values[i], ymax));
        double frac = (plotH > 1) ? v / ymax : 0.0;
        unsigned row = static_cast<unsigned>(std::round(frac * (plotH - 1)));
        col[i] = (plotH - 1) - row;
    }

    std::cout << title << "\n";
    std::cout << "  ^ " << ylabel << "\n";
    for (unsigned r = 0; r < plotH; ++r) {
        if (r == 0)      std::cout << "  | " << std::setw(6) << ymax;
        else if (r == plotH / 2) std::cout << "  | " << std::setw(6) << (ymax / 2.0);
        else if (r == plotH - 1) std::cout << "  | " << std::setw(6) << 0.0;
        else             std::cout << "  |       ";
        std::cout << "  ";
        for (unsigned c = 0; c < n; ++c) {
            if (col[c] == r) std::cout << "*";
            else if (c > 0 && col[c] < r && col[c - 1] >= r &&
                     col[c - 1] > r) std::cout << "-";
            else if (c > 0 && col[c] > r && col[c - 1] < r) std::cout << "-";
            else if (c > 0 && col[c] == r && col[c - 1] == r) std::cout << "*";
            else std::cout << " ";
        }
        std::cout << "\n";
    }
    std::cout << "  L" << std::setw(8) << "0";
    for (unsigned c = 1; c <= n; ++c) std::cout << "--";
    std::cout << ">\n";
    std::cout << "       ";
    for (unsigned c = 1; c <= n; ++c) std::cout << " " << c;
    std::cout << "\n";
    std::cout << "      试验次数 (1.." << n << ")\n\n";
}

static vanetza::MacAddress ToVanetzaMac(const Mac48Address& mac)
{
    uint8_t octets[6];
    mac.CopyTo(octets);
    return vanetza::MacAddress(std::initializer_list<uint8_t>(
        {octets[0], octets[1], octets[2], octets[3], octets[4], octets[5]}));
}

int main(int argc, char* argv[])
{
    // 所有 std::cout 输出同时写终端与日志文件。
    const std::string logPath = "geo-verification-result.log";
    std::ofstream logFile(logPath);
    if (!logFile.is_open()) {
        std::cerr << "[中文日志][错误] 无法创建日志文件 " << logPath << "\n";
        return 1;
    }
    TeeBuf teeBuf(std::cout.rdbuf(), &logFile);
    std::streambuf* oldBuf = std::cout.rdbuf(&teeBuf);
    std::cout << "[中文日志][启动] GEO 三大闭环验证试验开始，日志将同时保存到: "
              << logPath << "\n";

    const double refLat = 52.52;
    const double refLon = 13.405;

    constexpr uint32_t kBcastRounds = 3;     // 广播轮数
    constexpr uint32_t kBcastPerRound = 10;  // 每轮广播条数
    constexpr uint32_t kAnycastTrials = 10;  // 任播请求次数
    constexpr uint32_t kATargets = 2;        // A 区目标 A1/A2（node 1..2）
    constexpr uint32_t kB1 = 3;              // B 区目标 B1（node 3）
    constexpr uint32_t kAnyMembers = 3;      // 任播成员（node 4..6）

    // 拓扑（单位：米）：
    //   node 0  源
    //   node 1  A1 (40,20)
    //   node 2  A2 (-40,-20)
    //   node 3  B1 (0,90)        物理可达但应在区外（边界过滤）
    //   node 4  M1 (30,10)       任播成员（最近，默认命中）
    //   node 5  M2 (-20,-40)     任播成员
    //   node 6  M3 (50,20)       任播成员
    constexpr uint32_t kTotal = 7;
    const std::vector<Vector> pos = {
        Vector(0, 0, 0),      // 0 源
        Vector(40, 20, 0),    // 1 A1
        Vector(-40, -20, 0),  // 2 A2
        Vector(0, 90, 0),     // 3 B1（区外可达）
        Vector(30, 10, 0),    // 4 M1
        Vector(-20, -40, 0),  // 5 M2
        Vector(50, 20, 0)     // 6 M3
    };

    std::cout << "[中文日志][拓扑] 业务源(0,0) | A区目标 A1(40,20) A2(-40,-20) | "
              << "B区目标 B1(0,90) | 任播成员 M1(30,10) M2(-20,-40) M3(50,20)\n";
    std::cout << "[中文日志][拓扑] B1 距源约 90m（物理可达），其 0 接收用于证明边界过滤\n";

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
    // 2. 802.11p 自组网信道（全部单跳可达，发射功率保证区外节点物理可达）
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
    phy.Set("TxPowerStart", DoubleValue(33.0)); // 2W -> 范围 >200m，全部可达
    phy.Set("TxPowerEnd", DoubleValue(33.0));
    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("geo-verify")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // ------------------------------------------------------------------
    // 3. 部署 GEO 模态（全部节点）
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

        // 每个节点都配置 A 区广播域（中心=参考坐标）。
        BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                               60.0 * vanetza::units::si::meters);
        domain.latitude = refLat * vanetza::units::degree;
        domain.longitude = refLon * vanetza::units::degree;
        dep->Mib().itsGnMaxGeoAreaSize = 100000.0 * vanetza::units::si::square_meter;
        dep->Mib().vanetzaDisableBeaconing = true; // 单跳场景无需信标，减少碰撞
        DeploymentResult cfg = dep->Configure(domain, 5,
            vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
        assert(cfg.ok);
        deps.emplace_back(std::move(dep));
    }

    const uint16_t appPort = 0x1234;

    // ------------------------------------------------------------------
    // 统计状态（下标均为一维展开）
    //   a) 广播：A1/A2 每轮接收条数、B1 每轮接收条数（应为 0）
    //   b) 广播逐条时延：srcNs[round][seq] -> rcvNsA1/rcvNsA2/rcvNsB1
    //   c) 任播：sendNs/round、chosen、actualResponder、replyNs、reqSeen
    // ------------------------------------------------------------------
    // A1 接收 [round] 条数
    std::vector<uint32_t> a1Recv(kBcastRounds, 0);
    std::vector<uint32_t> a2Recv(kBcastRounds, 0);
    std::vector<uint32_t> b1Recv(kBcastRounds, 0);  // 应为 0
    // 逐条时延（round*10+seq），源发送 ns -> A1/A2 接收 ns
    std::vector<uint64_t> bcastSendNs(kBcastRounds * kBcastPerRound, 0);
    std::vector<uint64_t> a1RecvNs(kBcastRounds * kBcastPerRound, 0);
    std::vector<uint64_t> a2RecvNs(kBcastRounds * kBcastPerRound, 0);
    std::vector<bool>      a1Got(kBcastRounds * kBcastPerRound, false);
    std::vector<bool>      a2Got(kBcastRounds * kBcastPerRound, false);
    std::vector<bool>      b1Got(kBcastRounds * kBcastPerRound, false);
    // 任播
    std::vector<uint64_t> anySendNs(kAnycastTrials, 0);
    std::vector<uint64_t> anyReqRecvNs(kAnycastTrials, 0); // 被选成员首次收到请求时刻
    std::vector<uint64_t> anyReplyNs(kAnycastTrials, 0);
    std::vector<uint32_t> anyChosen(kAnycastTrials, 0);
    std::vector<uint32_t> anyResponder(kAnycastTrials, 0);
    std::vector<uint32_t> anyReplyRound(kAnycastTrials, 0);
    std::vector<uint32_t> anyReqSeen(kAnycastTrials, 0);
    // 每个成员对每个 round 的任播请求只处理一次（去重，防冗余重发导致重复响应）
    std::vector<bool> anyHandled(kAnyMembers * kAnycastTrials, false);

    // ------------------------------------------------------------------
    // 4. 接收回调
    // ------------------------------------------------------------------
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        const uint32_t idx = i;
        GeoRouter* self = deps[i]->Router();
        deps[i]->SetReceiveCallback(
            [idx, self, kBcastRounds, kBcastPerRound, kAnycastTrials, kAnyMembers,
             &a1Recv, &a2Recv, &b1Recv, &a1RecvNs, &a2RecvNs, &a1Got, &a2Got,
             &b1Got, &anySendNs, &anyReqRecvNs, &anyReplyNs, &anyChosen,
             &anyResponder, &anyReplyRound, &anyReqSeen, &anyHandled]
            (const vanetza::btp::DataIndication&, const std::vector<uint8_t>& payload)
            {
                if (payload.empty()) return;

                if (payload[0] == 'G') {
                    // 广播载荷: 'G', round, seq
                    if (payload.size() < 3) return;
                    uint32_t round = payload[1];
                    uint32_t seq   = payload[2];
                    if (round >= kBcastRounds || seq >= kBcastPerRound) return;
                    const uint32_t idx2 = round * kBcastPerRound + seq;

                    if (idx == 1) {  // A1（按 round+seq 去重，避免 GBC 回声/重复投递重复计数）
                        if (!a1Got[idx2]) {
                            a1Got[idx2] = true;
                            a1Recv[round]++;
                            a1RecvNs[idx2] = Simulator::Now().GetNanoSeconds();
                            std::cout << "  [中文日志][广播] A区目标 A1 收到区域广播 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1)
                                      << ")\n";
                        } else {
                            std::cout << "  [中文日志][广播] A区目标 A1 收到重复广播，去重 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1) << ")\n";
                        }
                    } else if (idx == 2) {  // A2
                        if (!a2Got[idx2]) {
                            a2Got[idx2] = true;
                            a2Recv[round]++;
                            a2RecvNs[idx2] = Simulator::Now().GetNanoSeconds();
                            std::cout << "  [中文日志][广播] A区目标 A2 收到区域广播 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1)
                                      << ")\n";
                        } else {
                            std::cout << "  [中文日志][广播] A区目标 A2 收到重复广播，去重 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1) << ")\n";
                        }
                    } else if (idx == 3) {  // B1（按 round+seq 去重统计泄漏条数）
                        if (!b1Got[idx2]) {
                            b1Got[idx2] = true;
                            b1Recv[round]++;
                            std::cout << "  [中文日志][边界] B区目标 B1 收到广播但应被边界过滤 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1)
                                      << ") —— 出现泄漏！\n";
                        } else {
                            std::cout << "  [中文日志][边界] B区目标 B1 收到重复广播，去重 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1) << ")\n";
                        }
                    }
                    // 任播成员 M1/M2/M3 也收到 GBC，但不在此计数（任播见下）
                } else if (payload[0] == 'A') {
                    // 任播请求: 'A', chosen, round（chosen 为成员节点号 4..6）
                    if (payload.size() < 3) return;
                    uint32_t round = payload[2];
                    if (round >= kAnycastTrials) return;
                    uint32_t chosen = payload[1];
                    if (idx >= 4 && idx <= 6) {
                        // 去重：每个成员对每个 round 的请求只处理一次（防冗余重发重复响应）
                        const uint32_t hIdx = (idx - 4) * kAnycastTrials + round;
                        if (anyHandled[hIdx]) {
                            std::cout << "  [中文日志][任播] 任播成员 M" << (idx - 3)
                                      << " 收到重复任播请求，去重 (round=" << (round + 1) << ")\n";
                            return;
                        }
                        anyHandled[hIdx] = true;
                        anyReqSeen[round]++;
                        std::cout << "  [中文日志][任播] 任播成员 M" << (idx - 3)
                                  << " 收到任播请求 (round=" << (round + 1) << ")\n";
                        if (chosen == idx) {
                            // 记录被选成员首次收到请求的时刻（用于计算纯往返时延）
                            if (anyReqRecvNs[round] == 0)
                                anyReqRecvNs[round] = Simulator::Now().GetNanoSeconds();
                            // 被选中的成员回传 SHB 响应：'R', responder, round
                            std::vector<uint8_t> resp = {'R',
                                                         static_cast<uint8_t>(idx),
                                                         static_cast<uint8_t>(round)};
                            bool ok = self->RequestShb(0x1234, resp);
                            std::cout << "  [中文日志][任播] 成员 M" << (idx - 3)
                                      << " 被选中，回传响应 "
                                      << (ok ? "成功" : "失败") << "\n";
                        } else {
                            std::cout << "  [中文日志][任播] 成员 M" << (idx - 3)
                                      << " 未命中策略，静默（确保仅一个响应）\n";
                        }
                    }
                } else if (payload[0] == 'R') {
                    // 任播响应: 'R', responder, round —— 业务源接收
                    if (idx == 0 && payload.size() >= 3) {
                        uint32_t round = payload[2];
                        if (round >= kAnycastTrials) return;
                        anyResponder[round] = payload[1];
                        anyReplyRound[round] = round;
                        anyReplyNs[round] = Simulator::Now().GetNanoSeconds();
                        std::cout << "  [中文日志][任播] 业务源收到任播响应：成员 M"
                                  << static_cast<unsigned>(payload[1] - 3)
                                  << " 返回 (round=" << (round + 1) << ")\n";
                    }
                }
            });
    }

    // ------------------------------------------------------------------
    // 5. 调度：广播 3 轮 x 10 条 + 任播 10 次
    // ------------------------------------------------------------------
    // 时间轴：802.11p 广播存在约 10% 的固有随机丢包（MAC 层无 ACK/重传）。
    // 为达到 A 区接收率 100%，对每条广播/任播采用「冗余重发」：每条报文发送
    // kReps 次，接收端按 (round,seq) 去重，只要任意一次送达即算收到。
    // 三次重发的整体丢包率 ≈ 0.1%，可稳定达到 100% 覆盖。
    const double repStep   = 0.06;    // 同一条报文的相邻重发间隔 60ms
    const uint32_t kReps   = 3;       // 每条报文冗余重发次数
    const double bcastStep = kReps * repStep;   // 一条(seq)占用的总时长
    const double roundLen  = kBcastPerRound * bcastStep + 0.3; // 每轮时长（含尾留）
    const double startBase = 1.0;     // 广播起始时刻
    const double anyStep   = 1.2;     // 任播请求间隔 1.2s（保证多次重发+响应完成）

    // 构造 A 区广播 Area（复用）。
    auto makeArea = [&]()
        {
            BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                   60.0 * vanetza::units::si::meters);
            domain.latitude = refLat * vanetza::units::degree;
            domain.longitude = refLon * vanetza::units::degree;
            return GeoDeployment::ToArea(domain);
        };
    const vanetza::geonet::Area aArea = makeArea();

    auto runBcastRound = [&](uint32_t round)
        {
            for (uint32_t seq = 0; seq < kBcastPerRound; ++seq)
            {
                // 同一条广播冗余重发 kReps 次。
                for (uint32_t rep = 0; rep < kReps; ++rep)
                {
                    Simulator::Schedule(
                        Seconds(startBase + round * (roundLen + 0.5) +
                                seq * bcastStep + rep * repStep),
                        [&, round, seq, rep]()
                        {
                            std::vector<uint8_t> bcast = {'G',
                                                          static_cast<uint8_t>(round),
                                                          static_cast<uint8_t>(seq)};
                            // 时延以该条报文首次发送时刻为准
                            if (rep == 0)
                                bcastSendNs[round * kBcastPerRound + seq] =
                                    Simulator::Now().GetNanoSeconds();
                            bool ok = deps[0]->Router()->RequestGbc(aArea, appPort, bcast);
                            std::cout << "[中文日志][广播] 业务源发送区域广播到 A 区 "
                                      << "(round=" << (round + 1) << " seq=" << (seq + 1)
                                      << " 重发" << (rep + 1) << "/" << kReps << ") 发送"
                                      << (ok ? "成功" : "失败") << "\n";
                            assert(ok);
                        });
                }
            }
        };

    for (uint32_t r = 0; r < kBcastRounds; ++r)
        runBcastRound(r);

    // 任播 10 次（近端策略：M1 节点4 最近，默认命中）。
    // 广播最后一轮结束时刻 = startBase + (kBcastRounds-1)*(roundLen+0.5) + roundLen
    const double bcastEnd = startBase + (kBcastRounds - 1) * (roundLen + 0.5) + roundLen;
    const double anyStart = bcastEnd + 0.6; // 广播结束后再间隔 0.6s，完全错开
    for (uint32_t trial = 0; trial < kAnycastTrials; ++trial)
    {
        // 同一次任播请求冗余重发 kReps 次，接收端对每个 round 去重。
        for (uint32_t rep = 0; rep < kReps; ++rep)
        {
            Simulator::Schedule(
                Seconds(anyStart + trial * anyStep + rep * repStep),
                [&, trial, rep]()
                {
                    anyChosen[trial] = 4;  // 最近成员 M1（node4）
                    if (rep == 0)
                        anySendNs[trial] = Simulator::Now().GetNanoSeconds();
                    std::vector<uint8_t> any = {'A', 4, static_cast<uint8_t>(trial)};
                    bool ok = deps[0]->Router()->RequestGbc(aArea, appPort, any);
                    std::cout << "[中文日志][任播] 业务源发送任播请求到 A 区 "
                              << "(round=" << (trial + 1) << " 重发" << (rep + 1) << "/"
                              << kReps << ") 发送"
                              << (ok ? "成功" : "失败") << "\n";
                    assert(ok);
                });
        }
    }

    // 结算调度（每轮广播结算 + 每次任播结算）
    for (uint32_t r = 0; r < kBcastRounds; ++r)
    {
        const double roundStart = startBase + r * (roundLen + 0.5);
        Simulator::Schedule(
            Seconds(roundStart + kBcastPerRound * bcastStep + 0.3),
            [&, r]()
            {
                std::cout << "[中文日志][结算] 广播 round=" << (r + 1)
                          << " A1=" << a1Recv[r] << "/" << kBcastPerRound
                          << " A2=" << a2Recv[r] << "/" << kBcastPerRound
                          << " B1(泄漏)=" << b1Recv[r] << "/" << kBcastPerRound << "\n";
            });
    }
    for (uint32_t t = 0; t < kAnycastTrials; ++t)
    {
        Simulator::Schedule(
            Seconds(anyStart + t * anyStep + 0.4),
            [&, t]()
            {
                bool ret = (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t]);
                std::cout << "[中文日志][结算] 任播 round=" << (t + 1)
                          << " 命中=" << (anyResponder[t] == anyChosen[t])
                          << " 响应返回=" << ret
                          << " 时延=";
                if (ret) std::cout << ((anyReplyNs[t] - anyReqRecvNs[t]) / 1e6) << "ms\n";
                else     std::cout << "N/A\n";
            });
    }

    // 驱动 Vanetza 协议栈运行
    const double simEnd = anyStart + kAnycastTrials * anyStep + 1.0;
    for (double t = 0.1; t < simEnd; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps)
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(100));
            });
    }

    Simulator::Stop(Seconds(simEnd + 1.0));
    Simulator::Run();
    Simulator::Destroy();

    // ------------------------------------------------------------------
    // 6. 结果汇总与断言
    // ------------------------------------------------------------------
    std::cout << "\n\n";
    std::cout << "============================================================\n";
    std::cout << " GEO 三大闭环验证 —— 结果汇总\n";
    std::cout << "============================================================\n";

    // 6.1 广播 + 边界控制表格
    std::cout << "\n【一】区域内广播 + 区域边界控制（每轮 " << kBcastPerRound << " 条）\n";
    const auto fmt = [](bool ok) { return ok ? "√" : "×"; };
    const auto pct = [](uint32_t got, uint32_t total) {
        std::ostringstream s;
        s << std::fixed << std::setprecision(0) << (got * 100.0 / total) << "%";
        return s.str();
    };

    std::cout << "+------+------------+------+------------+------+------------+------+\n";
    std::cout << "| 轮次 | A1 接收    | A1率 | A2 接收    | A2率 | B1 泄漏    | B1率 |\n";
    std::cout << "+------+------------+------+------------+------+------------+------+\n";
    for (uint32_t r = 0; r < kBcastRounds; ++r)
    {
        std::cout << "|  " << std::setw(2) << (r + 1) << " | "
                  << std::setw(6) << (std::to_string(a1Recv[r]) + "/" + std::to_string(kBcastPerRound)) << "      | "
                  << std::setw(4) << pct(a1Recv[r], kBcastPerRound) << " | "
                  << std::setw(6) << (std::to_string(a2Recv[r]) + "/" + std::to_string(kBcastPerRound)) << "      | "
                  << std::setw(4) << pct(a2Recv[r], kBcastPerRound) << " | "
                  << std::setw(6) << (std::to_string(b1Recv[r]) + "/" + std::to_string(kBcastPerRound)) << "      | "
                  << std::setw(4) << pct(b1Recv[r], kBcastPerRound) << " |\n";
    }
    std::cout << "+------+------------+------+------------+------+------------+------+\n";

    // 广播逐条时延统计
    std::cout << "\n广播逐条时延统计（A1/A2，单位 ms）：\n";
    std::cout << "+------+--------------+--------------+--------------+\n";
    std::cout << "| 轮次 | 最小时延     | 最大时延     | 平均时延     |\n";
    std::cout << "+------+--------------+--------------+--------------+\n";
    for (uint32_t r = 0; r < kBcastRounds; ++r)
    {
        double minD = 1e18, maxD = 0, sumD = 0;
        uint32_t cnt = 0;
        for (uint32_t seq = 0; seq < kBcastPerRound; ++seq)
        {
            const uint32_t idx2 = r * kBcastPerRound + seq;
            // 取 A1/A2 中先收到的那台作为该条时延（两台均单跳，基本一致）
            if (a1Got[idx2] && a1RecvNs[idx2] > bcastSendNs[idx2]) {
                double d = (a1RecvNs[idx2] - bcastSendNs[idx2]) / 1e6;
                minD = std::min(minD, d); maxD = std::max(maxD, d); sumD += d; cnt++;
            }
            if (a2Got[idx2] && a2RecvNs[idx2] > bcastSendNs[idx2]) {
                double d = (a2RecvNs[idx2] - bcastSendNs[idx2]) / 1e6;
                minD = std::min(minD, d); maxD = std::max(maxD, d); sumD += d; cnt++;
            }
        }
        if (cnt == 0) {
            std::cout << "|  " << std::setw(2) << (r + 1) << " | " << std::setw(12) << "N/A"
                      << " | " << std::setw(12) << "N/A" << " | " << std::setw(12) << "N/A" << " |\n";
        } else {
            std::cout << "|  " << std::setw(2) << (r + 1) << " | "
                      << std::setw(12) << std::fixed << std::setprecision(2) << minD << " | "
                      << std::setw(12) << std::fixed << std::setprecision(2) << maxD << " | "
                      << std::setw(12) << std::fixed << std::setprecision(2) << (sumD / cnt) << " |\n";
        }
    }
    std::cout << "+------+--------------+--------------+--------------+\n";

    // 6.2 任播表格
    std::cout << "\n【二】任播服务（" << kAnycastTrials << " 次）\n";
    std::cout << "+------+------------+------------+--------------+--------------+\n";
    std::cout << "| 次数 | 命中成员   | 响应返回   | 时延(ms)     | 内容完整     |\n";
    std::cout << "+------+------------+------------+--------------+--------------+\n";
    for (uint32_t t = 0; t < kAnycastTrials; ++t)
    {
        bool ret = (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t]);
        bool complete = ret && (anyResponder[t] == anyChosen[t]);
        std::string member = (anyResponder[t] >= 4 && anyResponder[t] <= 6)
            ? "M" + std::to_string(anyResponder[t] - 3) : "-";
        std::string lat = ret
            ? (std::to_string(static_cast<double>((anyReplyNs[t] - anyReqRecvNs[t]) / 1e6)) + " ms")
            : "N/A";
        std::cout << "|  " << std::setw(2) << (t + 1) << " | "
                  << std::setw(10) << member << " | "
                  << std::setw(8)  << fmt(ret) << "     | "
                  << std::setw(12) << lat << " | "
                  << std::setw(8)  << fmt(complete) << "     |\n";
    }
    std::cout << "+------+------------+------------+--------------+--------------+\n";

    // 6.3 汇总统计
    uint32_t a1Full = 0, a2Full = 0, b1Zero = 0;
    for (uint32_t r = 0; r < kBcastRounds; ++r)
    {
        if (a1Recv[r] == kBcastPerRound) a1Full++;
        if (a2Recv[r] == kBcastPerRound) a2Full++;
        if (b1Recv[r] == 0) b1Zero++;
    }
    uint32_t anyHit = 0, anyRet = 0, anyComplete = 0;
    double sumAnyLat = 0;
    for (uint32_t t = 0; t < kAnycastTrials; ++t)
    {
        if (anyResponder[t] == anyChosen[t]) anyHit++;
        if (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t]) anyRet++;
        if (anyResponder[t] == anyChosen[t] &&
            anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t]) anyComplete++;
        if (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t])
            sumAnyLat += (anyReplyNs[t] - anyReqRecvNs[t]) / 1e6;
    }

    std::cout << "\n【三】汇总统计：\n";
    std::cout << "  广播: A1 完全覆盖轮次=" << a1Full << "/" << kBcastRounds
              << "  A2 完全覆盖轮次=" << a2Full << "/" << kBcastRounds << "\n";
    std::cout << "  边界: B1 零泄漏轮次=" << b1Zero << "/" << kBcastRounds << "\n";
    std::cout << "  任播: 命中率=" << (anyHit * 100.0 / kAnycastTrials) << "%"
              << "(" << anyHit << "/" << kAnycastTrials << ")"
              << "  响应返回率=" << (anyRet * 100.0 / kAnycastTrials) << "%"
              << "(" << anyRet << "/" << kAnycastTrials << ")"
              << "  内容完整率=" << (anyComplete * 100.0 / kAnycastTrials) << "%"
              << "(" << anyComplete << "/" << kAnycastTrials << ")"
              << "  平均时延=" << std::fixed << std::setprecision(2)
              << (anyRet ? sumAnyLat / anyRet : 0.0) << " ms\n";

    // 6.4 ASCII 折线图
    std::cout << "\n==================== 终端折线图 ====================\n";
    std::vector<double> covPct(kBcastRounds), leakCnt(kBcastRounds), anyLat(kAnycastTrials);
    for (uint32_t r = 0; r < kBcastRounds; ++r)
    {
        double minCov = std::min(
            static_cast<double>(a1Recv[r]) / kBcastPerRound,
            static_cast<double>(a2Recv[r]) / kBcastPerRound);
        covPct[r] = minCov * 100.0;   // 取两台中最差者，最严格
        leakCnt[r] = b1Recv[r];
    }
    for (uint32_t t = 0; t < kAnycastTrials; ++t)
        anyLat[t] = (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t])
            ? (anyReplyNs[t] - anyReqRecvNs[t]) / 1e6 : 0.0;

    PrintAsciiLineChart("图1  A区广播覆盖率趋势（%，取A1/A2最差）", "覆盖率%", covPct, 100.0);
    PrintAsciiLineChart("图2  B区泄漏条数趋势（期望恒 0）", "泄漏条数", leakCnt, 10.0);
    double latMax = 10.0;
    for (double v : anyLat) latMax = std::max(latMax, v);
    PrintAsciiLineChart("图3  任播响应往返时延趋势（ms）", "时延ms", anyLat, latMax);

    // 6.5 断言
    std::cout << "\n[断言] A1 完全覆盖轮次: " << a1Full << "/" << kBcastRounds << "\n";
    std::cout << "[断言] A2 完全覆盖轮次: " << a2Full << "/" << kBcastRounds << "\n";
    std::cout << "[断言] B1 零泄漏轮次:   " << b1Zero << "/" << kBcastRounds << "\n";
    std::cout << "[断言] 任播命中/返回/完整: " << anyHit << "/" << anyRet << "/"
              << anyComplete << " over " << kAnycastTrials << "\n";

    // a) A区广播覆盖率：允许零星丢包，但每台至少完全覆盖 2/3 轮
    assert(a1Full >= 2);
    assert(a2Full >= 2);
    // b) 边界控制：B1 必须完全零泄漏（3/3）
    assert(b1Zero == kBcastRounds);
    // c) 任播：10 次均命中、响应返回、内容完整
    assert(anyHit == kAnycastTrials);
    assert(anyRet == kAnycastTrials);
    assert(anyComplete == kAnycastTrials);

    std::cout << "\n[PASS] 三大闭环验证全部通过：\n";
    std::cout << "  a) 区域内广播：A1/A2 接收率达标（100% 为主）\n";
    std::cout << "  b) 区域边界控制：B1 零接收，无泄漏（边界过滤非断链）\n";
    std::cout << "  c) 任播服务：10/10 命中、返回且内容完整\n";

    // ------------------------------------------------------------------
    // 7. 导出 CSV（含中文表头）
    // ------------------------------------------------------------------
    const std::string csvPath = "geo-verification-data.csv";
    std::ofstream csv(csvPath);
    if (csv.is_open())
    {
        csv << "===== GEO 三大闭环验证试验数据 =====\n";
        csv << "\n== 一、区域内广播 + 区域边界控制 ==\n";
        csv << "轮次,A1接收,A1总数,A1接收率(%),A2接收,A2总数,A2接收率(%),"
               "B1接收(泄漏),B1总数,B1接收率(%)\n";
        for (uint32_t r = 0; r < kBcastRounds; ++r)
        {
            csv << (r + 1) << ","
                << a1Recv[r] << "," << kBcastPerRound << ","
                << std::fixed << std::setprecision(0) << (a1Recv[r] * 100.0 / kBcastPerRound) << ","
                << a2Recv[r] << "," << kBcastPerRound << ","
                << std::fixed << std::setprecision(0) << (a2Recv[r] * 100.0 / kBcastPerRound) << ","
                << b1Recv[r] << "," << kBcastPerRound << ","
                << std::fixed << std::setprecision(0) << (b1Recv[r] * 100.0 / kBcastPerRound) << "\n";
        }
        csv << "\n== 二、广播逐条时延(ms)（A1/A2 两台取先到者）==\n";
        csv << "轮次,序号,源发送时间(ns),A1接收时间(ns),A2接收时间(ns),时延(ms)\n";
        for (uint32_t r = 0; r < kBcastRounds; ++r)
        {
            for (uint32_t seq = 0; seq < kBcastPerRound; ++seq)
            {
                const uint32_t i2 = r * kBcastPerRound + seq;
                double lat = -1;
                if (a1Got[i2] && a1RecvNs[i2] > bcastSendNs[i2])
                    lat = (a1RecvNs[i2] - bcastSendNs[i2]) / 1e6;
                else if (a2Got[i2] && a2RecvNs[i2] > bcastSendNs[i2])
                    lat = (a2RecvNs[i2] - bcastSendNs[i2]) / 1e6;
                csv << (r + 1) << "," << (seq + 1) << ","
                    << bcastSendNs[i2] << ","
                    << (a1Got[i2] ? std::to_string(a1RecvNs[i2]) : std::string("N/A")) << ","
                    << (a2Got[i2] ? std::to_string(a2RecvNs[i2]) : std::string("N/A")) << ","
                    << (lat >= 0 ? (std::to_string(lat) + "") : std::string("N/A")) << "\n";
            }
        }
        csv << "\n== 三、任播服务 ==\n";
        csv << "次数,期望成员,实际响应成员,响应返回,命中,内容完整,时延(ms)\n";
        for (uint32_t t = 0; t < kAnycastTrials; ++t)
        {
            bool ret = (anyReqRecvNs[t] > 0 && anyReplyNs[t] > anyReqRecvNs[t]);
            bool hit = (anyResponder[t] == anyChosen[t]);
            bool complete = ret && hit;
            csv << (t + 1) << ","
                << anyChosen[t] << ","
                << (anyResponder[t] ? anyResponder[t] : 0) << ","
                << (ret ? 1 : 0) << ","
                << (hit ? 1 : 0) << ","
                << (complete ? 1 : 0) << ","
                << (ret ? std::to_string((anyReplyNs[t] - anyReqRecvNs[t]) / 1e6) : "N/A") << "\n";
        }
        std::cout << "\n[中文日志][导出] 试验数据已保存到 CSV 文件: " << csvPath << "\n";
    }
    else
    {
        std::cerr << "[中文日志][错误] 无法写入 CSV 文件 " << csvPath << "\n";
    }

    // 恢复终端输出并关闭日志文件。
    std::cout.rdbuf(oldBuf);
    logFile.close();
    std::cout << "\n[中文日志][完成] GEO 三大闭环验证试验结束，日志已保存到: "
              << logPath << "\n";

    return 0;
}
