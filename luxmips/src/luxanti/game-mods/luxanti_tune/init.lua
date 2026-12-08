-- luxanti_tune: LuxMIPS settings for Minetest Game on the VF320 (added by luxanti's `make dist`).
-- A tighter garbage collector: the server's Lua heap is a large part of the game's ~20 MB budget.
collectgarbage("setpause", 110)
collectgarbage("setstepmul", 300)
