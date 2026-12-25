#include "ShotRhythm.h"
#include "media/AudioEnvelope.h"
#include "media/MediaProbe.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace montaduo::application {

nlohmann::json analyzeShotRhythm(const project::ProjectStore& store, const std::string& assetVersionId,
                                 const std::filesystem::path& media, const media::SourceClock& clock,
                                 const std::vector<ShotSpan>& shots, int audioTrackOrdinal) {
    (void)store;
    std::vector<double> durations;
    durations.reserve(shots.size());
    nlohmann::json shotPacing = nlohmann::json::array();
    for (const auto& s : shots) {
        const double dur = std::max(0.0, s.outSec - s.inSec);
        durations.push_back(dur);
        shotPacing.push_back({
            {"shotId", s.shotId},
            {"inSec", s.inSec},
            {"outSec", s.outSec},
            {"durationSec", dur}
        });
    }

    double medianDur = 0.0;
    if (!durations.empty()) {
        auto sorted = durations;
        std::sort(sorted.begin(), sorted.end());
        medianDur = sorted[sorted.size() / 2];
    }

    const auto audioStreams = media::probeAudioStreams(media);
    const bool hasAudio = !audioStreams.empty();
    nlohmann::json tracksJson = nlohmann::json::array();
    for (const auto& st : audioStreams) {
        tracksJson.push_back({
            {"ordinal", st.ordinal},
            {"streamIndex", st.streamIndex},
            {"sampleRate", st.sampleRate},
            {"channels", st.channels},
            {"codec", st.codec},
            {"language", st.language}
        });
    }

    nlohmann::json audioSummary = {
        {"hasAudio", hasAudio},
        {"selectedTrackOrdinal", audioTrackOrdinal},
        {"tracks", tracksJson},
        {"beatsStatus", hasAudio ? "insufficient_music_evidence" : "no_audio"},
        {"beats", nlohmann::json::array()},
        {"silenceSpans", nlohmann::json::array()},
        {"voicePeaksNotBeats", true}
    };

    if (hasAudio) {
        const double totalDur = (clock.durationPts > 0 && clock.timeBase.den > 0)
                                    ? (static_cast<double>(clock.durationPts) * clock.timeBase.toDouble())
                                    : (durations.empty() ? 0.0 : std::accumulate(durations.begin(), durations.end(), 0.0));
        const int buckets = std::clamp(static_cast<int>(std::ceil(totalDur * 10.0)), 1, 2000);
        const auto env = media::audioEnvelope(media, assetVersionId, buckets);
        if (!env.empty()) {
            double peak = 0.0;
            double sum = 0.0;
            for (const auto& b : env) {
                const double r = b.rms();
                peak = std::max(peak, r);
                sum += r;
            }
            const double mean = sum / static_cast<double>(env.size());
            audioSummary["meanLevel"] = mean;
            audioSummary["peakLevel"] = peak;
            const double bucketSec = (totalDur > 0.0) ? (totalDur / static_cast<double>(env.size())) : 0.1;
            size_t i = 0;
            while (i < env.size()) {
                if (env[i].rms() < 0.02) {
                    const size_t st = i;
                    while (i < env.size() && env[i].rms() < 0.02) ++i;
                    if ((i - st) * bucketSec >= 0.3) {
                        audioSummary["silenceSpans"].push_back({
                            {"beginSec", st * bucketSec},
                            {"endSec", i * bucketSec}
                        });
                    }
                } else {
                    ++i;
                }
            }
        }
    }

    return {
        {"ok", true},
        {"assetVersionId", assetVersionId},
        {"shotCount", static_cast<int64_t>(shots.size())},
        {"medianShotDurationSec", medianDur},
        {"shotPacing", shotPacing},
        {"audio", audioSummary}
    };
}

}  // namespace montaduo::application
