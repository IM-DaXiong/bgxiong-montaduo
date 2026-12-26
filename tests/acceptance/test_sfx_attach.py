"""Run with the CLI/MCP build directory and optionally a separate MLT runtime directory."""
from pathlib import Path
import os,sys,time,json,subprocess,tempfile,hashlib,sqlite3,wave,array,uuid


def main(build, runtime):
    from test_agent_review import McpClient
    env=os.environ.copy()
    root=Path(tempfile.mkdtemp(prefix='sfx-acceptance-')).resolve()
    print('root',root,flush=True)
    env['LOCALAPPDATA']=str(root)
    env['PATH']=str(runtime)+os.pathsep+env['PATH']
    env['MLT_PREFIX']=str(runtime)
    reg=root/'BGXiong/sound-orders'
    reg.mkdir(parents=True)
    def sha(b):return hashlib.sha256(b).hexdigest()
    def dump(p,obj):p.write_text(json.dumps(obj,separators=(',',':')),encoding='utf8')
    def cli(*args,data=None):
     p=subprocess.run([str(build/'manduo-cli.exe'),*map(str,args)],input=json.dumps(data),capture_output=True,text=True,encoding='utf-8',timeout=20,env=env)
     if not p.stdout:raise RuntimeError((p.returncode,p.stderr[:500]))
     return json.loads(p.stdout)
    def ticket(folder,grant,run=''):
     grantpath=folder.parent/(folder.name+'.grant')
     dump(grantpath,grant)
     m=dict(grant=grantpath.as_posix(),actor=grant['actor'],account=grant['account'],project=grant['project'],task=grant['task'],nonce=uuid.uuid4().hex,orderRef='fixture-order',sha256=h,bytes=len(audio),runId=run)
     data=json.dumps(m).encode()
     ref='asset_'+sha(data)
     (reg/(ref+'.json')).write_bytes(data)
     return ref
    wav=root/'impulse.wav'
    with wave.open(str(wav),'wb') as w:
     w.setparams((2,2,48000,0,'NONE',''))
     samples=array.array('h',[0])*144000
     for i in range(9600,9695):samples[i*2]=samples[i*2+1]=20000
     w.writeframes(samples.tobytes())
    audio=wav.read_bytes();h=sha(audio)
    for n,d in [(24,1),(25,1),(30000,1001)]:
     folder=root/f'project-{n}'
     assert cli('create',folder,'pid','test',n,d,320,180)['ok']
     (folder/'.sfx-staging').mkdir()
     src=folder/'.sfx-staging'/(h+'.wav')
     src.write_bytes(audio)
     grant=dict(account='fixture',actor='actor',stopped=False,expiresAt=int(time.time()*1000+600000),task={'taskRef':'task','projectRef':'scope'},project={'projectId':'pid','sequenceId':'seq-1','projectRef':'scope','root':str(folder),'revision':0})
     ref=ticket(folder,grant)
     args=dict(mode='preview',projectId='pid',projectRef='scope',sequenceId='seq-1',requestId='door',assetRef=ref,cueFrame=120,expectedRevision=0,sourceAnchorMs=200,sourceInMs=0,sourceOutMs=1200,gainDb=-6,fadeOutFrames=2)
     def attach(**kw):return cli('attach-sfx',folder,'-',data={**args,**kw})
     result=attach()
     print('preview',n,result,flush=True)
     assert result['ok']
     if n==24:
      assert (result['begin'],result['sourceInSample'])==(116,1600)
      locked=attach(lockSourceIn=True)
      assert locked['begin']==115 and abs(locked['anchorErrorFrames']+.2)<.001,locked
     assert not attach(cueFrame=2.9)['ok']
     assert not attach(sourceAnchorSample=9600)['ok']
     assert not attach(sourceInMs=199,sourceOutMs=201)['ok']
     if n==24:
      db=sqlite3.connect(folder/'project.manduo')
      db.executescript("CREATE TRIGGER fault BEFORE INSERT ON revision BEGIN SELECT RAISE(ABORT, 'rollback'); END;")
      assert not attach(mode='commit',previewRef=result['previewRef'])['ok']
      assert not list((folder/'media').glob('sfx-a-*'))
      assert db.execute('SELECT MAX(revision) FROM revision').fetchone()[0]==0
      db.executescript("DROP TRIGGER fault;")
      db.close()
      print("failed transaction left no media or revision")
     assert not attach(assetRef='preview_fake')['ok']
     assert not attach(sourceOutMs=10)['ok']
     assert not attach(trackId='A1')['ok']
     assert attach(cueFrame=0)['begin']==0
     c=McpClient(build/'manduo-mcp.exe',env)
     try:
      assert c.call('manduo_open_project',{'path':str(folder)})['ok']
      check=c.call('manduo_attach_sfx',args)
      assert check['previewRef']==result['previewRef'],check
      commit=dict(args,mode='commit',previewRef=result['previewRef'])
      r=c.call('manduo_attach_sfx',commit)
      print('commit',r,flush=True)
      assert r['ok'] and r['revision']==1
      assert attach(**commit)['reused']
      assert not attach(**dict(commit,cueFrame=119))['ok']
      rev=c.call('manduo_review_program_range',dict(sequenceId='seq-1',beginFrame=0,endFrame=r['end']))
      print('review',str(rev)[:310],flush=True)
      assert rev['ok']
      clip=Path(rev['artifacts'][0]['path'])
      b=subprocess.check_output(['ffmpeg','-loglevel','error','-i',str(clip),'-vn','-ac','1','-ar','48000','-f','s16le','-'],timeout=22)
      a=array.array('h',b);peak=max(map(abs,a))
      assert peak>500
      hit=next(i for i,v in enumerate(a) if abs(v)>peak*.4)
      err=hit*n/(48000*d)-120
      print('peak',peak,'sample',hit,'error_frames',err,flush=True)
      assert abs(err)<=1
      nxt=dict(args,requestId='second',expectedRevision=1)
      p=c.call('manduo_attach_sfx',nxt)
      assert p['trackId']=='A_sfx_2',p
      rr=c.call('manduo_attach_sfx',dict(nxt,mode='commit',previewRef=p['previewRef']))
      assert rr['revision']==2,rr
      stopped=dict(args,expectedRevision=2,requestId='third')
      pp=c.call('manduo_attach_sfx',stopped)
      grant['stopped']=True;dump(folder.parent/(folder.name+'.grant'),grant)
      assert not c.call('manduo_attach_sfx',dict(stopped,mode='commit',previewRef=pp['previewRef']))['ok']
      if n==24:
       grant['stopped']=False;dump(folder.parent/(folder.name+'.grant'),grant)
       assert not attach(expectedRevision=1,requestId='stale')['ok']
       swap=dict(stopped,requestId='replace',trackId=r['trackId'],replaceClipId=r['clipId'],cueFrame=100)
       sp=c.call('manduo_attach_sfx',swap)
       assert sp['ok'],sp
       x=c.call('manduo_attach_sfx',dict(swap,mode='commit',previewRef=sp['previewRef']))
       assert x['ok'] and x['revision']==3,x
       undo=c.call('manduo_undo',dict(undoToken=x['undoToken'],requestId='undo-replace'))
       assert undo['ok'],undo
       print('replace undo passed')
       state=c.call('manduo_dump_sequence',dict(sequenceId='seq-1'))
       assert state['sfxReviewRequired']==[],state
       revision=state['sequence']['revision']
       db=sqlite3.connect(folder/'project.manduo')
       db.execute("UPDATE track SET locked=1 WHERE track_id='A_sfx'")
       db.commit()
       locked=attach(requestId='locked',expectedRevision=revision)
       assert locked['error']['code']=='track_locked',locked
       db.execute("UPDATE track SET locked=0 WHERE track_id='A_sfx'")
       db.commit()
       db.close()
       video=root/'shot.mp4'
       subprocess.run(['ffmpeg','-loglevel','error','-f','lavfi','-i','testsrc2=size=320x180:rate=24:duration=6','-c:v','libx264',str(video)],check=True,timeout=30)
       assert c.call('manduo_import_asset',dict(assetVersionId='newshot',alias='shot',mediaPath=str(video)))['ok']
       tb={'num':1,'den':24}
       op=dict(op='insertClip',trackId='V1',clipId='testshot',assetVersionId='newshot',timeline=dict(begin=0,end=130),sourceStart=dict(pts=0,timeBase=tb),sourceEnd=dict(pts=130,timeBase=tb))
       batch=dict(projectId='pid',sequenceId='seq-1',requestId='picture',expectedRevision=revision,operations=[op])
       add=c.call('manduo_commit_edit',dict(batch=batch))
       assert add['ok'],add
       for compact in (True,False):
        changed=c.call('manduo_dump_sequence',dict(sequenceId='seq-1',summaryOnly=compact))
        assert {x['clipId'] for x in changed['sfxReviewRequired']}=={r['clipId'],rr['clipId']},changed
       tail=attach(requestId='tail',expectedRevision=add['revision'])
       assert tail['end']==130,tail
       assert not attach(requestId='lockedend',expectedRevision=add['revision'],sourceOutMs=1000,lockSourceIn=True,lockSourceOut=True)['ok']
       print('locked track, changed shot review and tail bounds passed')
     finally:c.close()
    print('PASS',flush=True)



    folder=root/'managed'
    assert cli('create',folder,'pid','test',24,1,320,180)['ok']
    (folder/'.sfx-staging').mkdir()
    src=folder/'.sfx-staging'/(h+'.wav')
    src.write_bytes(audio)
    grant=dict(account='fixture',actor='actor',stopped=False,expiresAt=int(time.time()*1000+600000),task={'taskRef':'task','projectRef':'scope'},project={'projectId':'pid','sequenceId':'seq-1','projectRef':'scope','root':str(folder),'revision':0})
    ref=ticket(folder,grant)
    args=dict(mode='preview',projectId='pid',projectRef='scope',sequenceId='seq-1',requestId='door',assetRef=ref,cueFrame=120,expectedRevision=0,sourceAnchorMs=200,sourceInMs=0,sourceOutMs=1200,gainDb=-6,fadeOutFrames=2)
    c=McpClient(build/'manduo-mcp.exe',env)
    def attach(**kw):return cli('attach-sfx',folder,'-',data={**args,**kw})
    try:
     assert c.call('manduo_open_project',{'path':str(folder)})['ok']
     begin=c.call('manduo_run_start',dict(sequenceId='seq-1',skillId='test-sfx',skillVersion='1',skillDigest='7'*64))
     run=begin['run']['runId']
     assert not attach()['ok']
     scoped=ticket(folder,grant,run)
     managed=dict(args,assetRef=scoped,runId=run)
     assert not attach(**managed)['ok']
     p=c.call('manduo_attach_sfx',managed)
     print('managed preview',str(p)[:125],flush=True)
     assert p['ok']
     r=c.call('manduo_attach_sfx',dict(managed,mode='commit',previewRef=p['previewRef']))
     assert r['ok'],r
     nxt=dict(managed,requestId='nxt',expectedRevision=1)
     pre=c.call('manduo_attach_sfx',nxt)
     assert pre['ok'],pre
     assert c.call('manduo_run_stop',dict(runId=run))['ok']
     stopped=c.call('manduo_attach_sfx',dict(nxt,mode='commit',previewRef=pre['previewRef']))
     assert not stopped['ok'],stopped
     print('bound accepted, unbound refused, stop refused',flush=True)
    finally:c.close()
    copy=root/'saved'
    result=cli('save-as',folder,copy)
    assert result['ok'],result
    assert not cli('attach-sfx',copy,'-',data=dict(args,expectedRevision=1))['ok']
    assert sha((copy/'media'/('sfx-a-'+h+'.wav')).read_bytes())==h
    c=McpClient(build/'manduo-mcp.exe',env)
    try:
     assert c.call('manduo_open_project',{'path':str(copy)})['ok']
     export=c.call('manduo_export_job',dict(sequenceId='seq-1',outputPath=str(root/'copy.mp4'),hwAccel='off'))
     print('save-as offline export',str(export)[:228],flush=True)
     assert export['ok'],export
     buf=subprocess.check_output(['ffmpeg','-loglevel','error','-i',str(root/'copy.mp4'),'-vn','-ac','1','-ar','48000','-f','s16le','-'],timeout=22)
     pcm=array.array('h',buf)
     assert max(map(abs,pcm))>500
     hit=next(i for i,x in enumerate(pcm) if abs(x)>4000)
     assert abs(hit/2000-120)<=1,hit
     print('offline hit',hit,flush=True)
    finally:c.close()
    print('MANAGED PASS',flush=True)
    # Two equally strong peaks spanning 72 ms. The middle is quieter but
    # continuous. A later pair separated by silence is a different event.
    with wave.open(str(wav),'wb') as w:
     w.setparams((2,2,48000,0,'NONE',''))
     samples=array.array('h',[0])*144000
     for i in range(9600,13057):
      samples[i*2]=samples[i*2+1]=3000 if i%40<20 else -3000
     for i in [9600,13056,30000,33000]:
      samples[i*2]=samples[i*2+1]=22000
     w.writeframes(samples.tobytes())
    audio=wav.read_bytes();h=sha(audio)
    for n,d in [(24,1),(25,1),(30000,1001)]:
     folder=root/f'impact-{n}'
     assert cli('create',folder,'pid','test',n,d,320,180)['ok']
     (folder/'.sfx-staging').mkdir()
     (folder/'.sfx-staging'/(h+'.wav')).write_bytes(audio)
     grant.update(stopped=False,project=dict(grant['project'],root=str(folder)))
     args=dict(mode='preview',projectId='pid',projectRef='scope',sequenceId='seq-1',requestId='metal',assetRef=ticket(folder,grant),cueFrame=12,expectedRevision=0,sourceAnchorSample=9600,alignImpact=True)
     assert attach(sourceAnchorSample=30000)['error']['code']=='ambiguous_impact'
     assert attach(sourceAnchorSample=60000)['error']['code']=='impact_unconfirmed'
     a=attach()
     if n==30000:
      assert a['error']['code']=='ambiguous_impact',a
      continue
     assert a['impact']['centerSample']==11328 and a['impact']['maxErrorFrames']<1,a
     assert attach(sourceAnchorSample=13056)['sourceInSample']==a['sourceInSample']
     assert not attach(mode='commit',previewRef=a['previewRef'],alignImpact=False)['ok']
     r=attach(mode='commit',previewRef=a['previewRef'])
     assert r['ok'] and r['impact']==a['impact']
     assert attach(mode='commit',previewRef=a['previewRef'])['reused']
     c=McpClient(build/'manduo-mcp.exe',env)
     try:
      assert c.call('manduo_open_project',{'path':str(folder)})['ok']
      query=dict(clipId=r['clipId'],cueFrame=12,sourceAnchorSample=13056)
      align=lambda **kw:c.call('manduo_dump_sequence',dict(sequenceId='seq-1',sfxAlignment=dict(query,**kw)))
      suggestion=align()
      assert suggestion['expectedRevision']==1 and suggestion['impact']['centerSample']==11328,suggestion
      assert not align(clipId='unknown')['ok']
      assert not align(cueFrame=0)['ok']
      assert not align(sourceAnchorSample=-1)['ok']
      assert c.call('manduo_dump_sequence',{})['sequence']['revision']==1
      media=folder/'media'/('sfx-a-'+h+'.wav')
      media.write_bytes(audio[:-1])
      assert not align()['ok']
     finally:c.close()
    print('IMPACT PASS',flush=True)


if __name__ == "__main__":
    build = Path(sys.argv[1]).resolve()
    main(build, Path(sys.argv[2]).resolve() if len(sys.argv)>2 else build)
