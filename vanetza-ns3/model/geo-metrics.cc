#include "geo-metrics.h"

#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace vanetza_ns3
{

void SampleStat::Add(double v)
{
    if (count == 0) {
        min_value = v;
        max_value = v;
    } else {
        if (v < min_value) min_value = v;
        if (v > max_value) max_value = v;
    }
    ++count;
    sum += v;
    sum_sq += v * v;
}

double SampleStat::Mean() const
{
    return count ? sum / static_cast<double>(count) : 0.0;
}

double SampleStat::StdDev() const
{
    if (count < 2) return 0.0;
    const double mean = Mean();
    const double variance = (sum_sq - count * mean * mean) /
                            static_cast<double>(count - 1);
    return std::sqrt(variance > 0.0 ? variance : 0.0);
}

void GeoMetrics::AddCoverage(double coverage_fraction)
{
    m_coverage.Add(coverage_fraction);
}

void GeoMetrics::AddHit(bool correct)
{
    m_hit.Add(correct ? 1.0 : 0.0);
}

void GeoMetrics::AddLatencyMs(double ms)
{
    m_latency.Add(ms);
}

double GeoMetrics::CurrentRssKb()
{
    std::ifstream status("/proc/self/status");
    std::string line;
    double rss_kb = 0.0;
    while (std::getline(status, line)) {
        if (line.compare(0, 6, "VmRSS:") == 0) {
            // Format: "VmRSS:     123456 kB"
            std::istringstream iss(line.substr(6));
            iss >> rss_kb;
            break;
        }
    }
    return rss_kb;
}

void GeoMetrics::AddRssKb(double kb)
{
    m_rss.Add(kb);
}

std::string GeoMetrics::ToString() const
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "=== GEO metrics (n=" << m_coverage.count << " rounds) ===\n";

    oss << "  broadcast coverage  : mean=" << (m_coverage.Mean() * 100.0)
        << "% std=" << (m_coverage.StdDev() * 100.0)
        << "% min=" << (m_coverage.Min() * 100.0)
        << "% max=" << (m_coverage.Max() * 100.0) << "%\n";

    oss << "  anycast hit accuracy: mean=" << (m_hit.Mean() * 100.0)
        << "% std=" << (m_hit.StdDev() * 100.0) << "%\n";

    oss << "  e2e latency         : mean=" << m_latency.Mean()
        << " ms std=" << m_latency.StdDev()
        << " min=" << m_latency.Min()
        << " max=" << m_latency.Max() << " ms\n";

    oss << "  process RSS         : mean=" << m_rss.Mean()
        << " KB std=" << m_rss.StdDev()
        << " min=" << m_rss.Min()
        << " max=" << m_rss.Max() << " KB\n";
    return oss.str();
}

} // namespace vanetza_ns3
