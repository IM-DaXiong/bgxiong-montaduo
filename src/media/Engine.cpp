#include "Engine.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}
#include "domain/SpeedMap.h"
#include <mutex>
#include "common/PathUtf8.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#endif

#include <atomic>
#include <memory>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <fstream>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sstream>
#include <vector>
#include <thread>
#include <condition_variable>
#include <deque>
#include <cstdarg>
#include <cstring>
#include <limits>
#include <mutex>

#ifdef _WIN32
#include <stdlib.h>
#endif

#if defined(__has_include)
#if __has_include(<mlt-7/framework/mlt.h>)
#include <mlt-7/framework/mlt.h>
#elif __has_include(<framework/mlt.h>)
#include <framework/mlt.h>
#else
#error "MLT headers not found"
#endif
#else
#include <framework/mlt.h>
#endif

#ifdef MANDUO_STILL_IMAGE
#include <QImageReader>
#include "ProxyFrame.h"
#include <QGuiApplication>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPainter>
#endif

namespace manduo::media {
namespace {
// The bundled avformat consumer packs the final planar AAC samples with
// a short stride but submits 1024 samples to the encoder. Complete that
// block in interleaved form before the consumer separates channels.
int padAacTail(mlt_frame frame,void** buffer,mlt_audio_format* fmt,int* rate,int* channels,int* samples) {
    auto filter=static_cast<mlt_filter>(mlt_frame_pop_audio(frame));
    auto props=MLT_FILTER_PROPERTIES(filter);
    const auto rc=mlt_frame_get_audio(frame,buffer,fmt,rate,channels,samples);
    if (rc || !*buffer || *samples<=0) return rc;
    const auto left=mlt_properties_get_int(props,"remaining");
    mlt_properties_set_int(props,"remaining",left-1);
    const int residual=(mlt_properties_get_int(props,"residual")+*samples)%1024;
    mlt_properties_set_int(props,"residual",residual);
    if (left!=1 || !residual) return rc;
    const int n=*samples+1024-residual;
    const int stride=mlt_audio_format_size(*fmt,1,1);
    if (stride<=0 || *channels<1 || *channels>64) return 1;
    const int bytes=n * stride * (*channels);
    auto* padded=static_cast<unsigned char*>(mlt_pool_alloc(bytes));
    if (!padded) return 1;
    std::memset(padded,0,bytes);
    if (*fmt==mlt_audio_float || *fmt==mlt_audio_s32) {
        for (int c=0;c<*channels;++c)
            std::memcpy(padded+c*n*stride,static_cast<unsigned char*>(*buffer)+c * (*samples) * stride, (*samples) * stride);
    } else std::memcpy(padded,*buffer,(*samples) * stride * (*channels));
    *buffer=padded;
    *samples=n;
    return mlt_frame_set_audio(frame,padded,*fmt,bytes,mlt_pool_release);
}

// Apply the envelope to the decoded samples. No optional MLT volume plugin required.
int envelopeAudio(mlt_frame frame, void** buffer, mlt_audio_format* fmt, int* rate, int* channels, int* samples) {
    auto filter = static_cast<mlt_filter>(mlt_frame_pop_audio(frame));
    auto props = MLT_FILTER_PROPERTIES(filter);
    const double offset = mlt_filter_get_position(filter, frame) - mlt_properties_get_double(props, "start");
    *fmt = mlt_audio_f32le;
    const int rc = mlt_frame_get_audio(frame, buffer, fmt, rate, channels, samples);
    if (rc || !*buffer || *samples <= 0) return rc;
    const double gain = mlt_properties_get_double(props, "amplitude");
    const double pan=mlt_properties_get_double(props,"pan");
    const auto* curve=static_cast<const Transform*>(mlt_properties_get_data(props,"automation",nullptr));
    const auto* smap=static_cast<const SpeedMap*>(mlt_properties_get_data(props,"speedMap",nullptr));
    const double source=mlt_properties_get_double(props,"start");
    const double length = mlt_properties_get_double(props, "lengthFrames");
    const double fadeIn = mlt_properties_get_double(props, "attack");
    const double fadeOut = mlt_properties_get_double(props, "release");
    for (int i = 0; i < *samples; ++i) {
        const double x = offset + double(i) / *samples;
        const double srcPos = smap ? smap->sourceAtTimeline(x) : (source + x);
        const double automation=curve?std::pow(10.,motionAt(*curve,srcPos).gainDb/20.):1.;
        const double envelope = gain * automation * (fadeIn > 0 ? std::clamp(x / fadeIn, 0., 1.) : 1.)
                                  * (fadeOut > 0 ? std::clamp((length - x) / fadeOut, 0., 1.) : 1.);
        for (int c = 0; c < *channels; ++c) {
            const double level=envelope*(*channels<2?1.0:c==0?1-std::max(0.,pan):c==1?1+std::min(0.,pan):1.0);
            const int k = (*fmt == mlt_audio_float || *fmt == mlt_audio_s32) ? c * *samples + i : i * *channels + c;
            if (*fmt == mlt_audio_f32le || *fmt == mlt_audio_float)
                static_cast<float*>(*buffer)[k] *= static_cast<float>(level);
            else if (*fmt == mlt_audio_s16)
                static_cast<int16_t*>(*buffer)[k] = static_cast<int16_t>(std::clamp(static_cast<int16_t*>(*buffer)[k]*level,-32768.,32767.));
            else if (*fmt == mlt_audio_s32 || *fmt == mlt_audio_s32le)
                static_cast<int32_t*>(*buffer)[k] = static_cast<int32_t>(std::clamp(static_cast<int32_t*>(*buffer)[k]*level,-2147483648.,2147483647.));
            else return 1;
        }
    }
    return 0;
}

#ifdef MANDUO_STILL_IMAGE
struct VisualLayer {
    Transform t;
    double width,height,start,length,origin;
    std::optional<SpeedMap> speedMap;
};

int paintVisual(mlt_frame frame,uint8_t** data,mlt_image_format* format,int* w,int* h,int) {
    auto* filter=static_cast<mlt_filter>(mlt_frame_pop_service(frame));
    auto* layer=static_cast<const VisualLayer*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),"visual",nullptr));
    const auto& t=layer->t;
    const auto at=mlt_filter_get_position(filter,frame)-layer->start;
    const double srcPos = layer->speedMap ? layer->speedMap->sourceAtTimeline(at) : (layer->origin + at);
    const auto k=motionAt(t,srcPos);
    *format=mlt_image_rgba;
    if (mlt_frame_get_image(frame,data,format,w,h,1) || !*data || *format!=mlt_image_rgba) return 1;
    QImage output(*data,*w,*h,*w*4,QImage::Format_RGBA8888);
    QImage input=output.copy();
    if (input.isNull()) return 1;
    if (t.brightness || t.contrast!=1 || t.saturation!=1 || t.temperature) {
        for (int y=0;y<*h;++y) {
            auto* p=input.scanLine(y);
            for (int x=0;x<*w;++x,p+=4) {
                const double lum=.2126*p[0]+.7152*p[1]+.0722*p[2];
                for (int ch=0;ch<3;++ch) {
                    auto value=lum+(p[ch]-lum)*t.saturation;
                    value=(value-127.5)*t.contrast+127.5+t.brightness*255+(1-ch)*t.temperature*64;
                    p[ch]=uint8_t(std::clamp(value,0.,255.));
                }
            }
        }
    }
    output.fill(t.background.empty()?QColor(Qt::transparent):QColor(QString::fromStdString(t.background)));
    QPainter p(&output);
    if (!p.isActive()) return 1;
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const double fade=std::min(t.fadeIn?std::clamp(at/t.fadeIn,0.,1.):1.,
        t.fadeOut?std::clamp((layer->length-1-at)/t.fadeOut,0.,1.):1.);
    p.setOpacity(k.opacity*fade);
    QRectF rect(t.cropLeft*(*w),t.cropTop*(*h),(1-t.cropLeft-t.cropRight)*(*w),(1-t.cropTop-t.cropBottom)*(*h));
    if (rect.isEmpty()) return 1;
    const auto scale=k.scale*(t.fill?std::max(*w/rect.width(),*h/rect.height()):1.);
    const auto anchor=QPointF(*w*t.anchorX,*h*t.anchorY);
    p.translate(anchor+QPointF(k.x*(*w)/layer->width,k.y*(*h)/layer->height));
    p.rotate(k.rotationDeg);
    p.scale(t.mirror?-scale:scale,t.flip?-scale:scale);
    p.translate(-anchor);
    p.drawImage(rect,input,rect);
    p.end();
    return 0;
}

bool attachVisual(mlt_producer producer,const VisualLayer& layer) {
    auto* filter=mlt_filter_new();
    if (!filter) return false;
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter),"visual",new VisualLayer(layer),0,
        [](void* ptr){delete static_cast<VisualLayer*>(ptr);},nullptr);
    filter->process=[](mlt_filter f,mlt_frame frame) {
        mlt_frame_push_service(frame,f);
        mlt_frame_push_get_image(frame,paintVisual);
        return frame;
    };
    auto result=mlt_producer_attach(producer,filter);
    mlt_filter_close(filter);
    return result==0;
}

int paintCaptions(mlt_frame frame,uint8_t** data,mlt_image_format* format,int* w,int* h,int) {
    auto* filter=static_cast<mlt_filter>(mlt_frame_pop_service(frame));
    auto* list=static_cast<const std::vector<Cue>*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),"cues",nullptr));
    const auto pos=mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame),"md.caption_position");
    *format=mlt_image_rgba;
    if (mlt_frame_get_image(frame,data,format,w,h,1) || !*data || *format!=mlt_image_rgba) return 1;
    QImage image(*data,*w,*h,*w*4,QImage::Format_RGBA8888);
    QPainter painter(&image);
    if (!painter.isActive()) return 1;
    painter.setRenderHint(QPainter::TextAntialiasing);
    const double unit=std::min(*h/1080.,*w/608.);
    for (const auto& c:*list) {
        if (!c.visible || pos<c.begin || pos>=c.end) continue;
        QFont font;
        if (!c.font.empty()) {
            font.setFamily(QString::fromStdString(c.font));
        } else {
            static const QString kDefaultCaptionFont = []() -> QString {
                const QStringList preferred = {"Microsoft YaHei", "Microsoft YaHei UI", "PingFang SC", "Noto Sans CJK SC", "SimHei", "SimSun"};
                const QStringList avail = QFontDatabase::families();
                for (const auto& name : preferred) {
                    if (avail.contains(name, Qt::CaseInsensitive)) return name;
                }
#ifdef _WIN32
                const char* winFonts[] = {"C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msyhbd.ttc", "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/simsun.ttc"};
                for (const char* fp : winFonts) {
                    const int fid = QFontDatabase::addApplicationFont(QString::fromUtf8(fp));
                    if (fid >= 0) {
                        const auto fams = QFontDatabase::applicationFontFamilies(fid);
                        if (!fams.isEmpty()) return fams.first();
                    }
                }
#endif
                return {};
            }();
            if (!kDefaultCaptionFont.isEmpty()) font.setFamily(kDefaultCaptionFont);
        }
        font.setPixelSize(std::max(1,qRound(std::clamp(c.size,8,360)*unit)));
        font.setLetterSpacing(QFont::AbsoluteSpacing,std::clamp(c.spacing,0,60)*unit);
        font.setBold(c.title);
        painter.setFont(font);
        const auto text=QString::fromStdString(c.text);
        const int flags=Qt::AlignHCenter | Qt::AlignTop | Qt::TextWrapAnywhere;
        QRectF bounds=painter.boundingRect(QRectF(0,0,*w*.88,*h),flags,text);
        bounds.moveCenter(QPointF(*w*.5,*h*c.y/100.));
        if (bounds.bottom()>*h*.96) bounds.moveBottom(*h*.96);
        if (bounds.top()<*h*.04) bounds.moveTop(*h*.04);
        if (c.background) painter.fillRect(bounds.adjusted(-10*unit,-4*unit,10*unit,4*unit),QColor(0,0,0,162));
        bounds.setLeft(0.06*(*w));
        bounds.setRight(0.94*(*w));
        painter.setPen(Qt::black);
        if (c.outline>0) {
            double r=std::clamp(c.outline,0,20)*unit;
            for (auto x:{-r,0.,r}) for (auto y:{-r,0.,r})
                if (x || y) painter.drawText(bounds.translated(x,y),flags,text);
        }
        painter.setPen(Qt::white);
        painter.drawText(bounds,flags,text);
    }
    return 0;
}

bool attachCaptions(mlt_producer producer,const std::vector<Cue>& cues) {
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return false;
    auto* filter=mlt_filter_new();
    if (!filter) return false;
    mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter),"cues",new std::vector<Cue>(cues),0,
        [](void* p){delete static_cast<std::vector<Cue>*>(p);},nullptr);
    filter->process=[](mlt_filter f,mlt_frame frame) {
        const auto pos=mlt_frame_get_position(frame);
        auto* list=static_cast<const std::vector<Cue>*>(mlt_properties_get_data(MLT_FILTER_PROPERTIES(f),"cues",nullptr));
        if (std::any_of(list->begin(),list->end(),[pos](const Cue& c){return c.visible && pos>=c.begin && pos<c.end;})) {
            mlt_properties_set_int64(MLT_FRAME_PROPERTIES(frame),"md.caption_position",pos);
            mlt_frame_push_service(frame,f);
            mlt_frame_push_get_image(frame,paintCaptions);
        }
        return frame;
    };
    const int result=mlt_producer_attach(producer,filter);
    mlt_filter_close(filter);
    return result==0;
}

