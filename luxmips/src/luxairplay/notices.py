"""Collect the license notices for the pinned receiver build."""
from hashlib import sha256
from pathlib import Path
import re
from urllib.request import urlopen

here = Path(__file__).resolve().parent
root = here.parents[2]
upstream = here / 'build/shairport-src'
ffmpeg = root / 'scratchpad/third_party/dl-luxav/ffmpeg-8.1.3'
parts = []
for path in sorted(upstream.glob('*.c')) + sorted(upstream.glob('utilities/*.c')):
    match = re.search(r'/\*(.*?)\*/', path.read_text(), re.S)
    if match and 'copyright' in match[1].lower() and match[1] not in parts:
        parts.append(match[1])

for path in (upstream / 'LICENSES', ffmpeg / 'LICENSE.md', ffmpeg / 'COPYING.LGPLv2.1'):
    parts.append(f'{path.name}\n{path.read_text()}')
parts.append('GPL-2\n' + (ffmpeg / 'COPYING.GPLv2').read_text())
apache = 'Apache-2.0'
digest = 'cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30'
for path in (root / 'scratchpad/debian-mipsel/usr/share/common-licenses' / apache,
             here / 'mirroring/notices' / apache, Path('/usr/share/common-licenses') / apache, here / 'build' / apache):
    if path.exists() and sha256(path.read_bytes()).hexdigest() == digest:
        data = path.read_bytes()
        break
else:
    with urlopen('https://www.apache.org/licenses/LICENSE-2.0.txt', timeout=30) as response:
        data = response.read()
    if sha256(data).hexdigest() != digest:
        raise ValueError('Apache license checksum mismatch')
    (here / 'build' / apache).write_bytes(data)
parts.append(f'{apache}\n{data.decode()}')
for path in sorted((here / 'build/deps/usr/share/doc').glob('*/copyright')):
    parts.append(f'{path.name}\n{path.read_text()}')
parts.append('The matching luxmips-airplay-source archive contains library sources, link inputs and replay instructions in README.md. See luxmips/src/luxairplay/RELINK.md in the source tree.\n')
(here / 'build/NOTICES').write_text('\n\n'.join(parts))
