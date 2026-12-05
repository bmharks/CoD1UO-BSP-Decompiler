#include "console.hpp"
#include "map.hpp"
#include "math.hpp"
#include "common.hpp"
#include "cod.hpp"

#include <set>
#include <vector>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <unordered_map>

using namespace BSP;

namespace
{
    ////////////////////////////////////////////////////////////////
    // Geometry helpers
    ////////////////////////////////////////////////////////////////

    const double WINDING_EPSILON = 0.01;  // distance at which a point is considered on a plane
    const double WINDING_SIZE = 262144.0; // half size of a base winding, larger than any map
    const double FACE_EPSILON = 0.25;     // tolerance used when matching triangles to brush faces (draw vertices are rounded)
    const double SNAP_EPSILON = 0.01;     // brush points closer than this to an integer are snapped
    const unsigned int MAX_STRIP_COLUMNS = 16; // max. vertices in a row of a decompiled terrain patch

    typedef std::vector<Vector> Winding;

    struct BrushPlane
    {
        Normal normal;
        double distance;
        unsigned int material_id;
    };

    inline double dot(const Vector &a, const Vector &b)
    {
        return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
    }

    inline Vector cross(const Vector &a, const Vector &b)
    {
        return Vector((a.y * b.z) - (a.z * b.y), (a.z * b.x) - (a.x * b.z), (a.x * b.y) - (a.y * b.x));
    }

    // a huge quad lying in the plane (like BaseWindingForPlane in q3map)
    Winding base_winding(const Normal &normal, double distance)
    {
        double ax = fabs(normal.x), ay = fabs(normal.y), az = fabs(normal.z);

        Vector up(0.0, 0.0, 1.0);
        if (az >= ax && az >= ay)
        {
            up = Vector(1.0, 0.0, 0.0);
        }

        up -= normal * dot(up, normal);
        up /= up.length();

        Vector right = cross(up, normal);
        Vector origin = normal * distance;

        up *= WINDING_SIZE;
        right *= WINDING_SIZE;

        Winding winding;
        winding.push_back(origin - right + up);
        winding.push_back(origin + right + up);
        winding.push_back(origin + right - up);
        winding.push_back(origin - right - up);
        return winding;
    }

    // keeps the part of the winding behind the plane (inside of the brush)
    void clip_winding(Winding &winding, const Normal &normal, double distance)
    {
        if (winding.empty())
        {
            return;
        }

        std::vector<double> dists(winding.size());
        bool any_front = false;
        bool any_back = false;
        for (size_t i = 0; i < winding.size(); i++)
        {
            dists[i] = dot(winding[i], normal) - distance;
            if (dists[i] > WINDING_EPSILON)
            {
                any_front = true;
            }
            else if (dists[i] < -WINDING_EPSILON)
            {
                any_back = true;
            }
        }

        if (!any_front)
        {
            return; // entirely behind or on the plane
        }
        if (!any_back)
        {
            winding.clear(); // entirely in front of the plane
            return;
        }

        Winding result;
        for (size_t i = 0; i < winding.size(); i++)
        {
            const Vector &p1 = winding[i];
            const Vector &p2 = winding[(i + 1) % winding.size()];
            double d1 = dists[i], d2 = dists[(i + 1) % winding.size()];

            if (d1 <= WINDING_EPSILON)
            {
                result.push_back(p1);
            }

            if ((d1 > WINDING_EPSILON && d2 < -WINDING_EPSILON) || (d1 < -WINDING_EPSILON && d2 > WINDING_EPSILON))
            {
                double t = d1 / (d1 - d2);
                result.push_back(p1 + ((p2 - p1) * t));
            }
        }
        winding.swap(result);
    }

    double winding_area(const Winding &winding)
    {
        Vector total(0.0, 0.0, 0.0);
        for (size_t i = 2; i < winding.size(); i++)
        {
            total += cross(winding[i - 1] - winding[0], winding[i] - winding[0]);
        }
        return total.length() * 0.5;
    }

    double snap(double value)
    {
        double rounded = floor(value + 0.5);
        if (fabs(value - rounded) < SNAP_EPSILON)
        {
            return rounded;
        }
        return value;
    }

    // normal of a map brush side, the way q3map computes it from the three points
    Normal map_plane_normal(const Position &p0, const Position &p1, const Position &p2)
    {
        Normal normal = cross(p0 - p1, p2 - p1);
        double length = normal.length();
        if (length > 0.0)
        {
            normal /= length;
        }
        return normal;
    }

    // picks three points of the face winding that define the plane as accurately as possible,
    // ordered so that q3map derives the same (outward facing) normal
    bool plane_points(const Winding &winding, const BrushPlane &plane, Position points[3])
    {
        size_t n = winding.size();
        double best = -1.0;
        size_t bi = 0, bj = 0, bk = 0;
        for (size_t i = 0; i < n; i++)
        {
            for (size_t j = i + 1; j < n; j++)
            {
                for (size_t k = j + 1; k < n; k++)
                {
                    double area = cross(winding[j] - winding[i], winding[k] - winding[i]).length();
                    if (area > best)
                    {
                        best = area;
                        bi = i;
                        bj = j;
                        bk = k;
                    }
                }
            }
        }

        if (best <= 0.0)
        {
            return false;
        }

        points[0] = winding[bi];
        points[1] = winding[bj];
        points[2] = winding[bk];

        if (dot(map_plane_normal(points[0], points[1], points[2]), plane.normal) < 0.0)
        {
            std::swap(points[0], points[2]);
        }

        // snap to integers when that keeps the plane intact (most brushes are on the grid)
        Position snapped[3];
        for (int i = 0; i < 3; i++)
        {
            snapped[i] = Position(snap(points[i].x), snap(points[i].y), snap(points[i].z));
        }

        Normal snapped_normal = map_plane_normal(snapped[0], snapped[1], snapped[2]);
        if (dot(snapped_normal, plane.normal) > 0.99999 && fabs(dot(snapped_normal, snapped[0]) - plane.distance) < 0.01)
        {
            for (int i = 0; i < 3; i++)
            {
                points[i] = snapped[i];
            }
        }
        return true;
    }

    bool same_plane(const Normal &normal1, double distance1, const Normal &normal2, double distance2)
    {
        return dot(normal1, normal2) > 0.9999 && fabs(distance1 - distance2) < 0.1;
    }

