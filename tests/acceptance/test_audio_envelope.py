"""Compare the real waveform analyzer with PCM using a private test executable.

Windows: python tests/acceptance/test_audio_envelope.py
Set --build and --runtime when the CMake cache or FFmpeg DLLs are elsewhere.
The compiler, fixtures and output run in a temporary folder, never the app build.
"""
import argparse
import array
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import wave

ROOT = Path(__file__).resolve().parents[2]

PROBE = r"""
#include "media/AudioEnvelope.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace montaduo;
void check(bool pass, const char* what) {
    if (!pass) throw std::runtime_error(what);
}

int main() try {
    constexpr int64_t n=2400007;
    for (int width : {272,544,816,16384}) {
        auto now=std::chrono::steady_clock::now();
        const auto v=media::audioEnvelope("probe.wav","long",width,{3,{1,48000}},{n,{1,48000}});
        const auto elapsed=std::chrono::steady_clock::now()-now;
        check(int(v.size())==width,"unexpected waveform width or cache miss");
        for (int i=0;i<width;++i) {
            const auto first=3+(n-3)*i/width, last=3+(n-3)*(i+1)/width;
            double peak=0, squares=0;
            for (auto j=first;j<last;++j) {
                const double value=(j==n-1?32767:(j%13==0?29876:j%200))/32768.;
                peak=std::max(peak,value);
                squares+=value*value;
            }
            check(v[i].low==-peak && v[i].high==peak,"antiphase peak mismatch");
            check(v[i].count==2*(last-first),"sample count mismatch");
            check(v[i].clipped==(last==n?2:0),"tail pulse mismatch");
            check(std::abs(v[i].rms()-std::sqrt(squares/(last-first)))<1e-10,"RMS mismatch");
        }
        std::cout<<width<<" pixels, "<<std::chrono::duration<double,std::milli>(elapsed).count()<<" ms OK\n";
        // No input file remains for subsequent widths or zoomed edge reads.
        if (width==272) std::filesystem::rename("probe.wav","moved.wav");
    }
    auto fine=media::audioEnvelope("probe.wav","long",544,{n-2,{1,48000}},{n,{1,48000}});
    check(fine.size()==544,"zoom width mismatch");
    for (int i=0;i<544;++i)
        check(fine[i].count==2 && fine[i].clipped==(i<272?0:2),"sub-block zoom mismatch");
    auto ten=media::audioEnvelope("ten.wav","ten",600);
    check(ten.size()==600,"ten minute mono width");
    for (int i=0;i<600;++i) {
        check(ten[i].count==44100,"44.1 kHz mono sample count");
        check(ten[i].rms()==(i%2?.125:.75),"44.1 kHz mono energy");
    }
    std::cout<<"600 s at 44100 Hz OK\n";
    auto gaps=media::audioEnvelope("gaps.mka","gaps",3);
    check(gaps.size()==3,"missing gap columns");
    for (int i=0;i<3;++i) {
        double value=i==1?0.:.75;
        check(gaps[i].count==48000 && gaps[i].low==value && gaps[i].high==value &&
              gaps[i].rms()==value,"timestamp gap or one-sided extrema mismatch");
    }
    check(media::audioEnvelope("missing.wav","missing",272).empty(),"bad input should be retryable");
    std::filesystem::rename("moved.wav","missing.wav");
    check(media::audioEnvelope("missing.wav","missing",272).size()==272,"failed decode poisoned cache");
    std::cout<<"Tail, timestamp gap, zoom and error recovery OK\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
"""


def compile_probe(base, build):
    source = base / "test.cpp"
    source.write_text(PROBE, encoding="utf-8")
    analyzer = ROOT / "src/media/AudioEnvelope.cpp"
    if os.name != "nt":
        flags = subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libavformat", "libavcodec", "libavutil"], text=True)
        import shlex
        subprocess.run(["c++", "-std=c++20", "-O2", "-I", ROOT / "src", source, analyzer,
                        *shlex.split(flags), "-o", "probe"], cwd=base, check=True)
        return base / "probe"
    cache = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("MD_"):
            cache[line.partition(":")[0]] = line.partition("=")[2]
    command = ["cl.exe", "/nologo", "/O2", "/EHsc", "/std:c++20", "/utf-8", "/Fe:probe.exe",
               "/I" + str(ROOT / "src"), "/I" + cache["MD_AV_HEADERS"], source, analyzer,
               "/link", cache["MD_avformat"], cache["MD_avcodec"], cache["MD_avutil"]]
    if not shutil.which("cl.exe"):
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        install = subprocess.check_output([vswhere, "-latest", "-products", "*", "-requires",
                                           "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                           "-property", "installationPath", "-utf8"], encoding="utf-8").strip()
        setup = Path(install) / "Common7/Tools/VsDevCmd.bat"
        command = 'cmd.exe /d /c call "' + str(setup) + '" -arch=x64 -host_arch=x64 && ' + subprocess.list2cmdline(command)
    subprocess.run(command, cwd=base, check=True)
    return base / "probe.exe"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=ROOT / "build/windows-msvc-x64-release")
    parser.add_argument("--runtime", type=Path, default=ROOT / "build/mixed-qa/runtime")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        base = Path(folder)
        exe = compile_probe(base, args.build)
        pcm = array.array("h")
        for i in range(2400007):
            value = 32767 if i == 2400006 else (29876 if i % 13 == 0 else i % 200)
            pcm.append(value)
            pcm.append(-value)
        if sys.byteorder != "little":
            pcm.byteswap()
        with wave.open(str(base / "probe.wav"), "wb") as output:
            output.setparams((2, 2, 48000, 0, "NONE", ""))
            output.writeframes(pcm.tobytes())
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "aevalsrc=0.75:s=48000:d=3",
                        "-af", "asetnsamples=n=480,aselect='not(between(t,1,1.99))'",
                        "-c:a", "pcm_s16le", "gaps.mka"], cwd=base, check=True)
        with wave.open(str(base / "ten.wav"), "wb") as mono:
            mono.setparams((1, 2, 44100, 0, "NONE", ""))
            for second in range(600):
                mono.writeframesraw((4096 if second % 2 else 24576).to_bytes(2, "little") * 44100)
        env = dict(os.environ)
        env["PATH"] = str(args.runtime.resolve()) + os.pathsep + env["PATH"]
        subprocess.run([exe], env=env, cwd=base, check=True, timeout=60)


if __name__ == "__main__":
    main()