// The packaged MLT modules have no qimage producer. Decode once, then hand
// each frame an independent buffer because downstream filters modify pixels.
QImage loadStill(const std::filesystem::path& path) {
    QImageReader reader(QString::fromStdString(manduo::pathToUtf8(path)));
    reader.setAutoTransform(true);
    if (reader.supportsAnimation() && reader.imageCount()!=1) return {};
    return reader.read();
}

QImage fitImage(const QImage& image,const QSize& size) {
    if (image.isNull()) return {};
    QImage frame(size,QImage::Format_RGBA8888);
    if (frame.isNull()) return {};
    frame.fill(Qt::transparent);
    QPainter painter(&frame);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    QRect rect(QPoint(),image.size().scaled(frame.size(),Qt::KeepAspectRatio));
    rect.moveCenter(frame.rect().center());
    painter.drawImage(rect,image);
    painter.end();
    return frame;
}

struct PictureSource {
    QImage still;
    QSize size;
    Rational tick;
    std::optional<ProgramProxy> proxy;
};

mlt_producer pictureProducer(mlt_profile profile,const std::filesystem::path& path,
                             const std::optional<ProgramProxy>& proxy) {
    auto source=std::make_unique<PictureSource>();
    source->size={profile->width,profile->height};
    source->tick={profile->frame_rate_den,profile->frame_rate_num};
    source->proxy=proxy;
    if (!proxy) {
        source->still=fitImage(loadStill(path),source->size);
        if (source->still.isNull()) return nullptr;
    }
    auto* producer=mlt_producer_new(profile);
    if (!producer) return nullptr;
    mlt_properties_set_data(MLT_PRODUCER_PROPERTIES(producer),"md_frame",source.release(),0,
        [](void* ptr){delete static_cast<PictureSource*>(ptr);},nullptr);
    producer->get_frame=[](mlt_producer self,mlt_frame_ptr out,int)->int {
        const auto* state=static_cast<const PictureSource*>(mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(self),"md_frame",nullptr));
        const QImage* img=&state->still;
        QImage decoded;
        if (const auto& proxy=state->proxy) {
            const auto position=mlt_producer_frame(self);
            const auto slot=std::clamp<int64_t>(ticksToProjectFrame(position,state->tick,proxy->rate),0,proxy->count-1);
            decoded=fitImage(proxyFrame(QString::fromStdString(pathToUtf8(proxy->file)),int(slot)),state->size);
            if (decoded.isNull()) return 1;
            if (qEnvironmentVariableIsSet("MANDUO_TRACE_PROXY"))
                std::fprintf(stderr,"[program-proxy] %.12s frame=%lld slot=%lld\n",proxy->sourceHash.c_str(),
                             static_cast<long long>(position),static_cast<long long>(slot));
            img=&decoded;
        }
        auto f=mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        if (!f) return 1;
        const int bytes=static_cast<int>(img->sizeInBytes());
        auto* pixels=static_cast<uint8_t*>(mlt_pool_alloc(bytes));
        if (!pixels) {mlt_frame_close(f);return 1;}
        std::memcpy(pixels,img->constBits(),bytes);
        auto props=MLT_FRAME_PROPERTIES(f);
        mlt_properties_set_int(props,"width",img->width());
        mlt_properties_set_int(props,"height",img->height());
        mlt_properties_set_int(props,"format",mlt_image_rgba);
        mlt_properties_set_int(props,"progressive",1);
        mlt_properties_set_int(props,"test_audio",1);
        mlt_frame_set_image(f,pixels,bytes,mlt_pool_release);
        mlt_frame_set_position(f,mlt_producer_position(self));
        *out=f;
        mlt_producer_prepare_next(self);
        return 0;
    };
    auto* filter=mlt_factory_filter(profile,"imageconvert",nullptr);
    if (filter) {mlt_producer_attach(producer,filter);mlt_filter_close(filter);}
    return producer;
}
#endif


struct SpeedWarpState {
    mlt_producer videoInner{nullptr};
    mlt_producer audioInner{nullptr};
    mlt_profile videoProfile{nullptr};
    SpeedMap map;
    int64_t duration{1};
    bool hasVideo{true};
    bool hasAudio{false};
    bool preservePitch{true};
    double fps{25.0};
    double videoFps{25.0};
    mlt_position videoMaxFrame{-1};
    int width{1920};
    int height{1080};
    double sar{1.0};
    std::mutex mu;
    mlt_position cachedVideoFrame{-1};
    std::vector<uint8_t> cachedRgba;
    int cachedW{0};
    int cachedH{0};
    int cachedReqW{0};
    int cachedReqH{0};
    struct AudioChunk {
        mlt_position srcFrame{-1};
        int rate{48000};
        int channels{2};
        int samples{0};
        std::vector<float> pcm;
    };
    std::vector<std::shared_ptr<AudioChunk>> audioCache;
    // WSOLA pitch-preserving overlap-add state (D1)
    int wsolaRate{0};
    int wsolaCh{0};
    int64_t wsolaNextPos{-1};
    int64_t wsolaRingStart{0};
    int64_t wsolaNextGrainOut{0};
    bool wsolaHasPrev{false};
    double wsolaPrevAnalysis{0.0};
    std::vector<float> wsolaRing;
    std::vector<float> wsolaHann;
    void resetWsola(int64_t startSample, int ch, int rate) {
        constexpr int kWin = 2048;
        wsolaRate = rate;
        wsolaCh = ch;
        wsolaRingStart = startSample;
        wsolaNextGrainOut = startSample;
        wsolaHasPrev = false;
        wsolaPrevAnalysis = 0.0;
        wsolaRing.clear();
        if (wsolaHann.size() != kWin) {
            wsolaHann.resize(kWin);
            for (int k = 0; k < kWin; ++k) {
                wsolaHann[k] = 0.5f * (1.0f - std::cos(2.0f * 3.14159265358979323846f * float(k) / float(kWin)));
            }
        }
    }
    ~SpeedWarpState() {
        if (videoInner && videoInner != audioInner) mlt_producer_close(videoInner);
        if (audioInner) mlt_producer_close(audioInner);
        if (videoProfile) mlt_profile_close(videoProfile);
    }
};

int speedWarpGetImage(mlt_frame frame, uint8_t** image, mlt_image_format* format, int* width, int* height, int) {
    auto* st = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "md_warp_st", nullptr));
    if (!st || !st->videoInner) return 1;
    const int64_t pos = mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame), "md_warp_pos");
    const double u = st->map.sourceAtTimeline(static_cast<double>(pos));
    const double uVideo = (st->fps > 0.0 && st->videoFps > 0.0) ? (u * (st->videoFps / st->fps)) : u;
    int64_t rawFrame = std::max<int64_t>(0, static_cast<int64_t>(std::llround(uVideo)));
    if (st->videoMaxFrame >= 0 && rawFrame > st->videoMaxFrame) rawFrame = st->videoMaxFrame;
    const auto srcFrame = static_cast<mlt_position>(rawFrame);
    const int reqW = (*width > 0) ? *width : st->width;
    const int reqH = (*height > 0) ? *height : st->height;

    std::lock_guard<std::mutex> lock(st->mu);
    if (srcFrame != st->cachedVideoFrame || st->cachedRgba.empty() || st->cachedReqW != reqW || st->cachedReqH != reqH) {
        mlt_producer_seek(st->videoInner, srcFrame);
        mlt_frame innerFrame = nullptr;
        if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(st->videoInner), &innerFrame, 0) == 0 && innerFrame) {
            mlt_image_format fmt = mlt_image_rgba;
            int iw = reqW;
            int ih = reqH;
            uint8_t* idata = nullptr;
            if (mlt_frame_get_image(innerFrame, &idata, &fmt, &iw, &ih, 0) == 0 && idata && fmt == mlt_image_rgba && iw > 0 && ih > 0) {
                const size_t bytes = static_cast<size_t>(iw) * static_cast<size_t>(ih) * 4;
                st->cachedRgba.assign(idata, idata + bytes);
                st->cachedW = iw;
                st->cachedH = ih;
                st->cachedReqW = reqW;
                st->cachedReqH = reqH;
                st->cachedVideoFrame = srcFrame;
            }
            mlt_frame_close(innerFrame);
        }
    }
    if (st->cachedRgba.empty() || st->cachedW <= 0 || st->cachedH <= 0) return 1;
    const int bytes = static_cast<int>(st->cachedRgba.size());
    auto* pixels = static_cast<uint8_t*>(mlt_pool_alloc(bytes));
    if (!pixels) return 1;
    std::memcpy(pixels, st->cachedRgba.data(), bytes);
    *image = pixels;
    *format = mlt_image_rgba;
    *width = st->cachedW;
    *height = st->cachedH;
    mlt_frame_set_image(frame, pixels, bytes, mlt_pool_release);
    return 0;
}