    // Computes the faces of a brush: a side is a face if its plane clipped by all other planes
    // leaves an area. The other sides are bevels added by the compiler (for collision) or
    // duplicates; they must not be written. Returns the number of removed sides.
    unsigned int brush_faces(const std::vector<BrushPlane> &planes, std::vector<Position> &points, std::vector<unsigned int> &materials)
    {
        // drop duplicate planes (the axial bounds may be repeated in the plane list)
        std::vector<bool> keep(planes.size(), true);
        for (size_t i = 0; i < planes.size(); i++)
        {
            for (size_t j = 0; j < i && keep[i]; j++)
            {
                if (keep[j] && same_plane(planes[i].normal, planes[i].distance, planes[j].normal, planes[j].distance))
                {
                    keep[i] = false;
                }
            }
        }

        unsigned int dropped = 0;
        for (size_t i = 0; i < planes.size(); i++)
        {
            if (!keep[i])
            {
                dropped++;
                continue;
            }

            Winding winding = base_winding(planes[i].normal, planes[i].distance);
            for (size_t j = 0; j < planes.size() && !winding.empty(); j++)
            {
                if (j != i && keep[j])
                {
                    clip_winding(winding, planes[j].normal, planes[j].distance);
                }
            }

            Position face[3];
            if (winding.size() < 3 || winding_area(winding) < 0.01 || !plane_points(winding, planes[i], face))
            {
                dropped++;
                continue;
            }

            // q3map rejects two sides on the same plane ("duplicate plane"), compare the planes it will see
            Normal normal = map_plane_normal(face[0], face[1], face[2]);
            double distance = dot(normal, face[0]);
            bool duplicate = false;
            for (size_t f = 0; f < materials.size() && !duplicate; f++)
            {
                // compared near the face (not at the origin): the points of each face lie on the other plane
                Normal other = map_plane_normal(points[f * 3], points[f * 3 + 1], points[f * 3 + 2]);
                double other_distance = dot(other, points[f * 3]);
                if (dot(normal, other) > 0.999)
                {
                    duplicate = true;
                    for (int k = 0; k < 3 && duplicate; k++)
                    {
                        if (fabs(dot(normal, points[f * 3 + k]) - distance) > 0.1 || fabs(dot(other, face[k]) - other_distance) > 0.1)
                        {
                            duplicate = false;
                        }
                    }
                }
            }
            if (duplicate)
            {
                dropped++;
                continue;
            }

            points.push_back(face[0]);
            points.push_back(face[1]);
            points.push_back(face[2]);
            materials.push_back(planes[i].material_id);
        }
        return dropped;
    }

    ////////////////////////////////////////////////////////////////
    // BSP access helpers
    ////////////////////////////////////////////////////////////////

    // the first six sides of every brush are its axial bounds (stored as distance), the rest refer to planes
    std::vector<unsigned int> brushside_offsets(BSP_Handle *bsp)
    {
        std::vector<unsigned int> offsets(bsp->size(BRUSHES) + 1, 0);
        Brush *brushes = bsp->array<Brush>(BRUSHES);
        for (unsigned int i = 0; i < bsp->size(BRUSHES); i++)
        {
            offsets[i + 1] = offsets[i] + brushes[i].sides;
        }
        return offsets;
    }

    void brush_planes(BSP_Handle *bsp, unsigned int brush_index, const std::vector<unsigned int> &offsets, std::vector<BrushPlane> &planes)
    {
        planes.clear();

        Brush *brush = bsp->array<Brush>(BRUSHES) + brush_index;
        Brushside *sides = bsp->array<Brushside>(BRUSHSIDES) + offsets[brush_index];
        Plane *bsp_planes = bsp->array<Plane>(PLANES);
        unsigned int plane_count = bsp->size(PLANES);

        for (unsigned int i = 0; i < brush->sides; i++)
        {
            BrushPlane plane;
            plane.material_id = sides[i].material_id;

            if (i < 6)
            {
                // 0: -x (min x), 1: +x (max x), 2: -y, 3: +y, 4: -z, 5: +z
                double sign = (i % 2) ? 1.0 : -1.0;
                plane.normal = Normal(0.0, 0.0, 0.0);
                if (i / 2 == 0) plane.normal.x = sign;
                if (i / 2 == 1) plane.normal.y = sign;
                if (i / 2 == 2) plane.normal.z = sign;
                plane.distance = sides[i].column1.distance * sign;
            }
            else
            {
                if (sides[i].column1.plane >= plane_count)
                {
                    fprintf(stderr, "WARNING: brush %u side %u refers to plane %u, which does not exist\n", brush_index, i, sides[i].column1.plane);
                    continue;
                }

                Plane *p = bsp_planes + sides[i].column1.plane;
                plane.normal = Normal(p->normal[0], p->normal[1], p->normal[2]);
                plane.distance = p->distance;
            }

            planes.push_back(plane);
        }
    }

    unsigned int material_contents(BSP_Handle *bsp, unsigned int material_id)
    {
        if (material_id < bsp->size(MATERIALS))
        {
            return bsp->array<Material>(MATERIALS)[material_id].flags[1];
        }
        return 0;
    }

    const char *material_name(BSP_Handle *bsp, unsigned int material_id)
    {
        if (material_id < bsp->size(MATERIALS))
        {
            return bsp->array<Material>(MATERIALS)[material_id].name;
        }
        return "textures/common/caulk";
    }

    // texture of a brush side as it has to be written: the materials store the contents of the
    // whole brush, and trigger sides of solid structural brushes (as found in chateau) acted like
    // caulk when the map was compiled, but the current trigger shader makes the brush non-solid
    const char *brush_side_texture(BSP_Handle *bsp, unsigned int material_id)
    {
        const char *name = material_name(bsp, material_id);
        if (strcmp(name, "textures/common/trigger") == 0 && !(material_contents(bsp, material_id) & 0x28000000))
        {
            return "textures/common/caulk";
        }
        return name;
    }

    Position entity_origin(const Entity *entity)
    {
        Position origin(0.0, 0.0, 0.0);
        if (entity)
        {
            std::map<std::string, std::string>::const_iterator pair = entity->pairs.find("origin");
            if (pair != entity->pairs.end())
            {
                sscanf(pair->second.c_str(), "%lf %lf %lf", &origin.x, &origin.y, &origin.z);
            }
        }
        return origin;
    }

    const Entity *find_brushmodel(std::map<int, Entity> &brushmodels, int model)
    {
        std::map<int, Entity>::iterator entity = brushmodels.find(model);
        if (entity != brushmodels.end())
        {
            return &entity->second;
        }
        return NULL;
    }

    template <typename T>
    void append_bits(std::vector<unsigned int> &key, const T *values, size_t count)
    {
        for (size_t i = 0; i < count; i++)
        {
            unsigned int bits = 0;
            memcpy(&bits, values + i, sizeof(bits) < sizeof(T) ? sizeof(bits) : sizeof(T));
            key.push_back(bits);
        }
    }

    // the data of a vertex which ends up in a map file
    std::vector<unsigned int> vertex_key(const DrawVertex1 &vertex)
    {
        std::vector<unsigned int> key;
        append_bits(key, vertex.position, 3);
        append_bits(key, vertex.st, 2);
        key.push_back(vertex.rgba);
        return key;
    }

    std::vector<unsigned int> vertex_key(const DrawVertex2 &vertex)
    {
        std::vector<unsigned int> key;
        append_bits(key, vertex.position, 3);
        append_bits(key, vertex.uv, 2);
        append_bits(key, vertex.st, 2);
        key.push_back(vertex.rgba);
        return key;
    }

    template <typename DrawVertex>
    Position vertex_position(const DrawVertex &vertex)
    {
        return Position(vertex.position[0], vertex.position[1], vertex.position[2]);
    }

