#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cf {
// Decoded audio. `samples` holds the integers exactly as the FLAC stream stores
// them (right-aligned, sign-extended), interleaved. Nothing is scaled or dithered.
struct Pcm {
    int rate = 0, channels = 0, bits = 0;
    int64_t frames = 0;
    std::vector<int32_t> samples;
    std::string error;
    bool ok() const { return error.empty() && frames > 0; }
    double seconds() const { return rate ? (double)frames / rate : 0.0; }
    // Full scale is 2^(bits-1).
    double scale() const { return (double)(1LL << (bits - 1)); }
};

Pcm readFlac(const std::string& path);
// Integer PCM WAV (16/24/32-bit, plain or WAVE_FORMAT_EXTENSIBLE). Float and compressed WAV are refused with a
// reason: the master is stored as it is, so the analysis must read it as it is.
Pcm readWav(const std::string& path);
// FLAC or WAV, by content.
Pcm readAudio(const std::string& path);
std::string audioExtension(const std::string& path);   // ".flac", ".wav" or "" for anything else
// Writes integer PCM as FLAC (used for derived/ files and test fixtures).
bool writeFlac(const std::string& path, const Pcm& pcm, std::string* err = nullptr);
// SHA-256 over the samples packed little-endian at ceil(bits/8) bytes each:
// identical audio gives an identical hash whatever the FLAC encoder settings.
std::string pcmSha256(const Pcm& pcm);
// FLAC tags of the form KEY=value, e.g. START_TIME_NS, DRIFT_PPM, LOST_BYTES.
std::vector<std::pair<std::string, std::string>> readFlacTags(const std::string& path);
}  // namespace cf