int speedWarpGetAudio(mlt_frame frame, void** buffer, mlt_audio_format* fmt, int* rate, int* channels, int* samples) {
    auto* st = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "md_warp_st", nullptr));
    if (!st || !st->audioInner) return 1;
    const int64_t pos = mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame), "md_warp_pos");
    const int outRate = (*rate > 0) ? *rate : 48000;
    const int outCh = (*channels > 0) ? *channels : 2;
    const int outSamples = (*samples > 0) ? *samples : std::max(1, static_cast<int>(std::llround(static_cast<double>(outRate) / st->fps)));
    const int outBytes = outSamples * outCh * static_cast<int>(sizeof(float));
    auto* outBuf = static_cast<float*>(mlt_pool_alloc(outBytes));
    if (!outBuf) return 1;
    std::memset(outBuf, 0, outBytes);

    if (st->hasAudio && outSamples > 0) {
        std::lock_guard<std::mutex> lock(st->mu);
        auto getChunk = [&](mlt_position sf) -> std::shared_ptr<SpeedWarpState::AudioChunk> {
            for (const auto& c : st->audioCache) {
                if (c->srcFrame == sf && c->rate == outRate) return c;
            }
            mlt_producer_seek(st->audioInner, sf);
            mlt_frame innerFrame = nullptr;
            auto chunk = std::make_shared<SpeedWarpState::AudioChunk>();
            chunk->srcFrame = sf;
            chunk->rate = outRate;
            chunk->channels = outCh;
            if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(st->audioInner), &innerFrame, 0) == 0 && innerFrame) {
                void* abuf = nullptr;
                mlt_audio_format afmt = mlt_audio_f32le;
                int arate = outRate;
                int ach = outCh;
                int asamp = std::max(1, static_cast<int>(std::llround(static_cast<double>(outRate) / st->fps)));
                if (mlt_frame_get_audio(innerFrame, &abuf, &afmt, &arate, &ach, &asamp) == 0 && abuf && asamp > 0 && ach > 0) {
                    chunk->rate = arate;
                    chunk->channels = ach;
                    chunk->samples = asamp;
                    chunk->pcm.resize(static_cast<size_t>(asamp) * static_cast<size_t>(ach));
                    if (afmt == mlt_audio_f32le) {
                        std::memcpy(chunk->pcm.data(), abuf, chunk->pcm.size() * sizeof(float));
                    } else if (afmt == mlt_audio_float) {
                        const auto* planar = static_cast<const float*>(abuf);
                        for (int s = 0; s < asamp; ++s)
                            for (int c = 0; c < ach; ++c)
                                chunk->pcm[static_cast<size_t>(s) * ach + c] = planar[c * asamp + s];
                    } else if (afmt == mlt_audio_s16) {
                        const auto* s16 = static_cast<const int16_t*>(abuf);
                        for (size_t k = 0; k < chunk->pcm.size(); ++k)
                            chunk->pcm[k] = static_cast<float>(s16[k]) / 32768.0f;
                    }
                }
                mlt_frame_close(innerFrame);
            }
            if (st->audioCache.size() >= 48) st->audioCache.erase(st->audioCache.begin());
            st->audioCache.push_back(chunk);
            return chunk;
        };

        const double samplesPerFrame = static_cast<double>(outRate) / std::max(1.0, st->fps);
        auto readSrcAtFrame = [&](double uFrame, float* dstCh) {
            const double u = std::max(0.0, uFrame);
            const auto sf = static_cast<mlt_position>(std::floor(u));
            const double frac = u - std::floor(u);
            auto ch0 = getChunk(sf);
            if (!ch0 || ch0->samples <= 0 || ch0->channels <= 0) {
                for (int c = 0; c < outCh; ++c) dstCh[c] = 0.0f;
                return;
            }
            const double posIn = frac * static_cast<double>(ch0->samples);
            const int idx0 = std::clamp(static_cast<int>(std::floor(posIn)), 0, ch0->samples - 1);
            const double alpha = posIn - static_cast<double>(idx0);
            auto ch1 = ch0;
            int idx1 = idx0 + 1;
            if (idx1 >= ch0->samples) {
                ch1 = getChunk(sf + 1);
                idx1 = 0;
            }
            for (int c = 0; c < outCh; ++c) {
                const int sc0 = std::min(c, ch0->channels - 1);
                const float v0 = ch0->pcm[static_cast<size_t>(idx0) * ch0->channels + sc0];
                float v1 = v0;
                if (ch1 && ch1->samples > 0 && ch1->channels > 0) {
                    const int sc1 = std::min(c, ch1->channels - 1);
                    v1 = ch1->pcm[static_cast<size_t>(idx1) * ch1->channels + sc1];
                }
                dstCh[c] = static_cast<float>(v0 + (v1 - v0) * alpha);
            }
        };
        auto readSrcMonoAtSample = [&](double srcSample) -> float {
            float tmp[8] = {};
            readSrcAtFrame(srcSample / samplesPerFrame, tmp);
            float sum = 0.0f;
            const int nch = std::min(outCh, 8);
            for (int c = 0; c < nch; ++c) sum += tmp[c];
            return nch > 0 ? sum / static_cast<float>(nch) : 0.0f;
        };

        if (!st->preservePitch) {
            float tmpCh[8] = {};
            for (int i = 0; i < outSamples; ++i) {
                const double t = static_cast<double>(pos) + static_cast<double>(i) / static_cast<double>(outSamples);
                if (st->map.isHoldAtTimeline(t)) continue;
                const double u = std::max(0.0, st->map.sourceAtTimeline(t));
                readSrcAtFrame(u, tmpCh);
                for (int c = 0; c < outCh; ++c) {
                    outBuf[static_cast<size_t>(i) * outCh + c] = tmpCh[std::min(c, 7)];
                }
            }
        } else {
            // Pure C++ WSOLA overlap-add pitch-preserving time-stretcher (D1)
            constexpr int kWin = 2048;
            constexpr int kHop = kWin / 2;
            constexpr int kSearch = 480;
            constexpr int kCorrLen = 512;
            const int64_t frameStartSample = static_cast<int64_t>(std::llround(static_cast<double>(pos) * samplesPerFrame));
            const int64_t frameEndSample = frameStartSample + outSamples;
            if (st->wsolaNextPos != pos || st->wsolaRate != outRate || st->wsolaCh != outCh ||
                frameStartSample < st->wsolaRingStart) {
                st->resetWsola(frameStartSample, outCh, outRate);
            }
            st->wsolaNextPos = pos + 1;

            std::vector<float> refMono(kCorrLen / 2);
            float tmpCh[8] = {};
            while (st->wsolaNextGrainOut < frameEndSample) {
                const int64_t gOut = st->wsolaNextGrainOut;
                const double tGrain = static_cast<double>(gOut) / samplesPerFrame;
                const double tMid = static_cast<double>(gOut + kHop) / samplesPerFrame;
                const int64_t neededEnd = gOut + kWin;
                const size_t neededSize = static_cast<size_t>(std::max<int64_t>(0, neededEnd - st->wsolaRingStart)) * static_cast<size_t>(outCh);
                if (st->wsolaRing.size() < neededSize) st->wsolaRing.resize(neededSize, 0.0f);

                if (st->map.isHoldAtTimeline(tGrain) && st->map.isHoldAtTimeline(tMid)) {
                    st->wsolaHasPrev = false;
                } else {
                    const double sTarget = st->map.sourceAtTimeline(tGrain) * samplesPerFrame;
                    const double spd = st->map.speedAtTimeline(tGrain);
                    double sAnalysis = sTarget;
                    if (st->wsolaHasPrev && std::abs(spd - 1.0) > 1e-4) {
                        const double sNat = st->wsolaPrevAnalysis + static_cast<double>(kHop);
                        double refEnergy = 1e-9;
                        for (int k = 0; k < kCorrLen / 2; ++k) {
                            const float rv = readSrcMonoAtSample(sNat + static_cast<double>(k * 2));
                            refMono[k] = rv;
                            refEnergy += static_cast<double>(rv) * static_cast<double>(rv);
                        }
                        int bestDelta = 0;
                        double bestScore = -1e30;
                        auto evalDelta = [&](int d) -> double {
                            const double cand = sTarget + static_cast<double>(d);
                            if (cand < 0.0) return -1e30;
                            double dot = 0.0, candE = 1e-9;
                            for (int k = 0; k < kCorrLen / 2; ++k) {
                                const float cv = readSrcMonoAtSample(cand + static_cast<double>(k * 2));
                                dot += static_cast<double>(refMono[k]) * static_cast<double>(cv);
                                candE += static_cast<double>(cv) * static_cast<double>(cv);
                            }
                            return dot / std::sqrt(refEnergy * candE);
                        };
                        for (int d = -kSearch; d <= kSearch; d += 4) {
                            const double sc = evalDelta(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        const int coarseBest = bestDelta;
                        for (int d = std::max(-kSearch, coarseBest - 3); d <= std::min(kSearch, coarseBest + 3); ++d) {
                            const double sc = evalDelta(d);
                            if (sc > bestScore) { bestScore = sc; bestDelta = d; }
                        }
                        sAnalysis = std::max(0.0, sTarget + static_cast<double>(bestDelta));
                    }
                    const size_t baseOff = static_cast<size_t>(gOut - st->wsolaRingStart);
                    const bool firstGrain = !st->wsolaHasPrev;
                    for (int k = 0; k < kWin; ++k) {
                        const double tSample = static_cast<double>(gOut + k) / samplesPerFrame;
                        if (st->map.isHoldAtTimeline(tSample)) continue;
                        const float w = (firstGrain && k < kHop) ? 1.0f : st->wsolaHann[k];
                        readSrcAtFrame((sAnalysis + static_cast<double>(k)) / samplesPerFrame, tmpCh);
                        const size_t dst = (baseOff + static_cast<size_t>(k)) * static_cast<size_t>(outCh);
                        for (int c = 0; c < outCh; ++c) {
                            st->wsolaRing[dst + static_cast<size_t>(c)] += tmpCh[std::min(c, 7)] * w;
                        }
                    }
                    st->wsolaPrevAnalysis = sAnalysis;
                    st->wsolaHasPrev = true;
                }
                st->wsolaNextGrainOut += kHop;
            }

            const size_t readOff = static_cast<size_t>(frameStartSample - st->wsolaRingStart);
            for (int i = 0; i < outSamples; ++i) {
                const double t = static_cast<double>(pos) + static_cast<double>(i) / static_cast<double>(outSamples);
                if (st->map.isHoldAtTimeline(t)) continue;
                const size_t src = (readOff + static_cast<size_t>(i)) * static_cast<size_t>(outCh);
                if (src + static_cast<size_t>(outCh) <= st->wsolaRing.size()) {
                    for (int c = 0; c < outCh; ++c) {
                        outBuf[static_cast<size_t>(i) * outCh + c] = std::clamp(st->wsolaRing[src + static_cast<size_t>(c)], -1.0f, 1.0f);
                    }
                }
            }
            const size_t consumeSamples = readOff + static_cast<size_t>(outSamples);
            const size_t consumeFloats = consumeSamples * static_cast<size_t>(outCh);
            if (consumeFloats >= st->wsolaRing.size()) {
                st->wsolaRing.clear();
            } else if (consumeFloats > 0) {
                st->wsolaRing.erase(st->wsolaRing.begin(), st->wsolaRing.begin() + static_cast<ptrdiff_t>(consumeFloats));
            }
            st->wsolaRingStart = frameEndSample;
        }
    }

    *buffer = outBuf;
    *fmt = mlt_audio_f32le;
    *rate = outRate;
    *channels = outCh;
    *samples = outSamples;
    return mlt_frame_set_audio(frame, outBuf, mlt_audio_f32le, outBytes, mlt_pool_release);
}

mlt_producer speedWarpProducer(mlt_profile profile, mlt_producer videoInner, mlt_producer audioInner,
                               mlt_profile videoProfile, double videoFps, const SpeedMap& map,
                               int64_t duration, bool hasVideo, bool hasAudio, double fps, bool preservePitch = true) {
    auto* producer = mlt_producer_new(profile);
    if (!producer) {
        if (videoInner && videoInner != audioInner) mlt_producer_close(videoInner);
        if (audioInner) mlt_producer_close(audioInner);
        if (videoProfile) mlt_profile_close(videoProfile);
        return nullptr;
    }
    auto* st = new SpeedWarpState();
    st->videoInner = videoInner;
    st->audioInner = audioInner;
    st->videoProfile = videoProfile;
    st->map = map;
    st->duration = std::max<int64_t>(1, duration);
    st->hasVideo = hasVideo;
    st->hasAudio = hasAudio;
    st->preservePitch = preservePitch;
    st->fps = (fps > 0.0) ? fps : 25.0;
    st->videoFps = (videoFps > 0.0) ? videoFps : st->fps;
    if (videoInner) {
        const mlt_position len = mlt_producer_get_length(videoInner);
        if (len > 0) st->videoMaxFrame = len - 1;
    }
    st->width = profile->width;
    st->height = profile->height;
    st->sar = profile ? mlt_profile_sar(profile) : 1.0;
    auto* props = MLT_PRODUCER_PROPERTIES(producer);
    mlt_properties_set_data(props, "md_warp", st, 0,
                            [](void* ptr) { delete static_cast<SpeedWarpState*>(ptr); }, nullptr);
    mlt_properties_set_position(props, "length", static_cast<mlt_position>(st->duration));
    mlt_producer_set_in_and_out(producer, 0, static_cast<mlt_position>(st->duration - 1));
    producer->get_frame = [](mlt_producer self, mlt_frame_ptr out, int) -> int {
        mlt_producer parent = mlt_producer_cut_parent(self);
        auto* state = static_cast<SpeedWarpState*>(mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(parent ? parent : self), "md_warp", nullptr));
        auto* f = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        if (!f || !state) return 1;
        const mlt_position pos = mlt_producer_position(self);
        auto* fprops = MLT_FRAME_PROPERTIES(f);
        mlt_properties_set_data(fprops, "md_warp_st", state, 0, nullptr, nullptr);
        mlt_properties_set_int64(fprops, "md_warp_pos", static_cast<int64_t>(pos));
        mlt_properties_set_int(fprops, "width", state->width);
        mlt_properties_set_int(fprops, "height", state->height);
        mlt_properties_set_int(fprops, "progressive", 1);
        mlt_properties_set_double(fprops, "aspect_ratio", state->sar);
        if (state->hasVideo) {
            mlt_frame_push_get_image(f, speedWarpGetImage);
        } else {
            mlt_properties_set_int(fprops, "test_image", 1);
        }
        if (state->hasAudio) {
            mlt_frame_push_audio(f, reinterpret_cast<void*>(speedWarpGetAudio));
        } else {
            mlt_properties_set_int(fprops, "test_audio", 1);
        }
        mlt_frame_set_position(f, pos);
        *out = f;
        mlt_producer_prepare_next(self);
        return 0;
    };
    if (hasVideo) {
        auto* filter = mlt_factory_filter(profile, "imageconvert", nullptr);
        if (filter) {
            mlt_producer_attach(producer, filter);
            mlt_filter_close(filter);
        }
    }
    if (hasAudio) {
        auto* afilter = mlt_factory_filter(profile, "audioconvert", nullptr);
        if (afilter) {
            mlt_producer_attach(producer, afilter);
            mlt_filter_close(afilter);
        }
    }
    return producer;
}

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0;
    std::sort(values.begin(), values.end());
    const double idx = p / 100.0 * static_cast<double>(values.size() - 1);
    const auto lo = static_cast<size_t>(std::floor(idx));
    const auto hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi) return values[lo];
    const double w = idx - static_cast<double>(lo);
    return values[lo] * (1.0 - w) + values[hi] * w;
}

