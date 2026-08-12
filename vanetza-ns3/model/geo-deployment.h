/*
 * GeoDeployment: GEO modality lifecycle management (Load / Configure / Unload).
 *
 * This class wraps the ownership and staged lifecycle of a Vanetza GeoNetworking
 * stack on a single NS-3 node, exposing the three phases that make up the GEO
 * modality deployment loop required by the verification scenario:
 *
 *   Load()      - instantiate GeoRouter + GpsService + LinkLayer, bind the
 *                 NetDevice receive callback, assign a local GN address.
 *   Configure() - push routing parameters into the MIB (max geo-area size,
 *                 hop limit, beacon period, GBC pass-up filter) and define /
 *                 validate a rectangular broadcast domain. Illegal domains
 *                 (e.g. area larger than itsGnMaxGeoAreaSize) are rejected.
 *   Unload()    - deregister callbacks, detach the link layer and release the
 *                 owned protocol-stack objects; after unload the node no longer
 *                 transmits nor receives GEO frames.
 *
 * Every phase returns a DeploymentResult{ok, message} so callers can assert a
 * closed loop (Load -> Configure -> Unload).
 */

#ifndef VANETZA_NS3_GEO_DEPLOYMENT_HPP
#define VANETZA_NS3_GEO_DEPLOYMENT_HPP

#include "geo-router.h"
#include "gps-service.h"
#include "link-layer.h"

#include <vanetza/geonet/areas.hpp>
#include <vanetza/geonet/mib.hpp>
#include <vanetza/units/angle.hpp>
#include <vanetza/units/area.hpp>
#include <vanetza/units/length.hpp>

#include <memory>
#include <string>

namespace ns3
{
class NetDevice;
} // namespace ns3

namespace vanetza_ns3
{

struct DeploymentResult
{
    bool ok = false;
    std::string message;
};

/**
 * Broadcast-domain definition for a configured GEO modality.
 * Shape is a rectangle (a = center-to-long-side, b = center-to-short-side).
 */
struct BroadcastDomain
{
    vanetza::units::Length a;                      // center to long side (meters)
    vanetza::units::Length b;                      // center to short side (meters)
    vanetza::units::GeoAngle latitude;             // WGS84 latitude of area centre
    vanetza::units::GeoAngle longitude;            // WGS84 longitude of area centre
    vanetza::units::Angle azimuth;                 // orientation (SI plane angle)

    BroadcastDomain()
        : a(0.0 * vanetza::units::si::meters),
          b(0.0 * vanetza::units::si::meters),
          latitude(0.0 * vanetza::units::degree),
          longitude(0.0 * vanetza::units::degree),
          azimuth(0.0 * boost::units::si::radian) {}
    BroadcastDomain(vanetza::units::Length a_, vanetza::units::Length b_)
        : a(a_), b(b_),
          latitude(0.0 * vanetza::units::degree),
          longitude(0.0 * vanetza::units::degree),
          azimuth(0.0 * boost::units::si::radian) {}
};

class GeoDeployment
{
public:
    GeoDeployment() = default;
    ~GeoDeployment() { Unload(); }

    GeoDeployment(const GeoDeployment&) = delete;
    GeoDeployment& operator=(const GeoDeployment&) = delete;

    // --- Phase 1: Load the GEO modality on a node. ---
    DeploymentResult Load(ns3::Ptr<ns3::NetDevice> device,
                          ns3::Ptr<ns3::MobilityModel> mobility,
                          const vanetza::MacAddress& local_mac,
                          double reference_latitude,
                          double reference_longitude);

    // --- Phase 2: Configure the GEO modality (MIB + broadcast domain). ---
    DeploymentResult Configure(const BroadcastDomain& domain,
                               unsigned hop_limit,
                               const vanetza::units::Duration& beacon_period,
                               bool pass_up_outside_destination);

    // --- Phase 3: Unload the GEO modality. ---
    DeploymentResult Unload();

    bool IsLoaded() const { return m_loaded; }
    bool IsConfigured() const { return m_configured; }

    GeoRouter* Router() { return m_router.get(); }
    const GeoRouter* Router() const { return m_router.get(); }
    GpsService* Gps() { return m_gps.get(); }
    vanetza::geonet::MIB& Mib() { return m_router->Mib(); }

    /** Set the application receive callback (payloads delivered to the app). */
    void SetReceiveCallback(GeoRouter::ReceiveCallback cb);

    /** Convenience: build a vanetza geonet::Area from a rectangular domain. */
    static vanetza::geonet::Area ToArea(const BroadcastDomain& domain);

private:
    std::unique_ptr<GeoRouter> m_router;
    std::unique_ptr<GpsService> m_gps;
    std::unique_ptr<LinkLayer> m_link;
    ns3::Ptr<ns3::NetDevice> m_device;
    vanetza::MacAddress m_localMac;
    vanetza::geonet::Area m_broadcastArea;
    bool m_loaded = false;
    bool m_configured = false;
};

} // namespace vanetza_ns3

#endif // VANETZA_NS3_GEO_DEPLOYMENT_HPP
