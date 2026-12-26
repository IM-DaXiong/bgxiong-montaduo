#include "MediaProbe.h"
#include "common/PathUtf8.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libavutil/timecode.h>
}

namespace manduo::media {
std::vector<int64_t> presentationTimes(const std::filesystem::path& file, const SourceInfo& info) {
    if (!info.variable || info.duration<=0) return {};
    AVFormatContext* raw=nullptr;
    AVDictionary* options=nullptr;
    av_dict_set(&options,"protocol_whitelist","file",0);
    int rc=avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&options);
    av_dict_free(&options);
    if (rc<0) return {};
    auto close=[](AVFormatContext* c){avformat_close_input(&c);};
    std::unique_ptr<AVFormatContext,decltype(close)> context(raw,close);
    if (avformat_find_stream_info(raw,nullptr)<0) return {};
    const AVCodec* codec=nullptr;
    int stream=av_find_best_stream(raw,AVMEDIA_TYPE_VIDEO,-1,-1,&codec,0);
    if (stream<0 || !codec) return {};
    auto release=[](AVCodecContext* c){avcodec_free_context(&c);};
    std::unique_ptr<AVCodecContext,decltype(release)> decoder(avcodec_alloc_context3(codec),release);
    if (!decoder || avcodec_parameters_to_context(decoder.get(),raw->streams[stream]->codecpar)<0) return {};
    decoder->thread_count=2;
    if (avcodec_open2(decoder.get(),codec,nullptr)<0) return {};
    auto drop=[](AVPacket* p){av_packet_free(&p);};
    auto freeFrame=[](AVFrame* f){av_frame_free(&f);};
    std::unique_ptr<AVPacket,decltype(drop)> packet(av_packet_alloc(),drop);
    std::unique_ptr<AVFrame,decltype(freeFrame)> frame(av_frame_alloc(),freeFrame);
    if (!packet || !frame) return {};
    std::vector<int64_t> result;
    auto receive=[&](AVPacket* input){
        if (avcodec_send_packet(decoder.get(),input)<0) return false;
        for (;;) {
            int r=avcodec_receive_frame(decoder.get(),frame.get());
            if (r==AVERROR(EAGAIN) || r==AVERROR_EOF) return true;
            if (r<0 || frame->best_effort_timestamp==AV_NOPTS_VALUE) return false;
            const auto pts=frame->best_effort_timestamp-info.start;
            av_frame_unref(frame.get());
            if (pts<0) continue;
            if (pts>=info.duration || (!result.empty() && pts<=result.back())) return false;
            result.push_back(pts);
        }
    };
    while ((rc=av_read_frame(raw,packet.get()))>=0) {
        if (packet->stream_index==stream && !receive(packet.get())) return {};
        av_packet_unref(packet.get());
    }
    if (rc!=AVERROR_EOF || !receive(nullptr) || result.empty() || result.front()!=0) return {};
    result.push_back(info.duration);
    return result;
}
SourceInfo probeLocal(const std::filesystem::path& file, Rational projectRate) {
    SourceInfo out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file,ec)) return out;
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options,"protocol_whitelist","file",0);
    const int rc = avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&options);
    av_dict_free(&options);
    if (rc<0) return out;
    auto close = [](AVFormatContext* ctx){ avformat_close_input(&ctx); };
    std::unique_ptr<AVFormatContext,decltype(close)> context(raw,close);
    if (avformat_find_stream_info(raw,nullptr)<0) return out;
    const int a = av_find_best_stream(raw,AVMEDIA_TYPE_AUDIO,-1,-1,nullptr,0);
    const int v = av_find_best_stream(raw,AVMEDIA_TYPE_VIDEO,-1,-1,nullptr,0);
    out.audio = a>=0;
    out.video = v>=0 && !(raw->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC);
    if (!out.video && !out.audio) return out;
    if (out.audio) {
        const auto* codec = raw->streams[a]->codecpar;
        out.sampleRate = codec->sample_rate;
        out.channels = codec->ch_layout.nb_channels;
    }
    auto* stream = raw->streams[out.video ? v : a];
    out.streamIndex = stream->index;
    out.streamBitRate = stream->codecpar->bit_rate;
    out.fps = projectRate;
    if (out.video) {
        const auto* codec = stream->codecpar;
        out.width = codec->width;
        out.height = codec->height;
        auto sar = av_guess_sample_aspect_ratio(raw,stream,nullptr);
        if (sar.num>0 && sar.den>0) out.pixelAspect = Rational::reduced(sar.num,sar.den);
        if (auto* sd = av_packet_side_data_get(codec->coded_side_data,codec->nb_coded_side_data,AV_PKT_DATA_DISPLAYMATRIX);
            sd && sd->size >= sizeof(int32_t)*9) {
            double angle = av_display_rotation_get(reinterpret_cast<const int32_t*>(sd->data));
            if (std::isfinite(angle)) out.rotation = int(std::round(angle));
        }
        const std::string_view format = raw->iformat->name;
        out.still = !out.audio && (format=="png_pipe" || format=="jpeg_pipe" || format=="webp_pipe" ||
                                    format=="bmp_pipe" || format=="image2");
        if (out.still) {
            out.video=false;
            out.frames=std::max(1,int(std::round(projectRate.toDouble()*3)));
            return out;
        }
        AVRational rate = av_guess_frame_rate(raw,stream,nullptr);
        const auto average = stream->avg_frame_rate;
        if (average.num>0 && average.den>0) out.measuredFps=av_q2d(average);
        else if (rate.num>0 && rate.den>0) out.measuredFps=av_q2d(rate);
        if (rate.num>0 && rate.den>0 && av_q2d(rate)>=1 && av_q2d(rate)<=240) {
            out.fps=Rational::reduced(rate.num,rate.den);
            out.sourceRateKnown=true;
        }
        // A valid zero timecode differs from an absent tag. Never synthesize one from stream PTS.
        auto readTags = [&](const AVDictionary* tags,const std::string& origin) {
            if (const auto* tag=av_dict_get(tags,"timecode",nullptr,0);tag && tag->value && *tag->value) {
                if (!out.timecode.empty() && out.timecode!=tag->value) out.timecodeConflict=true;
                if (out.timecode.empty()) {
                    out.timecode=tag->value;
                    out.timecodeSource=origin;
                }
            }
            for (const char* key : {"reel_name","reel","com.apple.quicktime.reel"}) {
                if (auto* tag=av_dict_get(tags,key,nullptr,0);tag && tag->value && *tag->value) {
                    if (!out.reel.empty() && out.reel!=tag->value) out.reelConflict=true;
                    if (out.reel.empty()) out.reel=tag->value;
                }
            }
        };
        readTags(stream->metadata,"video");
        readTags(raw->metadata,"container");
        for (unsigned i=0;i<raw->nb_streams;++i) {
            const auto* st=raw->streams[i];
            if (st!=stream && (st->codecpar->codec_type==AVMEDIA_TYPE_DATA ||
                               st->codecpar->codec_type==AVMEDIA_TYPE_VIDEO))
                readTags(st->metadata,"stream-"+std::to_string(i));
        }
        if (!out.timecodeConflict && !out.timecode.empty() && out.sourceRateKnown) {
            AVTimecode tc{};
            char canonical[AV_TIMECODE_STR_SIZE]{};
            if (av_timecode_init_from_string(&tc,rate,out.timecode.c_str(),nullptr)>=0 &&
                out.timecode==av_timecode_make_string(&tc,canonical,0)) out.timecodeFrame=tc.start;
        }
        out.variable = stream->avg_frame_rate.num>0 && stream->r_frame_rate.num>0 &&
                       av_cmp_q(stream->avg_frame_rate,stream->r_frame_rate)!=0;
    }
    out.start = stream->start_time==AV_NOPTS_VALUE ? 0 : stream->start_time;
    out.timeBase=Rational::reduced(stream->time_base.num,stream->time_base.den);
    out.duration = stream->duration;
    if (out.duration<=0 && raw->duration>0)
        out.duration=av_rescale_q(raw->duration,AV_TIME_BASE_Q,stream->time_base);
    if (out.duration>0) {
        const auto n = av_rescale_q_rnd(out.duration,stream->time_base,
            AVRational{int(out.fps.den),int(out.fps.num)},AV_ROUND_UP);
        if (n>0 && n<=INT_MAX) out.frames=int(n);
    } else out.duration=0;
    return out;
}

std::vector<AudioStreamInfo> probeAudioStreams(const std::filesystem::path& file) {
    std::vector<AudioStreamInfo> out;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return out;
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    const int rc = avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options);
    av_dict_free(&options);
    if (rc < 0) return out;
    auto close = [](AVFormatContext* ctx) { avformat_close_input(&ctx); };
    std::unique_ptr<AVFormatContext, decltype(close)> context(raw, close);
    if (avformat_find_stream_info(raw, nullptr) < 0) return out;
    int ord = 0;
    for (unsigned i = 0; i < raw->nb_streams; ++i) {
        const auto* st = raw->streams[i];
        if (!st || !st->codecpar || st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        AudioStreamInfo info;
        info.ordinal = ord++;
        info.streamIndex = static_cast<int>(i);
        info.sampleRate = st->codecpar->sample_rate;
        info.channels = st->codecpar->ch_layout.nb_channels;
        if (const auto* desc = avcodec_descriptor_get(st->codecpar->codec_id); desc && desc->name)
            info.codec = desc->name;
        if (const auto* lang = av_dict_get(st->metadata, "language", nullptr, 0); lang && lang->value)
            info.language = lang->value;
        out.push_back(std::move(info));
    }
    return out;
}
}
