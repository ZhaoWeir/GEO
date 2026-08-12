/*
 * geo-router-test.cc
 *
 * Minimal end-to-end verification that the Vanetza <-> NS-3 bridge works.
 *
 * Two nodes on an 802.11p ad-hoc link. Node 0 sends a single-hop broadcast;
 * we assert that:
 *   - the protocol stack accepts the request (DataConfirm accepted)
 *   - the position service reports a valid fix
 *   - node 1 receives the payload (receive callback fires)
 *
 * This validates the full send/receive path through GeoNetworking + BTP.
 */

#include "geo-router.h"
#include "gps-service.h"
#include "link-layer.h"

#include <ns3/core-module.h>
#include <ns3/mobility-module.h>
#include <ns3/network-module.h>
#include <ns3/wifi-module.h>
#include <ns3/yans-wifi-helper.h>

#include <vanetza/units/angle.hpp>
#include <vanetza/units/length.hpp>

#include <atomic>
#include <cassert>
#include <ctime>
#include <iostream>
#include <sstream>
#include <vector>

using namespace ns3;
using namespace vanetza_ns3;

static std::atomic<bool> g_received(false);

// Build a pcap prefix under /tmp carrying a timestamp, e.g.
//   /tmp/geo-router-test_20260811_115530
static std::string MakePcapPrefix(const std::string& name)
{
    std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", std::localtime(&now));
    std::ostringstream oss;
    oss << "/tmp/" << name << "_" << buf;
    return oss.str();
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
    NodeContainer nodes;
    nodes.Create(2);

    MobilityHelper mobility;
    mobility.SetPositionAllocator("ns3::GridPositionAllocator",
                                  "MinX", DoubleValue(0.0),
                                  "MinY", DoubleValue(0.0),
                                  "DeltaX", DoubleValue(50.0),
                                  "DeltaY", DoubleValue(0.0),
                                  "GridWidth", UintegerValue(2),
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
    mac.SetType("ns3::AdhocWifiMac", "Ssid", SsidValue(Ssid("test")));

    NetDeviceContainer devices = wifi.Install(phy, mac, nodes);

    // Capture packets to /tmp with a timestamp in the filename.
    std::string pcapPrefix = MakePcapPrefix("geo-router-test");
    phy.EnablePcap(pcapPrefix, devices);
    std::cout << "pcap prefix: " << pcapPrefix << "\n";

    const double referenceLat = 52.52;
    const double referenceLon = 13.405;

    std::vector<std::unique_ptr<GeoRouter>> routers;
    std::vector<std::unique_ptr<LinkLayer>> links;
    std::vector<std::unique_ptr<GpsService>> gps;

    for (uint32_t i = 0; i < 2; ++i)
    {
        Ptr<NetDevice> device = devices.Get(i);

        gps.emplace_back(new GpsService(
            nodes.Get(i)->GetObject<MobilityModel>(),
            referenceLat * vanetza::units::degree,
            referenceLon * vanetza::units::degree));

        auto router = new GeoRouter(*gps.back());
        routers.emplace_back(router);

        router->SetLocalAddress(ToVanetzaMac(Mac48Address::ConvertFrom(device->GetAddress())));

        auto link = new LinkLayer(device);
        links.emplace_back(link);
        router->SetLinkLayer(link);

        device->SetReceiveCallback(MakeCallback(&LinkLayer::Receive, link));
    }

    // Node 1 reports reception.
    routers[1]->SetReceiveCallback(
        [](const vanetza::btp::DataIndication& ind, const std::vector<uint8_t>& payload)
        {
            std::cout << "[PASS] node 1 received payload of " << payload.size()
                      << " bytes on port 0x" << std::hex
                      << ind.destination_port.get() << std::dec << "\n";
            assert(payload.size() == 9);
            // EndianType stores the port in network byte order; the payload
            // content is what really proves the link works.
            std::string text(payload.begin(), payload.end());
            assert(text == "hello-geo");
            g_received.store(true);
        });

    // Sanity check: position service yields a valid fix.
    const auto& fix = gps[0]->position_fix();
    assert(vanetza::has_horizontal_position(fix));
    std::cout << "[PASS] node 0 fix lat=" << fix.latitude.value()
              << " lon=" << fix.longitude.value() << std::endl;

    // Node 0 sends a single-hop broadcast at t=1s.
    Simulator::Schedule(Seconds(1.0), [&]()
        {
            std::vector<uint8_t> payload = {'h', 'e', 'l', 'l', 'o', '-', 'g', 'e', 'o'};
            bool accepted = routers[0]->RequestShb(0x1234, payload);
            std::cout << "node 0 SHB accepted=" << accepted << std::endl;
            assert(accepted);
        });

    // Drive Vanetza runtimes so beacons / forwarding can proceed.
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

    assert(g_received.load());
    std::cout << "[PASS] end-to-end GeoNetworking link verified\n";
    return 0;
}
