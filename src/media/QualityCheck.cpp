#include "QualityCheck.h"
#include "AudioEnvelope.h"
#include "common/PathUtf8.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace montaduo::media {
namespace {

std::string makeIssueId(const std::string& cat, int64_t b, int64_t e) {
    return cat + "-" + std::to_string(b) + "-" + std::to_string(e);
}

bool rangeOverlaps(const HalfOpenRange& a, int64_t s, int64_t e) {
    if (e <= s) return true;
    return a.end > s && a.begin < e;
}

} // namespace

std::vector<QualityIssue> scanTimelineQuality(const Sequence& seq,
                                              const std::vector<project::AssetVersionRecord>& assets,
                                              const QualityCheckOptions& opts) {
    std::vector<QualityIssue> issues;
    std::unordered_map<std::string, project::AssetVersionRecord> byId;
    for (const auto& a : assets) byId[a.assetVersionId] = a;

    // 1. Check missing / offline media on referenced clips.
    std::error_code ec;
    auto checkTracks = [&](const std::vector<Track>& tracks) {
        for (const auto& t : tracks) {
            for (const auto& c : t.clips) {
                if (!c.enabled) continue;
                if (!rangeOverlaps(c.timeline, opts.rangeStart, opts.rangeEnd)) continue;
                auto it = byId.find(c.assetVersionId);
                bool missing = (it == byId.end());
                std::string path;
                if (!missing) {
                    std::filesystem::path fp;
                    if (it->second.relativePath && !it->second.relativePath->empty())
                        fp = opts.projectDir / pathFromUtf8(*it->second.relativePath);
                    else if (it->second.originalPath && !it->second.originalPath->empty())
                        fp = pathFromUtf8(*it->second.originalPath);
                    path = pathToUtf8(fp);
                    missing = fp.empty() || !std::filesystem::exists(fp, ec);
                }
                if (missing) {
                    QualityIssue q;
                    q.issueId = makeIssueId("missing_media", c.timeline.begin, c.timeline.end);
                    q.revision = seq.revision;
                    q.range = c.timeline;
                    q.category = "missing_media";
                    q.confidence = 1.0;
                    q.evidence = {{"clipId", c.clipId}, {"assetVersionId", c.assetVersionId}, {"path", path}};
                    issues.push_back(std::move(q));
                }
            }
        }
    };
    checkTracks(seq.videoTracks);
    checkTracks(seq.audioTracks);

    // 2. Check video timeline gaps on primary video track(s).
    std::vector<HalfOpenRange> covered;
    int64_t maxEnd = 0;
    for (const auto& t : seq.videoTracks) {
        if (t.muted) continue;
        for (const auto& c : t.clips) {
            if (!c.enabled) continue;
            covered.push_back(c.timeline);
            maxEnd = std::max(maxEnd, c.timeline.end);
        }
    }
    std::sort(covered.begin(), covered.end(), [](const HalfOpenRange& a, const HalfOpenRange& b) {
        return a.begin < b.begin;
    });
    int64_t cursor = 0;
    for (const auto& r : covered) {
        if (r.begin > cursor) {
            HalfOpenRange gap{cursor, r.begin};
            if (rangeOverlaps(gap, opts.rangeStart, opts.rangeEnd)) {
                QualityIssue q;
                q.issueId = makeIssueId("gap", gap.begin, gap.end);
                q.revision = seq.revision;
                q.range = gap;
                q.category = "gap";
                q.confidence = 1.0;
                q.evidence = {{"gapFrames", gap.end - gap.begin}};
                if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
                issues.push_back(std::move(q));
            }
        }
        cursor = std::max(cursor, r.end);
    }

    // 3. Caption risks (long unbroken lines on portrait / overlapping captions -> needs_human_review).
    const bool portrait = seq.height > seq.width;
    const size_t maxChars = portrait ? 18 : 38;
    for (size_t i = 0; i < seq.captions.size(); ++i) {
        const auto& cap = seq.captions[i];
        const HalfOpenRange cr{cap.begin, cap.end};
        if (!rangeOverlaps(cr, opts.rangeStart, opts.rangeEnd)) continue;
        if (cap.text.size() > maxChars * 3) {
            QualityIssue q;
            q.issueId = makeIssueId("caption_risk", cr.begin, cr.end);
            q.revision = seq.revision;
            q.range = cr;
            q.category = "caption_risk";
            q.confidence = 0.7;
            q.disposition = "needs_human_review";
            q.evidence = {{"captionIndex", i}, {"byteLen", cap.text.size()}, {"portrait", portrait}};
            issues.push_back(std::move(q));
        }
    }

    return issues;
}

