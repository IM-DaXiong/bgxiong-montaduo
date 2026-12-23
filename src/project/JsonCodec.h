#pragma once
#include "domain/Commands.h"
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace montaduo {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Marker,frame,name)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Cue,begin,end,text,language,font,title,background,visible,size,y,spacing,outline)


inline nlohmann::json toJson(const Rational& r) { return {{"num", r.num}, {"den", r.den}}; }
inline Rational rationalFromJson(const nlohmann::json& j) {
    return Rational::reduced(j.at("num").get<int64_t>(), j.at("den").get<int64_t>());
}
inline nlohmann::json toJson(const HalfOpenRange& r) { return {{"begin", r.begin}, {"end", r.end}}; }
inline HalfOpenRange rangeFromJson(const nlohmann::json& j) { return {j.at("begin").get<int64_t>(), j.at("end").get<int64_t>()}; }
inline nlohmann::json toJson(const SourceTime& t) { return {{"pts", t.pts}, {"timeBase", toJson(t.timeBase)}}; }
inline SourceTime sourceTimeFromJson(const nlohmann::json& j) {
    return SourceTime{j.at("pts").get<int64_t>(), rationalFromJson(j.at("timeBase"))};
}
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BezierHandle,du,dv)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpeedKey,source,speed,preset,lastPreset,outHandle,inHandle,holdFrames)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpeedCurve,keys,durationMode,preservePitch,fixedDuration)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PropertyCurve,curve,lastPreset,outHandle,inHandle)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MotionKey,frame,scale,rotationDeg,x,y,opacity,gainDb,easing,curve,lastPreset,outHandle,inHandle,propCurves)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Transform,scale,rotationDeg,x,y,opacity,anchorX,anchorY,
    cropLeft,cropTop,cropRight,cropBottom,brightness,contrast,saturation,temperature,mirror,flip,fill,
    fadeIn,fadeOut,background,keys)
inline nlohmann::json toJson(const Transform& t) {return nlohmann::json(t);}
inline nlohmann::json toJson(const AudioParams& a) {
    return {{"gainDb", a.gainDb}, {"fadeInFrames", a.fadeInFrames}, {"fadeOutFrames", a.fadeOutFrames}, {"muted", a.muted},{"pan",a.pan}};
}
inline nlohmann::json toJson(const Clip& c) {
    nlohmann::json j = {{"clipId", c.clipId},
                        {"assetVersionId", c.assetVersionId},
                        {"trackId", c.trackId},
                        {"timeline", toJson(c.timeline)},
                        {"sourceStart", toJson(c.sourceStart)},
                        {"sourceEnd", toJson(c.sourceEnd)},
                        {"transform", toJson(c.transform)},
                        {"audio", toJson(c.audio)},
                        {"enabled", c.enabled}};
    if (c.groupId) j["groupId"]=*c.groupId;
    if (c.pictureOnly) j["pictureOnly"] = true;
    if (c.linkGroupId) j["linkGroupId"] = *c.linkGroupId;
    if (c.speed) j["speed"] = nlohmann::json(*c.speed);
    return j;
}
inline nlohmann::json toJson(const Track& t) {
    nlohmann::json clips = nlohmann::json::array();
    for (const auto& c : t.clips) clips.push_back(toJson(c));
    return {{"trackId", t.trackId},
            {"kind", t.kind == TrackKind::Video ? "video" : "audio"},
            {"index", t.index},
            {"name",t.name},{"hidden",t.hidden},{"solo",t.solo},{"target",t.target},
            {"locked", t.locked},
            {"muted", t.muted},
            {"gainDb", t.gainDb},{"pan",t.pan},
            {"clips", clips}};
}
inline nlohmann::json toJson(const Sequence& s) {
    nlohmann::json video = nlohmann::json::array();
    nlohmann::json audio = nlohmann::json::array();
    for (const auto& t : s.videoTracks) video.push_back(toJson(t));
    for (const auto& t : s.audioTracks) audio.push_back(toJson(t));
    return {{"sequenceId", s.sequenceId},
            {"frameRate", toJson(s.frameRate)},
            {"width", s.width},
            {"height", s.height},
            {"audioSampleRate", s.audioSampleRate},
            {"audioChannels", s.audioChannels},
            {"colorSpace", s.colorSpace},
            {"revision", s.revision},
            {"captions",s.captions},{"markers",s.markers},
            {"videoTracks", video},
            {"audioTracks", audio}};
}

inline nlohmann::json changeToJson(const AppliedChange& c) {
    nlohmann::json j = {{"op", c.op}, {"clipId", c.clipId}, {"trackId", c.trackId}};
    if (c.before) j["before"] = toJson(*c.before);
    if (c.after) j["after"] = toJson(*c.after);
    return j;
}

Command commandFromJson(const nlohmann::json& j);
Sequence sequenceFromJson(const nlohmann::json& j);
nlohmann::json commandToJson(const Command& command);
EditBatch batchFromJson(const nlohmann::json& j);

}  // namespace montaduo
