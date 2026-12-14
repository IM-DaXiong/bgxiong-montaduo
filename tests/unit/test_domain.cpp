#include "domain/CommandApply.h"
#include "project/ProjectStore.h"
#include "project/SearchNormalize.h"
#include "application/MusicBudget.h"
#include <algorithm>
#include <cassert>
#include <ctime>
#include <filesystem>
#include <iostream>

using namespace montaduo;

#define CHECK(cond) do { if (!(cond)) { std::cerr << "CHECK failed: " #cond << "\n"; return 1; } } while (0)

static Sequence demoSequence() {
    Sequence s;
    s.sequenceId = "seq-1";
    s.frameRate = {24, 1};
    Track v;
    v.trackId = "V1";
    v.kind = TrackKind::Video;
    Track a;
    a.trackId = "A1";
    a.kind = TrackKind::Audio;
    s.videoTracks.push_back(v);
    s.audioTracks.push_back(a);
    return s;
}

static InsertClip insert(const Id& clip, const Id& track, int64_t b, int64_t e) {
    InsertClip c;
    c.clipId = clip;
    c.trackId = track;
    c.assetVersionId = "av-1";
    c.timeline = {b, e};
    c.sourceStart = {b * 1001, {1, 24}};
    c.sourceEnd = {e * 1001, {1, 24}};
    return c;
}

