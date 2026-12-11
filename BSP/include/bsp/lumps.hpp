#ifndef BSP_LUMPS
#define BSP_LUMPS

#include <cstdio>
#include <string>
#include <map>

#undef PLANES

namespace BSP
{
    ////////////////////////////////////////////////////////////////

    extern const char *LumpName[];

    ////////////////////////////////////////////////////////////////

    enum LumpReference
    {
        // cod1
        UNKNOWN,
        MATERIALS,
        LIGHTMAPS,
        LIGHTGRIDHASH,
        LIGHTGRIDVALUES,
        PLANES,
        BRUSHSIDES,
        BRUSHES,
        TRIANGLESOUPS,
        DRAWVERTICES,
        DRAWINDICES,
        CULLGROUPS,
        CULLGROUPINDICES,
        UNKNOWN12,
        UNKNOWN13,
        UNKNOWN14,
        UNKNOWN15,
        UNKNOWN16,
        PORTALVERTICES,
        OCCLUDER,
        OCCLUDERPLANES,
        OCCLUDEREDGES,
        OCCLUDERINDICES,
        AABBTREES,
        CELLS,
        PORTALS,
        NODES,
        LEAVES,
        LEAFBRUSHES,
        UNKNOWN28,
        COLLISIONVERTICES,
        COLLISIONEDGES,
        COLLISIONTRIANGLES,
        COLLISIONBORDERS,
        COLLISIONPARTS,
        COLLISIONAABBS,
        MODELS,
        VISIBILITY,
        ENTITIES,

        // cod4
        LIGHTGRIDPONTS,
        LIGHTGRIDCOLOURS,
        LAYEREDTRIANGLESOUPS,
        LAYEREDDRAWVERTICES,
        LAYEREDDRAWINDICES,
        LAYEREDAABBTREES,
        PATHS,
        REFLECTIONPROBES,
        LAYEREDDATA,
        PRIMARYLIGHTS,
        LIGHTGRIDHEADER,
        LIGHTGRIDROWS,
        SIMPLETRIANGLESOUPS,
        SIMPLEVERTICES,
        SIMPLEINDICES,
        SIMPLEAABBTREES,
        LIGHTREGIONS,
        LIGHTREGIONHULLS,
        LIGHTREGIONAXES,

        // cod1 patch collision
        PATCHCOLLISIONS,
        PATCHCOLLISIONVERTICES,
        PATCHCOLLISIONINDICES
    };

    ////////////////////////////////////////////////////////////////

    struct Material
    {
        char name[64];
        unsigned int flags[2];

        void write(FILE *output) const;
    };

    struct Plane
    {
        float normal[3];
        float distance;

        void write(FILE *output) const;
    };

    struct Brushside
    {
        union Column1
        {
            unsigned int plane;
            float distance;
        } column1;

        unsigned int material_id;

        void write(FILE *output) const;
    };

    struct Brush
    {
        unsigned short sides;
        unsigned short material_id;

        void write(FILE *output) const;
    };

    struct TriangleSoup
    {
        unsigned short material_id;
        unsigned short draw_order;

        unsigned int vertex_offset;
        unsigned short vertex_length;

        unsigned short triangle_length;
        unsigned int triangle_offset;

        void write(FILE *output) const;
    };

    /*struct DrawVertex
    {
        float position[3];
        float normal[3];

        unsigned int rgba;

        virtual void write(FILE *output) const = 0;
    };*/

    // CoD1 / CoD:UO draw vertex (44 bytes)
    struct DrawVertex1
    {
        float position[3];
        float st[2];        // texture coordinates
        float lightmap[2];  // lightmap coordinates
        float normal[3];

        unsigned int rgba;  // bytes in memory: R, G, B, A

        void write(FILE *output) const;
    };

    struct DrawVertex2
    {
        float position[3];
        float normal[3];

        unsigned int rgba;

        float uv[2];
        float st[2];

        float unknown[6];

        void write(FILE *output) const;
    };

    struct DrawIndex
    {
        unsigned short vertex[3];

        void write(FILE *output) const;
    };

    struct PortalVertex
    {
        float unknown[3];

        void write(FILE *output) const;
    };

