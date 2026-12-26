#!/usr/bin/env python3
"""M24 P5/V5 Manduo motion project, media catalog, and reference inventory contract acceptance (A10/A16/A28/A45)."""
import pathlib
import hashlib
import json
import os
import subprocess
from pathlib import Path

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cli(runtime, project, arg, env):
    r = subprocess.run([runtime / "manduo-cli.exe", "motion", project, "-"],
                       input=json.dumps(arg), encoding="utf-8", capture_output=True, env=env, timeout=45)
    out = json.loads(r.stdout)
    assert r.returncode == (0 if out["ok"] else 2), (out,r.stderr)
    return out


def inspect_render(source, out, bundle, work):
    from PIL import Image
    import numpy as np
    from test_agent_review import run_ffprobe
    meta = run_ffprobe(out)
    streams = {s["codec_type"]:s for s in meta["streams"]}
    video = streams["video"]
    assert (video["width"],video["height"],video["r_frame_rate"],video["nb_frames"]) == (640,360,"25/1","500")
    assert "audio" in streams
    def extract(file, mode):
        return subprocess.check_output(["ffmpeg","-v","error","-i",file,*mode,"-"])
    def rgb(file):
        fmt = ["-vf",r"select=eq(n\,99)+eq(n\,150)+eq(n\,200)","-vsync","0","-pix_fmt","rgb24","-f","rawvideo"]
        return np.frombuffer(extract(file,fmt),np.uint8).reshape(3,360,640,3).astype(float)
    def pcm(file):
        return np.frombuffer(extract(file,["-vn","-ac","1","-ar","8000","-f","f32le"]),np.float32)[:159000]
    corr = np.corrcoef(pcm(source),pcm(out))[0,1]
    assert corr > .90, corr
    base,render = rgb(source),rgb(out)
    manifest = json.loads((bundle/"bundle.json").read_text("utf-8"))
    png = bundle/manifest["files"][0]["relativePath"]/"frame_000050.png"
    layer = np.array(Image.open(png).convert("RGBA")).astype(float)
    expected = base.copy()
    alpha = layer[:,:,3:]/255.
    expected[1] = layer[:,:,:3]*alpha+base[1]*(1.-alpha)
    delta = abs(expected-render)
    for i,n in enumerate([99,150,200]):
        Image.fromarray(render[i].astype(np.uint8)).save(work/f"program-{n}.png")
    mask = (alpha[:,:,0]>.8)
    assert mask.sum()>500
    mae = delta[1][mask].mean()
    unchanged = abs(render[1]-base[1])[mask].mean()
    results = dict(sha256=digest(out),frames=500,audioCorrelation=corr,overlayError=mae,baseError=unchanged,
                   before=delta[0].mean(),after=delta[2].mean(),outside=delta[1][alpha[:,:,0]==0].mean())
    (work/"render.json").write_text(json.dumps(results,indent=2),encoding="utf-8")
    assert mae < 15 and mae < unchanged and max(results[k] for k in ("before","after","outside")) < 10, results
    print(results)


