/*
 * GeoMetrics: multi-round metric collection for the GEO modality verification.
 *
 * Aggregates per-run samples of:
 *   - broadcast coverage success rate (received-in-area / expected-in-area)
 *   - anycast hit accuracy (correct responder per configured strategy)
 *   - end-to-end latency (milliseconds)
 *   - process RSS (kilobytes, approximated from /proc/self/status)
 *
 * Exposes simple statistics (mean / min / max / standard deviation) so the
 * verification report can evaluate deployment effectiveness and run-to-run
 * stability. Metrics are deliberately lightweight: no NS-3 simulation state,
 * so they can be used freely from test callbacks.
 */

#ifndef VANETZA_NS3_GEO_METRICS_HPP
#define VANETZA_NS3_GEO_METRICS_HPP

#include <cstdint>
#include <cmath>
#include <string>
#include <vector>

namespace vanetza_ns3
{

struct SampleStat
{
    std::size_t count = 0;
    double sum = 0.0;
    double sum_sq = 0.0;
    double min_value = 0.0;
    double max_value = 0.0;

    void Add(double v);
    double Mean() const;
    double StdDev() const;
    double Min() const { return count ? min_value : 0.0; }
    double Max() const { return count ? max_value : 0.0; }
};

class GeoMetrics
{
public:
    GeoMetrics() = default;

    // ---- Broadcast coverage ----
    void AddCoverage(double coverage_fraction);        // 0..1
    const SampleStat& Coverage() const { return m_coverage; }

    // ---- Anycast hit accuracy ----
    void AddHit(bool correct);                          // 1 if responder matched strategy
    const SampleStat& HitRate() const { return m_hit; }

    // ---- End-to-end latency (milliseconds) ----
    void AddLatencyMs(double ms);
    const SampleStat& LatencyMs() const { return m_latency; }

    // ---- Process RSS (kilobytes) ----
    static double CurrentRssKb();                       // from /proc/self/status
    void AddRssKb(double kb);
    const SampleStat& RssKb() const { return m_rss; }

    // ---- Full report ----
    std::string ToString() const;

private:
    SampleStat m_coverage;
    SampleStat m_hit;
    SampleStat m_latency;
    SampleStat m_rss;
};

} // namespace vanetza_ns3

#endif // VANETZA_NS3_GEO_METRICS_HPP