    ////////////////////////////////////////////////////////////////
    // Spatial lookup of brushes (to find triangles which are brush faces)
    ////////////////////////////////////////////////////////////////

    struct BrushLookup
    {
        static const double CELL;

        struct Entry
        {
            std::vector<BrushPlane> planes;
            Position mins, maxs;
        };

        std::vector<Entry> brushes;
        std::unordered_map<long long, std::vector<unsigned int> > cells;

        static long long key(long long x, long long y, long long z)
        {
            return ((x & 0x1fffff) << 42) | ((y & 0x1fffff) << 21) | (z & 0x1fffff);
        }

        static long long cell(double value)
        {
            return (long long) floor(value / CELL);
        }

        void add(const std::vector<BrushPlane> &planes)
        {
            if (planes.size() < 6)
            {
                return;
            }

            Entry entry;
            entry.planes = planes;
            entry.mins = Position(-planes[0].distance, -planes[2].distance, -planes[4].distance);
            entry.maxs = Position(planes[1].distance, planes[3].distance, planes[5].distance);

            unsigned int id = brushes.size();
            brushes.push_back(entry);

            for (long long x = cell(entry.mins.x - FACE_EPSILON); x <= cell(entry.maxs.x + FACE_EPSILON); x++)
                for (long long y = cell(entry.mins.y - FACE_EPSILON); y <= cell(entry.maxs.y + FACE_EPSILON); y++)
                    for (long long z = cell(entry.mins.z - FACE_EPSILON); z <= cell(entry.maxs.z + FACE_EPSILON); z++)
                        cells[key(x, y, z)].push_back(id);
        }

        // true if the point lies on a face of a brush with the given orientation and material
        bool point_on_face(const Position &point, const Normal &normal, unsigned int material_id, BSP_Handle *bsp) const
        {
            std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(key(cell(point.x), cell(point.y), cell(point.z)));
            if (it == cells.end())
            {
                return false;
            }

            for (size_t c = 0; c < it->second.size(); c++)
            {
                const Entry &entry = brushes[it->second[c]];

                if (point.x < entry.mins.x - FACE_EPSILON || point.x > entry.maxs.x + FACE_EPSILON ||
                    point.y < entry.mins.y - FACE_EPSILON || point.y > entry.maxs.y + FACE_EPSILON ||
                    point.z < entry.mins.z - FACE_EPSILON || point.z > entry.maxs.z + FACE_EPSILON)
                {
                    continue;
                }

                bool inside = true;
                bool on_face = false;
                for (size_t p = 0; p < entry.planes.size() && inside; p++)
                {
                    const BrushPlane &plane = entry.planes[p];
                    double d = dot(point, plane.normal) - plane.distance;
                    if (d > FACE_EPSILON)
                    {
                        inside = false;
                    }
                    else if (d >= -FACE_EPSILON && fabs(dot(plane.normal, normal)) > 0.999 &&
                             (plane.material_id == material_id || !strcmp(material_name(bsp, plane.material_id), material_name(bsp, material_id))))
                    {
                        on_face = true;
                    }
                }

                if (inside && on_face)
                {
                    return true;
                }
            }
            return false;
        }

        // True if the triangle lies on brush faces having the same material (material ids are
        // compared by name: the BSP has one material per name and flags combination). The
        // compiler merges coplanar faces of neighbouring brushes and triangulates them again, so
        // a triangle may cover faces of several brushes: its corners, edge midpoints and center
        // are tested separately.
        bool on_brush_face(const Position triangle[3], unsigned int material_id, BSP_Handle *bsp) const
        {
            Normal normal = cross(triangle[1] - triangle[0], triangle[2] - triangle[0]);
            double length = normal.length();
            if (length <= 0.0)
            {
                return false;
            }
            normal /= length;

            Position center = (triangle[0] + triangle[1] + triangle[2]) / 3.0;
            Position points[7] = {
                center,
                triangle[0], triangle[1], triangle[2],
                (triangle[0] + triangle[1]) * 0.5, (triangle[1] + triangle[2]) * 0.5, (triangle[2] + triangle[0]) * 0.5
            };

            for (int i = 0; i < 7; i++)
            {
                if (!point_on_face(points[i], normal, material_id, bsp))
                {
                    return false;
                }
            }
            return true;
        }
    };

    const double BrushLookup::CELL = 512.0;

    ////////////////////////////////////////////////////////////////
    // Quad strips (CoD1 terrain patches with 2 rows)
    ////////////////////////////////////////////////////////////////
    //
    // A patchTerrainDef3 with 2 rows (top V0j, bottom V1j) is a strip of quads. q3map splits
    // quad j into the triangles (V0j, V0j+1, V1j) and (V1j, V0j+1, V1j+1), or, if the "turned"
    // flag of V0j is set, into (V0j, V1j+1, V1j) and (V1j+1, V0j, V0j+1). Every pair of
    // triangles sharing an edge can therefore be written as one quad of a strip, keeping the
    // exact triangles and their winding.

    struct IndexedTriangle
    {
        unsigned int v[3];
    };

    struct QuadStrip
    {
        std::vector<unsigned int> top, bottom; // vertex indices
        std::vector<bool> turned;              // per quad
    };

    inline unsigned long long directed_edge(unsigned int from, unsigned int to)
    {
        return ((unsigned long long) from << 32) | to;
    }

    class StripBuilder
    {
    public:
        StripBuilder(const std::vector<IndexedTriangle> &triangles) :
            triangles(triangles),
            used(triangles.size(), false)
        {
            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                for (int e = 0; e < 3; e++)
                {
                    edges[directed_edge(triangles[t].v[e], triangles[t].v[(e + 1) % 3])].push_back(t);
                }
            }
        }

        void build(unsigned int max_columns, std::vector<QuadStrip> &strips)
        {
            // start at triangles with few neighbours (corners and borders of grids) first
            std::vector<std::pair<unsigned int, unsigned int> > order;
            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                unsigned int neighbours = 0;
                for (int e = 0; e < 3; e++)
                {
                    neighbours += find(triangles[t].v[(e + 1) % 3], triangles[t].v[e]) != NONE;
                }
                order.push_back(std::make_pair(neighbours, t));
            }
            std::stable_sort(order.begin(), order.end());

