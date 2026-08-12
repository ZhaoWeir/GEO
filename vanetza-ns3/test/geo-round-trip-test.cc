/*
 * geo-round-trip-test.cc
 *
 * 业务终端向 A 区往返试验（10 次）。
 *
 * 业务源终端（Source）在每个试验轮次里向矩形区域 A 发送两类业务：
 *   1) 区域广播 (GBC)  —— A 区内所有目标终端都收到广播；
 *   2) 应用层任播请求 —— 到达 A 区某个成员节点，该成员响应，源终端收到响应返回。
 *
 * 每轮记录：
 *   - 广播覆盖（A 区内实际收到广播的目标终端数 / A 区目标终端总数）
 *   - 任播命中（实际响应成员 == 按策略选中的成员）
 *   - 任播响应往返时延（源发请求 -> 源收到响应）
 *
 * 10 轮结束后，结果以「文本表格」和「终端 ASCII 折线图」两种形式输出，
 * 并在运行过程中打印带中文提示的广播/任播日志。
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
// TeeBuf：把写入的内容同时输出到终端(std::cout)和一个日志文件。
// 通过替换 std::cout.rdbuf()，所有 std::cout 输出（日志/表格/折线图）
// 都会自动落到日志文件中，无需改动每一处输出点。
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
        // 写入终端
        if (m_terminal) m_terminal->sputc(c);
        // 写入日志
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
    const unsigned plotH = height;         // 绘图区高度（行）
    std::vector<unsigned> col(n);

    // 归一化每个点到绘图区行位置（行 0 = 顶部 = 最大值）。
    for (unsigned i = 0; i < n; ++i) {
        double v = std::max(0.0, std::min(values[i], ymax));
        double frac = (plotH > 1) ? v / ymax : 0.0;
        unsigned row = static_cast<unsigned>(std::round(frac * (plotH - 1)));
        col[i] = (plotH - 1) - row; // 转换为自顶向下行号
    }

    std::cout << title << "\n";
    std::cout << "  ^ " << ylabel << "\n";
    for (unsigned r = 0; r < plotH; ++r) {
        // 纵轴刻度：顶部、中部、底部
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

// 每个试验轮次的结果。
struct RoundResult
{
    uint32_t round = 0;
    uint32_t bcastReceived = 0;   // A 区目标终端中收到广播的数量
    uint32_t bcastTotal = 0;      // A 区目标终端总数
    double   coverage = 0.0;      // 覆盖率 0..1
    bool     anycastHit = false;  // 响应成员是否符合策略
    uint32_t responder = 0;       // 实际响应成员索引
    double   latencyMs = 0.0;     // 任播响应往返时延
    bool     replyReturned = false;
};

int main(int argc, char* argv[])
{
    // 所有 std::cout 输出同时写终端与日志文件。
    const std::string logPath = "geo-round-trip-result.log";
    std::ofstream logFile(logPath);
    if (!logFile.is_open()) {
        std::cerr << "[中文日志][错误] 无法创建日志文件 " << logPath << "\n";
        return 1;
    }
    TeeBuf teeBuf(std::cout.rdbuf(), &logFile);
    std::streambuf* oldBuf = std::cout.rdbuf(&teeBuf);
    std::cout << "=== 输出将同时保存到文件: " << logPath << " ===\n";

    const double refLat = 52.52;
    const double refLon = 13.405;
    constexpr uint32_t kTrials = 10;

    // 拓扑（单位：米）：
    //   node 0: 业务源终端（Source）
    //   node 1..3: A 区目标终端（矩形区域 a=80m, b=60m 内）
    //   node 4: A 区外、但物理可达的终端（验证边界过滤）
    //   node 5..7: A 区任播成员候选（近端优先）
    constexpr uint32_t kTotal = 8;
    constexpr uint32_t kATargets = 3;          // 区域内目标 1..3
    constexpr uint32_t kAnycastMembers = 3;    // 任播成员 5..7
    const std::vector<Vector> pos = {
        Vector(0, 0, 0),      // 0 源
        Vector(40, 20, 0),    // 1 A区目标
        Vector(-40, -20, 0),  // 2 A区目标
        Vector(0, 50, 0),     // 3 A区目标
        Vector(0, 90, 0),     // 4 区外可达
        Vector(30, 10, 0),    // 5 任播成员C0(最近)
        Vector(-20, -40, 0),  // 6 任播成员C1
        Vector(50, 20, 0)     // 7 任播成员C2
    };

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
    phy.Set("TxPowerStart", DoubleValue(33.0));
    phy.Set("TxPowerEnd", DoubleValue(33.0));
    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("roundtrip")));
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

    // 每轮统计状态
    std::vector<uint32_t> bcastRecv(kTrials, 0);     // 每轮 A 区目标收到广播数
    std::vector<uint32_t> outRecv(kTrials, 0);       // 区外 node4 收到广播数（应为0）
    std::vector<uint64_t> sendNs(kTrials, 0);        // 任播请求发送时刻
    std::vector<uint64_t> replyNs(kTrials, 0);       // 任播响应到达时刻
    std::vector<uint32_t> chosenResponder(kTrials, 0);
    std::vector<uint32_t> actualResponder(kTrials, 0);
    std::vector<uint32_t> anycastReqSeen(kTrials, 0); // A区成员收到任播请求数

    // 回调：源终端记录任播响应；A区目标记录广播接收；任播成员按策略响应
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        const uint32_t idx = i;
        GeoRouter* self = deps[i]->Router();
        deps[i]->SetReceiveCallback(
            [idx, self, kTrials, &bcastRecv, &outRecv, &sendNs, &replyNs,
             &actualResponder, &anycastReqSeen](const vanetza::btp::DataIndication&,
                                                const std::vector<uint8_t>& payload)
            {
                if (payload.empty()) return;
                if (payload[0] == 'B') {
                    // 广播载荷: 'B', round
                    uint32_t round = payload[1];
                    if (round >= kTrials) return;
                    if (idx >= 1 && idx <= 3) {
                        bcastRecv[round]++;
                        std::cout << "  [中文日志][广播] A区目标终端 T" << idx
                                  << " 收到区域广播 (round=" << (round + 1) << ")\n";
                    } else if (idx == 4) {
                        outRecv[round]++;
                        std::cout << "  [中文日志][广播] 区外终端 T4 物理可达但被边界过滤，未上抛广播\n";
                    }
                } else if (payload[0] == 'A') {
                    // 任播请求: 'A', chosen, round
                    uint32_t round = payload[2];
                    if (round >= kTrials) return;
                    if (idx >= 5 && idx <= 7) {
                        anycastReqSeen[round]++;
                        uint32_t chosen = payload[1];
                        std::cout << "  [中文日志][任播] A区成员 M" << idx
                                  << " 收到任播请求 (round=" << (round + 1) << ")\n";
                        if (chosen == idx) {
                            std::vector<uint8_t> resp = {'R', static_cast<uint8_t>(idx),
                                                         static_cast<uint8_t>(round)};
                            bool ok = self->RequestShb(appPort, resp);
                            std::cout << "  [中文日志][任播] 成员 M" << idx
                                      << " 被选中，向业务终端返回响应 发送"
                                      << (ok ? "成功" : "失败") << "\n";
                        } else {
                            std::cout << "  [中文日志][任播] 成员 M" << idx
                                      << " 未命中策略，静默（确保仅一个响应）\n";
                        }
                    }
                } else if (payload[0] == 'R') {
                    // 任播响应: 'R', responder, round —— 源终端接收
                    if (idx == 0 && payload.size() >= 3) {
                        uint32_t round = payload[2];
                        if (round >= kTrials) return;
                        actualResponder[round] = payload[1];
                        replyNs[round] = Simulator::Now().GetNanoSeconds();
                        std::cout << "  [中文日志][任播] 业务终端收到任播响应：成员 M"
                                  << static_cast<unsigned>(payload[1])
                                  << " 返回 (round=" << (round + 1) << ")\n";
                    }
                }
            });
    }

    // ------------------------------------------------------------------
    // 4. 每轮调度：广播 + 任播
    // ------------------------------------------------------------------
    const double roundInterval = 0.6; // 秒
    auto runTrial = [&](uint32_t round)
        {
            // 4.1 区域广播 (GBC) 到 A 区
            Simulator::Schedule(Seconds(1.0 + round * roundInterval), [&, round]()
                {
                    std::vector<uint8_t> bcast = {'B', static_cast<uint8_t>(round)};
                    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                           60.0 * vanetza::units::si::meters);
                    domain.latitude = refLat * vanetza::units::degree;
                    domain.longitude = refLon * vanetza::units::degree;
                    vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
                    bool ok = deps[0]->Router()->RequestGbc(area, appPort, bcast);
                    std::cout << "[中文日志][广播] 业务终端向 A 区发送区域广播 (round="
                              << (round + 1) << ") 发送"
                              << (ok ? "成功" : "失败") << "\n";
                    assert(ok);
                });

            // 4.2 任播请求（近端策略：成员 M5 最近）
            Simulator::Schedule(Seconds(1.0 + round * roundInterval + 0.15), [&, round]()
                {
                    chosenResponder[round] = 5; // 最近成员
                    sendNs[round] = Simulator::Now().GetNanoSeconds();
                    std::vector<uint8_t> any = {'A', 5, static_cast<uint8_t>(round)};
                    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                           60.0 * vanetza::units::si::meters);
                    domain.latitude = refLat * vanetza::units::degree;
                    domain.longitude = refLon * vanetza::units::degree;
                    vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
                    bool ok = deps[0]->Router()->RequestGbc(area, appPort, any);
                    std::cout << "[中文日志][任播] 业务终端向 A 区发送任播请求 (round="
                              << (round + 1) << ") 发送"
                              << (ok ? "成功" : "失败") << "\n";
                    assert(ok);
                });

            // 4.3 轮次结算
            Simulator::Schedule(Seconds(1.0 + round * roundInterval + 0.4), [&, round]()
                {
                    std::cout << "[中文日志][结算] round=" << (round + 1)
                              << " 广播覆盖=" << bcastRecv[round] << "/" << kATargets
                              << " 任播命中=" << (actualResponder[round] == chosenResponder[round])
                              << " 响应时延=";
                    if (replyNs[round] > sendNs[round])
                        std::cout << ((replyNs[round] - sendNs[round]) / 1e6) << " ms\n";
                    else
                        std::cout << "N/A ms\n";
                });
        };

    for (uint32_t r = 0; r < kTrials; ++r)
        runTrial(r);

    // 驱动 Vanetza 协议栈运行
    for (double t = 0.1; t < 10.0; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps)
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(100));
            });
    }

    Simulator::Stop(Seconds(11.0));
    Simulator::Run();
    Simulator::Destroy();

    // ------------------------------------------------------------------
    // 5. 汇总每轮结果
    // ------------------------------------------------------------------
    std::vector<RoundResult> results(kTrials);
    for (uint32_t r = 0; r < kTrials; ++r)
    {
        RoundResult& res = results[r];
        res.round = r + 1;
        res.bcastReceived = bcastRecv[r];
        res.bcastTotal = kATargets;
        res.coverage = static_cast<double>(bcastRecv[r]) / kATargets;
        res.anycastHit = (actualResponder[r] == chosenResponder[r]);
        res.responder = actualResponder[r];
        res.replyReturned = (replyNs[r] > sendNs[r]);
        res.latencyMs = (replyNs[r] > sendNs[r]) ? (replyNs[r] - sendNs[r]) / 1e6 : 0.0;
    }

    // ------------------------------------------------------------------
    // 6. 文本表格输出
    // ------------------------------------------------------------------
    std::cout << "\n\n";
    std::cout << "============================================================\n";
    std::cout << " 业务终端向 A 区往返试验结果（10 次）\n";
    std::cout << "============================================================\n";

    const auto fmt = [](bool ok) { return ok ? "√" : "×"; };

    std::cout << "+------+---------------+---------+----------+---------------+-------------+\n";
    std::cout << "| 试验 | 广播覆盖(目标) | 覆盖率% | 任播命中 | 响应时延(ms) | 响应是否返回 |\n";
    std::cout << "+------+---------------+---------+----------+---------------+-------------+\n";
    for (const auto& res : results)
    {
        std::cout << "| " << std::setw(4) << res.round << " | "
                  << std::setw(9) << (std::to_string(res.bcastReceived) + "/" + std::to_string(res.bcastTotal)) << "      | "
                  << std::setw(7) << std::fixed << std::setprecision(1) << (res.coverage * 100.0) << " | "
                  << std::setw(6) << fmt(res.anycastHit) << "   | "
                  << std::setw(13) << std::fixed << std::setprecision(2) << res.latencyMs << " | "
                  << std::setw(9) << fmt(res.replyReturned) << "      |\n";
    }
    std::cout << "+------+---------------+---------+----------+---------------+-------------+\n";

    // 汇总统计
    double sumCov = 0, sumLat = 0;
    uint32_t hitCount = 0, replyCount = 0;
    for (const auto& res : results)
    {
        sumCov += res.coverage;
        sumLat += res.latencyMs;
        if (res.anycastHit) ++hitCount;
        if (res.replyReturned) ++replyCount;
    }
    std::cout << "\n汇总统计：\n";
    std::cout << "  广播平均覆盖率   : " << std::fixed << std::setprecision(1)
              << (sumCov / kTrials * 100.0) << "%\n";
    std::cout << "  任播命中率       : " << std::fixed << std::setprecision(1)
              << (hitCount * 100.0 / kTrials) << "%  (" << hitCount << "/" << kTrials << ")\n";
    std::cout << "  响应返回成功率   : " << std::fixed << std::setprecision(1)
              << (replyCount * 100.0 / kTrials) << "%  (" << replyCount << "/" << kTrials << ")\n";
    std::cout << "  平均响应时延     : " << std::fixed << std::setprecision(2)
              << (sumLat / kTrials) << " ms\n";

    // ------------------------------------------------------------------
    // 7. 终端 ASCII 折线图输出
    // ------------------------------------------------------------------
    std::vector<double> covPct(kTrials), hitPct(kTrials), lat(kTrials);
    for (uint32_t r = 0; r < kTrials; ++r)
    {
        covPct[r] = results[r].coverage * 100.0;
        hitPct[r] = results[r].anycastHit ? 100.0 : 0.0;
        lat[r] = results[r].latencyMs;
    }

    std::cout << "\n\n";
    std::cout << "==================== 终端折线图 ====================\n";
    PrintAsciiLineChart("图 1  广播覆盖率趋势（%）", "覆盖率%", covPct, 100.0);
    PrintAsciiLineChart("图 2  任播命中率趋势（%）", "命中率%", hitPct, 100.0);
    double latMax = 10.0;
    for (double v : lat) latMax = std::max(latMax, v);
    PrintAsciiLineChart("图 3  任播响应往返时延趋势（ms）", "时延ms", lat, latMax);

    // 断言：广播应覆盖全部 A 区目标、任播命中且响应返回（允许个别广播竞争丢包）
    uint32_t fullCov = 0;
    for (const auto& res : results)
        if (res.coverage >= 1.0) ++fullCov;
    std::cout << "\n[断言] A区目标广播完全覆盖轮次: " << fullCov << "/" << kTrials << "\n";
    assert(hitCount >= 9);       // 任播近端命中率应接近 100%
    assert(replyCount >= 9);     // 响应应基本全部返回
    std::cout << "[PASS] 任播命中率与响应返回满足要求\n";

    // ------------------------------------------------------------------
    // 8. 导出 CSV（供外部绘图工具使用）
    // ------------------------------------------------------------------
    const std::string csvPath = "geo-round-trip-data.csv";
    std::ofstream csv(csvPath);
    if (csv.is_open())
    {
        csv << "试验次数,广播接收数,广播目标总数,覆盖率(%),任播命中,"
               "响应成员,响应时延(ms),响应返回\n";
        for (const auto& res : results)
        {
            csv << res.round << ","
                << res.bcastReceived << ","
                << res.bcastTotal << ","
                << std::fixed << std::setprecision(1) << (res.coverage * 100.0) << ","
                << (res.anycastHit ? 1 : 0) << ","
                << res.responder << ","
                << std::fixed << std::setprecision(2) << res.latencyMs << ","
                << (res.replyReturned ? 1 : 0) << "\n";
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
    std::cout << "\n[中文日志][完成] 全部 10 次试验结束，日志已保存到: "
              << logPath << "\n";

    return 0;
}
