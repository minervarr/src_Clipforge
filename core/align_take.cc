#include "align_take.hh"
#include <sys/stat.h>
#include <cmath>
#include <filesystem>
#include "recording.hh"

namespace fs = std::filesystem;
using nlohmann::json;
namespace cf {
AlignTakeResult alignTake(Library& lib, int64_t takeId, const AlignTakeOptions& o) {
    AlignTakeResult res;
    Store& st = *lib.store;
    auto take = st.take(takeId);
    if (!take) { res.error = "no take " + std::to_string(takeId); return res; }
    auto files = st.takeFiles(takeId);
    if (files.size() < 2) { res.error = "take has " + std::to_string(files.size()) + " device file(s); alignment needs at least two"; return res; }

    std::vector<Pcm> pcm(files.size());
    std::vector<Track> tracks;
    for (size_t i = 0; i < files.size(); ++i) {
        pcm[i] = readFlac(files[i].path);
        if (!pcm[i].ok()) { res.error = "cannot read " + files[i].path + ": " + pcm[i].error; return res; }
        if (!files[i].sha256Pcm.empty() && pcmSha256(pcm[i]) != files[i].sha256Pcm) {
            res.error = "master " + files[i].path + " no longer matches its recorded hash: refusing to align a changed file"; return res;
        }
        tracks.push_back({files[i].deviceId, &pcm[i], files[i].startNs});
    }
    res.report = alignTracks(tracks, o.align);
    if (!res.report.ok) { res.error = res.report.error; return res; }

    const fs::path derivedDir = fs::path(productionDir(lib.root, take->productionId)) / "performers" / take->performerId / "derived";
    std::error_code ec; fs::create_directories(derivedDir, ec);
    st.takeFiles(takeId);

    for (size_t i = 0; i < files.size(); ++i) {
        const DeviceAlignment& da = res.report.devices[i];
        const bool correct = o.correctDrift && !da.reference && da.driftMeasured && std::fabs(da.driftPpm) >= o.minDriftToCorrectPpm;
        std::string stem = fs::path(files[i].path).stem().string();
        fs::path out = derivedDir / (stem + (correct ? ".driftcorr.flac" : ".aligned.flac"));
        Pcm copy;
        if (correct) {
            std::string err;
            copy = driftCorrectedCopy(pcm[i], da.driftPpm, da.offsetSamples, &err);
            if (copy.frames == 0) { res.error = err.empty() ? "drift correction failed" : err; return res; }
        } else {
            copy = shiftedCopy(pcm[i], da.offsetSamples);
            // The lossless claim is checked, not assumed: the copy minus its pad must be the master.
            Pcm tail = copy; tail.samples.erase(tail.samples.begin(), tail.samples.begin() + da.offsetSamples * pcm[i].channels); tail.frames = pcm[i].frames;
            if (pcmSha256(tail) != pcmSha256(pcm[i])) { res.error = "internal error: shifted copy differs from its master"; return res; }
        }
        if (fs::exists(out)) { fs::permissions(out, fs::perms::owner_write, fs::perm_options::add, ec); fs::remove(out, ec); }   // derived files may be regenerated; masters never
        std::string err;
        if (!writeFlac(out.string(), copy, &err)) { res.error = err; return res; }
        res.derivedPaths.push_back(out.string());

        Alignment al; al.takeId = takeId; al.deviceId = da.id; al.referenceDevice = res.report.reference; al.method = da.method;
        al.offsetSamples = da.offsetSamples; al.driftPpm = da.driftPpm; al.confidence = da.confidence; al.derivedPath = out.string();
        al.residualSamples = correct ? da.residualCorrected : da.residualSamples;
        st.putAlignment(al);

        Operation op; op.takeId = takeId; op.outputPath = out.string();
        op.kind = correct ? "drift_correct" : "align_shift"; op.lossless = !correct;
        json pj = {{"device", da.id}, {"reference", res.report.reference}, {"pad_frames", da.offsetSamples}, {"method", da.method},
                   {"drift_ppm", da.driftPpm}, {"confidence", da.confidence}, {"source", files[i].path}, {"source_pcm_sha256", files[i].sha256Pcm}};
        if (correct) { pj["resampler"] = "soxr VHQ"; pj["dither"] = "none"; pj["note"] = "ALTERED: every sample differs from the master"; }
        else pj["note"] = "lossless: master samples after " + std::to_string(da.offsetSamples) + " frames of digital silence";
        op.paramsJson = pj.dump();
        st.addOperation(op);
    }
    evaluateTake(lib, takeId);
    res.ok = true;
    return res;
}
}  // namespace cf
