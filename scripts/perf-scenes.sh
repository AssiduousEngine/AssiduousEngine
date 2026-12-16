#!/bin/bash
# perf-scenes.sh <label>: the renderer's measured scenes, run and tabulated, so a change to the
# draw path is compared against the same set before and after (Documentation/Specs/
# performance-pass.md). Each scene averages 120 frames from the profiler (--measure) in the
# RelWithDebInfo build (build/clang-reldbg): unique, shared, masked and multi-material spheres
# (RenderStressTest), skinned characters (AnimStressTest), each on the retained mesh scene and on
# per-frame extraction (--no-mesh-scene), and one with GPU validation on, where recording cost
# shows. Results go to .test-scratch/perf/<label>/, one file per scene, and a table to stdout.
#   BIN=<dir>  the binaries (default Bin/RelWithDebInfo/Linux64-Clang)
set -u
cd "$(dirname "$0")/.."
B=${BIN:-Bin/RelWithDebInfo/Linux64-Clang}
OUT=.test-scratch/perf/${1:?usage: perf-scenes.sh <label>}; mkdir -p "$OUT"
run() { name=$1; shift; timeout 300 "$@" --measure 120 --measure-out $OUT/$name.txt > $OUT/$name.log 2>&1 || echo "$name FAILED ($?)"; }
run unique2k        $B/RenderStressTest --spheres 2000 --unique
run unique2k-extract $B/RenderStressTest --spheres 2000 --unique --no-mesh-scene
run unique2k-valid  $B/RenderStressTest --spheres 2000 --unique --gpu-validation
run unique8k        $B/RenderStressTest --spheres 8000 --unique
run unique8k-extract $B/RenderStressTest --spheres 8000 --unique --no-mesh-scene
run shared8k        $B/RenderStressTest --spheres 8000
run masked2k        $B/RenderStressTest --spheres 2000 --unique --masked
run masked2k-extract $B/RenderStressTest --spheres 2000 --unique --masked --no-mesh-scene
run multi2k         $B/RenderStressTest --spheres 2000 --unique --multi-material
run multi2k-extract $B/RenderStressTest --spheres 2000 --unique --multi-material --no-mesh-scene
run skinned200      $B/AnimStressTest --characters 200
run skinned200-extract $B/AnimStressTest --characters 200 --no-mesh-scene
python3 - "$OUT" <<'PY'
import sys,os,re
out=sys.argv[1]
keys=['frame','gpu frame','Compose.Execute','forward','depth.prepass','shadow.resolve','shadow.cascade','Draws','Pipeline binds','Bind group binds']
print('%-20s'%'scene'+''.join('%12s'%k[:12] for k in keys))
for f in sorted(os.listdir(out)):
    if not f.endswith('.txt'): continue
    t=open(os.path.join(out,f)).read(); row=[]
    m=re.search(r'frame ([\d.]+) ms\s+gpu frame ([\d.]+)',t)
    row+= [m.group(1),m.group(2)] if m else ['-','-']
    cpu=t.split('gpu passes')[0]
    for k in keys[2:7]:
        m=re.search(r'^\s+([\d.]+) ms\s+%s$'%re.escape(k),cpu,re.M); row.append(m.group(1) if m else '-')
    for k in keys[7:]:
        m=re.search(r'^\s+%s: ([\d.]+)$'%re.escape(k),t,re.M); row.append(m.group(1) if m else '-')
    print('%-20s'%f[:-4]+''.join('%12s'%v for v in row))
PY
