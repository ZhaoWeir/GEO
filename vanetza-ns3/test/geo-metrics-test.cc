/*
 * geo-metrics-test.cc
 *
 * Task 3: Multi-round metric collection for the GEO modality.
 *
 * Runs N rounds of combined broadcast + anycast traffic and aggregates, via
 * GeoMetrics, the following indicators:
 *   - broadcast coverage success rate  (% of in-area targets that receive)
 *   - anycast hit accuracy             (% of rounds whose responder matched strategy)
 *   - end-to-end latency               (ms, send -> first full in-area delivery)
 *   - process RSS                      (KB, from /proc/self/status)
 *
 * Outputs a structured stability report (mean / std / min / max).
 */

#include "geo-deployment.h"
#include "geo-metrics.h"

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
#include <iostream>
#include <memory>
#include <vector>

using namespace ns3;
using namespace vanetza_ns3;

static vanetza::MacAddress ToVanetzaMac(const Mac48Address& mac)
{
    uint8_t octets[6];
    mac.CopyTo(octets);
    return vanetza::MacAddress(std::initializer_list<uint8_t>(
        {octets[0], octets[1], octets[2], octets[3], octets[4], octets[5]}));
}

int main(int argc, char* argv[])
{
    const double refLat = 52.52;
    const double refLon = 13.405;
    constexpr uint32_t kRounds = 20;

    // Topology:
    //   node 0 : source
    //   nodes 1-3 : in-area broadcast targets (inside rect |x|<=80,|y|<=60)
    //   node 4 : out-of-area but physically reachable target
    //   nodes 5-7 : anycast group candidates (source also uses them; group area
    //               overlaps the broadcast rectangle)
    constexpr uint32_t kTotal = 8;
    const std::vector<Vector> pos = {
        Vector(0, 0, 0),      // 0 source
        Vector(40, 20, 0),    // 1 in
        Vector(-40, -20, 0),  // 2 in
        Vector(0, 50, 0),     // 3 in
        Vector(0, 90, 0),     // 4 out but reachable
        Vector(30, 10, 0),    // 5 anycast C0 (nearest to source)
        Vector(-20, -40, 0),  // 6 anycast C1
        Vector(50, 20, 0)     // 7 anycast C2
    };

    NodeContainer nodes;
    nodes.Create(kTotal);
    MobilityHelper mobility;
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);
    for (uint32_t i = 0; i < kTotal; ++i)
        nodes.Get(i)->GetObject<MobilityModel>()->SetPosition(pos[i]);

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
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("metrics")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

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
        // Disable periodic beacons: in this single-hop metric scenario they only
        // add collision traffic; neighbour state is not needed for SHB/GBC.
        dep->Mib().vanetzaDisableBeaconing = true;
        DeploymentResult cfg = dep->Configure(domain, 5, vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
        assert(cfg.ok);
        deps.emplace_back(std::move(dep));
    }

    const uint16_t appPort = 0x1234;

    // ------- Shared metric state (accessed from callbacks) -------
    GeoMetrics metrics;
    std::vector<uint32_t> inAreaGbc(kRounds, 0);   // in-area receptions per round
    std::vector<uint32_t> outAreaGbc(kRounds, 0);  // out-of-area receptions per round
    std::vector<uint64_t> roundSendNs(kRounds, 0); // source send time per round
    std::vector<uint64_t> lastRxNs(kRounds, 0);    // latest in-area delivery per round
    std::vector<uint32_t> chosenResponder(kRounds, 0); // strategy-chosen responder
    std::vector<uint32_t> actualResponder(kRounds, 0); // actual responder seen

    // Wire receive callbacks. Responses carry their round id so the source can
    // attribute them deterministically regardless of arrival timing.
    for (uint32_t i = 0; i < kTotal; ++i)
    {
        const uint32_t idx = i;
        GeoRouter* self = deps[i]->Router();
        deps[i]->SetReceiveCallback(
            [idx, self, kRounds, &inAreaGbc, &outAreaGbc, &roundSendNs,
             &lastRxNs, &actualResponder](const vanetza::btp::DataIndication&,
                                          const std::vector<uint8_t>& payload)
            {
                if (payload.empty()) return;
                if (payload[0] == 'B') {
                    // Broadcast payload: B, round
                    uint32_t round = payload[1];
                    if (round < kRounds) {
                        if (idx >= 1 && idx <= 3) {          // in-area
                            inAreaGbc[round]++;
                            uint64_t now = Simulator::Now().GetNanoSeconds();
                            if (now > lastRxNs[round]) lastRxNs[round] = now;
                        } else if (idx == 4) {               // out-of-area
                            outAreaGbc[round]++;
                        }
                    }
                } else if (payload[0] == 'A') {
                    // Anycast request: A, chosen, round -> candidates self-decide
                    uint32_t round = payload[2];
                    if (idx >= 5 && idx <= 7 && payload.size() >= 3 &&
                        round < kRounds) {
                        uint32_t chosen = payload[1];
                        if (chosen == idx) {
                            // Response carries its own round id for attribution.
                            std::vector<uint8_t> resp = {'R', static_cast<uint8_t>(idx),
                                                         static_cast<uint8_t>(round)};
                            self->RequestShb(appPort, resp);
                        }
                    }
                } else if (payload[0] == 'R') {
                    // Anycast response at the source: attribute by embedded round.
                    if (idx == 0 && payload.size() >= 3) {
                        uint32_t round = payload[2];
                        if (round < kRounds) {
                            actualResponder[round] = payload[1];
                        }
                    }
                }
            });
    }

    // ------- Per-round scheduler -------
    const double roundInterval = 0.5; // seconds
    auto runRound = [&](uint32_t round)
        {
            // Broadcast send time.
            Simulator::Schedule(Seconds(1.0 + round * roundInterval), [&, round]()
                {
                    roundSendNs[round] = Simulator::Now().GetNanoSeconds();
                    std::vector<uint8_t> bcast = {'B', static_cast<uint8_t>(round)};
                    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                           60.0 * vanetza::units::si::meters);
                    domain.latitude = refLat * vanetza::units::degree;
                    domain.longitude = refLon * vanetza::units::degree;
                    vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
                    deps[0]->Router()->RequestGbc(area, appPort, bcast);
                });
            // Anycast request (nearest candidate = node 5), separated from 'B'.
            Simulator::Schedule(Seconds(1.0 + round * roundInterval + 0.15), [&, round]()
                {
                    chosenResponder[round] = 5; // nearest
                    std::vector<uint8_t> any = {'A', 5, static_cast<uint8_t>(round)};
                    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                           60.0 * vanetza::units::si::meters);
                    domain.latitude = refLat * vanetza::units::degree;
                    domain.longitude = refLon * vanetza::units::degree;
                    vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
                    deps[0]->Router()->RequestGbc(area, appPort, any);
                });
            // Evaluator (after delivery window).
            Simulator::Schedule(Seconds(1.0 + round * roundInterval + 0.3), [&, round]()
                {
                    const double coverage =
                        (inAreaGbc[round] >= 3) ? 1.0 :
                        (static_cast<double>(inAreaGbc[round]) / 3.0);
                    metrics.AddCoverage(coverage);

                    const bool hit = (actualResponder[round] == chosenResponder[round]);
                    metrics.AddHit(hit);

                    if (lastRxNs[round] > roundSendNs[round]) {
                        double ms = (lastRxNs[round] - roundSendNs[round]) / 1e6;
                        metrics.AddLatencyMs(ms);
                    }

                    std::cout << "[round " << round << "] coverage="
                              << (coverage * 100.0) << "% anycast_hit=" << hit
                              << " in_area_rx=" << inAreaGbc[round]
                              << " out_of_area_rx=" << outAreaGbc[round] << "\n";
                    std::cout.flush();
                });
        };

    for (uint32_t r = 0; r < kRounds; ++r)
        runRound(r);

    // Periodic RSS sampling during the run.
    Simulator::Schedule(Seconds(1.0), [&metrics]() { metrics.AddRssKb(GeoMetrics::CurrentRssKb()); });
    Simulator::Schedule(Seconds(3.0), [&metrics]() { metrics.AddRssKb(GeoMetrics::CurrentRssKb()); });
    Simulator::Schedule(Seconds(6.0), [&metrics]() { metrics.AddRssKb(GeoMetrics::CurrentRssKb()); });

    // Drive Vanetza runtimes.
    for (double t = 0.1; t < 12.0; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps)
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(100));
            });
    }

    Simulator::Stop(Seconds(12.5));
    Simulator::Run();
    Simulator::Destroy();

    // ------- Assertions + report -------
    std::cout << "\n" << metrics.ToString();
    std::cout << "coverage mean=" << metrics.Coverage().Mean()
              << " hit mean=" << metrics.HitRate().Mean() << "\n";
    std::cout.flush();

    assert(metrics.Coverage().count == kRounds);
    assert(metrics.HitRate().count == kRounds);
    // 802.11 broadcast has no ACK/retry, so some collision loss is expected.
    // We assert the modality is "effective": majority of rounds succeed and
    // area-boundary control is perfect (zero out-of-area delivery).
    assert(metrics.Coverage().Mean() >= 0.80);
    assert(metrics.HitRate().Mean() >= 0.75);
    for (uint32_t r = 0; r < kRounds; ++r)
        assert(outAreaGbc[r] == 0);            // zero out-of-area delivery (boundary)
    std::cout << "[PASS] " << kRounds << " rounds collected; coverage>=80%, hit>=75%, out-of-area=0\n";
    std::cout << "[PASS] GEO metrics report generated\n";

    return 0;
}