    struct AABBTree
    {
        unsigned int unknown[3];

        void write(FILE *output) const;
    };

    struct Cell
    {
        float unknown[3];

        void write(FILE *output) const;
    };

    // CoD1 lump 18: one entry per cell side of a portal (each portal is stored for both cells)
    struct Portal
    {
        unsigned int unknown[4]; // CoD1: plane, cell it leads to, first vertex (lump 11), vertex count

        void write(FILE *output) const;
    };

    struct Node
    {
        int unknown[9];

        void write(FILE *output) const;
    };

    struct Leaf
    {
        int unknown[9];

        void write(FILE *output) const;
    };

    // a lump read as plain 32 bit words (CoD1 visibility: cluster count, bytes per row, then the
    // rows; lightmaps: their size)
    struct RawWord
    {
        int value;

        void write(FILE *output) const;
    };

    struct LeafBrush
    {
        int unknown;

        void write(FILE *output) const;
    };

    struct CollisionVertex
    {
        float unknown;
        float position[3];

        void write(FILE *output) const;
    };

    struct CollisionEdge
    {
        unsigned int unknown;

        float position[3];
        float normal[3][3];
        float distance;

        void write(FILE *output) const;
    };

    struct CollisionTriangle
    {
        float normal[3];
        float distance;
        float unknown[8];
        unsigned int vertex_id[3];
        int edge_id[3];

        void write(FILE *output) const;
    };

    struct CollisionBorder
    {
        float unknown[7];

        void write(FILE *output) const;
    };

    struct CollisionPart
    {
        short unknown[6];

        void write(FILE *output) const;
    };

    struct CollisionAABB
    {
        float unknown[6];
        unsigned short unknown2[4];

        void write(FILE *output) const;
    };

    // CoD1 lump 24: the collision surface of a patch. Terrain (flags 1): a triangle list of
    // index_count indices (relative to vertex_offset) from index_offset. Curve (flags 0):
    // a grid of width x height bezier control points from control_offset.
    struct PatchCollision
    {
        unsigned short material_id;
        unsigned short flags;
        unsigned short width;   // terrain: vertex count
        unsigned short height;  // terrain: index count
        unsigned int vertex_offset;
        unsigned int index_offset; // curve: offset of the control points

        void write(FILE *output) const;
    };

    // CoD1 lump 25
    struct PatchCollisionVertex
    {
        float position[3];

        void write(FILE *output) const;
    };

    // CoD1 lump 26
    struct PatchCollisionIndex
    {
        unsigned short vertex;

        void write(FILE *output) const;
    };

    // CoD1 lump 9: surfaces of a func_cullgroup entity (not drawn when their bounds are culled);
    // the compiler puts the triangle soups of the cullgroups first
    struct Cullgroup
    {
        float mins[3];
        float maxs[3];
        unsigned int first_soup;
        unsigned int soup_count;

        void write(FILE *output) const;
    };

    // CoD1 lump 10: lists of cullgroups (the cells refer to them)
    struct CullgroupIndex
    {
        unsigned int cullgroup;

        void write(FILE *output) const;
    };

    // CoD1 lump 12: a common/occluder brush; inside of its planes: normal . p <= distance
    struct Occluder
    {
        unsigned int first_plane; // into lump 13
        unsigned short plane_count;
        unsigned short edge_count;
        unsigned int first_edge;  // into lump 14
        unsigned int first_point;
        unsigned int point_count;

        void write(FILE *output) const;
    };

    // CoD1 lump 13: plane (lump 2) of an occluder
    struct OccluderPlane
    {
        unsigned int plane;

        void write(FILE *output) const;
    };

    struct Model
    {
        float position[2][3];

        unsigned int trianglesoups_offset;
        unsigned int trianglesoups_size;
        unsigned int collisionaabbs_offset;
        unsigned int collisionaabbs_size;
        unsigned int brushes_offset;
        unsigned int brushes_size;

        void write(FILE *output) const;
    };

    struct Entity
    {
        std::map<std::string, std::string> pairs;

        void write(FILE *output) const;
    };

    ////////////////////////////////////////////////////////////////
}

#endif // BSP_LUMPS
