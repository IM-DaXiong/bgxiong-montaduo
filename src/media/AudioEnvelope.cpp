#include "AudioEnvelope.h"
#include "common/PathUtf8.h"
#include "domain/IntMath.h"
#include <memory>
#include <algorithm>
#include <mutex>
#include <cstring>
#include <deque>
#include <cstdio>
#include <limits>
#ifdef _WIN32
#include <random>
#endif
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
}

namespace manduo::media {
namespace {
template<class T> T sample(const uint8_t* p) {T value;std::memcpy(&value,p,sizeof(T));return value;}

template<class Emit> bool decode(const std::filesystem::path& file,Emit emit,int* streamIndex=nullptr) {
    AVFormatContext* raw=nullptr;
    AVDictionary* options=nullptr;
    av_dict_set(&options,"protocol_whitelist","file",0);
    int rc=avformat_open_input(&raw,pathToUtf8(file).c_str(),nullptr,&options);
    av_dict_free(&options);
    if (rc<0) return false;
    auto close=[](AVFormatContext* c){avformat_close_input(&c);};
    std::unique_ptr<AVFormatContext,decltype(close)> context(raw,close);
    if (avformat_find_stream_info(raw,nullptr)<0) return false;
    const AVCodec* codec=nullptr;
    int stream=av_find_best_stream(raw,AVMEDIA_TYPE_AUDIO,-1,-1,&codec,0);
    if (stream<0 || !codec) return false;
    if (streamIndex) *streamIndex=stream;
    auto release=[](AVCodecContext* c){avcodec_free_context(&c);};
    std::unique_ptr<AVCodecContext,decltype(release)> decoder(avcodec_alloc_context3(codec),release);
    if (!decoder || avcodec_parameters_to_context(decoder.get(),raw->streams[stream]->codecpar)<0) return false;
    const auto* audio=raw->streams[stream];
    decoder->pkt_timebase=audio->time_base;
    decoder->thread_count=2;
    if (avcodec_open2(decoder.get(),codec,nullptr)<0) return false;
    auto drop=[](AVPacket* p){av_packet_free(&p);};
    auto freeFrame=[](AVFrame* f){av_frame_free(&f);};
    std::unique_ptr<AVPacket,decltype(drop)> packet(av_packet_alloc(),drop);
    std::unique_ptr<AVFrame,decltype(freeFrame)> frame(av_frame_alloc(),freeFrame);
    if (!packet || !frame) return false;
    // Anchor to stream time, including any intentional gaps between packets.
    int64_t cursor=0, origin=audio->start_time;
    auto receive=[&](AVPacket* input) {
        if (avcodec_send_packet(decoder.get(),input)<0) return false;
        for (;;) {
            const int rcFrame=avcodec_receive_frame(decoder.get(),frame.get());
            if (rcFrame==AVERROR(EAGAIN) || rcFrame==AVERROR_EOF) return true;
            if (rcFrame<0) return false;
            const int channels=frame->ch_layout.nb_channels;
            auto fmt=static_cast<AVSampleFormat>(frame->format);
            const bool planar=av_sample_fmt_is_planar(fmt);
            const int stride=av_get_bytes_per_sample(fmt);
            const auto packed=av_get_packed_sample_fmt(fmt);
            if (stride<=0 || channels<=0 || channels>32 || frame->sample_rate<=0) return false;
            const int rate=frame->sample_rate;
            const auto pts=frame->best_effort_timestamp;
            int skip=0;
            if (pts!=AV_NOPTS_VALUE) {
                const AVRational samples{1,rate};
                if (origin==AV_NOPTS_VALUE) origin=pts-av_rescale_q(cursor,samples,audio->time_base);
                const auto target=av_rescale_q(av_sat_sub64(pts,origin),audio->time_base,samples);
                // Millisecond timestamps can jitter by nearly a tick. Do not
                // manufacture tiny holes or drop PCM for rounding noise.
                const auto tolerance=std::max<int64_t>(0,av_rescale_q_rnd(1,audio->time_base,samples,AV_ROUND_UP)-1);
                const auto delta=av_sat_sub64(target,cursor);
                if (delta>tolerance) {
                    if (delta>int64_t(rate)*600) return false;
                    for (;cursor<target;++cursor) for(int c=0;c<channels;++c)
                        if (!emit(0.f,rate,channels,c)) return false;
                } else if (delta < -tolerance) {
                    skip=delta<=-frame->nb_samples ? frame->nb_samples : int(-delta);
                }
            }
            cursor+=frame->nb_samples-skip;
            for(int i=skip;i<frame->nb_samples;++i) for(int c=0;c<channels;++c) {
                const uint8_t* ptr=frame->extended_data[planar?c:0]+stride*(planar?i:i*channels+c);
                double value{};
                switch(packed) {
                case AV_SAMPLE_FMT_U8: value=(int(*ptr)-128)/128.;break;
                case AV_SAMPLE_FMT_S16: value=sample<int16_t>(ptr)/32768.;break;
                case AV_SAMPLE_FMT_S32: value=sample<int32_t>(ptr)/2147483648.;break;
                case AV_SAMPLE_FMT_S64: value=sample<int64_t>(ptr)/9223372036854775808.;break;
                case AV_SAMPLE_FMT_FLT: value=sample<float>(ptr);break;
                case AV_SAMPLE_FMT_DBL: value=sample<double>(ptr);break;
                default: return false;
                }
                if (!std::isfinite(value) || !emit(float(std::clamp(value,-1.,1.)),frame->sample_rate,channels,c)) return false;
            }
            av_frame_unref(frame.get());
        }
    };
    while ((rc=av_read_frame(raw,packet.get()))>=0) {
        if (packet->stream_index==stream && !receive(packet.get())) return false;
        av_packet_unref(packet.get());
    }
    return rc==AVERROR_EOF && receive(nullptr);
}

// Only the non-aligned ends of each pixel need PCM. Spill long clips to
// private scratch storage, closed and deleted when their summary leaves the LRU.
std::FILE* scratchFile() {
#ifdef _WIN32
    // MSVC tmpfile uses the drive root, which is often read-only.
    std::error_code error;
    const auto dir=std::filesystem::temp_directory_path(error);
    if (error) return nullptr;
    std::random_device random;
    const auto path=dir/("md-wave-"+std::to_string(random())+".tmp");
    std::FILE* result=nullptr;
    if (_wfopen_s(&result,path.c_str(),L"w+bxD")!=0) return nullptr;
    return result;
#else
    return std::tmpfile();
#endif
}

struct Summary {
    std::string key;
    int rate{}, channels{};
    int64_t frames{}, block=256;
    std::vector<std::vector<Envelope>> levels;
    std::vector<float> pcm;
    std::unique_ptr<std::FILE,decltype(&std::fclose)> file{nullptr,std::fclose};
    int64_t pageStart=-1;
    bool streaming=false;
    static constexpr size_t resident=2*1024*1024, page=8192;
    static constexpr int64_t diskLimit=1024LL*1024*1024;