            for (size_t o = 0; o < order.size(); o++)
            {
                unsigned int t = order[o].second;
                if (used[t])
                {
                    continue;
                }

                // try each edge of the triangle as first rung, keep the longest strip
                QuadStrip best;
                std::vector<unsigned int> best_members;
                for (int e = 0; e < 3; e++)
                {
                    QuadStrip strip;
                    std::vector<unsigned int> members;
                    // the triangle must contain the directed edge q -> p of the rung (p, q)
                    unsigned int p = triangles[t].v[(e + 1) % 3], q = triangles[t].v[e];
                    strip.top.push_back(p);
                    strip.bottom.push_back(q);

                    extend_right(strip, members, max_columns);
                    extend_left(strip, members, max_columns);

                    for (size_t m = 0; m < members.size(); m++)
                    {
                        used[members[m]] = false;
                    }

                    if (strip.turned.size() > best.turned.size())
                    {
                        best = strip;
                        best_members = members;
                    }
                }

                for (size_t m = 0; m < best_members.size(); m++)
                {
                    used[best_members[m]] = true;
                }

                if (!best.turned.empty())
                {
                    strips.push_back(best);
                }
                else
                {
                    used[t] = true; // should not happen, the triangle itself always forms a quad
                }
            }
        }

    private:
        static const unsigned int NONE = 0xffffffff;

        const std::vector<IndexedTriangle> &triangles;
        std::vector<bool> used;
        std::unordered_map<unsigned long long, std::vector<unsigned int> > edges;

        // unused triangle containing the directed edge from -> to
        unsigned int find(unsigned int from, unsigned int to) const
        {
            std::unordered_map<unsigned long long, std::vector<unsigned int> >::const_iterator it = edges.find(directed_edge(from, to));
            if (it != edges.end())
            {
                for (size_t i = 0; i < it->second.size(); i++)
                {
                    if (!used[it->second[i]])
                    {
                        return it->second[i];
                    }
                }
            }
            return NONE;
        }

        unsigned int third(unsigned int t, unsigned int a, unsigned int b) const
        {
            for (int v = 0; v < 3; v++)
            {
                if (triangles[t].v[v] != a && triangles[t].v[v] != b)
                {
                    return triangles[t].v[v];
                }
            }
            return NONE;
        }

        void extend_right(QuadStrip &strip, std::vector<unsigned int> &members, unsigned int max_columns)
        {
            while (strip.top.size() < max_columns)
            {
                unsigned int p = strip.top.back(), q = strip.bottom.back();
                if (p == q)
                {
                    return; // ends in a collapsed corner
                }

                // both splits of the next quad start with a triangle containing q -> p
                unsigned int t1 = find(q, p);
                if (t1 == NONE)
                {
                    return;
                }
                unsigned int x = third(t1, p, q);
                used[t1] = true;
                members.push_back(t1);

                // default: (p, x, q) + (q, x, y) -> rung (x, y)
                unsigned int t2 = find(q, x);
                if (t2 != NONE)
                {
                    used[t2] = true;
                    members.push_back(t2);
                    strip.top.push_back(x);
                    unsigned int y = third(t2, q, x);
                    strip.bottom.push_back(y);
                    strip.turned.push_back(false);
                    continue;
                }

                // turned: (p, x, q) + (x, p, y) -> rung (y, x)
                t2 = find(x, p);
                if (t2 != NONE)
                {
                    used[t2] = true;
                    members.push_back(t2);
                    unsigned int y = third(t2, x, p);
                    strip.top.push_back(y);
                    strip.bottom.push_back(x);
                    strip.turned.push_back(true);
                    continue;
                }

                // single triangle (p, x, q): quad with a collapsed corner, (q, x, x) is degenerate
                // and dropped by q3map (a midpoint would create a T-junction q3map cannot merge)
                strip.top.push_back(x);
                strip.bottom.push_back(x);
                strip.turned.push_back(false);
                return;
            }
        }

        void extend_left(QuadStrip &strip, std::vector<unsigned int> &members, unsigned int max_columns)
        {
            while (strip.top.size() < max_columns)
            {
                unsigned int p = strip.top.front(), q = strip.bottom.front();

                // both splits of the previous quad end with a triangle containing p -> q
                unsigned int t2 = find(p, q);
                if (t2 == NONE)
                {
                    return;
                }
                unsigned int x = third(t2, p, q);

                // default: (y, p, x) + (x, p, q) -> rung (y, x)
                unsigned int t1 = find(p, x);
                if (t1 != NONE && t1 != t2)
                {
                    used[t1] = used[t2] = true;
                    members.push_back(t1);
                    members.push_back(t2);
                    unsigned int y = third(t1, p, x);
                    strip.top.insert(strip.top.begin(), y);
                    strip.bottom.insert(strip.bottom.begin(), x);
                    strip.turned.insert(strip.turned.begin(), false);
                    continue;
                }

                // turned: (x, q, y) + (q, x, p) -> rung (x, y)
                t1 = find(x, q);
                if (t1 != NONE && t1 != t2)
                {
                    used[t1] = used[t2] = true;
                    members.push_back(t1);
                    members.push_back(t2);
                    unsigned int y = third(t1, x, q);
                    strip.top.insert(strip.top.begin(), x);
                    strip.bottom.insert(strip.bottom.begin(), y);
                    strip.turned.insert(strip.turned.begin(), true);
                    continue;
                }

                return; // a single triangle on the left is left for another strip
            }
        }
    };

    ////////////////////////////////////////////////////////////////
    // Removal of T-junction vertices
    ////////////////////////////////////////////////////////////////
    //
    // The compiler splits terrain at T-junctions, which leaves vertices in the middle of flat
    // areas and fans of thin triangles. q3map merges coplanar terrain triangles with the same
    // shader into polygons before triangulating them again, and those extra vertices make it
    // create self touching polygons ("triangulation failed"). Vertices inside flat areas and
    // on straight borders are removed by collapsing them into a neighbour, but only where the
    // interpolated texture coordinates and colours stay the same, so what is drawn does not
    // change.

    template <typename DrawVertex>
    std::vector<double> vertex_attributes(const DrawVertex &vertex);

    template <>
    std::vector<double> vertex_attributes(const DrawVertex1 &vertex)
    {
        std::vector<double> attributes;
        attributes.push_back(vertex.st[0]);
        attributes.push_back(vertex.st[1]);
        for (int c = 0; c < 4; c++)
        {
            attributes.push_back((vertex.rgba >> (c * 8)) & 0xff);
        }
        return attributes;
    }

    template <>
    std::vector<double> vertex_attributes(const DrawVertex2 &vertex)
    {
        std::vector<double> attributes;
        attributes.push_back(vertex.uv[0]);
        attributes.push_back(vertex.uv[1]);
        attributes.push_back(vertex.st[0]);
        attributes.push_back(vertex.st[1]);
        for (int c = 0; c < 4; c++)
        {
            attributes.push_back((vertex.rgba >> (c * 8)) & 0xff);
        }
        return attributes;
    }

    const double TJ_PLANE_EPSILON = 0.2;      // distance of a vertex to the plane of a flat area (draw vertices are rounded)
    const double TJ_FACING_EPSILON = 0.5;     // min. dot product of the normal of a new triangle and the area's normal
    const double TJ_LINE_EPSILON = 0.3;       // distance of a vertex to a straight border (draw vertices are rounded)
    const double TJ_OUTSIDE_EPSILON = 0.01;   // barycentric tolerance for samples just outside a border moved by a collapse
    const double SLIVER_HEIGHT = 0.1;         // triangles thinner than this are not written
    const double TJ_MIN_AREA = 0.01;          // twice the area of the smallest triangle created
    const double TJ_ST_EPSILON = 0.001;       // allowed change of interpolated texture coordinates
    const double TJ_COLOR_EPSILON = 1.0;      // allowed change of interpolated colours (0-255)

    template <typename DrawVertex>
    class TJunctionRemover
    {
    public:
        TJunctionRemover(const DrawVertex *vertices, std::vector<IndexedTriangle> &triangles) :
            vertices(vertices),
            triangles(triangles),
            alive(triangles.size(), true)
        {
            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                for (int v = 0; v < 3; v++)
                {
                    incident[triangles[t].v[v]].push_back(t);
                }
            }
        }

        unsigned int run()
        {
            unsigned int removed = 0;
            bool changed = true;
            while (changed)
            {
                changed = false;
                std::vector<unsigned int> candidates;
                for (typename std::unordered_map<unsigned int, std::vector<unsigned int> >::const_iterator it = incident.begin(); it != incident.end(); ++it)
                {
                    candidates.push_back(it->first);
                }
                std::sort(candidates.begin(), candidates.end());

                for (size_t c = 0; c < candidates.size(); c++)
                {
                    if (collapse(candidates[c]))
                    {
                        removed++;
                        changed = true;
                    }
                }
            }

            std::vector<IndexedTriangle> result;
            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                if (alive[t])
                {
                    result.push_back(triangles[t]);
                }
            }
            triangles.swap(result);
            return removed;
        }

    private:
        const DrawVertex *vertices;
        std::vector<IndexedTriangle> &triangles;
        std::vector<bool> alive;
        std::unordered_map<unsigned int, std::vector<unsigned int> > incident;

        Position position(unsigned int v) const
        {
            return vertex_position(vertices[v]);
        }

        Vector triangle_cross(const IndexedTriangle &triangle) const
        {
            Position p0 = position(triangle.v[0]);
            return cross(position(triangle.v[1]) - p0, position(triangle.v[2]) - p0);
        }

        std::vector<unsigned int> live_incident(unsigned int v)
        {
            std::vector<unsigned int> &list = incident[v];
            std::vector<unsigned int> result;
            for (size_t i = 0; i < list.size(); i++)
            {
                if (alive[list[i]] && std::find(result.begin(), result.end(), list[i]) == result.end())
                {
                    result.push_back(list[i]);
                }
            }
            list = result;
            return result;
        }

        // 2D coordinates in the axis plane most parallel to the triangles
        static void project(const DrawVertex &vertex, int drop, double &x, double &y)
        {
            x = vertex.position[drop == 0 ? 1 : 0];
            y = vertex.position[drop == 2 ? 1 : 2];
        }

        // interpolated attributes at (x, y) if the point lies in one of the triangles
        bool interpolate(const std::vector<IndexedTriangle> &mesh, int drop, double x, double y, std::vector<double> &result) const
        {
            return interpolate(mesh, drop, x, y, result, -1e-6) || interpolate(mesh, drop, x, y, result, -TJ_OUTSIDE_EPSILON);
        }

        bool interpolate(const std::vector<IndexedTriangle> &mesh, int drop, double x, double y, std::vector<double> &result, double tolerance) const
        {
            for (size_t t = 0; t < mesh.size(); t++)
            {
                double tx[3], ty[3];
                for (int v = 0; v < 3; v++)
                {
                    project(vertices[mesh[t].v[v]], drop, tx[v], ty[v]);
                }
                double det = ((tx[1] - tx[0]) * (ty[2] - ty[0])) - ((tx[2] - tx[0]) * (ty[1] - ty[0]));
                if (fabs(det) < 1e-9)
                {
                    continue;
                }
                double px = x - tx[0], py = y - ty[0];
                double b1 = ((px * (ty[2] - ty[0])) - ((tx[2] - tx[0]) * py)) / det;
                double b2 = (((tx[1] - tx[0]) * py) - (px * (ty[1] - ty[0]))) / det;
                double b0 = 1.0 - b1 - b2;
                if (b0 < tolerance || b1 < tolerance || b2 < tolerance)
                {
                    continue;
                }

                std::vector<double> a0 = vertex_attributes(vertices[mesh[t].v[0]]);
                std::vector<double> a1 = vertex_attributes(vertices[mesh[t].v[1]]);
                std::vector<double> a2 = vertex_attributes(vertices[mesh[t].v[2]]);
                result.resize(a0.size());
                for (size_t a = 0; a < a0.size(); a++)
                {
                    result[a] = (b0 * a0[a]) + (b1 * a1[a]) + (b2 * a2[a]);
                }
                return true;
            }
            return false;
        }

        // the new triangles draw the same texture coordinates and colours as the old ones
        bool same_interpolation(const std::vector<IndexedTriangle> &before, const std::vector<IndexedTriangle> &after, const Vector &normal) const
        {
            int drop = 2;
            if (fabs(normal.x) >= fabs(normal.y) && fabs(normal.x) >= fabs(normal.z))
            {
                drop = 0;
            }
            else if (fabs(normal.y) >= fabs(normal.z))
            {
                drop = 1;
            }

            // sample both meshes on a barycentric grid of each triangle of either mesh
            const int STEPS = 4;
            const std::vector<IndexedTriangle> *meshes[2] = { &before, &after };
            for (int m = 0; m < 2; m++)
            {
                const std::vector<IndexedTriangle> &mesh = *meshes[m];
                for (size_t t = 0; t < mesh.size(); t++)
                {
                    double tx[3], ty[3];
                    for (int v = 0; v < 3; v++)
                    {
                        project(vertices[mesh[t].v[v]], drop, tx[v], ty[v]);
                    }
                    for (int i = 0; i <= STEPS; i++)
                    {
                        for (int j = 0; i + j <= STEPS; j++)
                        {
                            double b1 = (double) i / STEPS, b2 = (double) j / STEPS, b0 = 1.0 - b1 - b2;
                            double x = (b0 * tx[0]) + (b1 * tx[1]) + (b2 * tx[2]);
                            double y = (b0 * ty[0]) + (b1 * ty[1]) + (b2 * ty[2]);

                            std::vector<double> old_values, new_values;
                            if (!interpolate(before, drop, x, y, old_values) || !interpolate(after, drop, x, y, new_values))
                            {
                                // only the collapsed vertex itself may lie outside of the new area,
                                // on a straight border
                                if (m == 0 && (b0 == 1.0 || b1 == 1.0 || b2 == 1.0))
                                {
                                    continue;
                                }
                                return false;
                            }
                            for (size_t a = 0; a < old_values.size(); a++)
                            {
                                double epsilon = (a + 4 < old_values.size()) ? TJ_ST_EPSILON : TJ_COLOR_EPSILON;
                                if (fabs(old_values[a] - new_values[a]) > epsilon)
                                {
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }

        bool collapse(unsigned int v)
        {
            std::vector<unsigned int> fan = live_incident(v);
            if (fan.empty())
            {
                return false;
            }

            // all triangles around the vertex must lie in one plane (the plane of the largest one,
            // draw vertices are rounded) and face the same way
            Vector normal = triangle_cross(triangles[fan[0]]);
            for (size_t i = 1; i < fan.size(); i++)
            {
                Vector n = triangle_cross(triangles[fan[i]]);
                if (n.length() > normal.length())
                {
                    normal = n;
                }
            }
            normal /= normal.length();
            double distance = dot(position(v), normal);
            for (size_t i = 0; i < fan.size(); i++)
            {
                Vector n = triangle_cross(triangles[fan[i]]);
                if (dot(n, normal) <= 0.0)
                {
                    return false;
                }
                for (int k = 0; k < 3; k++)
                {
                    if (fabs(dot(position(triangles[fan[i]].v[k]), normal) - distance) > TJ_PLANE_EPSILON)
                    {
                        return false;
                    }
                }
            }

            // outgoing (v -> a) and incoming (b -> v) edges; unmatched ones are on the border
            std::vector<unsigned int> outgoing, incoming;
            for (size_t i = 0; i < fan.size(); i++)
            {
                const IndexedTriangle &triangle = triangles[fan[i]];
                for (int e = 0; e < 3; e++)
                {
                    if (triangle.v[e] == v)
                    {
                        outgoing.push_back(triangle.v[(e + 1) % 3]);
                        incoming.push_back(triangle.v[(e + 2) % 3]);
                    }
                }
            }

            std::vector<unsigned int> border_out, border_in, neighbours;
            for (size_t i = 0; i < outgoing.size(); i++)
            {
                if (std::count(outgoing.begin(), outgoing.end(), outgoing[i]) > 1 || std::count(incoming.begin(), incoming.end(), incoming[i]) > 1)
                {
                    return false; // not a simple fan
                }
                if (std::find(incoming.begin(), incoming.end(), outgoing[i]) == incoming.end())
                {
                    border_out.push_back(outgoing[i]);
                }
                if (std::find(outgoing.begin(), outgoing.end(), incoming[i]) == outgoing.end())
                {
                    border_in.push_back(incoming[i]);
                }
                neighbours.push_back(outgoing[i]);
            }

            std::vector<unsigned int> targets;
            if (border_out.empty() && border_in.empty())
            {
                targets = neighbours; // inside of a flat area
            }
            else if (border_out.size() == 1 && border_in.size() == 1)
            {
                // on a border: only if the border is straight there, the vertex then is a T-junction
                Position a = position(border_out[0]), b = position(border_in[0]), p = position(v);
                Vector ab = b - a;
                double length = ab.length();
                if (length < 0.001)
                {
                    return false;
                }
                double along = dot(p - a, ab) / length;
                if (along <= 0.0 || along >= length || cross(p - a, ab).length() / length > TJ_LINE_EPSILON)
                {
                    return false;
                }
                targets.push_back(border_out[0]);
                targets.push_back(border_in[0]);
            }
            else
            {
                return false;
            }

            // collapse into the neighbour which leaves the largest smallest triangle
            unsigned int best_target = 0;
            double best_area = -1.0;
            for (size_t i = 0; i < targets.size(); i++)
            {
                unsigned int u = targets[i];
                double smallest = 1e30;
                bool valid = true;
                std::vector<IndexedTriangle> before, after;
                for (size_t f = 0; f < fan.size() && valid; f++)
                {
                    IndexedTriangle triangle = triangles[fan[f]];
                    before.push_back(triangle);
                    if (triangle.v[0] == u || triangle.v[1] == u || triangle.v[2] == u)
                    {
                        continue; // removed by the collapse
                    }
                    for (int e = 0; e < 3; e++)
                    {
                        if (triangle.v[e] == v)
                        {
                            triangle.v[e] = u;
                        }
                    }
                    Vector n = triangle_cross(triangle);
                    double area = n.length();
                    if (area < TJ_MIN_AREA || dot(n / area, normal) < TJ_FACING_EPSILON)
                    {
                        valid = false;
                    }
                    smallest = std::min(smallest, area);
                    after.push_back(triangle);
                }
                if (valid && smallest > best_area && same_interpolation(before, after, normal))
                {
                    best_area = smallest;
                    best_target = u;
                }
            }
            if (best_area < 0.0)
            {
                return false;
            }

            for (size_t f = 0; f < fan.size(); f++)
            {
                IndexedTriangle &triangle = triangles[fan[f]];
                if (triangle.v[0] == best_target || triangle.v[1] == best_target || triangle.v[2] == best_target)
                {
                    alive[fan[f]] = false;
                    continue;
                }
                for (int e = 0; e < 3; e++)
                {
                    if (triangle.v[e] == v)
                    {
                        triangle.v[e] = best_target;
                    }
                }
                incident[best_target].push_back(fan[f]);
            }
            incident.erase(v);
            return true;
        }
    };

    ////////////////////////////////////////////////////////////////
    // Output
    ////////////////////////////////////////////////////////////////

    template <typename DrawVertex>
    void write_strip_patch(FILE *output, const DrawVertex *vertices, const QuadStrip &strip, const char *material, unsigned int contents, const Settings &settings, const Position &origin)
    {
        std::string name = map_texture_name(material, settings, settings.caulk_triangles);
        unsigned int columns = strip.top.size();

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( 2 %u %u 0 0 0 8 )\n(\n", name.c_str(), columns, contents);

        fprintf(output, "(");
        for (unsigned int c = 0; c < columns; c++)
        {
            write_vertex(output, vertices[strip.top[c]], settings, c < strip.turned.size() && strip.turned[c], origin);
        }
        fprintf(output, " )\n(");
        for (unsigned int c = 0; c < columns; c++)
        {
            write_vertex(output, vertices[strip.bottom[c]], settings, false, origin);
        }
        fprintf(output, " )\n)\n  }\n }\n");
    }

    template <typename DrawVertex>
    void write_triangle_mesh(FILE *output, const DrawVertex *vertices, const IndexedTriangle &triangle, const char *material, const Settings &settings, const Position &origin)
    {
        // CoD2+ mesh: a 2x2 grid with one collapsed corner (the existing, known working format)
        fprintf(output, " {\n  mesh\n  {\n");

        if (settings.map_layers && settings.map_version > 2)
        {
            fprintf(output, "layer \"Triangles\"\n");
        }

        if (settings.map_version > 2)
        {
            fprintf(output, "   toolFlags splitGeo;\n");
        }

        fprintf(output, "   %s\n", map_texture_name(material, settings, settings.caulk_triangles).c_str());
        fprintf(output, "   lightmap_gray\n   2 2 16 8\n   (\n");

        write_vertex(output, vertices[triangle.v[2]], settings, false, origin);
        write_vertex(output, vertices[triangle.v[2]], settings, false, origin);
        fprintf(output, "   )\n   (\n");
        write_vertex(output, vertices[triangle.v[1]], settings, false, origin);
        write_vertex(output, vertices[triangle.v[0]], settings, false, origin);

        fprintf(output, "   )\n  }\n }\n");
    }

    template <typename DrawVertex>
    void write_model_triangles(BSP_Handle *bsp, FILE *output, const Settings &settings, const Model &model, const BrushLookup &lookup, const Position &origin, unsigned int &written, unsigned int &skipped)
    {
        const DrawVertex *vertices = bsp->array<DrawVertex>(DRAWVERTICES);
        const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
        TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);

        unsigned int vertex_count = bsp->size(DRAWVERTICES);
        unsigned int triangle_count = bsp->size(DRAWINDICES);

        for (unsigned int s = model.trianglesoups_offset; s < model.trianglesoups_offset + model.trianglesoups_size && s < bsp->size(TRIANGLESOUPS); s++)
        {
            const TriangleSoup &soup = soups[s];
            if ((soup.triangle_length % 3) || (soup.triangle_offset % 3))
            {
                continue;
            }

            const char *material = material_name(bsp, soup.material_id);

            // vertices are split where normals differ; those are not written, so vertices which only
            // differ in their normal are welded to get longer strips (fewer patches)
            std::map<std::vector<unsigned int>, unsigned int> welded;

            std::vector<IndexedTriangle> triangles;
            for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
            {
                unsigned int t = (soup.triangle_offset / 3) + i;
                if (t >= triangle_count)
                {
                    break;
                }

                IndexedTriangle triangle;
                Position position[3];
                bool valid = true;
                for (int v = 0; v < 3; v++)
                {
                    triangle.v[v] = soup.vertex_offset + indices[t].vertex[v];
                    if (triangle.v[v] >= vertex_count)
                    {
                        valid = false;
                        break;
                    }
                    position[v] = vertex_position(vertices[triangle.v[v]]);
                    triangle.v[v] = welded.insert(std::make_pair(vertex_key(vertices[triangle.v[v]]), triangle.v[v])).first->second;
                }

                if (!valid || triangle.v[0] == triangle.v[1] || triangle.v[1] == triangle.v[2] || triangle.v[0] == triangle.v[2])
                {
                    continue;
                }

                // q3map aborts on degenerate (point or line) terrain triangles and fails to triangulate
                // merged polygons with slivers; they are invisible anyway
                double area = cross(position[1] - position[0], position[2] - position[0]).length();
                double longest = std::max((position[1] - position[0]).length(), std::max((position[2] - position[1]).length(), (position[0] - position[2]).length()));
                if (area < 0.001 || area / longest < SLIVER_HEIGHT)
                {
                    continue;
                }

                // brush faces are drawn as triangles too, the brushes already recreate them
                if (settings.map_brushes && lookup.on_brush_face(position, soup.material_id, bsp))
                {
                    skipped++;
                    continue;
                }

                triangles.push_back(triangle);
            }

            TJunctionRemover<DrawVertex>(vertices, triangles).run();

            if (settings.map_version == 1)
            {
                std::vector<QuadStrip> strips;
                StripBuilder(triangles).build(MAX_STRIP_COLUMNS, strips);
                for (size_t i = 0; i < strips.size(); i++)
                {
                    write_strip_patch(output, vertices, strips[i], material, material_contents(bsp, soup.material_id), settings, origin);
                }
            }
            else
            {
                for (size_t i = 0; i < triangles.size(); i++)
                {
                    write_triangle_mesh(output, vertices, triangles[i], material, settings, origin);
                }
            }
            written += triangles.size();
        }
    }
}

void write_map(BSP_Handle *bsp, const std::string &bsp_path, const std::string &bsp_name, const Settings &settings)
{
    printf("Writing map file...\n");

    std::string output_filename = bsp_path + bsp_name + ".map";
    FILE *output = fopen(output_filename.c_str(), "wb+");
    if (!output)
    {
        fprintf(stderr, "ERROR: Could not write to `%s'.\n", output_filename.c_str());
        return;
    }

    if (settings.map_version > 1)
    {
        fprintf(output, "iwmap 4\n");

        if (settings.map_version > 2)
        {
            fprintf(output, "\"000_Global\" flags  active\n\"The Map\" flags expanded\n");

            if (settings.map_layers)
            {
                fprintf(output, "\"Brushes\" flags expanded\n\"Brushes/Tools\" flags\n\"Triangles\" flags expanded\n\"Entities\" flags expanded\n\"Entities/Models\" flags\n\"Entities/Spawns\" flags\n");
            }
        }
    }

    unsigned int entity_i = 0;
    std::list<Entity> entities;
    std::map<int, Entity> brushmodels;

    if (bsp->size(ENTITIES))
    {
        map_prepare(bsp, output, entities, brushmodels);
    }

    if (bsp->size(MODELS))
    {
        // the world (model 0) and all brush models (doors, triggers, ...)
        map_brushes(bsp, output, settings, entity_i, brushmodels);
    }
    else
    {
        fprintf(stderr, "WARNING: the BSP has no models, no worldspawn written\n");
    }

    if ((settings.map_entities || settings.map_models || settings.map_spawns) && bsp->size(ENTITIES) > 1)
    {
        map_entities(bsp, output, settings, entity_i, entities);
    }

    fclose(output);
}

void map_prepare(BSP_Handle *bsp, FILE *output, std::list<Entity> &entities, std::map<int, Entity> &brushmodels)
{
    (void) output;

    printf("  Preparing...");
    retrieve_cursor_position();

    Entity *bsp_entities = bsp->array<Entity>(ENTITIES);
    brushmodels[0] = bsp_entities[0];

    unsigned int count = bsp->size(ENTITIES);
    for (unsigned int n = 1; n < count; n++)
    {
        if ((n % 64) == 0)
        {
            restore_cursor_position();
            printf("%3.1f%%", ceil(((float) n / count) * 1000.0f) / 10.0f);
        }

        Entity entity = bsp_entities[n];

        // lighting data written by the compiler
        entity.pairs.erase("gndLt");

        std::map<std::string, std::string>::iterator model = entity.pairs.find("model");
        if (model != entity.pairs.end() && !model->second.empty() && model->second[0] == '*')
        {
            int id = to_int(model->second.substr(1));
            entity.pairs.erase(model);
            brushmodels[id] = entity;
        }
        else
        {
            entities.push_back(entity);
        }
    }

    restore_cursor_position();
    printf("100.0%%\n");
}

void map_brushes(BSP_Handle *bsp, FILE *output, const Settings &settings, unsigned int &entity_i, std::map<int, Entity> &brushmodels)
{
    printf("  Brushes and triangles...");
    retrieve_cursor_position();

    bool have_brushes = bsp->size(BRUSHES) && bsp->size(BRUSHSIDES) && bsp->size(PLANES);
    bool have_triangles = bsp->size(TRIANGLESOUPS) && bsp->size(DRAWINDICES) && bsp->size(DRAWVERTICES);

    std::vector<unsigned int> offsets;
    if (have_brushes)
    {
        offsets = brushside_offsets(bsp);
        if (offsets.back() > bsp->size(BRUSHSIDES))
        {
            fprintf(stderr, "ERROR: the brushes refer to more brush sides than the BSP contains\n");
            have_brushes = false;
        }
    }

    unsigned int brush_total = 0, brush_failed = 0, side_dropped = 0;
    unsigned int triangles_written = 0, triangles_skipped = 0;

    Model *models = bsp->array<Model>(MODELS);
    unsigned int model_count = bsp->size(MODELS);

    std::vector<BrushPlane> planes;

    for (unsigned int m = 0; m < model_count; m++)
    {
        const Model &model = models[m];
        const Entity *entity = find_brushmodel(brushmodels, m);

        if (m > 0 && !entity)
        {
            fprintf(stderr, "WARNING: model *%u is not used by any entity, skipped\n", m);
            continue;
        }

        // brush models are stored relative to their origin
        Position origin = (m > 0) ? entity_origin(entity) : Position(0.0, 0.0, 0.0);
        bool has_origin = (m > 0) && (origin.x != 0.0 || origin.y != 0.0 || origin.z != 0.0);

        if (entity_i || settings.map_version > 1)
        {
            fprintf(output, "// entity %u\n", entity_i);
        }
        fprintf(output, "{\n");
        entity_i++;

        if (entity)
        {
            std::map<std::string, std::string>::const_iterator pair;
            for (pair = entity->pairs.begin(); pair != entity->pairs.end(); pair++)
            {
                fprintf(output, "\"%s\" \"%s\"\n", pair->first.c_str(), pair->second.c_str());
            }
        }

        unsigned int brush_i = 0;
        BrushLookup lookup;

        if (have_brushes && settings.map_brushes)
        {
            for (unsigned int b = model.brushes_offset; b < model.brushes_offset + model.brushes_size && b < bsp->size(BRUSHES); b++)
            {
                if ((b % 256) == 0)
                {
                    restore_cursor_position();
                    printf("%3.1f%%", ceil(((float) b / bsp->size(BRUSHES)) * 1000.0f) / 10.0f);
                }

                brush_planes(bsp, b, offsets, planes);
                if (planes.size() < 6)
                {
                    fprintf(stderr, "WARNING: brush %u has only %u sides, skipped\n", b, (unsigned int) planes.size());
                    brush_failed++;
                    continue;
                }
                lookup.add(planes);
                brush_total++;

                std::vector<Position> side_points;
                std::vector<unsigned int> side_materials;
                side_dropped += brush_faces(planes, side_points, side_materials);
                for (size_t i = 0; i < side_points.size(); i++)
                {
                    side_points[i] += origin;
                }

                if (side_materials.size() < 4)
                {
                    fprintf(stderr, "WARNING: brush %u has no volume (%u faces), skipped\n", b, (unsigned int) side_materials.size());
                    brush_failed++;
                    continue;
                }

                fprintf(output, "// brush %u\n{\n", brush_i);
                brush_i++;

                if (settings.map_layers && settings.map_version > 2)
                {
                    bool tool = true;
                    for (size_t i = 0; i < side_materials.size(); i++)
                    {
                        const char *name = material_name(bsp, side_materials[i]);
                        if (str_prefix("textures/common/", name))
                        {
                            name += strlen("textures/common/");
                        }
                        if (!tool_texture(name, settings.map_version))
                        {
                            tool = false;
                            break;
                        }
                    }
                    fprintf(output, tool ? "layer \"Brushes/Tools\"\n" : "layer \"Brushes\"\n");
                }

                for (size_t i = 0; i < side_materials.size(); i++)
                {
                    write_brush(output, side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2], brush_side_texture(bsp, side_materials[i]), settings, material_contents(bsp, side_materials[i]));
                }

                fprintf(output, "}\n");
            }

            // the compiler removes the origin brush and stores its center in the "origin" key;
            // put it back, so the brush model keeps rotating around the same point in the editor
            if (has_origin)
            {
                std::vector<BrushPlane> box(6);
                for (int i = 0; i < 6; i++)
                {
                    double sign = (i % 2) ? 1.0 : -1.0;
                    box[i].normal = Normal(i / 2 == 0 ? sign : 0.0, i / 2 == 1 ? sign : 0.0, i / 2 == 2 ? sign : 0.0);
                    box[i].distance = 4.0; // 8x8x8 units around the origin
                    box[i].material_id = 0;
                }

                std::vector<Position> box_points;
                std::vector<unsigned int> box_materials;
                brush_faces(box, box_points, box_materials);

                fprintf(output, "// brush %u\n{\n", brush_i);
                brush_i++;
                for (size_t i = 0; i < box_materials.size(); i++)
                {
                    write_brush(output, box_points[i * 3] + origin, box_points[i * 3 + 1] + origin, box_points[i * 3 + 2] + origin, "textures/common/origin", settings);
                }
                fprintf(output, "}\n");
            }
        }

        if (have_triangles && settings.map_triangles)
        {
            if (bsp->cod_version == 1)
            {
                write_model_triangles<DrawVertex1>(bsp, output, settings, model, lookup, origin, triangles_written, triangles_skipped);
            }
            else if (bsp->cod_version == 2)
            {
                write_model_triangles<DrawVertex2>(bsp, output, settings, model, lookup, origin, triangles_written, triangles_skipped);
            }
        }

        fprintf(output, "}\n");
    }

    restore_cursor_position();
    printf("100.0%%\n");

    printf("    %u brushes written, %u skipped, %u bevel / degenerate sides removed\n", brush_total - brush_failed, brush_failed, side_dropped);
    printf("    %u triangles written, %u skipped (part of a brush face)\n", triangles_written, triangles_skipped);
}

void map_triangles(BSP_Handle *bsp, FILE *output, const Settings &settings, unsigned int &entity_i)
{
    // triangles are written per model by map_brushes()
    (void) bsp;
    (void) output;
    (void) settings;
    (void) entity_i;
}

void map_entities(BSP_Handle *bsp, FILE *output, const Settings &settings, unsigned int &entity_i, std::list<Entity> &entities)
{
    printf("  Entities...");
    retrieve_cursor_position();

    unsigned int n = 1;
    std::list<Entity>::iterator entity;
    for (entity = entities.begin(); entity != entities.end(); entity++, n++)
    {
        restore_cursor_position();
        printf("%3.1f%%", ceil(((float) (n - 1) / entities.size()) * 1000.0f) / 10.0f);

        std::string classname;
        std::map<std::string, std::string>::iterator pair = (*entity).pairs.find("classname");
        if (pair != (*entity).pairs.end())
        {
            classname = pair->second;
        }

        bool is_model = (classname == "misc_model" || classname == "script_model");
        bool is_spawn = spawn_classname(classname.c_str(), settings.map_version);

        if ((is_model && !settings.map_models) || (is_spawn && !settings.map_spawns) || (!is_model && !is_spawn && !settings.map_entities))
        {
            continue;
        }

        if (entity_i || settings.map_version > 1)
        {
            fprintf(output, "// entity %u\n", entity_i);
        }
        fprintf(output, "{\n");
        entity_i++;

        if (settings.map_layers && settings.map_version > 2)
        {
            if (is_model)
            {
                fprintf(output, "layer \"Entities/Models\"\n");
            }
            else if (is_spawn)
            {
                fprintf(output, "layer \"Entities/Spawns\"\n");
            }
            else
            {
                fprintf(output, "layer \"Entities\"\n");
            }
        }

        for (pair = (*entity).pairs.begin(); pair != (*entity).pairs.end(); pair++)
        {
            fprintf(output, "\"%s\" \"%s\"\n", (*pair).first.c_str(), (*pair).second.c_str());
        }

        fprintf(output, "}\n");
    }

    restore_cursor_position();
    printf("100.0%%\n");
}
