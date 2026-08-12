/*
 * GpsService: bridge between NS-3 MobilityModel and Vanetza PositionProvider.
 *
 * Vanetza's GeoNetworking router requires a PositionProvider that supplies
 * the current latitude/longitude fix. NS-3 nodes move in a cartesian plane
 * (meters, WGS84-agnostic). This class converts NS-3 (x, y) coordinates into
 * geodetic (lat, lon) around a fixed reference point so that *relative*
 * distances between nodes -- the quantity GeoNetworking routing depends on --
 * are correct.
 *
 * Conversion (equirectangular approximation, accurate enough for short ranges):
 *   delta_lat =  y / 111320.0            (meters per degree of latitude)
 *   delta_lon =  x / (111320.0 * cos(ref_lat))
 */

#ifndef VANETZA_NS3_GPS_SERVICE_HPP
#define VANETZA_NS3_GPS_SERVICE_HPP

#include <vanetza/common/position_provider.hpp>
#include <vanetza/common/position_fix.hpp>
#include <vanetza/units/angle.hpp>
#include <ns3/ptr.h>

namespace ns3
{
class MobilityModel;
} // namespace ns3

namespace vanetza_ns3
{

class GpsService : public vanetza::PositionProvider
{
public:
    /**
     * \param mobility NS-3 mobility model of the local node
     * \param reference_latitude  WGS84 latitude of the simulation origin (default: Berlin)
     * \param reference_longitude WGS84 longitude of the simulation origin
     */
    GpsService(ns3::Ptr<ns3::MobilityModel> mobility,
               vanetza::units::GeoAngle reference_latitude,
               vanetza::units::GeoAngle reference_longitude);

    // PositionProvider interface
    const vanetza::PositionFix& position_fix() override;

    /** Meters per degree of latitude (constant, independent of longitude). */
    static constexpr double meters_per_degree_latitude = 111320.0;

private:
    void update_fix() const;

    ns3::Ptr<ns3::MobilityModel> m_mobility;
    vanetza::units::GeoAngle m_referenceLatitude;
    vanetza::units::GeoAngle m_referenceLongitude;
    mutable vanetza::PositionFix m_fix;
};

} // namespace vanetza_ns3

#endif // VANETZA_NS3_GPS_SERVICE_HPP