void setEnvVar(const char* key, const std::string& value) {
#ifdef _WIN32
    _putenv_s(key, value.c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

std::mutex g_hwLogMu;
std::string g_hwLog;
bool g_hwSuccess = false;
bool g_hwFailed = false;
std::string g_hwPixFmt;

void resetHwLog() {
    std::lock_guard lock(g_hwLogMu);
    g_hwLog.clear();
    g_hwSuccess = false;
    g_hwFailed = false;
    g_hwPixFmt.clear();
}

void hwLogCallback(void* /*service*/, int level, const char* format, va_list args) {
    char buf[2048];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(buf, sizeof(buf), format, copy);
    va_end(copy);
    if (level <= MLT_LOG_INFO) fputs(buf, stderr);
    std::lock_guard lock(g_hwLogMu);
    g_hwLog.append(buf);
    if (g_hwLog.size() > 16384) g_hwLog.erase(0, g_hwLog.size() - 16384);
    const std::string s(buf);
    auto grabPix = [&](const char* key) {
        auto pos = s.find(key);
        if (pos == std::string::npos) return;
        pos += std::strlen(key);
        while (pos < s.size() && s[pos] == ' ') ++pos;
        size_t end = pos;
        while (end < s.size() && s[end] != ' ' && s[end] != '\n' && s[end] != '\r') ++end;
        if (end > pos) g_hwPixFmt = s.substr(pos, end - pos);
    };
    if (s.find("av_hwdevice_ctx_create() success") != std::string::npos) {
        g_hwSuccess = true;
        grabPix("hwaccel ");
    }
    if (s.find("av_hwdevice_ctx_create() failed") != std::string::npos ||
        s.find("failed to find hw_pix_fmt") != std::string::npos) {
        g_hwFailed = true;
        grabPix("hwaccel ");
    }
}

void installHwLogCallback() {
    mlt_log_set_level(MLT_LOG_INFO);
    mlt_log_set_callback(hwLogCallback);
}

std::string runCommandCapture(const char* cmd) {
    std::string out;
#ifdef _WIN32
    FILE* pipe = _popen(cmd, "r");
#else
    FILE* pipe = popen(cmd, "r");
#endif
    if (!pipe) return out;
    char buf[512];
    while (fgets(buf, sizeof(buf), pipe)) out += buf;
#ifdef _WIN32
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return out;
}

std::string posixPath(const std::filesystem::path& p) {
    return manduo::pathToUtf8(p.lexically_normal());
}

mlt_profile makeProfile(int width, int height, int fpsNum, int fpsDen) {
    const char* name = (width >= 3840) ? "uhd_2160p_24" : "atsc_1080p_24";
    mlt_profile profile = mlt_profile_init(name);
    if (!profile) profile = mlt_profile_init(nullptr);
    if (!profile) return nullptr;
    profile->width = width;
    profile->height = height;
    profile->frame_rate_num = fpsNum;
    profile->frame_rate_den = fpsDen > 0 ? fpsDen : 1;
    profile->sample_aspect_num = 1;
    profile->sample_aspect_den = 1;
    profile->display_aspect_num = width;
    profile->display_aspect_den = height;
    profile->progressive = 1;
    profile->colorspace = mlt_colorspace_bt709;
    profile->is_explicit = 1;
    return profile;
}

}  // namespace

#ifdef _WIN32
static std::string nvidiaSmiCommand(const char* args) {
    const char* root = std::getenv("SystemRoot");
    if (!root || !*root) root = std::getenv("WINDIR");
    if (!root || !*root) return {};
    return std::string(root) + "\\System32\\nvidia-smi.exe " + args;
}
#endif

std::string detectHardware() {
    std::string out = "unknown";
#ifdef _WIN32
    const std::string fromSystem = nvidiaSmiCommand("--query-gpu=name --format=csv,noheader");
    const char* pathCmd = "nvidia-smi --query-gpu=name --format=csv,noheader";
    const char* cmds[] = {fromSystem.empty() ? pathCmd : fromSystem.c_str(), pathCmd};
    for (const char* cmd : cmds) {
        FILE* pipe = _popen(cmd, "r");
        if (!pipe) continue;
        char buf[256] = {};
        if (fgets(buf, sizeof(buf), pipe)) {
            out = buf;
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        }
        _pclose(pipe);
        if (out != "unknown" && !out.empty()) break;
    }
#endif
    return out;
}


std::filesystem::path defaultMltPrefix() {
#ifdef _WIN32
    for (const auto* name : {L"MANDUO_MLT_PREFIX", L"MLT_PREFIX"}) {
        if (const auto* value = _wgetenv(name); value && *value) return value;
    }
    std::wstring executable(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (size && size < executable.size()) {
        executable.resize(size);
        const auto directory = std::filesystem::path(executable).parent_path();
        if (std::filesystem::is_directory(directory / "lib" / "mlt")
            || std::filesystem::is_directory(directory / "lib" / "mlt-7")) return directory;
    }
#else
    for (const auto* name : {"MANDUO_MLT_PREFIX", "MLT_PREFIX"}) {
        if (const auto* value = std::getenv(name); value && *value) return value;
    }
#endif
    return {};
}

// One reader owns the prepared program tractor until stopPreview joins it.
// Position is the audio clock's next request, not a second playback clock.
struct Engine::Preview {
    struct Picture {
        int width=0, height=0;
        std::vector<uint8_t> rgb;
    };
    Engine& engine;
    int64_t first, end;
    const int limit;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Picture> frames;
    bool stopping=false;
    std::thread worker;

    Preview(Engine& owner,int begin,int last,int dimension)
        : engine(owner),first(begin),end(last),limit(dimension),worker(&Preview::fill,this) {}
    ~Preview() {
        {
            std::lock_guard lock(mutex);
            stopping=true;
        }
        ready.notify_one();
        worker.join();
    }
    int64_t next() const { return first + static_cast<int64_t>(frames.size()); }
    void fill() {
        std::unique_lock lock(mutex);
        while (true) {
            ready.wait(lock,[&]{return stopping || (frames.size()<5 && next()<end);});
            if (stopping) return;
            const auto frame=next();
            lock.unlock();
            Picture picture;
            try {
                if (!engine.renderFrameRgb(frame,picture.width,picture.height,picture.rgb,limit)) picture={};
            } catch (const std::exception&) { picture={}; }
            lock.lock();
            // Seeking, looping or a late UI tick can supersede an in-flight frame.
            if (frame==next()) frames.push_back(std::move(picture));
            ready.notify_one();
        }
    }
    bool take(int64_t frame,int& width,int& height,std::vector<uint8_t>& rgb) {
        std::unique_lock lock(mutex);
        if (frame<first || frame>=next()) frames.clear();
        else while (first<frame) {frames.pop_front(); ++first;}
        first=frame;
        ready.notify_one();
        ready.wait(lock,[&]{return !frames.empty();});
        auto& picture=frames.front();
        width=picture.width;
        height=picture.height;
        rgb=std::move(picture.rgb);
        frames.pop_front();
        ++first;
        ready.notify_one();
        return !rgb.empty();
    }
};

void Engine::startPreview(int first,int end,int maxDimension) {
    stopPreview();
    if (tractor_ && first>=0 && first<end && maxDimension>0)
        preview_=std::make_unique<Preview>(*this,first,end,maxDimension);
}

void Engine::stopPreview() { preview_.reset(); }

Engine::Engine(std::filesystem::path mltPrefix)
    : prefix_(mltPrefix.empty() ? defaultMltPrefix() : std::move(mltPrefix)) {
    std::filesystem::path repo;
    std::filesystem::path data;
    if (!prefix_.empty()) {
        if (std::filesystem::exists(prefix_ / "lib" / "mlt"))
            repo = prefix_ / "lib" / "mlt";
        else if (std::filesystem::exists(prefix_ / "lib" / "mlt-7"))
            repo = prefix_ / "lib" / "mlt-7";
        else
            repo = prefix_;
        if (std::filesystem::exists(prefix_ / "share" / "mlt"))
            data = prefix_ / "share" / "mlt";
        else if (std::filesystem::exists(prefix_ / "share" / "mlt-7"))
            data = prefix_ / "share" / "mlt-7";
    }
    const std::string dataPath = posixPath(data);
    const std::string repoPath = posixPath(repo);
    // The factory owns process-wide MLT worker pools. Keep them alive across
    // timeline graph rebuilds, thumbnail generators and export engines.
    static const auto factory = [&] {
        if (!data.empty()) setEnvVar("MLT_DATA", dataPath);
        if (!repo.empty()) setEnvVar("MLT_REPOSITORY", repoPath);
        // mlt_factory_init's argument is the module directory (MLT_REPOSITORY), not the install prefix.
#ifdef _WIN32
        // The MSVC dirent shim also consults its thread's locale while enumerating modules.
        const int previousLocaleMode = _configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
        const std::string previousLocale = std::setlocale(LC_CTYPE, nullptr);
        std::setlocale(LC_CTYPE, ".UTF8");
#endif
        const auto factory = mlt_factory_init(repo.empty() ? nullptr : repoPath.c_str());
#ifdef _WIN32
        std::setlocale(LC_CTYPE, previousLocale.c_str());
        _configthreadlocale(previousLocaleMode);
#endif
        return factory;
    }();
    if (!factory) {
        error_ = "mlt_factory_init failed repo=" + repoPath + " data=" + dataPath;
        return;
    }
    ok_ = true;
}

void Engine::applyHwAccelEnvironment() {
    if (hwAccel_.empty()) {
        setEnvVar("MLT_AVFORMAT_HWACCEL", "");
        return;
    }
    setEnvVar("MLT_AVFORMAT_HWACCEL", hwAccel_);
    if (!std::getenv("MLT_AVFORMAT_HWACCEL_DEVICE")) setEnvVar("MLT_AVFORMAT_HWACCEL_DEVICE", "0");
    // Do not set MLT_AVFORMAT_HWACCEL_PPS; a threshold would disable hwaccel when PPS exceeds it.
    installHwLogCallback();
}

void Engine::setHwAccel(std::string name) {
    closeSourceProducer();
    hwAccel_ = std::move(name);
    usedHardwareDecode_ = false;
    hwEvidence_.clear();
    hwPixFmt_.clear();
    resetHwLog();
    applyHwAccelEnvironment();
}

void Engine::harvestHwFlag() {
    std::lock_guard lock(g_hwLogMu);
    if (!g_hwPixFmt.empty()) hwPixFmt_ = g_hwPixFmt;
    hwEvidence_ = g_hwLog;
    // Only claim hardware decode when MLT reports a successful hwdevice context.
    usedHardwareDecode_ = g_hwSuccess && !g_hwFailed && !hwAccel_.empty();
    if (g_hwSuccess && g_hwFailed) usedHardwareDecode_ = false;
}

std::string Engine::sampleNvidiaUtilization() {
#ifdef _WIN32
    const std::string fromSystem = nvidiaSmiCommand(
        "--query-gpu=utilization.decoder,utilization.gpu,utilization.encoder --format=csv,noheader,nounits");
    const char* pathCmd =
        "nvidia-smi --query-gpu=utilization.decoder,utilization.gpu,utilization.encoder --format=csv,noheader,nounits";
    const char* cmds[] = {fromSystem.empty() ? pathCmd : fromSystem.c_str(), pathCmd};
    for (const char* cmd : cmds) {
        auto out = runCommandCapture(cmd);
        if (!out.empty() && out.find("error") == std::string::npos && out.find("Error") == std::string::npos) return out;
    }
#endif
    return {};
}

int Engine::pumpFrames(int count) {
    if (!tractor_ || count <= 0) return 0;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    int pulled = 0;
    for (int i = 0; i < count; ++i) {
        mlt_producer_seek(producer, static_cast<mlt_position>(i));
        mlt_frame fr = nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
        if (!fr) continue;
        uint8_t* image = nullptr;
        mlt_image_format fmt = mlt_image_rgb;
        int w = 0, h = 0;
        if (mlt_frame_get_image(fr, &image, &fmt, &w, &h, 0) == 0 && image) ++pulled;
        mlt_frame_close(fr);
    }
    harvestHwFlag();
    return pulled;
}

void Engine::closeSourceProducer() {
    if (sourceProducer_) mlt_producer_close(reinterpret_cast<mlt_producer>(sourceProducer_));
    sourceProducer_ = nullptr;
    if (sourceProfile_) mlt_profile_close(static_cast<mlt_profile>(sourceProfile_));
    sourceProfile_ = nullptr;
    sourcePath_.clear();
}

Engine::SourceInfo Engine::probeMedia(const std::filesystem::path& path) {
    auto profile = static_cast<mlt_profile>(profile_);
    return profile ? probeLocal(path,{profile->frame_rate_num,profile->frame_rate_den}) : SourceInfo{};
}

namespace {
// Only the decoder touches MLT. The real-time callback consumes interleaved
// stereo without locks, file I/O or allocations. Silence on underrun does
// not advance the edit clock.
struct MonitorStream {
    static constexpr int capacity = 16384;
    std::atomic<int64_t> pulse{-1};
    // ITU-R BS.1770 K-weighting at 48 kHz. The 400 ms window is
    // momentary loudness, independent of the monitor fader and mute.
    struct Weight {
        double a=0,b=0,c=0,d=0;
        double operator()(double x) {
            const double h=1.53512485958697*x+a;
            a=-2.69169618940638*x+1.69065929318241*h+b;
            b=1.19839281085285*x-.73248077421585*h;
            const double y=h+c;
            c=-2*h+1.99004745483398*y+d;
            d=h-.99007225036621*y;
            return y*y;
        }
    } weight[2];
    double energy[19200]{},sum=0;
    int slot=0;
    std::atomic<float> maxBus{0},lufs{-200};
    int silentSamples = 48000;
    float ring[capacity][2]{};
    std::atomic<int64_t> read{0}, written{0};
    std::atomic<float> gain{0}, peaks[2]{};
    std::atomic<bool> stopping{false}, failed{false};
    SDL_AudioDeviceID device = 0;
    std::thread decoder;
    double fps = 0;
    int origin = 0;
    ~MonitorStream() {
        stopping = true;
        if (device) SDL_CloseAudioDevice(device);
        if (decoder.joinable()) decoder.join();
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    static void SDLCALL consume(void* context, Uint8* bytes, int size) {
        auto& self = *static_cast<MonitorStream*>(context);
        auto* dst = reinterpret_cast<float*>(bytes);
        const auto first = self.read.load();
        const auto count = std::min<int64_t>(size / 8, self.written.load() - first);
        const float level = self.gain.load();
        float peak[2]{},bus=0;
        std::memset(bytes,0,size);
        for (int64_t i=0; i<count; ++i) {
            const auto* input = self.ring[(first+i)%capacity];
            const auto v=self.weight[0](input[0])+self.weight[1](input[1]);
            self.sum+=v-self.energy[self.slot];
            self.energy[self.slot]=v;
            self.slot=(self.slot+1)%19200;
            bus=std::max({bus,std::abs(input[0]),std::abs(input[1])});
            if (std::max(std::abs(input[0]),std::abs(input[1])) > .02f) {
                if (self.silentSamples > 2400) self.pulse = first+i;
                self.silentSamples = 0;
            } else if (self.silentSamples < 48000) ++self.silentSamples;
            for (int c=0; c<2; ++c) {
                const float value = self.ring[(first+i)%capacity][c] * level;
                dst[2*i+c] = value;
                peak[c] = std::max(peak[c],std::abs(value));
            }
        }
        for (int c=0; c<2; ++c)
            self.peaks[c] = std::max(peak[c], self.peaks[c].load() * .92f);
        self.maxBus=std::max(self.maxBus.load(),bus);
        if (first+count>=19200) self.lufs=float(-.691+10*std::log10(std::max(1.e-20,self.sum/19200)));
        self.read = first + count;
    }
    void fill(mlt_producer producer, int begin, int end, bool loop) {
        int pos = origin;
        int64_t producedFrames = 0;
        while (!stopping) {
            int n = mlt_audio_calculate_frame_samples(float(fps),48000,producedFrames++);
            if (n <= 0 || n > capacity) { failed = true; return; }
            const auto offset = written.load();
            while (offset + n - read.load() > capacity) {
                if (stopping) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            mlt_frame frame = nullptr;
            if (mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &frame, 0) || !frame) {
                if (frame) mlt_frame_close(frame);
                failed = true;
                return;
            }
            void* data = nullptr;
            mlt_audio_format fmt = mlt_audio_f32le;
            int rate = 48000, channels = 2, samples = n;
            const int rc = mlt_frame_get_audio(frame,&data,&fmt,&rate,&channels,&samples);
            if (rc || !data || rate!=48000 || samples<=0 || channels<1 ||
                (fmt!=mlt_audio_f32le && fmt!=mlt_audio_float && fmt!=mlt_audio_s16)) {
                mlt_frame_close(frame);
                failed = true;
                return;
            }
            for (int i=0;i<n;++i) {
                int s = std::min(samples-1,i);
                for (int c=0;c<2;++c) {
                    const int channel = std::min(c,channels-1);
                    int k = fmt==mlt_audio_float ? channel*samples+s : s*channels+channel;
                    ring[(offset+i)%capacity][c] = fmt==mlt_audio_s16 ?
                        static_cast<int16_t*>(data)[k]/32768.f : static_cast<float*>(data)[k];
                }
            }
            mlt_frame_close(frame);
            written = offset+n;
            if (++pos == end) {
                if (!loop) return;
                pos = begin;
                mlt_producer_seek(producer,begin);
            }
        }
    }
};
}

void Engine::stopListening() {
    delete static_cast<MonitorStream*>(listener_);
    listener_ = nullptr;
}

void Engine::setListenVolume(double volume) {
    if (auto* stream = static_cast<MonitorStream*>(listener_))
        stream->gain = float(std::clamp(volume,0.,1.));
}

int64_t Engine::listenSamples() const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s && !s->failed && SDL_GetAudioDeviceStatus(s->device)==SDL_AUDIO_PLAYING ? s->read.load() : -1;
}

int64_t Engine::lastPulse() const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s ? s->pulse.load() : -1;
}

float Engine::busPeak() const {
    auto* s=static_cast<MonitorStream*>(listener_);
    return s?s->maxBus.load():0;
}
float Engine::momentaryLufs() const {
    auto* s=static_cast<MonitorStream*>(listener_);
    return s?s->lufs.load():-200;
}
float Engine::listenPeak(int channel) const {
    auto* s = static_cast<MonitorStream*>(listener_);
    return s ? s->peaks[channel==1].load() : 0.f;
}

std::vector<std::string> Engine::inputDevices() {
    std::vector<std::string> names;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    const auto count=SDL_GetNumAudioDevices(1);
    for (int i=0;i<count;++i)
        if (const auto* name=SDL_GetAudioDeviceName(i,1)) names.emplace_back(name);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return names;
}

unsigned Engine::startInput(const std::string& name) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return 0;
    SDL_AudioSpec spec{};
    spec.freq=48000;
    spec.format=AUDIO_S16LSB;
    spec.channels=1;
    spec.samples=1024;
    auto device=SDL_OpenAudioDevice(name.empty()?nullptr:name.c_str(),1,&spec,nullptr,0);
    if (!device) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    else SDL_PauseAudioDevice(device,0);
    return device;
}

