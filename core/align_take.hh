#pragma once
#include "align.hh"
#include "library.hh"

namespace cf {
struct AlignTakeOptions {
    AlignOptions align;
    bool correctDrift = false;       // write soxr-corrected copies (ALTERED) instead of plain shifted ones (lossless)
    double minDriftToCorrectPpm = 1; // below this a shift is enough
};
struct AlignTakeResult {
    bool ok = false;
    std::string error;
    AlignReport report;
    std::vector<std::string> derivedPaths;
};
// Aligns the files of one multi-device take: stores an alignment row per device, writes aligned copies into
// performers/<id>/derived/ (masters untouched), records an operation per copy, and re-validates the take.
// A shifted copy is checked sample for sample against its master before it is accepted.
AlignTakeResult alignTake(Library& lib, int64_t takeId, const AlignTakeOptions& o = {});
}  // namespace cf
