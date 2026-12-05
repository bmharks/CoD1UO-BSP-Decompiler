#include "console.hpp"
#include "map.hpp"
#include "math.hpp"
#include "common.hpp"
#include "cod.hpp"
#include "texture_sizes.hpp"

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
    const unsigned int MAX_PATCH_SIZE = 16;    // max. rows / columns of a decompiled terrain patch (the original maps use up to 15)
    const unsigned int MIN_GRID_QUADS = 4;     // smaller quad grids are written as strips (fewer patches overall)
    const unsigned int CONTENTS_NONCOLLIDING = 4; // patch contents flag: drawn, but no collision surface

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
    unsigned int brush_faces(const std::vector<BrushPlane> &planes, std::vector<Position> &points, std::vector<unsigned int> &materials, std::vector<Winding> *windings = NULL)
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
            if (windings)
            {
                windings->push_back(winding);
            }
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
    // Spatial lookup of the patch collision surfaces (CoD1)
    ////////////////////////////////////////////////////////////////
    //
    // Only some of the original patches were solid: q3map adds every solid patch to a fixed size
    // collision table (MAX_MAP_PATCHCOLLIDES), and the original maps often relied on clip brushes
    // instead. The BSP keeps the collision surfaces of the solid patches (lumps 24-26): terrain
    // as triangles, curves as bezier control grids. A draw triangle collided in the original if
    // it lies on one of them.

    struct CollisionLookup
    {
        static const double CELL;
        static const double DISTANCE;     // max. distance of a draw triangle's center to the collision surface
        static const int CURVE_STEPS = 8; // tessellation of each 3 x 3 bezier block

        struct Triangle
        {
            Position p[3];
            unsigned int material_id;
        };

        std::vector<Triangle> triangles;
        std::unordered_map<long long, std::vector<unsigned int> > cells;
        bool available;

        CollisionLookup() :
            available(false)
        {
        }

        static long long cell(double value)
        {
            return (long long) floor(value / CELL);
        }

        void add(const Position &a, const Position &b, const Position &c, unsigned int material_id)
        {
            Triangle triangle;
            triangle.p[0] = a;
            triangle.p[1] = b;
            triangle.p[2] = c;
            triangle.material_id = material_id;

            unsigned int id = triangles.size();
            triangles.push_back(triangle);

            Position mins(std::min(a.x, std::min(b.x, c.x)), std::min(a.y, std::min(b.y, c.y)), std::min(a.z, std::min(b.z, c.z)));
            Position maxs(std::max(a.x, std::max(b.x, c.x)), std::max(a.y, std::max(b.y, c.y)), std::max(a.z, std::max(b.z, c.z)));
            for (long long x = cell(mins.x - DISTANCE); x <= cell(maxs.x + DISTANCE); x++)
                for (long long y = cell(mins.y - DISTANCE); y <= cell(maxs.y + DISTANCE); y++)
                    for (long long z = cell(mins.z - DISTANCE); z <= cell(maxs.z + DISTANCE); z++)
                        cells[BrushLookup::key(x, y, z)].push_back(id);
        }

        static Position bezier(const Position &a, const Position &b, const Position &c, double t)
        {
            return a * ((1.0 - t) * (1.0 - t)) + b * (2.0 * t * (1.0 - t)) + c * (t * t);
        }

        void build(BSP_Handle *bsp)
        {
            if (!bsp->exists(PATCHCOLLISIONS) || !bsp->exists(PATCHCOLLISIONVERTICES) || !bsp->exists(PATCHCOLLISIONINDICES))
            {
                return;
            }
            available = true;

            const PatchCollision *patches = bsp->array<PatchCollision>(PATCHCOLLISIONS);
            const PatchCollisionVertex *vertices = bsp->array<PatchCollisionVertex>(PATCHCOLLISIONVERTICES);
            const PatchCollisionIndex *indices = bsp->array<PatchCollisionIndex>(PATCHCOLLISIONINDICES);
            unsigned int vertex_count = bsp->size(PATCHCOLLISIONVERTICES);
            unsigned int index_count = bsp->size(PATCHCOLLISIONINDICES);

            for (unsigned int i = 0; i < bsp->size(PATCHCOLLISIONS); i++)
            {
                const PatchCollision &patch = patches[i];
                if (patch.flags == 1)
                {
                    // terrain: triangle list
                    if (patch.vertex_offset + patch.width > vertex_count || patch.index_offset + patch.height > index_count)
                    {
                        continue;
                    }
                    for (unsigned int j = 0; j + 2 < patch.height; j += 3)
                    {
                        Position p[3];
                        bool valid = true;
                        for (int v = 0; v < 3; v++)
                        {
                            unsigned int index = indices[patch.index_offset + j + v].vertex;
                            valid = valid && index < patch.width;
                            const float *position = vertices[patch.vertex_offset + (valid ? index : 0)].position;
                            p[v] = Position(position[0], position[1], position[2]);
                        }
                        if (valid)
                        {
                            add(p[0], p[1], p[2], patch.material_id);
                        }
                    }
                }
                else if (patch.flags == 0)
                {
                    // curve: width x height control points, row by row, made of 3 x 3 bezier blocks
                    unsigned int width = patch.width, height = patch.height;
                    if (width < 3 || height < 3 || !(width & 1) || !(height & 1) || patch.index_offset + width * height > vertex_count)
                    {
                        continue;
                    }
                    for (unsigned int r = 0; r + 2 < height; r += 2)
                    {
                        for (unsigned int c = 0; c + 2 < width; c += 2)
                        {
                            Position control[3][3];
                            for (int y = 0; y < 3; y++)
                            {
                                for (int x = 0; x < 3; x++)
                                {
                                    const float *position = vertices[patch.index_offset + (r + y) * width + c + x].position;
                                    control[y][x] = Position(position[0], position[1], position[2]);
                                }
                            }

                            Position grid[CURVE_STEPS + 1][CURVE_STEPS + 1];
                            for (int v = 0; v <= CURVE_STEPS; v++)
                            {
                                double tv = (double) v / CURVE_STEPS;
                                Position column[3];
                                for (int x = 0; x < 3; x++)
                                {
                                    column[x] = bezier(control[0][x], control[1][x], control[2][x], tv);
                                }
                                for (int u = 0; u <= CURVE_STEPS; u++)
                                {
                                    grid[v][u] = bezier(column[0], column[1], column[2], (double) u / CURVE_STEPS);
                                }
                            }

                            for (int v = 0; v < CURVE_STEPS; v++)
                            {
                                for (int u = 0; u < CURVE_STEPS; u++)
                                {
                                    add(grid[v][u], grid[v][u + 1], grid[v + 1][u], patch.material_id);
                                    add(grid[v + 1][u], grid[v][u + 1], grid[v + 1][u + 1], patch.material_id);
                                }
                            }
                        }
                    }
                }
            }
        }

        // squared distance of a point to a triangle
        static double distance_squared(const Position &point, const Triangle &triangle)
        {
            const Position &a = triangle.p[0], &b = triangle.p[1], &c = triangle.p[2];
            Vector ab = b - a, ac = c - a, ap = point - a;
            double d1 = dot(ab, ap), d2 = dot(ac, ap);
            if (d1 <= 0.0 && d2 <= 0.0) return dot(ap, ap);

            Vector bp = point - b;
            double d3 = dot(ab, bp), d4 = dot(ac, bp);
            if (d3 >= 0.0 && d4 <= d3) return dot(bp, bp);

            double vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
            {
                Vector d = ap - ab * (d1 / (d1 - d3));
                return dot(d, d);
            }

            Vector cp = point - c;
            double d5 = dot(ab, cp), d6 = dot(ac, cp);
            if (d6 >= 0.0 && d5 <= d6) return dot(cp, cp);

            double vb = d5 * d2 - d1 * d6;
            if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
            {
                Vector d = ap - ac * (d2 / (d2 - d6));
                return dot(d, d);
            }

            double va = d3 * d6 - d5 * d4;
            if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
            {
                Vector d = bp - (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
                return dot(d, d);
            }

            double denominator = 1.0 / (va + vb + vc);
            Vector d = ap - ab * (vb * denominator) - ac * (vc * denominator);
            return dot(d, d);
        }

        // true if the triangle lies on a collision surface of the same material (compared by name)
        bool collides(const Position triangle[3], unsigned int material_id, BSP_Handle *bsp) const
        {
            Position center = (triangle[0] + triangle[1] + triangle[2]) / 3.0;
            std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(BrushLookup::key(cell(center.x), cell(center.y), cell(center.z)));
            if (it == cells.end())
            {
                return false;
            }

            for (size_t i = 0; i < it->second.size(); i++)
            {
                const Triangle &candidate = triangles[it->second[i]];
                if (distance_squared(center, candidate) <= DISTANCE * DISTANCE &&
                    (candidate.material_id == material_id || !strcmp(material_name(bsp, candidate.material_id), material_name(bsp, material_id))))
                {
                    return true;
                }
            }
            return false;
        }
    };

    const double CollisionLookup::CELL = 256.0;
    const double CollisionLookup::DISTANCE = 1.0;

    ////////////////////////////////////////////////////////////////
    // Brush face texture alignment (CoD1)
    ////////////////////////////////////////////////////////////////
    //
    // q3map projects the texture of a brush face like Quake 3: the base axes (u, v) are picked by
    // the face normal, rotated, divided by the scale, and s = (dot(p, u') + shift x) / width,
    // t = (dot(p, v') + shift y) / height, width and height being the image size. The compiler
    // adds whole numbers to s and t per surface. The draw triangles of a face keep s and t, so
    // three of their vertices give the parameters back, if the image size is known.

    // q3map's base axes: normal, u, v
    const double TEXTURE_BASE_AXES[6][3][3] = {
        { { 0, 0, 1 }, { 1, 0, 0 }, { 0, -1, 0 } },  // floor
        { { 0, 0, -1 }, { 1, 0, 0 }, { 0, -1, 0 } }, // ceiling
        { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } },  // west wall
        { { -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } }, // east wall
        { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } },  // south wall
        { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } }  // north wall
    };

    const double TEXTURE_SHEAR_EPSILON = 0.01; // the projection has no shear; larger means not a brush face mapping
    const double TEXTURE_INLIER_TEXELS = 2.0;  // triangles predicted this well by the chosen mapping are part of it

    // the base axes q3map picks for a face normal: u along component sv, v along component tv
    struct TextureAxes
    {
        int sv, tv;
        double u_sign, v_sign;

        TextureAxes(const Normal &normal)
        {
            int best = 0;
            double best_dot = -1e9;
            for (int i = 0; i < 6; i++)
            {
                double d = normal.x * TEXTURE_BASE_AXES[i][0][0] + normal.y * TEXTURE_BASE_AXES[i][0][1] + normal.z * TEXTURE_BASE_AXES[i][0][2];
                if (d > best_dot)
                {
                    best_dot = d;
                    best = i;
                }
            }
            sv = tv = 0;
            for (int k = 0; k < 3; k++)
            {
                if (TEXTURE_BASE_AXES[best][1][k] != 0.0) sv = k;
                if (TEXTURE_BASE_AXES[best][2][k] != 0.0) tv = k;
            }
            u_sign = TEXTURE_BASE_AXES[best][1][sv];
            v_sign = TEXTURE_BASE_AXES[best][2][tv];
        }

        double x(const Position &p) const
        {
            return sv == 0 ? p.x : (sv == 1 ? p.y : p.z);
        }

        double y(const Position &p) const
        {
            return tv == 0 ? p.x : (tv == 1 ? p.y : p.z);
        }
    };

    // Texture parameters (shift x, shift y, rotation, scale x, scale y) from the linear mapping
    // s * width = linear[0] . (x, y, 1), t * height = linear[1] . (x, y, 1). False if it has
    // shear (not a brush face projection). The scale x is kept positive.
    bool texture_parameters(const double linear[2][3], const TextureAxes &axes, unsigned int width, unsigned int height, double parameters[5])
    {
        // s row: u_sign * (a, b) = (cos, sin) / scale x
        double length = sqrt(linear[0][0] * linear[0][0] + linear[0][1] * linear[0][1]);
        if (length < 1e-9)
        {
            return false;
        }
        double angle = atan2(linear[0][1] * axes.u_sign, linear[0][0] * axes.u_sign);
        double c = cos(angle), s = sin(angle);

        // t row: v_sign * (a, b) = (-sin, cos) / scale y
        double along = axes.v_sign * (-linear[1][0] * s + linear[1][1] * c);
        double across = axes.v_sign * (linear[1][0] * c + linear[1][1] * s);
        if (fabs(along) < 1e-9 || fabs(across / along) > TEXTURE_SHEAR_EPSILON)
        {
            return false;
        }

        double rotation = angle * 180.0 / M_PI;
        if (rotation < 0.0)
        {
            rotation += 360.0;
        }
        if (fabs(rotation - floor(rotation + 0.5)) < 0.0001) // only print noise: far from the origin small angles matter
        {
            rotation = floor(rotation + 0.5);
        }
        if (rotation >= 360.0)
        {
            rotation -= 360.0;
        }

        for (int k = 0; k < 2; k++)
        {
            double size = k ? height : width;
            double shift = fmod(linear[k][2], size);
            if (shift < 0.0)
            {
                shift += size;
            }
            shift = floor(shift * 100.0 + 0.5) / 100.0;
            if (shift >= size)
            {
                shift -= size;
            }
            parameters[k] = shift;
        }
        parameters[2] = rotation;
        parameters[3] = 1.0 / length;
        parameters[4] = 1.0 / along;
        return true;
    }

    // least squares solution of value = a * x + b * y + c
    bool fit_plane(const std::vector<double> &x, const std::vector<double> &y, const std::vector<double> &value, double result[3])
    {
        // normal equations, centered for precision
        size_t n = x.size();
        if (n < 3)
        {
            return false;
        }
        double mx = 0, my = 0, mv = 0;
        for (size_t i = 0; i < n; i++)
        {
            mx += x[i];
            my += y[i];
            mv += value[i];
        }
        mx /= n;
        my /= n;
        mv /= n;
        double sxx = 0, sxy = 0, syy = 0, sxv = 0, syv = 0;
        for (size_t i = 0; i < n; i++)
        {
            double dx = x[i] - mx, dy = y[i] - my, dv = value[i] - mv;
            sxx += dx * dx;
            sxy += dx * dy;
            syy += dy * dy;
            sxv += dx * dv;
            syv += dy * dv;
        }
        double det = sxx * syy - sxy * sxy;
        if (fabs(det) < 1e-9 * std::max(1.0, sxx * syy))
        {
            return false;
        }
        result[0] = (sxv * syy - syv * sxy) / det;
        result[1] = (syv * sxx - sxv * sxy) / det;
        result[2] = mv - result[0] * mx - result[1] * my;
        return true;
    }

    const double TEXTURE_SCALE_STEPS = 4096.0; // texture scales are snapped to multiples of 1 / this
    const double TEXTURE_CLEAN_TEXELS = 0.5;   // max. error of snapped parameters on the face

    // Fits the shift for the rotation and scale in parameters to the face vertices (x, y: base
    // axis coordinates; values: s * width, t * height); returns the largest error in texels.
    double fit_texture_shift(double parameters[5], const TextureAxes &axes, unsigned int width, unsigned int height, const std::vector<double> &x, const std::vector<double> &y, const std::vector<double> values[2])
    {
        double angle = parameters[2] * M_PI / 180.0;
        double c = cos(angle), s = sin(angle);
        // s * width = u_sign * (c * x + s * y) / scale x + shift x
        // t * height = v_sign * (-s * x + c * y) / scale y + shift y
        double rows[2][2] = {
            { axes.u_sign * c / parameters[3], axes.u_sign * s / parameters[3] },
            { -axes.v_sign * s / parameters[4], axes.v_sign * c / parameters[4] }
        };

        double error = 0.0;
        for (int k = 0; k < 2; k++)
        {
            double size = k ? height : width;
            double sum = 0.0;
            for (size_t i = 0; i < x.size(); i++)
            {
                sum += values[k][i] - rows[k][0] * x[i] - rows[k][1] * y[i];
            }
            double shift = x.empty() ? 0.0 : sum / x.size();
            for (size_t i = 0; i < x.size(); i++)
            {
                error = std::max(error, fabs(values[k][i] - rows[k][0] * x[i] - rows[k][1] * y[i] - shift));
            }

            shift = fmod(shift, size);
            if (shift < 0.0)
            {
                shift += size;
            }
            shift = floor(shift * 100.0 + 0.5) / 100.0;
            if (shift >= size)
            {
                shift -= size;
            }
            parameters[k] = shift;
        }
        return error;
    }

    const double EXACT_POINT_DISTANCE = 0.5; // draw vertices are rounded to about 0.25 units

    // the exact position of a (rounded) draw vertex of a face: the nearest corner of the face
    // winding, else the nearest point on an edge, else the vertex itself
    Position exact_face_point(const Position &point, const Winding &winding)
    {
        double best = EXACT_POINT_DISTANCE;
        Position result = point;
        bool found = false;
        for (size_t i = 0; i < winding.size(); i++)
        {
            double d = (winding[i] - point).length();
            if (d < best)
            {
                best = d;
                result = winding[i];
                found = true;
            }
        }
        if (found)
        {
            return result;
        }

        best = EXACT_POINT_DISTANCE;
        for (size_t i = 0; i < winding.size(); i++)
        {
            const Position &a = winding[i], &b = winding[(i + 1) % winding.size()];
            Vector edge = b - a;
            double length2 = dot(edge, edge);
            if (length2 <= 0.0)
            {
                continue;
            }
            double t = dot(point - a, edge) / length2;
            if (t < 0.0 || t > 1.0)
            {
                continue;
            }
            Position on_edge = a + edge * t;
            double d = (on_edge - point).length();
            if (d < best)
            {
                best = d;
                result = on_edge;
            }
        }
        return result;
    }

    // the draw triangles of a model's brush faces, with their texture mapping
    struct FaceTextureLookup
    {
        static const double CELL;

        struct Entry
        {
            Position p[3];
            float st[3][2];
            Normal normal;
            double distance;
            double area;
            unsigned int material_id;
            unsigned int width, height;
            double parameters[5]; // from this triangle alone (imprecise: positions are rounded)
            double linear[2][3];
        };

        std::vector<Entry> entries;
        std::unordered_map<long long, std::vector<unsigned int> > cells;

        static long long cell(double value)
        {
            return (long long) floor(value / CELL);
        }

        void build(BSP_Handle *bsp, const Model &model, TextureSizes &sizes)
        {
            const DrawVertex1 *vertices = bsp->array<DrawVertex1>(DRAWVERTICES);
            const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
            const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
            unsigned int vertex_count = bsp->size(DRAWVERTICES);
            unsigned int triangle_count = bsp->size(DRAWINDICES);

            for (unsigned int s = model.trianglesoups_offset; s < model.trianglesoups_offset + model.trianglesoups_size && s < bsp->size(TRIANGLESOUPS); s++)
            {
                const TriangleSoup &soup = soups[s];
                unsigned int width, height;
                if ((soup.triangle_length % 3) || (soup.triangle_offset % 3) || !sizes.get(material_name(bsp, soup.material_id), width, height))
                {
                    continue;
                }

                for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
                {
                    unsigned int t = (soup.triangle_offset / 3) + i;
                    if (t >= triangle_count)
                    {
                        break;
                    }

                    Entry entry;
                    bool valid = true;
                    for (int v = 0; v < 3 && valid; v++)
                    {
                        unsigned int index = soup.vertex_offset + indices[t].vertex[v];
                        valid = index < vertex_count;
                        if (valid)
                        {
                            entry.p[v] = vertex_position(vertices[index]);
                            entry.st[v][0] = vertices[index].st[0];
                            entry.st[v][1] = vertices[index].st[1];
                        }
                    }
                    if (!valid)
                    {
                        continue;
                    }

                    Normal normal = cross(entry.p[1] - entry.p[0], entry.p[2] - entry.p[0]);
                    double length = normal.length();
                    if (length < 0.01)
                    {
                        continue;
                    }
                    entry.normal = normal / length;
                    entry.distance = dot(entry.normal, entry.p[0]);
                    entry.area = 0.5 * length;
                    entry.material_id = soup.material_id;
                    entry.width = width;
                    entry.height = height;

                    TextureAxes axes(entry.normal);
                    std::vector<double> x(3), y(3), value(3);
                    for (int v = 0; v < 3; v++)
                    {
                        x[v] = axes.x(entry.p[v]);
                        y[v] = axes.y(entry.p[v]);
                    }
                    bool fitted = true;
                    for (int k = 0; k < 2 && fitted; k++)
                    {
                        for (int v = 0; v < 3; v++)
                        {
                            value[v] = entry.st[v][k] * (k ? height : width);
                        }
                        fitted = fit_plane(x, y, value, entry.linear[k]);
                    }
                    if (!fitted || !texture_parameters(entry.linear, axes, width, height, entry.parameters))
                    {
                        continue;
                    }

                    unsigned int id = entries.size();
                    entries.push_back(entry);
                    Position mins = entry.p[0], maxs = entry.p[0];
                    for (int v = 1; v < 3; v++)
                    {
                        mins = Position(std::min(mins.x, entry.p[v].x), std::min(mins.y, entry.p[v].y), std::min(mins.z, entry.p[v].z));
                        maxs = Position(std::max(maxs.x, entry.p[v].x), std::max(maxs.y, entry.p[v].y), std::max(maxs.z, entry.p[v].z));
                    }
                    for (long long cx = cell(mins.x - FACE_EPSILON); cx <= cell(maxs.x + FACE_EPSILON); cx++)
                        for (long long cy = cell(mins.y - FACE_EPSILON); cy <= cell(maxs.y + FACE_EPSILON); cy++)
                            for (long long cz = cell(mins.z - FACE_EPSILON); cz <= cell(maxs.z + FACE_EPSILON); cz++)
                                cells[BrushLookup::key(cx, cy, cz)].push_back(id);
                }
            }
        }

        // true if the point lies inside the convex polygon (in its plane)
        static bool inside(const Position &point, const Position *polygon, size_t count, const Normal &normal)
        {
            for (size_t i = 0; i < count; i++)
            {
                const Position &a = polygon[i], &b = polygon[(i + 1) % count];
                Vector edge = b - a;
                double length = edge.length();
                if (length > 0.0 && dot(cross(edge, point - a), normal) < -FACE_EPSILON * length)
                {
                    return false;
                }
            }
            return true;
        }

        // the texture parameters of a brush face, from the draw triangles on it (same plane and
        // material): the mapping covering most of the area is fitted to all its vertices
        bool find(const Winding &winding, const BrushPlane &plane, BSP_Handle *bsp, double parameters[5]) const
        {
            if (winding.size() < 3)
            {
                return false;
            }

            Position mins = winding[0], maxs = winding[0], center(0, 0, 0);
            for (size_t i = 0; i < winding.size(); i++)
            {
                mins = Position(std::min(mins.x, winding[i].x), std::min(mins.y, winding[i].y), std::min(mins.z, winding[i].z));
                maxs = Position(std::max(maxs.x, winding[i].x), std::max(maxs.y, winding[i].y), std::max(maxs.z, winding[i].z));
                center += winding[i];
            }
            center /= (double) winding.size();
            Normal winding_normal = cross(winding[1] - winding[0], winding[2] - winding[0]);
            for (size_t i = 3; dot(winding_normal, winding_normal) < 1e-6 && i < winding.size(); i++)
            {
                winding_normal = cross(winding[1] - winding[0], winding[i] - winding[0]);
            }

            // the draw triangles on the face
            std::set<unsigned int> seen;
            std::vector<unsigned int> candidates;
            for (long long cx = cell(mins.x); cx <= cell(maxs.x); cx++)
                for (long long cy = cell(mins.y); cy <= cell(maxs.y); cy++)
                    for (long long cz = cell(mins.z); cz <= cell(maxs.z); cz++)
                    {
                        std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(BrushLookup::key(cx, cy, cz));
                        if (it == cells.end())
                        {
                            continue;
                        }
                        for (size_t c = 0; c < it->second.size(); c++)
                        {
                            unsigned int id = it->second[c];
                            if (!seen.insert(id).second)
                            {
                                continue;
                            }
                            const Entry &entry = entries[id];
                            Position triangle_center = (entry.p[0] + entry.p[1] + entry.p[2]) / 3.0;
                            if (fabs(dot(entry.normal, plane.normal)) < 0.999 || fabs(dot(plane.normal, triangle_center) - plane.distance) > FACE_EPSILON)
                            {
                                continue;
                            }
                            if (entry.material_id != plane.material_id && strcmp(material_name(bsp, entry.material_id), material_name(bsp, plane.material_id)))
                            {
                                continue;
                            }
                            if (!inside(triangle_center, &winding[0], winding.size(), winding_normal) && !inside(center, entry.p, 3, entry.normal))
                            {
                                continue;
                            }
                            candidates.push_back(id);
                        }
                    }
            if (candidates.empty())
            {
                return false;
            }

            // the largest triangle of the mapping covering most of the area (coarse comparison:
            // single triangles give imprecise parameters)
            std::map<std::string, std::pair<double, unsigned int> > votes;
            for (size_t c = 0; c < candidates.size(); c++)
            {
                const Entry &entry = entries[candidates[c]];
                char key[128];
                snprintf(key, sizeof(key), "%.0f %.2f %.2f", fmod(entry.parameters[2] + 0.5, 360.0) - 0.5, entry.parameters[3], entry.parameters[4]);
                std::pair<double, unsigned int> &vote = votes.insert(std::make_pair(std::string(key), std::make_pair(0.0, candidates[c]))).first->second;
                vote.first += entry.area;
                if (entry.area > entries[vote.second].area)
                {
                    vote.second = candidates[c];
                }
            }
            double best_area = 0.0;
            unsigned int reference = candidates[0];
            for (std::map<std::string, std::pair<double, unsigned int> >::const_iterator it = votes.begin(); it != votes.end(); it++)
            {
                if (it->second.first > best_area)
                {
                    best_area = it->second.first;
                    reference = it->second.second;
                }
            }

            // all vertices of the triangles the mapping predicts, with the whole number the
            // compiler added to each surface removed, fitted together; repeated with a tighter
            // tolerance as the mapping gets more precise
            const Entry &ref = entries[reference];
            TextureAxes axes(plane.normal); // the axes q3map picks for the face as written (ties at 45 degrees)

            // draw vertices are rounded, but the compiler computed s and t at the exact positions:
            // far from the world origin the rounding error changes the fitted rotation a lot. Use
            // the exact face corners, or points on the face edges, where the vertices lie.
            std::vector<Position> exact;
            for (size_t c = 0; c < candidates.size(); c++)
            {
                const Entry &entry = entries[candidates[c]];
                for (int v = 0; v < 3; v++)
                {
                    exact.push_back(exact_face_point(entry.p[v], winding));
                }
            }

            double linear[2][3];
            memcpy(linear, ref.linear, sizeof(linear));
            const double tolerances[3] = { 16.0, TEXTURE_INLIER_TEXELS, 0.5 };
            bool fitted = false;
            std::vector<double> x, y, values[2];
            for (int pass = 0; pass < 3; pass++)
            {
                x.clear();
                y.clear();
                values[0].clear();
                values[1].clear();
                for (size_t c = 0; c < candidates.size(); c++)
                {
                    const Entry &entry = entries[candidates[c]];
                    if (entry.width != ref.width || entry.height != ref.height)
                    {
                        continue;
                    }

                    double offset[2] = { 0.0, 0.0 };
                    bool inlier = true;
                    for (int k = 0; k < 2 && inlier; k++)
                    {
                        double size = k ? ref.height : ref.width;
                        for (int v = 0; v < 3 && inlier; v++)
                        {
                            const Position &p = exact[c * 3 + v];
                            double predicted = linear[k][0] * axes.x(p) + linear[k][1] * axes.y(p) + linear[k][2];
                            double difference = entry.st[v][k] * size - predicted;
                            double whole = floor(difference / size + 0.5) * size;
                            if (v == 0)
                            {
                                offset[k] = whole;
                            }
                            // one whole number per triangle (one surface), and a small remainder
                            inlier = whole == offset[k] && fabs(difference - whole) < tolerances[pass];
                        }
                    }
                    if (!inlier)
                    {
                        continue;
                    }

                    for (int v = 0; v < 3; v++)
                    {
                        x.push_back(axes.x(exact[c * 3 + v]));
                        y.push_back(axes.y(exact[c * 3 + v]));
                        values[0].push_back(entry.st[v][0] * ref.width - offset[0]);
                        values[1].push_back(entry.st[v][1] * ref.height - offset[1]);
                    }
                }

                double refined[2][3];
                if (!fit_plane(x, y, values[0], refined[0]) || !fit_plane(x, y, values[1], refined[1]))
                {
                    break;
                }
                memcpy(linear, refined, sizeof(linear));
                fitted = true;
            }

            if (!fitted || !texture_parameters(linear, axes, ref.width, ref.height, parameters))
            {
                for (int k = 0; k < 5; k++)
                {
                    parameters[k] = ref.parameters[k];
                }
                return true;
            }

            // The fit is still imprecise (rounded positions, small faces), and mappers use whole
            // degrees and simple scales: take those if they reproduce the face, with the shift
            // fitted again (the rotation turns around the world origin, so a slightly different
            // angle needs a different shift)
            double clean[5];
            clean[2] = floor(parameters[2] + 0.5);
            if (clean[2] >= 360.0)
            {
                clean[2] -= 360.0;
            }
            clean[3] = floor(parameters[3] * TEXTURE_SCALE_STEPS + 0.5) / TEXTURE_SCALE_STEPS;
            clean[4] = floor(parameters[4] * TEXTURE_SCALE_STEPS + 0.5) / TEXTURE_SCALE_STEPS;
            if (clean[3] != 0.0 && clean[4] != 0.0 && fit_texture_shift(clean, axes, ref.width, ref.height, x, y, values) <= TEXTURE_CLEAN_TEXELS)
            {
                memcpy(parameters, clean, sizeof(clean));
            }
            return true;
        }
    };

    const double FaceTextureLookup::CELL = 256.0;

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

                // single triangle (p, x, q): a fan step, a quad with one corner repeated. Its other
                // triangle repeats a vertex and is dropped by q3map; its edges are edges of the real
                // triangle, so nothing new is connected. Either the top vertex stays, quad
                // (p, p | q, x) -> rung (p, x), or the bottom one, quad (p, x | q, q) -> rung (x, q);
                // take the one the strip can continue from.
                if (find(x, p) != NONE || find(q, x) == NONE)
                {
                    strip.top.push_back(p);
                    strip.bottom.push_back(x);
                }
                else
                {
                    strip.top.push_back(x);
                    strip.bottom.push_back(q);
                }
                strip.turned.push_back(false);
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

                // single triangle (x, p, q): a fan step, quad (p, p | x, q) -> rung (p, x) or
                // quad (x, p | q, q) -> rung (x, q)
                used[t2] = true;
                members.push_back(t2);
                if (find(p, x) != NONE || find(x, q) == NONE)
                {
                    strip.top.insert(strip.top.begin(), p);
                    strip.bottom.insert(strip.bottom.begin(), x);
                }
                else
                {
                    strip.top.insert(strip.top.begin(), x);
                    strip.bottom.insert(strip.bottom.begin(), q);
                }
                strip.turned.insert(strip.turned.begin(), false);
            }
        }
    };

    ////////////////////////////////////////////////////////////////
    // Quad grids (CoD1 terrain patches with any number of rows)
    ////////////////////////////////////////////////////////////////
    //
    // A patchTerrainDef3 is a grid of R x C vertices V[i][j]. Quad (i, j) has the corners
    // a = V[i][j], b = V[i][j+1], c = V[i+1][j], d = V[i+1][j+1] and is split into (a, b, c) and
    // (c, b, d), or, if the "turned" flag of V[i][j] is set, into (a, d, c) and (d, a, b).
    //
    // Grids are grown from a seed quad by whole rows and columns. The compiler stores the
    // triangles without the original grid order, so this works on the mesh: a row can be added
    // below a grid if every quad of it exists and the quads share their corners. Rows above and
    // columns left and right are added the same way after rotating the grid, which keeps the
    // winding of the triangles. Fewer, larger patches need less lightmap space and fewer patch
    // collision structures, and are closer to the original source map.

    struct QuadGrid
    {
        std::vector<std::vector<unsigned int> > rows; // vertex indices, rows[i][j] = V[i][j]
        std::vector<std::vector<bool> > turned;      // per quad, set when the grid is complete

        unsigned int height() const { return rows.size(); }
        unsigned int width() const { return rows.empty() ? 0 : rows[0].size(); }

        // rotations of the vertex grid (rotations keep the winding of the triangles)
        void rotate_clockwise() // the right column becomes the bottom row
        {
            std::vector<std::vector<unsigned int> > rotated(width(), std::vector<unsigned int>(height()));
            for (unsigned int i = 0; i < width(); i++)
            {
                for (unsigned int j = 0; j < height(); j++)
                {
                    rotated[i][j] = rows[height() - 1 - j][i];
                }
            }
            rows.swap(rotated);
        }

        void rotate_counterclockwise() // the left column becomes the bottom row
        {
            std::vector<std::vector<unsigned int> > rotated(width(), std::vector<unsigned int>(height()));
            for (unsigned int i = 0; i < width(); i++)
            {
                for (unsigned int j = 0; j < height(); j++)
                {
                    rotated[i][j] = rows[j][width() - 1 - i];
                }
            }
            rows.swap(rotated);
        }

        void rotate_half() // the top row becomes the bottom row
        {
            std::reverse(rows.begin(), rows.end());
            for (size_t i = 0; i < rows.size(); i++)
            {
                std::reverse(rows[i].begin(), rows[i].end());
            }
        }
    };

    class GridBuilder
    {
    public:
        // normals: one per triangle (not normalized), to keep both triangles of a quad facing the
        // same way (double-sided geometry has every triangle twice, with both windings)
        GridBuilder(const std::vector<IndexedTriangle> &triangles, const std::vector<Vector> &normals) :
            triangles(triangles),
            normals(normals),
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

        // grids of at least min_quads quads; the triangles of all other ones are returned in rest
        void build(unsigned int max_size, unsigned int min_quads, std::vector<QuadGrid> &grids, std::vector<IndexedTriangle> &rest)
        {
            // seeds: triangles with few neighbours (corners and borders of grids) first
            std::vector<std::pair<unsigned int, unsigned int> > order;
            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                unsigned int neighbours = 0;
                for (int e = 0; e < 3; e++)
                {
                    neighbours += edges.count(directed_edge(triangles[t].v[(e + 1) % 3], triangles[t].v[e])) != 0;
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

                // each edge of the seed triangle as the top edge of the first quad; keep the largest grid
                QuadGrid best;
                std::vector<unsigned int> best_members;
                for (int e = 0; e < 3; e++)
                {
                    QuadGrid grid;
                    std::vector<unsigned int> members;
                    std::vector<unsigned int> top;
                    top.push_back(triangles[t].v[e]);
                    top.push_back(triangles[t].v[(e + 1) % 3]);
                    grid.rows.push_back(top);

                    if (extend_down(grid, members))
                    {
                        grow(grid, members, max_size);
                    }

                    for (size_t m = 0; m < members.size(); m++)
                    {
                        used[members[m]] = false;
                    }
                    if (members.size() > best_members.size())
                    {
                        best = grid;
                        best_members = members;
                    }
                }

                if (best_members.size() >= 2 * min_quads)
                {
                    for (size_t m = 0; m < best_members.size(); m++)
                    {
                        used[best_members[m]] = true;
                    }
                    set_turned(best, best_members);
                    grids.push_back(best);
                }
            }

            for (unsigned int t = 0; t < triangles.size(); t++)
            {
                if (!used[t])
                {
                    rest.push_back(triangles[t]);
                }
            }
        }

    private:
        static const unsigned int NONE = 0xffffffff;

        const std::vector<IndexedTriangle> &triangles;
        const std::vector<Vector> &normals;
        std::vector<bool> used;
        std::unordered_map<unsigned long long, std::vector<unsigned int> > edges;

        // unused triangle containing the directed edge from -> to (facing like triangle "like")
        unsigned int find(unsigned int from, unsigned int to, unsigned int like = NONE) const
        {
            std::unordered_map<unsigned long long, std::vector<unsigned int> >::const_iterator it = edges.find(directed_edge(from, to));
            if (it != edges.end())
            {
                for (size_t i = 0; i < it->second.size(); i++)
                {
                    unsigned int t = it->second[i];
                    if (!used[t] && t != like && (like == NONE || dot(normals[t], normals[like]) > 0.0))
                    {
                        return t;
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

        // a triangle with its winding (rotated to start at the smallest index): double-sided
        // geometry has the same vertices in both windings
        static std::vector<unsigned int> winding_key(unsigned int a, unsigned int b, unsigned int c)
        {
            std::vector<unsigned int> key;
            if (a <= b && a <= c)
            {
                key.push_back(a); key.push_back(b); key.push_back(c);
            }
            else if (b <= a && b <= c)
            {
                key.push_back(b); key.push_back(c); key.push_back(a);
            }
            else
            {
                key.push_back(c); key.push_back(a); key.push_back(b);
            }
            return key;
        }

        // a quad is turned if it is not split into (a, b, c) and (c, b, d)
        void set_turned(QuadGrid &grid, const std::vector<unsigned int> &members) const
        {
            std::set<std::vector<unsigned int> > keys;
            for (size_t m = 0; m < members.size(); m++)
            {
                keys.insert(winding_key(triangles[members[m]].v[0], triangles[members[m]].v[1], triangles[members[m]].v[2]));
            }

            grid.turned.assign(grid.height() - 1, std::vector<bool>(grid.width() - 1, false));
            for (unsigned int i = 0; i + 1 < grid.height(); i++)
            {
                for (unsigned int j = 0; j + 1 < grid.width(); j++)
                {
                    grid.turned[i][j] = keys.count(winding_key(grid.rows[i][j], grid.rows[i][j + 1], grid.rows[i + 1][j])) == 0;
                }
            }
        }

        void grow(QuadGrid &grid, std::vector<unsigned int> &members, unsigned int max_size)
        {
            bool grown = true;
            while (grown)
            {
                grown = false;

                if (grid.width() < max_size)
                {
                    grid.rotate_clockwise();
                    grown |= extend_down(grid, members);
                    grid.rotate_counterclockwise();
                }
                if (grid.height() < max_size)
                {
                    grown |= extend_down(grid, members);
                }
                if (grid.width() < max_size)
                {
                    grid.rotate_counterclockwise();
                    grown |= extend_down(grid, members);
                    grid.rotate_clockwise();
                }
                if (grid.height() < max_size)
                {
                    grid.rotate_half();
                    grown |= extend_down(grid, members);
                    grid.rotate_half();
                }
            }
        }

        struct QuadOption
        {
            unsigned int c, d;   // new corners below a and b
            unsigned int t1, t2; // its triangles
        };

        // possible quads below the edge a -> b: the triangle with a -> b is (a, b, c) of a quad
        // split the default way, or (d, a, b) of a turned quad
        void quad_options(unsigned int a, unsigned int b, std::vector<QuadOption> &options) const
        {
            unsigned int t1 = find(a, b);
            if (t1 == NONE)
            {
                return;
            }
            unsigned int x = third(t1, a, b);

            QuadOption option;
            option.t1 = t1;

            // default: (a, b, x) + (x, b, d)
            option.t2 = find(x, b, t1);
            if (option.t2 != NONE)
            {
                option.c = x;
                option.d = third(option.t2, x, b);
                if (option.d != a)
                {
                    options.push_back(option);
                }
            }

            // turned: (x, a, b) + (a, x, c)
            option.t2 = find(a, x, t1);
            if (option.t2 != NONE)
            {
                option.d = x;
                option.c = third(option.t2, a, x);
                if (option.c != b)
                {
                    options.push_back(option);
                }
            }
        }

        // adds a row below the grid if every quad of it exists and neighbouring quads share corners
        bool extend_down(QuadGrid &grid, std::vector<unsigned int> &members)
        {
            const std::vector<unsigned int> &bottom = grid.rows.back();
            unsigned int quads = bottom.size() - 1;

            std::vector<std::vector<QuadOption> > options(quads);
            for (unsigned int j = 0; j < quads; j++)
            {
                quad_options(bottom[j], bottom[j + 1], options[j]);
                if (options[j].empty())
                {
                    return false;
                }
            }

            // depth first search for a consistent choice (default splits are tried first)
            std::vector<unsigned int> choice(quads, 0);
            unsigned int j = 0;
            while (true)
            {
                if (choice[j] >= options[j].size())
                {
                    if (j == 0)
                    {
                        return false;
                    }
                    choice[j] = 0;
                    j--;
                    choice[j]++;
                    continue;
                }

                const QuadOption &option = options[j][choice[j]];
                bool fits = (j == 0) || (options[j - 1][choice[j - 1]].d == option.c);
                for (unsigned int k = 0; k < j && fits; k++)
                {
                    const QuadOption &other = options[k][choice[k]];
                    fits = other.t1 != option.t1 && other.t1 != option.t2 && other.t2 != option.t1 && other.t2 != option.t2;
                }
                if (!fits)
                {
                    choice[j]++;
                    continue;
                }

                if (j + 1 == quads)
                {
                    break;
                }
                j++;
            }

            std::vector<unsigned int> row;
            for (j = 0; j < quads; j++)
            {
                const QuadOption &option = options[j][choice[j]];
                used[option.t1] = used[option.t2] = true;
                members.push_back(option.t1);
                members.push_back(option.t2);
                row.push_back(option.c);
            }
            row.push_back(options[quads - 1][choice[quads - 1]].d);
            grid.rows.push_back(row);
            return true;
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

    ////////////////////////////////////////////////////////////////
    // Lightmap sample size
    ////////////////////////////////////////////////////////////////
    //
    // The 6th value of a patchTerrainDef3 header is the lightmap sample size of the patch in world
    // units per texel (0: the compiler's -samplesize). The original maps use large values for
    // background terrain (e.g. 512 for tree cards in mp_foy); without them a decompiled map needs
    // far more lightmap space than the compiler has (MAX_MAP_LIGHTING). The size is measured from
    // the lightmap coordinates of the draw vertices (texels of a 512 x 512 lightmap).

    inline bool vertex_lightmap(const DrawVertex1 &vertex, double &u, double &v)
    {
        u = vertex.lightmap[0] * 512.0;
        v = vertex.lightmap[1] * 512.0;
        return true;
    }

    inline bool vertex_lightmap(const DrawVertex2 &, double &, double &)
    {
        return false; // not used for CoD2+ maps
    }

    // median of world units per lightmap texel over the edges of a soup's triangles (0: unknown)
    template <typename DrawVertex>
    double soup_sample_size(BSP_Handle *bsp, const TriangleSoup &soup)
    {
        const DrawVertex *vertices = bsp->array<DrawVertex>(DRAWVERTICES);
        const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
        unsigned int vertex_count = bsp->size(DRAWVERTICES);

        std::vector<double> ratios;
        for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
        {
            unsigned int t = (soup.triangle_offset / 3) + i;
            if (t >= bsp->size(DRAWINDICES))
            {
                break;
            }
            for (int e = 0; e < 3; e++)
            {
                unsigned int a = soup.vertex_offset + indices[t].vertex[e], b = soup.vertex_offset + indices[t].vertex[(e + 1) % 3];
                double ua, va, ub, vb;
                if (a >= vertex_count || b >= vertex_count || !vertex_lightmap(vertices[a], ua, va) || !vertex_lightmap(vertices[b], ub, vb))
                {
                    continue;
                }
                double world = (vertex_position(vertices[a]) - vertex_position(vertices[b])).length();
                double texels = sqrt(((ua - ub) * (ua - ub)) + ((va - vb) * (va - vb)));
                if (world > 32.0 && texels > 0.25)
                {
                    ratios.push_back(world / texels);
                }
            }
        }
        if (ratios.empty())
        {
            return 0.0;
        }
        std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2, ratios.end());
        return ratios[ratios.size() / 2];
    }

    // the most common sample size of all soups (weighted by triangles), i.e. the -samplesize the
    // map was compiled with
    template <typename DrawVertex>
    double map_sample_size(BSP_Handle *bsp)
    {
        std::map<unsigned int, unsigned int> histogram;
        const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
        for (unsigned int s = 0; s < bsp->size(TRIANGLESOUPS); s++)
        {
            double size = soup_sample_size<DrawVertex>(bsp, soups[s]);
            if (size > 0.0)
            {
                histogram[(unsigned int) (size / 8.0 + 0.5) * 8] += soups[s].triangle_length / 3;
            }
        }
        unsigned int best = 0, count = 0;
        for (std::map<unsigned int, unsigned int>::const_iterator it = histogram.begin(); it != histogram.end(); ++it)
        {
            if (it->second > count)
            {
                best = it->first;
                count = it->second;
            }
        }
        return best;
    }

    // the sample size to write for a soup: only where it is clearly coarser than the map's
    template <typename DrawVertex>
    unsigned int patch_sample_size(BSP_Handle *bsp, const TriangleSoup &soup, double map_size)
    {
        double size = soup_sample_size<DrawVertex>(bsp, soup);
        if (map_size <= 0.0 || size < 2.0 * map_size)
        {
            return 0;
        }
        return (unsigned int) (size / 8.0 + 0.5) * 8;
    }

    template <typename DrawVertex>
    void write_strip_patch(FILE *output, const DrawVertex *vertices, const QuadStrip &strip, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin)
    {
        std::string name = map_texture_name(material, settings, settings.caulk_triangles);
        unsigned int columns = strip.top.size();

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( 2 %u %u 0 0 %u 8 )\n(\n", name.c_str(), columns, contents, lightmap_sample_size);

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
    void write_grid_patch(FILE *output, const DrawVertex *vertices, const QuadGrid &grid, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin)
    {
        std::string name = map_texture_name(material, settings, settings.caulk_triangles);

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( %u %u %u 0 0 %u 8 )\n(\n", name.c_str(), grid.height(), grid.width(), contents, lightmap_sample_size);
        for (unsigned int i = 0; i < grid.height(); i++)
        {
            fprintf(output, "(");
            for (unsigned int j = 0; j < grid.width(); j++)
            {
                bool turned = i + 1 < grid.height() && j + 1 < grid.width() && grid.turned[i][j];
                write_vertex(output, vertices[grid.rows[i][j]], settings, turned, origin);
            }
            fprintf(output, " )\n");
        }
        fprintf(output, ")\n  }\n }\n");
    }

    // CoD1 terrain patches for a set of triangles: whole quad grids first, the remaining triangles
    // (single ones, irregular areas) as strips. Small grids are left to the strips: with fan steps
    // those chain irregular meshes (simplified boulders) into fewer patches than 1 x 1 grids would.
    template <typename DrawVertex>
    void write_patches(FILE *output, const DrawVertex *vertices, const std::vector<IndexedTriangle> &triangles, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin)
    {
        std::vector<QuadGrid> grids;
        std::vector<IndexedTriangle> rest;
        std::vector<Vector> normals;
        for (size_t i = 0; i < triangles.size(); i++)
        {
            Position p0 = vertex_position(vertices[triangles[i].v[0]]);
            normals.push_back(cross(vertex_position(vertices[triangles[i].v[1]]) - p0, vertex_position(vertices[triangles[i].v[2]]) - p0));
        }
        GridBuilder(triangles, normals).build(MAX_PATCH_SIZE, MIN_GRID_QUADS, grids, rest);
        for (size_t i = 0; i < grids.size(); i++)
        {
            write_grid_patch(output, vertices, grids[i], material, contents, lightmap_sample_size, settings, origin);
        }

        std::vector<QuadStrip> strips;
        StripBuilder(rest).build(MAX_PATCH_SIZE, strips);
        for (size_t i = 0; i < strips.size(); i++)
        {
            write_strip_patch(output, vertices, strips[i], material, contents, lightmap_sample_size, settings, origin);
        }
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
    void write_model_triangles(BSP_Handle *bsp, FILE *output, const Settings &settings, const Model &model, const BrushLookup &lookup, const CollisionLookup &collision, const Position &origin, unsigned int &written, unsigned int &skipped)
    {
        const DrawVertex *vertices = bsp->array<DrawVertex>(DRAWVERTICES);
        const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
        TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);

        unsigned int vertex_count = bsp->size(DRAWVERTICES);
        unsigned int triangle_count = bsp->size(DRAWINDICES);
        double map_size = (settings.map_version == 1) ? map_sample_size<DrawVertex>(bsp) : 0.0;

        for (unsigned int s = model.trianglesoups_offset; s < model.trianglesoups_offset + model.trianglesoups_size && s < bsp->size(TRIANGLESOUPS); s++)
        {
            const TriangleSoup &soup = soups[s];
            if ((soup.triangle_length % 3) || (soup.triangle_offset % 3))
            {
                continue;
            }

            const char *material = material_name(bsp, soup.material_id);
            unsigned int lightmap_sample_size = (settings.map_version == 1) ? patch_sample_size<DrawVertex>(bsp, soup, map_size) : 0;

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
                // triangles which did not collide in the original are written as separate,
                // non-colliding patches
                unsigned int contents = material_contents(bsp, soup.material_id);
                std::vector<IndexedTriangle> groups[2]; // colliding, non-colliding
                for (size_t i = 0; i < triangles.size(); i++)
                {
                    Position position[3];
                    for (int v = 0; v < 3; v++)
                    {
                        position[v] = vertex_position(vertices[triangles[i].v[v]]);
                    }
                    bool solid = !collision.available || collision.collides(position, soup.material_id, bsp);
                    groups[solid ? 0 : 1].push_back(triangles[i]);
                }

                for (int g = 0; g < 2; g++)
                {
                    write_patches(output, vertices, groups[g], material, g ? (contents | CONTENTS_NONCOLLIDING) : contents, lightmap_sample_size, settings, origin);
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

    // image sizes of the textures (CoD1), for the brush face texture alignment
    TextureSizes texture_sizes;
    if (settings.map_version == 1 && have_brushes && have_triangles && settings.map_brushes)
    {
        if (settings.game_path.empty())
        {
            fprintf(stderr, "WARNING: game_path is not set, brush textures are not aligned\n");
        }
        else if (!texture_sizes.load(settings.game_path))
        {
            fprintf(stderr, "WARNING: no texture images found in the .pk3 files of `%s', brush textures are not aligned\n", settings.game_path.c_str());
        }
    }
    unsigned int faces_aligned = 0, faces_unaligned = 0;

    // collision surfaces of the solid patches (CoD1), shared by all models
    CollisionLookup collision;
    if (settings.map_version == 1)
    {
        collision.build(bsp);
    }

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
        FaceTextureLookup face_textures;
        if (!texture_sizes.empty())
        {
            face_textures.build(bsp, model, texture_sizes);
        }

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
                std::vector<Winding> side_windings;
                side_dropped += brush_faces(planes, side_points, side_materials, &side_windings);

                // texture alignment, from the draw triangles of each face (before moving by the
                // origin: q3map projects brush model textures in model space)
                std::vector<std::vector<double> > side_textures(side_materials.size());
                for (size_t i = 0; i < side_materials.size() && !face_textures.entries.empty(); i++)
                {
                    BrushPlane plane;
                    plane.normal = map_plane_normal(side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2]);
                    plane.distance = dot(plane.normal, side_points[i * 3]);
                    plane.material_id = side_materials[i];
                    double parameters[5];
                    if (face_textures.find(side_windings[i], plane, bsp, parameters))
                    {
                        side_textures[i].assign(parameters, parameters + 5);
                        faces_aligned++;
                    }
                    else
                    {
                        faces_unaligned++;
                    }
                }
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
                    write_brush(output, side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2], brush_side_texture(bsp, side_materials[i]), settings, material_contents(bsp, side_materials[i]), side_textures[i].empty() ? NULL : &side_textures[i][0]);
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
                write_model_triangles<DrawVertex1>(bsp, output, settings, model, lookup, collision, origin, triangles_written, triangles_skipped);
            }
            else if (bsp->cod_version == 2)
            {
                write_model_triangles<DrawVertex2>(bsp, output, settings, model, lookup, collision, origin, triangles_written, triangles_skipped);
            }
        }

        fprintf(output, "}\n");
    }

    restore_cursor_position();
    printf("100.0%%\n");

    printf("    %u brushes written, %u skipped, %u bevel / degenerate sides removed\n", brush_total - brush_failed, brush_failed, side_dropped);
    if (!texture_sizes.empty())
    {
        printf("    %u brush faces with recovered texture alignment, %u without (not drawn, or image not found)\n", faces_aligned, faces_unaligned);
    }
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
