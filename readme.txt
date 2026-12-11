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

Set game_path in bin/settings.lua to the game's main folder (the one with the
.pk3 files). Without it the brush textures are not aligned (see below).


Why recompiling failed
----------------------

Several problems in the generated .map, each one fatal for q3map:

- Every draw triangle was written as its own terrain patch. That is over 100k
  patches for a map like mp_foy, past q3map's limit (MAX_MAP_DRAW_SURFS).
  Triangles are now welded and joined into patchTerrainDef3 patches (see
  "How terrain patches are rebuilt" below). Every original triangle is kept
  exactly, with its winding.

- Every patch was solid. q3map puts each solid patch into a fixed-size
  collision table (MAX_MAP_PATCHCOLLIDES), which training and truckride
  overflowed. In the original compile many patches did not collide at all
  (the maps use clip brushes instead): e.g. the truckride tunnel concrete has
  4542 draw triangles and 2 collision triangles. The BSP keeps the collision
  surfaces of the solid patches, so each triangle is now tested against them.
  Triangles that did not collide go into separate patches with content flag 4,
  which q3map compiles as drawn but not colliding (CollisionLookup in
  src/map.cpp).

- Lightmap space overflowed (MAX_MAP_LIGHTING) on airfield, stalingrad and
  others. The original compile gave coarse lightmaps to background terrain.
  The lightmap texel size of each soup is measured from its lightmap
  coordinates, and patches much coarser than the rest of the map get it as
  their sample size (6th value of the patch header, world units per texel,
  0 = default; MP_FOY.MAP uses 512 for its background terrain).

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

- Sliver triangles (thinner than 0.3 units) also make q3map's merged polygons
  fail to triangulate. They are not written; q3map closes the T-junctions they
  leave. The T-junction removal does not make new ones either: collapsing the
  vertices along one edge of a long thin strip (tankers_field's 0.75 unit roof
  fascia) would leave long triangles a fraction of a unit thin.

- Where terrain meets a brush, the rounded draw vertices lie up to about 0.3
  units off the brush's corners. q3map then finds slivers between the two
  edges and stops with "code bug: triangulation failed!" (in Salerno: a
  gable face and the roof underside next to it). Terrain vertices within
  0.35 units of a brush corner are now moved onto it (CORNER_SNAP,
  snap_to_brush_corners in src/map.cpp). A move is undone if it would make
  one of the vertex's triangles a sliver or turn it over: two corners of a
  triangle moved onto the same point give q3map a degenerate triangle
  (DeriveTextureVectors).

- Brush faces that are almost zero wide (under 0.1 units, area / longest
  edge) were written with 3 points that, rounded to 4 decimals, lie on a
  line: q3map stops with "Degenerate triangle given to DeriveTextureVectors"
  (Alpenrod_2_UO, La_Breche_ru, Les_Ouillers). Such a face is dropped when
  the brush grows by at most 0.5 units without it (drop_sliver_faces in
  settings.lua, brush_faces in src/map.cpp). Raised to 0.25 units on
  2026-12-09: dminus1_b4 failed on a face 0.16 units thick.

- q3map derives a face's texture vectors from the triangle of the face's
  three points (the "ref pos" it prints is the first point), and that
  triangle must lie on the face itself, not only on its plane: points off
  the face give "Degenerate triangle given to DeriveTextureVectors". Found
  2026-12-09: a large triangle around each face's center made russian_dojo
  and mp_stachanov fail, a small one inside the face compiled. So the shared
  plane points of a seam (shared_plane_points) are reused only by a face
  they lie on (shared_points_on_face). Before, a brush reused the points of
  any brush on the same plane, even 430 units away (russian_dojo's row of
  glass panes). This fixed russian_dojo, mp_stachanov,
  REV_SaintPeterburgSeaport (gets past bsp; vis then fails, see the leaf
  failures) and mp_pierrambo_hotel (to do item 6). The points can therefore
  not be chosen freely for precision (a large triangle on the exact plane),
  and recovering the mapper's whole-number points from the float planes is
  ambiguous for all but small normals (37 of 113 sloped planes in
  dminus1_b4, 0 of 6 in russian_dojo).

