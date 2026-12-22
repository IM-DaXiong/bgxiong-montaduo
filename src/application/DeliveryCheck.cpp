#include "DeliveryCheck.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include "common/PathUtf8.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
}

#include <algorithm>
#include <cmath>
#include <fstream>

namespace montaduo::application {
namespace {

double linearToDb(double v) {
    if (v <= 1e-9) return -120.0;
    return 20.0 * std::log10(v);
}

bool decodeOneVideoFrameAt(AVFormatContext* fmt, AVCodecContext* dec, int vIdx,
                           int64_t seekTargetTs) {
    if (seekTargetTs >= 0) {
        av_seek_frame(fmt, vIdx, seekTargetTs, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(dec);
    }
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    bool decoded = false;
    int readLimit = 400;
    while (!decoded && readLimit-- > 0 && av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == vIdx) {
            if (avcodec_send_packet(dec, pkt) >= 0) {
                while (avcodec_receive_frame(dec, frame) == 0) {
                    if (frame->width > 0 && frame->height > 0) {
                        decoded = true;
                        break;
                    }
                }
            }
        }
        av_packet_unref(pkt);
    }
    if (!decoded) {
        avcodec_send_packet(dec, nullptr);
        while (avcodec_receive_frame(dec, frame) == 0) {
            if (frame->width > 0 && frame->height > 0) {
                decoded = true;
                break;
            }
        }
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return decoded;
}

} // namespace

DeliveryCheckResult verifyDeliveredFile(const std::filesystem::path& filePath,
                                        const DeliveryExpectation& expect) {
    DeliveryCheckResult r;
    r.path = pathToUtf8(filePath);
    std::error_code ec;
    if (!std::filesystem::exists(filePath, ec) || !std::filesystem::is_regular_file(filePath, ec)) {
        r.errors.push_back("delivered file does not exist");
        return r;
    }
    r.fileSize = static_cast<int64_t>(std::filesystem::file_size(filePath, ec));
    if (r.fileSize <= 0) {
        r.errors.push_back("delivered file is empty");
        return r;
    }
    r.sha256 = project::sha256File(filePath);

    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, r.path.c_str(), nullptr, nullptr) < 0 || !fmt) {
        r.errors.push_back("failed to open container with libavformat");
        return r;
    }
    struct FmtGuard { AVFormatContext* f; ~FmtGuard() { if (f) avformat_close_input(&f); } } fg{fmt};

    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        r.errors.push_back("failed to read stream info (truncated or corrupt container)");
        return r;
    }
    if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
        r.durationSec = static_cast<double>(fmt->duration) / static_cast<double>(AV_TIME_BASE);
    }

    int vIdx = -1;
    int aIdx = -1;
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        const auto* st = fmt->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            r.videoStreams++;
            if (vIdx < 0) vIdx = static_cast<int>(i);
        } else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            r.audioStreams++;
            if (aIdx < 0) aIdx = static_cast<int>(i);
        }
    }

    if (vIdx < 0) {
        r.errors.push_back("no video stream found in delivered file");
    } else {
        AVStream* vst = fmt->streams[vIdx];
        r.width = vst->codecpar->width;
        r.height = vst->codecpar->height;
        AVRational fr = vst->avg_frame_rate.num > 0 ? vst->avg_frame_rate : vst->r_frame_rate;
        if (fr.num > 0 && fr.den > 0) r.fps = Rational{fr.num, fr.den};
        if (r.durationSec <= 0.0 && vst->duration > 0 && vst->time_base.den > 0) {
            r.durationSec = static_cast<double>(vst->duration) * av_q2d(vst->time_base);
        }

        const AVCodec* vcodec = avcodec_find_decoder(vst->codecpar->codec_id);
        if (!vcodec) {
            r.errors.push_back("video decoder unavailable");
        } else {
            AVCodecContext* vdec = avcodec_alloc_context3(vcodec);
            avcodec_parameters_to_context(vdec, vst->codecpar);
            if (avcodec_open2(vdec, vcodec, nullptr) < 0) {
                r.errors.push_back("failed to open video decoder");
            } else {
                const int64_t startTs = (vst->start_time != AV_NOPTS_VALUE) ? vst->start_time : 0;
                const int64_t durTs = (vst->duration > 0)
                    ? vst->duration
                    : (r.durationSec > 0 && vst->time_base.num > 0
                           ? static_cast<int64_t>(r.durationSec / av_q2d(vst->time_base))
                           : 0);
                r.firstFrameDecoded = decodeOneVideoFrameAt(fmt, vdec, vIdx, startTs);
                if (r.firstFrameDecoded) r.decodedCheckFrames++;
                if (durTs > 0) {
                    r.midFrameDecoded = decodeOneVideoFrameAt(fmt, vdec, vIdx, startTs + durTs / 2);
                    if (r.midFrameDecoded) r.decodedCheckFrames++;
                    const int64_t tailTs = startTs + std::max<int64_t>(0, durTs - durTs / 10);
                    r.lastFrameDecoded = decodeOneVideoFrameAt(fmt, vdec, vIdx, tailTs);
                    if (r.lastFrameDecoded) r.decodedCheckFrames++;
                } else {
                    r.midFrameDecoded = r.firstFrameDecoded;
                    r.lastFrameDecoded = r.firstFrameDecoded;
                }
                if (!r.firstFrameDecoded || !r.lastFrameDecoded) {
                    r.errors.push_back("video frame decode check failed (first/last frame unreadable)");
                }
            }
            avcodec_free_context(&vdec);
        }
    }

    if (aIdx >= 0) {
        AVStream* ast = fmt->streams[aIdx];
        r.sampleRate = ast->codecpar->sample_rate;
        r.channels = ast->codecpar->ch_layout.nb_channels;
        const AVCodec* acodec = avcodec_find_decoder(ast->codecpar->codec_id);
        if (acodec) {
            AVCodecContext* adec = avcodec_alloc_context3(acodec);
            avcodec_parameters_to_context(adec, ast->codecpar);
            if (avcodec_open2(adec, acodec, nullptr) >= 0) {
                av_seek_frame(fmt, aIdx, 0, AVSEEK_FLAG_BACKWARD);
                AVPacket* pkt = av_packet_alloc();
                AVFrame* frame = av_frame_alloc();
                double peak = 0.0;
                double sqSum = 0.0;
                int64_t totalSamples = 0;
                int maxPkts = 600;
                while (maxPkts-- > 0 && av_read_frame(fmt, pkt) >= 0) {
                    if (pkt->stream_index == aIdx && avcodec_send_packet(adec, pkt) >= 0) {
                        while (avcodec_receive_frame(adec, frame) == 0) {
                            r.audioDecoded = true;
                            const int n = frame->nb_samples;
                            const int ch = std::max(1, frame->ch_layout.nb_channels);
                            if (frame->format == AV_SAMPLE_FMT_FLTP || frame->format == AV_SAMPLE_FMT_FLT) {
                                for (int c = 0; c < ch; ++c) {
                                    const float* ptr = (frame->format == AV_SAMPLE_FMT_FLTP)
                                        ? reinterpret_cast<const float*>(frame->data[c])
                                        : reinterpret_cast<const float*>(frame->data[0]);
                                    if (!ptr) continue;
                                    const int stride = (frame->format == AV_SAMPLE_FMT_FLTP) ? 1 : ch;
                                    const int off = (frame->format == AV_SAMPLE_FMT_FLTP) ? 0 : c;
                                    for (int i = 0; i < n; ++i) {
                                        const double v = std::abs(static_cast<double>(ptr[i * stride + off]));
                                        peak = std::max(peak, v);
                                        sqSum += v * v;
                                        totalSamples++;
                                    }
                                }
                            } else if (frame->format == AV_SAMPLE_FMT_S16P || frame->format == AV_SAMPLE_FMT_S16) {
                                for (int c = 0; c < ch; ++c) {
                                    const int16_t* ptr = (frame->format == AV_SAMPLE_FMT_S16P)
                                        ? reinterpret_cast<const int16_t*>(frame->data[c])
                                        : reinterpret_cast<const int16_t*>(frame->data[0]);
                                    if (!ptr) continue;
                                    const int stride = (frame->format == AV_SAMPLE_FMT_S16P) ? 1 : ch;
                                    const int off = (frame->format == AV_SAMPLE_FMT_S16P) ? 0 : c;
                                    for (int i = 0; i < n; ++i) {
                                        const double v = std::abs(static_cast<double>(ptr[i * stride + off])) / 32768.0;
                                        peak = std::max(peak, v);
                                        sqSum += v * v;
                                        totalSamples++;
                                    }
                                }
                            }
                        }
                    }
                    av_packet_unref(pkt);
                }
                av_frame_free(&frame);
                av_packet_free(&pkt);
                if (totalSamples > 0) {
                    r.audioPeakDb = linearToDb(peak);
                    r.audioRmsDb = linearToDb(std::sqrt(sqSum / static_cast<double>(totalSamples)));
                }
            }
            avcodec_free_context(&adec);
        }
    } else if (expect.expectAudio) {
        r.errors.push_back("expected audio stream missing");
    }

    if (expect.expectedWidth > 0 && r.width != expect.expectedWidth) {
        r.errors.push_back("width mismatch: got " + std::to_string(r.width) +
                           " expected " + std::to_string(expect.expectedWidth));
    }
    if (expect.expectedHeight > 0 && r.height != expect.expectedHeight) {
        r.errors.push_back("height mismatch: got " + std::to_string(r.height) +
                           " expected " + std::to_string(expect.expectedHeight));
    }
    if (expect.expectedFrames > 0 && expect.expectedFps.num > 0) {
        const double expectDur = static_cast<double>(expect.expectedFrames) *
                                 static_cast<double>(expect.expectedFps.den) /
                                 static_cast<double>(expect.expectedFps.num);
        if (std::abs(r.durationSec - expectDur) > expect.durationToleranceSec) {
            r.errors.push_back("duration mismatch: got " + std::to_string(r.durationSec) +
                               "s expected " + std::to_string(expectDur) + "s");
        }
    }
    if (expect.expectAudio && expect.expectedSampleRate > 0 && r.sampleRate > 0 &&
        r.sampleRate != expect.expectedSampleRate) {
        r.errors.push_back("sampleRate mismatch: got " + std::to_string(r.sampleRate) +
                           " expected " + std::to_string(expect.expectedSampleRate));
    }

    r.ok = r.errors.empty();
    return r;
}

