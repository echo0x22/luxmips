/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb <-> LuxMenu: the files they share and their formats (DESIGN-content.md, section 6).
 * Header only; LuxMenu includes it as "../luxcdb/luxcdb_proto.h".
 *
 * Job:   /run/luxcdb/queue/<prio>-<unix ms>-<rand>.job, written as .tmp and renamed; key=value lines
 *        (op key release reason world unfit cap job). prio 1 = interactive, 5 = install/removal.
 * State: /run/luxcdb/state, replaced at most 4 times a second while serve runs (key=value lines:
 *        pid job op key title phase done total files rate eta paused queued).
 * Done:  /run/luxcdb/done/<job file name>: "ok" or "err <code> <text>"; LuxMenu deletes it.
 * TSV:   user/cache/luxcdb/<name>.tsv, first line "#luxcdb-tsv 1 <column names>", fields sanitized
 *        (no tabs or control characters, valid UTF-8, capped). */
#ifndef LUXCDB_PROTO_H
#define LUXCDB_PROTO_H

#define LUXCDB_BIN	"/usr/local/bin/luxcdb"
#define LUXCDB_RUN	"/run/luxcdb"
#define LUXCDB_USER	"/root/.local/share/luxanti"	/* LUANTI_USER_PATH of luxanti-run */
#define LUXCDB_CACHE	"cache/luxcdb"			/* under the user path */
#define LUXCDB_TSV_MAGIC "#luxcdb-tsv 1"

#define LUXCDB_PRIO_UI	1
#define LUXCDB_PRIO_BG	5

/* games.tsv (also txp.tsv, mods-*.tsv, search-*.tsv) */
enum {
	GT_KEY, GT_TITLE, GT_AUTHOR, GT_DESC, GT_LIVE, GT_PIN, GT_CLASS, GT_DELTA, GT_ZIP, GT_MAPGEN,
	GT_FIXES, GT_FLAGS, GT_NOTE, GT_INSTALLED, GT_THUMB, GT_NCOL
};
#define GT_HEADER "key\ttitle\tauthor\tdescription\tlive\tpinned\tclass\tdelta_mb\tzip_mb\tmapgen\tfixes\tflags\tnote\tinstalled\tthumb"

/* installed.tsv */
enum { IT_TYPE, IT_KEY, IT_FOLDER, IT_TITLE, IT_RELEASE, IT_FIXES, IT_BROKEN, IT_GAMEID, IT_CLASS, IT_MAPGENS,
	IT_MODES, IT_NCOL };
#define IT_HEADER "type\tkey\tfolder\ttitle\trelease\tfixes\tbroken\tgameid\tclass\tmapgens\tmodes"
/* type: "builtin" or "game"; mapgens: the New-world choices, the default first (empty: Luanti's own);
 * modes: "survival", "creative" (the game allows only that one) or "both" */

/* worlds.tsv */
enum {
	WT_FOLDER, WT_NAME, WT_GAMEID, WT_GAMETITLE, WT_GAMEKEY, WT_PRESENT, WT_CLASS, WT_MODE,
	WT_MAPGEN, WT_MODS, WT_NCOL
};
#define WT_HEADER "folder\tname\tgameid\tgame_title\tgame_key\tgame_present\tclass\tmode\tmapgen\tmods"

/* downloads.tsv: partial downloads that can resume (user/.luxcdb/dl/<A>__<N>__<R>.zip.part) */
enum { DT_KEY, DT_RELEASE, DT_TITLE, DT_HAVE, DT_SIZE, DT_NCOL };
#define DT_HEADER "key\trelease\ttitle\thave\tsize"

/* info/<A>__<N>.tsv: one "name<TAB>value" per line (license, media_license, warnings, tags, dev_state,
 * release, size, unpacked, fixes, mapgen, preflight); desc/<A>__<N>.txt: the long description as text */

/* thumbnails: thumb/<A>__<N>.argb = "LXA1", u32 width, u32 height, u32 0 (little endian), then
 * width * height premultiplied 0xAARRGGBB pixels (LuxMenu's struct sprite) */
#define LUXCDB_ARGB_MAGIC "LXA1"

/* phases in the state file */
#define LUXCDB_PHASES "queued waiting resolving downloading verifying unpacking fixing installing syncing done failed paused cancelled"

/* exit status of luxanti-run while luxcdb holds the content lock */
#define LUXANTI_EXIT_BUSY 75

#endif
