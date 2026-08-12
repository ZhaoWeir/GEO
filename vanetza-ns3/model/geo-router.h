/*
 * GeoRouter: bridge between NS-3 applications and Vanetza's GeoNetworking router.
 *
 * This class owns the whole Vanetza protocol stack for one simulated node:
 *   - vanetza::geonet::MIB      (management information base / routing parameters)
 *   - vanetza::geonet::Router   (GeoNetworking forwarding engine)
 *   - vanetza::ManualRuntime    (drives Router timers, e.g. beacons & CBF)
 *   - vanetza::btp::PortDispatcher (demultiplexes received BTP-B frames)
 *   - vanetza::PositionProvider (supplied from outside, typically GpsService)
 *
 * The Router sends frames down through a LinkLayer (an access/DCC interface bound
 * to an NS-3 NetDevice). Received frames are parsed by the LinkLayer and handed
 * back here, then pushed into the Router via indicate(). BTP payloads are finally
 * exposed to the application through a receive callback.
 *
 * NS-3 drives protocol time by calling TriggerRuntime() each simulation step.
 */

#ifndef VANETZA_NS3_GEO_ROUTER_HPP
#define VANETZA_NS3_GEO_ROUTER_HPP

#include <vanetza/btp/data_indication.hpp>
#include <vanetza/btp/data_interface.hpp>
#include <vanetza/btp/port_dispatcher.hpp>
#include <vanetza/common/clock.hpp>
#include <vanetza/common/manual_runtime.hpp>
#include <vanetza/common/position_provider.hpp>
#include <vanetza/geonet/areas.hpp>
#include <vanetza/geonet/data_request.hpp>
#include <vanetza/geonet/mib.hpp>
#include <vanetza/geonet/router.hpp>
#include <vanetza/geonet/station_type.hpp>
#include <vanetza/net/cohesive_packet.hpp>
#include <vanetza/net/ethernet_header.hpp>
#include <vanetza/net/mac_address.hpp>
#include <vanetza/net/packet.hpp>

#include <functional>
#include <memory>
#include <vector>

namespace vanetza_ns3
{

class LinkLayer;

class GeoRouter : public vanetza::btp::IndicationInterface
{
public:
    /**
     * Callback for received BTP payloads.
     * \param indication BTP indication meta data (source/destination port, source position, ...)
     * \param payload    decapsulated application payload
     */
    using ReceiveCallback = std::function<
        void(const vanetza::btp::DataIndication&, const std::vector<uint8_t>&)>;

    /**
     * \param positioning position provider (e.g. a GpsService bound to the NS-3 node)
     * \param station_type ITS station type for the GeoNetworking address
     */
    GeoRouter(vanetza::PositionProvider& positioning,
              vanetza::geonet::StationType station_type = vanetza::geonet::StationType::Passenger_Car);

    ~GeoRouter() override;

    /** Set local MAC and refresh the GeoNetworking address. */
    void SetLocalAddress(const vanetza::MacAddress& address);

    /** Bind the link layer used to reach the NS-3 NetDevice. */
    void SetLinkLayer(LinkLayer* link);

    /** Register callback invoked for every received BTP payload. */
    void SetReceiveCallback(ReceiveCallback callback);

    /** Advance protocol time, letting the Router process its timers. */
    void TriggerRuntime(vanetza::Clock::duration duration);

    /** Send a single-hop broadcast (SHB) BTP-B payload. */
    bool RequestShb(uint16_t destination_port, const std::vector<uint8_t>& payload);

    /** Send a geo-broadcast (GBC) BTP-B payload addressed to an area. */
    bool RequestGbc(const vanetza::geonet::Area& area,
                    uint16_t destination_port,
                    const std::vector<uint8_t>& payload);

    vanetza::geonet::Router& Router() { return m_router; }
    const vanetza::geonet::Router& Router() const { return m_router; }
    vanetza::Runtime& Runtime() { return m_runtime; }
    vanetza::geonet::MIB& Mib() { return m_mib; }

    // btp::IndicationInterface (called by PortDispatcher for received BTP packets)
    void indicate(const vanetza::btp::DataIndication&,
                  std::unique_ptr<vanetza::UpPacket>) override;

private:
    void OnLinkLayerIndication(vanetza::CohesivePacket&& packet,
                               const vanetza::EthernetHeader& header);
    void UpdatePosition();

    // Order matters: m_runtime -> m_mib -> m_router -> m_dispatcher
    vanetza::ManualRuntime m_runtime;
    vanetza::geonet::MIB m_mib;
    vanetza::geonet::Router m_router;
    vanetza::PositionProvider& m_positioning;
    vanetza::btp::PortDispatcher m_dispatcher;

    LinkLayer* m_linkLayer = nullptr;
    ReceiveCallback m_receiveCallback;
    vanetza::MacAddress m_localMac;
    vanetza::geonet::StationType m_stationType;
    bool m_beaconScheduled = false;
};

} // namespace vanetza_ns3

#endif // VANETZA_NS3_GEO_ROUTER_HPP