def replacement(runtime, work, bundle):
    """A10. Replace, undo, save-as and compare references after actual process exits."""
    from test_agent_review import McpClient
    env = os.environ.copy()
    env.pop("BGXIONG_CREATOR_CLI",None)
    project, copy = work/"project",work/"project-copy"
    events = work/"replace.jsonl"
    def invoke(name,**args):
        data = c.call("manduo_"+name,args)
        with events.open("a",encoding="utf-8") as f:
            print(json.dumps([name,args,data],ensure_ascii=False),file=f)
        assert data.get("ok",True),data
        return data
    def clip():
        tracks = invoke("dump_sequence",sequenceId="seq-1")["sequence"]["videoTracks"]
        return next(t["clips"][0] for t in tracks if t["trackId"].startswith("motion-"))
    c = McpClient(runtime/"manduo-mcp.exe",env)
    try:
        loaded = invoke("open_project",path=str(project))
        target = dict(projectId=loaded["projectId"],sequenceId="seq-1",expectedRevision=loaded["revision"])
        old = clip()
        card = invoke("import_motion_card",**target,bundleDir=str(bundle),sceneId="screen-inset",
                      startFrame=100,replaceClipId=old["clipId"])
        invoke("preview_edit",batch=card["batch"])
        assert clip()==old
        edit = invoke("commit_edit",batch=card["batch"])
        updated = clip()
        assert (updated["clipId"],updated["timeline"])==(old["clipId"],old["timeline"])
        assert updated["assetVersionId"]!=old["assetVersionId"]
        invoke("undo",undoToken=edit["undoToken"],requestId="undo-replacement")
        assert clip()==old
        invoke("save_as",path=str(copy))
    finally:
        c.close()
    scopes = set()
    for dest in (project,copy):
        c = McpClient(runtime/"manduo-mcp.exe",env)
        try:
            invoke("open_project",path=str(dest))
            assert clip()==old
            record = invoke("motion_project",action="local.references")
            assert record["pending"] and len(record["data"]["references"])==3,record
            scopes.add(record["data"]["endpointScopeId"])
            for item in (old,updated):
                detail = invoke("asset_detail",assetVersionId=item["assetVersionId"])
                media = Path(detail["resolvedPath"])
                assert media.is_file() and media.parent==dest/"motion-cards",media
                assert digest(media)==digest(project/"motion-cards"/media.name)
                assert json.loads(detail["intent"])["sceneId"]=="screen-inset"
        finally:
            c.close()
    assert len(scopes)==2,scopes
    print("Saved independent projects and verified current and historical MOV",scopes)


def exercise(runtime, source, bundle, work):
    from test_agent_review import McpClient as BaseClient
    class McpClient(BaseClient):
        def rpc(self,method,params=None):
            out = super().rpc(method,params)
            if method=="initialize":
                self.init = out
            return out
    work.mkdir(parents=True,exist_ok=False)
    project = work/"project"
    manifest = json.loads((bundle/"bundle.json").read_text("utf-8"))
    scene = manifest["scenes"][0]
    env = os.environ.copy()
    env.pop("BGXIONG_CREATOR_CLI",None)
    project_id = "manduo-"+hashlib.sha256(str(work).encode()).hexdigest()[:16]
    log = work/"offline.jsonl"
    def invoke(name, check=True, **args):
        result = c.call("manduo_"+name,args)
        with log.open("a",encoding="utf-8") as f:
            print(json.dumps([name,args,result],ensure_ascii=False),file=f)
        if check: assert result.get("ok",True),result
        return result
    def dump():
        return json.dumps(invoke("dump_sequence",sequenceId="seq-1"),sort_keys=True)
    c = McpClient(runtime/"manduo-mcp.exe",env)
    try:
        init = c.init
        assert all(term in init["instructions"] for term in ("也可以不加","混搭","manduo_motion_project"))
        assert "manduo_motion_project" in [x["name"] for x in c.rpc("tools/list")["tools"]]
        invoke("create_project",path=str(project),projectId=project_id,fps=25,width=640,height=360)
        caps = invoke("motion_project",action="capabilities")
        assert not caps["hostConnected"]
        assert invoke("import_asset",assetVersionId="base",alias="原片",mediaPath=str(source))["online"]
        tb = dict(num=1,den=25)
        target = dict(projectId=project_id,sequenceId="seq-1",expectedRevision=0)
        batch = dict(**target,requestId="base",operations=[dict(op="insertClip",trackId=t,clipId=t+"-base",
                   assetVersionId="base",timeline=dict(begin=0,end=500),sourceStart=dict(pts=0,timeBase=tb),
                   sourceEnd=dict(pts=500,timeBase=tb)) for t in ("V1","A1")])
        invoke("preview_edit",batch=batch)
        target["expectedRevision"] = invoke("commit_edit",batch=batch)["revision"]
        before = dump()
        card = invoke("import_motion_card",**target,bundleDir=str(bundle),sceneId=scene["sceneId"],startFrame=100)
        invoke("preview_edit",batch=card["batch"])
        assert before==dump() and not card["timelineChanged"]
        applied = invoke("commit_edit",batch=card["batch"])
        assert card["assetVersionId"] in dump()
        undo = invoke("undo",undoToken=applied["undoToken"],requestId="undo-card")
        assert card["assetVersionId"] not in dump()
        redo = invoke("redo",undoToken=undo["undoToken"],requestId="redo-card")
        target["expectedRevision"] = redo["revision"]
        after = dump()
        assert card["assetVersionId"] in after
        offline = invoke("motion_project",False,action="motion.storage.reconcile",**target)
        assert not offline["ok"] and offline["pending"]
        refs = offline["data"]["references"]
        assert len(refs)==2 and refs[1]["startFrame"]==100 and refs[1]["endFrame"]==200, offline
        assert all(r["objectId"]==manifest["bundleId"] for r in refs)
    finally:
        c.close()
    local = cli(runtime,project,dict(action="local.references",**target),env)
    assert local["pending"] and local["receiptId"]==offline["receiptId"]
    c = McpClient(runtime/"manduo-mcp.exe",env)
    try:
        invoke("open_project",path=str(project))
        assert dump()==after
        media = invoke("motion_project",action="local.media",**target)
        assert len(media["data"]["items"])==2
        assert all(i["readability"]=="ready" for i in media["data"]["items"])
        assert next(i for i in media["data"]["items"] if i["assetId"]=="base")["hasAudio"]
        invoke("export_job",outputPath=str(work/"program.mp4"),captions=False)
    finally:
        c.close()
    inspect_render(source,work/"program.mp4",bundle,work)

