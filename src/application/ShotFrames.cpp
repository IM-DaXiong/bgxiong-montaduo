#include "ShotFrames.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <set>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>
}

#ifdef MONTADUO_STILL_IMAGE
#include <QImage>
#include <QString>
#include <QTransform>
#endif

namespace montaduo::application {
namespace {

inline uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline void yuvToRgb(int y, int u, int v, uint8_t& r, uint8_t& g, uint8_t& b) {
    const int c = y - 16;
    const int d = u - 128;
    const int e = v - 128;
    r = clampU8((298 * c + 409 * e + 128) >> 8);
    g = clampU8((298 * c - 100 * d - 208 * e + 128) >> 8);
    b = clampU8((298 * c + 516 * d + 128) >> 8);
}

bool avFrameToRgbScaled(const AVFrame* fr, int maxW, int maxH, std::vector<uint8_t>& outRgb, int& outW, int& outH) {
    if (!fr || fr->width <= 0 || fr->height <= 0) return false;
    const int sw = fr->width;
    const int sh = fr->height;
    int tw = sw;
    int th = sh;
    if ((maxW > 0 && sw > maxW) || (maxH > 0 && sh > maxH)) {
        const double sx = (maxW > 0) ? static_cast<double>(maxW) / static_cast<double>(sw) : 1.0;
        const double sy = (maxH > 0) ? static_cast<double>(maxH) / static_cast<double>(sh) : 1.0;
        const double s = std::min(sx, sy);
        tw = std::max(2, static_cast<int>(std::floor(sw * s)) & ~1);
        th = std::max(2, static_cast<int>(std::floor(sh * s)) & ~1);
    }
    outW = tw;
    outH = th;
    outRgb.assign(static_cast<size_t>(tw) * static_cast<size_t>(th) * 3, 0);

    const auto fmt = static_cast<AVPixelFormat>(fr->format);
    for (int ty = 0; ty < th; ++ty) {
        const int sy = std::min(sh - 1, (ty * sh) / th);
        for (int tx = 0; tx < tw; ++tx) {
            const int sx = std::min(sw - 1, (tx * sw) / tw);
            uint8_t r = 0, g = 0, b = 0;
            if ((fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P) && fr->data[0] && fr->data[1] && fr->data[2]) {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int u = fr->data[1][(sy / 2) * fr->linesize[1] + (sx / 2)];
                const int v = fr->data[2][(sy / 2) * fr->linesize[2] + (sx / 2)];
                yuvToRgb(y, u, v, r, g, b);
            } else if ((fmt == AV_PIX_FMT_YUV422P || fmt == AV_PIX_FMT_YUVJ422P) && fr->data[0] && fr->data[1] && fr->data[2]) {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int u = fr->data[1][sy * fr->linesize[1] + (sx / 2)];
                const int v = fr->data[2][sy * fr->linesize[2] + (sx / 2)];
                yuvToRgb(y, u, v, r, g, b);
            } else if ((fmt == AV_PIX_FMT_YUV444P || fmt == AV_PIX_FMT_YUVJ444P) && fr->data[0] && fr->data[1] && fr->data[2]) {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int u = fr->data[1][sy * fr->linesize[1] + sx];
                const int v = fr->data[2][sy * fr->linesize[2] + sx];
                yuvToRgb(y, u, v, r, g, b);
            } else if (fmt == AV_PIX_FMT_NV12 && fr->data[0] && fr->data[1]) {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int uvIdx = (sy / 2) * fr->linesize[1] + (sx & ~1);
                yuvToRgb(y, fr->data[1][uvIdx], fr->data[1][uvIdx + 1], r, g, b);
            } else if (fmt == AV_PIX_FMT_RGB24 && fr->data[0]) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 3;
                r = p[0]; g = p[1]; b = p[2];
            } else if (fmt == AV_PIX_FMT_BGR24 && fr->data[0]) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 3;
                r = p[2]; g = p[1]; b = p[0];
            } else if ((fmt == AV_PIX_FMT_RGBA || fmt == AV_PIX_FMT_RGB0) && fr->data[0]) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 4;
                r = p[0]; g = p[1]; b = p[2];
            } else if ((fmt == AV_PIX_FMT_BGRA || fmt == AV_PIX_FMT_BGR0) && fr->data[0]) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 4;
                r = p[2]; g = p[1]; b = p[0];
            } else if (fr->data[0]) {
                const uint8_t y = fr->data[0][sy * fr->linesize[0] + sx];
                r = g = b = y;
            }
            const size_t o = (static_cast<size_t>(ty) * static_cast<size_t>(tw) + static_cast<size_t>(tx)) * 3;
            outRgb[o] = r;
            outRgb[o + 1] = g;
            outRgb[o + 2] = b;
        }
    }
    return true;
}

