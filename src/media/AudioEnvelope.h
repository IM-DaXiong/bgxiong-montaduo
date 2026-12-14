#pragma once
#include "domain/Range.h"
#include <filesystem>
#include <vector>
#include <string>
#include <cmath>

namespace montaduo::media {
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