import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
APP = ROOT / "src" / "application"

def assert_contains(path: pathlib.Path, needles: list[str], label: str) -> None:
    assert path.exists(), f"missing {label}: {path}"
    text = path.read_text(encoding="utf-8")
    for n in needles:
        assert n in text, f"{label} ({path.name}) missing expected symbol/rule: {n}"

def on_host(runtime, work, mode, isolated_root):
    from test_agent_review import McpClient
    import time
    env = os.environ.copy()
    assert Path(env["BGXIONG_CREATOR_DATA_ROOT"]).resolve()==isolated_root
    log = work / f"{mode}.jsonl"
    def record(name,args,out):
        with log.open("a",encoding="utf-8") as f:
            print(json.dumps([name,args,out],ensure_ascii=False),file=f)
    def creator(name,params):
        r = subprocess.run([env["BGXIONG_CREATOR_CLI"],"--data-root",isolated_root,"--json","call",name,"--file","-"],
                           input=json.dumps(params),capture_output=True,encoding="utf-8",timeout=60,env=env)
        result=json.loads(r.stdout)["structuredContent"]
        record(name,params,result)
        assert result["ok"],result
        return result["data"]
    def invoke(name,**args):
        data=c.call("manduo_"+name,args)
        record(name,args,data)
        assert data.get("ok",True),data
        return data
    def run(action,params=None,readonly=False,check=True):
        args=dict(**target,action=action,params=params or {})
        restricted={**env,"BGXIONG_CREATOR_READ_ONLY":"1"} if readonly else env
        out=cli(runtime,project,args,restricted)
        record("cli",args,out)
        assert out.get("ok")==check,(action,out)
        return out
    def bind(path):
        nonlocal project,target
        project=path
        caps=cli(runtime,project,{"action":"capabilities"},env)
        record("capabilities",{},caps)
        assert caps["hostConnected"] and "motion.project.get" in caps["actions"],caps
        target={k:caps[k] for k in ("projectId","sequenceId","expectedRevision")}
    def mcp_action(action,params=None):
        return invoke("motion_project",**target,action=action,params=params or {})
    project=target=None
    if mode=="storage":
        motion=isolated_root/"motion"
        sha=digest(work/"sample.mp4")
        rel=f"preview-cache/preview-{sha}.mp4"
        sample=motion/rel
        assert sample.is_file() and digest(sample)==sha
        bundles=set()
        for path in [work/"project",work/"project-copy"]:
            bind(path)
            inv=run("local.references")
            assert len(inv["data"]["references"])==3
            bundles.update(i["bundleId"] for i in inv["data"]["references"])
            denied=run("motion.storage.reconcile",readonly=True,check=False)
            assert denied["code"]=="motion_read_only"
            ack=run("motion.storage.reconcile")
            assert not ack["pending"] and ack["receiptId"]==inv["receiptId"]
            duplicate=run("motion.storage.reconcile")
            assert duplicate["host"]["data"]["referenceRevision"]==ack["host"]["data"]["referenceRevision"]
            assert not run("local.references")["pending"]
        for bid in bundles:
            v=run("motion.storage.references",dict(objectId=bid),readonly=True)
            assert "manduoProject" in json.dumps(v["data"]["verdict"])
        policy=creator("motion.storage.policy.get",{})
        previous=policy["minAgeHoursForCache"]
        def age(n,rev):
            return creator("motion.storage.policy.update",dict(policy={"minAgeHoursForCache":n},
                expectedPolicyVersion=rev,requestId="manduo-age-"+str(rev)))
        def item(preview):
            return next(i for i in preview["items"] if i["relPath"]==rel)
        orig=creator("motion.storage.preview",{})
        if previous:
            assert item(orig)["action"]=="skip"
            temp=age(0,policy["policyVersion"])
        run_id=None
        try:
            plan=creator("motion.storage.preview",{})
            candidate=item(plan)
            assert candidate["action"]=="quarantine",candidate
            assert all(next(i for i in plan["items"] if i["relPath"]=="bundles/"+b)["action"]=="skip" for b in bundles)
            run("motion.storage.apply",dict(previewToken=plan["previewToken"],objectIds=[candidate["objectId"]]),readonly=True,check=False)
            result=creator("motion.storage.apply",dict(previewToken=plan["previewToken"],
                           objectIds=[candidate["objectId"]],requestId="manduo-cache-"+sha[:16]))
            run_id=result["cleanupRunId"]
            assert not sample.exists() and result["quarantinedCount"]==1
            print("quarantined",run_id,result["quarantinedBytes"],flush=True)
            for name in ["project","project-copy"]:
                bind(work/name)
                c=McpClient(runtime/"manduo-mcp.exe",env)
                try:
                    invoke("open_project",path=str(project))
                    material=mcp_action("local.media")
                    assert len(material["data"]["items"])==3 and all(i["readability"]=="ready" for i in material["data"]["items"])
                    dest=work/(name+"-quarantined.mp4")
                    invoke("export_job",outputPath=str(dest),captions=False)
                    print(name,digest(dest),flush=True)
                    assert digest(dest)==digest(work/"program.mp4")
                finally:
                    c.close()
        finally:
            try:
                if run_id:
                    undo=creator("motion.storage.undo",dict(cleanupRunId=run_id))
                    assert digest(sample)==sha and undo["restoredCount"]==1,undo
                    print("restored",sha)
            finally:
                if previous:
                    assert age(previous,temp["policyVersion"])["minAgeHoursForCache"]==previous
        return
    placement=work/"placement"
    if mode=="project" and not placement.exists():
        c=McpClient(runtime/"manduo-mcp.exe",env)
        try:
            for event in (work/"offline.jsonl").read_text("utf-8").splitlines():
                name,args,_=json.loads(event)
                if name=="create_project":
                    pid=args["projectId"]+"-placement"
                    invoke(name,**{**args,"projectId":pid,"path":str(placement)})
                if name=="import_asset":
                    invoke(name,**args)
                if name=="commit_edit":
                    args["batch"]["projectId"]=pid
                    invoke("preview_edit",**args)
                    invoke(name,**args)
                    break
        finally:
            c.close()
    bind(placement)
    linkage=work/"draft.json"
    if mode=="project":
        opened=run("motion.project.open",{"displayName":"剪辑台联动","createIfMissing":True})["data"]
        ids=dict(motionProjectId=opened["project"]["motionProjectId"],sourceId=opened["source"]["sourceId"])
        assert creator("motion.project.get",ids)["draft"]==opened["draft"]
        linkage.write_text(json.dumps(ids),encoding="utf-8")
        print(ids)
        denied=run("motion.project.save",ids,True,False)
        assert denied["code"]=="motion_read_only"
        mismatch=cli(runtime,project,dict(**{**target,"projectId":"not-this-project"},action="motion.project.save",params=ids),env)
        assert mismatch["code"]=="motion_project_changed"
        record("wrong_target",{},mismatch)
        initial=opened["draft"]["latestValidRevision"]
        c=McpClient(runtime/"manduo-mcp.exe",env)
        try:
            invoke("open_project",path=str(project))
            save=dict(**ids,expectedRevision=initial,requestId="manduo-title",
                changes=[dict(cardId="chapter",op="setProp",path="/title",value="剪辑台跨端标题")])
            reply=mcp_action("motion.project.save",save)
            assert reply["data"]["version"]["revision"]==initial+1
            assert mcp_action("motion.project.save",save)["data"]["version"]["revision"]==initial+1
        finally:
            c.close()
        updated=run("motion.project.get",ids,True)["data"]["draft"]
        assert updated["state"]["cards"]["chapter"]["props"]["title"]=="剪辑台跨端标题"
        assert updated==creator("motion.project.get",ids)["draft"]
        assert run("motion.project.open",{"createIfMissing":False})["data"]["draft"]==updated
        print("same draft",updated["latestValidRevision"])
        return
    if mode=="media":
        ids=json.loads(linkage.read_text())
        item=run("motion.packaging.media.index",dict(motionProjectId=ids["motionProjectId"],assetIds=["base"]))["data"]
        assert item["indexed"]==1
        saved=run("motion.packaging.media.list",ids,True)["data"]["items"]
        assert any(i["assetId"]=="base" and i["readability"]=="ready" and i["durationUnits"]==20000 for i in saved),saved
        assert "filePath" not in str(saved)
        print("indexed",saved[0]["assetId"],saved[0]["durationUnits"])
        return
    if mode=="plan":
        ids=json.loads(linkage.read_text())
        current=run("motion.project.get",ids)["data"]["draft"]["latestValidRevision"]
        card=dict(templateId="screen-inset",timelineStartFrame=100,durationFrames=100,
                  props=dict(title="原片画中画",corner="topRight"),
                  bindings=[dict(slot="inset",assetId="base",sourceIn=4000,sourceOut=8000,fit="contain",muted=True)])
        args=dict(**ids,expectedRevision=current,requestId="manduo-manual-plan",manualPlan=dict(cards=[card]))
        created=run("motion.packaging.plan.create",args)["data"]
        pid=created["packagingPlanId"]
        original=run("motion.packaging.plan.get",dict(**ids,packagingPlanId=pid),True)["data"]
        key=next(k for k,v in original["plan"]["cards"].items() if v.get("templateId")=="screen-inset")
        binding=original["plan"]["cards"][key]["bindings"][0]
        change=dict(**{**binding,"sourceIn":12000,"sourceOut":16000},op="bindVideo",cardId=key)
        params=dict(**ids,packagingPlanId=pid,expectedRevision=original["draftRevision"],
                    expectedPlanRevision=original["planRevision"],requestId="manduo-slot",changes=[change])
        assert run("motion.packaging.plan.update",params,True,False)["code"]=="motion_read_only"
        c=McpClient(runtime/"manduo-mcp.exe",env)
        try:
            invoke("open_project",path=str(placement))
            update=mcp_action("motion.packaging.plan.update",params)["data"]
        finally:
            c.close()
        saved=creator("motion.packaging.plan.get",dict(**ids,packagingPlanId=pid))
        assert saved==update
        assert saved["plan"]["cards"][key]["bindings"][0]["sourceIn"]==12000
        payload=dict(**ids,packagingPlanId=pid,planRevision=saved["planRevision"],draftRevision=saved["draftRevision"])
        (work/"preview-input.json").write_text(json.dumps(payload))
        print("updated slot",key,payload)
        return
    if mode=="place":
        params=json.loads((work/"preview-input.json").read_text())
        for attempt in range(75):
            status=run("motion.packaging.preview",params)["data"]
            if status["status"]=="ready": break
            assert status["status"]=="rendering",status
            time.sleep(2)
        assert status["status"]=="ready",status
        bundle=Path(status["bundlePath"]).resolve()
        assert bundle.is_relative_to(isolated_root)
        confirmation=dict(**params,confirmedBundleId=status["bundleId"])
        assert run("local.place",confirmation,True,False)["code"]=="motion_read_only"
        before=run("motion.packaging.preflight",dict(**params,mode="renderOnly"))["data"]
        assert before["videoWritesPlanned"]==0 and not before["blocked"]
        c=McpClient(runtime/"manduo-mcp.exe",env)
        try:
            invoke("open_project",path=str(placement))
            r=mcp_action("local.place",confirmation)
            assert r["timelineChanged"] and r["revision"]==target["expectedRevision"]+1
        finally:
            c.close()
        bind(placement)
        ack=run("motion.storage.reconcile")
        assert not ack["pending"] and len(ack["data"]["references"])==2
        c=McpClient(runtime/"manduo-mcp.exe",env)
        try:
            invoke("open_project",path=str(placement))
            item=next(i for i in mcp_action("local.media")["data"]["items"] if i["assetId"]=="base")
            assert item["durationUnits"]==500,item
            src=Path(invoke("asset_detail",assetVersionId="base")["resolvedPath"])
            path=work/"host-program.mp4"
            invoke("export_job",outputPath=str(path),captions=False)
        finally:
            c.close()
        saved=work/"host-inspection"
        saved.mkdir(exist_ok=True)
        inspect_render(src,path,bundle,saved)
        print("host bundle and Manduo export",bundle,path)
        return
    raise ValueError(mode)