struct DecodedRgb {
    int width{0};
    int height{0};
    std::vector<uint8_t> rgb;
};

// Decode a set of exact 0-based presentation-order frame indices from media via FFmpeg.
std::map<int64_t, DecodedRgb> decodeFramesByIndex(const std::filesystem::path& media,
                                                  const std::set<int64_t>& wantedFrames,
                                                  int maxW, int maxH) {
    std::map<int64_t, DecodedRgb> result;
    if (wantedFrames.empty()) return result;

#ifdef MONTADUO_STILL_IMAGE
    const auto extLower = QString::fromStdString(media.extension().string()).toLower();
    if (extLower == ".png" || extLower == ".jpg" || extLower == ".jpeg" || extLower == ".webp") {
        QImage img(QString::fromStdString(pathToUtf8(media)));
        if (!img.isNull()) {
            if (maxW > 0 && maxH > 0 && (img.width() > maxW || img.height() > maxH)) {
                img = img.scaled(maxW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            img = img.convertToFormat(QImage::Format_RGB888);
            DecodedRgb d;
            d.width = img.width();
            d.height = img.height();
            d.rgb.resize(static_cast<size_t>(d.width) * static_cast<size_t>(d.height) * 3);
            for (int y = 0; y < d.height; ++y) {
                std::memcpy(d.rgb.data() + static_cast<size_t>(y) * static_cast<size_t>(d.width) * 3,
                            img.constScanLine(y), static_cast<size_t>(d.width) * 3);
            }
            for (int64_t idx : wantedFrames) result[idx] = d;
            return result;
        }
    }
#endif

    AVFormatContext* raw = nullptr;
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "probesize", "5000000", 0);
    const int rc = avformat_open_input(&raw, pathToUtf8(media).c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (rc < 0 || !raw) return result;
    auto closeFmt = [](AVFormatContext* c) { avformat_close_input(&c); };
    std::unique_ptr<AVFormatContext, decltype(closeFmt)> fmtCtx(raw, closeFmt);
    if (avformat_find_stream_info(raw, nullptr) < 0) return result;

    const AVCodec* codec = nullptr;
    const int streamIdx = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (streamIdx < 0 || !codec) return result;

    auto freeCodec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeCodec)> dec(avcodec_alloc_context3(codec), freeCodec);
    if (!dec || avcodec_parameters_to_context(dec.get(), raw->streams[streamIdx]->codecpar) < 0) return result;
    dec->thread_count = 0;
    if (avcodec_open2(dec.get(), codec, nullptr) < 0) return result;

    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFr = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFr)> fr(av_frame_alloc(), freeFr);
    if (!pkt || !fr) return result;

    const int64_t maxWanted = *wantedFrames.rbegin();
    int64_t decodedIdx = 0;
    auto drain = [&]() {
        while (true) {
            const int r = avcodec_receive_frame(dec.get(), fr.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF || r < 0) break;
            if (wantedFrames.count(decodedIdx)) {
                DecodedRgb d;
                if (avFrameToRgbScaled(fr.get(), maxW, maxH, d.rgb, d.width, d.height)) {
                    result[decodedIdx] = std::move(d);
                }
            }
            ++decodedIdx;
            av_frame_unref(fr.get());
            if (decodedIdx > maxWanted) return true;
        }
        return false;
    };

    while (av_read_frame(raw, pkt.get()) >= 0) {
        if (pkt->stream_index == streamIdx) {
            if (avcodec_send_packet(dec.get(), pkt.get()) >= 0) {
                if (drain()) {
                    av_packet_unref(pkt.get());
                    return result;
                }
            }
        }
        av_packet_unref(pkt.get());
    }
    avcodec_send_packet(dec.get(), nullptr);
    drain();
    return result;
}

double computeLumaRgb(const std::vector<uint8_t>& rgb) {
    if (rgb.size() < 3) return 0.0;
    double s = 0.0;
    const size_t n = rgb.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        s += 0.299 * rgb[i * 3] + 0.587 * rgb[i * 3 + 1] + 0.114 * rgb[i * 3 + 2];
    }
    return s / static_cast<double>(n);
}

