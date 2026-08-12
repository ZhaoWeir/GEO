#include "geo-router.h"
#include "link-layer.h"

#include <vanetza/access/ethertype.hpp>
#include <vanetza/btp/header.hpp>
#include <vanetza/btp/header_conversion.hpp>
#include <vanetza/common/byte_buffer.hpp>
#include <vanetza/common/clock.hpp>
#include <vanetza/geonet/data_confirm.hpp>
#include <vanetza/net/osi_layer.hpp>
#include <vanetza/net/packet.hpp>

#include <ns3/log.h>

#include <chrono>

NS_LOG_COMPONENT_DEFINE("VanetzaGeoRouter");

namespace vanetza_ns3
{

using namespace vanetza;

GeoRouter::GeoRouter(vanetza::PositionProvider& positioning,
                     vanetza::geonet::StationType station_type) :
    m_router(m_runtime, m_mib),
    m_positioning(positioning),
    m_stationType(station_type)
{
    // --- Configure the GeoNetworking MIB for a routing study. ---
    m_mib.itsGnSecurity = false;             // skip crypto at runtime for routing research
    m_mib.itsGnIsMobile = true;
    m_mib.itsGnIfType = vanetza::geonet::InterfaceType::ITS_G5;
    m_mib.itsGnLocalAddrConfMethod = vanetza::geonet::AddrConfMethod::Managed;

    // Deliver received BTP-B packets to the dispatcher.
    m_router.set_transport_handler(geonet::UpperProtocol::BTP_B, &m_dispatcher);

    m_dispatcher.set_non_interactive_handler(host_cast<uint16_t>(0x1234), this);
}

GeoRouter::~GeoRouter()
{
    m_dispatcher.set_non_interactive_handler(host_cast<uint16_t>(0x1234), nullptr);
}

void GeoRouter::SetLocalAddress(const vanetza::MacAddress& address)
{
    m_localMac = address;

    geonet::Address gn_address(address);
    gn_address.station_type(m_stationType);
    gn_address.is_manually_configured(true);

    m_mib.itsGnLocalGnAddr = gn_address;
    m_router.set_address(gn_address);
}

void GeoRouter::SetLinkLayer(LinkLayer* link)
{
    m_linkLayer = link;
    if (link) {
        link->SetSourceAddress(m_localMac);
        // The Router emits frames through the DCC access interface.
        m_router.set_access_interface(link);
        // Received frames come back through the link layer indication callback.
        link->SetIndicationCallback(
            std::bind(&GeoRouter::OnLinkLayerIndication, this,
                      std::placeholders::_1, std::placeholders::_2));
    } else {
        m_router.set_access_interface(nullptr);
    }
}

void GeoRouter::SetReceiveCallback(ReceiveCallback callback)
{
    m_receiveCallback = std::move(callback);
}

void GeoRouter::TriggerRuntime(vanetza::Clock::duration duration)
{
    UpdatePosition();
    m_runtime.trigger(duration);
}

void GeoRouter::UpdatePosition()
{
    if (has_horizontal_position(m_positioning.position_fix())) {
        m_router.update_position(m_positioning.position_fix());
    }
}

bool GeoRouter::RequestShb(uint16_t destination_port, const std::vector<uint8_t>& payload)
{
    // Build a down packet (Network + Transport + Application layers).
    std::unique_ptr<DownPacket> packet(new ChunkPacket());

    // BTP-B header goes into the Transport layer.
    btp::HeaderB btp_header;
    btp_header.destination_port = host_cast<uint16_t>(destination_port);
    btp_header.destination_port_info = host_cast<uint16_t>(0);
    packet->layer(OsiLayer::Transport) = btp_header;

    // Application payload into the Application layer.
    packet->layer(OsiLayer::Application) = vanetza::ByteBuffer(payload);

    // GeoNetworking SHB data request.
    geonet::ShbDataRequest request(m_mib);
    request.upper_protocol = geonet::UpperProtocol::BTP_B;
    request.communication_profile = geonet::CommunicationProfile::ITS_G5;

    geonet::DataConfirm confirm = m_router.request(request, std::move(packet));
    return confirm.accepted();
}

bool GeoRouter::RequestGbc(const vanetza::geonet::Area& area,
                           uint16_t destination_port,
                           const std::vector<uint8_t>& payload)
{
    std::unique_ptr<DownPacket> packet(new ChunkPacket());

    btp::HeaderB btp_header;
    btp_header.destination_port = host_cast<uint16_t>(destination_port);
    btp_header.destination_port_info = host_cast<uint16_t>(0);
    packet->layer(OsiLayer::Transport) = btp_header;

    packet->layer(OsiLayer::Application) = vanetza::ByteBuffer(payload);

    geonet::GbcDataRequest request(m_mib);
    request.upper_protocol = geonet::UpperProtocol::BTP_B;
    request.communication_profile = geonet::CommunicationProfile::ITS_G5;
    request.destination = area;

    geonet::DataConfirm confirm = m_router.request(request, std::move(packet));
    return confirm.accepted();
}

void GeoRouter::OnLinkLayerIndication(vanetza::CohesivePacket&& packet,
                                      const vanetza::EthernetHeader& header)
{
    // Ignore frames we sent ourselves and anything that is not GeoNetworking.
    if (header.source == m_localMac) {
        return;
    }
    if (header.type.get() != 0x8947) { // access::ethertype::GeoNetworking (host value)
        return;
    }

    std::unique_ptr<UpPacket> up(new PacketVariant(std::move(packet)));
    TriggerRuntime(std::chrono::milliseconds(1)); // keep the clock current
    m_router.indicate(std::move(up), header.source, header.destination);
}

void GeoRouter::indicate(const vanetza::btp::DataIndication& indication,
                         std::unique_ptr<vanetza::UpPacket> packet)
{
    if (!m_receiveCallback) {
        return;
    }

    std::vector<uint8_t> payload;
    // Extract the application-layer payload from the up packet.
    // Note: the CohesivePacket layer boundaries can be unreliable for the
    // Application layer in some paths, so we take Transport..Application and
    // skip the fixed-size BTP-B header.
    auto view = create_byte_view(*packet, OsiLayer::Transport, OsiLayer::Application);
    if (view.size() >= btp::HeaderB::length_bytes) {
        payload.assign(view.begin() + btp::HeaderB::length_bytes, view.end());
    }

    m_receiveCallback(indication, payload);
}

} // namespace vanetza_ns3
