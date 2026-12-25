#include "pcm.hh"
#include "sha256.hh"
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>
#include <FLAC/metadata.h>
#include <cstring>

namespace cf {
namespace {
struct DecCtx { Pcm* pcm; bool gotInfo = false; };

FLAC__StreamDecoderWriteStatus onWrite(const FLAC__StreamDecoder*, const FLAC__Frame* fr,
                                       const FLAC__int32* const buf[], void* ud) {
    DecCtx* c = (DecCtx*)ud;
    const unsigned n = fr->header.blocksize, ch = fr->header.channels;
    size_t at = c->pcm->samples.size();
    c->pcm->samples.resize(at + (size_t)n * ch);
    for (unsigned i = 0; i < n; ++i)
        for (unsigned k = 0; k < ch; ++k) c->pcm->samples[at + (size_t)i * ch + k] = buf[k][i];
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}
void onMeta(const FLAC__StreamDecoder*, const FLAC__StreamMetadata* m, void* ud) {
    DecCtx* c = (DecCtx*)ud;
    if (m->type == FLAC__METADATA_TYPE_STREAMINFO) {
        c->pcm->rate = (int)m->data.stream_info.sample_rate;
        c->pcm->channels = (int)m->data.stream_info.channels;
        c->pcm->bits = (int)m->data.stream_info.bits_per_sample;
        c->gotInfo = true;
        uint64_t total = m->data.stream_info.total_samples;
        if (total) c->pcm->samples.reserve((size_t)total * c->pcm->channels);
    }
}
void onErr(const FLAC__StreamDecoder*, FLAC__StreamDecoderErrorStatus st, void* ud) {
    DecCtx* c = (DecCtx*)ud;
    if (c->pcm->error.empty()) c->pcm->error = FLAC__StreamDecoderErrorStatusString[st];
}
}  // namespace

Pcm readFlac(const std::string& path) {
    Pcm p;
    FLAC__StreamDecoder* d = FLAC__stream_decoder_new();
    DecCtx c{&p};
    auto st = FLAC__stream_decoder_init_file(d, path.c_str(), onWrite, onMeta, onErr, &c);
    if (st != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
        p.error = std::string("cannot open FLAC: ") + FLAC__StreamDecoderInitStatusString[st];
        FLAC__stream_decoder_delete(d);
        return p;
    }
    if (!FLAC__stream_decoder_process_until_end_of_stream(d) && p.error.empty())
        p.error = "FLAC decode failed";
    FLAC__stream_decoder_finish(d);   // false on MD5 mismatch
    FLAC__stream_decoder_delete(d);
    if (p.channels > 0) p.frames = (int64_t)(p.samples.size() / (size_t)p.channels);
    return p;
}

static uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

Pcm readWav(const std::string& path) {
    Pcm p;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { p.error = "cannot open file"; return p; }
    uint8_t hdr[12];
    if (std::fread(hdr, 1, 12, f) != 12 || std::memcmp(hdr, "RIFF", 4) || std::memcmp(hdr + 8, "WAVE", 4)) { std::fclose(f); p.error = "not a RIFF/WAVE file"; return p; }
    int fmtTag = 0, bits = 0, container = 0; bool haveFmt = false, haveData = false;
    std::vector<uint8_t> data;
    uint8_t ch[8];
    while (std::fread(ch, 1, 8, f) == 8) {
        uint32_t len = le32(ch + 4);
        if (!std::memcmp(ch, "fmt ", 4)) {
            std::vector<uint8_t> b(len); if (std::fread(b.data(), 1, len, f) != len || len < 16) { p.error = "bad fmt chunk"; std::fclose(f); return p; }
            fmtTag = le16(b.data()); p.channels = le16(b.data() + 2); p.rate = (int)le32(b.data() + 4); container = le16(b.data() + 14); bits = container;
            if (fmtTag == 0xFFFE && len >= 26) { fmtTag = le16(b.data() + 24); int valid = le16(b.data() + 18); if (valid > 0 && valid <= container) bits = valid; }
            haveFmt = true;
        } else if (!std::memcmp(ch, "data", 4)) {
            data.resize(len); size_t got = std::fread(data.data(), 1, len, f); data.resize(got); haveData = true;   // a truncated data chunk is read as far as it goes
        } else std::fseek(f, (long)len, SEEK_CUR);
        if (len & 1) std::fseek(f, 1, SEEK_CUR);
        if (haveData) break;
    }
    std::fclose(f);
    if (!haveFmt || !haveData) { p.error = "WAV has no fmt or data chunk"; return p; }
    if (fmtTag != 1) { p.error = fmtTag == 3 ? "float WAV is not supported (the master would have to be converted)" : "compressed WAV is not supported"; return p; }
    if (container != 16 && container != 24 && container != 32) { p.error = "unsupported WAV sample size"; return p; }
    p.bits = bits; const int bytes = container / 8;
    if (p.channels < 1 || p.rate < 1) { p.error = "bad WAV format"; return p; }
    p.frames = (int64_t)(data.size() / ((size_t)bytes * (size_t)p.channels));
    p.samples.resize((size_t)p.frames * (size_t)p.channels);
    for (size_t i = 0; i < p.samples.size(); ++i) {
        const uint8_t* q = data.data() + i * (size_t)bytes;
        int32_t v = bytes == 2 ? (int16_t)le16(q) : bytes == 3 ? (int32_t)((uint32_t)(q[0] << 8 | q[1] << 16 | (uint32_t)q[2] << 24)) >> 8 : (int32_t)le32(q);
        if (bits < container) v >>= (container - bits);   // left-justified container: keep the significant bits
        p.samples[i] = v;
    }
    return p;
}

std::string audioExtension(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return "";
    uint8_t b[12] = {0}; size_t n = std::fread(b, 1, 12, f); std::fclose(f);
    if (n >= 4 && !std::memcmp(b, "fLaC", 4)) return ".flac";
    if (n >= 12 && !std::memcmp(b, "RIFF", 4) && !std::memcmp(b + 8, "WAVE", 4)) return ".wav";
    return "";
}
Pcm readAudio(const std::string& path) {
    std::string e = audioExtension(path);
    if (e == ".flac") return readFlac(path);
    if (e == ".wav") return readWav(path);
    Pcm p; p.error = "not a FLAC or WAV file"; return p;
}

bool writeFlac(const std::string& path, const Pcm& pcm, std::string* err) {
    FLAC__StreamEncoder* e = FLAC__stream_encoder_new();
    FLAC__stream_encoder_set_verify(e, true);
    FLAC__stream_encoder_set_channels(e, (unsigned)pcm.channels);
    FLAC__stream_encoder_set_bits_per_sample(e, (unsigned)pcm.bits);
    FLAC__stream_encoder_set_sample_rate(e, (unsigned)pcm.rate);
    FLAC__stream_encoder_set_compression_level(e, 8);
    FLAC__stream_encoder_set_total_samples_estimate(e, (FLAC__uint64)pcm.frames);
    auto st = FLAC__stream_encoder_init_file(e, path.c_str(), nullptr, nullptr);
    bool ok = st == FLAC__STREAM_ENCODER_INIT_STATUS_OK;
    if (ok) {
        std::vector<FLAC__int32> tmp(pcm.samples.begin(), pcm.samples.end());
        ok = FLAC__stream_encoder_process_interleaved(e, tmp.data(), (unsigned)pcm.frames);
        ok = FLAC__stream_encoder_finish(e) && ok;
    }
    if (!ok && err) *err = "FLAC encode failed";
    FLAC__stream_encoder_delete(e);
    return ok;
}

std::string pcmSha256(const Pcm& pcm) {
    const int bytes = (pcm.bits + 7) / 8;
    Sha256 h;
    uint8_t buf[4096];
    size_t at = 0;
    for (int32_t s : pcm.samples) {
        for (int b = 0; b < bytes; ++b) buf[at++] = (uint8_t)((uint32_t)s >> (8 * b));
        if (at > sizeof buf - 4) { h.update(buf, at); at = 0; }
    }
    if (at) h.update(buf, at);
    return h.hex();
}

std::vector<std::pair<std::string, std::string>> readFlacTags(const std::string& path) {
    std::vector<std::pair<std::string, std::string>> out;
    FLAC__StreamMetadata* tags = nullptr;
    if (!FLAC__metadata_get_tags(path.c_str(), &tags) || !tags) return out;
    const auto& vc = tags->data.vorbis_comment;
    for (FLAC__uint32 i = 0; i < vc.num_comments; ++i) {
        std::string e((const char*)vc.comments[i].entry, vc.comments[i].length);
        auto eq = e.find('=');
        if (eq != std::string::npos) out.emplace_back(e.substr(0, eq), e.substr(eq + 1));
    }
    FLAC__metadata_object_delete(tags);
    return out;
}
}  // namespace cf