double computeSharpnessRgb(const std::vector<uint8_t>& rgb, int w, int h) {
    if (w < 3 || h < 3 || rgb.size() < static_cast<size_t>(w * h * 3)) return 0.0;
    double grad = 0.0;
    int count = 0;
    for (int y = 1; y < h - 1; y += 2) {
        for (int x = 1; x < w - 1; x += 2) {
            const size_t c = static_cast<size_t>((y * w + x) * 3);
            const size_t r = static_cast<size_t>((y * w + x + 1) * 3);
            const size_t d = static_cast<size_t>(((y + 1) * w + x) * 3);
            grad += std::abs(int(rgb[c]) - int(rgb[r])) + std::abs(int(rgb[c]) - int(rgb[d]));
            ++count;
        }
    }
    return count > 0 ? grad / count : 0.0;
}

double computeMadRgb(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    const size_t n = std::min(a.size(), b.size());
    if (n == 0) return 0.0;
    double s = 0.0;
    for (size_t i = 0; i < n; ++i) s += std::abs(int(a[i]) - int(b[i]));
    return s / static_cast<double>(n);
}

std::string sha256File(const std::filesystem::path& p, int64_t& byteSize) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    byteSize = static_cast<int64_t>(data.size());
    return project::sha256Bytes(data);
}

bool writePpmAtomic(const std::filesystem::path& dest, const std::vector<uint8_t>& rgb, int w, int h) {
    auto tmp = dest;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << w << " " << h << "\n255\n";
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    out.close();
    if (!out) return false;
    std::error_code ec;
    std::filesystem::rename(tmp, dest, ec);
    if (ec) {
        std::filesystem::remove(dest, ec);
        std::filesystem::rename(tmp, dest, ec);
    }
    return !ec;
}


bool writeJpegViaFFmpeg(const std::filesystem::path& dest, const std::vector<uint8_t>& rgb, int w, int h) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3) return false;
    const AVCodec* enc = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!enc) return false;
    auto freeCodec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeCodec)> ctx(avcodec_alloc_context3(enc), freeCodec);
    if (!ctx) return false;
    ctx->width = w;
    ctx->height = h;
    ctx->time_base = AVRational{1, 25};
    ctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
    ctx->flags |= AV_CODEC_FLAG_QSCALE;
    ctx->global_quality = FF_QP2LAMBDA * 3;
    if (avcodec_open2(ctx.get(), enc, nullptr) < 0) return false;

    auto freeFr = [](AVFrame* f) { av_frame_free(&f); };
    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    std::unique_ptr<AVFrame, decltype(freeFr)> fr(av_frame_alloc(), freeFr);
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    if (!fr || !pkt) return false;
    fr->format = ctx->pix_fmt;
    fr->width = w;
    fr->height = h;
    if (av_frame_get_buffer(fr.get(), 32) < 0) return false;

    for (int y = 0; y < h; ++y) {
        uint8_t* yRow = fr->data[0] + y * fr->linesize[0];
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3;
            const int r = rgb[o], g = rgb[o + 1], b = rgb[o + 2];
            yRow[x] = clampU8((77 * r + 150 * g + 29 * b + 128) >> 8);
        }
    }
    const int cw = (w + 1) / 2;
    const int ch = (h + 1) / 2;
    for (int cy = 0; cy < ch; ++cy) {
        const int sy = std::min(h - 1, cy * 2);
        uint8_t* uRow = fr->data[1] + cy * fr->linesize[1];
        uint8_t* vRow = fr->data[2] + cy * fr->linesize[2];
        for (int cx = 0; cx < cw; ++cx) {
            const int sx = std::min(w - 1, cx * 2);
            const size_t o = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 3;
            const int r = rgb[o], g = rgb[o + 1], b = rgb[o + 2];
            uRow[cx] = clampU8(((-43 * r - 85 * g + 128 * b + 128) >> 8) + 128);
            vRow[cx] = clampU8(((128 * r - 107 * g - 21 * b + 128) >> 8) + 128);
        }
    }
    fr->pts = 0;
    if (avcodec_send_frame(ctx.get(), fr.get()) < 0) return false;
    if (avcodec_receive_packet(ctx.get(), pkt.get()) < 0) return false;

    auto tmp = dest;
    tmp += ".tmp";
    std::ofstream out(tmp, std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(pkt->data), static_cast<std::streamsize>(pkt->size));
    out.close();
    if (!out) return false;
    std::error_code ec;
    std::filesystem::rename(tmp, dest, ec);
    if (ec) {
        std::filesystem::remove(dest, ec);
        std::filesystem::rename(tmp, dest, ec);
    }
    return !ec;
}

