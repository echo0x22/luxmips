/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti default settings: Luanti's defaults, overridden for the VF320 (74Kc at 1 GHz without
 * FPU, software rendering into a 288x216 picture, ~30 MB of RAM for the whole game). Called at
 * the end of Luanti's set_default_settings() (patches/0002), so minetest.conf in the user
 * directory still overrides everything. Measurements behind the choices: README.md. */
#include <cstdlib>
#include <string>
#include "settings.h"

void luxanti_default_settings(Settings *s)
{
	/* video: our software driver reports itself as the NULL driver (la_driver.cpp) */
	s->setDefault("video_driver", "null");
	s->setDefault("screen_w", "288");
	s->setDefault("screen_h", "216");
	s->setDefault("fullscreen", "false");
	s->setDefault("fps_max", "30");
	s->setDefault("fps_max_unfocused", "30");
	s->setDefault("vsync", "false");
	s->setDefault("enable_post_processing", "false");
	s->setDefault("antialiasing", "none");
	s->setDefault("undersampling", "1");
	s->setDefault("mip_map", "false");
	s->setDefault("bilinear_filter", "false");
	s->setDefault("trilinear_filter", "false");
	s->setDefault("anisotropic_filter", "false");
	s->setDefault("enable_dynamic_shadows", "false");
	s->setDefault("enable_bloom", "false");
	s->setDefault("enable_volumetric_lighting", "false");
	s->setDefault("enable_auto_exposure", "false");
	s->setDefault("enable_waving_water", "false");
	s->setDefault("enable_waving_leaves", "false");
	s->setDefault("enable_waving_plants", "false");
	s->setDefault("enable_3d_clouds", "false");
	s->setDefault("enable_clouds", "false");
	s->setDefault("luxanti_clouds", "false");	/* patch: Game::updateClouds */
	s->setDefault("enable_particles", "false");
	s->setDefault("smooth_lighting", "false");
	s->setDefault("translucent_liquids", "false");
	s->setDefault("leaves_style", "opaque");
	s->setDefault("connected_glass", "false");
	s->setDefault("enable_minimap", "false");
	s->setDefault("inventory_items_animations", "false");
	s->setDefault("show_entity_selectionbox", "false");
	s->setDefault("enable_fog", "true");
	s->setDefault("fog_start", "0.5");
	s->setDefault("viewing_range", "20");		/* Luanti's minimum */
	{
		/* luxanti-run: the catalogue's rangeNN word for this world's game. A game whose camera
		 * stands farther from the player than the range (Extra Ordinance looks down from 28
		 * nodes, into black fog) shows nothing of its world at 20. */
		const char *range = getenv("LUXANTI_RANGE");
		int nodes = range ? atoi(range) : 0;

		if (nodes > 20)
			s->setDefault("viewing_range", std::to_string(nodes > 100 ? 100 : nodes));
	}
	s->setDefault("fov", "72");

	/* fonts: no CJK fallback (DroidSansFallbackFull has 28k glyphs: 1 MB of glyph slots per
	 * font instance); small sizes for the 288x216 picture */
	s->setDefault("fallback_font_path", s->get("font_path"));
	/* sizes are scaled by 0.5 (48 dpi, la_device.cpp) x gui_scaling 0.5: 32 -> 8 px */
	s->setDefault("font_size", "32");
	s->setDefault("mono_font_size", "32");
	s->setDefault("chat_font_size", "28");
	s->setDefault("gui_scaling", "0.5");
	s->setDefault("hud_scaling", "0.5");
	s->setDefault("console_height", "0.4");
	s->setDefault("recent_chat_messages", "4");

	/* client map: few blocks, one mesh thread, meshes per block */
	s->setDefault("client_mesh_chunk", "1");
	/* no merging of small mesh buffers into per-frame copies: draw calls cost nothing here,
	 * the copies cost memory, and only the original static buffers get group culling */
	s->setDefault("mesh_buffer_min_vertices", "0");
	s->setDefault("mesh_generation_threads", "1");
	s->setDefault("client_mapblock_limit", "60");
	s->setDefault("client_unload_unused_data_timeout", "30");
	s->setDefault("enable_local_map_saving", "false");

	/* built-in server: small active area, one emerge thread, small map chunks */
	/* memory budget (~20 MB for the whole game): only the blocks next to the player's */
	s->setDefault("max_block_send_distance", "1");
	s->setDefault("max_block_generate_distance", "1");
	s->setDefault("max_simultaneous_block_sends_per_client", "4");
	s->setDefault("active_block_range", "1");
	s->setDefault("active_object_send_range_blocks", "2");
	s->setDefault("server_unload_unused_data_timeout", "20");
	s->setDefault("emergequeue_limit_total", "64");
	s->setDefault("emergequeue_limit_diskonly", "16");
	s->setDefault("emergequeue_limit_generate", "16");
	s->setDefault("num_emerge_threads", "1");
	s->setDefault("chunksize", "1");
	s->setDefault("mg_name", "v6");
	s->setDefault("map_compression_level_disk", "0");	/* zstd level 1 */
	s->setDefault("map_compression_level_net", "0");
	/* no fsync from the game: an fsync waits for an f2fs checkpoint, and with swap on the same
	 * USB stick those were seen hanging for minutes under memory pressure */
	s->setDefault("sqlite_synchronous", "0");
	s->setDefault("server_map_save_interval", "60");

	/* offline; sound effects through la_sound.cpp (patch: Game::initSound) */
	s->setDefault("enable_sound", "true");
	s->setDefault("serverlist_url", "");
	s->setDefault("enable_split_login_register", "false");
	s->setDefault("menu_last_game", "minetest");
	s->setDefault("show_debug", "false");
}
