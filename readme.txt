BSP Decompiler 1.0
==================

Turns compiled Call of Duty 1 and United Offensive maps (.bsp) back into
Radiant map files (.map).

Written by CoDEmanX and Daevius (2011). This release adds the work needed to
compile decompiled Call of Duty 1 and United Offensive maps again with the
stock UO mod tools (q3map, flare). See license.txt for the license and
credits, and developerNotes.txt for how it works.

Contents

  1. What it does
  2. Quick start (Windows)
  3. Compiling the decompiled map
  4. What the decompiler tells you
  5. Settings
  6. The test scripts (optional)
  7. Known limitations
  8. Linux and building from source
  9. Files


1. What it does
---------------

The decompiler reads a BSP and writes a .map with the brushes, terrain,
curves, entities and models of the original. For Call of Duty 1 and United
Offensive (CoD1 / UO) maps it also:

- aligns brush textures as in the original (with the game's .pk3 files);
- rebuilds terrain from the original grids where the BSP keeps them, and
  curves (patchDef5) where they can be fitted;
- writes content flags, lightmap sample sizes, func_cullgroup entities and
  occluders like the original;
- removes or adjusts the bits of geometry the UO q3map is known to fail on
  (slivers, thin strips, rounded vertices next to brushes);
- adds caulk brushes where the original was sealed by something that does not
  seal in the source format.

Of 2003 custom CoD1 / UO multiplayer maps tested, about 88 % compile again
with the stock mod tools and the commands in section 3, with no hand work.
The test scripts (section 6) get 98 % by repairing the map where q3map
reports a problem.

Call of Duty 2 is not supported in this release. The original decompiler
also read CoD2 BSPs and could write the .map in the CoD2, CoD4 or World at
War format (map_version 2, 4, 5). That code is still included and has not
been changed, but the code it shares with CoD1 has, and none of it has been
tested since. It may work, or not; problems with it will not be fixed for
this release.


2. Quick start (Windows)
------------------------

1. Open bin\settings.lua in a text editor and set game_path to your game's
   main folder, with forward slashes, for example:

       game_path = "C:/Program Files (x86)/Call of Duty/main"

   The United Offensive folder (uo) next to it is read too. Without
   game_path the decompiler cannot align brush textures (it needs the image
   sizes from the .pk3 files).

   For a custom map, put the map's .pk3 into main or uo as well, so that its
   own textures are found.

2. Take the .bsp out of the map's .pk3 (it is a zip file: maps/mp/<name>.bsp).

3. Drag the .bsp onto bin\BSP Decompiler.exe. Several files can be dropped
   at once.

4. The .map is written to bin\data\<name>.map. Messages are shown in the
   window, and errors are also written to bin\error.log.


3. Compiling the decompiled map
-------------------------------

Copy the .map into your map folder (for example uo\maps\mp\) and compile it
as you would any map. With the UO mod tools (uotools\bin):

    q3map -game uo -samplesize 16 <name>.map
    q3map -vis -game uo <name>.map
    flare -extra -sundiffusesamples 3 -game uo <name>.map

Use -samplesize 16, not the 32 of the stock batch file: the original maps were
lit at about 16 units per lightmap texel. Faces the original lit more coarsely
keep their own sample size in the .map.

If a step fails:

- "Lightmap allocation failed" or MAX_MAP_LIGHTING: compile with
  -samplesize 32.
- MAX_WINDINGS_PER_CELL: the map has too many surfaces for one cell.
  Decompile again with map_portals = 1 in settings.lua (this rebuilds the
  cell portals of the original).
- "triangulation failed!", "Problem face" or "Degenerate triangle": the UO
  q3map has a bug in how it merges coplanar surfaces. q3map prints the
  points of the polygon it failed on; moving or removing the small piece of
  geometry there usually fixes it. The test scripts do this automatically
  (section 6).
- "leaked": check the warnings of the decompiler first (section 4). If the
  original had no vis data either, the map was released leaking, and the
  recompile behaves the same in the game.
- Missing shader types (q3map cannot find the type of a material: the part
  of its name before the @, such as nonsolid in mymap/wall@nonsolid): some
  custom maps ship their own .stype files in a shadertypes folder in their
  .pk3. q3map only reads them from disk: copy them into
  uo\shadertypes\world\.

Other notes:

- flare needs a folder named "game" in the map's path that is the game
  folder (the one with main and uo), for example a drive or a junction named
  game. Without it, it fails with "Filesystem call made without
  initialization".
- q3map crashes on long paths. Keep the install path short.
- A map name with a dot in it (map_v1.1) is written as map_v1.map, and
  q3map reads a dot as the start of an extension: compile under a name
  without dots.


4. What the decompiler tells you
--------------------------------

Besides its progress, the decompiler prints hints about the original map:

- The lightmap sample size the original was lit with.
- Whether the original has vis data. Without it, the original was released
  leaking or without vis, and the same will happen to the recompile.
- Whether the original used most of q3map's lightmap space: then
  -samplesize 32 is likely needed.
- Large maps with map_portals = 0: if q3map stops with MAX_WINDINGS_PER_CELL,
  decompile again with map_portals = 1.
- Entities outside the map: point entities that were added to the BSP after
  it was compiled, outside the sealed map. q3map would find the map leaking
  from them. They are written to the .map as comments
  ("// entity outside the map ..."), listed in the window, and can be put
  back into the compiled BSP or moved inside the map by hand.


5. Settings
-----------

bin\settings.lua holds all settings, each with a comment. The ones you are
most likely to change:

  game_path            the game's main folder (see section 2)
  map_portals          0: no cell portals (the map is one cell; it plays the
                       same but draws more). 1: rebuild the original's portal
                       brushes. Use 1 for large maps that stop with
                       MAX_WINDINGS_PER_CELL.
  pause                1: wait for a key at the end (so the window stays open)
  map_version          0 (default): the .map format matching the BSP;
                       1: CoD1 / UO. The values 2, 4 and 5 (CoD2, CoD4,
                       World at War formats) are not supported (section 1).

The settings whose comment starts with "CoD1:" are for recompiling CoD1 /
UO maps. Besides map_portals they are fixes, all on by default except
separate_touching_faces (it fixes some maps and breaks more; turn it on if
a map fails at a thin brush pressed against the sky). drop_sliver_faces is
a fix as well and is on. If a map fails to compile, turning one of them off
at a time can help.

exact_plane_points = 1 writes the points of sloped brush faces exactly on
their plane. It is off by default; some maps that fail with "triangulation
failed" compile with it.


6. The test scripts (optional)
------------------------------

test_custom_map.py decompiles every map of a custom .pk3, compiles it with
q3map, vis and flare, repairs the map where q3map reports a problem, and
writes a new .pk3 with the recompiled map under a new name (mp_name1), so
both can be loaded in the game and compared. test_custom_maps_batch.py does
this for a whole folder of .pk3 files. They are meant for testing the
decompiler, but they are also the quickest way to get a map that compiles.

Needs: Python 3.8 or later, and the UO mod tools copied into
custom_test\Call of Duty\uotools\bin (q3map.exe, flare.exe, flare.cfg and the
msvc*.dll files) and their shader types into
custom_test\Call of Duty\uo\shadertypes.

Windows:

    py test_custom_map.py path\to\custom_map.pk3 --game "C:\Program Files (x86)\Call of Duty"

Linux (the tools run under wine; the game's .pk3 files go into paks\ and
paks\uo\, or use --game):

    ./test_custom_map.py path/to/custom_map.pk3

The new .pk3 is written to custom_test\output\. The decompiled .map and the
compile logs are in custom_test\<pk3 name>\. Useful
options: --no-light (skip flare, much faster), --stock (compile once, as a
mapper would, with no repairs), --portals. Run a script with --help, or see
the top of the script, for all options.

The Windows support of the scripts is new in this release and has not been
tested on Windows yet.


7. Known limitations
--------------------

- Brush faces the original never drew (hidden or tool textures) get default
  texture alignment.
- Brushes that did not collide in the original (visual only) are not stored
  in the BSP as brushes. They come back as terrain patches.
- Terrain that did not collide comes back as the original compile's
  triangles: more and smaller patches than the source map had.
- Curves come back as curves only where they collided in the original and
  their triangles can be fitted; the rest are terrain patches that look the
  same.
- Hint brushes come back with hint on all sides.
- Brushes from collision maps (collmaps) of models are in the .map as world
  brushes, and q3map adds them again from the model. This wastes some space
  but does not break the compile.
- Some maps still fail with q3map's triangulation bug and need a fix by hand
  (or the test scripts).


8. Linux and building from source
---------------------------------

The decompiler runs on Linux too:

    make                     builds bin/bsp_decompiler (needs g++, zlib, Lua 5.1)
    make windows             builds bin/BSP Decompiler.exe with MinGW-w64

On Linux, run bin/bsp_decompiler <file.bsp>; settings.lua and the data folder
are next to the binary, as on Windows. The Windows exe needs no DLLs. See the
top of the Makefile for the packages needed.


9. Files
--------

  bin\BSP Decompiler.exe   the decompiler (Windows)
  bin\settings.lua         its settings
  bin\data\                the decompiled .map files (made on first use)
  bin\export.css           style sheet for the HTML export settings
  test_custom_map.py       test script, one .pk3
  test_custom_maps_batch.py  test script, a folder of .pk3 files
  src\, BSP\               source code
  third_party\lua-5.1.5\   Lua, built into the Windows exe
  developerNotes.txt       how the decompiler works, test results, open issues
  changelog.txt            what changed in each release
  tested_maps.txt          the 2003 custom maps the test results are from
  license.txt              license and credits
