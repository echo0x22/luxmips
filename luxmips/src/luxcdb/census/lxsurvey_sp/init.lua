-- SPDX-License-Identifier: GPL-2.0-only
-- content census: registrations and Lua heap after all mods loaded, then timed emerges
local function count(t) local n = 0 for _ in pairs(t or {}) do n = n + 1 end return n end
local function emit(tag, t) core.log("action", "lxsurvey " .. tag .. " " .. core.write_json(t)) end

core.register_on_mods_loaded(function()
	collectgarbage("collect"); collectgarbage("collect")
	local nodes, meshnodes, liquids, nodeboxes = 0, 0, 0, 0
	for _, d in pairs(core.registered_nodes) do
		nodes = nodes + 1
		if d.drawtype == "mesh" then meshnodes = meshnodes + 1 end
		if d.drawtype == "nodebox" then nodeboxes = nodeboxes + 1 end
		if d.liquidtype == "source" then liquids = liquids + 1 end
	end
	local crafts = 0
	emit("loaded", {
		lua_kb = math.floor(collectgarbage("count")),
		nodes = nodes, mesh_nodes = meshnodes, nodebox_nodes = nodeboxes, liquid_sources = liquids,
		items = count(core.registered_items), craftitems = count(core.registered_craftitems),
		tools = count(core.registered_tools), entities = count(core.registered_entities),
		abms = #core.registered_abms, lbms = #core.registered_lbms,
		globalsteps = #core.registered_globalsteps,
		on_generated = #(core.registered_on_generateds or {}),
		biomes = count(core.registered_biomes), decorations = count(core.registered_decorations),
		ores = count(core.registered_ores), schematics = count(core.registered_schematics),
		aliases = count(core.registered_aliases),
		mg_name = core.get_mapgen_setting("mg_name"), chunksize = core.get_mapgen_setting("chunksize"),
	})
end)

-- timed emerges: an area at the origin, then one 400 nodes away (fresh terrain)
local areas = {
	{vector.new(-40, -24, -40), vector.new(39, 23, 39)},   -- 5x3x5 = 75 blocks
	{vector.new(360, -24, 360), vector.new(439, 23, 439)},
}
local function run(i)
	if i > #areas then
		emit("done", {lua_kb = math.floor(collectgarbage("count")), active_objects = count(core.luaentities)})
		-- singleplayer: keep running; the harness samples RSS/CPU and kills the process
		local function tick()
			local p = core.get_player_by_name("singleplayer")
			emit("tick", {lua_kb = math.floor(collectgarbage("count")), active_objects = count(core.luaentities),
				player = p and core.pos_to_string(vector.round(p:get_pos())) or "none"})
			core.after(5, tick)
		end
		core.after(5, tick)
		return
	end
	local t0 = core.get_us_time()
	core.emerge_area(areas[i][1], areas[i][2], function(_, _, remaining)
		if remaining == 0 then
			emit("emerge" .. i, {ms = math.floor((core.get_us_time() - t0) / 1000)})
			core.after(0, run, i + 1)
		end
	end)
end
core.after(1, run, 1)
