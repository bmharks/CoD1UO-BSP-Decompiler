Call of Duty 1 and 2 BSP Decompiler                         CoDEmanX and Daevius
-----------------------------------------                   --------------------
                                                               April 9th, 2011

Hereby we release our decompiler and the sources. May it prove to be useful for
you or your team.

By modifying the settings.lua file you can alter the output of the decompiler.
Drop BSP files from CoD1 or CoD2 onto the executable for decompilation.


Please emphasize that you used our decompiled sources, either put a link to a
post about the tool / about us, or put our names in your credit list. We have
spend much time on this project and we're pleased to hear whenever other people
appreciate the work!

This tool is released for educational purposes only. We are not responsible for
any map piraty or other issues caused.

CoDEmanX and Daevius


================================================================================
Development notes: recompiling decompiled CoD1 / UO maps               Dec 2026
================================================================================

For years, maps decompiled from CoD1 / CoD:UO BSPs opened in Radiant but could
not be compiled again with the UO q3map. This has been fixed. The test was
mp_foy: decompile, then q3map (-game uo -samplesize 32, as the stock batch file
does), then q3map -vis -fast. All three steps finish without errors.

Use map_version = 0 (format picked from the BSP) and caulk_triangles = 0. These
are now the defaults in bin/settings.lua. The old defaults wrote CoD5-format
maps and made all terrain invisible caulk.


Why recompiling failed
----------------------

Several problems in the generated .map, each one fatal for q3map:

- Every draw triangle was written as its own terrain patch. That is over 100k
  patches for a map like mp_foy, past q3map's limit (MAX_MAP_DRAW_SURFS).
  Triangles are now welded and joined into 2-row patchTerrainDef3 quad strips.
  The "turned" vertex flag picks the diagonal, so each original triangle is
  kept exactly. A lone triangle at the end of a strip becomes a quad with a
  collapsed corner. q3map drops the degenerate half. Do not close it with a
  midpoint vertex: that makes a T-junction q3map cannot merge.

- Brush faces are also stored as draw triangles, so they were written twice:
  once as brushes, once as patches. Triangles that lie on a face of a brush
  with the same material are now skipped. The test checks the centroid, the
  corners and the edge midpoints. Materials are compared by name, because one
  name can have several material entries with different flags.

- Brush reconstruction wrote duplicate, degenerate and bevel planes. In the BSP,
  brush sides 0-5 are axial bounds stored as float coordinates (xmin, xmax,
  ymin, ymax, zmin, zmax), and from side 6 on they are plane indices. The
  compiler adds bevel planes, and the axial bounds can be loose: they need not
  touch the brush. Each side is now clipped against all the others, and sides
  without a real face are dropped. The 3 points of each face come from its
  winding and are snapped to integers when the plane stays the same.

- Zero-area terrain triangles make q3map abort (DeriveTextureVectors). They
  are skipped.

- Content flags were not written. q3map then took them from the shaders
  alone: every brush and patch was structural (MAX_WINDINGS_PER_CELL), and
  brushes that were compiled as non-solid became solid. In tankdrivetown that
  multiplied the BSP leaves by 9 and overflowed the vis data. The full content
  flags of each side's material are now written: in the contents column of
  brush sides, and in the patch header. q3map combines them with the shader's.

- The materials in the BSP store the contents of the whole brush, so a
  side's material name does not always say what the face did. In chateau,
  common/trigger sides belong to solid structural brushes. The current trigger
  shader would make those brushes non-solid, and the map leaked. Such sides
  are now written as common/caulk (brush_side_texture in src/map.cpp).

- The decompiler opened the BSP for reading and writing ("rb+"), so read-only
  files (e.g. extracted from the .pk3 files) could not be opened. Now "rb".

- The CoD1 draw vertex layout was wrong. It is: position[3], st[2],
  lightmap[2], normal[3], rgba. The colour bytes are R, G, B, A in memory.

- The original compile splits flat terrain at T-junctions. This leaves fans of
  thin triangles and vertices in the middle of straight borders. q3map merges
  all coplanar terrain with the same shader into polygons, even across
  patches; nothing in the patch header or the texture coordinates stops this.
  With those extra vertices it builds self-touching polygons, and fails with
  "triangulation failed!". These vertices are now removed by collapsing them
  into a neighbour (TJunctionRemover in src/map.cpp). A collapse is only done
  when the texture coordinates and colours, sampled over the area, stay the
  same. Draw vertices are rounded (to about 0.25 units), so "flat" and
  "straight" are tested with a tolerance (0.2 units to the plane, 0.3 units to
  a border line).

- Sliver triangles (thinner than 0.1 units) also make q3map's merged polygons
  fail to triangulate. They are not written; q3map closes the T-junctions they
  leave.

- Brush models are stored relative to their entity's "origin" key. The compiler
  removes the origin brush. Brush points are now offset by the origin, and an
  8x8x8 common/origin brush is written back.


Remaining differences (mp_foy, original vs. recompiled)
-------------------------------------------------------

  models 73 / 73, entities 2240 / 2240, drawn area 99.8 %,
  brushes 10673 / 10494, triangles 105738 / 103444

