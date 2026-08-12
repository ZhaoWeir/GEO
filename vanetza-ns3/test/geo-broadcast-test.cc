/*
 * geo-broadcast-test.cc
 *
 * Task 2-1: In-area broadcast with correct rectangular boundary control.
 *
 * Topology (meters, reference = Berlin 52.52N / 13.405E):
 *   Source S at (0,0).
 *   Rectangular broadcast domain centred on S, a=80 m (long side, |x|<=80),
 *   b=60 m (short side, |y|<=60).
 *   4 targets INSIDE the area  : A1(40,20) A2(-40,-20) A3(0,50) A4(60,-30)
 *   2 nodes OUTSIDE but within radio range so they physically receive frames:
 *                                O1(0,90)  O2(100,0)
 *
 * Asserts:
 *   - every in-area target receives the GBC payload  -> coverage 100%
 *   - no out-of-area node receives the payload       -> zero out-of-area delivery
 *   - a single-hop broadcast reaches ALL nodes       -> proves the outside
 *     "zero" is caused by area-boundary filtering, not by radio disconnection.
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
#include <iostream>
#include <memory>
#include <string>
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
    constexpr uint32_t kTotal = 7; // 1 source + 4 in-area + 2 out-of-area
    const std::vector<uint32_t> inAreaIdx = {1, 2, 3, 4};
    const std::vector<uint32_t> outAreaIdx = {5, 6};

    const double refLat = 52.52;
    const double refLon = 13.405;

    // ------------------------------------------------------------------
    // 1. Nodes + positions
    // ------------------------------------------------------------------
    NodeContainer nodes;
    nodes.Create(kTotal);

    std::vector<Vector> positions(kTotal);
    positions[0] = Vector(0, 0, 0);     // source
    positions[1] = Vector(40, 20, 0);   // in
    positions[2] = Vector(-40, -20, 0); // in
    positions[3] = Vector(0, 50, 0);    // in
    positions[4] = Vector(60, -30, 0);  // in
    positions[5] = Vector(0, 90, 0);    // out but reachable
    positions[6] = Vector(100, 0, 0);   // out but reachable

    MobilityHelper mobility;
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);
    for (uint32_t i = 0; i < kTotal; ++i) {
        nodes.Get(i)->GetObject<MobilityModel>()->SetPosition(positions[i]);
    }

    // ------------------------------------------------------------------
    // 2. 802.11p ad-hoc channel (single hop, all nodes within radio range)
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
    phy.Set("TxPowerStart", DoubleValue(33.0)); // 2 W -> range > 200 m, all nodes reachable
    phy.Set("TxPowerEnd", DoubleValue(33.0));
    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("bcast")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // ------------------------------------------------------------------
    // 3. Deploy GEO modality on every node.
    // ------------------------------------------------------------------
    std::vector<std::unique_ptr<GeoDeployment>> deps;
    std::vector<uint32_t> gbcReceived(kTotal, 0);   // GBC payload receptions
    std::vector<uint32_t> shbReceived(kTotal, 0);   // SHB payload receptions

    for (uint32_t i = 0; i < kTotal; ++i)
    {
        auto dep = std::make_unique<GeoDeployment>();
        DeploymentResult r = dep->Load(devices.Get(i),
                                       nodes.Get(i)->GetObject<MobilityModel>(),
                                       ToVanetzaMac(Mac48Address::ConvertFrom(devices.Get(i)->GetAddress())),
                                       refLat, refLon);
        assert(r.ok);

        // Configure the rectangular broadcast domain centred at the reference.
        BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                               60.0 * vanetza::units::si::meters);
        domain.latitude = refLat * vanetza::units::degree;
        domain.longitude = refLon * vanetza::units::degree;
        dep->Mib().itsGnMaxGeoAreaSize = 100000.0 * vanetza::units::si::square_meter;
        DeploymentResult cfg = dep->Configure(domain, 5, vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
        assert(cfg.ok);

        const uint32_t idx = i;
        dep->SetReceiveCallback(
            [idx, &gbcReceived, &shbReceived](const vanetza::btp::DataIndication& ind,
                                              const std::vector<uint8_t>& payload)
            {
                // Payload carries a tag: first byte 'G' => GBC, 'S' => SHB.
                if (!payload.empty()) {
                    if (payload[0] == 'G') gbcReceived[idx]++;
                    else if (payload[0] == 'S') shbReceived[idx]++;
                }
            });

        deps.emplace_back(std::move(dep));
    }

    // ------------------------------------------------------------------
    // 4. Simulation script.
    // ------------------------------------------------------------------
    const uint16_t appPort = 0x1234;

    // t=1.0s: single-hop broadcast to prove physical reachability of all nodes.
    Simulator::Schedule(Seconds(1.0), [&]()
        {
            std::vector<uint8_t> payload = {'S', 'h', 'b', '-', 'r', 'e', 'a', 'c', 'h'};
            bool ok = deps[0]->Router()->RequestShb(appPort, payload);
            std::cout << "[SHB] source accepted=" << ok << "\n";
            assert(ok);
        });

    // t=2.0s: geo-broadcast (GBC) to the rectangular area.
    Simulator::Schedule(Seconds(2.0), [&]()
        {
            std::vector<uint8_t> payload = {'G', 'b', 'c', '-', 'i', 'n', '-', 'a', 'r', 'e', 'a'};
            BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                                   60.0 * vanetza::units::si::meters);
            domain.latitude = refLat * vanetza::units::degree;
            domain.longitude = refLon * vanetza::units::degree;
            vanetza::geonet::Area area = GeoDeployment::ToArea(domain);
            bool ok = deps[0]->Router()->RequestGbc(area, appPort, payload);
            std::cout << "[GBC] source accepted=" << ok << "\n";
            assert(ok);
        });

    // Keep driving Vanetza runtimes (beacons / forwarding).
    for (double t = 0.1; t < 4.0; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&deps]()
            {
                for (auto& d : deps) {
                    d->Router()->TriggerRuntime(std::chrono::milliseconds(100));
                }
            });
    }

    Simulator::Stop(Seconds(5.0));
    Simulator::Run();
    Simulator::Destroy();

    // ------------------------------------------------------------------
    // 5. Assertions.
    // ------------------------------------------------------------------
    std::cout << "\n=== Broadcast results ===\n";
    for (uint32_t i = 0; i < kTotal; ++i)
        std::cout << "  node " << i << " pos=(" << positions[i].x << "," << positions[i].y
                  << ") shb=" << shbReceived[i] << " gbc=" << gbcReceived[i] << "\n";
    std::cout.flush();

    // Physical reachability: every receiving node (excluding the source, which
    // does not loop back its own broadcast) must receive the SHB.
    for (uint32_t i = 1; i < kTotal; ++i) {
        assert(shbReceived[i] >= 1);
    }
    std::cout << "[PASS] SHB reached all " << (kTotal - 1)
              << " receiving nodes (physical connectivity)\n";

    // In-area coverage = 100%.
    for (uint32_t idx : inAreaIdx) {
        assert(gbcReceived[idx] >= 1);
    }
    double coverage = static_cast<double>(inAreaIdx.size()) / inAreaIdx.size();
    std::cout << "[PASS] in-area coverage = " << (coverage * 100.0) << "%\n";

    // Out-of-area zero reception (boundary filtering, not radio loss).
    for (uint32_t idx : outAreaIdx) {
        assert(gbcReceived[idx] == 0);
    }
    std::cout << "[PASS] out-of-area GBC reception = 0 (boundary control verified)\n";

    return 0;
}