int main() {
    try {
        CHECK(ticksToProjectFrame(2500, {1, 24000}, {24, 1}) == 3);
        CHECK(ticksToProjectFrame(3750, {1, 90000}, {24, 1}) == 1);
        auto seq = demoSequence();
        {
            auto v=insert("v","V1",0,96), a=insert("a","A1",0,96);
            v.linkGroupId=a.linkGroupId="sync";
            v.sourceStart.pts=a.sourceStart.pts=12;
            v.sourceEnd.pts=a.sourceEnd.pts=108;
            auto pair=applyBatch(seq,{v,a}).sequence;
            SpliceRange shift{{24,48},{},"push",true};
            const auto pushed=applyCommand(pair,shift,0);
            CHECK(pushed.ok && pushed.newClipIds.size()==2);
            CHECK(findClip(pushed.sequence,"push-v")->sourceStart.pts==36);
            CHECK(findClip(pushed.sequence,"push-v")->timeline.begin==48);
            CHECK(findClip(pushed.sequence,"push-a")->linkGroupId==findClip(pushed.sequence,"push-v")->linkGroupId);
            CHECK(applyCommand(pushed.sequence,SpliceRange{{24,48},{},"gap",false,true},0).ok);
            CHECK(!applyCommand(pair,SpliceRange{{24,48},{},"gap",false,true},0).ok);
            auto extracted=applyCommand(pair,SpliceRange{{24,48},{},"cut"},0);
            CHECK(extracted.ok && findClip(extracted.sequence,"cut-a")->sourceStart.pts==60);
            CHECK(findClip(extracted.sequence,"cut-v")->timeline.end==72);
            CHECK(!applyCommand(pair,SpliceRange{{24,48},{"V1"},"partial"},0).ok);
            pair.audioTracks.front().locked=true;
            auto refused=applyCommand(pair,shift,0);
            CHECK(!refused.ok && refused.sequence.videoTracks==pair.videoTracks && refused.changes.empty());
        }
        auto r1 = applyCommand(seq, insert("clip-7", "V1", 192, 288), 0);
        CHECK(r1.ok);
        auto split = applyCommand(r1.sequence, SplitClip{"clip-7", 240, "clip-7b"}, 0);
        CHECK(split.ok);
        const auto* left = findClip(split.sequence, "clip-7");
        const auto* right = findClip(split.sequence, "clip-7b");
        CHECK(left && right);
        CHECK((left->timeline == HalfOpenRange{192, 240}));
        CHECK((right->timeline == HalfOpenRange{240, 288}));

        auto collide = applyCommand(r1.sequence, insert("clip-x", "V1", 200, 220), 0);
        CHECK(!collide.ok);
        CHECK(collide.error.code == "collision");

        std::vector<Command> ops;
        ops.push_back(insert("clip-a", "V1", 0, 24));
        ops.push_back(insert("clip-b", "V1", 12, 36));
        auto batch = applyBatch(demoSequence(), ops);
        CHECK(!batch.ok);
        CHECK(batch.error.index == 1);

        auto locked = r1.sequence;
        locked.videoTracks[0].locked = true;
        auto splitLocked = applyCommand(locked, SplitClip{"clip-7", 240, "clip-7b"}, 0);
        CHECK(!splitLocked.ok);
        CHECK(splitLocked.error.code == "track_locked");

        auto seq2 = demoSequence();
        seq2 = applyCommand(seq2, insert("c1", "V1", 0, 10), 0).sequence;
        seq2 = applyCommand(seq2, insert("c2", "V1", 10, 20), 0).sequence;
        seq2 = applyCommand(seq2, insert("c3", "V1", 20, 30), 0).sequence;
        auto rip = applyCommand(seq2, RippleDeleteClip{"c2"}, 0);
        CHECK(rip.ok);
        const auto* c3 = findClip(rip.sequence, "c3");
        CHECK(c3 && c3->timeline.begin == 10 && c3->timeline.end == 20);
        CHECK(!findClip(rip.sequence, "c2"));

        CHECK(isSupportedProjectRate(Rational{24000, 1001}));

        using montaduo::application::authorizeMusic;
        using montaduo::application::MusicRequest;
        CHECK(authorizeMusic(MusicRequest{"local", false, 0, 0}).ok);
        CHECK(authorizeMusic(MusicRequest{"paid", true, 0, 100}).code == "no_budget");
        CHECK(!authorizeMusic(MusicRequest{"paid", true, 0, 100}).ok);
        CHECK(authorizeMusic(MusicRequest{"paid", true, 50, 100}).code == "budget_exceeded");
        CHECK(authorizeMusic(MusicRequest{"paid", true, 200, 100}).ok);

        const auto tokens = project::shortTokens(project::normalizeText("压抑"));
        CHECK(std::find(tokens.begin(), tokens.end(), project::normalizeText("压抑")) != tokens.end() || tokens.size() >= 2);

        const auto dir = std::filesystem::temp_directory_path() / ("montaduo-domain-test-" + std::to_string(std::time(nullptr)));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        {
            auto store = project::ProjectStore::create(dir, "demo", "Demo", {24, 1});
            project::AssetVersionRecord asset;
            asset.assetVersionId = "av-1";
            asset.alias = "fixture";
            asset.mediaObjectId = "media-av-1";
            asset.sha256 = std::string(64, 'a');
            asset.byteSize = 1;
            store.upsertAsset(asset);
            EditBatch eb;
            eb.projectId = "demo";
            eb.sequenceId = "seq-1";
            eb.expectedRevision = 0;
            eb.requestId = "roughcut-07";
            eb.operations.push_back(insert("clip-7", "V1", 192, 288));
            const auto preview = store.preview(eb);
            CHECK(preview.ok);
            CHECK(store.currentRevision() == 0);
            const auto committed = store.commit(eb);
            CHECK(committed.ok);
            CHECK(committed.newRevision == 1);
            const auto again = store.commit(eb);
            CHECK(again.ok && again.newRevision == 1);
            EditBatch splitBatch = eb;
            splitBatch.requestId = "roughcut-07-split";
            splitBatch.expectedRevision = 1;
            splitBatch.operations = {SplitClip{"clip-7", 240, "clip-7b"}};
            const auto splitCommit = store.commit(splitBatch);
            CHECK(splitCommit.ok);
            CHECK(splitCommit.newRevision == 2);
            auto reopened = project::ProjectStore::open(dir);
            const auto loaded = reopened.loadSequence("seq-1");
            const auto* l = findClip(loaded, "clip-7");
            const auto* rgt = findClip(loaded, "clip-7b");
            CHECK(l && rgt);
            CHECK((l->timeline == HalfOpenRange{192, 240}));
            CHECK((rgt->timeline == HalfOpenRange{240, 288}));
        }
        std::filesystem::remove_all(dir, ec);

        // AddTrack, UnlinkClip, and alias undo stack.
        {
            auto seq = demoSequence();
            auto added = applyCommand(seq, AddTrack{"V2", TrackKind::Video, -1}, 0);
            CHECK(added.ok);
            CHECK(added.sequence.videoTracks.size() == 2);
            CHECK(added.sequence.videoTracks.back().trackId == "V2");
            auto dup = applyCommand(added.sequence, AddTrack{"V2", TrackKind::Video, -1}, 0);
            CHECK(!dup.ok);

            InsertClip v = insert("v-link", "V1", 0, 24);
            v.linkGroupId = std::string{"lnk-1"};
            InsertClip a = insert("a-link", "A1", 0, 24);
            a.linkGroupId = std::string{"lnk-1"};
            seq = applyCommand(demoSequence(), v, 0).sequence;
            seq = applyCommand(seq, a, 0).sequence;
            CHECK(findClip(seq, "v-link")->linkGroupId);
            CHECK(findClip(seq, "a-link")->linkGroupId);
            auto un = applyCommand(seq, UnlinkClip{"v-link"}, 0);
            CHECK(un.ok);
            CHECK(!findClip(un.sequence, "v-link")->linkGroupId);
            CHECK(!findClip(un.sequence, "a-link")->linkGroupId);
        }
        {
            const auto aliasDir = std::filesystem::temp_directory_path() / "montaduo-alias-undo";
            std::filesystem::remove_all(aliasDir, ec);
            auto store = project::ProjectStore::create(aliasDir, "alias-demo", "Alias");
            project::AssetVersionRecord asset;
            asset.assetVersionId = "av-alias";
            asset.alias = "before";
            asset.sourceNodeId = "av-alias";
            asset.mediaObjectId = "media-av-alias";
            asset.sha256 = std::string(64, 'b');
            asset.byteSize = 1;
            store.upsertAsset(asset);
            const auto renamed = store.commitAlias("av-alias", "after", "alias-1");
            CHECK(renamed.ok);
            CHECK(store.getAsset("av-alias")->alias == "after");
            // Force a real SQLITE_FULL specifically during history persistence.
            auto fullDuringHistory = [&](auto action) {
                auto db = store.raw();
                auto sql = [&](const char* s) {
                    project::check(sqlite3_exec(db, s, nullptr, nullptr, nullptr), db, "capacity fixture");
                };
                auto revision = store.currentRevision();
                sql("CREATE TABLE qa_growth(data BLOB);"
                    "CREATE TEMP TRIGGER limited BEFORE INSERT ON main.history_stack BEGIN "
                    "INSERT INTO qa_growth VALUES(zeroblob(1048576)); END;"
                    "PRAGMA max_page_count=1;");
                bool full = false;
                try { action(); }
                catch (const project::SqliteError& e) {
                    full = e.code == SQLITE_FULL && std::string(e.what()).find("insert history") != std::string::npos;
                }
                sql("PRAGMA max_page_count=1073741823; DROP TRIGGER limited; DROP TABLE qa_growth;");
                return full && store.currentRevision() == revision;
            };
            CHECK(fullDuringHistory([&] { store.undo({}, "fail-undo"); }));
            CHECK(store.getAsset("av-alias")->alias == "after");
            const auto undone = store.undo(renamed.undoToken, "alias-undo");
            CHECK(undone.ok);
            CHECK(store.getAsset("av-alias")->alias == "before");
            CHECK(fullDuringHistory([&] { store.redo({}, "fail-redo"); }));
            CHECK(fullDuringHistory([&] { store.commitAlias("av-alias", "bad", "fail-alias"); }));
            EditBatch failed;
            failed.projectId = "alias-demo";
            failed.sequenceId = "seq-1";
            failed.expectedRevision = store.currentRevision();
            failed.requestId = "fail-edit";
            failed.operations = {SetMarker{0, "full"}};
            CHECK(fullDuringHistory([&] { store.commit(failed); }));
            CHECK(store.getAsset("av-alias")->alias == "before");
            const auto redone = store.redo(undone.undoToken, "alias-redo");
            CHECK(redone.ok);
            CHECK(store.getAsset("av-alias")->alias == "after");
            std::filesystem::remove_all(aliasDir, ec);
        }

        std::cout << "PASS: domain split fixture, collision, lock, ripple, 23.976, idempotent commit, reopen, music budget gate, add-track, unlink, alias undo\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "EXCEPTION: " << ex.what() << "\n";
        return 2;
    }
}