bool writeImageAtomic(const std::filesystem::path& dest, const std::vector<uint8_t>& rgb, int w, int h,
                      int rotation, const std::string& format, int& outW, int& outH) {
    outW = w;
    outH = h;
#ifdef MONTADUO_STILL_IMAGE
    QImage img(rgb.data(), w, h, w * 3, QImage::Format_RGB888);
    QImage copy = img.copy();
    if (rotation == 90 || rotation == 180 || rotation == 270) {
        QTransform tr;
        tr.rotate(static_cast<qreal>(rotation));
        copy = copy.transformed(tr);
    }
    outW = copy.width();
    outH = copy.height();
    auto tmp = dest;
    tmp += ".tmp";
    const char* qtFmt = (format == "jpeg" || format == "jpg") ? "JPEG" : "PNG";
    const int quality = (format == "jpeg" || format == "jpg") ? 90 : -1;
    if (!copy.save(QString::fromStdString(pathToUtf8(tmp)), qtFmt, quality)) {
        if (format == "jpeg" || format == "jpg") {
            QImage rgbCopy = copy.convertToFormat(QImage::Format_RGB888);
            std::vector<uint8_t> rotRgb(static_cast<size_t>(rgbCopy.width()) * static_cast<size_t>(rgbCopy.height()) * 3);
            for (int y = 0; y < rgbCopy.height(); ++y) {
                std::memcpy(rotRgb.data() + static_cast<size_t>(y) * static_cast<size_t>(rgbCopy.width()) * 3,
                            rgbCopy.constScanLine(y), static_cast<size_t>(rgbCopy.width()) * 3);
            }
            return writeJpegViaFFmpeg(dest, rotRgb, rgbCopy.width(), rgbCopy.height());
        }
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, dest, ec);
    if (ec) {
        std::filesystem::remove(dest, ec);
        std::filesystem::rename(tmp, dest, ec);
    }
    return !ec;
#else
    (void)rotation;
    (void)format;
    return writePpmAtomic(dest, rgb, w, h);
#endif
}

std::filesystem::path resolveAssetMedia(const project::ProjectStore& store, const project::AssetVersionRecord& rec) {
    if (rec.originalPath && !rec.originalPath->empty()) {
        auto p = pathFromUtf8(*rec.originalPath);
        if (std::filesystem::exists(p)) return p;
    }
    if (rec.relativePath && !rec.relativePath->empty()) {
        auto p = store.root() / *rec.relativePath;
        if (std::filesystem::exists(p)) return p;
    }
    return {};
}

}  // namespace