- Plane points that are not whole numbers were written with 4 decimals.
  On a short face (NN_LFMjump's window panes: points 1.3 units apart) that
  rounding tilted the plane by up to 1.5e-5, more than q3map's normal
  epsilon: 1e-7 in the UO q3map, which reads the points as 32-bit floats
  (NORMAL_EPSILON, DIST_EPSILON 0.001 in src/q3map/map.c of
  github.com/7894752/q3map-uo, a byte-identical source reconstruction; it
  is built without DOUBLEVEC_T). So the ~10 coincident brushes of a pane (glass3 and
  common/blank, whose faces are too short for the shared points) gave q3map
  several planes it did not merge, and a 0.12 unit sliver where they met
  ("triangulation failed"). Found 2026-12-09. Now each such point is moved
  a few float steps (at most ~0.01 units) to a position that is exact as a
  32-bit float and lies on the BSP plane to about 1e-8
  (plane_exact_point), and is written exactly (format_point in
  src/common.cpp, e.g. -3105.069091796875). This holds whether q3map reads
  the numbers as floats or doubles. The coincident sides now agree to 9
  digits. russian_dojo, mp_stachanov and mp_pierrambo_hotel still compile.
  NN_LFMjump now fails at the next pane (-2358.92 -4416.15, z 288-944) on a
  strip whose slanted edge lies on no plane of the map, so q3map makes it
  while splitting or merging faces. Not solved yet.
  Since limited to small triangles (Old_City); what this changed, and the
  batch runs with and without it: see "Turning things on/off".

- Rounded draw vertices can make several copies of one source point, up to
  0.5 units apart, with thin triangles between them (Big_House: a fan hub at
  -3933.5 -1024 and copies at -3934 / -3933.5 -1034). Terrain vertices of a
  surface closer than 0.5 units are now welded onto the "roundest" one
  (whole units first, so neighbouring surfaces pick the same point): an edge
  collapse, the slivers disappear (weld_terrain in settings.lua,
  weld_close_vertices in src/map.cpp).

- Brush plane points were snapped to whole units when the plane's normal
  stayed within 0.99999 (0.26 degrees). On long thin faces that moves the far
  end by up to 0.45 units and leaves tiny edges where faces meet (a slanted
  plank in Harbor_extra had a 0.034 unit edge). A point is now snapped only
  if every corner of the face stays within 0.01 of the snapped plane
  (plane_points).

- Sloped planes are written with the same three points for every brush on
  them (reversed on the other side of a seam), so q3map derives exactly the
  same plane on both sides (shared_plane_points, plane_points).

- A draw triangle counts as part of a brush face if its points are within
  0.25 units of the face plane and its normal within FACE_PARALLEL (0.9) of
  the face's. It was 0.999: the normal of a thin draw triangle is tilted by
  its rounded vertices (0.25 over 2.5 units is 6 degrees), so faces of thin
  decal brushes were written a second time as terrain (Fort_War).

- Brush faces the original compile did not draw (no draw triangle of their
  material on them: hidden against other brushes, outside the map) are
  written as common/caulk (caulk_hidden_faces in settings.lua,
  DrawnFaceLookup in src/map.cpp). q3map would draw them, and their extra
  surfaces (thin sides of sheets, long strips) are what its merged polygons
  then fail on. Faces with a recovered texture alignment always count as
  drawn. Checked on the regression maps: the drawn area per material of the
  recompiled BSP is the same as without it (mp_harbor 438 faces caulked).

- The entity lump of some custom maps has broken lines: a value with a
  newline in it, or a key without its opening quote (`angles" "0 1 0"`).
  The parser stopped at the first one and lost the entities after it
  (River_2_sd lost 20, its bomb zone trigger among them). It now reads
  line by line: a value ends at the last quote of its line, a key with a
  missing opening quote is repaired, and other broken lines are skipped
  (Lump<Entity>::read in BSP/src/bsp.cpp).

- Brush models are stored relative to their entity's "origin" key. The compiler
  removes the origin brush. Brush points are now offset by the origin, and an
  8x8x8 common/origin brush is written back.


How terrain patches are rebuilt
-------------------------------

The colliding terrain of CoD1 maps is written from the patch collision lump
(lump 24, with vertices in 25 and indices in 26). The compiler keeps each
terrain patch there exactly as in the source map: its vertices row by row and
both triangles of every quad (TerrainGridSet in src/map.cpp, setting
terrain_from_collision = 1 in settings.lua):
- The column count is the one for which every triangle lies within one quad;
  the compiler drops degenerate triangles, so a quad may have fewer than two.
  A quad split along its a-d diagonal gets the "turned" flag.
- Texture coordinates and colours come from the nearest draw triangle of the
  same material (within 1 unit), interpolated at the vertex. Vertices off
  the drawn surface (parts the compiler did not draw) copy them from the
  nearest grid vertex on it. Grids that are mostly not drawn are left to the
  draw triangles.
- The columns are mirrored when the draw triangles face the other way.
- Each grid is written with the soup that draws most of it (lightmap sample
  size, model, cullgroup); the colliding draw triangles it covers are not
  written.
In BeerRun the draw triangles gave 11895 patches (q3map: MAX_MAP_PATCHCOLLIDES);
from the collision lump it is 173 grids, 554 patches in all, and the map
recompiles (ASG_Last_man_standing too). Other maps: bastogne 157 -> 10
patches, In_the_Trenches 142 -> 28, mp_bastogne_b3 4325 -> 3824. Texture coordinates match the original draw vertices (median
difference 0, 35 of 18361 off, at texture seams). Collision patches that are
single triangles, and the non-colliding terrain, have no grid there.

The rest of the terrain is stored only as triangle soups, in no useful order:
only 1-2 % of the triangles still follow the grid order of the source patch.
Those patches are therefore rebuilt from the mesh, per soup:

1. Quad grids (GridBuilder): starting at border triangles, a quad is two
   triangles sharing an edge. A grid grows by whole rows and columns while
   every quad of the new row exists and shares its corners with the grid.
   Rows above and columns to the left are added by rotating the grid, which
   keeps the winding. Front and back faces of double-sided geometry are never
   paired (the triangle normals must point the same way). Grids with fewer
   than 4 quads (MIN_GRID_QUADS) are left to step 2.
2. Strips (StripBuilder): the rest becomes 2-row strips. Where the next
   triangle has no partner, the strip takes a "fan step": a quad with one
   corner repeated. Its second triangle repeats a vertex and is dropped by
   q3map, and its edges are edges of the real triangle, so nothing new is
   connected. This chains irregular meshes, such as the compiler-simplified
   boulders, into fewer patches than single quads would.

The patch header is ( rows columns contents 0 0 lightmap_sample_size 8 ). Quad
(i, j) has the corners a = V[i][j], b = V[i][j+1], c = V[i+1][j],
d = V[i+1][j+1] and is split into (a, b, c) + (c, b, d), or, with the "turned"
flag of V[i][j], into (a, d, c) + (d, a, b). The UO q3map accepts up to 32
rows and columns; 16 is used (the original maps use up to 15, and 32 saved
only 0.5 % of the patches).

Do not pack unconnected pieces into one patch (joined by degenerate quads).
q3map merges coplanar terrain into polygons, bridges the gaps and adds area
that was not there (+24 % on rocket).

Results on four maps (patches before -> after grids, fan steps, MIN_GRID_QUADS;
every triangle kept, checked by comparing the q3map triangulation):
mp_harbor 2117 -> 1748, ship 7674 -> 6267, training 12639 -> 12021,
rocket 8428 -> 7433. Still far more than the original source maps: the
compiler simplifies and splits the grids, so most of them cannot be recovered.


How curves are rebuilt
----------------------

The collision lump keeps the control grid of every colliding curve (lump 24
entries with flags 0, control points in lump 25; see "CoD1 patch collision
lumps" below): on mp_foy 350 of the source's 361 curves, the same sizes. It
does not keep the control points' texture coordinates and vertex colours.
Those are fitted from the draw triangles (CurveSet in src/map.cpp):

- The draw triangles of each soup are split into connected pieces (shared
  vertices). A piece of the curve's material whose vertices all lie on the
  bezier surface, and whose triangles face along it (not the cap of a
  cylinder, whose vertices are all on the rim), belongs to the curve. q3map
  adds the vertices of touching surfaces to the edges (T-junctions); those
  may be up to 1 unit off and are not used for the fit.
- q3map winds a curve's triangles one way round its (u, v) directions. A
  piece wound the other way belongs to a coincident curve with its rows (or
  columns) in the other order: the other side of the same surface (Brooklyn's
  sewer pipes are each two curves, seen from outside and from inside, with
  other texture coordinates). Such pieces are left to that curve; only a
  curve with no other pieces takes them.
- Each vertex gets its (u, v) on the curve; on closed curves the seam has two,
  and each triangle takes the ones closest together. q3map tessellates at
  fractions of 1/2^n per bezier block and stores the positions rounded to
  1/4 unit (every curve vertex coordinate of Brooklyn is a multiple of
  0.25), up to 0.22 units off the curve. A tessellation vertex is therefore
  found exactly: the step of 1/16 near the located parameters whose curve
  point, rounded the same way, is the vertex (rounded_parameters). Vertices
  that are not were added by the compiler where a brush cuts the curve, on
  the straight triangle edges, with values interpolated along the edge
  (Dawnville-StationN's beams through a round post, Brooklyn's pipes through
  walls); they keep their located parameters. (Earlier all parameters were
  snapped to 1/16 if within 0.02, which moved the cut vertices: Brooklyn's
  pipes are cut at v = 0.333, snapped to 0.3125.)
- q3map subdivides each bezier block evenly, in steps of 1/2^k, so the step
  of each block is found from its vertices (tessellation_steps): every step
  is on every row of the tessellation, a cut vertex that happens to round to
  a step of 1/16 is not, so the finest level whose new steps hold on average
  at least half as many vertices as the coarser steps. Vertices off the step
  are put on the nearest step that rounds to them as well (small curves,
  where neighbouring 1/16 steps round to the same point: Brooklyn's ducts
  had vertices of u = 2 taken for 2.0625), else they are cut vertices. A
  block where most vertices round to no step (some curves of mp_ship) has
  no known step and is not checked.
- A cut vertex lies on a triangle edge: along u where its v is a step, along
  v where its u is one. Its values are the curve's where the curve is
  straight along that edge (a pipe through a wall: mp_harbor's pipes have
  only those at one end) and are used for the exact fit; where the curve
  bends, they are only near it and are used only for the approximate fit
  (Sample::bent). A piece whose cut vertices do not fit is tried again
  without them; a piece of only cut vertices joins without being fitted.
- s, t and the colour are linear in the control point values: a least squares
  fit. Points no vertex decides (q3map does not subdivide flat directions) are
  set by a weak regularisation: no twist (s along one direction, t along the
  other, as in the source maps), then the middle of the neighbours.
- The compiler adds a whole number to s and t per surface, and a curve is
  often several surfaces (Brooklyn's pipes: s -195 and 196 on neighbouring
  pieces). Pieces are added outwards from the largest one; each takes the
  whole number shift of a vertex it shares with the pieces before (join).
  When none is left that shares one (the compiler cut the curve apart or
  left parts out), the largest of the rest is joined with the shift that
  fits it together with the others best (joining_shift): the minimum of the
  least squares fit is a quadratic function of the shift, so three fits
  find it. Where the vertices leave the shift open (the piece is in other
  bezier blocks) the regularisation decides, which joins the texture
  smoothly. (Earlier such pieces took the whole number nearest to the fit
  of the others, extrapolated into their blocks, which is not decided by
  the others' vertices: most of them were left out, and the curve with
  them.)
- A curve is written only if the fit reproduces every vertex (s, t within
  0.001, colour within 2) and all of its pieces connect, and between the
  vertices it stays in their range or, where it leaves it (a straight pipe
  continued into a wall, where no vertex is drawn: mp_harbor), its texture
  changes no faster than the drawn one (contained, same_density). The
  written curve's triangles are not written again.
- Otherwise, with approximate_curves = 1 (settings.lua, default), the pieces
  are joined the same way within 0.05. A piece that does not agree with
  the ones before is left out: drawn
  curves without collision are not in the collision lump, and one of the
  same material can lie on a colliding curve with another mapping
  (z_dcoy_office: two pipes in one place, t -2.09 and -1.64 at the same
  point). The pieces kept must hold at least half of the vertices. If the
  fit reproduces them within 0.05 in s and t and 8 in colour, and its
  texture changes no faster than the drawn one (same_density: between grid
  points at most 4 times the largest change per parameter unit between two
  vertices of a piece), the curve is written with those values
  (approximate_fit); the pieces left out stay terrain. The density check
  stops fits of pieces joined with wrong shifts: mp_p4trOl's railings are
  rings of 1 unit across, where the rounded positions leave the parameters
  open; joined wrongly, s ran from -79 to 193 around a ring, and q3map
  crashed writing the BSP. An approximate fit is also refused if its texture
  folds where the drawn one does not (folded): in the middle of a draw
  triangle, the orientation of the fit's (s, t) over (u, v) is the other way
  round than the triangle's own. V2's poles (2 units across) were fitted
  with s running back and forth around them, and q3map failed to
  triangulate them. Brooklyn's ducts, whose texture is mirrored on opposite
  sides in the original, keep it; but 75 of its 83 approximate fits fold
  near a misplaced vertex at a brush cut and are now terrain. Curves left as terrain
  are drawn from the compiler's tessellation, cut by the brushes around
  them, and q3map often fails to triangulate those patches ("triangulation
  failed!"): of 69 custom maps that failed so, 42 failed on such a patch.
  The rest stay terrain patches.

The source map transposes the grid: patchDef5 ( 9 3 ... ) has 9 rows of 3
points where lump 24 stores 3 rows of 9. The header written is
( rows columns 0 0 0 lightmap_sample_size 8 ). The source has 0 or 134217728
(detail) as contents, with no pattern by material, and 2, 4 or 8 in the last
field (the curve's subdivision; 8 = coarsest), which cannot be told from the
BSP for curves that are not visibly bent.

mp_foy: 217 of 350 curves written. Compared with MP_FOY.MAP (evaluated at
4 points per block), 203 have the same texture coordinates and colours and
the rest differ by at most 0.26 textures, except one colour at a corner no
vertex covers. In the recompiled BSP 41142 triangles match the original's
texture coordinates within half a texel (41220 without curves); the
differences come from two nearly collapsed planks, whose vertices do not fix
the parameters. The 133 left as terrain: pieces with texture seams, pieces
that do not connect, and curves whose triangles q3map merged with other
surfaces. Curves with a tool material (nodraw surface flag, e.g. caulk on
dam) are written with projected texture coordinates; mp_foy has none, its
common/cliponeway curves are drawn. Curves of a drawn material without any
triangles (culled by the compiler, e.g. 4 on airfield) are left out: written,
they would be drawn.

2026-12-09, after the changes above (exact parameters, tessellation steps,
cut vertices only where the curve is straight, pieces of the other side left
to their curve, joining_shift, same_density): the 27 stock maps 7791 curves
fitted exactly (was 6063), 429 approximately (was 907), 873 left as terrain
(was 2123); no map has fewer exact fits. Brooklyn 678 exactly, 83
approximately, 4 terrain (was 404, 305, 56). The MP_FOY.MAP comparison
above was not repeated. Most approximate fits left (Brooklyn) miss by a few
thousandths at a few vertices where curves meet brushes and each other.


How brush texture alignment is recovered
----------------------------------------

The UO q3map projects brush textures like Quake 3: the base axes u, v are
picked by the face normal (first best of floor, ceiling, west, east, south,
north), rotated, divided by the scale, then s = (p.u' + shift x) / width and
t = (p.v' + shift y) / height, width and height being the image size (tested
with compiled test brushes). The compiler adds a whole number to s and t per
surface. Brush faces are drawn as triangles that keep s and t, so the
parameters can be solved (FaceTextureLookup in src/map.cpp):

- Image sizes come from the .pk3 files (src/texture_sizes.cpp): the shader's
  qer_editorimage if it has one, else the image named like the material, else
  the first stage's map. The DDS, TGA or JPEG header gives the size.
- The draw triangles on a face (same plane and material) are found, and the
  mapping covering most of the area is fitted to all their vertices (least
  squares, the whole number of each surface removed).
- Draw vertices are rounded to about 0.25 units, but s and t were computed at
  the exact positions. The rotation turns around the world origin, so far from
  it a tiny angle error moves the texture by many texels. The vertices are
  therefore snapped to the exact face corners / edges before fitting, and
  whole-degree rotations and scales in steps of 1/4096 are preferred when they
  reproduce the face within half a texel (the shift is fitted again for them).

Over all 16 multiplayer maps, 89 % of the drawn triangles match the original
texture coordinates within half a texel, 10 % within 4 texels (the rounding
of the positions limits the measurement), 1 % differ (worst: mp_hurtgen,
3.7 %). Before, about 70 % differed (mp_harbor: 72 %).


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

- Brush texture alignment is recovered only with game_path set (q3map divides
  by the image size, which only the .pk3 files have). Without it, faces get
  offset 0 0, rotation 0, scale 1 1. Faces that are never drawn (hidden, tool
  textures) have no triangles to recover from and also get the default.
  Terrain patches keep their exact texture coordinates and vertex colours.
- Brush model faces are fitted in model space, as Quake 3's q3map projects
  them (checked on pavlov's brush models: 87 % within half a texel, 0.3 %
  differ).
- Lighting (flare) works, see "Lighting with flare" below. Lump 32 (3 MB in
  every original, missing in the recompile) is still unexplained.
- Cell portals are off by default (map_portals = 0): the recompiled map then
  has a single cell, so the engine has no cells to cull with (it compiles and
  plays, but draws more than the original). With map_portals = 1 the portal
  brushes are rebuilt (see "How cell portals are rebuilt") and most maps get
  their cells back, but q3map aborts on mp_bocage, mp_dawnville, mp_neuville
  and trainstation ("bad portals" or "triangulation failed"), and on many
  maps some portals are dropped. A dropped portal is worse than none: that
  doorway cannot be seen through from either side. Use 1 only on maps that
  compile without "has the same cell on both sides" warnings; otherwise
  use 0. See "Fixing the remaining portal failures". Occluders and
  func_cullgroup entities are always written.
- flare warns "Couldn't derive lightmap <-> vertex equations for poly at
  (x, y, z)" for 251 polygons on mp_harbor. 217 of them (86 %) are
  common/blackish, a black filler texture where the lightmap cannot show.
  The rest are small pieces of sewerpipe_lead3 (14), rock@stonecore (12),
  brick walls (4) and broken window glass (4). They are not degenerate
  (median area 30 square units, 4 lightmap texels across); flare leaves
  their lightmaps unlit or wrong. The light compile still completes. Not
  checked whether the original compile warned about the same polygons.
- Only CoD1 / UO output (map_version 1) was tested. The CoD2+ output (mesh
  triangles, map_version 2-5) is unchanged in format and untested.
- Terrain is written as patchTerrainDef3 grids and strips, still 3-4 times
  as many patches as the original; the original source maps use larger grids.
- Curves (patchDef5) come back only where they collided in the original
  (only those are in the collision lump) and their draw triangles can be
  fitted exactly, about 60 % of them (see "How curves are rebuilt"). The
  others stay terrain patches, drawn the same but without the curve's LOD.
- Visual-only brushes (not colliding, e.g. 5257 stair risers in training) are
  not in the brush lump at all; they come back as terrain patches.
- Custom maps (tested with the local scripts test_custom_map.py and
  test_custom_maps_batch.py, not in the repository): of 3546 CoD1/UO MP
  maps, 2127 recompiled and 1419 failed in the first run. See "Recompiling
  custom maps" below.
- Maps with a dot in the name (map_v1.1.bsp) are written as the name up to
  the first dot (map_v1.map). q3map also reads the part after a dot as an
  extension: compile under a name without dots.


Recompiling custom maps
-----------------------

q3map merges coplanar same-shader terrain into polygons. It always does
this; no switch turns it off, -noopt included. The original compile's thin
fans and T-junction points make polygons it cannot triangulate. That shows
up in three ways, all the same bug:
- "triangulation failed!", with the problem polygon's points.
- A crash: an integer division by zero at 004254CC. q3map drops the bad
  points of a polygon until none are left. Its buffered output, the points
  included, is lost.
- A hang while "Loading map file". q3map is in the triangulation; the
  output just isn't flushed.

What fixes most of them is moving the terrain vertices at the problem
polygon about 0.5 units along the surface normal:
- in every patch that has them, so the terrain stays closed;
- by a different amount each (0.3 to 0.7), so the moved vertices aren't
  coplanar again;
- up to 3 times for a vertex.
When q3map doesn't say where (crash, hang, or no points), the script moves
the middle vertex of every terrain triangle thinner than 0.3 units, then 1,
then 2 units.

Converting the terrain to flat curves (patchDef5) does not help: q3map
merges those too. The repair is done by the test script after a failure,
not by the decompiler.

The decompiler fixes for custom maps (snap_terrain, weld_terrain,
caulk_hidden_faces, drop_sliver_faces, terrain_from_collision,
approximate_curves in settings.lua) are on by default. When a map still
fails, the test script decompiles it again with all of them off and
compiles that; the result then says "ONLY WITHOUT THE DECOMPILER FIXES".
seal_like_original (caulk brushes where the original was sealed without a
brush) stays on in that second run: without it those maps leak.

Two more repairs, for problem polygons the vertex lift cannot reach:
- Fan tips: the points are often in the middle of long edges, far from any
  vertex: thin fans of the original compile (one tip vertex, its far side
  split by the corners of the next surface; Big_House's railbed). For each
  terrain triangle within 0.5 units of a point, the vertex opposite its
  shortest edge (the tip) is lifted, which puts the fan in a plane of its
  own (fan_tips).
- Faces cut by thin brushes: a brush touching a face makes a hole in it; a
  long thin hole (the end of an 8 unit slab against the sky box in narvik,
  maaloy; a plank against a wall in Harbor_extra) gives q3map a thin merged
  polygon ("added N points for thin polygons" in the log). If the problem
  polygon lies on an axial plane, the faces on that plane of brushes at most
  16 units across (not sky brushes) are moved 0.25 units into their brush
  (repair_sky_contact). A tiny problem polygon (at most 1 unit: the corners
  of two rotated coplanar brushes a fraction of a unit apart, de_militia)
  gets the face of the smallest brush there moved, whatever its size. If the
  map then leaks (a moved brush sealed the map, as in maaloy), the last move
  is undone and that face is not moved again; a further leak undoes the move
  before it. Only leaks the moves caused count: if the map leaked before any
  move (nn_lfmjump was released leaking), the moves are kept. Each face is
  moved at most once (a face moved again and again only moves the problem
  polygon with it: nsz_harbor).
- Other brush faces: if no face was moved that way, the smallest brush with a
  face whose plane holds the problem points (any plane) gets that face moved
  0.25 units in (nudge_brush_face; nn_lfmjump's pipes of rotated brushes).
  When terrain repairs leave the same problem polygon twice, or find nothing
  to lift, these brush repairs are tried as well.
- Thin strips: if the points of a problem polygon on terrain lie within 1
  unit of one line, the terrain quads inside that band are removed
  (remove_thin_strip; such strips are hardly visible).
- Stuck terrain: when lifting leaves the same problem polygon twice, or
  there is no vertex left to lift there (each is lifted at most MAX_LIFTS
  times), the smallest terrain quad with a triangle holding all its points
  is removed (remove_problem_quad; normandy_farm: two edges of a fan a
  fraction of a degree apart, the polygon between them is a line). Its patch
  is written as single quads, so the rest stays as it was.
- Block grid: when the repairs reach nothing, the map is compiled again
  with q3map's 1024 unit block grid, as the originals were (carentan_mg's sky
  ceiling: without the grid q3map merges its pieces across the whole map).
- Flat curves: a problem polygon on a flat curve patch (overlapping
  coplanar curves: tankers_field's gable boards) gets that patch moved 0.5
  units to the side it faces (lift_flat_curve), once per patch.
- After 5 single lifts in one map, the middle vertex of every terrain
  triangle thinner than the lift height is lifted at once (whole map), so
  maps with many problem spots do not use up their 30 repairs one by one.

The test script also:
- accepts a failed vis when the original BSP has no vis data either (lump 28
  empty or one cluster: released leaking or not vised), since the map then
  behaves the same in game;
- compiles with q3map's 1024 unit block grid since 2026-12-09 (before:
  -blocksize 0, and again with the grid when vis stopped with "Leaf with too
  many portals / faces" or the triangulation failed). See "Use -blocksize 0"
  below;
- gives one q3map bsp attempt 6 minutes (--bsp-timeout). Real bsp steps
  take seconds (median 8 s, longest seen 311 s); a longer one is q3map hung
  in the triangulation bug, which is stopped, repaired and compiled again.
  After 3 hangs in one compile the map is given up ("q3map hung 3 times");
  --no-limits lifts both limits for tricky maps (the bsp step then gets
  --timeout, the vis limit). Before this, the bsp step had the 10 minute
  vis limit and no cap: 181 hung steps, about 30 hours, in the batch logs;
- compiles maps with dots in the name under a dot-free name;
- extracts archives that store a folder as a file ("maps" next to
  "maps/mp/x.bsp").

On a sample of 60 failed maps (40 "triangulation failed", 20 crashes), 34
now recompile: 7 of them without vis, like their originals, and all 34 with
lifted vertices.

Still failing, not addressed (counts from the first full run):
- Some triangulation failures still fail after the repairs (26 of the 60
  sampled). Most still give a problem polygon on terrain; the vertices
  there were already lifted, or no terrain vertex is within 8 units.
- "code bug: triangulation failed!" (131 in the first run, part of the
  triangulation total) comes from a later phase ("triangulating all
  windings"). Its points are often not on terrain (brush faces), so
  lifting does not reach them.
- Timeouts (124 at 10 minutes): 77 hung while loading, which is the
  triangulation hang. A timeout now triggers one whole-map lift. Of 3 tested
  by hand, 1 then compiled in 12 s, 1 crashed instead (the next passes
  handle that) and 1 (mp_eagles_nest) still ran past 20 minutes.
- "Leaf with too many portals" (188) and "Leaf with too many faces" (22) in
  vis, when the original had vis (about 70). Not investigated.
- "Degenerate triangle given to DeriveTextureVectors" (46). Fixed for the
  near-zero-wide brush faces (drop_sliver_faces); the 3 maps tested get past
  it. The "ref pos" q3map prints is not on any geometry, so other causes
  would give no location to repair.
- MAX_WINDINGS_PER_CELL (23): with cell portals off the map is one cell.
  It probably needs map_portals = 1 (see "Fixing the remaining portal
  failures").
- MAX_MAP_PATCHCOLLIDES (13) and MAX_MAP_DRAW_INDEXES (7): limits of the
  decompiled terrain, which had more, smaller patches than the original.
  The terrain from the patch collision lump fixes BeerRun and
  ASG_Last_man_standing. BHC-UOTraining still fails: its 595 curves are
  not fitted and come back as about 9600 terrain patches. Each curve's draw
  triangles are split into many small pieces, and only vertices on the
  curve's edges lie within 0.05 units of it, so the pieces cannot be joined
  (CurveSet in src/map.cpp). Not solved yet.
- "Lightmap allocation failed" (9): fails at sample size 32 too.
- Singletons: shader types world/sg, world/nonsolid and world/bswat missing
  from the UO tools; an entity key with a newline (River_2_sd, now fixed); ParseEntity
  EOF (tenchu); a page fault in q3map and one in vis.
- The Windows Code::Blocks project was not rebuilt. src/settings.cpp now
  includes <lua/lua.h>, or <lua.h> when that is missing; check the Lua include
  path. A Makefile for Linux builds to bin/bsp_decompiler.


To do (custom map failures, batch run of 2026-12-08)
---------------------------------------------------

State: of the 2138 files in maps/, 1752 recompile, 251 fail, 135 are skipped.
The failures are in custom_test/batch/failed.log (file, map, stage, reason,
folder); each folder under custom_test/batch/failed/ has the original pk3
contents (original/), the decompiled .map (<map>/decompile/data/) and the
q3map logs (<map>/bsp_16*.log, vis.log). Work on one map, fix the decompiler,
check that map and a few that pass (mp_harbor, bastogne, In_the_Trenches,
mp_uo_roomservice, mp_bastogne_b3), then rerun the batch with --retry-failed.

Future work (tabled 2026-12-10): on 38 maps that fail our full batch,
thegoog's cod1bsp (github.com/thegoog1337/codradiant-fix) recompiled 12 and
ours 6, with the same q3map steps and without our decompiler-side retries.
Ours failed more on triangulation (9 vs 2) and on MAX_WINDINGS_PER_CELL /
MAX_MAP_DRAW_INDEXES (11 vs 4); cod1bsp writes about 23 % fewer brushes.
Study how it builds brushes (start with mp_kkf, which only it passes) and
bring the idea, not its GPL code, into our decompiler.

Future work (later, not for 1.0): a repair tool for mappers. The repairs
that need q3map's report of where it fails (terrain lifts, brush face moves,
strip and quad removal; see "Repairs moved from the test script into the
decompiler") only run in test_custom_map.py, on Linux with wine and its
folder layout. A small standalone tool (Windows native) could run the
mapper's own q3map on a decompiled .map, read its log and patch the .map
the same way, until it compiles.

Open decompiler bugs (2026-12-11; with the stock compile, no script repairs):
- island_assault_raw: approximate curves of a rail about 8 units across
  (x -4033, y 1301-1473, z 139-148; curves 30, 31, 35, 37) where q3map fails
  to triangulate (-4027 1305-1470 143). The same family as La_Breche_v1.1's
  ladder rails (2 units, now thin rods, compiled), but too thick for that
  rule. Compiles with approximate_curves = 0.
- de_piranesi: compiles only with drop_sliver_faces = 0, but none of the 46
  dropped faces is near the failure: a sky face at z 2241.5 (x -2959 to
  3191) that q3map merges through one shared corner (2773.75 1027.75 is in
  the polygon twice). Chaotic (a change elsewhere moves q3map's splits), not
  a bug of the fix; the merged sky polygon is the thing to look at.
- Lightmap space: in the stock baseline 48 maps ran out of lightmaps
  (MAX_MAP_LIGHTING, at most 21; "Lightmap allocation failed") whose
  originals used as few as 4. The recompiled map needs far more lightmap
  space than the original. face_sample_sizes fixes those lit coarser than
  16; for the rest find what else gets lightmaps (surfaces the original did
  not light, larger faces than the original's, patches) before advising
  -samplesize 32.
- NN_LFMjump (plane recovery of angled window faces), fortyville_ru (long
  terrain fans), mp_maaloy_final (a floor polygon running back over itself),
  germandock (hang or slow), the La_Breche poles' original handling, and
  removing shared_plane_points: see item 6 and 7 below.

1. vis: "Leaf with too many portals" (60) and "Leaf with too many faces" (8)
   FIXED in the test script (not the decompiler). Cause, on Algiers_Final_v2:
   the map's ground is terrain, which does not seal for the BSP; the walls
   end at z -257 and the sky brush is at -282, so the space under the
   terrain is one leaf the size of the whole map. Its top borders every leaf
   above it: 133 portals, over vis's limit of 128 (the .prt file lists the
   portals per cluster). The original has no such leaf: it was compiled with
   q3map's 1024 unit block grid, which cuts the world into columns first
   (its tree starts with x 0, x 1024, y 0, x 2048, ...); we compile with
   -blocksize 0 (see "Use -blocksize 0" below). The script now compiles
   again with the grid when vis stops this way. Tested on Algiers_Final_v2,
   Wrong_Turn (faces), colombia, catacomb, insanity, mp_maze,
   mp_uo_telemark, z_cogs_of_war: all 8 compile. The rest need a
   --retry-failed run.

2. Leaks: "******* leaked *******" in the bsp log, then vis fails with
   "LoadPortals: couldn't read ....prt" (no portal file is written for a
   leaking map) (12).
   Maps: Levante, Levante_2, WIA_Vehicles, bleicherode_beta, brawl_ctf,
   REV_Infiltration_UO, mp_javhouse1.0, rev_infiltrateb4, vaddhe_b,
   mp_wreckb1, Infiltration, mp_Biggerbrecourt. They leaked in earlier runs
   too (not caused by the latest fixes).
   FIXED (2026-12-09) for all 11 of the batch's LoadPortals maps (WIA_Vehicles
   not retested). Three causes, found by following the .lin leak line and
   looking each point up in the original's BSP tree (cluster -1 = solid or
   outside):
   a. q3map takes a brush's contents from its FIRST side. The original's first
      side has the brush's own material (usually caulk); when the decompiler
      dropped it as a redundant bound, another side came first, e.g.
      common/nodraw, whose UO shader is "surfaceparm trans": the brush became
      translucent and stopped sealing. Each brush now starts with a side of
      its own material, or else (structural brushes) a caulk side
      (src/map.cpp, before the side loop of map_brushes). Fixed vaddhe_b,
      REV_Infiltration_UO, rev_infiltrateb4, Infiltration.
   b. This q3map never seals with terrain (tested on a box whose floor is a
      patchTerrainDef3: leaks with contents 0, 1 or 4; a brush floor seals),
      but the original compiles of some maps did: bleicherode_beta's ground
      is one 8000 x 5000 terrain quad with no brush below. mp_wreckb1 has
      an 8 unit gap in its floor brushes covered only by a drawn face. The
      decompiler now loads the BSP tree (lumps 20 and 21, BSP/src/bsp.cpp)
      and writes a caulk prism behind each world triangle that has open space
      in front and, in the original tree, solid or outside space behind with
      no brush in it (write_sealing_brushes; setting seal_like_original).
      The triangle, moved 0.25 units off the surface (less than the 1 unit
      beams some maps are walled with) and kept 0.5 units inside its edges
      (a corner moved off a slanted face reaches past the brush behind it),
      less the brushes there, is tested piece by piece (a gap can be a few
      units wide). Only space that reaches past the world's bounds along an
      axis counts: pockets the original filled because no entity reached
      them (inside pipes, under terrain mounds) get no brush. Each prism is
      grown 1 unit past the triangle's edges, so neighbouring prisms overlap
      (mp_wreckb1 leaked through the 0.6 unit tip of a triangle between two
      sealed ones). Over 1024 pieces a triangle is given up (mp_chateau and
      mp_rocket ran out of memory before that limit).
      bleicherode_beta 2 brushes, mp_wreckb1 3, vaddhe_b 9. All 27 stock MP
      maps (CoD1 and UO): 0, so their output does not change.
   c. Entities in the original's solid or outside space: the mapper added
      them to the BSP after compiling (Levante's satchel charge is 900 units
      outside the world; brawl_ctf has two spawns in the void under the
      map). The test script now moves such point entities out of the .map
      before q3map (strip_stray_entities, <map>.strays next to it, only when
      the original has vis) and writes them into the compiled bsp's entity
      lump afterwards (insert_entities). Fixed Levante, Levante_2,
      mp_Biggerbrecourt, brawl_ctf. mp_javhouse1.0 compiles after a and b.
   Regression maps (bastogne, In_the_Trenches, mp_uo_roomservice,
   mp_bastogne_b3) still compile; stock mp_harbor with its sealing brushes
   compiles and vises.
   If the original has no vis (lump 28 empty or 1 cluster), the script should
   also accept these as "no vis, like the original": check whether it does
   when the failure is LoadPortals rather than a vis error.
   d. FIXED (2026-12-09), the two new leaks of the batch run of 2026-12-09:
      - Storage_Facility: the sealing brushes of the two triangles of one
        quad, each grown 1 unit past their common diagonal, overlap in a thin
        strip; q3map drops the tiny brush fragments at its ends (it discards
        fragments of almost no volume when it splits brushes) and leaked
        through the wall there. Two triangles of a soup that share an edge
        in one plane and make a convex quad now get one prism
        (join_triangles, write_sealing_brushes). 3 sealing brushes instead
        of 5. A box over each pair compiled as well; removing one of each
        pair did too.
      - mp_desert_stormc2: no entities at all in the .map, so q3map had
        nothing to flood from ("leaked" with no .lin file). Its entity lump
        ends lines with a bare "\r"; Lump<Entity>::read (BSP/src/bsp.cpp)
        split only on "\n". Now "\r", "\n" and "\r\n" end a line. Every
        build back to 2026-12-08 leaked on it.
      Sealing maps (vaddhe_b, bleicherode_beta, mp_wreckb1, Levante) still
      compile; the 27 stock maps still get no sealing brushes.
   e. drop_sliver_faces dropped sides in order, and the axial sides come
      first: a bevel touching the brush only along an edge was left out (no
      area) before a later sliver side was dropped, and the growth check
      still counted the bevel as bounding the brush. mp_desert_stormc2's
      door strip (brush 499, a 0.19 unit thick prism) was written open and
      q3map printed 106 "node with unbounded volume" warnings. Slivers are
      now all dropped first, then the faces computed from what is left.

4. Small ones
   a. FIXED (2026-12-09). mp_st_come_dumont: two key/value pairs joined on
      one line of the entity lump: "origin" "-1076 -2320 -76"angles" "0 90 0".
      Lump<Entity>::read (BSP/src/bsp.cpp) now splits a line with 7 quotes
      whose 4th is followed directly by a key into both pairs, as the game
      reads it. mp_uo_warehouse: keys of only spaces ("                     "
      "   "); q3map strips them to "" "" in the BSP and vis stops with
      "ParseEntity: EOF without closing brace". Such keys are now skipped (the
      game ignores them). Both maps compile.
   b. MAX_MAP_PATCHCOLLIDES (6): BHC-UOTraining, island_assault_raw,
      mp_haugesund_docks, trenchville, trenchville_beta2,
      research_facility_ru. MAX_MAP_DRAW_INDEXES (4): feupsy,
      mp_uo_vitebsk_final, rakekniven_cemetery_beta3, temples.
      BHC-UOTraining: its 595 curves are not fitted ("595 left as terrain"
      in the decompile log) and become about 9600 terrain patches. Debugged
      in CurveSet::build (src/map.cpp): each curve's draw triangles are split
      into many components of 1-6 triangles, and only vertices on the curve's
      edges (u = 0 or v = 0) lie within EPS (0.05) of the collision curve;
      interior vertices do not, so pieces have few samples, fits() fails and
      the texture shift between pieces cannot be found. Find out why the
      interior draw vertices are off the curve (another tessellation, LOD,
      rounding?) before changing EPS. Tried and reverted (no effect): splitting
      components to the curve's bounds; shifting unconnected pieces to the
      fit so far. Check the other maps' decompile logs for "left as terrain"
      first; the ones without unfitted curves need another cause (terrain
      not covered by the collision grids: non-colliding terrain, single
      triangles).
   c. Missing shader types in the UO tools: world/nonsolid (mp_market),
      world/bswat (swat_deathtrap). q3map reads types only from
      uo/shadertypes/world/ on disk, never from the pk3. FIXED for maps that
      ship the type: the test script (install_shadertypes) installs every
      .stype in the pk3's shadertypes folder (any category: mp_market has
      model/nonsolid.stype) that the tools lack as world/<name>.stype, in the
      job's own shadertypes folder; stock types are never replaced. mp_market
      compiles. Someone compiling a decompiled map by hand must copy those
      files into their own uo/shadertypes/world. swat_deathtrap: not checked
      whether its pk3 has bswat.

5. "triangulation failed!" on curves left as terrain (work in progress)
   Of the 69 maps failing with problem points, 42 fail on a patch surface
   (distance from the points to the patch triangles, not to the vertices:
   the points are often in the middle of long edges, so the script's lift
   repair, which moves vertices within 1 unit, cannot reach them). In 22 of
   29 checked, the patch is a curve left as terrain. Fixed so far (curve
   fitting: brush cut vertices, prediction of unconnected pieces,
   approximate_curves with conflicting pieces left out): 18 of the 42 now
   get past the triangulation in the bsp step without the script's repairs.
   13 compile: Les_Ouillers, Dawnville-StationN, grasovka, mp_baupte_n1,
   mp_methlab, mp_uo_Ghost_Park, mp_uo_mine216, mp_zonnendorf,
   peds_parkour, ubp_headquarters_1944, ubp_hq_sd, viaduct, z_dcoy_office.
   River_2_sd, River_3_sd, User-Vitebsk reach MAX_MAP_LIGHTING, the marsh
   maps MAX_WINDINGS_PER_CELL; the script retries both. Left to do:
   - druckkammernfinal: curve 550, metal@blackbeam1b, a bent 9x11 beam
     about 3 units thick (-313 -1469 164 to -196 -1466 267). Almost none of
     its draw pieces lie within 1 unit of the collision curve, so it is not
     fitted at all. Compare the drawn beam with the collision control points
     (another drawn curve? a different subdivision?).
   - mp_deadly_arena: "code bug" on brick@damaged_winterp2 terrain, not a
     curve: a strip at y 121.75, z 61.25-61.5, x 1487-1536 (0.25 high).
     Probably terrain rounded next to a brush edge (snap_to_brush_corners
     only moves vertices onto brush corners, not onto edges).
   - Diagnose the other reasons per map: counters for "component larger
     than the curve's bounds", "vertex not on the curve", "piece fit fails",
     "range check" (added and removed again during debugging; the counts
     are quick to add back in CurveSet::build).
   - The rest of the 42 (7 with points not in any curve: bas_farm_b2,
     mp_baupte_d1/n1, modern_shit_sd, mp_laboratories, mp_ouistreham_beta,
     z_mp_thunderville_v2_r), and the 23 failing near a patch.
   Test: scratch one_bsp.sh-style loop (decompile + one q3map bsp run per map,
   about 10-60 s each).

6. "triangulation failed!": state after the repairs of 2026-12-08 (71 maps)
   Of the 71 maps that failed only on the triangulation, 59 compile with the
   test script (33 before: the T-junction sliver fix in the decompiler and the
   repairs above). 5 of them compiled only without the decompiler fixes
   (see "Maps that compile only without the decompiler fixes" below for the
   state of 2026-12-09). Some pay with visible
   changes: mp_normandy_b1 needed the whole-map lift of every triangle
   thinner than 1 unit (about 9300 vertices lifted 0.5 units). Still failing:
   - Woodyville: a hub vertex at (-80 170 4) with 22 thin grass triangles
     around it; the problem polygon (a line at x -76, y 169.6-169.7) lies
     between two of its edges about 1 degree apart. Lifting moves the whole
     fan; removing quads does not reach it; the block grid gives the same.
   - nsz_harbor, rnr_subpen: "code bug" after the repairs (nsz_harbor: a large
     brush top face at z 5.75 with a thin wedge; rnr_subpen: a seam at y
     -720.5 to -721.75, z about -901, along x). Not analysed further.
   - mp_pierrambo_hotel: "Degenerate triangle given to DeriveTextureVectors"
     with ref pos (-261 494 -4): a corner of brush 2228, one of several
     overlapping 1 unit thick foliage bush-wall brushes (masked foliage, very
     long thin faces). Not a triangulation failure; no repair yet.
   - mp_MSIA_ru: MAX_MAP_DRAW_INDEXES (the decompiled terrain has more, smaller
     patches than the original; see to do item 4).
   - mp_uo_marsh, mp_uo_marsh_v1_1, mp_uo_marsh_v1_1AWE: MAX_WINDINGS_PER_CELL
     (with portals off the map is one cell; probably needs map_portals = 1).
   - germandock compiles only through 5 brush face moves; its first problem
     is a wall face cut by the BSP along the (extended) sloped planes of rock
     brushes 1210-1222, whose planes differ by 0.05 units (as in the original).
   Repairs still cost q3map runs: 30 per compile at most, then the block grid
   (another 30) and the compile without the decompiler fixes, so a hopeless
   map takes up to 3 x 30 bsp runs.

6a. Idea, to look at later: rebuild all terrain as clean grids (2026-12-09)
   Decompiled terrain is the original compile's draw triangles: vertices
   rounded to about 0.25 units, fans and T-junctions where q3map split the
   grids. Most workarounds exist for that: snap_terrain, weld_terrain, the
   T-junction and sliver rules in the decompiler, and most of the test
   script's triangulation repairs (lifting vertices, removing sliver
   patches, strips and quads), probably most of the bsp hangs, and part of
   MAX_MAP_DRAW_INDEXES / MAX_WINDINGS_PER_CELL (rounded vertices keep q3map
   from merging coplanar triangles). terrain_from_collision already writes
   the original grids exactly, but only for colliding terrain (dminus1_b4:
   about 10000 of 37000 terrain triangles). For the rest, fit grids to the
   draw triangles: the original vertices lie on a regular grid, so the
   rounding can be undone by fitting the grid instead of moving single
   vertices. A larger project than the curve fitting (item 5), which comes
   first.

7a. Maps that compile only without the decompiler fixes (2026-12-09)
   19 maps in the batch run of 2026-12-09 passed only through the script's
   retry with all fixes off ("ONLY WITHOUT THE DECOMPILER FIXES" in
   passed.log; of the earlier 5, only mp_maaloy_final is still among them).
   Each was compiled (bsp step) with the fixes on, then with one fix off at a time:
   - MAX_WINDINGS_PER_CELL (6): Brooklyn, mp_uo_marsh, mp_uo_marsh_v1_1,
     mp_uo_marsh_v1_1AWE, mp_16_omladinska, mp_Plaszow. terrain_from_collision
     pushes Brooklyn over the limit, but the cause is the map being one cell
     with portals off: with map_portals = 1 Brooklyn compiles and the marsh
     maps get past it (to a triangulation failure). mp_16_omladinska (20
     cells, no portals in the original) and mp_Plaszow (4 cells) stay over:
     the decompiled terrain and curves give more windings than the original.
   - approximate_curves: mp_p4trOl, winterambush_ru, Bahnhof (also passes
     with caulk_hidden_faces off). FIXED by the curve fitting changes (see
     "How curves are rebuilt"): all three compile with the fixes on.
     mp_p4trOl and winterambush_ru (the same map) crashed q3map writing the
     BSP with two approximate curves together: a railing whose s ran from
     -79 to 193 around a ring 1 unit across (pieces joined with wrong
     shifts), now refused by same_density.
   - terrain_from_collision: mp_porto_b1, FIXED: a collision grid whose
     cell gives a triangle that is a line (a gable wall with a vertex in the
     middle of its base); the original compile left it out of the draw
     surfaces and the collision, this q3map stops on it ("Degenerate
     triangle"). Such grids (a cell with a triangle thinner than
     DEGENERATE_GRID_TRIANGLE for either diagonal) are written as draw
     triangles instead (degenerate_cell, src/map.cpp); 41 of 755 in
     mp_porto_b1. dminus1_b4 then compiles without its 2 terrain lifts.
     debrecen_d: MAX_MAP_DRAW_INDEXES; the original has 514614 indexes, 2 %
     under the limit, and the full grids are larger than the original's
     simplified draw surfaces. Not a fix bug.
   - V2: passes only with several fixes off (not narrowed down).
   - mp_Camelot, fortyville_ru, mp_maaloy_final: fail the bsp step with the
     fixes off too; there the script's triangulation repairs succeeded, with
     the fixes on they did not. NN_LFMjump leaks either way.
   - Tank_Assualt_lmbo, cs_bridge (hang), La_Breche_v1.1: not checked.
   Rechecked 2026-12-09 with the curve changes (exact parameters,
   tessellation steps, joining_shift, same_density, folded); full test:
   - now compile with the fixes on: mp_Camelot, V2 (an approximate curve,
     see folded), Tank_Assualt_lmbo, cs_bridge, mp_16_omladinska (past
     MAX_WINDINGS; no vis, like their originals), Bahnhof again.
   - still only without the fixes:
     - La_Breche_v1.1: approximate_curves. Two poles 2 units across
       (-1832 2022/2048 477, industrial/metal@railside), fitted sanely, but
       q3map fails to triangulate the pole cut by brushes at z 490 and 506
       (its rounded vertices nearly in a line); as terrain it compiles.
       TO LOOK AT LATER: how the original compile handled these poles (its
       draw triangles of them, whether they are cut at z 490 / 506 there).
       2026-12-11: compiles with the fixes on: curves this thin are no
       longer fitted approximately (thin_rod), they stay terrain.
     - fortyville_ru: no single fix; the failing face is terrain written as
       long fans from one vertex (5263.25 -4760 217) to points 300+ units
       away. The clean terrain grids (6a) may fix it.
     - mp_maaloy_final: no single fix; q3map merges a large floor face at
       z = -1216 into a polygon that runs back over itself. Not looked at.
     - debrecen_d: MAX_MAP_DRAW_INDEXES (see above). 2026-12-11: compiles
       with the fixes on (dense grids are written as draw triangles).
   - NN_LFMjump: fails either way (with the fixes, q3map times out after the
     script's repairs); its first failure is a 0.1 unit sliver between two
     angled window faces whose recovered planes meet at slightly different
     points (-3099.3813 -4419.5712 / -3099.3794 -4419.5725).
   - MAX_WINDINGS_PER_CELL (bsp step): mp_Plaszow, mp_uo_marsh,
     mp_uo_marsh_v1_1, mp_uo_marsh_v1_1AWE; not rerun with the full test.
   TO LOOK AT LATER (2026-12-09, after the second round of curve changes:
   tessellation_steps, cut vertices on straight edges, contained):
   - Bahnhof: compiled with the fixes on after the first round of curve
     changes, then only without them; compiles with the fixes on again since
     folded (cause not confirmed, probably a folded approximate curve).
   - germandock: still in the bsp step after more than 4 minutes when the
     regression run was stopped; it compiled in earlier runs. Run it alone
     to see whether it hangs or is only slow.
   - tankers_field, de_militia, vaddhe_b: not run with the current build.

7. Possible problems in two decompiler rules (to check, not seen yet)
   - Shared plane points: now reused only by faces they lie on (see
     "q3map derives a face's texture vectors" above), which also limits
     the far-away case below. The old note:
     (plane_points, shared_plane_points in src/map.cpp):
     the points cached for a sloped plane were checked (if snapped to
     integers) only against the first brush's face corners. Every later brush
     on that plane reuses them unchecked. A tilt too small to move the first
     face's corners by 0.01 grows with distance: a brush 2000 units away on
     the same plane (germandock's rock brushes 1211-1222 share the points of
     brush 1211) could be off by a unit or more, giving a tilted face, a
     sliver or a gap. Fix: when reusing cached points, check the current
     winding's corners are within 0.01 of the cached plane and compute the
     brush's own points if not; or cache only unsnapped (exact) points. Then
     compare drawn area and the triangulation failures before and after.
   - T-junction rule (TJunctionRemover::collapse): a collapse that would make
     a triangle thinner than SLIVER_HEIGHT is refused, so some vertices stay.
     No visual change, but more terrain triangles and patches; maps near
     MAX_MAP_DRAW_INDEXES / MAX_MAP_PATCHCOLLIDES could cross the limit
     (mp_MSIA_ru stops at MAX_MAP_DRAW_INDEXES; not known if this rule is the
     cause). Check: count terrain triangles / patches with and without the
     rule on a few maps, and decompile mp_MSIA_ru with the rule off.


Turning things on/off
---------------------

What switching a fix, a repair or a q3map setting on or off did, measured
(newest first). "No repairs" = bsp + vis -fast of the decompiled map alone
(scratchpad chk.sh); "batch" = test_custom_maps_batch.py over all 2138 files
(135 skipped, they hold no CoD1 map).

Batch runs:

  run (finished)       decompiler   q3map bsp                passed failed
  2026-12-09 18:16     b85729b      -blocksize 0, grid retry  1965    37
  2026-12-10 05:35     5fb63d7      grid always               1943    60
  2026-12-10 14:23     b41dbbe      -blocksize 0, grid retry  1965    38
  (the last in custom_test/batch_b41dbbe_noblock, with --grid-retry and
  --decompiler; between b85729b and 5fb63d7: the curve rebuild, the fold
  check, exact plane points, grid always on)

q3map's 1024 unit block grid (af94d19, 2026-12-09: on always):
- Cost most of the drop to 1943. Against that run, the 14:23 run (blocksize
  0 first, the grid as a retry) compiles 27 more maps, all with -blocksize
  0 directly: paddyville, mp_uo_tuchola_b2, mp_narva_ru, Old_City,
  La_Breche_v1.1, mp_uo_smolensk (+ 1.1, smolensk_beta2), rhine_russian,
  rhine_sd, csm_showdown, Druckkammernfinal, mp_uo_badburlyburg (the last
  three had timed out), ... 103 maps passed only with the grid retry.
- It lost 5: mp_kkf, mp_uo_fortyville_night, research_facility_ru tried
  the grid too and still failed (they compile with the newer decompiler);
  mp_uo_ardennes1944_beta2 and mp_uo_janguru_fukuzei end in
  MAX_WINDINGS_PER_CELL with -blocksize 0, which does not retry the grid,
  and compiled with the grid.
- Since 2026-12-10 the default again: -blocksize 0 first, the grid as a
  retry after "triangulation failed", MAX_WINDINGS_PER_CELL (new) or a vis
  leaf with too many portals or faces (--always-grid for the grid only).

Exact plane points (plane_exact_point, 2026-12-09/10):
- Everywhere (da92ac0): fixes NN_LFMjump's first pane. Old_City fails with
  the grid: bisected to one line, a point of a sloped wall moved 0.0027
  off x = 1704, so two sloped walls through that point crossed beside the
  x = 1704 wall (a sliver). paddyville, mp_uo_tuchola_b2, mp_narva_ru fail
  with and without (no repairs, grid), so not caused by it.
- Limited (tried): whole-number coordinates never move, and only
  sloped planes whose point triangle is lower than 16 units
  get exact points. No repairs: Old_City,
  russian_dojo, mp_stachanov, La_Breche_ru compile; mp_pierrambo_hotel
  and Les_Ouillers (sliver faces kept) fail, though they compiled with
  exact points everywhere. Bisecting mp_pierrambo_hotel finds no single
  line: q3map's triangulation bug reacts to many small point changes
  together, so point schemes have to be compared over many maps.
- Now a setting and a retry (2026-12-10): exact_plane_points = 0 in
  settings.lua writes the corners with 4 decimals as before (Old_City's
  .map is then the same as the old build's, line for line); 1 places the
  points of sloped planes exactly (whole-number coordinates kept, all
  sloped planes). test_custom_map.py decompiles with 0, and when bsp fails
  with the triangulation bug (triangulation failed, a problem face, a
  degenerate triangle, a hang) decompiles again with 1 and compiles again,
  before the retry without the decompiler fixes. The result line then says
  "with exact plane points".

Decimals of plane points (2026-12-10): 4 (format_number), 5, or the
nearest 32-bit float in the fewest decimals (what q3map reads), our
decompiler on 20 maps (15 that needed q3map repairs, 5 that failed; the
same q3map pipeline, no decompiler retries): 16 pass with each, the same
16; repair rounds 160 / 150 / 163, the same on 17 maps (enigma's_return
13 -> 5 with more decimals, mp_pierrambo_hotel 4 -> 16 with floats). No
gain: the repairs come from the rounded terrain vertices, not from the
plane points. 4 decimals stay. (thegoog's cod1bsp writes 5.)

Shared plane points (shared_plane_points), with exact points everywhere,
no repairs: russian_dojo, mp_stachanov, mp_pierrambo_hotel, dminus1_b4,
mp_african_slaughter_v1 compile without them; gg_harbor_extra (terrain)
and hq_dunkirk (vis) fail the same with and without. Likely not needed any
more: TO DO, remove (after a wider check).

drop_sliver_faces off, with exact points everywhere, no repairs:
La_Breche_ru and Les_Ouillers compile, Alpenrod_2_UO gets to the lightmaps
(samplesize 32 then). dminus1_b4 still fails: its face is 0.02 units wide,
degenerate for q3map at any precision. Stays on, for truly thin faces.

The brush face repairs of the test script (moving faces off the faces they
cut, nudging faces into their brush) off, no repairs: all 7 maps that used
them fail (bas_farm_b2/b3, de_militia, mp_maaloy_final,
REV_SaintPeterburgSeaport, mp_ouistreham_beta, tankers_field). Their
problem faces lie on axial planes with quarter-unit coordinates: rounded
draw vertices (terrain, meshes) meeting brushes, not plane points. Needed.

Cell portals: a backup only (map_portals = 0, portals after
MAX_WINDINGS_PER_CELL) in all three batch runs.

Repairs moved from the test script into the decompiler (2026-12-10/11)
----------------------------------------------------------------------

Goal: a .map that compiles as a mapper compiles it (Radiant, stock q3map:
the block grid, -samplesize 16, once, no repairs). test_custom_map.py
--stock measures that (test_custom_maps_batch.py --stock for a batch). The
stock baseline before these changes: about 86 % (the script with all its
repairs and retries: 1965 of 2003, 98 %). Each fix has its own setting
(settings.lua), so a map that fails can be tried with one off at a time.

Moved, kept:
- comment_stray_entities: point entities outside the original's sealed
  space (cluster -1, no brush there; only originals with vis) are written as
  comments with a warning. They were added to the BSP after it was
  compiled; q3map would find the map leaking from them and skip vis. Same
  counts as the script's check on mark (7), brawl_ctf (2), Bitch (1). The
  BSP library reads the CoD1 visibility lump (28) for it. The script copies
  the commented blocks into its compiled BSP, so its test pk3s keep them.
- terrain_from_collision, dense grids: the original compile drew flat
  terrain with a few triangles; its collision grids put them all back.
  Brooklyn: 288 grids gave 44573 quads for 2762 drawn triangles (MAX_
  WINDINGS_PER_CELL); debrecen_d's original is 98 % of MAX_MAP_DRAW_INDEXES.
  When the original's triangles plus those the grids add are over a budget
  (100000 with map_portals = 0, else 90 % of MAX_MAP_DRAW_INDEXES), the
  grids adding the most are written as their draw triangles until the map
  is within it. Both compile.
  2026-12-11: first version fell back every grid 8 times finer than its
  draw triangles (2.5 near the limit), on every map. That broke 9 maps of
  the stock batch (germanwood, oasis_sd, Beaumont_day, Univermag,
  candyshop_beta, mark, mp_container_run, mp_utahbeach_v1,
  mto_kansas_jeeps): the draw triangles are the original's thin fans, and
  q3map failed to triangulate them (germanwood, oasis_sd: inside them).
  With the budget all 9 compile again; small maps keep their grids. Five
  maps that had compiled only with the old fallback fail again
  (mp_Mountains, ^1=^2SNOWY^1=, mp_vierville_ba, scc_treatment/_ru).
- drop_sliver_patches: terrain patches whose triangles are all thinner than
  0.3 units, split along either diagonal, are not written.
- drop_thin_strips: flat terrain patches whose triangles are all thinner
  than 1 unit are not written (the script removed these at problem
  polygons: tankers_field's fascia).
  2026-12-11: in the stock batch it is needed by 15 of the gained maps
  (Fort_War, Les_Ouillers, NEV_FirstOneV2, Outlaw_Bridge, TEXs_Battlefield,
  fenneksfinal, mp_amfreville_pure/_ru, mp_chateau_sd, mp_nazibunker,
  mp_uo_hogwarts, mp_vierville_ba, outlaws_sfrance, scc_treatment/_ru) and
  breaks 10 (FU_TalibanHunter, St_Eugene, ZZZ103rdVille, da_land_gkm,
  dieville, omaha-wat, xp_standoff_am/br/ru, zzzDrunksville). Kept: the
  failures are chaotic (xp_standoff_am fails 250 units from any dropped
  strip).
- lift_flat_curves: a flat curve overlapping a coplanar flat curve is moved
  0.5 units to its front.
- face_sample_sizes: the original's lightmap sample size is written on
  brush faces and patches it lit at 24 units per texel or coarser (the face
  line's last number; was patches only, relative to the map's size).
  Alpenrod_2_UO (lit at 32) and River_2_sd now compile with -samplesize 16.
  DSE_cold_moments, Geuner_Dorf_vs_Dawnville and Remagen were lit at 16 and
  still run out of lightmap space: those need -samplesize 32. The
  decompiler prints the original's sample size.
- separate_touching_faces: a narrow face (at most 16 across) of a brush
  pressed against a sky face is moved 0.25 into its brush. The sky does
  not always seal behind the gap: an outer wall's end against a sky wall
  has the void beside it, and 14 maps leaked with the first version
  (108_manoir, Streetswar, CT_Aztec, Hamlet_ctf, ...; vis: "LoadPortals:
  couldn't read"). A face is moved only if the original's tree has no void
  (cluster -1 without a brush) along any edge of its gap, probed every 8
  units half a unit out; those four compile now.
  2026-12-11: OFF BY DEFAULT (separate_touching_faces = 0). In the stock
  batch it fixed 3 maps (mp_maaloy_final, narvik, narvik_ru) and broke 6
  (MP_UO_France_1944, Riviera-Sands, mp_normandy, mp_pierrambo_hotel,
  peds_parkour, wolf_creek; all triangulation, compile with it off).
  Switch it on for maps like narvik. test_custom_map.py (not --stock)
  retries a map with it on after a bsp failure, after the exact plane
  points retry: mp_maaloy_final compiles that way (narvik already through
  the script's own face moves).
- approximate_curves, thin rods: curves at most 2.5 units across in two
  directions are not fitted approximately (they stay terrain), like V2's
  poles before. La_Breche_v1.1's ladder rails (2 units, the rungs meeting
  them) failed to triangulate; it compiles now.
- Large maps (over 95000 drawn triangles) with map_portals = 0 get a hint:
  MAX_WINDINGS_PER_CELL was seen from 97000 on, but maps up to 168000
  compile without portals, so portals are not switched on by size.
- Two more hints: an original without vis (released leaking or not vised:
  a leak or vis failure of the recompile is then like the original), and
  an original using 19 or more of q3map's 21 lightmaps (-samplesize 32 if
  q3map runs out). The BSP library reads the CoD1 lightmap lump (1) for it.

Tried, removed (they need q3map's report of where it fails):
- Lifting the middle vertex of every terrain triangle thinner than 1 (or
  0.5) unit by about 0.5, map-wide: on 15 maps the script had to lift, 0
  compiled stock with it (0 without); 15 that compile stock: no change. It
  fixed Algiers_Final_v2 and city_assault_f and broke Brooklyn and
  debrecen_d (lifted vertices are no longer coplanar, q3map cannot simplify
  them: more draw indexes; Brooklyn failed on a long sloped strip). q3map
  snaps draw vertices to 0.25 units, so lifts that small partly snap back.
- Moving a face 0.25 into its brush where its corners miss those of a
  coplanar face of another brush by 0.01 to 0.5 units: 64 to 906 faces per
  map, none of the 3 target maps fixed, bastogne broken.
The script keeps both repairs at the polygons q3map reports.

Still in the script only: the repairs at reported polygons (terrain lifts,
brush face moves, strip and quad removal), exact plane points (no way to
tell which form a map needs), and the compile switches (-blocksize 0 first,
-samplesize 32, vis kept off like the original, map_portals = 1).


How cell portals are rebuilt
----------------------------

CoD1 splits the world into cells with portal brushes: a thin brush with one
common/portal face on the portal plane and common/portalnodraw on the other
sides (MP_FOY.MAP has 326). The compiler removes the brushes but keeps the
portal polygons, clipped by the structural brushes (lump 18 portals: plane,
cell it leads to, first vertex and vertex count in lump 11; each portal is
stored once from each side; lump 17 cells point into lump 18). With
map_portals = 1 in settings.lua (default 0) each polygon becomes an 8 unit
thick portal brush again (write_portal_brushes in src/map.cpp):

- Portals of the same plane that overlap (the original mp_bocage has some)
  are cut against each other; q3map aborts on overlapping portal brushes.
- Where two portals meet at an angle and both bodies lean into each other,
  the shared side is mitred.
- A polygon stops exactly at the wall face. Where the wall has a pocket
  there (mp_harbor: the 4 unit slot between a window pane and the wall,
  which a structural brush missing from the BSP's brush lump closed), the
  cell leaks past the portal. So an edge that lies against a wall is moved
  into it, up to 16 units, until it is inside structural brushes (or another
  portal's body) along its whole length, corners included. Edges in open
  space stay where they are.
- Each edge is moved on its own, so where two moved edges meet the brush
  corner can end up past the end of both walls (hurtgen bunker doors: the
  side moved into the door frame, the top into the ceiling, and the corner
  sat in the gap above the ceiling). q3map then finds the same cell on both
  sides and ignores the portal, and the door cannot be seen through. After
  fitting, the corners are checked; at a corner outside the walls one of the
  moved edges goes back (both if one is not enough).
- Two pieces of an opening in the same plane can leave a sliver between them
  (one edge clipped by a sloped brush): the edge is moved onto the
  neighbour's edge.
- If any of this makes portals of the same plane overlap, they keep the
  plain polygon.

Results (q3map -samplesize 16 -blocksize 0, cells matched by bounds):
mp_harbor all 18 cells and 142/142 portals (plus 2 empty slivers), mp_pavlov
20/20, mp_ship 40/40, mp_brecourt 10/10, mp_powcamp 6/6, mp_stalingrad,
mp_rocket, mp_railyard, mp_hurtgen all cells; with the corner check
hurtgen, rocket, mp_hurtgen, mp_rocket, mp_stalingrad and mp_foy also get
every portal polygon the original has (hurtgen 54/54, was 48); mp_foy 98 of 99 (100 cells),
mp_dawnville 27 of 29, mp_tigertown 41 of 46. Where cells are missing, a
cell leaks into its neighbour ("has the same cell on both sides" warnings).
Known causes: brushes the compiler did not keep in the brush lump (visual
only structural pieces come back as patches, which do not seal), and
portals whose body cuts surfaces q3map then cannot triangulate.

Things that did not work: thinner portal brushes (4 or 2 units: more
failures); putting the body on the side with less geometry (q3map cares
which way the portal face points: mp_harbor broke).

Fixing the remaining portal failures
------------------------------------

Not fixed yet. These notes are what is known so far.

Where things stand (map_portals = 1, BSP stage only, q3map -samplesize 16
-blocksize 0). "Warnings" counts "has the same cell on both sides" warnings
(one per dropped portal); "portals" is portal polygons in lump 18, original /
recompiled:

  no warnings, all portals    credits, hurtgen, mp_brecourt, mp_foy, mp_harbor,
                              mp_hurtgen, mp_pavlov, mp_powcamp, mp_rocket,
                              mp_ship, mp_stalingrad, pegasusday,
                              pegasusnight, powcamp, redsquare, rocket, ship,
                              stalingrad, training
  1 - 3 warnings              berlin 1, brecourt 2, mp_railyard 1, pathfinder
                              2, pavlov 1, railyard 1, tankdrivecountry 3,
                              tankdrivetown 2
  more                        airfield 11 (72/94), burnville 23 (224/270),
                              mp_carentan 25 (240/290), mp_chateau 6, mp_depot
                              6, mp_tigertown 23 (428/474)
  no BSP because of portals   mp_bocage (3 bad portals, 6 warnings),
                              mp_dawnville (1 bad portal, 15 warnings; the bad
                              portal is new with the corner check),
                              mp_neuville (triangulation failed, 47 warnings),
                              trainstation (triangulation failed)
  no BSP for other reasons    carride, truckride (MAX_MAP_LIGHTING at
                              samplesize 16), chateau, dam, dawnville, factory,
                              sewer (triangulation failed; most of these fail
                              without portals too, see the test results)

What a warning means: q3map floods the cells with the portal brushes as
walls, then looks at the cells on both sides of each portal brush. If the
cell leaks around the brush, or the brush itself reaches into a third space,
both sides come out the same and the portal is dropped. The warning gives a
point on the portal face and "entity 0 brush N"; N matches the "// brush N"
comment in the .map.

How to find the cause of one warning (the hurtgen doors took one pass):

1. Compile the BSP stage only (seconds for most maps) and collect the
   warnings.
2. Cut the brush back to the plain stored polygon (portal face exactly the
   polygon, 8 units deep, no edges moved) by editing the .map, and compile
   again. If the warning goes away, the fitting in write_portal_brushes is
   at fault (as with the corner problem above), and that is usually a cheap
   fix. Doing this for every warning of every map would sort the warnings
   into "fitting" and "geometry" in one go; a setting that writes the plain
   polygons would make that easy.
3. If the plain polygon fails as well, find the leak. q3map writes
   <map>.prt next to the BSP: line 2 is the cluster count, line 3 the portal
   count, then one line per vis portal: point count, cluster A, cluster B,
   and the points "( x y z )". Find the clusters on both sides of the portal
   brush, leave out the vis portals inside the brush, and search for a path
   between them; the path shows where the cell leaks. Vis portals exist only
   between structural leaves, so detail brushes and patches never block it.
4. Compare cells with the original: lump 17 entries are 52 bytes (bounds
   as 6 floats, then 7 ints), lump 18 entries 16 bytes (plane, cell it leads
   to, first vertex, vertex count), lump 11 vertices 3 floats. Cells match
   when their bounds agree within about 1.5 units. A missing cell is one
   that merged with its neighbour through the leak.

Causes found so far, or suspected:

- Brush fitting (fixed: corners outside the walls; see above). Step 2
  shows whether any others are left.
- Lost structural geometry: visual-only brushes are not in the brush lump
  at all; they come back as patches, which do not seal cells. Where such a
  piece closed a cell, the cell leaks around the portal. A fix would rebuild
  sealing brushes (e.g. caulk brushes behind those surfaces, or brushes from
  their draw triangles); it is not known whether q3map then compiles them
  cleanly. Probably the largest group on the maps with many warnings, but
  that is a guess until the warnings are sorted.
- Portal bodies cutting surfaces into pieces q3map cannot triangulate
  (mp_neuville, trainstation). Not investigated; a thinner body or the body
  on the other side might avoid it for single portals (but see "Things that
  did not work").
- "bad portals" (mp_bocage, mp_dawnville): not investigated. The original
  mp_bocage has overlapping portals of the same plane, which are cut against
  each other (above); the mp_dawnville one appeared with the corner check.

Occluders and cullgroups
------------------------

- common/occluder brushes: lump 12 (20 bytes: first plane, plane count u16,
  edge count u16, first edge, first point, point count), lump 13 plane
  indices (into lump 2, inside is normal . p <= distance), 14 edges, 15
  points. They are written back as brushes, 0.25 units smaller and with the
  corners on a 0.25 grid: with the exact float planes q3map aborts with
  "unmatched edge in occluder brush" (mp_dawnville), with 0.5 it crashes
  (mp_depot).
- func_cullgroup entities: lump 9 (32 bytes: bounds, first triangle soup,
  soup count; the compiler puts the cullgroup soups first, the AABB tree in
  lump 16 starts after them). Lump 10 is a list of cullgroup indices (the
  cells refer to it). Each cullgroup becomes a func_cullgroup entity with its
  patches and the non-structural brushes whose drawn faces are in its soups
  (mp_foy: 75 entities, 586 brushes, 1612 patches). This also fixed mp_depot,
  where a wire (autosprite2, which cannot be split) crosses a cell boundary:
  in a cullgroup it is not split.

Other things worth knowing
--------------------------

- Lighting with flare (uotools/bin/flare.exe), same command as the stock
  batch file: flare -extra -sundiffusesamples 3 -game uo <map>. Run q3map
  and q3map -vis first.
  - The map path must contain a folder named "game" that is the install
    folder (the one with main/ and uo/), e.g. K:/game/uo/maps/mp/mymap. flare
    finds its base folder by searching the map path for "game" (q3map's old
    SetQdirFromPath); without it the search path is empty and it fails with
    "Filesystem call made without initialization". A link or junction named
    game works. The option names do not help: -BaseDir sets fs_basegame,
    -Game and -GameDir set fs_game, nothing sets the base folder.
  - main/default.cfg must exist and not be empty.
  - It needs the main and uo .pk3 files (shaders, images).
  - Compile with -samplesize 16. The original maps were lit at about 16
    units per lightmap texel; the stock batch file's 32 gives a quarter of the
    texels (mp_harbor: 2 lightmap pages instead of the original's 7; with 16:
    5).
  - Result on mp_harbor (-samplesize 16): lightmap brightness sampled at
    33074 matching surface points: mean 56.4 vs. 57.0 in the original,
    median difference 3.3 of 255, 85 % within 16, correlation 0.89.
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
- Use "-blocksize 0" on the q3map command line. Otherwise q3map cuts the
  world into 1024 unit blocks, and on large maps the vis data overflows
  (MAX_MAP_VISIBILITY: tankdrivecountry, powcamp, mp_chateau) or a cell gets
  too many windings (MAX_WINDINGS_PER_CELL). A worldspawn key does not work.
  One map (dawnville) fails only with it; see the test results.
  Nearly all originals, stock and custom, were compiled with the block grid
  (the top of their BSP tree splits at multiples of 1024), so the original
  does not tell which to use. Without the grid one leaf can border too many
  others, and vis stops with "Leaf with too many portals / faces": the test
  script then compiled again with the grid.
  CHANGED 2026-12-09: the test script now always compiles with the grid.
  On 36 maps (20 random passing ones, 16 failing on cells or vis), bsp and
  vis -fast without the script's repairs: 12 compiled with -blocksize 0 and
  no portals, 13 with portals on, 14 with portals and the grid (LS_Darkness,
  Mink_Night, mp_uo_janguru_fukuzei now compile; {CST}Hotel_final and
  hq_dunkirk overflow the vis data, but their originals have no vis either,
  which the script accepts). The grid alone does it: LS_Darkness compiles
  with the grid and portals off. With portals and the grid the vis cluster
  counts come out as in the originals (LS_Darkness 3687 for 3659, Brooklyn
  1794 for 1774). Portals stay off by default (they only speed up drawing;
  13 of the 36 originals have one cell); the script adds them when a map has
  too many surfaces for one cell. Basrah drops 43 of its 299 rebuilt portals
  (not the fitting: plain polygons drop 41; not lost geometry: sealing
  behind every solid surface adds 4 brushes and changes nothing).
- CoD1 patch collision lumps (BSP lumps 24-26, now read by the BSP library):
  lump 24 has 16 byte entries (material u16, flags u16, a u16, b u16,
  c u32, d u32). Flags 1 is terrain: a vertices from c in lump 25 (3 floats),
  b indices from d in lump 26 (u16, relative to c). Flags 0 is a curve: an
  a x b grid of bezier control points from d in lump 25, row by row (rows of
  a points). There is one entry per solid patch, so the count shows how many
  patches the original source had collide.
- q3map merges coplanar terrain with the same shader across patches (tested:
  two separate one-quad patches come out as one 2-triangle surface). This is
  why "triangulation failed" depends on how triangles are grouped into
  patches: the greedy merge follows the patch order, and small changes move
  the failure from one map to another.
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
-samplesize 32 -blocksize 0, then q3map -vis -fast.

- Decompile: 43 of 43.
- q3map BSP and vis: 37 of 43. All 16 multiplayer maps.
- With occluders and cullgroups, default settings (map_portals = 0), 43
  maps plus mp_foy from UO: 38 of 44, all 17 multiplayer maps; the six
  failures are those below.
- With map_portals = 1: 35 of 44. mp_bocage, mp_neuville and trainstation
  fail as well.
- With curves (patchDef5): still 38 of 44, the same six failures. 9378
  curves written on the 44 maps (57 % of the colliding curves), 7154 left as
  terrain. Drawn area as before (rocket 82 % vs.
  85 %: q3map merges the large downward facing snow fill surfaces
  differently; it was off before as well).

Still failing, all with "triangulation failed" (q3map's merged coplanar
terrain polygons; see "q3map merges coplanar terrain" above):

  carride, chateau, dam, sewer   fail with and without -blocksize 0
  factory                        passed before the grid changes; splitting the
                                 one patch q3map complains about into single
                                 quads makes it compile
  dawnville                      passes without -blocksize 0

The failing polygons are slivers: nearly collinear points on thin, nearly flat
pieces (ledges, trims), often with vertices q3map added itself (BSP splits).
A larger sliver filter does not help; it only moves the failure.

Earlier failures and what fixed them:

  MAX_MAP_LIGHTING        airfield, stalingrad: lightmap sample sizes
  MAX_MAP_PATCHCOLLIDES   rocket, truckride, training: larger patches and
                          non-colliding patches
  MAX_MAP_VISIBILITY      mp_chateau, powcamp, tankdrivecountry: -blocksize 0
  triangulation failed    ship: larger patches

Patch collision entries are still 3-4 times the original (rocket 7019 /
2188, ship 6059 / 1488, truckride 5174 / 1662), because the patches are
smaller. Where checked, multiplayer maps recompile closely, e.g. mp_harbor:
10 / 10 models, 298 / 298 entities, 100.0 % of the drawn area.
