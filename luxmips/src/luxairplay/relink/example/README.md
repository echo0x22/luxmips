# Relink the AirPlay mirror renderer with a changed FFmpeg

Start in the extracted `luxmips-airplay-source` directory. The example needs
Python 3, GNU make, patch, tar with xz support, qemu-mipsel and the
mipsel-linux-muslsf cross toolchain used by the renderer. Supply the pinned
FFmpeg 8.1.3 source tarball. The script verifies its SHA-256 before extraction.
The three example files can live anywhere together.

```sh
project/luxmips/src/luxairplay/relink/example/relink-renderer.sh \
  upstream/upstream/ffmpeg-8.1.3.tar.xz \
  /path/to/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf- \
  relink/luxairmirror-render/replay.py \
  "$PWD/user-results"
```

The script builds the patched static AAC decoder and utility libraries, replays
the original, then relinks a second executable with the two replacement
archives. The original ELF must match the captured SHA-256. QEMU runs both
ELFs on a 24KEc with a valid audio flush and video end marker. Both acknowledge
idle with `I`. The user build additionally prints
`FFmpeg 8.1.3+user-relink.1 log level -8` on stderr when
`FFMPEG_REPORT_BUILD=1`. Applications can also resolve `aac-eld` to the
existing AAC decoder through `avcodec_find_decoder_by_name()`. Source,
compiled objects, libraries and the two executables stay in the output folder.
