/*
 * LinkLayer: bridges Vanetza's access/DCC request interface with an NS-3 NetDevice.
 *
 * On the send path, Vanetza's Router invokes this class' dcc::RequestInterface::request()
 * with a ChunkPacket containing the GeoNetworking PDU (and upper layers). This class
 * prepends an Ethernet-II header (built from the request's source/destination MAC and
 * ether type) and forwards the frame to the underlying NS-3 NetDevice.
 *
 * On the receive path, this class is registered as the NetDevice's receive callback.
 * It parses the incoming Ethernet frame, extracts the GeoNetworking payload into a
 * CohesivePacket and hands it up to the GeoRouter via an indication callback.
 */

#ifndef VANETZA_NS3_LINK_LAYER_HPP
#define VANETZA_NS3_LINK_LAYER_HPP

#include <vanetza/access/interface.hpp>
#include <vanetza/dcc/interface.hpp>
#include <vanetza/net/cohesive_packet.hpp>
#include <vanetza/net/ethernet_header.hpp>
#include <vanetza/net/mac_address.hpp>
#include <ns3/address.h>
#include <ns3/net-device.h>
#include <ns3/packet.h>
#include <ns3/ptr.h>

#include <functional>
#include <memory>

namespace vanetza_ns3
{

class LinkLayer : public vanetza::access::Interface, public vanetza::dcc::RequestInterface
{
public:
    /**
     * Callback invoked for every received GeoNetworking frame.
     * \param packet payload starting at the Network (GeoNetworking) layer
     * \param header parsed Ethernet header of the received frame
     */
    using IndicationCallback = std::function<
        void(vanetza::CohesivePacket&&, const vanetza::EthernetHeader&)>;

    explicit LinkLayer(ns3::Ptr<ns3::NetDevice> device);

    /** Set local MAC address (used as Ethernet source). */
    void SetSourceAddress(const vanetza::MacAddress& address);

    /** Register the callback that receives frames from the network. */
    void SetIndicationCallback(IndicationCallback callback);

    /**
     * NS-3 receive callback registered on the NetDevice.
     */
    bool Receive(ns3::Ptr<ns3::NetDevice> device,
                 ns3::Ptr<const ns3::Packet> packet,
                 uint16_t protocol,
                 const ns3::Address& sender);

    // vanetza::dcc::RequestInterface (send path from GeoRouter)
    void request(const vanetza::dcc::DataRequest& request,
                 std::unique_ptr<vanetza::ChunkPacket> packet) override;

    // vanetza::access::Interface (optional, same send path)
    void request(const vanetza::access::DataRequest& request,
                 std::unique_ptr<vanetza::ChunkPacket> packet) override;

private:
    void SendFrame(const vanetza::MacAddress& source,
                   const vanetza::MacAddress& destination,
                   uint16_t ether_type,
                   vanetza::ChunkPacket& payload);

    ns3::Ptr<ns3::NetDevice> m_device;
    vanetza::MacAddress m_sourceAddress;
    IndicationCallback m_indicationCallback;
};

} // namespace vanetza_ns3

#endif // VANETZA_NS3_LINK_LAYER_HPP