def main() -> int:
    assert_contains(
        APP / "MotionMediaCatalog.cpp",
        ["filterAuthorized", "excluded", "duplicate_content_digest"],
        "MotionMediaCatalog",
    )
    assert_contains(
        APP / "MotionReferences.cpp",
        ["manduo", "enumerated"],
        "MotionReferences",
    )
    assert_contains(
        APP / "MotionProjectClient.cpp",
        [
            "isAllowedOfflineAction",
            "isAllowedHostAction",
            "motion.project.open",
            "motion.storage.summary",
            "motion.packaging.plan.update",
            "motion.deliveryReceipt",
        ],
        "MotionProjectClient",
    )
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    for src in ["MotionMediaCatalog.cpp", "MotionReferences.cpp", "MotionProjectClient.cpp"]:
        assert src in cmake, f"CMakeLists.txt missing {src}"
    print("4 source contract checks only. Business evidence requires real input arguments.")
    if sys.argv[1:2]==["--host"]:
        on_host(Path(sys.argv[2]).resolve(),Path(sys.argv[3]).resolve(),sys.argv[4],Path(sys.argv[5]).resolve())
    elif sys.argv[1:2]==["--replace"]:
        replacement(*(Path(arg).resolve() for arg in sys.argv[2:]))
    elif len(sys.argv) == 5:
        exercise(*(Path(arg).resolve() for arg in sys.argv[1:]))
    elif len(sys.argv) != 1:
        raise SystemExit("test_motion_projects.py [runtime source.mp4 bundleDir newWorkDir]")
    return 0

if __name__ == "__main__":
    sys.exit(main())
