#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace axiom {

// One merge's pace from the foreground's measured consumption. No tuning
// constants: every input is measured, and the two endpoints are structural.
//   idle_share  fraction of caller wall time spent waiting for requests
//               (CallerSlack), 1 = no foreground at all;
//   foreground_read_bps  foreground device read bytes/s (scans + Gets);
//   ingest_bps  foreground write bytes/s;
//   remaining_work_bytes  this merge's remaining read+write bytes;
//   slack_bytes  ingest bytes that can still arrive before this merge delays
//               the next merge that is due (Database::MergeSlackBytes);
//   relief_bps  foreground device read bytes/s the merge's completion frees:
//               the startup reads of the runs it removes plus those of the
//               runs queued upstream behind it (Database::MergeReliefBytesPerSecond).
struct MergePaceInputs {
    double idle_share = 1;
    double foreground_read_bps = 0;
    double ingest_bps = 0;
    uint64_t remaining_work_bytes = 0;
    uint64_t slack_bytes = 0;
    double relief_bps = 0;
};

// Byte rate. spare = s/(1-s) x the foreground's own device read rate: the
// idle callers' share of the bandwidth the busy ones use, i.e. headroom the
// merge can take without displacing foreground reads. relief = what the
// merge's completion gives back (foreground read bytes/s it frees).
// Over the remaining work W, running at r > spare instead of spare displaces
// W(1 - spare/r) foreground bytes and buys F x W(1/spare - 1/r) of earlier
// relief: net W(1/spare - 1/r)(F - spare). So
//   relief <= spare: smooth -- the deadline rate plus the headroom, never
//                    displacing the foreground for work that does not pay;
//   relief >  spare: unlimited -- every byte displaced is repaid sooner.
// Saturated foreground (spare -> 0) runs relieving work at once and paces
// the rest to its deadline; an idle foreground (s = 1), a merge already due
// (slack 0), or a foreground that reads nothing from the device leaves the
// merge unlimited. nullopt = unlimited.
inline std::optional<double> MergeByteRate(const MergePaceInputs& in) {
    if (in.slack_bytes == 0 || in.idle_share >= 1 || !(in.foreground_read_bps > 0))
        return std::nullopt;
    const double s = std::clamp(in.idle_share, 0.0, 1.0);
    const double deadline = in.ingest_bps > 0
        ? static_cast<double>(in.remaining_work_bytes) * in.ingest_bps /
              static_cast<double>(in.slack_bytes)
        : 0.0;
    const double spare = s / (1.0 - s) * in.foreground_read_bps;
    if (in.relief_bps > spare) return std::nullopt;
    return deadline + spare;
}

// The merge's share of device reads at that rate: rate / (rate + foreground).
// Unlimited is the whole device.
inline double MergeRateShare(const std::optional<double>& rate, double foreground_read_bps) {
    if (!rate || !(foreground_read_bps > 0)) return 1.0;
    const double r = *rate > 0 ? *rate : 0.0;
    return r / (r + foreground_read_bps);
}

// Concurrent key ranges: one always (work always proceeds), every range the
// executor can run at share 1, linear in the merge's byte share between, so
// the ranges can carry the rate the byte gate grants.
inline size_t MergeRangeAllowance(double share, size_t width) {
    if (width <= 1) return 1;
    const double s = std::clamp(share, 0.0, 1.0);
    return 1 + static_cast<size_t>(s * static_cast<double>(width - 1));
}

} // namespace axiom
