#include "gps-service.h"

#include <ns3/mobility-model.h>
#include <ns3/vector.h>

#include <vanetza/common/clock.hpp>
#include <vanetza/common/position_confidence.hpp>
#include <vanetza/common/confident_quantity.hpp>
#include <vanetza/units/velocity.hpp>
#include <vanetza/units/length.hpp>
#include <vanetza/units/time.hpp>

#include <cmath>

namespace vanetza_ns3
{

using namespace vanetza;

GpsService::GpsService(ns3::Ptr<ns3::MobilityModel> mobility,
                       units::GeoAngle reference_latitude,
                       units::GeoAngle reference_longitude) :
    m_mobility(mobility),
    m_referenceLatitude(reference_latitude),
    m_referenceLongitude(reference_longitude)
{
    // timestamp epoch: 2004-01-01 00:00:00
    m_fix.timestamp = Clock::at("2004-01-01 00:00:00");

    // Mark horizontal position as valid by setting a finite confidence.
    m_fix.confidence.semi_major = 5.0 * units::si::meter;
    m_fix.confidence.semi_minor = 5.0 * units::si::meter;
    m_fix.confidence.orientation = 0.0 * units::true_north_degrees;

    m_fix.course = ConfidentQuantity<units::TrueNorth>(0.0 * units::true_north_degrees);
    m_fix.speed = ConfidentQuantity<units::Velocity>(0.0 * units::si::meter_per_second);
    m_fix.altitude = ConfidentQuantity<units::Length>(0.0 * units::si::meter);
}

void GpsService::update_fix() const
{
    if (!m_mobility) {
        return;
    }

    const ns3::Vector position = m_mobility->GetPosition();

    // Equirectangular approximation around the reference point.
    // Lat grows northwards (NS-3 +y), lon grows eastwards (NS-3 +x).
    const double delta_lat_deg = position.y / meters_per_degree_latitude;
    const double ref_lat_rad = m_referenceLatitude.value() * M_PI / 180.0;
    const double delta_lon_deg = position.x / (meters_per_degree_latitude * std::cos(ref_lat_rad));

    m_fix.latitude = units::GeoAngle::from_value(m_referenceLatitude.value() + delta_lat_deg);
    m_fix.longitude = units::GeoAngle::from_value(m_referenceLongitude.value() + delta_lon_deg);

    const ns3::Vector velocity = m_mobility->GetVelocity();
    const double speed_mps = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y);
    m_fix.speed = ConfidentQuantity<units::Velocity>(speed_mps * units::si::meter_per_second);

    double course_deg = 0.0;
    if (speed_mps > 0.0) {
        course_deg = std::atan2(velocity.x, velocity.y) * 180.0 / M_PI;
        if (course_deg < 0.0) {
            course_deg += 360.0;
        }
    }
    m_fix.course = ConfidentQuantity<units::TrueNorth>(course_deg * units::true_north_degrees);
}

const vanetza::PositionFix& GpsService::position_fix()
{
    update_fix();
    return m_fix;
}

} // namespace vanetza_ns3
