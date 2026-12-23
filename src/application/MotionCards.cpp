#include "MotionCards.h"
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <QImage>
#include <QtEndian>
#include <fstream>
#include <memory>
#include <stdexcept>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace montaduo::application {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
using project::sha256Bytes;

void checkCard(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

int integer(const Json& value, int min = 0, int max = INT32_MAX) {
    checkCard(value.is_number_integer() && value >= min && value <= max, "motion_invalid_integer");
    return value.get<int>();
}

std::string loadFile(const fs::path& file, uintmax_t maxBytes) {
    checkCard(fs::is_regular_file(file) && !fs::is_symlink(file), "motion_missing_file");
    const auto size = fs::file_size(file);
    checkCard(size > 0 && size <= maxBytes, "motion_invalid_size");
    std::ifstream input(file, std::ios::binary);
    std::string bytes(size, '\0');
    checkCard(bool(input.read(bytes.data(), size)) && input.peek() == EOF, "motion_read_failed");
    return bytes;
}

const Json& unique(const Json& rows, const char* key, const std::string& value) {
    checkCard(rows.is_array(), "motion_missing_list");
    const Json* found = nullptr;
    for (const auto& row : rows) {
        if (row.at(key) != value) continue;
        checkCard(!found, "motion_ambiguous_reference");
        found = &row;
    }
    checkCard(found, "motion_reference_missing");
    return *found;
}

// The bundled FFmpeg lacks zlib/PNG. Decode with Qt and encode QuickTime
// Animation losslessly so both the MLT player and exports retain alpha.
struct Mov {
    AVFormatContext* ctx{};
    ~Mov() {
        if (!ctx) return;
        if (ctx->pb) avio_closep(&ctx->pb);
        avformat_free_context(ctx);
    }
};

struct WorkDir {
    fs::path path;
    explicit WorkDir(const fs::path& dest) : path(dest / (".new-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        checkCard(fs::create_directory(path), "motion_import_busy");
    }
    ~WorkDir() {
        std::error_code ec;
        fs::remove(path / "card.mov", ec);
        fs::remove(path, ec);
    }
};

void mux(const fs::path& src, const fs::path& out, const Json& file, AVRational fps, int w, int h) {
    const auto path = pathToUtf8(out);
    Mov mov;
    checkCard(avformat_alloc_output_context2(&mov.ctx, nullptr, "mov", path.c_str()) >= 0 && mov.ctx, "motion_mux_unavailable");
    auto* stream = avformat_new_stream(mov.ctx, nullptr);
    checkCard(stream, "motion_stream_allocation_failed");
    stream->time_base = av_inv_q(fps);
    stream->avg_frame_rate = fps;
    auto releaseCodec = [](AVCodecContext* c){ avcodec_free_context(&c); };
    auto releaseFrame = [](AVFrame* f){ av_frame_free(&f); };
    std::unique_ptr<AVFrame,decltype(releaseFrame)> frame(av_frame_alloc(), releaseFrame);
    auto releasePacket = [](AVPacket* p){ av_packet_free(&p); };
    std::unique_ptr<AVPacket,decltype(releasePacket)> pkt(av_packet_alloc(), releasePacket);
    const auto* qtrle = avcodec_find_encoder(AV_CODEC_ID_QTRLE);
    std::unique_ptr<AVCodecContext,decltype(releaseCodec)> encoder(avcodec_alloc_context3(qtrle), releaseCodec);
    checkCard(qtrle && encoder && pkt && frame, "motion_encoder_unavailable");
    encoder->pix_fmt = AV_PIX_FMT_ARGB;
    encoder->width = w;
    encoder->height = h;
    encoder->time_base = av_inv_q(fps);
    encoder->framerate = fps;
    if (mov.ctx->oformat->flags & AVFMT_GLOBALHEADER) encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    checkCard(avcodec_open2(encoder.get(), qtrle, nullptr) >= 0 &&
              avcodec_parameters_from_context(stream->codecpar, encoder.get()) >= 0, "motion_encoder_unavailable");
    checkCard(avio_open(&mov.ctx->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0 &&
              avformat_write_header(mov.ctx, nullptr) >= 0, "motion_write_header_failed");
    auto encode = [&](AVFrame* input) {
        checkCard(avcodec_send_frame(encoder.get(), input) >= 0, "motion_encode_failed");
        while (true) {
            const int rc = avcodec_receive_packet(encoder.get(), pkt.get());
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
            checkCard(rc == 0, "motion_encode_failed");
            pkt->stream_index = stream->index;
            pkt->duration = 1;
            av_packet_rescale_ts(pkt.get(), encoder->time_base, stream->time_base);
            checkCard(av_write_frame(mov.ctx, pkt.get()) >= 0, "motion_write_packet_failed");
            av_packet_unref(pkt.get());
        }
    };
    std::string hashes;
    uint64_t bytes = 0;
    int index = 0;
    bool visible = false;
    for (const auto& entry : file.at("sequenceFiles")) {
        checkCard(integer(entry.at("index")) == index, "motion_frame_order");
        char name[48];
        std::snprintf(name, sizeof name, "frame_%06d.png", index);
        auto data = loadFile(src / name, 256 * 1024 * 1024);
        auto hash = sha256Bytes(data);
        checkCard(entry.at("size") == data.size() && entry.at("sha256") == hash, "motion_frame_digest");
        hashes += hash;
        bytes += data.size();
        auto image = QImage::fromData(reinterpret_cast<const uchar*>(data.data()), int(data.size()), "PNG");
        checkCard(!image.isNull() && image.hasAlphaChannel() && image.width() == w && image.height() == h,
                  "motion_invalid_rgba_frame");
        image = image.convertToFormat(QImage::Format_ARGB32);
        checkCard(!image.isNull(), "motion_invalid_rgba_frame");
        for (int y = 0; y < h; ++y) {
            auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
            for (int x = 0; x < w; ++x) {
                visible |= qAlpha(row[x]) > 0;
                row[x] = qToBigEndian(row[x]);
            }
        }
        frame->format = AV_PIX_FMT_ARGB;
        frame->width = w;
        frame->height = h;
        frame->data[0] = image.bits();
        frame->linesize[0] = int(image.bytesPerLine());
        frame->pts = index++;
        encode(frame.get());
        av_frame_unref(frame.get());
    }
    encode(nullptr);
    checkCard(visible, "motion_invisible_card");
    checkCard(file.at("size") == bytes && file.at("sha256") == sha256Bytes(hashes), "motion_sequence_digest");
    checkCard(av_write_trailer(mov.ctx) >= 0 && avio_closep(&mov.ctx->pb) >= 0, "motion_write_trailer_failed");
}

} // namespace

Json importMotionCard(project::ProjectStore& store, const Json& request) {
    for (const auto& [key, unused] : request.items()) {
        checkCard(key == "projectId" || key == "sequenceId" || key == "expectedRevision" || key == "bundleDir" ||
                  key == "sceneId" || key == "startFrame" || key == "replaceClipId", "motion_invalid_argument");
    }
    const auto projectId = store.projectId();
    checkCard(request.at("projectId") == projectId, "motion_project_changed");
    const auto revision = store.currentRevision();
    checkCard(request.at("expectedRevision").is_number_integer() &&
              request.at("expectedRevision") == revision, "motion_revision_changed");
    const auto seq = store.loadSequence(request.at("sequenceId").get<std::string>());
    checkCard(!seq.sequenceId.empty() && request.at("sequenceId") == seq.sequenceId, "motion_sequence_changed");
    const auto dir = pathFromUtf8(request.at("bundleDir").get<std::string>());
    checkCard(dir.is_absolute() && fs::is_directory(dir), "motion_bundle_dir_required");
    const auto root = fs::canonical(dir);
    const auto rawManifest = loadFile(root / "bundle.json", 32 * 1024 * 1024);
    const auto manifest = Json::parse(rawManifest);
    const auto& files = manifest.at("files");
    const auto& scenes = manifest.at("scenes");
    checkCard(manifest.at("schemaVersion") == 1 && manifest.at("version") == 1, "motion_bundle_version");
    // serde_json may use insertion order or sorted keys depending on host features.
    if (manifest.at("digest") != sha256Bytes(Json{{"scenes", scenes}, {"files", files}}.dump())) {
        using Ordered = nlohmann::ordered_json;
        const auto ordered = Ordered::parse(rawManifest);
        const Ordered body{{"scenes", ordered.at("scenes")}, {"files", ordered.at("files")}};
        checkCard(manifest.at("digest") == sha256Bytes(body.dump()), "motion_manifest_digest");
    }
    const auto sceneId = request.at("sceneId").get<std::string>();
    checkCard(!sceneId.empty() && sceneId.size() <= 64 && sceneId != "." && sceneId != ".." &&
        sceneId.find_first_of("/\\:") == std::string::npos && sceneId.find('\0') == std::string::npos, "motion_scene_id");
    const auto& scene = unique(scenes, "sceneId", sceneId);
    const auto rel = "scenes/" + sceneId + "/frames";
    checkCard(scene.at("artifactRefs") == Json::array({rel}) && scene.at("outputProfile") == "transparent-png-sequence"
              && scene.at("includeTemplateAudio") == false, "motion_requires_silent_png_sequence");
    const auto frames = root / pathFromUtf8(rel);
    checkCard(fs::canonical(frames) == frames, "motion_unsafe_path");
    const auto& file = unique(files, "relativePath", rel);
    checkCard(file.at("kind") == "pngSequence" && file.at("alpha").at("present") == true, "motion_alpha_required");
    const auto& timing = scene.at("timing");
    const auto& rate = timing.at("fps");
    AVRational fps{integer(rate.at("num"), 1, 1000000), integer(rate.at("den"), 1, 1000000)};
    checkCard(file.at("fps") == rate && int64_t(seq.frameRate.num) * fps.den == int64_t(seq.frameRate.den) * fps.num, "motion_fps_mismatch");
    const int count = integer(timing.at("durationFrames"), 1);
    checkCard(timing.at("basis") == "frames" || timing.at("basis") == "milliseconds", "motion_timing_basis");
    const int offset = timing.at("basis") == "frames" ? integer(timing.at("timelineOriginFrame")) : 0;
    const int start = request.contains("startFrame") ? integer(request.at("startFrame")) : integer(timing.at("startFrame")) - offset;
    checkCard(start >= 0 && count <= INT32_MAX - start && file.at("frameCount") == count &&
              file.at("sequenceFiles").is_array() && file.at("sequenceFiles").size() == count &&
              integer(timing.at("endFrame")) - integer(timing.at("startFrame")) == count, "motion_duration_mismatch");
    const int w = integer(file.at("width"), 1), h = integer(file.at("height"), 1);
    checkCard(w == seq.width && h == seq.height, "motion_size_mismatch");
    checkCard(!manifest.at("bundleId").get_ref<const std::string&>().empty() &&
              scene.at("templateRef").is_object() && integer(scene.at("sceneRevision"), 1) > 0, "motion_invalid_origin");
    const Json origin{{"bundleId",manifest.at("bundleId")}, {"sceneId",sceneId}, {"sceneRevision",scene.at("sceneRevision")},
                      {"templateRef",scene.at("templateRef")}, {"digest",manifest.at("digest")}};
    const auto token = sha256Bytes(origin.dump());
    const auto versionId = "motion-" + token;
    const auto replacement = request.value("replaceClipId", "");
    checkCard(!request.contains("replaceClipId") || !replacement.empty(), "motion_replace_missing");
    const auto trackId = "motion-" + sha256Bytes(seq.sequenceId).substr(0, 16);
    const auto clipId = replacement.empty() ? "card-" + token.substr(0, 16) + "-" + std::to_string(start) : replacement;
    Json ops = Json::array();
    const auto track = std::find_if(seq.videoTracks.begin(), seq.videoTracks.end(), [&](const auto& t){ return t.trackId == trackId; });
    if (track == seq.videoTracks.end()) {
        checkCard(replacement.empty(), "motion_replace_missing");
        ops.push_back({{"op","addTrack"},{"kind","video"},{"trackId",trackId}});
    } else {
        checkCard(!track->locked && !track->hidden, "motion_track_unavailable");
        bool matched = false;
        for (const auto& clip : track->clips) {
            if (!replacement.empty() && clip.clipId == replacement) {
                const auto previous = store.getAsset(clip.assetVersionId);
                checkCard(previous && previous->intent && clip.assetVersionId.starts_with("motion-") &&
                          Json::parse(*previous->intent).at("sceneId") == sceneId &&
                          clip.timeline.begin == start && clip.timeline.end == start + count, "motion_replace_mismatch");
                matched = true;
            } else {
                checkCard(clip.timeline.end <= start || clip.timeline.begin >= start + count, "motion_overlapping_clip");
            }
        }
        checkCard(replacement.empty() || matched, "motion_replace_missing");
    }

    const auto dest = fs::canonical(store.root()) / "motion-cards";
    fs::create_directory(dest);
    checkCard(fs::canonical(dest) == dest, "motion_unsafe_path");
    const auto out = dest / (versionId + ".mov");
    WorkDir stage(dest);
    const auto temp = stage.path / "card.mov";
    mux(frames, temp, file, fps, w, h);
    const auto info = media::probeLocal(temp, seq.frameRate);
    checkCard(info.video && !info.audio && info.frames == count && info.width == w && info.height == h, "motion_mux_probe_failed");
    const auto sha = project::sha256File(temp);
    if (!fs::exists(out)) {
        std::error_code ec;
        fs::create_hard_link(temp, out, ec);
        if (ec && !fs::exists(out)) fs::copy_file(temp, out);
    }
    checkCard(!fs::is_symlink(out) && project::sha256File(out) == sha, "motion_output_conflict");
    checkCard(store.currentRevision() == revision, "motion_revision_changed");
    project::AssetVersionRecord record;
    record.assetVersionId = versionId;
    record.alias = "动态模板 · " + sceneId;
    record.mediaObjectId = "media-" + versionId;
    record.originalPath = pathToUtf8(out);
    record.relativePath = pathToUtf8(out.lexically_relative(fs::canonical(store.root())));
    record.sha256 = sha;
    record.durationTicks = info.duration;
    record.timeBase = info.timeBase;
    record.width = w;
    record.height = h;
    record.kind = project::MediaKind::Video;
    record.hasAudio = false;
    record.intent = origin.dump();
    if (const auto existing = store.getAsset(versionId)) {
        checkCard(existing->sha256 == record.sha256 && existing->intent == record.intent, "motion_asset_conflict");
    } else {
        store.upsertAsset(record);
    }
    const Json tb{{"num",info.timeBase.num},{"den",info.timeBase.den}};
    Json edit{{"op",replacement.empty() ? "insertClip" : "replaceClip"},{"clipId",clipId},{"assetVersionId",versionId},
              {"sourceStart",{{"pts",0},{"timeBase",tb}}},{"sourceEnd",{{"pts",info.duration},{"timeBase",tb}}}};
    if (replacement.empty()) {
        edit["trackId"] = trackId;
        edit["timeline"] = {{"begin",start},{"end",start + count}};
    }
    ops.push_back(edit);
    Json batch{{"projectId",projectId},{"sequenceId",seq.sequenceId},{"expectedRevision",revision},
               {"requestId", "motion-" + sha256Bytes(ops.dump() + std::to_string(revision))},{"operations",ops}};
    return {{"ok",true},{"assetVersionId",versionId},{"origin",origin},{"clipId",clipId},{"trackId",trackId},
            {"batch",batch},{"timelineChanged",false},{"nextAction","montaduo_preview_edit"}};
}
} // namespace montaduo::application
