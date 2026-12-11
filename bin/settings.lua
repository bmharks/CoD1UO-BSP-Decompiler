pause = 1				-- wait for a key stroke at the end of the process

batch_file = 0			-- write batch file for quick redecompilation and copies BSP file
statistics = 0			-- writes statistics text file

export_raw_lumps = 0	-- exports raw lumps (lump splitter)
export_html = 0			-- exports lumps / bsp in HTML format, else in TXT format
export_bsp = 0			-- exports interpreted data of all lumps
export_lumps = 0		-- exports interpreted data per lump

map = 1					-- writes MAP file
map_version = 0			-- MAP file format for either (CoD) 1, 2, 4 or 5; 0 picks the format matching the BSP version
map_layers = 1			-- enables layers
map_brushes = 1 		-- appends brushes
map_triangles = 1		-- appends all triangles stored as in the draw lumps
map_entities = 1		-- appends entities
map_models = 1			-- appends models
map_spawns = 1			-- appends spawns

caulk_brushes = 0		-- makes all brushes caulk (except tool textures)
caulk_tool_brushes = 0	-- makes all tool brushes caulk
caulk_triangles = 0		-- makes all triangles caulk (except tool textures)

layer_split = 1

game_path = ""			-- folder with the game's .pk3 files (e.g. "C:/Program Files/Call of Duty/main");
						-- needed to recover the texture alignment of brush faces (CoD1)

map_portals = 0			-- CoD1: 1 rebuilds the cell portal brushes (common/portal), so the recompiled
						-- map has cells like the original (better in-game performance); q3map then
						-- aborts on some maps (mp_bocage, mp_neuville, trainstation). See readme.txt

drop_sliver_faces = 1	-- 1 drops brush faces thinner than 0.25 units when the brush grows by at most
						-- 0.5 units without them (q3map gets a line from their rounded points)

seal_like_original = 1	-- CoD1: 1 puts caulk brushes behind surfaces that sealed the original map without a
						-- brush (terrain, faces of brushes the BSP does not keep); without them it leaks

comment_stray_entities = 1	-- CoD1: 1 writes point entities that sit outside the original's sealed space (added
						-- to the BSP after it was compiled) as comments, with a warning: q3map would find
						-- the map leaking from them and skip vis. Only for originals compiled with vis

drop_sliver_patches = 1	-- CoD1: 1 drops terrain patches whose triangles are all thinner than 0.3 units
						-- (split along either diagonal): invisible, and q3map fails to triangulate them

drop_thin_strips = 1	-- CoD1: 1 drops flat terrain patches less than 1 unit wide (a fascia along an
						-- eave): q3map merges them into one long polygon it cannot triangulate

lift_flat_curves = 1	-- CoD1: 1 moves flat curves that lie on another coplanar surface 0.5 units to
						-- their front (q3map merges them with it into slivers)

lift_thin_terrain = 1	-- CoD1: 1 moves the middle vertex of terrain triangles thinner than 0.3 units
						-- about 0.5 units off the surface, so q3map does not merge the thin fans of the
						-- original compile with the ground around (its triangulation fails on them)

face_sample_sizes = 1	-- CoD1: 1 writes the lightmap sample size of the original on brush faces and patches
						-- it lit clearly coarser than 16 units per texel; compiled with -samplesize 16 (the
						-- default) large maps run out of lightmap space otherwise (Lightmap allocation failed,
						-- MAX_MAP_LIGHTING)
separate_touching_faces = 1	-- CoD1: 1 moves a thin brush's face that cuts a long thin hole into another
						-- brush's face 0.25 units into its brush (q3map cannot triangulate the hole)

terrain_from_collision = 1	-- CoD1: 1 writes the colliding terrain as the original grids, stored exactly in the
						-- patch collision lump (the drawn terrain is simplified, it gives many small patches)

approximate_curves = 1	-- CoD1: 1 writes curves whose draw triangles do not fit exactly as curves with
						-- approximate texture coordinates (within 0.05), not as terrain

snap_terrain = 1		-- CoD1: 1 moves terrain vertices within 0.35 units of a brush corner onto it
						-- (the draw vertices are rounded; q3map fails on the slivers otherwise)
caulk_hidden_faces = 1	-- CoD1: 1 writes brush faces the original compile did not draw (no draw triangle
						-- of their material on them) as caulk: hidden in the original too, and q3map
						-- fails to triangulate many of them (thin sides of sheets, long strips)
exact_plane_points = 0	-- 1 writes the points of sloped brush planes exactly on the plane (float values with
						-- many decimals) instead of the face corners with 4 decimals. Each way q3map fails
						-- on some maps that the other compiles; test_custom_map.py tries 1 when 0 fails
weld_terrain = 1		-- CoD1: 1 welds terrain vertices of a surface closer than 0.5 units (rounded copies
						-- of one point: q3map fails to triangulate the slivers between them)
