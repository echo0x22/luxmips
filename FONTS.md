# Fonts

The Linux userland and asset generators contain no font files and no generated glyph data. The asset generators read fonts installed on the build machine and write glyph bitmaps, and in one case a font subset, into files that are then compiled into the programs or installed beside them. Those outputs are not checked in. (The Android companion app in `luxmips/src/luxlink-android/app/src/main/assets/fonts/` is the one exception: it includes `inter.ttf` and `mono.ttf` alongside their OFL 1.1 licence texts.)

So the notices below matter the moment you build: **a binary, a data file or an image built from this tree embeds font glyphs and has to be distributed together with the `licenses/` directory.** The fonts are used under their own names, unmodified apart from rasterising and subsetting, and are not sold on their own. None of them declares a Reserved Font Name.

## Which font ends up where

| Generated file | Made by | Fonts | Form |
|---|---|---|---|
| `luxmips/src/luxmenu/luxmenu.dat` | `luxmenu/mkassets.py` with `luxmips/tools/design/luxmenu_mock.py` | Inter, Adwaita Mono (Regular, Bold) | glyph bitmaps, rendered text |
| `luxmips/src/luxmenu/lang/*.lxf` | `luxmenu/mklang.py` | Inter; Noto Sans (Regular, Bold); Noto Sans CJK (Regular, Medium); Noto Sans Arabic and Thai (Regular, Bold) | glyph bitmaps per language |
| `luxmips/src/luxterm/luxterm.dat`, `sim/soft-waiting.png` | `luxterm/mkassets.py` with the same mock | Inter, Adwaita Mono (Regular, Bold) | glyph bitmaps, rendered text |
| `luxmips/src/luxcast/lxfont.h` (compiled into `luxcast`, `luxplay`, `luxairplay`, `luxdlna`, `luxmiracast`) | `luxcast/mkfont.py` | Inter | glyph coverage bitmaps |
| `luxmips/src/luxremote/web.h` (compiled into `luxremote`) | `luxremote/mkweb.py` | Inter | **a font file**: a WOFF2 subset (weights 400 to 650, Latin and Cyrillic) made with fontTools, served to the phone as "Inter"; also captions rendered as images |
| `luxmips/src/luxcast/lang/*.lxp` (glyph packs of the receivers) | `luxcast/mkfont.py` | Inter; Noto Sans CJK, Arabic and Thai (the faces `luxmips/tools/luxi18n.py` picks) | glyph coverage bitmaps per language |
| `luxmips/src/luxpad/luxpad-lang/*.lpt` | `luxpad/mkassets.py` | DejaVu Sans Bold; Noto Sans CJK, Arabic and Thai (`luxi18n.py`) | glyph bitmaps per language |
| `luxmips/src/luxchess/assets.c`, `lang/*.lcf` | `luxchess/mkassets.py` | Inter; Noto Sans CJK, Arabic and Thai (`luxi18n.py`) | glyph bitmaps, pieces |
| `luxmips/src/luxarcade/font.c` | `luxarcade/mkfont.py` | Inter | glyph coverage bitmaps (English, Russian) |
| the browser's fonts (`luxsurf/build.sh`) | `luxsurf/tools/instance-inter.py` | Inter, Noto Sans Arabic and Thai; DejaVu (downloaded) | **font files**: static Inter instances with the Noto glyphs merged in |
| `luxmips/src/luxpad/luxpad.dat`, `controller-preview.png` | `luxpad/mkassets.py` | DejaVu Sans Bold | rendered text |
| the boot splash and intro frames | `luxmips/distro/splash/gen_combined.py`, `luxmips/distro/splash/gen_splash.py` | Inter | rendered text |
| the older text splash | `luxmips/tools/gen-splash.py` | DejaVu Sans, DejaVu Sans Mono | rendered text |

`luxmips/src/luxmenu/sim/sheet.py` and `sim/compare.py` use Inter for labels on test sheets only.

## The fonts

| Font | File read by the generators | Reference version | Licence | Text |
|---|---|---|---|---|
| Inter, by The Inter Project Authors, https://github.com/rsms/inter | `/usr/share/fonts/inter/InterVariable.ttf` | 4.1 (4.001) | SIL Open Font License 1.1 | `licenses/OFL-1.1-Inter.txt` |
| Adwaita Mono, GNOME's build of Iosevka by Renzhi Li, https://gitlab.gnome.org/GNOME/adwaita-fonts | `/usr/share/fonts/Adwaita/AdwaitaMono-{Regular,Bold}.ttf` | adwaita-fonts 51.0 | SIL Open Font License 1.1 | `licenses/OFL-1.1-Adwaita-Mono.txt` |
| Noto Sans, Noto Sans Arabic, Noto Sans Thai, by The Noto Project Authors, https://github.com/notofonts | `/usr/share/fonts/noto/NotoSans*-{Regular,Bold}.ttf` | 2.015, 2.013, 2.002 | SIL Open Font License 1.1 | `licenses/OFL-1.1-Noto.txt` |
| Noto Sans CJK, by Adobe, https://github.com/notofonts/noto-cjk | `/usr/share/fonts/noto-cjk/NotoSansCJK-{Regular,Medium}.ttc` | 2.004 | SIL Open Font License 1.1 | `licenses/OFL-1.1-Noto.txt` |
| DejaVu Sans, https://dejavu-fonts.github.io | `/usr/share/fonts/TTF/DejaVuSans*.ttf` | 2.37 | Bitstream Vera licence; DejaVu's changes are public domain | `licenses/DejaVu-Bitstream-Vera.txt` |

The paths are those of an Arch-family system; the scripts name them near their top. The licence of each font was read from the font file's own name table. (Some distributions package Noto under an Apache notice, while the Noto Sans font files themselves carry OFL 1.1.)

One fixed font is source in the tree and is covered by [THIRD_PARTY.md](THIRD_PARTY.md): the public-domain font8x8 (`luxmips/src/luxretro/font8x8.h`). `luxmips/src/luxcube/lc_font.h` is the project's own 5×7 font. The console font (`latarcyrheb-sun32` from `kbd`) is not included; `luxmips/distro/profile/usr/share/consolefonts/luxmips-16x32.SOURCE` records how to recreate it.
