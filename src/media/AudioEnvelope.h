#pragma once
#include "domain/Range.h"
#include <filesystem>
#include <vector>
#include <string>
#include <cmath>
#include <atomic>

namespace manduo::media {
// Centred 16 kHz mono RMS envelope for alignment. One value per time window.
std::vector<float> alignmentEnvelope(const std::filesystem::path& path, int windowMs,
                                     const std::atomic_bool* cancel, int* audioStream = nullptr);
struct Envelope {
    float low{}, high{};
    double squares{};
    int64_t count{}, clipped{};
    double rms() const {return count ? std::sqrt(squares/count) : 0;}
    void add(float v) {
        if (!count) low=high=v;
        else { low=std::min(low,v); high=std::max(high,v); }
        squares+=double(v)*v; ++count;
        if (std::abs(v)>=32767.f/32768) ++clipped;
    }
    void merge(const Envelope& other) {
        if (!other.count) return;
        if (!count) { *this=other; return; }
        low=std::min(low,other.low); high=std::max(high,other.high);
        squares+=other.squares; count+=other.count; clipped+=other.clipped;
    }
};
// Local-file decoder. Call on the thumbnail worker, never the playback clock.
std::vector<Envelope> audioEnvelope(const std::filesystem::path& path,const std::string& identity,
                                    int width,SourceTime start={},SourceTime end={});
}
