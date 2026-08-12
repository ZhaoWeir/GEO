/*
 * ns3-helpers.h
 *
 * Shared small helpers used across the vanetza-ns3 examples and tests to avoid
 * copy-pasting boilerplate (MAC conversion, pcap prefix generation, etc.).
 */

#ifndef VANETZA_NS3_NS3_HELPERS_H
#define VANETZA_NS3_NS3_HELPERS_H

#include <ns3/mac48-address.h>

#include <vanetza/net/mac_address.hpp>

#include <ctime>
#include <ostream>
#include <sstream>
#include <string>

namespace vanetza_ns3
{

// Convert an NS-3 Mac48Address into a vanetza::MacAddress.
inline vanetza::MacAddress ToVanetzaMac(const ns3::Mac48Address& mac)
{
    uint8_t octets[6];
    mac.CopyTo(octets);
    return vanetza::MacAddress(
        {octets[0], octets[1], octets[2], octets[3], octets[4], octets[5]});
}

// Build a pcap prefix under /tmp carrying a timestamp, e.g.
//   /tmp/geo-routing-example_20260811_115530
inline std::string MakePcapPrefix(const std::string& name)
{
    std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", std::localtime(&now));
    std::ostringstream oss;
    oss << "/tmp/" << name << "_" << buf;
    return oss.str();
}

} // namespace vanetza_ns3

#endif // VANETZA_NS3_NS3_HELPERS_H
