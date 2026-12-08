# luxsurf: licences of what goes into the build

| Part | Licence | Where from (pinned in sources.lock / lists.lock) |
|---|---|---|
| NetSurf 3.11 (browser core, framebuffer frontend) | GPL-2.0-only | download.netsurf-browser.org, netsurf-all-3.11 |
| NetSurf libraries (libcss, libdom, libhubbub, libnsfb, libnsgif, libnsbmp, libsvgtiny, libparserutils, libwapcaplet, libnsutils, libnspsl, libnslog, nsgenbind, libutf8proc) | MIT | same tarball |
| luxsurf changes (patches/, core/, frontend/, adblock/, nsfb/vf320.c) | GPL-2.0-only (vf320.c: MIT, as libnsfb) | this directory |
| curl 8.23.0 | curl (MIT-style) | curl.se |
| Mbed TLS 4.1.2 | Apache-2.0 OR GPL-2.0-or-later (used under GPL-2.0-or-later; everest/HACL code stays off) | github.com/Mbed-TLS |
| zlib 1.3.1 | Zlib | github.com/madler/zlib |
| libpng 1.6.50 | libpng-2.0 | github.com/pnggroup/libpng |
| libjpeg-turbo 3.0.4 | IJG + BSD-3-Clause | github.com/libjpeg-turbo |
| libwebp 1.6.0 | BSD-3-Clause | webmproject.org |
| expat 2.11.0 | MIT | github.com/libexpat |
| FreeType 2.14.3 | FTL OR GPL-2.0 (used under GPL-2.0) | savannah.gnu.org |
| musl (in the static binary) | MIT | musl.cc toolchain |
| DejaVu fonts 2.37 | Bitstream Vera licence + public domain changes | github.com/dejavu-fonts |
| CA bundle (cacert-2026-11-05.pem) | MPL-2.0 (Mozilla CA store, via curl.se) | curl.se/ca |

## Filter lists (compiled into adblock.idx; data, not linked code)

| List | Licence |
|---|---|
| uBlock filters, Badware risks, Privacy, Unbreak, Quick fixes (uAssets) | GPL-3.0 |
| EasyList, EasyPrivacy | GPL-3.0-or-later OR CC-BY-SA-3.0 |
| Peter Lowe's ad and tracking server list (pgl.yoyo.org) | no licence stated; free to download and use, in uBlock Origin by default. Do not redistribute the compiled index publicly without checking with the author. |
| Online Malicious URL Blocklist (malware-filter, URLhaus data) | MIT (tooling) + CC0-1.0 (abuse.ch URLhaus data) |
| RU AdList (RUAdListCDN) | GPL-3.0 |

The compiled index is a derived work of these lists. It is a separate data file shipped next to the
GPL-2.0 program (aggregation); the lists are not part of the program's source. The build fetches
them (tools/update-lists.sh renews the pins); they are not stored in the repository.