nlohmann::json selectShotRepresentativeFrames(const std::filesystem::path& media, const media::SourceClock& clock,
                                              int64_t inFrame, int64_t outFrame) {
    const int64_t total = clock.frameCount();
    if (total <= 0) return nlohmann::json::array();
    const int64_t lo = std::clamp<int64_t>(inFrame, 0, total - 1);
    const int64_t hi = std::clamp<int64_t>(outFrame > lo ? outFrame : lo + 1, lo + 1, total);
    const int64_t len = hi - lo;

    if (len == 1) {
        const auto t = clock.frameAt(lo);
        return nlohmann::json::array({{
            {"role", "representative"},
            {"frame", lo},
            {"pts", std::to_string(t.inPts)},
            {"inPts", std::to_string(t.inPts)},
            {"outPts", std::to_string(t.outPts)},
            {"singleFrameShot", true}
        }});
    }

    const int64_t sampleCount = std::min<int64_t>(len, 9);
    std::set<int64_t> wanted;
    std::vector<int64_t> orderedWanted;
    for (int64_t k = 0; k < sampleCount; ++k) {
        const int64_t f = (sampleCount == 1) ? lo : (lo + (k * (len - 1)) / (sampleCount - 1));
        if (wanted.insert(f).second) orderedWanted.push_back(f);
    }

    const auto decoded = decodeFramesByIndex(media, wanted, 160, 160);
    struct Sample {
        int64_t frame{0};
        double luma{0};
        double sharpness{0};
        double motion{0};
        bool isBlack{false};
    };
    std::vector<Sample> samples;
    std::vector<uint8_t> prevRgb;
    for (int64_t f : orderedWanted) {
        auto it = decoded.find(f);
        if (it == decoded.end()) continue;
        Sample s;
        s.frame = f;
        s.luma = computeLumaRgb(it->second.rgb);
        s.sharpness = computeSharpnessRgb(it->second.rgb, it->second.width, it->second.height);
        s.motion = prevRgb.empty() ? 0.0 : computeMadRgb(prevRgb, it->second.rgb);
        s.isBlack = (s.luma < 12.0);
        samples.push_back(s);
        prevRgb = it->second.rgb;
    }

    if (samples.empty()) {
        const int64_t mid = lo + len / 2;
        const auto t = clock.frameAt(mid);
        return nlohmann::json::array({{
            {"role", "representative"},
            {"frame", mid},
            {"pts", std::to_string(t.inPts)},
            {"inPts", std::to_string(t.inPts)},
            {"outPts", std::to_string(t.outPts)}
        }});
    }

    auto findFirstNonBlack = [&]() -> const Sample& {
        for (const auto& s : samples) if (!s.isBlack) return s;
        return samples.front();
    };
    auto findLastNonBlack = [&]() -> const Sample& {
        for (auto it = samples.rbegin(); it != samples.rend(); ++it) if (!it->isBlack) return *it;
        return samples.back();
    };
    const auto& firstStable = findFirstNonBlack();
    const auto& lastStable = findLastNonBlack();
    const auto sharpIt = std::max_element(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) {
        if (a.isBlack != b.isBlack) return a.isBlack;
        return a.sharpness < b.sharpness;
    });
    const auto peakIt = std::max_element(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) {
        return a.motion < b.motion;
    });

    auto makeEntry = [&](const std::string& role, const Sample& s) {
        const auto t = clock.frameAt(s.frame);
        return nlohmann::json{
            {"role", role},
            {"frame", s.frame},
            {"pts", std::to_string(t.inPts)},
            {"inPts", std::to_string(t.inPts)},
            {"outPts", std::to_string(t.outPts)},
            {"isBlack", s.isBlack},
            {"sharpness", s.sharpness},
            {"motion", s.motion}
        };
    };

    nlohmann::json out = nlohmann::json::array();
    out.push_back(makeEntry("representative", *sharpIt));
    if (firstStable.frame != sharpIt->frame) out.push_back(makeEntry("first_stable", firstStable));
    if (lastStable.frame != sharpIt->frame && lastStable.frame != firstStable.frame) {
        out.push_back(makeEntry("last_stable", lastStable));
    }
    if (peakIt->motion > 5.0 && peakIt->frame != sharpIt->frame &&
        peakIt->frame != firstStable.frame && peakIt->frame != lastStable.frame) {
        out.push_back(makeEntry("peak_change", *peakIt));
    }
    return out;
}