std::vector<QualityIssue> scanMediaQuality(const std::filesystem::path& mediaPath,
                                           int64_t revision,
                                           const Rational& fps,
                                           const QualityCheckOptions& opts) {
    std::vector<QualityIssue> issues;
    std::error_code ec;
    if (mediaPath.empty() || !std::filesystem::exists(mediaPath, ec)) return issues;

    const std::string utf8Path = pathToUtf8(mediaPath);
    const double fpsD = (fps.num > 0 && fps.den > 0) ? (double(fps.num) / double(fps.den)) : 24.0;

    // 1. Audio clipping & silence via existing audioEnvelope (fast & deterministic).
    auto env = audioEnvelope(mediaPath, utf8Path, 64);
    int64_t totalClipped = 0;
    int silentBuckets = 0;
    int totalBuckets = 0;
    for (const auto& b : env) {
        if (b.count == 0) continue;
        totalBuckets++;
        totalClipped += b.clipped;
        if (b.rms() < opts.silenceRmsThreshold) silentBuckets++;
    }
    if (totalClipped > 8) {
        QualityIssue q;
        q.issueId = makeIssueId("audio_clipping", opts.rangeStart, opts.rangeEnd);
        q.revision = revision;
        q.range = {opts.rangeStart, opts.rangeEnd};
        q.category = "audio_clipping";
        q.confidence = 0.95;
        q.evidence = {{"clippedSamples", totalClipped}};
        if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
        issues.push_back(std::move(q));
    }
    if (totalBuckets > 0 && silentBuckets == totalBuckets) {
        QualityIssue q;
        q.issueId = makeIssueId("audio_silence", opts.rangeStart, opts.rangeEnd);
        q.revision = revision;
        q.range = {opts.rangeStart, opts.rangeEnd};
        q.category = "audio_silence";
        q.confidence = 0.9;
        q.evidence = {{"silentBuckets", silentBuckets}, {"totalBuckets", totalBuckets}};
        if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
        issues.push_back(std::move(q));
    }

    // 2. Decode video frames for black-frame & freeze-frame detection + stereo channel bias.
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, utf8Path.c_str(), nullptr, nullptr) < 0 || !fmt) return issues;
    struct FmtGuard { AVFormatContext* f; ~FmtGuard() { if (f) avformat_close_input(&f); } } fg{fmt};
    if (avformat_find_stream_info(fmt, nullptr) < 0) return issues;

    int vIdx = -1, aIdx = -1;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && vIdx < 0) vIdx = int(i);
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && aIdx < 0) aIdx = int(i);
    }

    // Video black & freeze scan
    if (vIdx >= 0) {
        AVStream* vst = fmt->streams[vIdx];
        const AVCodec* vc = avcodec_find_decoder(vst->codecpar->codec_id);
        if (vc) {
            AVCodecContext* vdec = avcodec_alloc_context3(vc);
            avcodec_parameters_to_context(vdec, vst->codecpar);
            vdec->thread_count = 0;
            if (avcodec_open2(vdec, vc, nullptr) >= 0) {
                AVPacket* pkt = av_packet_alloc();
                AVFrame* frame = av_frame_alloc();
                std::vector<uint8_t> prevLuma;
                std::vector<uint8_t> freezeAnchor;
                int64_t frameIdx = 0;
                int64_t blackStart = -1, freezeStart = -1;
                int freezeRun = 0, blackRun = 0;
                const int step = std::max(1, opts.sampleStepFrames);

                auto flushBlack = [&](int64_t endIdx) {
                    if (blackStart >= 0 && blackRun >= 2) {
                        HalfOpenRange r{blackStart, endIdx};
                        if (rangeOverlaps(r, opts.rangeStart, opts.rangeEnd)) {
                            QualityIssue q;
                            q.issueId = makeIssueId("black_frame", r.begin, r.end);
                            q.revision = revision;
                            q.range = r;
                            q.category = "black_frame";
                            q.confidence = 0.95;
                            q.evidence = {{"sampledBlackFrames", blackRun}};
                            if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
                            if (q.category == "freeze_frame") for (const auto& st : opts.intentionalStills) {
                                if (st.end > st.begin && q.range.begin < st.end && st.begin < q.range.end) {
                                    q.disposition = "intentional";
                                    q.evidence["intentionalStill"] = true;
                                    if (!st.reason.empty()) q.evidence["intentionalStillReason"] = st.reason;
                                    break;
                                }
                            }
                            issues.push_back(std::move(q));
                        }
                    }
                    blackStart = -1;
                    blackRun = 0;
                };
                auto flushFreeze = [&](int64_t endIdx) {
                    if (freezeStart >= 0 && freezeRun >= 4) {
                        HalfOpenRange r{freezeStart, endIdx};
                        if (rangeOverlaps(r, opts.rangeStart, opts.rangeEnd)) {
                            QualityIssue q;
                            q.issueId = makeIssueId("freeze_frame", r.begin, r.end);
                            q.revision = revision;
                            q.range = r;
                            q.category = "freeze_frame";
                            q.confidence = 0.85;
                            q.evidence = {{"sampledFrozenFrames", freezeRun}};
                            if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
                            if (q.category == "freeze_frame") for (const auto& st : opts.intentionalStills) {
                                if (st.end > st.begin && q.range.begin < st.end && st.begin < q.range.end) {
                                    q.disposition = "intentional";
                                    q.evidence["intentionalStill"] = true;
                                    if (!st.reason.empty()) q.evidence["intentionalStillReason"] = st.reason;
                                    break;
                                }
                            }
                            issues.push_back(std::move(q));
                        }
                    }
                    freezeStart = -1;
                    freezeRun = 0;
                    freezeAnchor.clear();
                };

                while (av_read_frame(fmt, pkt) >= 0) {
                    if (pkt->stream_index == vIdx && avcodec_send_packet(vdec, pkt) >= 0) {
                        while (avcodec_receive_frame(vdec, frame) == 0) {
                            if (frameIdx % step == 0 && frame->data[0] && frame->width > 0 && frame->height > 0) {
                                // Downsample Y plane to 32x18 grid for fast luma & frame-diff analysis.
                                constexpr int GW = 32, GH = 18;
                                std::vector<uint8_t> cur(GW * GH, 0);
                                double lumaSum = 0.0;
                                for (int gy = 0; gy < GH; ++gy) {
                                    int y = gy * frame->height / GH;
                                    const uint8_t* row = frame->data[0] + y * frame->linesize[0];
                                    for (int gx = 0; gx < GW; ++gx) {
                                        int x = gx * frame->width / GW;
                                        uint8_t v = row[x];
                                        cur[gy * GW + gx] = v;
                                        lumaSum += v;
                                    }
                                }
                                const double meanLuma = lumaSum / double(GW * GH);
                                const bool isBlack = meanLuma <= opts.blackLumaThreshold;
                                if (isBlack) {
                                    if (blackStart < 0) blackStart = frameIdx;
                                    blackRun++;
                                } else {
                                    flushBlack(frameIdx);
                                }
                                if (!prevLuma.empty() && !isBlack) {
                                    double diffSum = 0.0;
                                    for (size_t i = 0; i < cur.size(); ++i) {
                                        diffSum += std::abs(int(cur[i]) - int(prevLuma[i]));
                                    }
                                    const double meanDiff = diffSum / double(cur.size());
                                    double anchorDiff = meanDiff;
                                    if (!freezeAnchor.empty() && freezeAnchor.size() == cur.size()) {
                                        double aSum = 0.0;
                                        for (size_t i = 0; i < cur.size(); ++i) {
                                            aSum += std::abs(int(cur[i]) - int(freezeAnchor[i]));
                                        }
                                        anchorDiff = aSum / double(cur.size());
                                    }
                                    if (meanDiff <= opts.freezeDiffThreshold && anchorDiff <= opts.freezeDiffThreshold * 1.5) {
                                        if (freezeStart < 0) {
                                            freezeStart = frameIdx - step;
                                            freezeAnchor = prevLuma;
                                        }
                                        freezeRun++;
                                    } else {
                                        flushFreeze(frameIdx);
                                    }
                                } else if (isBlack) {
                                    flushFreeze(frameIdx);
                                }
                                prevLuma.swap(cur);
                            }
                            frameIdx++;
                        }
                    }
                    av_packet_unref(pkt);
                }
                flushBlack(frameIdx);
                flushFreeze(frameIdx);
                av_frame_free(&frame);
                av_packet_free(&pkt);
            }
            avcodec_free_context(&vdec);
        }
    }

    // Stereo L/R channel bias check
    if (aIdx >= 0 && fmt->streams[aIdx]->codecpar->ch_layout.nb_channels >= 2) {
        av_seek_frame(fmt, aIdx, 0, AVSEEK_FLAG_BACKWARD);
        AVStream* ast = fmt->streams[aIdx];
        const AVCodec* ac = avcodec_find_decoder(ast->codecpar->codec_id);
        if (ac) {
            AVCodecContext* adec = avcodec_alloc_context3(ac);
            avcodec_parameters_to_context(adec, ast->codecpar);
            if (avcodec_open2(adec, ac, nullptr) >= 0) {
                AVPacket* pkt = av_packet_alloc();
                AVFrame* frame = av_frame_alloc();
                double sqL = 0.0, sqR = 0.0;
                int64_t nSamp = 0;
                int maxPkts = 800;
                while (maxPkts-- > 0 && av_read_frame(fmt, pkt) >= 0) {
                    if (pkt->stream_index == aIdx && avcodec_send_packet(adec, pkt) >= 0) {
                        while (avcodec_receive_frame(adec, frame) == 0) {
                            const int n = frame->nb_samples;
                            if (frame->format == AV_SAMPLE_FMT_FLTP && frame->data[0] && frame->data[1]) {
                                const float* L = reinterpret_cast<const float*>(frame->data[0]);
                                const float* R = reinterpret_cast<const float*>(frame->data[1]);
                                for (int i = 0; i < n; ++i) {
                                    sqL += double(L[i]) * L[i];
                                    sqR += double(R[i]) * R[i];
                                }
                                nSamp += n;
                            } else if (frame->format == AV_SAMPLE_FMT_S16 && frame->data[0]) {
                                const int16_t* S = reinterpret_cast<const int16_t*>(frame->data[0]);
                                const int ch = frame->ch_layout.nb_channels;
                                for (int i = 0; i < n; ++i) {
                                    double l = double(S[i * ch]) / 32768.0;
                                    double r = double(S[i * ch + 1]) / 32768.0;
                                    sqL += l * l;
                                    sqR += r * r;
                                }
                                nSamp += n;
                            }
                        }
                    }
                    av_packet_unref(pkt);
                }
                av_frame_free(&frame);
                av_packet_free(&pkt);
                if (nSamp > 0) {
                    const double rmsL = std::sqrt(sqL / double(nSamp));
                    const double rmsR = std::sqrt(sqR / double(nSamp));
                    if (std::max(rmsL, rmsR) > 0.01) {
                        const double dbL = 20.0 * std::log10(std::max(rmsL, 1e-6));
                        const double dbR = 20.0 * std::log10(std::max(rmsR, 1e-6));
                        const double bias = std::abs(dbL - dbR);
                        if (bias >= opts.channelBiasDbThreshold) {
                            QualityIssue q;
                            q.issueId = makeIssueId("audio_channel_bias", opts.rangeStart, opts.rangeEnd);
                            q.revision = revision;
                            q.range = {opts.rangeStart, opts.rangeEnd};
                            q.category = "audio_channel_bias";
                            q.confidence = 0.9;
                            q.evidence = {{"leftRmsDb", dbL}, {"rightRmsDb", dbR}, {"biasDb", bias}};
                            if (opts.intentionalIds.count(q.issueId)) q.disposition = "intentional";
                            if (q.category == "freeze_frame") for (const auto& st : opts.intentionalStills) {
                                if (st.end > st.begin && q.range.begin < st.end && st.begin < q.range.end) {
                                    q.disposition = "intentional";
                                    q.evidence["intentionalStill"] = true;
                                    if (!st.reason.empty()) q.evidence["intentionalStillReason"] = st.reason;
                                    break;
                                }
                            }
                            issues.push_back(std::move(q));
                        }
                    }
                }
            }
            avcodec_free_context(&adec);
        }
    }

    (void)fpsD;
    return issues;
}