int Engine::readInput(unsigned device,char* bytes,unsigned size) {
    if (SDL_GetAudioDeviceStatus(device)!=SDL_AUDIO_PLAYING) return -1;
    return int(SDL_DequeueAudio(device,bytes,size));
}

void Engine::stopInput(unsigned device) {
    if (!device) return;
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

std::vector<std::string> Engine::outputDevices() {
    std::vector<std::string> names;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    const int count = SDL_GetNumAudioDevices(0);
    for (int i=0;i<count;++i)
        if (const auto* name=SDL_GetAudioDeviceName(i,0)) names.emplace_back(name);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return names;
}

bool Engine::listen(int start, int begin, int end, bool loop, double volume, const std::string& device) {
    stopListening();
    if (!tractor_ || !profile_ || start<begin || start>=end || !completeGraph_) return false;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
    auto s = std::make_unique<MonitorStream>();
    s->origin = start;
    s->fps = mlt_profile_fps(static_cast<mlt_profile>(profile_));
    s->gain = float(std::clamp(volume,0.,1.));
    SDL_AudioSpec spec{};
    spec.freq = 48000;
    spec.channels = 2;
    spec.samples = 512;
    spec.format = AUDIO_F32SYS;
    spec.callback = MonitorStream::consume;
    spec.userdata = s.get();
    s->device = SDL_OpenAudioDevice(device.empty()?nullptr:device.c_str(),0,&spec,nullptr,0);
    if (!s->device) return false;
    auto producer = mlt_tractor_producer(static_cast<mlt_tractor>(tractor_));
    mlt_producer_seek(producer,start);
    mlt_producer_set_speed(producer,1.);
    s->decoder = std::thread(&MonitorStream::fill,s.get(),producer,begin,end,loop);
    SDL_PauseAudioDevice(s->device,0);
    listener_ = s.release();
    return true;
}

Engine::~Engine() {
    stopPreview();
    stopListening();
    sws_freeContext(previewScaler_);
    sws_freeContext(sourceScaler_);
    closeSourceProducer();
    if (tractor_) mlt_tractor_close(reinterpret_cast<mlt_tractor>(tractor_));
    if (profile_) mlt_profile_close(reinterpret_cast<mlt_profile>(profile_));
    mlt_service_cache_purge(nullptr);
}

bool Engine::buildGraph(const Sequence& sequence, const std::vector<std::filesystem::path>& extraAudio) {
    if (!ok_) return false;
    stopPreview();
    stopListening();
    closeSourceProducer();
    if (tractor_) {
        mlt_tractor_close(reinterpret_cast<mlt_tractor>(tractor_));
        tractor_ = nullptr;
    }
    if (profile_) {
        mlt_profile_close(reinterpret_cast<mlt_profile>(profile_));
        profile_ = nullptr;
    }
    const int width = sequence.width ? sequence.width : 1920;
    const int height = sequence.height ? sequence.height : 1080;
    auto* profile = makeProfile(width, height,
                                static_cast<int>(sequence.frameRate.num),
                                static_cast<int>(sequence.frameRate.den));
    if (!profile) {
        error_ = "mlt_profile_init failed";
        return false;
    }
    profile_ = profile;
    mlt_tractor tractor = mlt_tractor_new();
    if (!tractor) {
        error_ = "mlt_tractor_new failed";
        return false;
    }
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(tractor), profile);
    tractor_ = tractor;
    mlt_multitrack multi = mlt_tractor_multitrack(tractor);
    mlt_service_set_profile(MLT_MULTITRACK_SERVICE(multi), profile);
    mlt_field field = mlt_tractor_field(tractor);

    std::ostringstream log;
    log << "profile=" << profile->width << "x" << profile->height << "@"
        << profile->frame_rate_num << "/" << profile->frame_rate_den
        << " explicit=" << profile->is_explicit;
    int produced = 0;
    int missing = 0;
    int failed = 0;
    mlt_position playtime = 0;

    bool solo=false;
    for (const auto* list:{&sequence.videoTracks,&sequence.audioTracks})
        for (const auto& row:*list) solo|=row.solo;
    auto connectTrack = [&](mlt_playlist list, int index, bool audioOnly) {
        auto* producer = MLT_PLAYLIST_PRODUCER(list);
        playtime = std::max(playtime, mlt_producer_get_playtime(producer));
        if (audioOnly)
            mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(producer), "hide", 1);
        if (mlt_multitrack_connect(multi, producer, index) != 0) {
            ++failed;
        } else {
            if (!audioOnly) {
                auto* composite = mlt_factory_transition(profile, "composite", nullptr);
                if (composite) {
                    auto* properties = MLT_TRANSITION_PROPERTIES(composite);
                    mlt_properties_set_int(properties, "always_active", 1);
                    mlt_properties_set_int(properties, "fill", 1);
                    mlt_properties_set(properties, "halign", "center");
                    mlt_properties_set(properties, "valign", "middle");
                    if (mlt_field_plant_transition(field, composite, 0, index) != 0) ++failed;
                    mlt_transition_close(composite);
                } else {
                    ++failed;
                }
            }
            // Constant unity sum. A negative start makes MLT ramp over the entire track.
            auto* mix = mlt_factory_transition(profile, "mix", "1");
            if (mix) {
                auto* properties = MLT_TRANSITION_PROPERTIES(mix);
                mlt_properties_set_int(properties, "always_active", 1);
                mlt_properties_set_int(properties, "sum", 1);
                if (mlt_field_plant_transition(field, mix, 0, index) != 0) ++failed;
                mlt_transition_close(mix);
            } else {
                ++failed;
            }
        }
        mlt_playlist_close(list);
    };

    auto appendClips = [&](const Track& track) -> mlt_playlist {
        mlt_playlist list = mlt_playlist_new(profile);
        mlt_service_set_profile(MLT_PLAYLIST_SERVICE(list), profile);
        log << " | track=" << track.trackId << " clips=" << track.clips.size();
        int64_t position = 0;
        for (const auto& clip : track.clips) {
            if (!clip.enabled) continue;
            auto it = media_.find(clip.assetVersionId);
            if (it == media_.end()) {
                ++missing;
                log << " missing:" << clip.assetVersionId;
                continue;
            }
            if (!std::filesystem::is_regular_file(it->second.path)) {
                ++missing;
                log << " offline:" << clip.assetVersionId;
                continue;
            }
            const auto resource = posixPath(it->second.path);
            if (!hwAccel_.empty()) applyHwAccelEnvironment();
            // Normalize source dimensions, pixel formats and audio to the graph profile.
            const bool useProxy=track.kind==TrackKind::Video && it->second.proxy.has_value();
            mlt_producer prod =
#ifdef MANDUO_STILL_IMAGE
                (it->second.kind=="image" || useProxy) ? pictureProducer(profile,it->second.path,it->second.proxy) :
#endif
                mlt_factory_producer(profile, "loader-nogl", resource.c_str());
            if (prod && !hwAccel_.empty()) {
                mlt_properties_set(MLT_PRODUCER_PROPERTIES(prod), "hwaccel", hwAccel_.c_str());
            }
            if (!prod) {
                ++failed;
                log << " fail:" << resource;
                continue;
            }
            const bool still=it->second.kind=="image";
            auto* properties=MLT_PRODUCER_PROPERTIES(prod);
            if (still || !it->second.hasAudio || (track.kind==TrackKind::Video && (clip.linkGroupId || clip.pictureOnly)))
                mlt_properties_set_int(properties,"audio_index",-1);
            if (track.kind==TrackKind::Audio)
                mlt_properties_set_int(properties,"video_index",-1);
            const bool hasSpeed = !still && clip.speed && !clip.speed->keys.empty();
            const double uStart = still ? 0.0 : ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, sequence.frameRate);
            const double uEnd = still ? double(clip.timeline.duration()) : ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, sequence.frameRate);
            std::optional<SpeedMap> clipSpeedMap;
            if (hasSpeed) {
                clipSpeedMap.emplace(clip.speed, uStart, uEnd);
            }
            const auto start = (still || hasSpeed) ? int64_t{0} : ticksToProjectFrame(clip.sourceStart.pts, clip.sourceStart.timeBase, sequence.frameRate);
            const auto end = start + clip.timeline.duration();
            if (start < 0 || end <= start || end - 1 > std::numeric_limits<mlt_position>::max()
                || clip.timeline.begin < position) {
                ++failed;
                log << " invalid-range:" << clip.clipId;
                mlt_producer_close(prod);
                continue;
            }
            if (hasSpeed) {
                const bool hasAud = !useProxy && it->second.hasAudio && !(track.kind == TrackKind::Video && (clip.linkGroupId || clip.pictureOnly));
                const bool hasVid = (track.kind == TrackKind::Video);
                mlt_producer videoInner = hasVid ? prod : nullptr;
                mlt_producer audioInner = hasAud ? prod : nullptr;
                mlt_profile videoProfile = nullptr;
                double videoFps = sequence.frameRate.toDouble();
                if (hasVid && !useProxy) {
                    const auto srcInfo = probeLocal(it->second.path, sequence.frameRate);
                    if (srcInfo.video && srcInfo.fps.num > 0 && srcInfo.fps.den > 0 &&
                        srcInfo.fps.num * int64_t(profile->frame_rate_den) != int64_t(profile->frame_rate_num) * srcInfo.fps.den) {
                        videoProfile = mlt_profile_clone(profile);
                        if (videoProfile) {
                            videoProfile->frame_rate_num = static_cast<int>(srcInfo.fps.num);
                            videoProfile->frame_rate_den = static_cast<int>(srcInfo.fps.den);
                            mlt_producer nativeProd = mlt_factory_producer(videoProfile, "loader-nogl", resource.c_str());
                            if (nativeProd) {
                                if (!hwAccel_.empty()) {
                                    mlt_properties_set(MLT_PRODUCER_PROPERTIES(nativeProd), "hwaccel", hwAccel_.c_str());
                                }
                                mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(nativeProd), "audio_index", -1);
                                videoInner = nativeProd;
                                videoFps = srcInfo.fps.toDouble();
                                if (audioInner == prod) {
                                    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(audioInner), "video_index", -1);
                                } else {
                                    mlt_producer_close(prod);
                                    prod = nullptr;
                                }
                            } else {
                                mlt_profile_close(videoProfile);
                                videoProfile = nullptr;
                            }
                        }
                    }
                }
                if (!videoInner && !audioInner && prod) {
                    mlt_producer_close(prod);
                    prod = nullptr;
                }
                prod = speedWarpProducer(profile, videoInner, audioInner, videoProfile, videoFps,
                                         *clipSpeedMap, clip.timeline.duration(), hasVid, hasAud, sequence.frameRate.toDouble(),
                                         clip.speed ? clip.speed->preservePitch : true);
                if (!prod) {
                    ++failed;
                    log << " warp-fail:" << clip.clipId;
                    continue;
                }
                properties = MLT_PRODUCER_PROPERTIES(prod);
            }
            if (clip.timeline.begin > position)
                mlt_playlist_blank(list, static_cast<mlt_position>(clip.timeline.begin - position - 1));
            const auto in = static_cast<mlt_position>(start);
            const auto out = static_cast<mlt_position>(end - 1);
            if (still || (useProxy && !hasSpeed)) {
                mlt_properties_set_position(properties,"length",out+1);
                mlt_properties_set(properties,"eof","pause");
                mlt_producer_set_in_and_out(prod,0,out);
            }
            const bool isVideo = track.kind == TrackKind::Video;
            const auto& tr = clip.transform;