    void discardPcm() {
        file.reset();
        std::vector<float>().swap(pcm);
        streaming=true;
    }
    void flush() {
        if (!file) file.reset(scratchFile());
        if (!file || std::fwrite(pcm.data(),sizeof(float),pcm.size(),file.get())!=pcm.size()) {
            discardPcm();
            return;
        }
        pcm.clear();
        if (pcm.capacity()>page) std::vector<float>().swap(pcm);
    }
    static std::vector<Envelope> coarsen(const std::vector<Envelope>& bins,int n) {
        std::vector<Envelope> next((bins.size()/n+1)/2*n);
        for (size_t i=0;i<bins.size();++i) next[(i/n/2)*n+i%n].merge(bins[i]);
        return next;
    }
    bool append(float v,int hz,int n,int channel) {
        if (!rate) { rate=hz; channels=n; levels.resize(1); }
        if (rate!=hz || n!=channels) return false;
        if (!streaming) {
            if (frames*n+channel>=diskLimit/int64_t(sizeof(float))) discardPcm();
            else {
                pcm.push_back(v);
                if (pcm.size()==(file?page:resident)) flush();
            }
        }
        auto& bins=levels.front();
        if (frames%block==0 && !channel) {
            // Increase the base span before another allocation. Only merge
            // complete pairs, never include future samples in a partial bin.
            if (bins.size()>=131072 && (bins.size()/n)%2==0) {
                bins=coarsen(bins,n);
                block*=2;
            }
            bins.resize(bins.size()+n);
        }
        (bins.end()-n+channel)->add(v);
        if (channel==n-1) ++frames;
        return true;
    }
    void finish() {
        if (file && !pcm.empty()) flush();
        if (file && std::fflush(file.get())!=0) discardPcm();
        while (levels.back().size()>size_t(channels))
            levels.push_back(coarsen(levels.back(),channels));
    }
    bool edge(Envelope& output,int64_t first,int64_t last) {
        if (!file) {
            for(auto i=first;i<last;++i) output.add(pcm[i]);
            return true;
        }
        while (first<last) {
            if (pageStart<0 || first<pageStart || first>=pageStart+int64_t(pcm.size())) {
                pageStart=first;
                pcm.resize(size_t(std::min<int64_t>(page,frames*channels-first)));
                if (std::fseek(file.get(),long(first*sizeof(float)),SEEK_SET)!=0 ||
                    std::fread(pcm.data(),sizeof(float),pcm.size(),file.get())!=pcm.size()) return false;
            }
            const auto stop=std::min(last,pageStart+int64_t(pcm.size()));
            for (;first<stop;++first) output.add(pcm[first-pageStart]);
        }
        return true;
    }
    bool range(Envelope& output,int64_t start,int64_t end) {
        while(start<end) {
            if (start%block || end-start<block) {
                const auto stop=std::min(end,start+block-start%block);
                if (!edge(output,start*channels,stop*channels)) return false;
                start=stop;
                continue;
            }
            int level=0;
            int64_t step=block;
            while (level+1<int(levels.size()) && start%(2*step)==0 && 2*step<=end-start) {
                step*=2;++level;
            }
            for(int i=0;i<channels;++i) output.merge(levels[level][start/step*channels+i]);
            start+=step;
        }
        return true;
    }
};
}

std::vector<float> alignmentEnvelope(const std::filesystem::path& path, int windowMs,
                                     const std::atomic_bool* cancel, int* audioStream) {
    // Store window moments, not a second copy of long recordings. Subtract the
    // global DC component before measuring each RMS as the reference does.
    struct Window { double sum{}, squares{}; int64_t count{}; };
    std::vector<Window> blocks;
    const int64_t width = int64_t(windowMs) * 16;
    if (width < 1) throw std::invalid_argument("invalid alignment window");
    int64_t samples = 0;
    double sum = 0;
    int rate = 0;
    auto release=[](SwrContext* s){ swr_free(&s); };
    std::unique_ptr<SwrContext, decltype(release)> swr(nullptr, release);
    std::vector<float> input;
    auto convert=[&](bool flush) {
        int16_t out[4096];
        do {
            auto* dest = reinterpret_cast<uint8_t*>(out);
            const auto* src = reinterpret_cast<const uint8_t*>(input.data());
            const int count = swr_convert(swr.get(), &dest, 4096, flush ? nullptr : &src, int(input.size()));
            if (count < 0) return false;
            for (int i=0; i<count; ++i) {
                if (samples % width == 0) blocks.emplace_back();
                const double v = out[i] / 32768.;
                auto& b = blocks.back();
                b.sum += v;
                b.squares += v*v;
                ++b.count;
                sum += v;
                ++samples;
            }
            if (count == 0) break;
        } while (flush);
        input.clear();
        return true;
    };
    double mono = 0;
    const bool decoded = decode(path, [&](float value, int hz, int channels, int index) {
        if (!rate) {
            rate = hz;
            AVChannelLayout layout = AV_CHANNEL_LAYOUT_MONO;
            SwrContext* raw = nullptr;
            int rc = swr_alloc_set_opts2(&raw, &layout, AV_SAMPLE_FMT_S16, 16000,
                                          &layout, AV_SAMPLE_FMT_FLT, rate, 0, nullptr);
            swr.reset(raw);
            if (rc < 0 || !raw || swr_init(raw) < 0) return false;
        }
        if (rate != hz) return false;
        mono += value;
        if (index + 1 == channels) {
            input.push_back(float(mono / channels));
            mono = 0;
            if (input.size() >= 2048) return !(cancel && cancel->load()) && convert(false);
        }
        return true;
    }, audioStream);
    if (!decoded || !swr || (!input.empty() && !convert(false)) || !convert(true) || blocks.size() < 8) return {};
    const double mean = sum / samples;
    std::vector<float> result;
    result.reserve(blocks.size());
    double average = 0, energy = 0;
    for (const auto& b : blocks) {
        double rms = std::sqrt(std::max(0., (b.squares - 2*mean*b.sum)/b.count + mean*mean));
        result.push_back(float(rms));
        average += rms;
    }
    average /= blocks.size();
    for (auto& v : result) { v -= float(average); energy += v*v; }
    const double deviation = std::sqrt(energy / blocks.size());
    if (deviation <= 1e-6) return {};
    for (auto& v : result) v /= float(deviation);
    return result;
}

std::vector<Envelope> audioEnvelope(const std::filesystem::path& path,const std::string& identity,
                                    int width,SourceTime start,SourceTime end) try {
    if (width<=0 || width>16384) return {};
    static std::mutex mutex;
    static std::deque<Summary> cache;
    std::lock_guard guard(mutex);
    auto found=std::find_if(cache.begin(),cache.end(),[&](const auto& data){return data.key==identity;});
    if (found==cache.end()) {
        Summary next;next.key=identity;
        if (!decode(path,[&](float v,int rate,int channels,int c){return next.append(v,rate,channels,c);}) || !next.frames) return {};
        next.finish();
        if (cache.size()>=3) cache.pop_back();
        cache.push_front(std::move(next));
    } else std::rotate(cache.begin(),found,std::next(found));
    auto& data=cache.front();
    auto sampleAt=[&](SourceTime value) {
        if (value.timeBase.den<=0 || value.timeBase.num<=0 || value.timeBase.num>INT64_MAX/data.rate)
            throw std::invalid_argument("invalid waveform time base");
        return std::clamp<int64_t>(mulDivRound(value.pts,value.timeBase.num*data.rate,value.timeBase.den),0,data.frames);
    };
    const int64_t a=sampleAt(start),b=end.pts>0?sampleAt(end):data.frames;
    if (a>=b) return {};
    std::vector<Envelope> result(width);
    auto boundary=[&](int x){return a+(b-a)*x/width;};
    if (!data.streaming) {
        for(int x=0;x<width;++x) {
            if (!data.range(result[x],boundary(x),std::max(boundary(x)+1,boundary(x+1)))) {
                data.discardPcm();
                break;
            }
        }
        if (!data.streaming) return result;
        result.assign(width,{});
    }
    // Disk full or scratch limit reached. Keep editing available with an
    // exact, constant-memory pass, including repeated pixels at high zoom.
    int64_t pos=0;
    int x=0;
    if (!decode(path,[&](float v,int rate,int n,int channel){
        if(rate!=data.rate || n!=data.channels) return false;
        if(pos>=a && pos<b) {
            while(x+1<width && boundary(x+1)<=pos) ++x;
            result[x].add(v);
        }
        if(channel==n-1) ++pos;
        return true;
    }) || pos!=data.frames) return {};
    for (int i=width-2;i>=0;--i)
        if (boundary(i)==boundary(i+1)) result[i]=result[i+1];
    return result;
} catch (const std::exception&) {
    return {};
}
}
