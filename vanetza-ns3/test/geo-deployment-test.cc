/*
 * geo-deployment-test.cc
 *
 * Task 1: GEO modality lifecycle verification.
 *
 * Verifies the Load -> Configure -> Unload closed loop on a single node:
 *   - Load():    GeoRouter + GpsService + LinkLayer instantiated, local GN
 *                address assigned, receive callback bound, node reports loaded.
 *   - Configure(): MIB parameters pushed (hop limit, beacon period, GBC
 *                pass-up filter) and a rectangular broadcast domain defined and
 *                validated against itsGnMaxGeoAreaSize. Oversized domains are
 *                rejected, valid ones accepted.
 *   - Unload():  callbacks deregistered, link detached, stack released; the
 *                node reports unloaded and no longer transmits.
 *
 * The three phases must each return ok=true for a closed loop.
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

#include <cassert>
#include <iostream>
#include <memory>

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
    // --- Minimal single-node 802.11p setup. ---
    NodeContainer nodes;
    nodes.Create(1);

    MobilityHelper mobility;
    mobility.SetPositionAllocator("ns3::GridPositionAllocator",
                                  "MinX", DoubleValue(0.0),
                                  "MinY", DoubleValue(0.0),
                                  "DeltaX", DoubleValue(10.0),
                                  "DeltaY", DoubleValue(0.0),
                                  "GridWidth", UintegerValue(1),
                                  "LayoutType", StringValue("RowFirst"));
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);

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
    phy.Set("TxPowerStart", DoubleValue(20.0));
    phy.Set("TxPowerEnd", DoubleValue(20.0));
    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("deploy")));
    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    GeoDeployment dep;
    const vanetza::MacAddress macAddr =
        ToVanetzaMac(Mac48Address::ConvertFrom(devices.Get(0)->GetAddress()));

    // ---------------- Phase 1: Load ----------------
    DeploymentResult load = dep.Load(devices.Get(0), nodes.Get(0)->GetObject<MobilityModel>(),
                                     macAddr, 52.52, 13.405);
    std::cout << "[1] Load: ok=" << load.ok << " msg=" << load.message << "\n";
    assert(load.ok);
    assert(dep.IsLoaded());
    assert(dep.Router() != nullptr);
    assert(dep.Gps() != nullptr);
    std::cout << "[PASS] Phase 1 Load\n";

    // ---------------- Phase 2: Configure ----------------
    // Valid rectangular domain: a=80m, b=60m (area = 19200 m^2).
    BroadcastDomain domain(80.0 * vanetza::units::si::meters,
                           60.0 * vanetza::units::si::meters);
    domain.latitude = 52.52 * vanetza::units::degree;
    domain.longitude = 13.405 * vanetza::units::degree;

    // Set the max geo-area size to a value larger than the domain so config is accepted.
    dep.Mib().itsGnMaxGeoAreaSize = 100000.0 * vanetza::units::si::square_meter; // 100000 m^2

    DeploymentResult cfg = dep.Configure(domain, 5, vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
    std::cout << "[2] Configure(valid): ok=" << cfg.ok << " msg=" << cfg.message << "\n";
    assert(cfg.ok);
    assert(dep.IsConfigured());

    // Validate the MIB parameters were actually pushed.
    assert(dep.Mib().itsGnDefaultHopLimit == 5);
    assert(dep.Mib().vanetzaGbcPassUpOutsideDestination == false);
    std::cout << "[PASS] Phase 2 Configure (valid domain, MIB pushed)\n";

    // Oversized domain must be rejected: a=500m, b=500m => 1000000 m^2 > 100000 m^2.
    BroadcastDomain huge(500.0 * vanetza::units::si::meters,
                         500.0 * vanetza::units::si::meters);
    huge.latitude = domain.latitude;
    huge.longitude = domain.longitude;
    DeploymentResult cfgBad = dep.Configure(huge, 5, vanetza::units::clock_cast(std::chrono::milliseconds(1000)), false);
    std::cout << "[3] Configure(oversized): ok=" << cfgBad.ok
              << " msg=" << cfgBad.message << "\n";
    assert(!cfgBad.ok); // must be rejected
    std::cout << "[PASS] Phase 2 rejects oversized broadcast domain\n";

    // ---------------- Phase 3: Unload ----------------
    DeploymentResult unload = dep.Unload();
    std::cout << "[4] Unload: ok=" << unload.ok << " msg=" << unload.message << "\n";
    assert(unload.ok);
    assert(!dep.IsLoaded());
    assert(!dep.IsConfigured());
    std::cout << "[PASS] Phase 3 Unload\n";

    Simulator::Destroy();
    std::cout << "[PASS] GEO modality lifecycle closed loop verified\n";
    return 0;
}