#ifdef MANDUO_STILL_IMAGE
            // Apply static geometry with the same renderer as keyed geometry. The
            // stock affine filter can return unchanged frames on this MLT build.
            if (isVideo && tr != Transform{}) {
                const auto origin=ticksToProjectFrame(clip.sourceStart.pts,clip.sourceStart.timeBase,sequence.frameRate);
                if (!attachVisual(prod,{tr,double(width),double(height),double(start),double(clip.timeline.duration()),double(origin),clipSpeedMap}))
                    ++failed;
            } else
#endif
            if (isVideo && (tr.scale != 1.0 || tr.rotationDeg != 0.0 || tr.x != 0.0 || tr.y != 0.0)) {
                mlt_filter aff = mlt_factory_filter(profile, "affine", "colour:#00000000");
                if (aff) {
                    const double sc = tr.scale <= 0.01 ? 0.01 : tr.scale;
                    const double tw = static_cast<double>(width) * sc;
                    const double th = static_cast<double>(height) * sc;
                    const double tx = tr.x + (static_cast<double>(width) - tw) / 2.0;
                    const double ty = tr.y + (static_cast<double>(height) - th) / 2.0;
                    char geo[160];
                    std::snprintf(geo, sizeof(geo), "%f %f %f %f 1", tx, ty, tw, th);
                    mlt_properties_set(MLT_FILTER_PROPERTIES(aff), "transition.rect", geo);
                    mlt_properties_set_int(MLT_FILTER_PROPERTIES(aff), "transition.fill", 1);
                    mlt_properties_set_int(MLT_FILTER_PROPERTIES(aff), "transition.distort", 0);
                    mlt_properties_set_double(MLT_FILTER_PROPERTIES(aff), "transition.fix_rotate_z", tr.rotationDeg);
                    mlt_producer_attach(prod, aff);
                    mlt_filter_close(aff);
                    log << " affine:s=" << sc << ",r=" << tr.rotationDeg;
                } else {
                    ++failed;
                    log << " affine-unavailable:" << clip.clipId;
                }
            }
            const double gain = clip.audio.gainDb + track.gainDb;
            const bool muted = clip.audio.muted || track.muted || (solo && !track.solo);
            const double pan=std::clamp(clip.audio.pan+track.pan,-1.,1.);
            if (!tr.keys.empty() || muted || pan!=0 || gain != 0.0 || clip.audio.fadeInFrames || clip.audio.fadeOutFrames) {
                auto vol = mlt_filter_new();
                if (!vol) ++failed;
                else {
                    auto p = MLT_FILTER_PROPERTIES(vol);
                    if (!tr.keys.empty()) mlt_properties_set_data(p,"automation",new Transform(tr),0,
                        [](void* ptr){delete static_cast<Transform*>(ptr);},nullptr);
                    if (clipSpeedMap) mlt_properties_set_data(p,"speedMap",new SpeedMap(*clipSpeedMap),0,
                        [](void* ptr){delete static_cast<SpeedMap*>(ptr);},nullptr);
                    mlt_properties_set_double(p,"pan",pan);
                    mlt_properties_set_double(p, "amplitude", muted ? 0. : std::pow(10., gain / 20.));
                    mlt_properties_set_double(p, "start", double(start));
                    mlt_properties_set_double(p, "lengthFrames", double(clip.timeline.duration()));
                    mlt_properties_set_double(p, "attack", double(clip.audio.fadeInFrames));
                    mlt_properties_set_double(p, "release", double(clip.audio.fadeOutFrames));
                    vol->process = [](mlt_filter filter, mlt_frame frame) {
                        mlt_frame_push_audio(frame, filter);
                        mlt_frame_push_audio(frame, reinterpret_cast<void*>(envelopeAudio));
                        return frame;
                    };
                    if (mlt_producer_attach(prod, vol)) ++failed;
                    mlt_filter_close(vol);
                }
            }
            mlt_playlist_append_io(list, prod, in, out);
            position = clip.timeline.end;
            log << " ok:" << resource << " playtime=" << mlt_producer_get_playtime(prod);
            mlt_producer_close(prod);
            ++produced;
        }
        // Empty tracks stay empty so a black slug cannot cover picture on other tracks.
        return list;
    };

    // Keep a continuous picture and silence at the base of the graph.
    auto* background = mlt_factory_producer(profile, "color", "black");
    if (!background) {
        error_ = "MLT black background unavailable";
        return false;
    }
    for (auto filterName: {"audioconvert","imageconvert"}) {
        auto* filter=mlt_factory_filter(profile,filterName,nullptr);
        if (filter) { mlt_producer_attach(background,filter); mlt_filter_close(filter); }
    }
    if (mlt_multitrack_connect(multi, background, 0) != 0) ++failed;
    int index = 1;
    for (const auto& track : sequence.videoTracks) {
        if (!track.clips.empty()) connectTrack(appendClips(track), index++, track.hidden);
    }
    for (const auto& track : sequence.audioTracks) {
        if (!track.clips.empty()) connectTrack(appendClips(track), index++, true);
    }
    for (const auto& audio : extraAudio) {
        const auto resource = posixPath(audio);
        mlt_producer prod = mlt_factory_producer(profile, "loader-nogl", resource.c_str());
        if (!prod) continue;
        mlt_playlist list = mlt_playlist_new(profile);
        mlt_playlist_append(list, prod);
        mlt_producer_close(prod);
        connectTrack(list, index++, true);
        ++produced;
    }
    const auto backgroundLength = std::clamp<int64_t>(
        std::max({int64_t{1}, minFrames_, static_cast<int64_t>(playtime)}),
        1, std::numeric_limits<mlt_position>::max());
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(background), "length",
                                static_cast<mlt_position>(backgroundLength));
    mlt_producer_set_in_and_out(background, 0, static_cast<mlt_position>(backgroundLength - 1));
    mlt_producer_close(background);
    mlt_tractor_refresh(tractor);
    mlt_service_set_profile(MLT_PRODUCER_SERVICE(mlt_tractor_producer(tractor)), profile);
    if (minFrames_ > 0) {
        auto* prod = mlt_tractor_producer(tractor);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(prod), "eof", "loop");
        mlt_producer_set_in_and_out(prod, 0, minFrames_ - 1);
    }
    auto* tractorProd = mlt_tractor_producer(tractor);
    if (!sequence.captions.empty()) {
#ifdef MANDUO_STILL_IMAGE
        if (!attachCaptions(tractorProd,sequence.captions)) ++failed;
#else
        ++failed;
#endif
    }
    log << " | tractorPlaytime=" << mlt_producer_get_playtime(tractorProd)
        << " tracks=" << index << " produced=" << produced << " missing=" << missing
        << " failed=" << failed;
    completeGraph_ = missing == 0 && failed == 0 && produced > 0;
    graphLog_ = log.str();
    if (produced == 0) {
        error_ = "no avformat producers attached: " + graphLog_;
        return false;
    }
    return true;
}

SeekReport Engine::measureSeek(const std::string& label, int count, uint32_t seed, bool hot, int rounds) {
    SeekReport report;
    report.label = label;
    report.hardware = detectHardware();
    report.hot = hot;
    report.count = count;
    if (!tractor_) {
        error_ = "graph not built";
        return report;
    }
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    const auto length = std::max<mlt_position>(mlt_producer_get_playtime(producer), 24);
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(0, static_cast<int>(length - 1));
    std::vector<int64_t> frames;
    frames.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) frames.push_back(dist(rng));

    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    auto runRound = [&](std::vector<double>& times) {
        for (auto frame : frames) {
            const auto t0 = std::chrono::steady_clock::now();
            mlt_producer_seek(producer, static_cast<mlt_position>(frame));
            mlt_frame fr = nullptr;
            mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
            if (fr) {
                uint8_t* image = nullptr;
                mlt_image_format fmt = mlt_image_rgb;
                int w = profile ? profile->width : 0;
                int h = profile ? profile->height : 0;
                mlt_frame_get_image(fr, &image, &fmt, &w, &h, 1);
                mlt_frame_close(fr);
            }
            const auto t1 = std::chrono::steady_clock::now();
            times.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
    };

    std::vector<double> times;
    if (hot) {
        std::vector<double> warmup;
        for (int r = 0; r < std::max(1, rounds); ++r) runRound(warmup);
        times.clear();
        runRound(times);
    } else {
        runRound(times);
    }
    report.p50Ms = percentile(times, 50);
    report.p95Ms = percentile(times, 95);
    if (!times.empty()) report.maxMs = *std::max_element(times.begin(), times.end());
    for (size_t i = 0; i < frames.size() && i < times.size(); ++i)
        report.samples.push_back(SeekSample{frames[i], times[i]});
    return report;
}