nlohmann::json buildDeliveryManifest(const std::filesystem::path& projectDir,
                                     const Sequence& seq,
                                     const std::vector<project::AssetVersionRecord>& assets,
                                     const DeliveryCheckResult& check,
                                     const std::vector<std::string>& extraUnverified) {
    nlohmann::json deps = nlohmann::json::array();
    std::error_code ec;
    const auto projCanon = std::filesystem::weakly_canonical(projectDir, ec);
    bool hasExternal = false;
    for (const auto& a : assets) {
        std::filesystem::path p;
        if (a.relativePath && !a.relativePath->empty()) p = projectDir / pathFromUtf8(*a.relativePath);
        else if (a.originalPath && !a.originalPath->empty()) p = pathFromUtf8(*a.originalPath);
        const auto canon = std::filesystem::weakly_canonical(p, ec);
        const bool exists = !p.empty() && std::filesystem::exists(p, ec);
        const bool insideProject = !projCanon.empty() && !canon.empty() &&
            pathToUtf8(canon).rfind(pathToUtf8(projCanon), 0) == 0;
        if (!insideProject) hasExternal = true;
        deps.push_back({
            {"assetVersionId", a.assetVersionId},
            {"alias", a.alias},
            {"path", pathToUtf8(p)},
            {"exists", exists},
            {"locality", insideProject ? "project_local" : "external"},
            {"sha256", a.sha256.value_or("")}
        });
    }
    nlohmann::json unverified = nlohmann::json::array();
    for (const auto& u : check.unverifiedItems) unverified.push_back(u);
    for (const auto& u : extraUnverified) unverified.push_back(u);

    return {
        {"projectDir", pathToUtf8(projectDir)},
        {"sequenceId", seq.sequenceId},
        {"revision", seq.revision},
        {"captionCount", seq.captions.size()},
        {"hasExternalDependencies", hasExternal},
        {"dependencies", deps},
        {"delivery", toJson(check)},
        {"unverifiedItems", unverified}
    };
}

nlohmann::json toJson(const DeliveryCheckResult& r) {
    return {
        {"ok", r.ok},
        {"path", r.path},
        {"fileSize", r.fileSize},
        {"sha256", r.sha256},
        {"width", r.width},
        {"height", r.height},
        {"fps", {{"num", r.fps.num}, {"den", r.fps.den}}},
        {"durationSec", r.durationSec},
        {"videoStreams", r.videoStreams},
        {"audioStreams", r.audioStreams},
        {"sampleRate", r.sampleRate},
        {"channels", r.channels},
        {"decodedCheckFrames", r.decodedCheckFrames},
        {"firstFrameDecoded", r.firstFrameDecoded},
        {"midFrameDecoded", r.midFrameDecoded},
        {"lastFrameDecoded", r.lastFrameDecoded},
        {"audioDecoded", r.audioDecoded},
        {"audioPeakDb", r.audioPeakDb},
        {"audioRmsDb", r.audioRmsDb},
        {"errors", r.errors},
        {"unverifiedItems", r.unverifiedItems}
    };
}

} // namespace montaduo::application
