BSP Decompiler 1.0
==================

Turns compiled Call of Duty 1 and United Offensive maps (.bsp) back into
Radiant map files (.map) that compile again.

Written by CoDEmanX and Daevius (2011). This release adds the work needed to
compile decompiled Call of Duty 1 and United Offensive maps again with the
stock UO mod tools (q3map, flare). See license.txt for the license and
credits, and developerNotes.txt for how it works.

Contents

  1. What it does
  2. Setup (once)
  3. Decompiling a map
  4. Compiling the map yourself
  5. Many maps at once
  6. The decompiler on its own (advanced)
  7. What the decompiler tells you
  8. Settings
  9. Known limitations
 10. Linux and building from source
 11. Files


1. What it does
---------------

Use decompile_and_test.py. It takes a map's .pk3 and:

- decompiles each map in it into a .map, with the brushes, terrain, curves,
  entities and models of the original, and the brush textures aligned as in
  the original;
- compiles that .map with the UO mod tools (q3map, vis, flare);
- where q3map fails, repairs the .map at the spot q3map reports and compiles
  it again, and tries again with other decompiler settings if needed;
- writes the .map that compiled, and a test .pk3 with the recompiled map
  under a new name (mp_name1), so you can load it in the game next to the
  original;
- tells you at the end exactly how to compile the map yourself: which file,
  where to put it, and the commands and settings that worked.

Of 2003 custom CoD1 / UO multiplayer maps tested, 98 % come out of the script
compiling. The decompiler alone, without the script's repairs, gets about
88 % (section 6).

The script is called "decompile and test" because it checks every map by
compiling it; that is also what makes its result reliable.

Call of Duty 2 is not supported in this release. The original decompiler
also read CoD2 BSPs and could write the .map in the CoD2, CoD4 or World at
War format (map_version 2, 4, 5). That code is still included and has not
been changed, but the code it shares with CoD1 has, and none of it has been
tested since. It may work, or not; problems with it will not be fixed for
this release.


2. Setup (once)
---------------

1. Install Python 3.8 or later (python.org; on Windows the installer adds the
   "py" command).

2. Copy the UO mod tools into the decompiler's folder:

       custom_test\Call of Duty\uotools\bin\     q3map.exe, flare.exe, flare.cfg
                                                 and the msvc*.dll files
       custom_test\Call of Duty\uo\shadertypes\  the tools' shadertypes folder

   The script compiles in this folder, so your game folder is never changed.
   Its path should stay short: q3map crashes on long paths.

3. The script needs the game's .pk3 files (textures, shaders, models). Either
   give your game folder with --game each time (section 3), or copy the .pk3
   files of the game's main folder into paks\ and those of its uo folder into
   paks\uo\.

The script sets up everything else itself (settings.lua is not needed for
it).


3. Decompiling a map
--------------------

Windows (in a command prompt, in the decompiler's folder):

    py decompile_and_test.py path\to\mapname.pk3 --game "C:\Program Files (x86)\Call of Duty"

Linux (the tools run under wine):

    ./decompile_and_test.py path/to/mapname.pk3 --game "/path/to/Call of Duty"

A map takes from seconds to several minutes; lighting (flare) takes the
longest. When it is done, the script prints:

- a result line per map: compiled or not, and the repairs it needed;
- where it wrote the test .pk3 (custom_test\output\mapname1.pk3), and how to
  load it in the game (/devmap mp_name1);
- "Next steps": for each map, the .map that compiled
  (custom_test\output\mp_name1.map), where to put it, the q3map, vis and flare
  commands that worked, and anything else to do (shader types to copy,
  entities that were outside the map). For a map that did not compile: why,
  and what to try.

Useful options:

  --no-light       skip flare: much faster, for checking that a map compiles
  --portals        rebuild the original's cell portals (large maps; the script
                   also does this by itself when a map has too many surfaces
                   for one cell)
  --with P.pk3     another .pk3 the map takes textures or models from (a
                   texture pack); can be given more than once
  --no-limits      no time limit for q3map (for maps where it hangs)
  --stock          compile once, as a mapper would, with no repairs: shows
                   what the decompiler does on its own
  --suffix S       the name ending of the test map (default 1: mp_name1)

