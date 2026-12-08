# Relinking the LuxMIPS AirPlay receivers

Distribute `luxmips-airplay-rootfs.tar.xz`, `luxmips-airplay-source.tar.xz` and
their adjacent `SHA256SUMS` together. They describe one receiver build for the
little-endian MIPS VF320. The rootfs archive is a userland overlay containing
eight executables, the launcher and installed notices. It requires a running
LuxMIPS installation. The checksum list outside the archives covers the pair.
The source archive contains the project sources, upstream sources, toolchain
information, link inputs, and an additional checksum list for the staged ELFs.

## Replace a library in an existing release

Extract both archives into an empty directory. Verify them before making changes.

```sh
sha256sum -c SHA256SUMS
tar -xJf luxmips-airplay-rootfs.tar.xz
tar -xJf luxmips-airplay-source.tar.xz
(cd luxmips-airplay-source && sha256sum -c SHA256SUMS)
(cd luxmips-airplay-rootfs && sha256sum -c ../luxmips-airplay-source/installed.sha256)
```

Each directory under `luxmips-airplay-source/relink/` contains the original
objects, libraries, exact linker arguments, GNU binutils version, and a replay
script. Add the matching MIPS cross-binutils to PATH or supply the absolute
paths with `--ld` and `--strip`. Use the soft-float toolchain for targets built
with musl and the Bootlin toolchain for targets built with glibc. The target's
`manifest.json` identifies the tools. Without a replacement the script checks
the resulting ELF against the shipped SHA-256.

```sh
bundle=luxmips-airplay-source/relink/luxairmirror-render
python3 "$bundle/replay.py" --output "$PWD/renderer-original"
python3 "$bundle/replay.py" --output "$PWD/renderer-modified" \
    --replace "libavcodec.a=$PWD/modified/libavcodec.a"
```

Build the modified archive for the same architecture, ABI and published
configuration as its original. Repeat `--replace` to change more than one
library. Each invocation writes a new executable. The renderer goes at
`usr/local/lib/luxairplay/luxairmirror-render` in a copy of the overlay.
For a different receiver, select its directory and installation path from
`installed.sha256`. Seven programs use C or C++ link captures. The classic
MP4 control service `luxairvideo` is a Go binary built with CGO disabled.
Its source and build recipe are in the project portion of the source archive.
The audio receiver uses the legacy RAOP key embedded in upstream Shairport Sync.
Personal pairing keys and the projector manufacturer’s credentials are excluded.

For a complete example, run `project/luxmips/src/luxairplay/relink/example/relink-renderer.sh`
from the extracted source archive. It builds a patched FFmpeg from the bundled
source and runs both receivers under QEMU. The example directory contains the commands and expected output.

## Make a matching pair from a source checkout

The release lock describes a specific build. Use a fresh public checkout, the
same compiler versions and build path as that release, and new absolute staging
and capture directories. See the corresponding-source README for the reference
environment. For a repeat of a release, `upstream` from its extracted source
archive is a complete source cache. Set `SOURCE_CACHE` to that directory.
Use a new lock for a new release. The following commands start at the checkout
root.

```sh
airplay="$PWD/luxmips/src/luxairplay"
release="$PWD/out/airplay"
mkdir -p "$release"
export LUX_RELINK_DIR="$release/relink"
make -C "$airplay" install DESTDIR="$release/stage"
python3 "$airplay/release-sources/prepare.py" prepare "$release/upstream" --cache "$SOURCE_CACHE"
make -C "$airplay" release-kit DESTDIR="$release/stage" \
    RELEASE_SOURCES="$release/upstream" RELEASE_OUT="$release/artifacts"
```

Package creation checks the source manifest, the actual build inputs and
configured archives, the staged executable hashes and the corresponding final
link manifests. It refuses a mixture of releases. Runtime pairing files belong to the individual projector.

## Rebuild the eight programs from the delivered sources

Extract the source archive. Install the two cross-compilers and host build tools
listed in the receiver README. Set `TC` and `SOFT_TC` to their absolute tool
prefixes ending with a dash. From the extracted source directory run:

```sh
project/luxmips/src/luxairplay/rebuild-offline.sh "$PWD/../receiver-rebuild"
```

This verifies the upstream inputs, copies the project sources into a new
directory and builds the overlay in `receiver-rebuild/rootfs`. It consumes
the bundled development packages, font header and source archives locally.
The captured link route above is the route for reproducing the exact shipped
ELFs even when the original compilation directory differs.
