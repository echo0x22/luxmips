# AirPlay corresponding sources

This lock describes the eight static MIPS executables of the 8 December 2026 public release build: the public LuxMIPS tree from a clean clone, built offline in the reference namespace below. Against the 28 November lock the project's sources changed (the receivers, the shared video window and screen code, the generated font, the classic player's control patch); the upstream sources, Debian packages, toolchains and their versions are the same. `recipe/proof.json` keeps the 27 November evidence for the inputs all three releases share. Each executable has a staged path and SHA-256 in `MANIFEST.json`. Seven entries also list the input object and archive hashes observed at their final link. The eighth is a pure Go executable. The release kit separately carries replayable link inputs.

## Verify an existing package

From the repository root, with Python 3.11 or later, Git, GNU ar and bsdtar on PATH, run

```sh
python3 luxmips/src/luxairplay/release-sources/prepare.py verify "$SOURCES"
```

To compare against the specific clean build and staged executables as well, run

```sh
python3 luxmips/src/luxairplay/release-sources/prepare.py verify "$SOURCES" \
    --build-tree "$PROJECT" --stage "$DESTDIR"
```

The default checks every regular file, exact inventory, executable permissions, Git archive commit IDs, Debian source descriptor checksums, binary/source package identity and the actual static libraries inside all five mipsel packages. The optional build check compares project inputs and generated configurations byte for byte. It checks archive order, symbol index and member contents with ar header timestamps cleared. Raw archive hashes are also recorded. Absolute paths embedded by configure can differ when building in another directory. The reference project path inside the build namespace was `/tmp/release-build/luxmips`.

## Materialize and rebuild

```sh
python3 luxmips/src/luxairplay/release-sources/prepare.py prepare "$NEW_SOURCES" \
    --project "$PROJECT" --workspace "$WORKSPACE" --cache "$CACHE"
```

Supply more than one `--cache` when needed. Cache entries use either their package-relative paths or basenames and must pass the lock. A finished package itself works as the sole cache in an offline run. `--fetch` enables retrieval of missing pinned public archives. Initial collection also needs the release project sources, generated build inputs and SDK metadata or their locked copies. The packaged verifier can run as `python3 "$SOURCES/recipe/prepare.py" verify "$SOURCES"`. Compare the manifest hash to your release copy when authenticating a standalone package.

The packaged application rebuild uses `project/luxmips/src/luxairplay/rebuild-offline.sh NEW-OUTPUT-DIRECTORY` from the enclosing release kit, with absolute `TC` and `SOFT_TC` prefixes. Its sibling directory `upstream/` is a complete copy of this source collection. It contains `upstream/` for compressed dependency sources, `inputs/deb/` for the five build packages and `inputs/fonts/InterVariable.ttf`. Shairport and FAAD have one top-level directory in their Git archives and carry the full Git commit ID in the PAX header. The generated `project/luxmips/src/luxcast/lxfont.h` allows the application rebuild to use the packaged glyphs. Toolchains and standard host build programs are prerequisites. The official Go source and its independent build settings are included.

## Source and build evidence

| Component | Source binding and build evidence |
|---|---|
| Shairport Sync 5.6.1 | Commit `8870d790b63892dbdb58a5f75f335b0a691d4408`, project Avahi patch and three overlaid discovery files. The final Autoconf header is included. Shairport links both OpenSSL libraries, libconfig, popt, Avahi and FFmpeg. |
| UxPlay | Commit `566f3460e3cbb16c2c33a7ac607d3d2d0dd09b14`. Apply the session, audio and lifecycle patches in the order in mirroring/build.sh. The captured libraries include airplay, dnssd, llhttp, playfair and fairplay_v2. |
| libplist and libcnary | The 2.2.0 original upstream archive, configure header and the linked libplist-2.0.a. libcnary comes from the same source distribution. The mirror links OpenSSL libcrypto.a. |
| FFmpeg 8.1.3 | Both builds use the same verified tarball. The Bootlin Shairport configuration enables ALAC and PCM S16BE. The separate soft-float renderer enables the native AAC decoder. Both sets of configure headers and ffbuild/config.mak are included. |
| FAAD2 2.11.2 | Commit `673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92`. The classic video player links the fixed-point archive. The production CMake flags and the generated FAAD header are included. |
| Debian mipsel | Snapshot .dsc, orig archives and Debian packaging for avahi 0.8-10+deb12u1, libconfig 1.5-0.4, popt 1.19+dfsg-1 and openssl 3.0.20-1~deb12u2. The source archives carry debian/rules, available patch series and copyright. The five .deb files are exact build inputs. The six extracted static archive hashes match the final links. |
| Bootlin | The installed SDK summary and full Buildroot configuration identify glibc 2.41-70-g1502c248d58cb99a203731707987a4342926e830, GCC 14.3.0 and Linux UAPI 5.4.296. The public Buildroot toolchains tag identifies commit 83947c7bb6158072bc2f52b58e90891cd3dc04a2, also reported in the compiler identity. Its package recipes, patches and upstream hashes are included. GCC supplies libstdc++, libatomic, libgcc and compiler startup objects. |
| musl.cc | The loader version is 1.2.2-git-50-gb76f37fd. The dated vendor configuration pins full musl commit b76f37fd5625d038141b52184956fb4b7838e9a5, GCC snapshot 11-20211120 and Linux UAPI 5.15.2. The GCC tarball matches the vendor recipe SHA-1 95679a56d3a6ab09cf1bd5ff5b93fd94e9a48b8c. The renderer libc.a rebuild uses the pristine musl revision and the recorded SDK version string. All 1,405 member objects and the entire archive matched. See recipe/reproduce-musl.sh. The dated vendor recipe archive provides the GCC snapshot checksums and patch files. The precise driver checkout used to build the vendor compiler is unknown. |
| Go | Official go1.27.4 source, MIPS little endian, soft float, cgo disabled, GOEXPERIMENT=nodwarf5. An independent compiler bootstrap from this archive produced a byte-identical luxairvideo. The selected distribution sources include one additional dist-generated file supplied in config/go. |
| Inter | The installed Inter 4.1 TTF matches docs/font-files/InterVariable.ttf in the tagged font source archive. Regenerating the six glyph atlases produced the exact final lxfont.h. The project includes its OFL. |

`recipe/proof.json` records which compiled sources, archives, direct translation units, SDK files and executable bytes were compared. The Debian binary payloads and vendor SDK libraries have source version and exact link-input bindings. The Debian source packages applied all 48 quilt patches with zero fuzz. The reconstruction includes a byte-identical musl libc.a. Rebuilds of the complete compiler SDKs, Bootlin glibc binaries and Debian binary packages remain unverified.

The original source archives retain their license texts and per-file attribution. Standalone Debian copyright notices are in `licenses/`. In the original archives see Shairport LICENSES, UxPlay LICENSE and the llhttp and PlayFair notices, FAAD COPYING, FFmpeg LICENSE.md and COPYING.*, libplist COPYING.LESSER and libcnary/COPYING, glibc COPYING, COPYING.LIB and LICENSES, musl COPYRIGHT, GCC COPYING3 and COPYING.RUNTIME, Go LICENSE and Inter LICENSE.txt. The full vendor build recipes include the patch files applicable to their target runtimes.