The top of decompile_and_test.py lists all options.

Work files (the decompiled .map, the compile logs) are in
custom_test\<pk3 name>\.


4. Compiling the map yourself
-----------------------------

Edit the .map from the script (custom_test\output\mp_name1.map) in Radiant
as you like, then compile it with the steps the script printed. In short,
with the UO mod tools (uotools\bin):

    q3map -game uo -samplesize 16 <path>\mp_name1.map
    q3map -vis -game uo <path>\mp_name1.map
    flare -extra -sundiffusesamples 3 -game uo <path>\mp_name1.map

with the extra settings the script printed for this map (for example
-blocksize 0, -samplesize 32, or no vis). The file name is the map's name:
rename it to the original name to replace the original map.

Use -samplesize 16, not the 32 of the stock batch file: the original maps were
lit at about 16 units per lightmap texel. Faces the original lit more coarsely
keep their own sample size in the .map.

If a step fails after your changes:

- "triangulation failed!", "Problem face" or "Degenerate triangle": the UO
  q3map has a bug in how it merges coplanar surfaces. q3map prints the
  points of the polygon it failed on; moving or removing the small piece of
  geometry there usually fixes it.
- "leaked": q3map writes a .lin file with the path of the leak; load it in
  Radiant (pointfile) and close the gap.
- "Lightmap allocation failed" or MAX_MAP_LIGHTING: compile with
  -samplesize 32.
- MAX_WINDINGS_PER_CELL: the map has too many surfaces for one cell. Run the
  script again with --portals.
- Missing shader types (q3map cannot find the type of a material: the part
  of its name before the @, such as nonsolid in mymap/wall@nonsolid): some
  custom maps ship their own .stype files in a shadertypes folder in their
  .pk3. q3map only reads them from disk: copy them into
  uo\shadertypes\world\. The script lists the ones a map needs.

Other notes:

- flare needs a folder named "game" in the map's path that is the game
  folder (the one with main and uo), for example a drive or a junction named
  game. Without it, it fails with "Filesystem call made without
  initialization".
- q3map crashes on long paths. Keep the install path short.
- A map name with a dot in it (map_v1.1) does not work with q3map, which
  reads a dot as the start of an extension: the script writes it as
  map_v1_11.


5. Many maps at once
--------------------

decompile_and_test_batch.py runs decompile_and_test.py on every .pk3 in a
folder, several at a time, and writes the results to logs:

    py decompile_and_test_batch.py path\to\folder --game "C:\Program Files (x86)\Call of Duty"

Results go to custom_test\batch\: passed.log, failed.log (with the reason),
skipped.log (files that are not a single CoD1 / UO multiplayer map), and the
test .pk3 files in output\. It does not print the next steps of each map or
keep the .map files that compiled: run decompile_and_test.py on a map for
those. --jobs N sets how many maps run at once; the top of the script lists
all options.


6. The decompiler on its own (advanced)
---------------------------------------

The decompiler can also be run without the script. The .map is then as
decompiled, without the script's repairs and retries: about 88 % of the
tested maps compile that way, and for the rest you find and fix the problem
spots yourself (section 4).

1. Open bin\settings.lua in a text editor and set game_path to your game's
   main folder, with forward slashes, for example:

       game_path = "C:/Program Files (x86)/Call of Duty/main"

   The United Offensive folder (uo) next to it is read too. Without
   game_path the decompiler cannot align brush textures (it needs the image
   sizes from the .pk3 files). For a custom map, put the map's .pk3 into
   main or uo as well, so that its own textures are found.

