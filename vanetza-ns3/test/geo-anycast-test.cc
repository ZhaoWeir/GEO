/*
 * geo-anycast-test.cc
 *
 * Task 2-2 + 2-3: Application-layer anycast service (Path B) + end-to-end
 * reachability / forwarding-path correctness.
 *
 * Since Vanetza's protocol layer does not implement GAC/GUC (those requests are
 * rejected as Unspecified), the anycast service is implemented at the
 * application layer: the source geo-broadcasts an "anycast request" to the
 * group area; every candidate in the group receives it; a selection strategy
 * (applied by the anycast dispatcher) nominates exactly one responder, and only
 * that candidate replies.
 *
 * Strategies verified:
 *   - nearest (default): the candidate closest to the source responds.
 *   - load balancing   : candidates take turns (round-robin) across requests.
 *
 * Assertions per round:
 *   - exactly one candidate replies (no duplicates, no multi-responder)
 *   - the responder matches the configured strategy
 *   - the response reaches the source -> end-to-end reachability through the
 *     GeoNetworking forwarder is confirmed.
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

static double Dist(double x0, double y0, double x1, double y1)
{
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    return std::sqrt(dx * dx + dy * dy);
}

int main(int argc, char* argv[])
{
    enum class Strategy { Nearest, RoundRobin };

    const double refLat = 52.52;
    const double refLon = 13.405;

    // Source (0,0) + 4 candidates.
    constexpr uint32_t kCandidates = 4;
    constexpr uint32_t kTotal = 5;
    const std::vector<Vector> candPos = {
        Vector(30, 10, 0),   // C0, dist ~31.6  (nearest)
        Vector(-20, -40, 0), // C1, dist ~44.7
        Vector(50, 20, 0),   // C2, dist ~53.9
        Vector(10, 50, 0)    // C3, dist ~51.0
    };

    // ------------------------------------------------------------------
    // 1. Nodes + positions.
    // ------------------------------------------------------------------
    NodeContainer nodes;
    nodes.Create(kTotal);
    MobilityHelper mobility;
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);
    nodes.Get(0)->GetObject<MobilityModel>()->SetPosition(Vector(0, 0, 0));
    for (uint32_t c = 0; c < kCandidates; ++c)
        nodes.Get(c + 1)->GetObject<MobilityModel>()->SetPosition(candPos[c]);

    // ------------------------------------------------------------------
    // 2. 802.11p ad-hoc channel (all single hop).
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
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("anycast")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // ------------------------------------------------------------------
    // 3. Deploy GEO modality (all deps first, then wire callbacks so each
    //    candidate can capture its own router for self-reply).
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
        DeploymentResult cfg = dep->Configure(domain, 5, vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
        assert(cfg.ok);

        deps.emplace_back(std::move(dep));
    }

    const uint16_t appPort = 0x1234;
    std::vector<uint32_t> responsesSeen(kTotal, 0); // who replied (source counts all)
    std::vector<uint32_t> requestsSeen(kTotal, 0);  // requests each node received
    std::vector<uint32_t> responsesSent(kTotal, 0); // replies emitted by candidates

    for (uint32_t i = 0; i < kTotal; ++i)
    {
        const uint32_t idx = i;
        GeoRouter* self = deps[i]->Router();
        deps[i]->SetReceiveCallback(
            [idx, kCandidates, self, &requestsSeen, &responsesSeen, &responsesSent]
            (const vanetza::btp::DataIndication& ind, const std::vector<uint8_t>& payload)
            {
                if (payload.empty()) return;
                if (payload[0] == 'Q') {
                    // Anycast request. Payload: Q, chosen(1..K), round.
                    requestsSeen[idx]++;
                    if (idx >= 1 && idx <= kCandidates && payload.size() >= 2) {
                        uint32_t chosen = payload[1];
                        if (chosen == idx) {
                            std::vector<uint8_t> resp = {'R', static_cast<uint8_t>(idx)};
                            bool ok = self->RequestShb(0x1234, resp);
                            if (ok) responsesSent[idx]++;
                        }
                    }
                } else if (payload[0] == 'R') {
                    // Response arriving at the source.
                    responsesSeen[idx]++;
                }
            });
    }

    // ------------------------------------------------------------------
    // 4. Anycast request scheduler.
    // ------------------------------------------------------------------
    uint32_t roundRobin = 0;
    auto runAnycastRound = [&](double t, Strategy strat, uint32_t round)
        {
            uint32_t chosen = 0;
            if (strat == Strategy::Nearest) {
                double best = 1e18;
                for (uint32_t c = 0; c < kCandidates; ++c) {
                    double d = Dist(0, 0, candPos[c].x, candPos[c].y);
                    if (d < best) { best = d; chosen = c + 1; }
                }
            } else {
                chosen = (roundRobin % kCandidates) + 1;
                roundRobin++;
            }

            Simulator::Schedule(Seconds(t), [&, chosen, round, strat]()
                {
                    std::vector<uint8_t> payload = {'Q', static_cast<uint8_t>(chosen),
                                                    static_cast<uint8_t>(round)};
                    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                           60.0 * vanetza::units::si::meters);
                    domain.latitude = refLat * vanetza::units::degree;
                    domain.longitude = refLon * vanetza::units::degree;
                    vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
                    bool ok = deps[0]->Router()->RequestGbc(area, appPort, payload);
                    std::cout << "[round " << round << "] "
                              << (strat == Strategy::Nearest ? "nearest" : "roundrobin")
                              << " request accepted=" << ok << " chosen=C" << (chosen - 1) << "\n";
                    assert(ok);
                });
        };

    // 3 rounds nearest (static topology -> always C0), then 4 rounds round-robin.
    for (uint32_t r = 1; r <= 3; ++r)
        runAnycastRound(1.0 + r * 0.5, Strategy::Nearest, r);
    for (uint32_t r = 4; r <= 7; ++r)
        runAnycastRound(3.0 + (r - 3) * 0.5, Strategy::RoundRobin, r);

    // Drive Vanetza runtimes.
    for (double t = 0.1; t < 6.0; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps)
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(100));
            });
    }

    Simulator::Stop(Seconds(7.0));
    Simulator::Run();
    Simulator::Destroy();

    // ------------------------------------------------------------------
    // 5. Assertions.
    // ------------------------------------------------------------------
    std::cout << "\n=== Anycast results ===\n";
    std::cout << "  source responses_seen=" << responsesSeen[0] << "\n";
    for (uint32_t c = 0; c < kCandidates; ++c)
        std::cout << "  candidate C" << c << " requests=" << requestsSeen[c + 1]
                  << " replies_sent=" << responsesSent[c + 1] << "\n";
    std::cout.flush();

    // Every candidate must have received the 7 requests (group delivery).
    for (uint32_t c = 0; c < kCandidates; ++c)
        assert(requestsSeen[c + 1] == 7);
    std::cout << "[PASS] all 4 candidates received all 7 requests (group delivery)\n";

    // Exactly one reply per round, all reaching the source.
    assert(responsesSeen[0] == 7);
    uint32_t totalReplies = 0;
    for (uint32_t c = 0; c < kCandidates; ++c) totalReplies += responsesSent[c + 1];
    assert(totalReplies == 7);
    std::cout << "[PASS] exactly one responder per request, all 7 responses reached the source\n";

    // Nearest rounds (1-3): responder must be C0 (nearest, dist 31.6).
    // Round-robin rounds (4-7): responders cycle C0,C1,C2,C3.
    // Reconstructed from per-candidate reply counts:
    //   C0 replied rounds 1,2,3 (nearest) + round 4 (rr) = 4
    //   C1 replied round 5                                     = 1
    //   C2 replied round 6                                     = 1
    //   C3 replied round 7                                     = 1
    assert(responsesSent[1] == 4);
    assert(responsesSent[2] == 1);
    assert(responsesSent[3] == 1);
    assert(responsesSent[4] == 1);
    std::cout << "[PASS] nearest strategy returned C0; round-robin cycled C0,C1,C2,C3\n";
    std::cout << "[PASS] anycast forwarding path + end-to-end reachability verified\n";

    return 0;
}