PlayReport Engine::measurePlayback(const std::string& label, double seconds, int fps) {
    PlayReport report;
    report.label = label;
    report.hardware = detectHardware();
    report.seconds = seconds;
    report.targetFps = fps;
    if (!tractor_) return report;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    const int frames = std::max(1, static_cast<int>(std::lround(seconds * fps)));
    const auto frameBudget = std::chrono::duration<double>(1.0 / std::max(1, fps));
    const auto start = std::chrono::steady_clock::now();
    int late = 0;
    double maxAv = 0;
    int64_t audioSamples = 0;
    int frequency = 48000;
    for (int i = 0; i < frames; ++i) {
        const auto deadline = start + frameBudget * (i + 1);
        mlt_producer_seek(producer, i);
        mlt_frame fr = nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
        if (fr) {
            uint8_t* image = nullptr;
            mlt_image_format fmt = mlt_image_rgb;
            int w = profile ? profile->width : 0;
            int h = profile ? profile->height : 0;
            mlt_frame_get_image(fr, &image, &fmt, &w, &h, 1);
            void* audio = nullptr;
            mlt_audio_format afmt = mlt_audio_s16;
            int channels = 2, samples = 0;
            mlt_frame_get_audio(fr, &audio, &afmt, &frequency, &channels, &samples);
            if (audio && samples > 0) audioSamples += samples;
            const double videoSec = static_cast<double>(i + 1) / std::max(1, fps);
            const double audioSec = frequency > 0 ? static_cast<double>(audioSamples) / frequency : 0;
            maxAv = std::max(maxAv, std::abs(audioSec - videoSec) * fps);
            mlt_frame_close(fr);
        }
        const auto now = std::chrono::steady_clock::now();
        if (now > deadline) late++;
        else std::this_thread::sleep_until(deadline);
        report.framesPulled++;
    }
    report.lateFrames = late;
    report.dropPercent = 100.0 * late / std::max(1, frames);
    report.avErrorFrames = maxAv;
    harvestHwFlag();
    report.usedHardwareDecode = usedHardwareDecode_ && !hwAccel_.empty();
    report.hwAccelRequested = hwAccel_;
    report.hwDecodePixFmt = hwPixFmt_;
    report.hwDecodeEvidence = hwEvidence_;
    return report;
}

ExportReport Engine::exportRange(const std::filesystem::path& output, int64_t beginFrame, int64_t endFrame, int fps,const EncodeSettings& settings) {
    ExportReport report;
    const auto hz=settings.rate;
    const auto ch=settings.channels;
    if ((hz!=44100 && hz!=48000) || (ch!=1 && ch!=2) || settings.kbps<0 || settings.kbps>200000) {
        report.notes="unsupported output settings";return report;
    }
    int previous=-1;
    auto notify=[&](int64_t n) {
        if (!settings.progress || endFrame<=beginFrame) return;
        const int percent=int(std::clamp<int64_t>(n*100/(endFrame-beginFrame),0,99));
        if (percent>previous) settings.progress(previous=percent);
    };
    report.outputPath = pathToUtf8(output);
    if (!tractor_ || !profile_ || !completeGraph_) {
        report.notes = "graph is missing media or a required effect";
        return report;
    }
    if (output.empty() || beginFrame<0 || endFrame<=beginFrame ||
        (std::filesystem::exists(output) && !std::filesystem::is_regular_file(output))) {
        report.notes = "invalid export destination or range";
        return report;
    }
    for (const auto& [id, input] : media_) {
        std::error_code ec;
        if (std::filesystem::equivalent(input.path,output,ec)) {
            report.notes = "export would overwrite the source";
            return report;
        }
    }
    auto parent = std::filesystem::absolute(output).parent_path();
    std::filesystem::create_directories(parent);
    // A fresh directory on the destination volume keeps failed and partial
    // encodes away from existing files, including CLI exports.
    auto stage = parent / (".manduo-export-" + std::to_string(std::random_device{}()));
    if (!std::filesystem::create_directory(stage)) {
        report.notes = "cannot reserve temporary export directory";
        return report;
    }
    struct StagedOutput {
        std::filesystem::path path;
        ~StagedOutput() {
            std::error_code ec;
            std::filesystem::remove(path,ec);
            std::filesystem::remove(path.parent_path(),ec);
        }
    } staged{stage / output.filename()};
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    const auto ext=output.extension().string();
    if (ext==".wav" || ext==".png") {
        std::error_code ec;
        if (ext==".png") {
#ifdef MANDUO_STILL_IMAGE
            std::vector<uint8_t> pixels;
            int w{},h{};
            if (!getFrameRgb(beginFrame,w,h,pixels) || w<=0 || h<=0) { report.notes="frame unavailable";return report; }
            const auto path=QString::fromStdString(pathToUtf8(staged.path));
            if (!QImage(pixels.data(),w,h,3*w,QImage::Format_RGB888).save(path,"PNG") ||
                QImage(path).size()!=QSize(w,h)) { report.notes="frame validation failed"; return report; }
            report.width=w;
            report.height=h;
#else
            report.notes="still image module unavailable";
            return report;
#endif
        } else {
            const auto count=mulDivRound(endFrame-beginFrame,int64_t(hz)*profile->frame_rate_den,profile->frame_rate_num);
            if (count<=0 || count>(UINT32_MAX-36)/(ch*2)) {report.notes="WAV exceeds RIFF size";return report;}
            std::ofstream stream(staged.path,std::ios::binary);
            auto put=[&](uint32_t n,int bytes=4){for (int i=0;i<bytes;++i) stream.put(char((n>>(8*i))&255));};
            stream.write("RIFF",4);put(uint32_t(36+count*ch*2));stream.write("WAVEfmt ",8);
            put(16);put(1,2);put(ch,2);put(hz);put(hz*ch*2);put(ch*2,2);put(16,2);
            stream.write("data",4);put(uint32_t(count*ch*2));
            int64_t written=0;
            for (int64_t i=beginFrame; i<endFrame && stream; ++i) {
                int rate{},channels{};
                std::vector<int16_t> pcm;
                if (!getAudioS16(i,rate,channels,pcm,hz) || rate!=hz || channels<1 || pcm.empty()) {
                    report.notes="audio decode failed"; return report;
                }
                const auto limit=mulDivRound(i-beginFrame+1,int64_t(hz)*profile->frame_rate_den,profile->frame_rate_num);
                const auto n=limit-written;
                if (std::abs(int64_t(pcm.size()/channels)-n)>1) {report.notes="invalid audio frame duration";return report;}
                for (int64_t k=0;k<n;++k) {
                    const auto base=std::min<int64_t>(k,pcm.size()/channels-1)*channels;
                    const int l=pcm[base],r=pcm[base+std::min(channels-1,1)];
                    if (ch==1) put(uint16_t((l+r)/2),2);
                    else {put(uint16_t(l),2);put(uint16_t(r),2);}
                }
                notify(i+1-beginFrame);
                written=limit;
            }
            stream.close();
            if (!stream || written!=count || std::filesystem::file_size(staged.path,ec)!=uint64_t(44+count*ch*2) || ec) {
                report.notes="incomplete WAV";return report;
            }
            report.sampleRate=hz;
        }
        std::filesystem::rename(staged.path,output,ec);
        if (ec) {report.notes="destination in use";return report;}
        report.frameCount=ext==".png"?1:int(endFrame-beginFrame);
        return report;
    }
    const auto target = posixPath(staged.path);
    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int renderThreads = std::clamp(hwThreads > 0 ? hwThreads / 2 : 2, 2, 4);
    std::vector<std::string> rawCandidates;
    if (settings.hwAccel == "auto") {
        rawCandidates = {"h264_nvenc", "h264_qsv", "h264_mf", "libx264"};
    } else if (settings.hwAccel == "nvenc") {
        rawCandidates = {"h264_nvenc", "libx264"};
    } else if (settings.hwAccel == "qsv") {
        rawCandidates = {"h264_qsv", "libx264"};
    } else if (settings.hwAccel == "mf") {
        rawCandidates = {"h264_mf", "libx264"};
    } else {
        rawCandidates = {"libx264"};
    }
    std::vector<std::string> codecCandidates;
    for (const auto& c : rawCandidates) {
        if (c == "libx264" || avcodec_find_encoder_by_name(c.c_str()) != nullptr) {
            codecCandidates.push_back(c);
        }
    }
    if (codecCandidates.empty()) codecCandidates.push_back("libx264");
    auto* baseProducer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    std::string usedCodec;
    std::string lastFailure;
    for (size_t ci = 0; ci < codecCandidates.size(); ++ci) {
        const std::string& vcodec = codecCandidates[ci];
        const bool isLast = (ci + 1 == codecCandidates.size());
        std::error_code rmEc;
        std::filesystem::remove(staged.path, rmEc);
        mlt_consumer consumer = mlt_factory_consumer(profile, "avformat", nullptr);
        if (!consumer) {
            lastFailure = "avformat consumer unavailable";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "target", target.c_str());
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "vcodec", vcodec.c_str());
        if (vcodec == "h264_nvenc") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "preset", "p4");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "bf", "0");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "yuv420p");
        } else if (vcodec == "h264_qsv") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "nv12");
        } else if (vcodec == "h264_mf") {
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "hw_encoding", "1");
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "pix_fmt", "nv12");
        }
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "acodec", "aac");
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "mlt_audio_format", "f32le");
        mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "sample_fmt", "fltp");
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "real_time", 0);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "threads", renderThreads);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "terminate_on_pause", 1);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "width", profile->width);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "height", profile->height);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "frequency", hz);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "channels", ch);
        if (settings.kbps > 0) {
            auto kb = std::to_string(settings.kbps) + "k";
            mlt_properties_set(MLT_CONSUMER_PROPERTIES(consumer), "vb", kb.c_str());
        }
        // A cut has a zero-based consumer clock. Applying the source offset a
        // second time at the consumer discards the leading frames.
        auto cut = mlt_producer_cut(baseProducer, mlt_position(beginFrame), mlt_position(endFrame - 1));
        if (!cut) { mlt_consumer_close(consumer); report.notes = "cannot prepare range"; return report; }
        struct CutGuard { mlt_producer p; ~CutGuard() { mlt_producer_close(p); } } cutGuard{cut};
        auto* producer = cut;
        auto padding = mlt_filter_new();
        if (!padding) { mlt_consumer_close(consumer); report.notes = "AAC padding unavailable"; return report; }
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(padding), "remaining", int(endFrame - beginFrame));
        padding->process = [](mlt_filter filter, mlt_frame frame) {
            mlt_frame_push_audio(frame, filter);
            mlt_frame_push_audio(frame, reinterpret_cast<void*>(padAacTail));
            return frame;
        };
        if (mlt_producer_attach(producer, padding)) {
            mlt_filter_close(padding);
            mlt_consumer_close(consumer);
            report.notes = "cannot attach AAC padding";
            return report;
        }
        struct PaddingGuard {
            mlt_producer producer;
            mlt_filter filter;
            ~PaddingGuard() { mlt_producer_detach(producer, filter); mlt_filter_close(filter); }
        } paddingGuard{producer, padding};
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", "pause");
        mlt_producer_seek(producer, 0);
        mlt_properties_set_position(MLT_CONSUMER_PROPERTIES(consumer), "in", 0);
        mlt_properties_set_position(MLT_CONSUMER_PROPERTIES(consumer), "out", mlt_position(endFrame - beginFrame - 1));
        if (mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(producer)) || mlt_consumer_start(consumer)) {
            mlt_consumer_close(consumer);
            lastFailure = "cannot start encoder (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        const auto startClock = std::chrono::steady_clock::now();
        const auto exportDeadline = startClock
            + std::chrono::seconds(static_cast<long long>(std::max<int64_t>(300, (endFrame - beginFrame) * 10 / std::max(1, fps) + 180)));
        auto lastProgressClock = startClock;
        mlt_position lastPos = -1;
        bool timedOut = false;
        bool stalled = false;
        try {
            while (!mlt_consumer_is_stopped(consumer)) {
                const auto pos = mlt_consumer_position(consumer);
                notify(pos);
                const auto now = std::chrono::steady_clock::now();
                if (pos != lastPos) {
                    lastPos = pos;
                    lastProgressClock = now;
                }
                if (now - lastProgressClock > std::chrono::seconds(120)) {
                    mlt_consumer_stop(consumer);
                    stalled = true;
                    break;
                }
                if (now > exportDeadline) {
                    mlt_consumer_stop(consumer);
                    timedOut = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        } catch (...) {
            mlt_consumer_stop(consumer);
            mlt_consumer_close(consumer);
            throw;
        }
        mlt_consumer_close(consumer);
        if (stalled) {
            report.notes = "export stalled with no frame progress for 120s";
            return report;
        }
        if (timedOut) {
            report.notes = "export exceeded maximum wall-clock deadline";
            return report;
        }
        std::error_code szEc;
        if (std::filesystem::file_size(staged.path, szEc) < 1024 || szEc) {
            lastFailure = "MLT did not write a complete output file (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        // AAC padding can extend the container by a fraction of one frame.
        auto* check = mlt_factory_producer(profile, "avformat", target.c_str());
        if (!check) {
            lastFailure = "encoded file cannot be opened (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        mlt_producer_probe(check);
        auto meta = MLT_PRODUCER_PROPERTIES(check);
        const auto length = mlt_producer_get_length(check);
        const auto expected = endFrame - beginFrame;
        bool valid = length >= expected && length <= expected + 1 &&
            mlt_properties_get_int(meta, "video_index") >= 0 && mlt_properties_get_int(meta, "audio_index") >= 0;
        if (valid) {
            mlt_producer_seek(check, static_cast<mlt_position>(expected - 1));
            mlt_frame last = nullptr;
            mlt_service_get_frame(MLT_PRODUCER_SERVICE(check), &last, 0);
            uint8_t* bytes = nullptr;
            mlt_image_format format = mlt_image_none;
            int w = 0, h = 0;
            valid = last && !mlt_frame_is_test_card(last) &&
                    !mlt_frame_get_image(last, &bytes, &format, &w, &h, 0) && bytes &&
                    w == profile->width && h == profile->height;
            if (last) mlt_frame_close(last);
        }
        mlt_producer_close(check);
        if (!valid) {
            lastFailure = "encoded file failed stream, duration or final frame validation (" + vcodec + ")";
            if (isLast) { report.notes = lastFailure; return report; }
            continue;
        }
        usedCodec = vcodec;
        break;
    }
    harvestHwFlag();
    report.videoCodecUsed = usedCodec;
    report.usedHardwareEncode = (usedCodec != "libx264" && !usedCodec.empty());
    report.usedHardwareDecode = usedHardwareDecode_;
    const auto expected = endFrame - beginFrame;
    std::error_code fileError;
    report.width = profile->width;
    report.height = profile->height;
    std::filesystem::rename(staged.path,output,fileError);
    if (fileError) {
        report.notes = "cannot replace destination; close it or choose a different file";
        return report;
    }
    report.frameCount = static_cast<int>(expected);
    report.sampleRate = hz;
    report.notes = "exported via MLT avformat; frame-id and pulse comparison is done by the Python checker";
    return report;
}

void Engine::setMinFrames(int64_t frames) { minFrames_ = frames; }

static bool readRgb(mlt_frame frame, mlt_profile profile, int& width, int& height,
                    std::vector<uint8_t>& rgb, SwsContext*& scaler, int maxW, int maxH) {
    if (!mlt_frame_has_convert_image(frame)) {
        if (const auto converter = mlt_factory_filter(profile, "imageconvert", nullptr)) {
            mlt_filter_process(converter, frame);
            mlt_filter_close(converter);
        }
    }
    uint8_t* image = nullptr;
    auto format = mlt_image_rgb;
    if (mlt_frame_get_image(frame, &image, &format, &width, &height, 0) != 0
        || !image || width <= 0 || height <= 0 || format != mlt_image_rgb) return false;

    const auto bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 3;
    int bufferedBytes = 0;
    const auto stored = mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "image", &bufferedBytes);
    if (stored == image && bufferedBytes > 0 && static_cast<size_t>(bufferedBytes) < bytes) return false;
    // Keep the composed frame alive until scaling finishes. Only the bounded
    // preview crosses the MLT frame boundary, without a full-size staging copy.
    if ((maxW<=0 || width<=maxW) && (maxH<=0 || height<=maxH)) {
        rgb.assign(image,image+bytes);
        return true;
    }
    const double ratio=std::min(maxW>0 ? double(maxW)/width : 1., maxH>0 ? double(maxH)/height : 1.);
    const int tw=std::max(2,int(width*ratio)&~1), th=std::max(2,int(height*ratio)&~1);
    scaler=sws_getCachedContext(scaler,width,height,AV_PIX_FMT_RGB24,tw,th,AV_PIX_FMT_RGB24,
                                SWS_BILINEAR,nullptr,nullptr,nullptr);
    if (!scaler) return false;
    rgb.resize(size_t(tw)*th*3);
    const uint8_t* src[4]={image};
    uint8_t* dst[4]={rgb.data()};
    const int inStride[4]={width*3}, outStride[4]={tw*3};
    if (sws_scale(scaler,src,inStride,0,height,dst,outStride)!=th) return false;
    width=tw;
    height=th;
    return true;
}

bool Engine::getFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                         int maxDimension) {
    if (preview_ && maxDimension==preview_->limit && frame>=0 && frame<preview_->end)
        return preview_->take(frame,width,height,rgb);
    stopPreview();
    return renderFrameRgb(frame,width,height,rgb,maxDimension);
}

bool Engine::renderFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                            int maxDimension) {
    if (!tractor_) return false;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    if (frame < 0 || frame >= mlt_producer_get_playtime(producer)) return false;
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    mlt_producer_seek(producer, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
    if (!fr) return false;
    // Always render at native profile resolution so MLT composite/affine transitions
    // compute geometry against profile->width x profile->height without offset/cropping.
    width = profile ? profile->width : 0;
    height = profile ? profile->height : 0;
    const bool ok = readRgb(fr,profile,width,height,rgb,previewScaler_,maxDimension,maxDimension);
    mlt_frame_close(fr);
    return ok;
}

bool Engine::prepareSource(int width,int height,Rational rate) {
    if (!ok_ || profile_ || tractor_ || width<=0 || height<=0 || rate.num<=0 || rate.den<=0) return false;
    profile_=makeProfile(width,height,int(rate.num),int(rate.den));
    return profile_!=nullptr;
}

bool Engine::getMediaFrameRgb(const std::filesystem::path& media, int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                              int maxW, int maxH, Rational rate, bool randomAccess) {
#ifdef MANDUO_STILL_IMAGE
    const auto suffix=QString::fromStdString(media.extension().string()).toLower();
    if (suffix==".png" || suffix==".jpeg" || suffix==".jpg") {
        auto image=loadStill(media);
        if (image.isNull()) return false;
        if (maxW>0 && maxH>0) image=image.scaled(maxW,maxH,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        image=image.convertToFormat(QImage::Format_RGB888);
        width=image.width();height=image.height();rgb.resize(size_t(width)*height*3);
        for (int y=0;y<height;++y) std::memcpy(rgb.data()+size_t(y)*width*3,image.constScanLine(y),width*3);
        return true;
    }
#endif
    if (ok_ && !profile_ && rate.num>0 && rate.den>0)
        profile_=makeProfile(maxW>0?maxW:960,maxH>0?maxH:540,int(rate.num),int(rate.den));
    if (!ok_ || !profile_) return false;
    try {
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    auto current = static_cast<mlt_profile>(sourceProfile_);
    if (rate.num <= 0) rate = {profile->frame_rate_num,profile->frame_rate_den};
    if (!sourceProducer_ || sourcePath_ != media || !current ||
        current->frame_rate_num != rate.num || current->frame_rate_den != rate.den) {
        closeSourceProducer();
        current = mlt_profile_clone(profile);
        if (!current) return false;
        sourceProfile_ = current;
        current->frame_rate_num = int(rate.num);
        current->frame_rate_den = int(rate.den);
        const auto resource = posixPath(media);
        if (!hwAccel_.empty()) applyHwAccelEnvironment();
        auto* producer = mlt_factory_producer(current, "avformat", resource.c_str());
        if (!producer) return false;
        sourceProducer_ = producer;
        sourcePath_ = media;
        if (!hwAccel_.empty())
            mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "hwaccel", hwAccel_.c_str());
    }
    auto* prod = reinterpret_cast<mlt_producer>(sourceProducer_);
    // A single requested frame has an explicit position, never an advancing
    // transport. MLT's shuttle mode seeks to the preceding keyframe without
    // the extra two-second B-frame preroll used at normal playback speed.
    mlt_producer_set_speed(prod,randomAccess ? 2.0 : 1.0);
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(prod),"seek_threshold",randomAccess ? 8 : 64);
    mlt_producer_seek(prod, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(prod), &fr, 0);
    if (!fr) return false;
    int w = (maxW > 0) ? maxW : profile->width;
    int h = (maxH > 0) ? maxH : profile->height;
    const bool ok = readRgb(fr,profile,w,h,rgb,sourceScaler_,maxW,maxH);
    width = w;
    height = h;
    mlt_frame_close(fr);
    harvestHwFlag();
    return ok;
    } catch (const std::exception&) {
        return false;
    }
}

