#include "domain/CommandApply.h"
#include "domain/PlayheadRipple.h"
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
            pair.markers={{0,"a"},{23,"b"},{24,"c"},{49,"d"}};
            pair.captions={{0,18,"gone"},{18,52,"keep"},{50,60,"tail"}};
            pair.audioTracks.front().clips[0].audio.fadeInFrames=6;
            CHECK(planRipple(pair,0,true,{},"head").ops.empty());
            auto plan=planRipple(pair,24,true,{},"head");
            CHECK(plan.confirm && plan.markers==4 && plan.captions==3);
            auto head=applyBatch(pair,plan.ops);
            CHECK(head.ok && findClip(head.sequence,"a")->audio.fadeInFrames==0);
            CHECK(findClip(head.sequence,"v")->sourceStart.pts==36 && findClip(head.sequence,"v")->timeline.end==72);
            CHECK(head.sequence.markers.size()==2 && head.sequence.markers.front().name=="c" && head.sequence.markers[1].frame==25);
            CHECK(head.sequence.captions.size()==2 && head.sequence.captions.front().begin==0 && head.sequence.captions.back().begin==26);
            auto tail=applyBatch(pair,planRipple(pair,24,false,{},"tail").ops);
            CHECK(tail.ok && findClip(tail.sequence,"v")->sourceEnd.pts==36 && findClip(tail.sequence,"a")->timeline.end==24);
            pair.audioTracks.front().locked=true;
            CHECK(planRipple(pair,24,true,{},"head").ops.empty());
            auto refused=applyCommand(pair,shift,0);
            CHECK(!refused.ok && refused.sequence.videoTracks==pair.videoTracks && refused.changes.empty());
        }
        {
            auto v=insert("derived","V1",100,180), a=insert("voice","A1",100,180);
            v.sourceStart.pts=a.sourceStart.pts=7;
            v.sourceEnd.pts=a.sourceEnd.pts=87;
            v.linkGroupId=a.linkGroupId="sync";
            auto pair=applyBatch(seq,{v,a}).sequence;
            CHECK(planRipple(pair,99,true,{},"p").ops.empty());
            CHECK(planRipple(pair,100,false,{},"p").ops.empty());
            CHECK(planRipple(pair,180,true,{},"p").ops.empty());
            for (const auto p:{101,132,179}) for (bool left:{true,false}) {
                auto plan=planRipple(pair,p,left,{},"p");
                CHECK(!plan.confirm && !plan.ops.empty());
                auto out=applyBatch(pair,plan.ops);
                CHECK(out.ok);
                for (const auto id:{"derived","voice"}) {
                    const auto* c=findClip(out.sequence,id);
                    CHECK(c && c->timeline.begin==100 && c->timeline.end==(left?280-p:p));
                    CHECK(c->sourceStart.pts==(left?p-93:7) && c->sourceEnd.pts==(left?87:p-93));
                }
            }
            // A linked peer can be entirely outside the cut and still lose sync.
            auto moved=pair;
            findClip(moved,"voice")->timeline={200,280};
            moved.audioTracks[0].name="VO";
            CHECK(planRipple(moved,132,true,{},"p").error.find("VO")!=std::string::npos);
            auto free=applyCommand(moved,UnlinkClip{"voice"},0).sequence;
            free.audioTracks[0].locked=true;
            CHECK(planRipple(free,132,true,{},"p").ops.empty());
            free.audioTracks[0].locked=false;
            auto shifted=applyBatch(free,planRipple(free,132,true,{},"p").ops);
            CHECK(shifted.ok && findClip(shifted.sequence,"voice")->timeline.begin==168);
            findClip(free,"derived")->groupId=findClip(free,"voice")->groupId="scene";
            CHECK(planRipple(free,132,true,{},"p").ops.empty());

            auto mixed=applyCommand(pair,UnlinkClip{"voice"},0).sequence;
            CHECK(planRipple(mixed,132,true,{},"p").ops.empty());
            mixed.videoTracks[0].target=true;
            auto* voice=findClip(mixed,"voice");
            voice->timeline={90,190};
            voice->sourceEnd.pts=107;
            voice->audio.fadeInFrames=voice->audio.fadeOutFrames=70;
            voice->transform.fadeIn=voice->transform.fadeOut=60;
            voice->transform.keys={{7,1},{107,2}};
            voice->groupId="scene";
            mixed.captions={{90,100,"before"},{90,140,"span"},{101,132,"gone"},{132,150,"next"}};
            mixed.markers={{99,"before"},{100,"gone"},{132,"keep"},{164,"later"}};
            auto plan=planRipple(mixed,132,true,{},"p");
            CHECK(plan.confirm && plan.captions==3 && plan.markers==3);
            auto out=applyBatch(mixed,plan.ops);
            CHECK(out.ok && out.newClipIds.size()==1);
            auto* l=findClip(out.sequence,"voice");
            auto* r=findClip(out.sequence,"p-voice");
            CHECK(l && r && l->sourceEnd.pts==17 && r->sourceStart.pts==49);
            CHECK(l->groupId=="scene" && r->groupId=="p-scene");
            CHECK(l->audio.fadeInFrames==10 && l->audio.fadeOutFrames==0);
            CHECK(r->audio.fadeInFrames==0 && r->audio.fadeOutFrames==58);
            CHECK(l->transform.fadeIn==10 && l->transform.fadeOut==0);
            CHECK(r->transform.fadeIn==0 && r->transform.fadeOut==58);
            CHECK(r->transform.keys==voice->transform.keys && l->transform.keys==voice->transform.keys);
            const auto& cues=out.sequence.captions;
            CHECK(cues.size()==3 && cues[0].end==100 && cues[1].begin==90 && cues[1].end==108);
            CHECK(cues[2].begin==100 && cues[2].end==118);
            const auto& marks=out.sequence.markers;
            CHECK(marks.size()==3 && marks[0].frame==99 && marks[1].name=="keep" && marks[1].frame==100);
            CHECK(marks[2].name=="later" && marks[2].frame==132);
            CHECK(planRipple(mixed,99,true,{},"p").ops.empty());
            auto preferred=planRipple(mixed,132,true,{"voice"},"p");
            CHECK(!preferred.ops.empty() && std::get<SpliceRange>(preferred.ops.front()).timeline.begin==90);
            findClip(mixed,"derived")->groupId="p-scene";
            CHECK(planRipple(mixed,132,true,{},"p").ops.empty());
        }
        {
            auto samples=demoSequence();
            samples.frameRate={30000,1001};
            auto a=insert("bed","A1",0,100);
            a.sourceStart={0,{1,48000}};
            a.sourceEnd={160160,{1,48000}};
            samples=applyBatch(samples,{a}).sequence;
            for (int n=1;n<=50;++n) {
                auto plan=planRipple(samples,1,true,{},"sample");
                CHECK(!plan.ops.empty());
                auto out=applyBatch(samples,plan.ops);
                CHECK(out.ok);
                samples=std::move(out.sequence);
                const auto* bed=findClip(samples,"bed");
                CHECK(bed && bed->sourceStart.pts==(8008*n+2)/5 && bed->sourceEnd.pts==160160);
                CHECK(bed->timeline.duration()==100-n);
            }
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
            auto ripple=splitBatch;
            ripple.requestId="roughcut-07-ripple";
            ripple.expectedRevision=2;
            ripple.operations=planRipple(loaded,212,true,{"clip-7"},"join").ops;
            CHECK(!ripple.operations.empty() && reopened.preview(ripple).ok && reopened.currentRevision()==2);
            const auto edited=reopened.commit(ripple);
            CHECK(edited.ok);
            const auto undone=reopened.undo(edited.undoToken,"undo-join");
            CHECK(undone.ok && reopened.loadSequence("seq-1").videoTracks==loaded.videoTracks);
            CHECK(reopened.redo(undone.undoToken,"redo-join").ok);
            auto restored=project::ProjectStore::open(dir).loadSequence("seq-1");
            CHECK(restored.videoTracks==applyBatch(loaded,ripple.operations).sequence.videoTracks);
            CHECK(findClip(restored,"clip-7b")->timeline.begin==220);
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
