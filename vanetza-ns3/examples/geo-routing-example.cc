/*
 * geo-routing-example.cc
 *
 * Demonstrates GeoNetworking routing over an NS-3 802.11p (ad-hoc) network.
 *
 * A set of nodes is laid out on a line. Node 0 periodically sends a
 * single-hop broadcast (SHB) with a small payload; every node runs a
 * Vanetza GeoRouter and reports whatever it receives.
 *
 * Run (after NS-3 is built):
 *   ./geo-routing-example [--nodes=N] [--distance=M]
 */

#include "geo-router.h"
#include "gps-service.h"
#include "link-layer.h"

#include <ns3/core-module.h>
#include <ns3/mobility-module.h>
#include <ns3/network-module.h>
#include <ns3/wifi-module.h>
#include <ns3/yans-wifi-helper.h>
#include <ns3/propagation-module.h>

#include <vanetza/btp/data_indication.hpp>
#include <vanetza/units/angle.hpp>

#include <ctime>
#include <iostream>
#include <sstream>
#include <vector>

using namespace ns3;
using namespace vanetza_ns3;

NS_LOG_COMPONENT_DEFINE("GeoRoutingExample");

namespace
{

// Helper to turn an NS-3 Mac48Address into a vanetza::MacAddress.
vanetza::MacAddress ToVanetzaMac(const Mac48Address& mac)
{
    uint8_t octets[6];
    mac.CopyTo(octets);
    return vanetza::MacAddress(std::initializer_list<uint8_t>({octets[0], octets[1], octets[2],
                                                               octets[3], octets[4], octets[5]}));
}

// Build a pcap prefix under /tmp carrying a timestamp, e.g.
//   /tmp/geo-routing-example_20260811_115530
std::string MakePcapPrefix(const std::string& name)
{
    std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", std::localtime(&now));
    std::ostringstream oss;
    oss << "/tmp/" << name << "_" << buf;
    return oss.str();
}

} // namespace

int main(int argc, char* argv[])
{
    uint32_t nodeCount = 3;
    double interNodeDistance = 50.0; // meters

    CommandLine cmd(__FILE__);
    cmd.AddValue("nodes", "number of nodes", nodeCount);
    cmd.AddValue("distance", "inter-node distance in meters", interNodeDistance);
    cmd.Parse(argc, argv);

    // ------------------------------------------------------------------
    // 1. Create nodes and place them on a line.
    // ------------------------------------------------------------------
    NodeContainer nodes;
    nodes.Create(nodeCount);

    MobilityHelper mobility;
    mobility.SetPositionAllocator("ns3::GridPositionAllocator",
                                  "MinX", DoubleValue(0.0),
                                  "MinY", DoubleValue(0.0),
                                  "DeltaX", DoubleValue(interNodeDistance),
                                  "DeltaY", DoubleValue(0.0),
                                  "GridWidth", UintegerValue(nodeCount),
                                  "LayoutType", StringValue("RowFirst"));
    mobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    mobility.Install(nodes);

    // ------------------------------------------------------------------
    // 2. 802.11p ad-hoc channel (5.9 GHz, 10 MHz).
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
    phy.Set("TxPowerStart", DoubleValue(20.0));   // dBm
    phy.Set("TxPowerEnd", DoubleValue(20.0));

    WifiMacHelper mac;
    mac.SetType("ns3::AdhocWifiMac",
                "Ssid", SsidValue(Ssid("geo-routing")));

    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // Capture packets to /tmp with a timestamp in the filename.
    std::string pcapPrefix = MakePcapPrefix("geo-routing-example");
    phy.EnablePcap(pcapPrefix, devices);
    std::cout << "pcap prefix: " << pcapPrefix << "\n";

    // ------------------------------------------------------------------
    // 3. Install a Vanetza GeoRouter + GpsService on every node.
    // ------------------------------------------------------------------
    const double referenceLat = 52.52; // Berlin
    const double referenceLon = 13.405;

    std::vector<std::unique_ptr<GeoRouter>> routers;
    std::vector<std::unique_ptr<LinkLayer>> links;
    std::vector<std::unique_ptr<GpsService>> gps;

    for (uint32_t i = 0; i < nodeCount; ++i)
    {
        Ptr<NetDevice> device = devices.Get(i);

        gps.emplace_back(new GpsService(
            nodes.Get(i)->GetObject<MobilityModel>(),
            referenceLat * vanetza::units::degree,
            referenceLon * vanetza::units::degree));

        auto router = new GeoRouter(*gps.back());
        routers.emplace_back(router);

        Mac48Address macAddr = Mac48Address::ConvertFrom(device->GetAddress());
        router->SetLocalAddress(ToVanetzaMac(macAddr));

        auto link = new LinkLayer(device);
        links.emplace_back(link);
        router->SetLinkLayer(link);

        // Register the device receive callback.
        device->SetReceiveCallback(MakeCallback(&LinkLayer::Receive, link));

        // Report received payloads.
        router->SetReceiveCallback(
            [i](const vanetza::btp::DataIndication& ind, const std::vector<uint8_t>& payload)
            {
                std::cout << "Node " << i << " received " << payload.size()
                          << " bytes on port " << ind.destination_port.get()
                          << " from " << ind.source_position.gn_addr.mid() << "\n";
            });

        std::cout << "Node " << i << " MAC=" << macAddr << "\n";
    }

    // ------------------------------------------------------------------
    // 4. Drive the simulation: send periodic SHB from node 0.
    // ------------------------------------------------------------------
    uint16_t appPort = 0x1234;
    Simulator::Schedule(Seconds(1.0), [&]()
        {
            std::vector<uint8_t> payload = {'h', 'e', 'l', 'l', 'o', '-', 'g', 'e', 'o'};
            bool ok = routers[0]->RequestShb(appPort, payload);
            std::cout << "Node 0 sent SHB, accepted=" << ok << "\n";
        });

    // Keep driving the Vanetza runtimes (beacons, CBF, ...).
    for (double t = 0.1; t < 2.0; t += 0.1)
    {
        Simulator::Schedule(Seconds(t), [&routers]()
            {
                for (auto& r : routers)
                {
                    r->TriggerRuntime(std::chrono::milliseconds(100));
                }
            });
    }

    Simulator::Stop(Seconds(3.0));
    Simulator::Run();
    Simulator::Destroy();

    return 0;
}
