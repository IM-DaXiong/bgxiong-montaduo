#pragma once
#include "Ids.h"
#include "Range.h"
#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace montaduo {

enum class TrackKind { Video, Audio };

struct Transform {
    double scale{1.0};
    double rotationDeg{0.0};
    double x{0.0};
    double y{0.0};
    friend bool operator==(const Transform&, const Transform&) = default;
};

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