bool Engine::grabFrame(int64_t frame, const std::filesystem::path& ppmPath) {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
    if (!getFrameRgb(frame, w, h, rgb)) return false;
    std::filesystem::create_directories(ppmPath.parent_path());
    std::ofstream out(ppmPath, std::ios::binary);
    out << "P6\n" << w << " " << h << "\n255\n";
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    harvestHwFlag();
    return out.good();
}

bool Engine::getAudioS16(int64_t frame, int& sampleRate, int& channels, std::vector<int16_t>& pcm,int requestedRate) {
    pcm.clear();
    if (!tractor_) return false;
    auto* producer = mlt_tractor_producer(reinterpret_cast<mlt_tractor>(tractor_));
    auto* profile = reinterpret_cast<mlt_profile>(profile_);
    if (!producer) return false;
    mlt_producer_seek(producer, static_cast<mlt_position>(frame));
    mlt_frame fr = nullptr;
    mlt_service_get_frame(MLT_PRODUCER_SERVICE(producer), &fr, 0);
    if (!fr) return false;
    void* audio = nullptr;
    mlt_audio_format afmt = mlt_audio_s16;
    int freq = requestedRate;
    int ch = 2;
    const double fps=double(profile->frame_rate_num)/profile->frame_rate_den;
    int samples=mlt_audio_calculate_frame_samples(float(fps),freq,frame);
    if (mlt_frame_get_audio(fr,&audio,&afmt,&freq,&ch,&samples) || !audio || samples<=0 || ch<1) {
        mlt_frame_close(fr);
        return false;
    }
    const size_t count=size_t(samples)*ch;
    if (afmt==mlt_audio_s16) {
        auto* s16=static_cast<const int16_t*>(audio);
        pcm.assign(s16,s16+count);
    } else if (afmt==mlt_audio_f32le || afmt==mlt_audio_float) {
        pcm.resize(count);
        for (int i=0;i<samples;++i) for (int c=0;c<ch;++c) {
            const auto sample=static_cast<float*>(audio)[afmt==mlt_audio_float?c*samples+i:i*ch+c];
            pcm[i*ch+c]=int16_t(std::clamp(sample*32768.f,-32768.f,32767.f));
        }
    } else { mlt_frame_close(fr); return false; }
    sampleRate = freq;
    channels = ch;
    mlt_frame_close(fr);
    return true;
}

AuditionReport Engine::auditionToSpeakers(int64_t startFrame, int milliseconds) {
    AuditionReport report;
    if (milliseconds < 40) milliseconds = 40;
    if (milliseconds > 400) milliseconds = 400;  // keep self-test brief and quiet
    report.durationMs = milliseconds;
    std::vector<int16_t> pcm;
    int rate = 48000;
    int channels = 2;
    if (tractor_) {
        const int fps = 24;
        const int frames = std::max(1, (milliseconds * fps + 999) / 1000);
        for (int i = 0; i < frames; ++i) {
            int sr = 0, ch = 0;
            std::vector<int16_t> part;
            if (getAudioS16(startFrame + i, sr, ch, part) && !part.empty()) {
                if (sr > 0) rate = sr;
                if (ch > 0) channels = ch;
                pcm.insert(pcm.end(), part.begin(), part.end());
                report.framesPulled++;
            }
        }
    }
    if (pcm.empty() && tractor_) { report.notes="Source audio unavailable"; return report; }
    if (pcm.empty()) {
        // Device-path fallback: a short quiet tone so the speaker route can still be verified.
        const int samples = rate * milliseconds / 1000;
        pcm.resize(static_cast<size_t>(samples) * static_cast<size_t>(channels));
        const double amp = 0.05 * 32767.0;  // about -26 dBFS
        for (int i = 0; i < samples; ++i) {
            const auto s = static_cast<int16_t>(amp * std::sin(2.0 * 3.14159265358979323846 * 440.0 * i / rate));
            for (int c = 0; c < channels; ++c) pcm[static_cast<size_t>(i * channels + c)] = s;
        }
        report.notes = "tone-fallback";
    }
    int peak = 0;
    for (auto s : pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
    report.peak = peak;
    report.signalDetected = peak >= 32;
    // Courtesy attenuation if the source is very loud.
    if (peak > 8000) {
        const double g = 8000.0 / peak;
        for (auto& s : pcm) s = static_cast<int16_t>(s * g);
    }
#ifdef _WIN32
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = static_cast<WORD>(channels);
    fmt.nSamplesPerSec = static_cast<DWORD>(rate);
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = static_cast<WORD>(fmt.nChannels * fmt.wBitsPerSample / 8);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    HWAVEOUT out = nullptr;
    if (waveOutOpen(&out, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        report.notes = (report.notes.empty() ? "" : report.notes + "; ") + "waveOutOpen failed";
        return report;
    }
    report.deviceOpened = true;
    WAVEOUTCAPSA caps{};
    if (waveOutGetDevCapsA(reinterpret_cast<UINT_PTR>(out), &caps, sizeof(caps)) == MMSYSERR_NOERROR ||
        waveOutGetDevCapsA(WAVE_MAPPER, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
        report.deviceName = caps.szPname;
    } else {
        report.deviceName = "WAVE_MAPPER";
    }
    WAVEHDR hdr{};
    hdr.lpData = reinterpret_cast<LPSTR>(pcm.data());
    hdr.dwBufferLength = static_cast<DWORD>(pcm.size() * sizeof(int16_t));
    if (waveOutPrepareHeader(out, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (waveOutWrite(out, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            report.samplesWritten = static_cast<int>(pcm.size() / std::max(1, channels));
            const auto waitUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds + 80);
            while (!(hdr.dwFlags & WHDR_DONE) && std::chrono::steady_clock::now() < waitUntil) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        waveOutUnprepareHeader(out, &hdr, sizeof(hdr));
    }
    waveOutReset(out);
    waveOutClose(out);
#else
    report.notes = (report.notes.empty() ? "" : report.notes + "; ") + "speaker audition is Windows-only in this build";
#endif
    return report;
}

}  // namespace manduo::media
