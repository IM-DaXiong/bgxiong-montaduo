"""Check transparency and transforms on actual composited pixels."""
from PIL import Image, ImageDraw
from pathlib import Path
import json, subprocess, sys, tempfile

cli=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temp:
    root=Path(temp)
    lower=Image.new("RGB",(320,240),"blue")
    upper=Image.new("RGBA",lower.size,(0,0,0,0))
    pen=ImageDraw.Draw(upper)
    pen.rectangle((60,60,180,180),fill=(255,0,0,128))
    pen.rectangle((90,90,150,150),fill=(255,0,0,255))
    lower.save(root/"blue.png")
    upper.save(root/"alpha.png")
    media={i:dict(kind="image",hasAudio=False,path=str(root/(i+".png"))) for i in ["blue","alpha"]}
    def track(idx,key,**fx):
        name="V"+str(idx+1)
        def stamp(t):
            return dict(pts=t,timeBase=dict(num=1,den=24))
        transform=dict(scale=1,rotationDeg=0,x=0,y=0)
        transform.update(fx)
        clip=dict(clipId=name,assetVersionId=key,trackId=name,timeline=dict(begin=0,end=24),
            sourceStart=stamp(0),sourceEnd=stamp(24),transform=transform,enabled=True,
            audio=dict(gainDb=0,fadeInFrames=0,fadeOutFrames=0,muted=False))
        return dict(trackId=name,index=idx,kind="video",locked=False,muted=False,gainDb=0,clips=[clip])
    def render(at=0,**fx):
        seq=dict(sequenceId="seq",frameRate=dict(num=24,den=1),width=320,height=240,
            audioSampleRate=48000,audioChannels=2,colorSpace="Rec.709",revision=0,
            audioTracks=[],videoTracks=[track(0,"blue"),track(1,"alpha",**fx)])
        data=dict(sequence=seq,media=media,beginFrame=at,endFrame=at+1)
        out=root/"frame.png"
        result=subprocess.run([cli,"export-snapshot","-",out],input=json.dumps(data).encode(),capture_output=True,timeout=60)
        assert not result.returncode,(result.stdout,result.stderr[-300:])
        with Image.open(out) as frame:
            pixels=[frame.getpixel((x,120)) for x in (20,70,120,200,250)]
        print(at,fx,pixels,flush=True)
        return pixels
    a,b,c,d,e=render()
    assert a[2]>210 and a[0]<30 and 85<b[0]<175 and 85<b[2]<175 and c[0]>210 and c[2]<30
    assert render(mirror=True)[3][0]>215
    assert 85<render(opacity=.5)[2][0]<175
    assert render(cropLeft=.5)[2][2]>210
    grey=render(saturation=0)[2]
    assert max(grey)-min(grey)<10
    keys=[dict(frame=0,opacity=0),dict(frame=20,opacity=1)]
    assert render(0,keys=keys)[2][2]>210
    assert 85<render(10,keys=keys)[2][0]<175
    assert render(20,keys=keys)[2][0]>210
    keys[0]["easing"]="hold"
    assert render(19,keys=keys)[2][2]>210
    assert render(23,fadeOut=10)[2][2]>210
