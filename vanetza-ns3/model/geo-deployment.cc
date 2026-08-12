#include "geo-deployment.h"

#include <vanetza/common/manual_runtime.hpp>
#include <vanetza/geonet/areas.hpp>
#include <vanetza/units/area.hpp>
#include <vanetza/units/time.hpp>

#include <ns3/log.h>
#include <ns3/mobility-model.h>
#include <ns3/net-device.h>

#include <sstream>

NS_LOG_COMPONENT_DEFINE("VanetzaGeoDeployment");

namespace vanetza_ns3
{

using vanetza::units::si::square_meter;
using vanetza::units::si::meters;

DeploymentResult GeoDeployment::Load(ns3::Ptr<ns3::NetDevice> device,
                                     ns3::Ptr<ns3::MobilityModel> mobility,
                                     const vanetza::MacAddress& local_mac,
                                     double reference_latitude,
                                     double reference_longitude)
{
    if (m_loaded) {
        return DeploymentResult{false, "already loaded"};
    }
    if (!device || !mobility) {
        return DeploymentResult{false, "null device or mobility model"};
    }

    m_device = device;
    m_localMac = local_mac;

    m_gps.reset(new GpsService(
        mobility,
        reference_latitude * vanetza::units::degree,
        reference_longitude * vanetza::units::degree));

    m_router.reset(new GeoRouter(*m_gps));
    m_router->SetLocalAddress(m_localMac);

    m_link.reset(new LinkLayer(device));
    m_router->SetLinkLayer(m_link.get());
    device->SetReceiveCallback(
        ns3::MakeCallback(&LinkLayer::Receive, m_link.get()));

    m_loaded = true;
    m_configured = false;
    return DeploymentResult{true, "GEO modality loaded"};
}

DeploymentResult GeoDeployment::Configure(const BroadcastDomain& domain,
                                          unsigned hop_limit,
                                          const vanetza::units::Duration& beacon_period,
                                          bool pass_up_outside_destination)
{
    if (!m_loaded) {
        return DeploymentResult{false, "not loaded, cannot configure"};
    }

    vanetza::geonet::MIB& mib = m_router->Mib();

    // 1. Routing / forwarding parameters.
    mib.itsGnDefaultHopLimit = hop_limit;
    mib.itsGnBeaconServiceRetransmitTimer = beacon_period;
    mib.itsGnIsMobile = true;
    mib.itsGnSecurity = false;
    mib.itsGnIfType = vanetza::geonet::InterfaceType::ITS_G5;
    mib.itsGnLocalAddrConfMethod = vanetza::geonet::AddrConfMethod::Managed;
    mib.vanetzaGbcPassUpOutsideDestination = pass_up_outside_destination;
    // Deduplicate GBC packets passed up to the application (each GeoNetworking
    // packet is delivered exactly once even when received via several forwarders).
    mib.vanetzaGbcMemoryCapacity = 128;
    mib.vanetzaDisableBeaconing = false;

    // 2. Build the rectangular broadcast domain and validate it against the
    //    configured maximum geo-area size (itsGnMaxGeoAreaSize).
    const auto area = ToArea(domain);
    const vanetza::units::Area size = vanetza::geonet::area_size(area);

    if (mib.itsGnMaxGeoAreaSize > 0.0 * square_meter &&
        size > mib.itsGnMaxGeoAreaSize) {
        return DeploymentResult{false, "broadcast domain area exceeds itsGnMaxGeoAreaSize"};
    }

    m_broadcastArea = area;
    m_configured = true;

    std::ostringstream oss;
    oss << "GEO modality configured: area=" << (size / square_meter)
        << " m^2, hop_limit=" << hop_limit;
    return DeploymentResult{true, oss.str()};
}

DeploymentResult GeoDeployment::Unload()
{
    if (!m_loaded) {
        return DeploymentResult{false, "not loaded"};
    }

    // Deregister the device receive callback (stop receiving).
    if (m_device) {
        m_device->SetReceiveCallback(ns3::MakeNullCallback<bool,
            ns3::Ptr<ns3::NetDevice>, ns3::Ptr<const ns3::Packet>,
            uint16_t, const ns3::Address&>());
    }

    // Detach the link layer from the router so the send path is closed.
    m_router->SetLinkLayer(nullptr);
    m_router->SetReceiveCallback(nullptr);

    m_router.reset();
    m_link.reset();
    m_gps.reset();
    m_device = nullptr;

    m_loaded = false;
    m_configured = false;
    return DeploymentResult{true, "GEO modality unloaded"};
}

void GeoDeployment::SetReceiveCallback(GeoRouter::ReceiveCallback cb)
{
    if (m_router) {
        m_router->SetReceiveCallback(std::move(cb));
    }
}

vanetza::geonet::Area GeoDeployment::ToArea(const BroadcastDomain& domain)
{
    vanetza::geonet::Area area;
    vanetza::geonet::Rectangle rect;
    rect.a = domain.a;
    rect.b = domain.b;
    area.shape = rect;
    area.position = vanetza::geodesy::GeodeticPosition(domain.latitude, domain.longitude);
    area.angle = domain.azimuth;
    return area;
}

} // namespace vanetza_ns3
