#pragma once
#include "Ids.h"
#include "Curve.h"
#include "Range.h"
#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace montaduo {

enum class TrackKind { Video, Audio };

struct PropertyCurve {
    std::string curve{};
    std::string lastPreset{};
    BezierHandle outHandle{};
    BezierHandle inHandle{};
    friend bool operator==(const PropertyCurve&, const PropertyCurve&) = default;
};

struct MotionKey {
    int64_t frame{};
    double scale{1},rotationDeg{},x{},y{},opacity{1},gainDb{};
    std::string easing{"linear"};
    std::string curve{};
    std::string lastPreset{};
    BezierHandle outHandle{};
    BezierHandle inHandle{};
    std::unordered_map<std::string, PropertyCurve> propCurves{};
    friend bool operator==(const MotionKey&,const MotionKey&)=default;
};

struct Transform {
    double scale{1.0};
    double rotationDeg{0.0};
    double x{0.0};
    double y{0.0};
    double opacity{1},anchorX{.5},anchorY{.5};
    double cropLeft{},cropTop{},cropRight{},cropBottom{};
    double brightness{},contrast{1},saturation{1},temperature{};
    bool mirror{},flip{},fill{};
    int fadeIn{},fadeOut{};
    std::string background;
    std::vector<MotionKey> keys;
    friend bool operator==(const Transform&, const Transform&) = default;
};

// Key positions are absolute source times expressed on the project frame grid.
// Retaining both handles through trims and splits preserves the interpolation.
inline MotionKey motionAt(const Transform& t,double frame) {
    if (t.keys.empty()) return {0,t.scale,t.rotationDeg,t.x,t.y,t.opacity};
    auto b=std::upper_bound(t.keys.begin(),t.keys.end(),frame,[](double f,const MotionKey& k){return f<k.frame;});
    if (b==t.keys.begin()) return *b;
    const auto& a=*std::prev(b);
    if (b==t.keys.end()) return a;
    auto evalFactor = [&](const std::string& prop) -> double {
        std::string segCurve = a.curve;
        BezierHandle outH = a.outHandle;
        BezierHandle inH = b->inHandle;
        if (auto itA = a.propCurves.find(prop); itA != a.propCurves.end() && !itA->second.curve.empty()) {
            segCurve = itA->second.curve;
            outH = itA->second.outHandle;
            if (auto itB = b->propCurves.find(prop); itB != b->propCurves.end()) {
                inH = itB->second.inHandle;
            }
        }
        if (segCurve.empty()) {
            if (a.easing == "hold") return 0.0;
            double u = (frame - a.frame) / double(b->frame - a.frame);
            if (a.easing == "smooth") u = u * u * (3 - 2 * u);
            return u;
        }
        if (segCurve == "hold") return 0.0;
        const double du = double(b->frame - a.frame);
        if (segCurve == "linear" || du <= 1e-12) {
            return (du <= 1e-12) ? 0.0 : (frame - a.frame) / du;
        }
        if (segCurve != "custom") {
            computePresetHandles(du, 1.0, segCurve, outH, inH);
        }
        const double x1 = a.frame + std::clamp(outH.du, 0.0, du);
        const double y1 = outH.dv;
        const double x2 = b->frame + std::clamp(inH.du, -du, 0.0);
        const double y2 = 1.0 + inH.dv;
        return evalCubicBezierAtX(double(a.frame), 0.0, x1, y1, x2, y2, double(b->frame), 1.0, frame).y;
    };
    auto lerpF = [](double x, double y, double f) { return x + (y - x) * f; };
    const double uScale = evalFactor("scale");
    const double uPos   = evalFactor("position");
    const double uRot   = evalFactor("rotation");
    const double uOp    = evalFactor("opacity");
    const double uVol   = evalFactor("volume");
    return {a.frame,
            lerpF(a.scale, b->scale, uScale),
            lerpF(a.rotationDeg, b->rotationDeg, uRot),
            lerpF(a.x, b->x, uPos),
            lerpF(a.y, b->y, uPos),
            lerpF(a.opacity, b->opacity, uOp),
            lerpF(a.gainDb, b->gainDb, uVol)};
}

struct AudioParams {
    double gainDb{0.0};
    int64_t fadeInFrames{0};
    int64_t fadeOutFrames{0};
    bool muted{false};
    double pan{};
    friend bool operator==(const AudioParams&, const AudioParams&) = default;
};

struct Clip {
    Id clipId;
    Id assetVersionId;
    Id trackId;
    HalfOpenRange timeline;          // project frames, half-open
    SourceTime sourceStart;
    SourceTime sourceEnd;            // exclusive source end in the same time base
    Transform transform{};
    AudioParams audio{};
    std::optional<Id> linkGroupId;
    bool enabled{true};
    bool pictureOnly{false};
    std::optional<Id> groupId;
    std::optional<SpeedCurve> speed;
    friend bool operator==(const Clip&, const Clip&) = default;
};

struct Track {
    Id trackId;
    TrackKind kind{TrackKind::Video};
    int index{0};  // video: 0 is the base layer
    bool locked{false};
    bool muted{false};
    double gainDb{0.0};
    std::vector<Clip> clips;
    std::string name;
    bool hidden{},solo{},target{};
    double pan{};
    friend bool operator==(const Track&, const Track&) = default;
};

struct Marker { int64_t frame{}; std::string name; };

struct Cue {
    int64_t begin{},end{};
    std::string text,language{"zh"},font;
    bool title{},background{true},visible{true};
    int size{52},y{88},spacing{},outline{2};
    friend bool operator==(const Cue&,const Cue&)=default;
};

struct Sequence {
    Id sequenceId;
    Rational frameRate{24, 1};
    int width{1920};
    int height{1080};
    int audioSampleRate{48000};
    int audioChannels{2};
    std::string colorSpace{"Rec.709"};
    std::vector<Track> videoTracks;
    std::vector<Track> audioTracks;
    int64_t revision{0};
    std::vector<Cue> captions;
    std::vector<Marker> markers;
};

struct TimelineSnapshot {
    Id projectId;
    Sequence sequence;
};

inline Track* findTrack(Sequence& seq, const Id& trackId) {
    for (auto& t : seq.videoTracks)
        if (t.trackId == trackId) return &t;
    for (auto& t : seq.audioTracks)
        if (t.trackId == trackId) return &t;
    return nullptr;
}

inline const Track* findTrack(const Sequence& seq, const Id& trackId) {
    return findTrack(const_cast<Sequence&>(seq), trackId);
}

inline Clip* findClip(Sequence& seq, const Id& clipId) {
    auto search = [&](std::vector<Track>& tracks) -> Clip* {
        for (auto& t : tracks)
            for (auto& c : t.clips)
                if (c.clipId == clipId) return &c;
        return nullptr;
    };
    if (auto* c = search(seq.videoTracks)) return c;
    return search(seq.audioTracks);
}

inline const Clip* findClip(const Sequence& seq, const Id& clipId) {
    return findClip(const_cast<Sequence&>(seq), clipId);
}

inline void sortClips(Track& track) {
    std::sort(track.clips.begin(), track.clips.end(),
              [](const Clip& a, const Clip& b) { return a.timeline.begin < b.timeline.begin; });
}

inline bool hasCollision(const Track& track, const HalfOpenRange& range, const Id& exceptClip = {}) {
    for (const auto& c : track.clips) {
        if (!exceptClip.empty() && c.clipId == exceptClip) continue;
        if (c.timeline.overlaps(range)) return true;
    }
    return false;
}

}  // namespace montaduo
