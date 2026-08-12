#include "link-layer.h"

#include <vanetza/access/data_request.hpp>
#include <vanetza/common/byte_buffer.hpp>
#include <vanetza/common/serialization.hpp>
#include <vanetza/dcc/data_request.hpp>
#include <vanetza/net/packet_variant.hpp>
#include <vanetza/net/osi_layer.hpp>

#include <ns3/address.h>
#include <ns3/log.h>
#include <ns3/mac48-address.h>
#include <ns3/packet.h>
#include <ns3/pointer.h>

#include <sstream>
#include <vector>

NS_LOG_COMPONENT_DEFINE("VanetzaLinkLayer");

namespace vanetza_ns3
{

using namespace vanetza;

LinkLayer::LinkLayer(ns3::Ptr<ns3::NetDevice> device) :
    m_device(device)
{
}

void LinkLayer::SetSourceAddress(const vanetza::MacAddress& address)
{
    m_sourceAddress = address;
}

void LinkLayer::SetIndicationCallback(IndicationCallback callback)
{
    m_indicationCallback = std::move(callback);
}

void LinkLayer::SendFrame(const vanetza::MacAddress& source,
                          const vanetza::MacAddress& destination,
                          uint16_t ether_type,
                          vanetza::ChunkPacket& payload)
{
    if (!m_device) {
        NS_LOG_WARN("LinkLayer has no NetDevice; dropping frame");
        return;
    }

    // Serialize ChunkPacket (Network..Application layers) into a contiguous buffer.
    std::ostringstream oss;
    OutputArchive archive(oss);
    serialize(archive, payload);
    std::string bytes = oss.str();

    // Build Ethernet-II header.
    ByteBuffer frame = create_ethernet_header(destination, source, host_cast<uint16_t>(ether_type));
    frame.insert(frame.end(), bytes.begin(), bytes.end());

    // Wrap into an NS-3 packet and send.
    ns3::Ptr<ns3::Packet> ns3Packet = ns3::Create<ns3::Packet>(
        frame.data(), static_cast<uint32_t>(frame.size()));

    ns3::Mac48Address destAddr;
    destAddr.CopyFrom(destination.octets.data());
    ns3::Address dest = destAddr;

    const bool ok = m_device->Send(ns3Packet, dest, ether_type);
    NS_LOG_INFO("LinkLayer sent " << frame.size() << " bytes, success=" << ok);
}

void LinkLayer::request(const vanetza::dcc::DataRequest& request,
                        std::unique_ptr<vanetza::ChunkPacket> packet)
{
    if (!packet) {
        return;
    }
    SendFrame(request.source, request.destination, request.ether_type.get(), *packet);
}

void LinkLayer::request(const vanetza::access::DataRequest& request,
                        std::unique_ptr<vanetza::ChunkPacket> packet)
{
    if (!packet) {
        return;
    }
    SendFrame(request.source_addr, request.destination_addr, request.ether_type.get(), *packet);
}

bool LinkLayer::Receive(ns3::Ptr<ns3::NetDevice> device,
                        ns3::Ptr<const ns3::Packet> packet,
                        uint16_t protocol,
                        const ns3::Address& sender)
{
    if (!m_indicationCallback) {
        NS_LOG_WARN("LinkLayer has no indication callback; dropping received frame");
        return false;
    }

    const uint32_t size = packet->GetSize();
    if (size < ethernet_header_length()) {
        NS_LOG_WARN("Received frame too short (" << size << " bytes)");
        return false;
    }

    ByteBuffer buffer(size);
    packet->CopyData(buffer.data(), size);

    // Parse Ethernet header (first ethernet_header_length() bytes).
    EthernetHeader hdr;
    try {
        hdr = decode_ethernet_header(buffer.begin(), buffer.begin() + ethernet_header_length());
    } catch (const std::exception& e) {
        NS_LOG_WARN("Failed to parse Ethernet header: " << e.what());
        return false;
    }

    // Remaining bytes form the GeoNetworking PDU (Network layer).
    ByteBuffer payload(buffer.begin() + ethernet_header_length(), buffer.end());

    // Only hand up GeoNetworking frames.
    if (hdr.type.get() != 0x8947) { // access::ethertype::GeoNetworking
        return false;
    }

    CohesivePacket cohesive(std::move(payload), OsiLayer::Network);
    m_indicationCallback(std::move(cohesive), hdr);
    return true;
}

} // namespace vanetza_ns3