- Boulder terrain: about 25 % of its area is missing. All of it is downward
  facing triangles below the ground (undersides of buried boulders). q3map
  culls them; nothing visible is lost.
- Brushes: about 93 brushes are really gone, all non-solid, invisible helpers
  (common/nodraw_notsolid, common/nodraw_decal). Every clip brush is present.
  The rest of the count difference comes from changed bounds. q3map writes
  tight bounds where the original had loose ones, and picks a different
  material to represent a brush. The test used stand-in common.shader
  definitions, which may be the cause.
- common/cliponeway patches are written to the .map but did not show up as
  drawn surfaces. The stand-in shader made them nodraw; the real shader is
  expected to behave like the original compile.
- The retriangulated terrain differs slightly, because q3map merges and
  re-triangulates coplanar terrain itself.


Limitations
-----------

- Texture alignment of brush faces is not recovered. All faces are written with
  offset 0 0, rotation 0, scale 1 1. Terrain patches keep their exact texture
  coordinates and vertex colours.
- The map has not been lit. flare needs the retail game .pk3 files; without them
  it fails, even on the original map.
- Only CoD1 / UO output (map_version 1) was tested. The CoD2+ output (mesh
  triangles, map_version 2-5) is unchanged in format and untested.
- Terrain and curves are written as 2-row patchTerrainDef3 strips, mostly a
  single quad each. The original source maps use larger grids, and curve
  patches (patchDef5) for things like pipes and trims. The compiler reorders
  the triangles, so the grids cannot be read back from the soups' vertex
  order. Many small patches are behind most of the remaining failures below.
- The Windows Code::Blocks project was not rebuilt. src/settings.cpp now
  includes <lua/lua.h>, or <lua.h> when that is missing; check the Lua include
  path. A Makefile for Linux builds to bin/bsp_decompiler.


Other things worth knowing
--------------------------

- Setting up q3map (uotools/bin/q3map.exe from the mod tools):
  - The tools must be inside a folder named "Call of Duty". The game folder
    (uo) and main/ must be next to them.
  - q3map uses fixed-size path buffers. A long path makes it crash; exit code 3
    was seen. Keep the install path short, e.g. map a drive letter to it.
  - q3map calls abort() on errors, so the last message (the actual error) is
    often lost from the console. Under Wine, run with WINEDEBUG=+msgbox to see
    it.
- Shaders: the sky shader needs "surfaceparm nolightmap" or q3map fails with
  "Lightmap allocation failed". A portal shader without a valid portal causes
  "couldn't determine plane for portal".
- Collision maps: q3map loads collmaps/<model>.map (from the .pk3 files) for
  every misc_model and adds its brushes to the BSP. The original BSP already
  contains them, and the decompiled map holds them as world brushes, so a
  recompile has them twice. Confirmed on mp_harbor: 59 brushes duplicated.
  This wastes some space but did not break a compile. Fixing it would need the
  decompiler to read the collmaps and skip the matching brushes. There is no
  fixed place for these brushes in the BSP: they are first in the brush list
  on some maps and mixed in on others.
- Very large maps (tankdrivecountry) need "-blocksize 0" on the q3map command
  line. Otherwise q3map cuts the world into 1024 unit blocks, and the vis data
  overflows (MAX_MAP_VISIBILITY). A worldspawn key does not work.
- The mod tools contain MP_FOY.MAP, the original source of mp_foy. It is the
  best reference for the source format: patch headers carry full content flags
  (e.g. 134217732), brush sides carry 0 or 134217728 in the contents column.
- Hint brushes come out with hint on all sides; the BSP does not keep which
  sides were skip. On tankdrivetown this made no difference to the vis
  clusters.
- q3map prints many "tris with 2+ major axes; bad lighting likely" warnings and
  "vertices couldn't be merged because the textures point different ways".
  These do not stop the compile. They follow from texture alignment not being
  recovered and from steep terrain.


Test results: all CoD1 maps (Dec 2026)
--------------------------------------

All 43 BSPs from the CoD1 main .pk3 files (27 single player, 16 multiplayer),
with the real shaders and collmaps loaded. Command: q3map -game uo
-samplesize 32, then q3map -vis -fast.

- Decompile: 43 of 43.
- q3map BSP: 33 of 43. All 16 multiplayer maps compile.
- vis: 30 of 43. All multiplayer maps except mp_chateau (too many vis
  clusters).

Still failing:

  triangulation failed    carride, chateau, sewer, ship, training
                          (thin curved pieces such as pipes and trims; the
                          original source has them as curve patches)
  MAX_MAP_LIGHTING        airfield, dam, stalingrad, truckride
                          (too many small patches; each gets its own
                          lightmap block, -samplesize 64 does not help)
  MAX_MAP_PATCHCOLLIDES   rocket (too many patches)
  vis MAX_MAP_VISIBILITY  mp_chateau, powcamp: too many vis clusters, cause
                          not yet found; tankdrivecountry passes with
                          -blocksize 0

Where checked, multiplayer maps recompile closely, e.g. mp_harbor: 10 / 10
models, 298 / 298 entities, 100.0 % of the drawn area.

