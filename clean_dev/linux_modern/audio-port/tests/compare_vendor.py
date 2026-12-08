#!/usr/bin/env python3
"""Compare reconstructed fixed-mode register state with real vendor instructions."""
import argparse
import json
from pathlib import Path
import random
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
PHASES={'apll_dai_hw_params','spo_dai_hw_params','i2so_platform_hw_params','i2s_dai_hw_params'}
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--random',type=int,default=0,help='also regenerate N deterministic random MMIO-fill cases')
args=parser.parse_args()
cases=[ROOT/'evidence/vendor-48k-zero.json',ROOT/'evidence/vendor-48k-ones.json']
with tempfile.TemporaryDirectory() as tmp:
    rng=random.Random(3100)
    for n in range(args.random):
        path=Path(tmp)/f'{n}.json'
        subprocess.run(['python3',str(ROOT/'trace_vendor_audio.py'),'--fill',hex(rng.getrandbits(32)),
                        '--output',str(path)],check=True,stdout=subprocess.DEVNULL)
        cases.append(path)
    for path in cases:
        d=json.loads(path.read_text()); fill=d['initial_mmio_fill']; expected={}
        for w in d['writes']:
            if w['phase'] not in PHASES or w['address']==0x1880a090: continue
            a=w['address']; base=a&~3; shift=(a&3)*8
            mask=((1<<(8*w['width']))-1)<<shift
            expected[base]=(expected.get(base,fill)&~mask)|(w['value']<<shift)
        raw=subprocess.check_output([str(ROOT/'build/host/test_audio_hw'),hex(fill)],text=True)
        got={int(a,16):int(v,16) for a,v in (line.split() for line in raw.splitlines())}
        for a in expected.keys()|got.keys():
            assert expected.get(a,fill)==got.get(a,fill),f'{path.name} {a:08x}: vendor={expected.get(a,fill):08x}, ours={got.get(a,fill):08x}'
    print(f'vendor instruction differential: {len(cases)} MMIO initial states PASS')