2. Take the .bsp out of the map's .pk3 (it is a zip file: maps/mp/<name>.bsp).

3. Drag the .bsp onto bin\BSP Decompiler.exe. Several files can be dropped
   at once.

4. The .map is written to bin\data\<name>.map. Messages are shown in the
   window, and errors are also written to bin\error.log.

Then compile it as in section 4, with q3map's default settings first (no
-blocksize).


7. What the decompiler tells you
--------------------------------

Besides its progress, the decompiler prints hints about the original map
(the script keeps them in the decompile log, custom_test\<pk3 name>\<map>\
decompile\decompile.log):

- The lightmap sample size the original was lit with.
- Whether the original has vis data. Without it, the original was released
  leaking or without vis, and the same will happen to the recompile.
- Whether the original used most of q3map's lightmap space: then
  -samplesize 32 is likely needed.
- Large maps with map_portals = 0: if q3map stops with MAX_WINDINGS_PER_CELL,
  decompile again with map_portals = 1 (the script: --portals).
- Entities outside the map: point entities that were added to the BSP after
  it was compiled, outside the sealed map. q3map would find the map leaking
  from them. They are written to the .map as comments
  ("// entity outside the map ..."). The script puts them back into its test
  BSP; when you compile yourself, move them inside the map or leave them out.


8. Settings
-----------

bin\settings.lua holds the decompiler's settings, each with a comment. The
script uses the same file, but sets game_path, map_portals and the fixes
itself. For the decompiler on its own, the ones you are most likely to
change:

  game_path            the game's main folder (see section 6)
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
separate_touching_faces (it fixes some maps and breaks more; the script
tries it when a map fails). drop_sliver_faces is a fix as well and is on.
exact_plane_points = 1 writes the points of sloped brush faces exactly on
their plane; it is off by default, and the script tries it when a map fails
with "triangulation failed".


9. Known limitations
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
- About 2 % of the tested maps do not compile even with the script's
  repairs; the script says what to try (section 3).
- The scripts' Windows support is new in this release and has not been
  tested on Windows yet.


10. Linux and building from source
----------------------------------

Everything runs on Linux too; the scripts run the mod tools under wine.

    make                     builds bin/bsp_decompiler (needs g++, zlib, Lua 5.1)
    make windows             builds bin/BSP Decompiler.exe with MinGW-w64

To run the decompiler on its own on Linux: bin/bsp_decompiler <file.bsp>;
settings.lua and the data folder are next to the binary, as on Windows. The
Windows exe needs no DLLs. See the top of the Makefile for the packages
needed.

The Linux binary in the Linux release was built on Fedora, and unlike the
Windows exe it uses the system's Lua 5.1 and zlib libraries:

- On Fedora (or a similar recent distribution) install Lua 5.1 first:
      sudo dnf install compat-lua-libs
- Elsewhere, build it yourself with make: Debian and Ubuntu name the Lua 5.1
  library differently (install liblua5.1-0-dev and zlib1g-dev, then make),
  and the prebuilt binary needs glibc 2.38 or newer (not, for example,
  Ubuntu 22.04).

If bin/bsp_decompiler stops with "error while loading shared libraries",
build it with make.


11. Files
---------

  decompile_and_test.py        decompiles, compiles and repairs the maps of a .pk3
  decompile_and_test_batch.py  the same for a folder of .pk3 files
  bin\BSP Decompiler.exe       the decompiler (Windows)
  bin\settings.lua             its settings
  bin\data\                    .map files of the decompiler on its own
  bin\export.css               style sheet for the HTML export settings
  custom_test\                 the scripts' work folder (mod tools, output, logs)
  src\, BSP\                   source code
  third_party\lua-5.1.5\       Lua, built into the Windows exe
  developerNotes.txt           how the decompiler works, test results, open issues
  changelog.txt                what changed in each release
  tested_maps.txt              the 2003 custom maps the test results are from
  license.txt                  license and credits