nlohmann::json exportShotFrames(project::ProjectStore& store, const ShotFrameExportRequest& req) {
    const auto asset = store.getAsset(req.assetVersionId);
    if (!asset) return {{"ok", false}, {"code", "asset_not_found"}, {"message", req.assetVersionId}};
    const auto media = resolveAssetMedia(store, *asset);
    if (media.empty() || !std::filesystem::exists(media)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "source media not found"}};
    }

    const auto clock = media::SourceClock::fromFile(media);
    if (clock.frameCount() <= 0) {
        return {{"ok", false}, {"code", "probe_failed"}, {"message", "cannot probe source media"}};
    }

    struct Target {
        std::string role;
        int64_t frame{0};
        double requestedMs{-1.0};
    };
    std::vector<Target> targets;

    for (double ms : req.explicitTimesMs) {
        const auto msInt = static_cast<int64_t>(std::llround(ms * 1000.0));
        const auto timing = clock.frameAtSeconds(Rational{msInt, 1000000});
        targets.push_back({"explicit_time", timing.frameIndex, ms});
    }
    for (int64_t f : req.explicitFrames) {
        const int64_t clamped = std::clamp<int64_t>(f, 0, clock.frameCount() - 1);
        targets.push_back({"explicit_frame", clamped, -1.0});
    }
    if (targets.empty()) {
        const auto inF = std::max<int64_t>(0, req.shotInFrame);
        const auto outF = (req.shotOutFrame > inF) ? req.shotOutFrame : clock.frameCount();
        const auto reps = selectShotRepresentativeFrames(media, clock, inF, outF);
        for (const auto& r : reps) {
            const std::string role = r.value("role", "representative");
            if (!req.roles.empty() && std::find(req.roles.begin(), req.roles.end(), role) == req.roles.end()) {
                continue;
            }
            targets.push_back({role, r.value("frame", int64_t{0}), -1.0});
        }
        if (targets.empty() && !reps.empty()) {
            targets.push_back({reps[0].value("role", "representative"), reps[0].value("frame", int64_t{0}), -1.0});
        }
    }

    const std::string fmt = (req.format == "jpeg" || req.format == "jpg") ? "jpeg" : "png";
    const std::string ext = (fmt == "jpeg") ? ".jpg" : ".png";
    const std::string mime = (fmt == "jpeg") ? "image/jpeg" : "image/png";
    const int maxW = std::clamp(req.maxWidth, 64, 3840);
    const int targetH = (clock.width > 0 && clock.height > 0)
                            ? std::max(64, (maxW * clock.height) / std::max(1, clock.width))
                            : (maxW * 9 / 16);

    std::set<int64_t> wantedFrames;
    for (const auto& tgt : targets) wantedFrames.insert(tgt.frame);
    const auto decoded = decodeFramesByIndex(media, wantedFrames, maxW, targetH);

    const auto exportDir = store.root() / "exports" / "shot-frames";
    std::error_code ec;
    std::filesystem::create_directories(exportDir, ec);

    nlohmann::json items = nlohmann::json::array();
    nlohmann::json failures = nlohmann::json::array();

    const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const int64_t expiresAt = nowSec + 3600;

    for (const auto& tgt : targets) {
        auto it = decoded.find(tgt.frame);
        if (it == decoded.end() || it->second.rgb.empty()) {
            failures.push_back({{"role", tgt.role}, {"frame", tgt.frame}, {"code", "decode_failed"}});
            continue;
        }
        const auto& d = it->second;
        const auto timing = clock.frameAt(tgt.frame);
        const std::string keySeed = req.assetVersionId + "|" + req.analysisRef + "|" +
                                    std::to_string(req.analysisRevision) + "|" + std::to_string(tgt.frame) + "|" +
                                    std::to_string(maxW) + "|" + fmt;
        const std::string artifactRef = "art-" + project::sha256Bytes(keySeed).substr(0, 16);
        const auto destPath = exportDir / (artifactRef + ext);
        int outW = d.width, outH = d.height;
        if (!writeImageAtomic(destPath, d.rgb, d.width, d.height, clock.rotation, fmt, outW, outH)) {
            failures.push_back({{"role", tgt.role}, {"frame", tgt.frame}, {"code", "write_failed"}});
            continue;
        }
        int64_t byteSize = 0;
        const std::string digest = sha256File(destPath, byteSize);
        const double inMs = static_cast<double>(timing.inPts) * clock.timeBase.toDouble() * 1000.0;
        const double outMs = static_cast<double>(timing.outPts) * clock.timeBase.toDouble() * 1000.0;

        nlohmann::json entry = {
            {"artifactRef", artifactRef},
            {"shotId", req.shotId},
            {"role", tgt.role},
            {"frame", timing.frameIndex},
            {"pts", std::to_string(timing.inPts)},
            {"inPts", std::to_string(timing.inPts)},
            {"outPts", std::to_string(timing.outPts)},
            {"absInPts", std::to_string(timing.absInPts)},
            {"absOutPts", std::to_string(timing.absOutPts)},
            {"displayIntervalMs", {inMs, outMs}},
            {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}},
            {"timestampQuality", clock.timestampQuality},
            {"width", outW},
            {"height", outH},
            {"rotationApplied", clock.rotation},
            {"mimeType", mime},
            {"byteSize", byteSize},
            {"sha256", digest},
            {"expiresAt", expiresAt},
            {"exportPath", pathToUtf8(destPath)}
        };
        if (tgt.requestedMs >= 0.0) entry["requestedMs"] = tgt.requestedMs;
        items.push_back(std::move(entry));
    }

    return {
        {"ok", true},
        {"assetVersionId", req.assetVersionId},
        {"analysisRef", req.analysisRef},
        {"analysisRevision", req.analysisRevision},
        {"shotId", req.shotId},
        {"exportedCount", static_cast<int64_t>(items.size())},
        {"frames", items},
        {"failures", failures}
    };
}

}  // namespace montaduo::application