QualityReport runQualityCheck(const Sequence& seq,
                              const std::vector<project::AssetVersionRecord>& assets,
                              const QualityCheckOptions& opts) {
    QualityReport r;
    r.revision = seq.revision;
    r.rangeStart = opts.rangeStart;
    r.rangeEnd = opts.rangeEnd;
    r.timelineIssues = scanTimelineQuality(seq, assets, opts);
    if (!opts.renderedMediaPath.empty()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(opts.renderedMediaPath, ec)) {
            r.coverage = "mediaMissing";
            r.mediaError = "rendered media file does not exist";
            QualityIssue q;
            q.issueId = makeIssueId("media_missing", opts.rangeStart, opts.rangeEnd);
            q.revision = seq.revision;
            q.range = {opts.rangeStart, opts.rangeEnd};
            q.category = "missing_rendered_media";
            q.confidence = 1.0;
            q.evidence = {{"path", pathToUtf8(opts.renderedMediaPath)}};
            r.mediaIssues.push_back(std::move(q));
        } else {
            r.coverage = "mediaChecked";
            r.mediaIssues = scanMediaQuality(opts.renderedMediaPath, seq.revision, seq.frameRate, opts);
        }
    } else {
        r.coverage = "timelineOnly";
    }
    auto hasUnresolved = [](const std::vector<QualityIssue>& list) {
        for (const auto& q : list) {
            if (q.disposition == "open") return true;
        }
        return false;
    };
    r.ok = r.coverage != "mediaMissing" && r.coverage != "mediaDecodeFailed" &&
           !hasUnresolved(r.timelineIssues) && !hasUnresolved(r.mediaIssues);
    return r;
}

nlohmann::json toJson(const QualityIssue& i) {
    return {
        {"issueId", i.issueId},
        {"revision", i.revision},
        {"range", {{"begin", i.range.begin}, {"end", i.range.end}}},
        {"category", i.category},
        {"confidence", i.confidence},
        {"evidence", i.evidence},
        {"disposition", i.disposition},
        {"recheckStatus", i.recheckStatus}
    };
}

nlohmann::json toJson(const QualityReport& r) {
    nlohmann::json ti = nlohmann::json::array();
    for (const auto& q : r.timelineIssues) ti.push_back(toJson(q));
    nlohmann::json mi = nlohmann::json::array();
    for (const auto& q : r.mediaIssues) mi.push_back(toJson(q));
    nlohmann::json out = {
        {"ok", r.ok},
        {"revision", r.revision},
        {"rangeStart", r.rangeStart},
        {"rangeEnd", r.rangeEnd},
        {"coverage", r.coverage},
        {"timelineIssues", ti},
        {"mediaIssues", mi}
    };
    if (!r.mediaError.empty()) out["mediaError"] = r.mediaError;
    return out;
}

} // namespace montaduo::media
