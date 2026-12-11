#ifndef SETTINGS_H
#define SETTINGS_H

#include <string>
#include <vector>

struct Settings
{
    std::string executable;

    bool pause;

    bool batch_file;
    bool statistics;

    bool export_raw_lumps;
    bool export_html;
    bool export_bsp;
    bool export_lumps;

    bool map;
    int map_version;
    bool map_layers;
    bool map_brushes;
    bool map_triangles;
    //bool map_patches;
    bool map_entities;
    bool map_models;
    bool map_spawns;

    bool caulk_brushes;
    bool caulk_tool_brushes;
    bool caulk_triangles;

    bool layer_split;

    std::string game_path; // folder with the game's .pk3 files (texture sizes)
    bool map_portals;      // CoD1: rebuild the cell portal brushes
    bool terrain_from_collision; // CoD1: write terrain patches from the exact grids of the patch collision lump
    bool approximate_curves; // CoD1: curves that do not fit exactly are written with approximate texture coordinates
    bool snap_terrain;     // CoD1: move terrain vertices onto the brush corners they were rounded from
    bool caulk_hidden_faces; // CoD1: brush faces the original compile did not draw are written as caulk
    bool weld_terrain;     // CoD1: weld terrain vertices closer than 0.5 units (rounded copies of one point)
    bool drop_sliver_faces; // drop brush faces thinner than 0.1 units (if the brush stays nearly the same)
    bool seal_like_original; // CoD1: caulk brushes behind surfaces that sealed the original without a brush
    bool exact_plane_points; // brush plane points placed exactly on their planes (else corners with 4 decimals)
    bool comment_stray_entities; // CoD1: point entities outside the original's sealed space written as comments
    bool drop_sliver_patches; // CoD1: terrain patches whose triangles are all slivers are not written
    bool drop_thin_strips; // CoD1: flat terrain patches narrower than 1 unit are not written
    bool lift_flat_curves; // CoD1: flat curves on a coplanar surface moved forward
    bool lift_thin_terrain; // CoD1: the middle vertex of thin terrain triangles moved off the surface
    bool face_sample_sizes; // CoD1: the original's lightmap sample size written on surfaces lit coarser than 16
    bool separate_touching_faces; // CoD1: brush faces touching another brush's face over a sliver moved apart

    Settings() :
        pause(false),

        batch_file(false),
        statistics(false),

        export_raw_lumps(false),
        export_html(false),
        export_bsp(false),
        export_lumps(false),

        map(false),
        map_version(0),
        map_layers(false),
        map_brushes(false),
        map_triangles(false),
        //map_patches(false),
        map_entities(false),
        map_models(false),
        map_spawns(false),

        caulk_brushes(false),
        caulk_tool_brushes(false),
        caulk_triangles(false),

        layer_split(false),
        map_portals(false),
        terrain_from_collision(true),
        approximate_curves(true),
        snap_terrain(true),
        weld_terrain(true),
        caulk_hidden_faces(true),
        drop_sliver_faces(true),
        seal_like_original(true),
        exact_plane_points(false),
        comment_stray_entities(true),
        drop_sliver_patches(true),
        drop_thin_strips(true),
        lift_flat_curves(true),
        lift_thin_terrain(true),
        face_sample_sizes(true),
        separate_touching_faces(true)
    {
    }
};

int initialise_settings(Settings &settings, const char *filename);

#endif // SETTINGS_H
