#include "console.hpp"
#include "map.hpp"
#include "math.hpp"
#include "common.hpp"
#include "cod.hpp"
#include "texture_sizes.hpp"

#include <set>
#include <memory>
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
    const double FACE_PARALLEL = 0.9;     // min. |dot| of a draw triangle's normal and the brush face's (rounded vertices tilt it)
    const double SNAP_EPSILON = 0.01;     // brush points closer than this to an integer are snapped
    const double SLIVER_FACE = 0.25;      // brush faces thinner than this are dropped (drop_sliver_faces): q3map derives
                                          // texture vectors from the triangle of the face's points, which must lie on the
                                          // face; on a face this thin it is a line for q3map (dminus1_b4: 0.16 failed)...
    const double SLIVER_FACE_GROWTH = 0.5; // ...if the brush grows by at most this without them
    const double DEGENERATE_GRID_TRIANGLE = 0.1; // a collision grid with a triangle thinner than this is not written (terrain_from_collision)
    const unsigned int MAX_MAP_DRAW_INDEXES = 0x80000; // q3map (UO)
    const double GRID_BUDGET = 0.9 * MAX_MAP_DRAW_INDEXES / 3; // drawn triangles the terrain grids may bring the map to
    const double GRID_BUDGET_ONE_CELL = 100000; // ...with map_portals = 0 (one cell: MAX_WINDINGS_PER_CELL seen from 97000)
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

    // The three points written for each sloped plane: brushes meeting on a sloped plane (the
    // two sides of a seam, one plane in the BSP) get the same points, reversed for the other
    // side, so q3map derives exactly the same plane for both. Points taken from each brush's own
    // face and rounded differ slightly, and the faces then overlap or leave a sliver along the
    // seam that q3map cannot triangulate. Cleared for each map.
    std::unordered_map<std::string, std::vector<Position> > shared_plane_points;
    const double SHARED_POINTS_REACH = 0.05; // how far outside the face shared points may be (rounding)

    // whether the shared points lie on the face (inside its winding, give or take
    // SHARED_POINTS_REACH). q3map derives a face's texture vectors from the triangle of its three
    // points and fails ("Degenerate triangle given to DeriveTextureVectors") when they are off the
    // face: points of another brush far away on the same plane (a row of glass panes), or a large
    // triangle around the face, did. Brushes meeting at a seam overlap there, so they still share.
    bool shared_points_on_face(const std::vector<Position> &points, const Winding &winding)
    {
        if (winding.size() < 3)
        {
            return false;
        }
        Vector area(0, 0, 0);
        for (size_t i = 1; i + 1 < winding.size(); i++)
        {
            area = area + cross(winding[i] - winding[0], winding[i + 1] - winding[0]);
        }
        double length = area.length();
        if (length <= 0.0)
        {
            return false;
        }
        Vector normal = area / length;
        for (size_t i = 0; i < points.size(); i++)
        {
            for (size_t e = 0; e < winding.size(); e++)
            {
                const Position &a = winding[e], &b = winding[(e + 1) % winding.size()];
                double edge = (b - a).length();
                // the distance of the point inside the edge's line (positive inside)
                if (edge > 0.0 && dot(cross(b - a, points[i] - a), normal) / edge < -SHARED_POINTS_REACH)
                {
                    return false;
                }
            }
        }
        return true;
    }

    std::string plane_key(const Normal &normal, double distance)
    {
        char key[128];
        snprintf(key, sizeof(key), "%.5f %.5f %.5f %.3f", normal.x + 0.0, normal.y + 0.0, normal.z + 0.0, distance + 0.0);
        return key;
    }

    // Moves a point of a plane by a few float steps to a position that is exact as a float and lies
    // on the plane (to about 1e-8 when two coordinates may move). Written with 4 decimals, or read as
    // floats by q3map, the points of a short face tilted its plane by more than q3map's normal
    // epsilon (1e-7 in the UO q3map): coincident brushes then gave q3map planes that it did not merge,
    // and slivers where they met (NN_LFMjump's glass panes, points 1.3 units apart). The point is then written
    // exactly. Whole-number coordinates are kept: there the point is a corner on the mapper's grid
    // planes, and two sloped planes through it must still meet on them (Old_City: moved 0.0027 off
    // x = 1704, two walls crossed beside the x = 1704 wall, a sliver q3map failed on).
    // exact_plane_points in settings.lua: off, the corners are written with 4 decimals (the 1965 batch
    // runs); the test script decompiles a map again with them on when q3map fails on it. Set per map.
    bool exact_plane_points = false;

    Position plane_exact_point(const Position &point, const BrushPlane &plane)
    {
        const int REACH = 32; // float steps tried on each free axis
        double c[3] = { point.x, point.y, point.z }, n[3] = { plane.normal.x, plane.normal.y, plane.normal.z };
        // the coordinate solved from the plane: the one not a whole number with the largest normal component
        int a = -1;
        for (int i = 0; i < 3; i++)
        {
            if (c[i] != floor(c[i]) && (a < 0 || fabs(n[i]) > fabs(n[a])))
            {
                a = i;
            }
        }
        if (a < 0 || fabs(n[a]) < 1e-6)
        {
            return point;
        }
        int b = (a + 1) % 3, e = (a + 2) % 3;
        // the float values tried for the other two coordinates, nearest first: a whole number only itself
        float steps[2][2 * REACH + 1];
        int counts[2];
        for (int axis = 0; axis < 2; axis++)
        {
            double value = c[axis == 0 ? b : e];
            float up = (float) value, down = up;
            steps[axis][0] = up;
            counts[axis] = (value == floor(value)) ? 1 : 2 * REACH + 1;
            for (int k = 1; 2 * k < counts[axis]; k++)
            {
                up = nextafterf(up, INFINITY);
                down = nextafterf(down, -INFINITY);
                steps[axis][2 * k - 1] = up;
                steps[axis][2 * k] = down;
            }
        }
        double best_error = 1e30, best[3] = { c[0], c[1], c[2] };
        for (int i = 0; i < counts[0] && best_error > 1e-9; i++)
        {
            for (int j = 0; j < counts[1] && best_error > 1e-9; j++)
            {
                float vb = steps[0][i], ve = steps[1][j];
                float solved = (float) ((plane.distance - n[b] * vb - n[e] * ve) / n[a]);
                // the float nearest the plane, and its neighbours (one of them may be closer)
                float tries[3] = { solved, nextafterf(solved, INFINITY), nextafterf(solved, -INFINITY) };
                for (int k = 0; k < 3; k++)
                {
                    double error = fabs(n[a] * tries[k] + n[b] * vb + n[e] * ve - plane.distance);
                    if (error < best_error)
                    {
                        best_error = error;
                        best[a] = tries[k];
                        best[b] = vb;
                        best[e] = ve;
                    }
                }
            }
        }
        return Position(best[0], best[1], best[2]);
    }

    // picks three points of the face winding that define the plane as accurately as possible,
    // ordered so that q3map derives the same (outward facing) normal
    bool plane_points(const Winding &winding, const BrushPlane &plane, Position points[3])
    {
        bool axial = fabs(plane.normal.x) > 0.99999 || fabs(plane.normal.y) > 0.99999 || fabs(plane.normal.z) > 0.99999;
        if (!axial)
        {
            std::unordered_map<std::string, std::vector<Position> >::const_iterator it = shared_plane_points.find(plane_key(plane.normal, plane.distance));
            if (it != shared_plane_points.end() && shared_points_on_face(it->second, winding))
            {
                points[0] = it->second[0];
                points[1] = it->second[1];
                points[2] = it->second[2];
                return true;
            }
            it = shared_plane_points.find(plane_key(plane.normal * -1.0, -plane.distance));
            if (it != shared_plane_points.end() && shared_points_on_face(it->second, winding))
            {
                points[0] = it->second[2];
                points[1] = it->second[1];
                points[2] = it->second[0];
                return true;
            }
        }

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

        // every corner of the face must stay on the snapped plane: a small turn of the plane moves
        // the far end of a long face (a tilt of 0.26 degrees moves a point 100 units away by 0.45),
        // which leaves tiny edges q3map cannot triangulate where the face meets its neighbours
        Normal snapped_normal = map_plane_normal(snapped[0], snapped[1], snapped[2]);
        bool intact = dot(snapped_normal, plane.normal) > 0.99999;
        double snapped_distance = dot(snapped_normal, snapped[0]);
        for (size_t i = 0; i < n && intact; i++)
        {
            intact = fabs(dot(snapped_normal, winding[i]) - snapped_distance) < 0.01;
        }
        if (intact)
        {
            for (int i = 0; i < 3; i++)
            {
                points[i] = snapped[i];
            }
        }
        // exact_plane_points: the points of sloped planes not on whole numbers are placed exactly on
        // the plane (on a small triangle the 4 decimals tilt the plane past q3map's normal epsilon,
        // NN_LFMjump). Off, the corners are written as they are: brushes meeting at a corner then pass
        // through the same written point. Each way some maps fail that the other compiles (q3map's
        // triangulation bug reacts to tiny changes), so the test script tries both.
        if (exact_plane_points && !axial)
        {
            for (int i = 0; i < 3; i++)
            {
                if (points[i].x != floor(points[i].x) || points[i].y != floor(points[i].y) || points[i].z != floor(points[i].z))
                {
                    points[i] = plane_exact_point(points[i], plane);
                }
            }
        }
        if (!axial)
        {
            shared_plane_points[plane_key(plane.normal, plane.distance)] = std::vector<Position>(points, points + 3);
        }
        return true;
    }

    bool same_plane(const Normal &normal1, double distance1, const Normal &normal2, double distance2)
    {
        return dot(normal1, normal2) > 0.9999 && fabs(distance1 - distance2) < 0.1;
    }

    // How far the brush grows beyond plane skip if that side is removed: the largest distance
    // to it of the corners of the brush made by the other planes. A far box is added, so a brush
    // left open (an axial side removed with nothing else bounding it there) grows by a lot.
    double growth_without(const std::vector<BrushPlane> &planes, const std::vector<bool> &keep, size_t skip)
    {
        std::vector<Normal> normals;
        std::vector<double> distances;
        for (size_t k = 0; k < planes.size(); k++)
        {
            if (k != skip && keep[k])
            {
                normals.push_back(planes[k].normal);
                distances.push_back(planes[k].distance);
            }
        }
        for (int axis = 0; axis < 3; axis++)
        {
            for (int sign = -1; sign <= 1; sign += 2)
            {
                Normal normal(axis == 0 ? sign : 0, axis == 1 ? sign : 0, axis == 2 ? sign : 0);
                normals.push_back(normal);
                distances.push_back(1048576.0);
            }
        }

        double growth = 0.0;
        for (size_t a = 0; a < normals.size(); a++)
            for (size_t b = a + 1; b < normals.size(); b++)
                for (size_t c = b + 1; c < normals.size(); c++)
                {
                    Vector bc = cross(normals[b], normals[c]);
                    double det = dot(normals[a], bc);
                    if (fabs(det) < 1e-9)
                    {
                        continue;
                    }
                    Vector p = (bc * distances[a] + cross(normals[c], normals[a]) * distances[b] + cross(normals[a], normals[b]) * distances[c]) / det;
                    bool inside = true;
                    for (size_t k = 0; k < normals.size() && inside; k++)
                    {
                        if (dot(normals[k], p) - distances[k] > 0.01)
                        {
                            inside = false;
                        }
                    }
                    if (inside)
                    {
                        growth = std::max(growth, dot(planes[skip].normal, p) - planes[skip].distance);
                    }
                }
        return growth;
    }

    // Computes the faces of a brush: a side is a face if its plane clipped by all other planes
    // leaves an area. The other sides are bevels added by the compiler (for collision) or
    // duplicates; they must not be written. Returns the number of removed sides.
    // drop_slivers: also removes faces thinner than SLIVER_FACE whose removal grows the brush by
    // at most SLIVER_FACE_GROWTH. q3map takes such a face for a line ("Degenerate triangle ...
    // given to DeriveTextureVectors"): dminus1_b4's 0.02 unit face still does with exact points.
    // slivers: counts the faces dropped that way (they are part of the number returned).
    unsigned int brush_faces(const std::vector<BrushPlane> &planes, std::vector<Position> &points, std::vector<unsigned int> &materials, std::vector<Winding> *windings = NULL, bool drop_slivers = false, unsigned int *slivers = NULL)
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

        // the slivers are dropped first, all of them, and the faces then computed from the sides
        // left: a bevel touching the brush only along an edge becomes a face where a dropped
        // sliver leaves room. Looked at before the drop, it was left out and the brush left open
        // (mp_desert_stormc2's door strip, brush 499: "node with unbounded volume" in q3map)
        if (drop_slivers)
        {
            for (size_t i = 0; i < planes.size(); i++)
            {
                if (!keep[i])
                {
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
                if (winding.size() < 3 || winding_area(winding) < 0.01)
                {
                    continue;
                }
                double longest = 0.0;
                for (size_t k = 0; k < winding.size(); k++)
                {
                    longest = std::max(longest, (winding[(k + 1) % winding.size()] - winding[k]).length());
                }
                if (longest > 0.0 && winding_area(winding) / longest < SLIVER_FACE && growth_without(planes, keep, i) <= SLIVER_FACE_GROWTH)
                {
                    keep[i] = false; // the faces after this one are computed without it, like q3map will
                    if (slivers)
                    {
                        (*slivers)++;
                    }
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
        std::unordered_map<long long, std::vector<Position> > corners; // brush corners, in 1 unit cells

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

            // the corners: the points of the face windings (as brush_faces computes them)
            for (size_t i = 0; i < planes.size(); i++)
            {
                Winding winding = base_winding(planes[i].normal, planes[i].distance);
                for (size_t j = 0; j < planes.size() && !winding.empty(); j++)
                {
                    if (j != i && !same_plane(planes[i].normal, planes[i].distance, planes[j].normal, planes[j].distance))
                    {
                        clip_winding(winding, planes[j].normal, planes[j].distance);
                    }
                }
                if (winding.size() < 3 || winding_area(winding) < 0.01)
                {
                    continue;
                }
                for (size_t k = 0; k < winding.size(); k++)
                {
                    Position corner(snap(winding[k].x), snap(winding[k].y), snap(winding[k].z));
                    std::vector<Position> &list = corners[key((long long) floor(corner.x), (long long) floor(corner.y), (long long) floor(corner.z))];
                    bool known = false;
                    for (size_t c = 0; c < list.size() && !known; c++)
                    {
                        known = (list[c] - corner).length() < 0.001;
                    }
                    if (!known)
                    {
                        list.push_back(corner);
                    }
                }
            }
        }

        // the brush corner nearest to the point within tolerance (on every axis), false for none;
        // a point already on a corner has none to move to
        bool nearest_corner(const Position &point, double tolerance, Position &result) const
        {
            double best = tolerance;
            bool found = false;
            long long x0 = (long long) floor(point.x), y0 = (long long) floor(point.y), z0 = (long long) floor(point.z);
            for (long long x = x0 - 1; x <= x0 + 1; x++)
                for (long long y = y0 - 1; y <= y0 + 1; y++)
                    for (long long z = z0 - 1; z <= z0 + 1; z++)
                    {
                        std::unordered_map<long long, std::vector<Position> >::const_iterator it = corners.find(key(x, y, z));
                        if (it == corners.end())
                        {
                            continue;
                        }
                        for (size_t c = 0; c < it->second.size(); c++)
                        {
                            const Position &corner = it->second[c];
                            double d = std::max(fabs(corner.x - point.x), std::max(fabs(corner.y - point.y), fabs(corner.z - point.z)));
                            if (d < 1e-6)
                            {
                                return false;
                            }
                            if (d <= best)
                            {
                                best = d;
                                result = corner;
                                found = true;
                            }
                        }
                    }
            return found;
        }

        // true if the point lies on a face of a brush with the given orientation and material
        bool point_on_face(const Position &point, const Normal &normal, unsigned int material_id, BSP_Handle *bsp) const
        {
            return brush_with_face(point, normal, material_id, bsp) >= 0;
        }

        // the brush (in the order they were added) with a face at the point, -1 for none
        int brush_with_face(const Position &point, const Normal &normal, unsigned int material_id, BSP_Handle *bsp) const
        {
            std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(key(cell(point.x), cell(point.y), cell(point.z)));
            if (it == cells.end())
            {
                return -1;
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
                    // the normal of a small or thin draw triangle can be tilted by its rounded
                    // vertices (0.25 over 2.5 units is 6 degrees); its points are on the plane anyway
                    else if (d >= -FACE_EPSILON && fabs(dot(plane.normal, normal)) > FACE_PARALLEL &&
                             (plane.material_id == material_id || !strcmp(material_name(bsp, plane.material_id), material_name(bsp, material_id))))
                    {
                        on_face = true;
                    }
                }

                if (inside && on_face)
                {
                    return (int) it->second[c];
                }
            }
            return -1;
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
    // Curves (CoD1 patchDef5)
    ////////////////////////////////////////////////////////////////
    //
    // The collision lumps keep the control grid of every solid curve of the original map, but not
    // the texture coordinates and vertex colours of its control points. q3map tessellates a curve
    // into draw triangles whose vertices carry the st and colour of their spot on the bezier
    // surface; those are linear in the control point values, so they are fitted (least squares)
    // from the draw triangles that lie on the curve. The covered triangles are then not written
    // as terrain. A curve whose triangles cannot be fitted exactly (texture seams, collapsed
    // control rows) is left as terrain.

    const unsigned int SURF_NODRAW = 0x80; // material surface flags

    struct Curve
    {
        unsigned int material_id;
        unsigned int width, height;      // as stored: height rows of width control points
        std::vector<Position> control;   // height * width
        std::vector<double> values;      // per control point: s, t, r, g, b, a
        int soup;                        // the soup it is written with; -1: not drawn
        bool skip;                       // drawn, but not fitted (left as terrain)
        std::vector<double> turns;       // per draw triangle: u, v of its middle, orientation of its texture (see folded)
    };

    class CurveSet
    {
    public:
        static const double TJUNCTION;  // max. distance of other vertices of its triangles (q3map adds
                                        // the vertices of surfaces that touch it to its edges)
        static const double TOLERANCE_ST;
        static const double CUT_DISTANCE; // max. distance of a brush cut vertex to the curve to be used
        static const double TWIST, BEND; // squared weights of the regularisation (see solve)
        static const double APPROXIMATE_ST;     // max. texture coordinate error of an approximate fit
        static const double APPROXIMATE_COLOUR; // max. colour error of an approximate fit // max. distance of an unconnected piece's texture coordinates to the fit  // max. snap of the parameters of a tessellation vertex
        static const double TOLERANCE_COLOUR;
        static const int GRID = 8;      // search steps per bezier block
        static const int CHANNELS = 6;

        std::vector<Curve> curves;
        std::unordered_map<unsigned int, std::vector<unsigned int> > soup_curves; // soup -> curves
        std::set<unsigned int> claimed;  // draw triangles (index into DRAWINDICES) of the curves
        unsigned int fitted, undrawn, skipped, approximated;
        bool approximate; // write curves that do not fit exactly with approximate texture coordinates

        CurveSet() :
            fitted(0),
            approximated(0),
            approximate(false),
            undrawn(0),
            skipped(0)
        {
        }

        static void weights(const Curve &curve, double u, double v, unsigned int index[9], double weight[9], double du[9] = NULL, double dv[9] = NULL)
        {
            int nu = (curve.width - 1) / 2, nv = (curve.height - 1) / 2;
            int bu = std::min((int) floor(u), nu - 1), bv = std::min((int) floor(v), nv - 1);
            bu = std::max(bu, 0);
            bv = std::max(bv, 0);
            double tu = u - bu, tv = v - bv;
            double wu[3] = { (1 - tu) * (1 - tu), 2 * tu * (1 - tu), tu * tu };
            double wv[3] = { (1 - tv) * (1 - tv), 2 * tv * (1 - tv), tv * tv };
            double gu[3] = { -2 * (1 - tu), 2 - 4 * tu, 2 * tu };
            double gv[3] = { -2 * (1 - tv), 2 - 4 * tv, 2 * tv };
            for (int y = 0; y < 3; y++)
            {
                for (int x = 0; x < 3; x++)
                {
                    index[y * 3 + x] = (2 * bv + y) * curve.width + 2 * bu + x;
                    weight[y * 3 + x] = wv[y] * wu[x];
                    if (du)
                    {
                        du[y * 3 + x] = wv[y] * gu[x];
                        dv[y * 3 + x] = gv[y] * wu[x];
                    }
                }
            }
        }

        static Position point(const Curve &curve, double u, double v, Vector *du = NULL, Vector *dv = NULL)
        {
            unsigned int index[9];
            double weight[9], wu[9], wv[9];
            weights(curve, u, v, index, weight, wu, wv);
            Position p(0, 0, 0);
            Vector a(0, 0, 0), b(0, 0, 0);
            for (int i = 0; i < 9; i++)
            {
                p = p + curve.control[index[i]] * weight[i];
                a = a + curve.control[index[i]] * wu[i];
                b = b + curve.control[index[i]] * wv[i];
            }
            if (du)
            {
                *du = a;
                *dv = b;
            }
            return p;
        }

        // a curve point, rounded as the compiler stores it, is the vertex
        static bool rounded(const Position &p, const Position &position)
        {
            return fabs(floor(p.x * 4.0 + 0.5) / 4.0 - position.x) < 1e-3 && fabs(floor(p.y * 4.0 + 0.5) / 4.0 - position.y) < 1e-3 &&
                   fabs(floor(p.z * 4.0 + 0.5) / 4.0 - position.z) < 1e-3;
        }

        // The compiler stores draw vertex positions rounded to 1/4 unit (every coordinate of the
        // curve vertices of Brooklyn is a multiple of 0.25), up to 0.22 units off the curve. A
        // tessellation vertex is therefore found exactly: the tessellation step (1/16 of a block)
        // near the located parameters whose curve point, rounded the same way, is the vertex.
        // Returns false if there is none (a vertex the compiler added on a triangle edge where
        // something cut the curve, or a tessellation that is not a power of two).
        static bool rounded_parameters(const Curve &curve, double raw_u, double raw_v, const Position &position, double &u, double &v)
        {
            const double STEP = 1.0 / 16.0;
            double nu = (curve.width - 1) / 2, nv = (curve.height - 1) / 2;
            double best = 1e30;
            for (int a = -2; a <= 2; a++)
            {
                for (int b = -2; b <= 2; b++)
                {
                    double cu = floor(raw_u / STEP + 0.5) * STEP + a * STEP, cv = floor(raw_v / STEP + 0.5) * STEP + b * STEP;
                    if (cu < -1e-9 || cv < -1e-9 || cu > nu + 1e-9 || cv > nv + 1e-9)
                    {
                        continue;
                    }
                    if (rounded(point(curve, cu, cv), position))
                    {
                        double distance = fabs(cu - raw_u) + fabs(cv - raw_v);
                        if (distance < best)
                        {
                            best = distance;
                            u = cu;
                            v = cv;
                        }
                    }
                }
            }
            return best < 1e30;
        }

        // the (u, v) parameters at which the curve passes through a point; several where the
        // curve touches itself (closed loops, collapsed control rows)
        static void locate(const Curve &curve, const Position &p, std::vector<std::pair<double, double> > &found)
        {
            found.clear();
            int nu = (curve.width - 1) / 2, nv = (curve.height - 1) / 2;
            int cu = nu * GRID + 1, cv = nv * GRID + 1;
            std::vector<double> distance(cu * cv);
            for (int i = 0; i < cu; i++)
            {
                for (int j = 0; j < cv; j++)
                {
                    Vector d = point(curve, (double) i / GRID, (double) j / GRID) - p;
                    distance[i * cv + j] = dot(d, d);
                }
            }
            for (int i = 0; i < cu && found.size() < 6; i++)
            {
                for (int j = 0; j < cv && found.size() < 6; j++)
                {
                    double d = distance[i * cv + j];
                    bool minimum = true;
                    for (int a = -1; a <= 1 && minimum; a++)
                    {
                        for (int b = -1; b <= 1; b++)
                        {
                            int x = i + a, y = j + b;
                            if ((a || b) && x >= 0 && y >= 0 && x < cu && y < cv && distance[x * cv + y] < d)
                            {
                                minimum = false;
                                break;
                            }
                        }
                    }
                    if (!minimum)
                    {
                        continue;
                    }

                    // Gauss-Newton
                    double u = (double) i / GRID, v = (double) j / GRID;
                    for (int it = 0; it < 12; it++)
                    {
                        Vector du, dv;
                        Vector f = point(curve, u, v, &du, &dv) - p;
                        double a11 = dot(du, du), a12 = dot(du, dv), a22 = dot(dv, dv);
                        double b1 = -dot(du, f), b2 = -dot(dv, f);
                        double det = a11 * a22 - a12 * a12;
                        double su, sv;
                        if (fabs(det) > 1e-12 * (a11 * a22 + 1e-30))
                        {
                            su = (b1 * a22 - b2 * a12) / det;
                            sv = (a11 * b2 - a12 * b1) / det;
                        }
                        else if (a11 + a22 > 1e-12)
                        {
                            // degenerate direction: step along the gradient only
                            su = b1 / (a11 + a22);
                            sv = b2 / (a11 + a22);
                        }
                        else
                        {
                            break;
                        }
                        u = std::max(0.0, std::min((double) nu, u + su));
                        v = std::max(0.0, std::min((double) nv, v + sv));
                        if (fabs(su) + fabs(sv) < 1e-9)
                        {
                            break;
                        }
                    }
                    if ((point(curve, u, v) - p).length() > TJUNCTION)
                    {
                        continue;
                    }
                    bool duplicate = false;
                    for (size_t k = 0; k < found.size(); k++)
                    {
                        duplicate = duplicate || (fabs(found[k].first - u) + fabs(found[k].second - v) < 1e-3);
                    }
                    if (!duplicate)
                    {
                        found.push_back(std::make_pair(u, v));
                    }
                }
            }
        }

        struct Sample
        {
            double u, v;           // the parameters of the vertex
            double raw_u, raw_v;   // as located
            Position position;
            double value[CHANNELS];
            bool tessellated;      // see on_grid
            bool bent;             // a brush cut vertex where the curve bends (see tessellation_steps)

            // a vertex of the tessellation, at its exact parameters (see rounded_parameters). The
            // compiler also adds vertices where brushes cut the curve, on the straight edges of
            // the triangles, with the values interpolated along the edge: exact where the curve
            // is straight (a pipe through a wall), off the curve and its values where it bends.
            bool on_grid() const
            {
                return tessellated;
            }
        };

        // least squares control point values; a weak regularisation decides the points the
        // triangles do not (flat directions are tessellated without their middle points)
        static void solve(const Curve &curve, const std::vector<Sample> &samples, std::vector<double> &result)
        {
            unsigned int n = curve.width * curve.height;
            std::vector<double> matrix(n * n, 0.0), rhs(n * CHANNELS, 0.0);
            for (size_t s = 0; s < samples.size(); s++)
            {
                unsigned int index[9];
                double weight[9];
                weights(curve, samples[s].u, samples[s].v, index, weight);
                for (int a = 0; a < 9; a++)
                {
                    for (int b = 0; b < 9; b++)
                    {
                        matrix[index[a] * n + index[b]] += weight[a] * weight[b];
                    }
                    for (int c = 0; c < CHANNELS; c++)
                    {
                        rhs[index[a] * CHANNELS + c] += weight[a] * samples[s].value[c];
                    }
                }
            }

            // texture coordinates usually follow the rows and columns separately (s along one,
            // t along the other): no twist. Weaker, each point is pulled to the middle of its
            // neighbours, which decides what the twist leaves open (a column without vertices).
            for (unsigned int y = 0; y < curve.height; y++)
            {
                for (unsigned int x = 0; x < curve.width; x++)
                {
                    if (x + 1 < curve.width && y + 1 < curve.height)
                    {
                        unsigned int index[4] = { y * curve.width + x, y * curve.width + x + 1, (y + 1) * curve.width + x, (y + 1) * curve.width + x + 1 };
                        double row[4] = { 1.0, -1.0, -1.0, 1.0 };
                        for (int a = 0; a < 4; a++)
                        {
                            for (int b = 0; b < 4; b++)
                            {
                                matrix[index[a] * n + index[b]] += TWIST * row[a] * row[b];
                            }
                        }
                    }
                    for (int direction = 0; direction < 2; direction++)
                    {
                        unsigned int index[3];
                        if (direction == 0 && x >= 1 && x + 1 < curve.width)
                        {
                            index[0] = y * curve.width + x - 1; index[1] = y * curve.width + x; index[2] = y * curve.width + x + 1;
                        }
                        else if (direction == 1 && y >= 1 && y + 1 < curve.height)
                        {
                            index[0] = (y - 1) * curve.width + x; index[1] = y * curve.width + x; index[2] = (y + 1) * curve.width + x;
                        }
                        else
                        {
                            continue;
                        }
                        double row[3] = { -0.5, 1.0, -0.5 };
                        for (int a = 0; a < 3; a++)
                        {
                            for (int b = 0; b < 3; b++)
                            {
                                matrix[index[a] * n + index[b]] += BEND * row[a] * row[b];
                            }
                        }
                    }
                }
            }
            for (unsigned int i = 0; i < n; i++)
            {
                matrix[i * n + i] += 1e-13;
            }

            // Gaussian elimination with partial pivoting
            for (unsigned int col = 0; col < n; col++)
            {
                unsigned int pivot = col;
                for (unsigned int r = col + 1; r < n; r++)
                {
                    if (fabs(matrix[r * n + col]) > fabs(matrix[pivot * n + col]))
                    {
                        pivot = r;
                    }
                }
                if (pivot != col)
                {
                    for (unsigned int k = 0; k < n; k++)
                    {
                        std::swap(matrix[col * n + k], matrix[pivot * n + k]);
                    }
                    for (int c = 0; c < CHANNELS; c++)
                    {
                        std::swap(rhs[col * CHANNELS + c], rhs[pivot * CHANNELS + c]);
                    }
                }
                double diagonal = matrix[col * n + col];
                for (unsigned int r = col + 1; r < n; r++)
                {
                    double factor = matrix[r * n + col] / diagonal;
                    if (factor == 0.0)
                    {
                        continue;
                    }
                    for (unsigned int k = col; k < n; k++)
                    {
                        matrix[r * n + k] -= factor * matrix[col * n + k];
                    }
                    for (int c = 0; c < CHANNELS; c++)
                    {
                        rhs[r * CHANNELS + c] -= factor * rhs[col * CHANNELS + c];
                    }
                }
            }
            result.assign(n * CHANNELS, 0.0);
            for (int r = (int) n - 1; r >= 0; r--)
            {
                for (int c = 0; c < CHANNELS; c++)
                {
                    double sum = rhs[r * CHANNELS + c];
                    for (unsigned int k = r + 1; k < n; k++)
                    {
                        sum -= matrix[r * n + k] * result[k * CHANNELS + c];
                    }
                    result[r * CHANNELS + c] = sum / matrix[r * n + r];
                }
            }
        }

        static void evaluate(const Curve &curve, const std::vector<double> &values, double u, double v, double out[CHANNELS])
        {
            unsigned int index[9];
            double weight[9];
            weights(curve, u, v, index, weight);
            for (int c = 0; c < CHANNELS; c++)
            {
                out[c] = 0.0;
                for (int i = 0; i < 9; i++)
                {
                    out[c] += weight[i] * values[index[i] * CHANNELS + c];
                }
            }
        }

        // the fit reproduces the vertices; with range, it also stays within their values
        // q3map subdivides each bezier block evenly, in steps of 1 / 2^k (per column of blocks
        // in u, per row in v), and rounds the positions to 1/4 unit. A vertex the compiler added
        // where a brush cut the curve can still round to a step of 1/16 near it (Brooklyn's
        // ducts: tessellated in halves, with cut vertices taken for u = 2.0625, 2.3125, ...).
        // Each step is on every row (column) of the tessellation, a cut vertex taken for one
        // is not: a finer level counts if its new steps hold, on average, at least half as many
        // vertices as the steps of the coarser one. Vertices off the steps of their block are
        // brush cut vertices (see Sample::on_grid), at their located parameters. A vertex off the step whose neighbouring step rounds to it
        // as well (a small curve: steps 1/4 unit apart) is put on that step.
        static void tessellation_steps(const Curve &curve, std::vector<std::pair<unsigned int, std::vector<Sample> > > &pieces)
        {
            int blocks[2] = { (int) (curve.width - 1) / 2, (int) (curve.height - 1) / 2 };
            std::vector<int> levels[2];
            for (int d = 0; d < 2; d++)
            {
                for (int block = 0; block < blocks[d]; block++)
                {
                    int on[5] = { 0, 0, 0, 0, 0 }, total = 0, all = 0; // on steps of 1 / 2^k
                    for (size_t pi = 0; pi < pieces.size(); pi++)
                    {
                        for (size_t i = 0; i < pieces[pi].second.size(); i++)
                        {
                            const Sample &sample = pieces[pi].second[i];
                            double t = (d == 0) ? sample.u : sample.v;
                            if (t < block - 1e-9 || t > block + 1 + 1e-9)
                            {
                                continue;
                            }
                            all++;
                            if (!sample.tessellated)
                            {
                                continue;
                            }
                            total++;
                            for (int k = 0; k <= 4; k++)
                            {
                                on[k] += on_step(t, k);
                            }
                        }
                    }
                    // the finest level k whose new steps (2^(k-1) of them) hold, on average, at least half
                    // as many vertices as the coarser steps (2^(k-1) + 1 of them; a level between can
                    // be empty where part of the block is not drawn)
                    int level = 0;
                    for (int k = 1; k <= 4; k++)
                    {
                        int added = on[k] - on[k - 1];
                        if (added > 0 && 2.0 * added / (1 << (k - 1)) >= (double) on[k - 1] / ((1 << (k - 1)) + 1))
                        {
                            level = k;
                        }
                    }
                    // not known (-1) where most vertices do not round to a step: the compiler did not
                    // round this curve as assumed, or tessellated it more finely
                    levels[d].push_back((total * 2 > all) ? level : -1);
                }
            }

            for (size_t pi = 0; pi < pieces.size(); pi++)
            {
                std::vector<Sample> &piece = pieces[pi].second;
                for (size_t i = 0; i < piece.size(); i++)
                {
                    Sample &sample = piece[i];
                    for (int d = 0; d < 2 && sample.tessellated; d++)
                    {
                        double t = (d == 0) ? sample.u : sample.v;
                        int level = levels[d][block_of(t, blocks[d])];
                        if (level < 0 || on_step(t, level))
                        {
                            continue;
                        }
                        // the nearest step that rounds to the vertex, if any
                        double scaled = t * (1 << level), best = 1e30;
                        for (int side = -1; side <= 1; side += 2)
                        {
                            double step = (side < 0 ? floor(scaled) : ceil(scaled)) / (1 << level);
                            Position p = (d == 0) ? point(curve, step, sample.v) : point(curve, sample.u, step);
                            if (rounded(p, sample.position) && fabs(step - t) < best)
                            {
                                best = fabs(step - t);
                                (d == 0 ? sample.u : sample.v) = step;
                            }
                        }
                        if (best == 1e30)
                        {
                            sample.tessellated = false;
                            sample.u = sample.raw_u;
                            sample.v = sample.raw_v;
                        }
                    }
                }

                // a brush cut vertex lies on a triangle edge: along u where its v is a step, along v
                // where its u is one, else across; its values are those of the curve only where the
                // curve is straight along that edge, else only approximately
                for (size_t i = 0; i < piece.size(); i++)
                {
                    Sample &sample = piece[i];
                    if (!sample.tessellated)
                    {
                        int bu = block_of(sample.u, blocks[0]), bv = block_of(sample.v, blocks[1]);
                        // (where a block has no tessellation vertex, its steps are not known)
                        bool u_step = levels[0][bu] < 0 || on_step(sample.u, levels[0][bu]), v_step = levels[1][bv] < 0 || on_step(sample.v, levels[1][bv]);
                        sample.bent = (!v_step && !straight(curve, 1, bv)) || (!u_step && !straight(curve, 0, bu));
                    }
                }
            }
        }

        // the texture of the fit folds over where the drawn one does not: in the middle of a draw
        // triangle, the orientation of the fit's (s, t) over (u, v) is the other way round than
        // the triangle's own (V2's poles, 2 units across, where wrongly joined pieces gave s
        // running back and forth around the pole, and q3map failed to triangulate it). Brooklyn's
        // ducts have their texture mirrored on opposite sides, drawn so too, which is kept.
        // Orientations below a tenth of the largest drawn one are noise (a texture stretched to
        // a line).
        static bool folded(const Curve &curve, const std::vector<double> &values)
        {
            double largest = 0.0;
            for (size_t i = 2; i < curve.turns.size(); i += 3)
            {
                largest = std::max(largest, fabs(curve.turns[i]));
            }
            for (size_t i = 0; i + 2 < curve.turns.size(); i += 3)
            {
                unsigned int index[9];
                double weight[9], du[9], dv[9];
                weights(curve, curve.turns[i], curve.turns[i + 1], index, weight, du, dv);
                double su = 0, sv = 0, tu = 0, tv = 0;
                for (int k = 0; k < 9; k++)
                {
                    su += du[k] * values[index[k] * CHANNELS];
                    sv += dv[k] * values[index[k] * CHANNELS];
                    tu += du[k] * values[index[k] * CHANNELS + 1];
                    tv += dv[k] * values[index[k] * CHANNELS + 1];
                }
                double turn = su * tv - sv * tu, drawn = curve.turns[i + 2];
                if (fabs(turn) > 0.1 * largest && fabs(drawn) > 0.1 * largest && (turn > 0) != (drawn > 0))
                {
                    return true;
                }
            }
            return false;
        }

        static bool on_step(double t, int level)
        {
            double scaled = t * (1 << level);
            return fabs(scaled - floor(scaled + 0.5)) < 1e-6;
        }

        static int block_of(double t, int blocks)
        {
            return std::max(0, std::min((int) floor(t), blocks - 1));
        }

        // every row (d = 0) or column (d = 1) of the control points of the block is a straight
        // line with its middle point halfway
        static bool straight(const Curve &curve, int d, int block)
        {
            int lines = (d == 0) ? curve.height : curve.width;
            for (int line = 0; line < lines; line++)
            {
                const Position *p[3];
                for (int k = 0; k < 3; k++)
                {
                    int along = 2 * block + k;
                    p[k] = &curve.control[(d == 0) ? line * curve.width + along : along * curve.width + line];
                }
                if (((*p[0] + *p[2]) * 0.5 - *p[1]).length() > 0.01)
                {
                    return false;
                }
            }
            return true;
        }

        // the value of what solve minimises, for one channel
        static double objective(const Curve &curve, const std::vector<Sample> &samples, const std::vector<double> &values, int c)
        {
            double sum = 0.0;
            for (size_t s = 0; s < samples.size(); s++)
            {
                double out[CHANNELS];
                evaluate(curve, values, samples[s].u, samples[s].v, out);
                sum += (out[c] - samples[s].value[c]) * (out[c] - samples[s].value[c]);
            }
            unsigned int w = curve.width;
            for (unsigned int y = 0; y < curve.height; y++)
            {
                for (unsigned int x = 0; x < w; x++)
                {
                    double value = values[(y * w + x) * CHANNELS + c];
                    if (x + 1 < w && y + 1 < curve.height)
                    {
                        double twist = value - values[(y * w + x + 1) * CHANNELS + c] - values[((y + 1) * w + x) * CHANNELS + c] + values[((y + 1) * w + x + 1) * CHANNELS + c];
                        sum += TWIST * twist * twist;
                    }
                    if (x >= 1 && x + 1 < w)
                    {
                        double bend = value - 0.5 * (values[(y * w + x - 1) * CHANNELS + c] + values[(y * w + x + 1) * CHANNELS + c]);
                        sum += BEND * bend * bend;
                    }
                    if (y >= 1 && y + 1 < curve.height)
                    {
                        double bend = value - 0.5 * (values[((y - 1) * w + x) * CHANNELS + c] + values[((y + 1) * w + x) * CHANNELS + c]);
                        sum += BEND * bend * bend;
                    }
                    sum += 1e-13 * value * value;
                }
            }
            return sum;
        }

        // the whole-texture shift of a piece that shares no vertex with the ones fitted so far
        // (the compiler cut the curve apart, or left parts out): the one that fits them together
        // best. The minimum of the fit is a quadratic function of the shift, so three fits find
        // it; where the vertices leave it open (the piece is in other bezier blocks), the
        // regularisation decides, which joins the texture coordinates smoothly.
        static void joining_shift(const Curve &curve, const std::vector<Sample> &samples, const std::vector<Sample> &added, double shift[2])
        {
            std::vector<double> values;
            solve(curve, samples, values);
            double base[2] = { 0, 0 };
            for (int c = 0; c < 2; c++)
            {
                for (size_t i = 0; i < added.size(); i++)
                {
                    double out[CHANNELS];
                    evaluate(curve, values, added[i].u, added[i].v, out);
                    base[c] += added[i].value[c] - out[c];
                }
                base[c] = floor(base[c] / added.size() + 0.5);
            }
            double energy[3][2];
            for (int k = 0; k < 3; k++)
            {
                std::vector<Sample> combined(samples);
                for (size_t i = 0; i < added.size(); i++)
                {
                    combined.push_back(added[i]);
                    for (int c = 0; c < 2; c++)
                    {
                        combined.back().value[c] -= base[c] + k - 1;
                    }
                }
                solve(curve, combined, values);
                for (int c = 0; c < 2; c++)
                {
                    energy[k][c] = objective(curve, combined, values, c);
                }
            }
            for (int c = 0; c < 2; c++)
            {
                // (where the curvature drowns in the rounding errors of the energies, the
                // prediction stays)
                double curvature = energy[0][c] - 2 * energy[1][c] + energy[2][c];
                double offset = (curvature > 1e-9 * energy[1][c]) ? 0.5 * (energy[0][c] - energy[2][c]) / curvature : 0.0;
                shift[c] = base[c] + floor(offset + 0.5);
            }
        }

        // the compiler shifts the texture coordinates of each surface by whole textures; the
        // pieces are joined from the largest outwards, each shifted to the ones joined so far by
        // a vertex they share. A piece that shares no vertex with them (the compiler cut the curve
        // apart, or left parts out) is joined by joining_shift, the largest first. A piece that
        // does not fit (within the tolerances) is left out, and rejected is set.
        static void join(const Curve &curve, const std::vector<std::pair<unsigned int, std::vector<Sample> > > &pieces, double tolerance_st, double tolerance_colour, bool with_bent,
                         std::vector<Sample> &samples, std::vector<unsigned int> &accepted, bool &rejected)
        {
            std::vector<bool> done(pieces.size(), false);
            bool progress = true, unshared = true;
            while (progress)
            {
                progress = false;
                size_t largest = pieces.size();
                for (size_t pi = 0; unshared && pi < pieces.size(); pi++)
                {
                    if (!done[pi] && (largest == pieces.size() || pieces[pi].second.size() > pieces[largest].second.size()))
                    {
                        largest = pi;
                    }
                }
                for (size_t pi = 0; pi < pieces.size(); pi++)
                {
                    if (done[pi] || (unshared && pi != largest))
                    {
                        continue;
                    }
                    std::vector<Sample> added;
                    for (size_t i = 0; i < pieces[pi].second.size(); i++)
                    {
                        if (with_bent || !pieces[pi].second[i].bent)
                        {
                            added.push_back(pieces[pi].second[i]);
                        }
                    }
                    if (added.empty())
                    {
                        done[pi] = true;
                        progress = true;
                        accepted.push_back(pieces[pi].first);
                        continue;
                    }
                    double shift[2] = { 0, 0 };
                    bool shared = samples.empty();
                    for (size_t i = 0; i < added.size() && !shared; i++)
                    {
                        for (size_t j = 0; j < samples.size(); j++)
                        {
                            // the same vertex (not the other side of the seam of a closed curve)
                            if ((added[i].position - samples[j].position).length() < 0.01 && fabs(added[i].u - samples[j].u) + fabs(added[i].v - samples[j].v) < 0.1)
                            {
                                shift[0] = floor(added[i].value[0] - samples[j].value[0] + 0.5);
                                shift[1] = floor(added[i].value[1] - samples[j].value[1] + 0.5);
                                shared = true;
                                break;
                            }
                        }
                    }
                    if (!shared && unshared)
                    {
                        joining_shift(curve, samples, added, shift);
                        shared = true;
                    }
                    if (!shared)
                    {
                        continue;
                    }
                    for (size_t i = 0; i < added.size(); i++)
                    {
                        added[i].value[0] -= shift[0];
                        added[i].value[1] -= shift[1];
                    }
                    done[pi] = true;
                    progress = true;

                    std::vector<Sample> combined(samples);
                    combined.insert(combined.end(), added.begin(), added.end());
                    std::vector<double> values;
                    solve(curve, combined, values);
                    if (!fits(curve, combined, values, false, tolerance_st, tolerance_colour))
                    {
                        // without the vertices of brush cuts where the curve bends (see
                        // Sample::on_grid); a piece of only those joins without being fitted
                        combined = samples;
                        for (size_t i = 0; i < added.size(); i++)
                        {
                            if (added[i].on_grid())
                            {
                                combined.push_back(added[i]);
                            }
                        }
                        if (combined.size() == samples.size())
                        {
                            accepted.push_back(pieces[pi].first);
                            continue;
                        }
                        solve(curve, combined, values);
                    }
                    if (!fits(curve, combined, values, false, tolerance_st, tolerance_colour))
                    {
                        rejected = true;
                        continue;
                    }
                    samples.swap(combined);
                    accepted.push_back(pieces[pi].first);
                }
                if (unshared)
                {
                    unshared = false; // the joined piece may share vertices with the rest
                }
                else if (!progress && std::find(done.begin(), done.end(), false) != done.end())
                {
                    unshared = true;
                    progress = true;
                }
            }
        }

        static bool fits(const Curve &curve, const std::vector<Sample> &samples, const std::vector<double> &values, bool range,
                         double tolerance_st = TOLERANCE_ST, double tolerance_colour = TOLERANCE_COLOUR)
        {
            // between the triangles' vertices the values stay in their range (where the vertices do
            // not decide the parameters, e.g. nearly collapsed curves, the fit can run away)
            double low[CHANNELS], high[CHANNELS];
            for (int c = 0; c < CHANNELS; c++)
            {
                low[c] = 1e30;
                high[c] = -1e30;
                for (size_t s = 0; s < samples.size(); s++)
                {
                    low[c] = std::min(low[c], samples[s].value[c]);
                    high[c] = std::max(high[c], samples[s].value[c]);
                }
                double margin = (c < 2) ? 0.1 * (high[c] - low[c]) + 0.05 : 4.0;
                low[c] -= margin;
                high[c] += margin;
            }
            int nu = (curve.width - 1) / 2, nv = (curve.height - 1) / 2;
            if (!range)
            {
                nu = nv = 0;
            }
            std::vector<bool> covered(nu * nv, false); // bezier blocks with vertices
            for (size_t s = 0; range && s < samples.size(); s++)
            {
                int bu = std::max(0, std::min((int) floor(samples[s].u), nu - 1)), bv = std::max(0, std::min((int) floor(samples[s].v), nv - 1));
                covered[bv * nu + bu] = true;
            }
            for (int i = 0; range && i <= nu * GRID; i++)
            {
                for (int j = 0; j <= nv * GRID; j++)
                {
                    int bu = std::min(i / GRID, nu - 1), bv = std::min(j / GRID, nv - 1);
                    if (!covered[bv * nu + bu])
                    {
                        continue;
                    }
                    double out[CHANNELS];
                    evaluate(curve, values, (double) i / GRID, (double) j / GRID, out);
                    for (int c = 0; c < CHANNELS; c++)
                    {
                        if (out[c] < low[c] || out[c] > high[c])
                        {
                            return false;
                        }
                    }
                }
            }

            for (size_t s = 0; s < samples.size(); s++)
            {
                double out[CHANNELS];
                evaluate(curve, values, samples[s].u, samples[s].v, out);
                for (int c = 0; c < CHANNELS; c++)
                {
                    if (fabs(out[c] - samples[s].value[c]) > (c < 2 ? tolerance_st : tolerance_colour))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        struct Component
        {
            unsigned int soup;
            std::vector<unsigned int> triangles; // index into DRAWINDICES
            Position mins, maxs;
            bool claimed;
        };

        static std::string lower(const char *text)
        {
            std::string result(text);
            for (size_t i = 0; i < result.size(); i++)
            {
                result[i] = tolower(result[i]);
            }
            return result;
        }

        static unsigned int find(std::unordered_map<unsigned int, unsigned int> &parent, unsigned int x)
        {
            std::unordered_map<unsigned int, unsigned int>::iterator it = parent.find(x);
            if (it == parent.end())
            {
                parent[x] = x;
                return x;
            }
            while (parent[x] != x)
            {
                parent[x] = parent[parent[x]];
                x = parent[x];
            }
            return x;
        }

        void build(BSP_Handle *bsp)
        {
            if (!bsp->exists(PATCHCOLLISIONS) || !bsp->exists(PATCHCOLLISIONVERTICES))
            {
                return;
            }
            const PatchCollision *patches = bsp->array<PatchCollision>(PATCHCOLLISIONS);
            const PatchCollisionVertex *points = bsp->array<PatchCollisionVertex>(PATCHCOLLISIONVERTICES);
            unsigned int point_count = bsp->size(PATCHCOLLISIONVERTICES);
            for (unsigned int i = 0; i < bsp->size(PATCHCOLLISIONS); i++)
            {
                const PatchCollision &patch = patches[i];
                if (patch.flags != 0 || patch.width < 3 || patch.height < 3 || !(patch.width & 1) || !(patch.height & 1) || patch.index_offset + patch.width * patch.height > point_count)
                {
                    continue;
                }
                Curve curve;
                curve.material_id = patch.material_id;
                curve.width = patch.width;
                curve.height = patch.height;
                curve.soup = -1;
                curve.skip = false;
                for (unsigned int k = 0; k < patch.width * patch.height; k++)
                {
                    const float *p = points[patch.index_offset + k].position;
                    curve.control.push_back(Position(p[0], p[1], p[2]));
                }
                curves.push_back(curve);
            }
            if (curves.empty())
            {
                return;
            }

            // the draw triangles, in connected pieces (one tessellated curve shares its vertices)
            const DrawVertex1 *vertices = bsp->array<DrawVertex1>(DRAWVERTICES);
            const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
            const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
            unsigned int vertex_count = bsp->size(DRAWVERTICES), triangle_count = bsp->size(DRAWINDICES);

            std::set<std::string> curve_materials;
            for (size_t c = 0; c < curves.size(); c++)
            {
                curve_materials.insert(lower(material_name(bsp, curves[c].material_id)));
            }

            std::vector<Component> components;
            std::unordered_map<std::string, std::vector<unsigned int> > by_material;
            for (unsigned int s = 0; s < bsp->size(TRIANGLESOUPS); s++)
            {
                const TriangleSoup &soup = soups[s];
                std::string material = lower(material_name(bsp, soup.material_id));
                if ((soup.triangle_length % 3) || (soup.triangle_offset % 3) || !curve_materials.count(material))
                {
                    continue;
                }
                std::unordered_map<unsigned int, unsigned int> parent;
                std::vector<unsigned int> valid;
                for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
                {
                    unsigned int t = soup.triangle_offset / 3 + i;
                    if (t >= triangle_count)
                    {
                        break;
                    }
                    unsigned int v[3];
                    bool ok = true;
                    for (int k = 0; k < 3; k++)
                    {
                        v[k] = soup.vertex_offset + indices[t].vertex[k];
                        ok = ok && v[k] < vertex_count;
                    }
                    if (!ok)
                    {
                        continue;
                    }
                    unsigned int root = find(parent, v[0]);
                    parent[find(parent, v[1])] = root;
                    parent[find(parent, v[2])] = root;
                    valid.push_back(t);
                }
                std::map<unsigned int, unsigned int> component_of;
                for (size_t i = 0; i < valid.size(); i++)
                {
                    unsigned int t = valid[i];
                    unsigned int root = find(parent, soup.vertex_offset + indices[t].vertex[0]);
                    std::map<unsigned int, unsigned int>::iterator it = component_of.find(root);
                    if (it == component_of.end())
                    {
                        Component component;
                        component.soup = s;
                        component.claimed = false;
                        component.mins = Position(1e30, 1e30, 1e30);
                        component.maxs = Position(-1e30, -1e30, -1e30);
                        it = component_of.insert(std::make_pair(root, (unsigned int) components.size())).first;
                        by_material[material].push_back(components.size());
                        components.push_back(component);
                    }
                    Component &component = components[it->second];
                    component.triangles.push_back(t);
                    for (int k = 0; k < 3; k++)
                    {
                        Position p = vertex_position(vertices[soup.vertex_offset + indices[t].vertex[k]]);
                        component.mins = Position(std::min(component.mins.x, p.x), std::min(component.mins.y, p.y), std::min(component.mins.z, p.z));
                        component.maxs = Position(std::max(component.maxs.x, p.x), std::max(component.maxs.y, p.y), std::max(component.maxs.z, p.z));
                    }
                }
            }

            for (size_t c = 0; c < curves.size(); c++)
            {
                Curve &curve = curves[c];
                Position mins(1e30, 1e30, 1e30), maxs(-1e30, -1e30, -1e30);
                for (size_t k = 0; k < curve.control.size(); k++)
                {
                    const Position &p = curve.control[k];
                    mins = Position(std::min(mins.x, p.x), std::min(mins.y, p.y), std::min(mins.z, p.z));
                    maxs = Position(std::max(maxs.x, p.x), std::max(maxs.y, p.y), std::max(maxs.z, p.z));
                }

                std::vector<Sample> samples;
                std::vector<unsigned int> accepted;
                std::vector<std::pair<unsigned int, std::vector<Sample> > > pieces, back; // component, samples
                bool near = false; // draw triangles of its material around it
                const std::vector<unsigned int> &candidates = by_material[lower(material_name(bsp, curve.material_id))];
                for (size_t ci = 0; ci < candidates.size(); ci++)
                {
                    Component &component = components[candidates[ci]];
                    if (component.maxs.x >= mins.x - 1.0 && component.maxs.y >= mins.y - 1.0 && component.maxs.z >= mins.z - 1.0 &&
                        component.mins.x <= maxs.x + 1.0 && component.mins.y <= maxs.y + 1.0 && component.mins.z <= maxs.z + 1.0)
                    {
                        near = true;
                    }
                    if (component.mins.x < mins.x - TJUNCTION || component.mins.y < mins.y - TJUNCTION || component.mins.z < mins.z - TJUNCTION ||
                        component.maxs.x > maxs.x + TJUNCTION || component.maxs.y > maxs.y + TJUNCTION || component.maxs.z > maxs.z + TJUNCTION)
                    {
                        continue;
                    }
                    const TriangleSoup &soup = soups[component.soup];

                    // all its vertices on the curve, each triangle at the parameters closest together
                    std::unordered_map<unsigned int, std::vector<std::pair<double, double> > > located;
                    std::vector<Sample> added;
                    bool on = true;
                    double facing = 0.0;
                    std::vector<double> turns;
                    for (size_t i = 0; i < component.triangles.size() && on; i++)
                    {
                        unsigned int v[3];
                        const std::vector<std::pair<double, double> > *found[3];
                        for (int k = 0; k < 3 && on; k++)
                        {
                            v[k] = soup.vertex_offset + indices[component.triangles[i]].vertex[k];
                            std::unordered_map<unsigned int, std::vector<std::pair<double, double> > >::iterator it = located.find(v[k]);
                            if (it == located.end())
                            {
                                it = located.insert(std::make_pair(v[k], std::vector<std::pair<double, double> >())).first;
                                locate(curve, vertex_position(vertices[v[k]]), it->second);
                            }
                            found[k] = &it->second;
                            on = !it->second.empty();
                        }
                        if (!on)
                        {
                            break;
                        }
                        size_t best[3] = { 0, 0, 0 };
                        double best_perimeter = 1e30;
                        for (size_t a = 0; a < found[0]->size(); a++)
                        {
                            for (size_t b = 0; b < found[1]->size(); b++)
                            {
                                for (size_t d = 0; d < found[2]->size(); d++)
                                {
                                    const std::pair<double, double> &pa = (*found[0])[a], &pb = (*found[1])[b], &pc = (*found[2])[d];
                                    double perimeter = fabs(pa.first - pb.first) + fabs(pa.second - pb.second) +
                                                       fabs(pb.first - pc.first) + fabs(pb.second - pc.second) +
                                                       fabs(pc.first - pa.first) + fabs(pc.second - pa.second);
                                    if (perimeter < best_perimeter)
                                    {
                                        best_perimeter = perimeter;
                                        best[0] = a;
                                        best[1] = b;
                                        best[2] = d;
                                    }
                                }
                            }
                        }
                        // and it lies along the curve, not across it (e.g. the cap of a cylinder
                        // has its vertices on the rim)
                        Vector normal = cross(vertex_position(vertices[v[1]]) - vertex_position(vertices[v[0]]), vertex_position(vertices[v[2]]) - vertex_position(vertices[v[0]]));
                        double agreement = 0.0;
                        int normals = 0;
                        for (int k = 0; k < 3; k++)
                        {
                            Vector du, dv;
                            point(curve, (*found[k])[best[k]].first, (*found[k])[best[k]].second, &du, &dv);
                            Vector surface = cross(du, dv);
                            if (surface.length() > 1e-6 && normal.length() > 1e-6)
                            {
                                agreement += fabs(dot(surface, normal)) / (surface.length() * normal.length());
                                facing += dot(surface, normal) / (surface.length() * normal.length());
                                normals++;
                            }
                        }
                        if (normals && agreement / normals < 0.3)
                        {
                            on = false;
                            break;
                        }
                        size_t first = added.size();
                        for (int k = 0; k < 3; k++)
                        {
                            Sample sample;
                            // q3map tessellates at fractions 1 / 2^n of a block, and rounds the
                            // positions of the vertices (to 1/4 units?), which moves them off
                            sample.u = sample.raw_u = (*found[k])[best[k]].first;
                            sample.v = sample.raw_v = (*found[k])[best[k]].second;
                            const DrawVertex1 &vertex = vertices[v[k]];
                            sample.position = vertex_position(vertex);
                            double exact_u, exact_v;
                            sample.bent = false;
                            sample.tessellated = rounded_parameters(curve, sample.raw_u, sample.raw_v, sample.position, exact_u, exact_v);
                            if (sample.tessellated)
                            {
                                sample.u = exact_u;
                                sample.v = exact_v;
                            }
                            else if ((point(curve, sample.u, sample.v) - sample.position).length() > CUT_DISTANCE)
                            {
                                continue;
                            }
                            sample.value[0] = vertex.st[0];
                            sample.value[1] = vertex.st[1];
                            for (int b = 0; b < 4; b++)
                            {
                                sample.value[2 + b] = (vertex.rgba >> (8 * b)) & 0xff;
                            }
                            added.push_back(sample);
                        }
                        if (added.size() == first + 3)
                        {
                            // d(s, t) / d(u, v) of the triangle
                            const Sample *t = &added[first];
                            double area = (t[1].u - t[0].u) * (t[2].v - t[0].v) - (t[2].u - t[0].u) * (t[1].v - t[0].v);
                            if (fabs(area) > 1e-6)
                            {
                                double turn = ((t[1].value[0] - t[0].value[0]) * (t[2].value[1] - t[0].value[1]) - (t[2].value[0] - t[0].value[0]) * (t[1].value[1] - t[0].value[1])) / area;
                                turns.push_back((t[0].u + t[1].u + t[2].u) / 3);
                                turns.push_back((t[0].v + t[1].v + t[2].v) / 3);
                                turns.push_back(turn);
                            }
                        }
                    }
                    if (!on)
                    {
                        continue;
                    }
                    if (facing > 0.3 * 3 * component.triangles.size())
                    {
                        // facing the other way: the triangles of a coincident curve with its rows or
                        // columns in the other order, i.e. the other side of the surface (a pipe
                        // seen from inside and from outside), which q3map winds the other way
                        back.push_back(std::make_pair(candidates[ci], added));
                        continue;
                    }
                    if (component.claimed)
                    {
                        // drawn by a coincident curve (a duplicate in the original)
                        curve.skip = true;
                        continue;
                    }

                    pieces.push_back(std::make_pair(candidates[ci], added));
                    curve.turns.insert(curve.turns.end(), turns.begin(), turns.end());
                }
                if (pieces.empty() && !curve.skip)
                {
                    // only triangles facing the other way: a curve the compiler wound the other
                    // way after all
                    for (size_t i = 0; i < back.size(); i++)
                    {
                        if (components[back[i].first].claimed)
                        {
                            curve.skip = true;
                        }
                    }
                    if (!curve.skip)
                    {
                        pieces.swap(back);
                    }
                }

                tessellation_steps(curve, pieces);
                bool rejected = false;
                join(curve, pieces, TOLERANCE_ST, TOLERANCE_COLOUR, false, samples, accepted, rejected);

                if (!accepted.empty() && samples.empty())
                {
                    accepted.clear(); // nothing to fit
                }
                if (!accepted.empty())
                {
                    solve(curve, samples, curve.values);
                    if (rejected || !contained(curve, pieces, samples, curve.values))
                    {
                        if (approximate && !thin_rod(curve) && approximate_fit(curve, pieces, accepted))
                        {
                            claim(curve, c, components, accepted);
                            approximated++;
                            continue;
                        }
                        curve.skip = true;
                        skipped++;
                        continue;
                    }
                    curve.soup = components[accepted[0]].soup;
                    curve.skip = false;
                    for (size_t i = 0; i < accepted.size(); i++)
                    {
                        components[accepted[i]].claimed = true;
                        claimed.insert(components[accepted[i]].triangles.begin(), components[accepted[i]].triangles.end());
                    }
                    soup_curves[curve.soup].push_back(c);
                    fitted++;
                }
                else if (!curve.skip && approximate && !pieces.empty() && !thin_rod(curve) && approximate_fit(curve, pieces, accepted))
                {
                    claim(curve, c, components, accepted);
                    approximated++;
                }
                else if (curve.skip || near)
                {
                    curve.skip = true;
                    skipped++;
                }
                else if (curve.material_id < bsp->size(MATERIALS) && (bsp->array<Material>(MATERIALS)[curve.material_id].flags[0] & SURF_NODRAW))
                {
                    // a tool material (caulk, clip): it only collides
                    project(curve);
                    undrawn++;
                }
                else
                {
                    // a drawn material without triangles: the compiler culled it (outside the
                    // world); writing it would draw it
                    curve.skip = true;
                    skipped++;
                }
            }
        }

        void claim(Curve &curve, unsigned int c, std::vector<Component> &components, const std::vector<unsigned int> &used)
        {
            curve.soup = components[used[0]].soup;
            curve.skip = false;
            for (size_t i = 0; i < used.size(); i++)
            {
                components[used[i]].claimed = true;
                claimed.insert(components[used[i]].triangles.begin(), components[used[i]].triangles.end());
            }
            soup_curves[curve.soup].push_back(c);
        }

        // when the exact fit fails: the pieces joined as for it (see join), within APPROXIMATE_ST /
        // APPROXIMATE_COLOUR; pieces that do not agree with the others are left out (they stay
        // terrain), as long as the rest hold at least half of the vertices. The curve is then
        // written as a curve, with texture coordinates slightly off, instead of as terrain that
        // q3map may fail to triangulate (the tessellation is cut by brushes, see Sample::on_grid).
        static bool approximate_fit(Curve &curve, const std::vector<std::pair<unsigned int, std::vector<Sample> > > &pieces, std::vector<unsigned int> &used)
        {
            std::vector<Sample> samples;
            std::vector<unsigned int> taken;
            bool rejected = false;
            join(curve, pieces, APPROXIMATE_ST, APPROXIMATE_COLOUR, true, samples, taken, rejected);

            // most of the curve's vertices
            size_t total = 0;
            for (size_t i = 0; i < pieces.size(); i++)
            {
                total += pieces[i].second.size();
            }
            if (samples.empty() || samples.size() * 2 < total)
            {
                return false;
            }

            std::vector<double> values;
            solve(curve, samples, values);
            if (!fits(curve, samples, values, true, APPROXIMATE_ST, APPROXIMATE_COLOUR) || !same_density(curve, pieces, samples, values) || folded(curve, values))
            {
                return false;
            }
            curve.values = values;
            used = taken;
            return true;
        }

        // an exact fit reproduces the vertices and does not run away between them: it stays in
        // their range, or, where it leaves it (continuing a straight pipe into a wall, where no
        // vertex is drawn: mp_harbor), its texture changes no faster than the drawn one. An
        // approximate fit must do both: pieces joined with wrong shifts spread the vertices'
        // own range (see same_density).
        static bool contained(const Curve &curve, const std::vector<std::pair<unsigned int, std::vector<Sample> > > &pieces, const std::vector<Sample> &samples, const std::vector<double> &values)
        {
            return fits(curve, samples, values, true) || (fits(curve, samples, values, false) && same_density(curve, pieces, samples, values));
        }

        // the texture of the fit changes no faster than the drawn one: between two vertices of a
        // piece (no whole-texture shifts), the texture coordinates change by at most "density"
        // per parameter unit; the fit, between neighbouring points of a fine grid on the blocks
        // with vertices, by at most four times that (a quadratic's slope is steeper than its
        // differences). Pieces joined with wrong shifts (where rounded positions leave the
        // parameters of a tiny curve open) give a fit that runs through many textures between
        // them.
        static bool same_density(const Curve &curve, const std::vector<std::pair<unsigned int, std::vector<Sample> > > &pieces, const std::vector<Sample> &samples, const std::vector<double> &values)
        {
            double density = 0.0;
            for (size_t i = 0; i < pieces.size(); i++)
            {
                const std::vector<Sample> &piece = pieces[i].second;
                for (size_t a = 0; a < piece.size(); a++)
                {
                    for (size_t b = a + 1; b < piece.size(); b++)
                    {
                        double distance = std::max(fabs(piece[a].u - piece[b].u), fabs(piece[a].v - piece[b].v));
                        if (distance > 0.1)
                        {
                            for (int c = 0; c < 2; c++)
                            {
                                density = std::max(density, fabs(piece[a].value[c] - piece[b].value[c]) / distance);
                            }
                        }
                    }
                }
            }
            int nu = (curve.width - 1) / 2, nv = (curve.height - 1) / 2;
            std::vector<bool> covered(nu * nv, false);
            for (size_t s = 0; s < samples.size(); s++)
            {
                int bu = std::max(0, std::min((int) floor(samples[s].u), nu - 1)), bv = std::max(0, std::min((int) floor(samples[s].v), nv - 1));
                covered[bv * nu + bu] = true;
            }
            for (int bv = 0; bv < nv; bv++)
            {
                for (int bu = 0; bu < nu; bu++)
                {
                    if (!covered[bv * nu + bu])
                    {
                        continue;
                    }
                    for (int i = 0; i <= GRID; i++)
                    {
                        for (int j = 0; j <= GRID; j++)
                        {
                            double u = bu + (double) i / GRID, v = bv + (double) j / GRID;
                            double here[CHANNELS];
                            evaluate(curve, values, u, v, here);
                            for (int step = 0; step < 2; step++)
                            {
                                double nu2 = u + (step == 0 ? 1.0 / GRID : 0.0), nv2 = v + (step == 1 ? 1.0 / GRID : 0.0);
                                if ((step == 0 && i == GRID) || (step == 1 && j == GRID))
                                {
                                    continue;
                                }
                                double there[CHANNELS];
                                evaluate(curve, values, nu2, nv2, there);
                                for (int c = 0; c < 2; c++)
                                {
                                    if (fabs(there[c] - here[c]) > 4.0 * density / GRID + APPROXIMATE_ST)
                                    {
                                        return false;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            return true;
        }

        // a curve with a tool material: texture coordinates projected on its main plane
        static void project(Curve &curve)
        {
            Vector normal(0, 0, 0);
            for (unsigned int y = 0; y + 1 < curve.height; y++)
            {
                for (unsigned int x = 0; x + 1 < curve.width; x++)
                {
                    normal = normal + cross(curve.control[y * curve.width + x + 1] - curve.control[y * curve.width + x], curve.control[(y + 1) * curve.width + x] - curve.control[y * curve.width + x]);
                }
            }
            int axis = (fabs(normal.x) >= fabs(normal.y) && fabs(normal.x) >= fabs(normal.z)) ? 0 : (fabs(normal.y) >= fabs(normal.z) ? 1 : 2);
            curve.values.assign(curve.control.size() * CHANNELS, 255.0);
            for (size_t k = 0; k < curve.control.size(); k++)
            {
                const Position &p = curve.control[k];
                curve.values[k * CHANNELS + 0] = (axis == 0 ? p.y : p.x) / 128.0;
                curve.values[k * CHANNELS + 1] = -(axis == 2 ? p.y : p.z) / 128.0;
            }
        }

        // patchDef5: the map stores the transposed grid (rows of the stored columns)
        // Flat curves overlapping a coplanar flat curve (tankers_field's gable boards): q3map merges
        // them and gets slivers it cannot triangulate. The later one of each pair is moved LIFT units
        // to its front (the side its triangles face, as test_custom_map.py did at the problem
        // polygons it reported). Returns how many were moved.
        unsigned int lift_overlapping_flat()
        {
            const double FLAT = 0.1, LIFT = 0.5, OVERLAP = 0.5;
            struct Flat { size_t curve; Normal normal; double distance; Position mins, maxs; };
            std::vector<Flat> flats;
            for (size_t i = 0; i < curves.size(); i++)
            {
                const Curve &curve = curves[i];
                if (curve.soup < 0 || curve.skip || curve.width < 2 || curve.height < 2 || curve.control.size() != curve.width * curve.height)
                {
                    continue;
                }
                // the written rows run along width: across the rows x along a row
                const Position &a = curve.control[0];
                Vector n = cross(curve.control[curve.width - 1] - a, curve.control[(curve.height - 1) * curve.width] - a);
                if (n.length() < 1e-6)
                {
                    continue;
                }
                Flat flat;
                flat.curve = i;
                flat.normal = Normal(n.x / n.length(), n.y / n.length(), n.z / n.length());
                flat.distance = dot(flat.normal, a);
                flat.mins = flat.maxs = a;
                bool flat_curve = true;
                for (size_t k = 0; k < curve.control.size() && flat_curve; k++)
                {
                    const Position &p = curve.control[k];
                    flat_curve = fabs(dot(flat.normal, p) - flat.distance) <= FLAT;
                    flat.mins = Position(std::min(flat.mins.x, p.x), std::min(flat.mins.y, p.y), std::min(flat.mins.z, p.z));
                    flat.maxs = Position(std::max(flat.maxs.x, p.x), std::max(flat.maxs.y, p.y), std::max(flat.maxs.z, p.z));
                }
                if (flat_curve)
                {
                    flats.push_back(flat);
                }
            }
            unsigned int lifted = 0;
            std::vector<bool> moved(curves.size(), false);
            for (size_t i = 0; i < flats.size(); i++)
            {
                for (size_t j = 0; j < i; j++)
                {
                    const Flat &f = flats[i], &g = flats[j];
                    if (moved[g.curve] || fabs(fabs(dot(f.normal, g.normal)) - 1.0) > 1e-3 ||
                        fabs(f.distance - (dot(f.normal, g.normal) > 0.0 ? g.distance : -g.distance)) > FLAT ||
                        f.maxs.x + OVERLAP < g.mins.x || g.maxs.x + OVERLAP < f.mins.x || f.maxs.y + OVERLAP < g.mins.y ||
                        g.maxs.y + OVERLAP < f.mins.y || f.maxs.z + OVERLAP < g.mins.z || g.maxs.z + OVERLAP < f.mins.z)
                    {
                        continue;
                    }
                    Curve &curve = curves[f.curve];
                    for (size_t k = 0; k < curve.control.size(); k++)
                    {
                        curve.control[k] = curve.control[k] + f.normal * LIFT;
                    }
                    moved[f.curve] = true;
                    lifted++;
                    break;
                }
            }
            return lifted;
        }

        // A pole or rail at most THIN_ROD across (bounds in two directions): the rounded draw
        // vertices leave its texture parameters open, and approximate fits of it made q3map fail
        // to triangulate (V2's poles; La_Breche_v1.1's ladder rails and island_assault_raw's, where
        // the rungs meet them). Such curves are not fitted approximately: they stay terrain
        static bool thin_rod(const Curve &curve)
        {
            const double THIN_ROD = 2.5;
            if (curve.control.empty())
            {
                return false;
            }
            Position mins = curve.control[0], maxs = curve.control[0];
            for (size_t k = 1; k < curve.control.size(); k++)
            {
                const Position &p = curve.control[k];
                mins = Position(std::min(mins.x, p.x), std::min(mins.y, p.y), std::min(mins.z, p.z));
                maxs = Position(std::max(maxs.x, p.x), std::max(maxs.y, p.y), std::max(maxs.z, p.z));
            }
            int thin = (maxs.x - mins.x <= THIN_ROD) + (maxs.y - mins.y <= THIN_ROD) + (maxs.z - mins.z <= THIN_ROD);
            return thin >= 2;
        }

        void write(FILE *output, BSP_Handle *bsp, const Curve &curve, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin) const
        {
            std::string name = map_texture_name(material_name(bsp, curve.material_id), settings, settings.caulk_triangles);
            fprintf(output, " {\n  patchDef5\n  {\n   %s\n   ( %u %u 0 0 0 %u 8 )\n(\n", name.c_str(), curve.width, curve.height, lightmap_sample_size);
            for (unsigned int r = 0; r < curve.width; r++)
            {
                fprintf(output, "(");
                for (unsigned int c = 0; c < curve.height; c++)
                {
                    unsigned int k = c * curve.width + r;
                    DrawVertex1 vertex;
                    memset(&vertex, 0, sizeof(vertex));
                    vertex.position[0] = curve.control[k].x;
                    vertex.position[1] = curve.control[k].y;
                    vertex.position[2] = curve.control[k].z;
                    vertex.st[0] = curve.values[k * CHANNELS + 0];
                    vertex.st[1] = curve.values[k * CHANNELS + 1];
                    vertex.rgba = 0;
                    for (int b = 0; b < 4; b++)
                    {
                        double value = floor(curve.values[k * CHANNELS + 2 + b] + 0.5);
                        vertex.rgba |= (unsigned int) std::max(0.0, std::min(255.0, value)) << (8 * b);
                    }
                    write_vertex(output, vertex, settings, false, origin);
                }
                fprintf(output, " )\n");
            }
            fprintf(output, ")\n  }\n }\n");
        }
    };

    const double CurveSet::TJUNCTION = 1.0;
    const double CurveSet::TOLERANCE_ST = 0.001;
    const double CurveSet::CUT_DISTANCE = 0.05;
    const double CurveSet::TWIST = 1e-6;
    const double CurveSet::BEND = 1e-9;
    const double CurveSet::APPROXIMATE_ST = 0.05;
    const double CurveSet::APPROXIMATE_COLOUR = 8.0;
    const double CurveSet::TOLERANCE_COLOUR = 2.0;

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

    // Which brush faces the original compile drew (CoD1): any draw triangle of the face's
    // material on its plane, inside it. A face that was not drawn (hidden against another
    // brush, outside the map, culled) is written as caulk (caulk_hidden_faces): q3map would draw
    // it otherwise, and its extra surfaces (thin sides of sheets, long strips) are what q3map's
    // merged polygons then fail to triangulate. It was not visible in the original either.
    struct DrawnFaceLookup
    {
        struct Entry
        {
            Position p[3];
            Normal normal;
            unsigned int material_id;
            unsigned int soup;
        };

        std::vector<Entry> entries;
        std::unordered_map<long long, std::vector<unsigned int> > cells;

        void build(BSP_Handle *bsp, const Model &model)
        {
            const DrawVertex1 *vertices = bsp->array<DrawVertex1>(DRAWVERTICES);
            const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
            const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
            unsigned int vertex_count = bsp->size(DRAWVERTICES);
            unsigned int triangle_count = bsp->size(DRAWINDICES);

            for (unsigned int s = model.trianglesoups_offset; s < model.trianglesoups_offset + model.trianglesoups_size && s < bsp->size(TRIANGLESOUPS); s++)
            {
                const TriangleSoup &soup = soups[s];
                if ((soup.triangle_length % 3) || (soup.triangle_offset % 3))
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
                        }
                    }
                    Normal normal = valid ? cross(entry.p[1] - entry.p[0], entry.p[2] - entry.p[0]) : Normal(0, 0, 0);
                    if (!valid || normal.length() < 1e-6)
                    {
                        continue;
                    }
                    entry.normal = normal / normal.length();
                    entry.material_id = soup.material_id;
                    entry.soup = s;

                    unsigned int id = entries.size();
                    entries.push_back(entry);
                    Position mins = entry.p[0], maxs = entry.p[0];
                    for (int v = 1; v < 3; v++)
                    {
                        mins = Position(std::min(mins.x, entry.p[v].x), std::min(mins.y, entry.p[v].y), std::min(mins.z, entry.p[v].z));
                        maxs = Position(std::max(maxs.x, entry.p[v].x), std::max(maxs.y, entry.p[v].y), std::max(maxs.z, entry.p[v].z));
                    }
                    for (long long cx = FaceTextureLookup::cell(mins.x - FACE_EPSILON); cx <= FaceTextureLookup::cell(maxs.x + FACE_EPSILON); cx++)
                        for (long long cy = FaceTextureLookup::cell(mins.y - FACE_EPSILON); cy <= FaceTextureLookup::cell(maxs.y + FACE_EPSILON); cy++)
                            for (long long cz = FaceTextureLookup::cell(mins.z - FACE_EPSILON); cz <= FaceTextureLookup::cell(maxs.z + FACE_EPSILON); cz++)
                            {
                                cells[BrushLookup::key(cx, cy, cz)].push_back(id);
                            }
                }
            }
        }

        // true if a draw triangle of the material lies on the face (overlapping it)
        bool drawn(const Winding &winding, const BrushPlane &plane, BSP_Handle *bsp) const
        {
            return soup(winding, plane, bsp) >= 0;
        }

        // the soup of a draw triangle of the material on the face (overlapping it), or -1
        int soup(const Winding &winding, const BrushPlane &plane, BSP_Handle *bsp) const
        {
            if (winding.size() < 3)
            {
                return -1;
            }
            Position mins = winding[0], maxs = winding[0], center(0, 0, 0);
            for (size_t i = 0; i < winding.size(); i++)
            {
                mins = Position(std::min(mins.x, winding[i].x), std::min(mins.y, winding[i].y), std::min(mins.z, winding[i].z));
                maxs = Position(std::max(maxs.x, winding[i].x), std::max(maxs.y, winding[i].y), std::max(maxs.z, winding[i].z));
                center += winding[i];
            }
            center /= (double) winding.size();
            // inside() wants the normal of the winding's own order (it may be the plane's flipped)
            Normal winding_normal = cross(winding[1] - winding[0], winding[2] - winding[0]);
            for (size_t i = 3; dot(winding_normal, winding_normal) < 1e-6 && i < winding.size(); i++)
            {
                winding_normal = cross(winding[1] - winding[0], winding[i] - winding[0]);
            }
            if (winding_normal.length() <= 0.0)
            {
                return -1;
            }
            winding_normal /= winding_normal.length();
            for (long long cx = FaceTextureLookup::cell(mins.x); cx <= FaceTextureLookup::cell(maxs.x); cx++)
                for (long long cy = FaceTextureLookup::cell(mins.y); cy <= FaceTextureLookup::cell(maxs.y); cy++)
                    for (long long cz = FaceTextureLookup::cell(mins.z); cz <= FaceTextureLookup::cell(maxs.z); cz++)
                    {
                        std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(BrushLookup::key(cx, cy, cz));
                        if (it == cells.end())
                        {
                            continue;
                        }
                        for (size_t c = 0; c < it->second.size(); c++)
                        {
                            const Entry &entry = entries[it->second[c]];
                            if (fabs(dot(entry.normal, plane.normal)) < FACE_PARALLEL)
                            {
                                continue;
                            }
                            if (entry.material_id != plane.material_id && strcmp(material_name(bsp, entry.material_id), material_name(bsp, plane.material_id)))
                            {
                                continue;
                            }
                            bool on_plane = true;
                            for (int v = 0; v < 3 && on_plane; v++)
                            {
                                on_plane = fabs(dot(plane.normal, entry.p[v]) - plane.distance) <= FACE_EPSILON;
                            }
                            if (!on_plane)
                            {
                                continue;
                            }
                            Position triangle_center = (entry.p[0] + entry.p[1] + entry.p[2]) / 3.0;
                            if (FaceTextureLookup::inside(triangle_center, &winding[0], winding.size(), winding_normal) || FaceTextureLookup::inside(center, entry.p, 3, entry.normal))
                            {
                                return (int) entry.soup;
                            }
                        }
                    }
            return -1;
        }
    };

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
    const double SLIVER_HEIGHT = 0.3;         // triangles thinner than this are not written (draw vertices are rounded to about 0.25)
    const double CORNER_SNAP = 0.35;          // terrain vertices this close to a brush corner are moved onto it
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
                    // nor slivers: a long thin strip (a roof's 0.75 unit fascia) collapsed along
                    // its straight edge becomes triangles q3map fails to triangulate
                    double longest = 0.0;
                    for (int e = 0; e < 3; e++)
                    {
                        longest = std::max(longest, (position(triangle.v[(e + 1) % 3]) - position(triangle.v[e])).length());
                    }
                    if (area < TJ_MIN_AREA || dot(n / area, normal) < TJ_FACING_EPSILON || area / longest < SLIVER_HEIGHT)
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

    // The sample size to write for a surface the original lit with size units per lightmap texel:
    // only where that is clearly coarser than q3map's default (-samplesize 16). Large maps compiled
    // coarser run out of lightmap space with the default otherwise ("Lightmap allocation failed",
    // MAX_MAP_LIGHTING); the faces then get the lightmaps they had in the original
    unsigned int coarse_sample_size(double size)
    {
        const double DEFAULT_SAMPLE_SIZE = 16.0;
        return size >= 1.5 * DEFAULT_SAMPLE_SIZE ? (unsigned int) (size / 8.0 + 0.5) * 8 : 0;
    }

    typedef std::unordered_map<unsigned int, Position> MovedVertices; // draw vertex: its new position

    // the draw vertex to write: moved where the table says
    template <typename DrawVertex>
    DrawVertex placed_vertex(const DrawVertex *vertices, unsigned int index, const MovedVertices &moved)
    {
        DrawVertex vertex = vertices[index];
        MovedVertices::const_iterator it = moved.find(index);
        if (it != moved.end())
        {
            vertex.position[0] = (float) it->second.x;
            vertex.position[1] = (float) it->second.y;
            vertex.position[2] = (float) it->second.z;
        }
        return vertex;
    }

    unsigned int sliver_patches_dropped = 0; // terrain patches of slivers only, not written (sliver_patch)

    double triangle_height(const Position &a, const Position &b, const Position &c)
    {
        double longest = std::max((b - a).length(), std::max((c - b).length(), (a - c).length()));
        return longest > 0.0 ? cross(b - a, c - a).length() / longest : 0.0;
    }

    // A terrain patch whose triangles are all thinner than SLIVER_HEIGHT, split along either
    // diagonal: an invisible strip that q3map merges with the surfaces around and then cannot
    // triangulate (test_custom_map.py removed these at the problem polygons it reported).
    const double THIN_STRIP = 1.0;  // a flat terrain patch with all its triangles thinner than this is not written
    const double STRIP_PLANE = 0.1; // ...if all its vertices are this close to one plane
    unsigned int thin_strips_dropped = 0;

    // A flat terrain patch whose triangles are all thinner than THIN_STRIP (the 0.75 unit fascia
    // along a roof's eave, tankers_field): q3map merges it into one long polygon, adds points to
    // it ("added N points for thin polygons") and cannot triangulate it; lifting its vertices
    // does not help. A strip that thin is hardly visible (test_custom_map.py removed these at the
    // problem polygons it reported).
    template <typename DrawVertex>
    bool thin_strip(const DrawVertex *vertices, const std::vector<std::vector<unsigned int> > &rows, const MovedVertices &moved)
    {
        std::vector<Position> points;
        for (size_t i = 0; i < rows.size(); i++)
        {
            for (size_t j = 0; j < rows[i].size(); j++)
            {
                points.push_back(vertex_position(placed_vertex(vertices, rows[i][j], moved)));
            }
        }
        Vector normal(0.0, 0.0, 0.0);
        for (size_t i = 0; i + 1 < rows.size(); i++)
        {
            for (size_t j = 0; j + 1 < rows[i].size() && j + 1 < rows[i + 1].size(); j++)
            {
                Position a = vertex_position(placed_vertex(vertices, rows[i][j], moved));
                Position b = vertex_position(placed_vertex(vertices, rows[i][j + 1], moved));
                Position c = vertex_position(placed_vertex(vertices, rows[i + 1][j], moved));
                Position d = vertex_position(placed_vertex(vertices, rows[i + 1][j + 1], moved));
                if (triangle_height(a, b, c) >= THIN_STRIP || triangle_height(c, b, d) >= THIN_STRIP ||
                    triangle_height(a, b, d) >= THIN_STRIP || triangle_height(a, d, c) >= THIN_STRIP)
                {
                    return false;
                }
                Vector n = cross(b - a, c - a) + cross(d - c, b - c);
                normal = normal + (dot(normal, n) < 0.0 ? n * -1.0 : n);
            }
        }
        double length = normal.length();
        if (length < 1e-6 || points.empty())
        {
            return false;
        }
        normal = normal * (1.0 / length);
        for (size_t k = 1; k < points.size(); k++)
        {
            if (fabs(dot(normal, points[k] - points[0])) > STRIP_PLANE)
            {
                return false;
            }
        }
        return true;
    }

    template <typename DrawVertex>
    bool sliver_patch(const DrawVertex *vertices, const std::vector<std::vector<unsigned int> > &rows, const MovedVertices &moved)
    {
        for (size_t i = 0; i + 1 < rows.size(); i++)
        {
            for (size_t j = 0; j + 1 < rows[i].size() && j + 1 < rows[i + 1].size(); j++)
            {
                Position a = vertex_position(placed_vertex(vertices, rows[i][j], moved));
                Position b = vertex_position(placed_vertex(vertices, rows[i][j + 1], moved));
                Position c = vertex_position(placed_vertex(vertices, rows[i + 1][j], moved));
                Position d = vertex_position(placed_vertex(vertices, rows[i + 1][j + 1], moved));
                if (triangle_height(a, b, c) >= SLIVER_HEIGHT || triangle_height(c, b, d) >= SLIVER_HEIGHT ||
                    triangle_height(a, b, d) >= SLIVER_HEIGHT || triangle_height(a, d, c) >= SLIVER_HEIGHT)
                {
                    return false;
                }
            }
        }
        return true;
    }

    template <typename DrawVertex>
    void write_strip_patch(FILE *output, const DrawVertex *vertices, const QuadStrip &strip, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin, const MovedVertices &moved)
    {
        std::string name = map_texture_name(material, settings, settings.caulk_triangles);
        unsigned int columns = strip.top.size();
        if (settings.drop_sliver_patches)
        {
            std::vector<std::vector<unsigned int> > rows;
            rows.push_back(strip.top);
            rows.push_back(strip.bottom);
            if (sliver_patch(vertices, rows, moved))
            {
                sliver_patches_dropped++;
                return;
            }
        }
        if (settings.drop_thin_strips)
        {
            std::vector<std::vector<unsigned int> > rows;
            rows.push_back(strip.top);
            rows.push_back(strip.bottom);
            if (thin_strip(vertices, rows, moved))
            {
                thin_strips_dropped++;
                return;
            }
        }

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( 2 %u %u 0 0 %u 8 )\n(\n", name.c_str(), columns, contents, lightmap_sample_size);

        fprintf(output, "(");
        for (unsigned int c = 0; c < columns; c++)
        {
            write_vertex(output, placed_vertex(vertices, strip.top[c], moved), settings, c < strip.turned.size() && strip.turned[c], origin);
        }
        fprintf(output, " )\n(");
        for (unsigned int c = 0; c < columns; c++)
        {
            write_vertex(output, placed_vertex(vertices, strip.bottom[c], moved), settings, false, origin);
        }
        fprintf(output, " )\n)\n  }\n }\n");
    }

    template <typename DrawVertex>
    void write_grid_patch(FILE *output, const DrawVertex *vertices, const QuadGrid &grid, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin, const MovedVertices &moved)
    {
        std::string name = map_texture_name(material, settings, settings.caulk_triangles);
        if (settings.drop_sliver_patches && sliver_patch(vertices, grid.rows, moved))
        {
            sliver_patches_dropped++;
            return;
        }
        if (settings.drop_thin_strips && thin_strip(vertices, grid.rows, moved))
        {
            thin_strips_dropped++;
            return;
        }

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( %u %u %u 0 0 %u 8 )\n(\n", name.c_str(), grid.height(), grid.width(), contents, lightmap_sample_size);
        for (unsigned int i = 0; i < grid.height(); i++)
        {
            fprintf(output, "(");
            for (unsigned int j = 0; j < grid.width(); j++)
            {
                bool turned = i + 1 < grid.height() && j + 1 < grid.width() && grid.turned[i][j];
                write_vertex(output, placed_vertex(vertices, grid.rows[i][j], moved), settings, turned, origin);
            }
            fprintf(output, " )\n");
        }
        fprintf(output, ")\n  }\n }\n");
    }

    // CoD1 terrain patches for a set of triangles: whole quad grids first, the remaining triangles
    // (single ones, irregular areas) as strips. Small grids are left to the strips: with fan steps
    // those chain irregular meshes (simplified boulders) into fewer patches than 1 x 1 grids would.
    template <typename DrawVertex>
    void write_patches(FILE *output, const DrawVertex *vertices, const std::vector<IndexedTriangle> &triangles, const char *material, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin, const MovedVertices &moved)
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
            write_grid_patch(output, vertices, grids[i], material, contents, lightmap_sample_size, settings, origin, moved);
        }

        std::vector<QuadStrip> strips;
        StripBuilder(rest).build(MAX_PATCH_SIZE, strips);
        for (size_t i = 0; i < strips.size(); i++)
        {
            write_strip_patch(output, vertices, strips[i], material, contents, lightmap_sample_size, settings, origin, moved);
        }
    }

    // Draw vertices are rounded (to about 0.25 units). Where terrain meets a brush, its vertices
    // are then a little off the brush's corners: q3map merges and splits the surfaces there and
    // gets slivers between the two edges that it cannot triangulate ("code bug: triangulation
    // failed!"). Terrain vertices within CORNER_SNAP of a brush corner are moved onto it, unless
    // that makes one of their triangles a sliver or turns it over. Fills moved, returns the count.
    template <typename DrawVertex>
    unsigned int snap_to_brush_corners(const DrawVertex *vertices, const std::vector<IndexedTriangle> &triangles, const BrushLookup &lookup, MovedVertices &moved)
    {
        moved.clear();
        std::unordered_map<unsigned int, std::vector<size_t> > uses; // vertex: its triangles
        for (size_t i = 0; i < triangles.size(); i++)
        {
            for (int v = 0; v < 3; v++)
            {
                unsigned int index = triangles[i].v[v];
                if (!uses.count(index))
                {
                    Position corner;
                    if (lookup.nearest_corner(vertex_position(vertices[index]), CORNER_SNAP, corner))
                    {
                        moved[index] = corner;
                    }
                }
                uses[index].push_back(i);
            }
        }

        // undo the moves that spoil a triangle, until none does
        std::vector<size_t> check;
        for (MovedVertices::const_iterator it = moved.begin(); it != moved.end(); ++it)
        {
            check.insert(check.end(), uses[it->first].begin(), uses[it->first].end());
        }
        while (!check.empty())
        {
            std::vector<size_t> next;
            for (size_t c = 0; c < check.size(); c++)
            {
                const IndexedTriangle &triangle = triangles[check[c]];
                Position before[3], after[3];
                for (int v = 0; v < 3; v++)
                {
                    before[v] = vertex_position(vertices[triangle.v[v]]);
                    MovedVertices::const_iterator it = moved.find(triangle.v[v]);
                    after[v] = (it != moved.end()) ? it->second : before[v];
                }
                Vector normal_before = cross(before[1] - before[0], before[2] - before[0]);
                Vector normal_after = cross(after[1] - after[0], after[2] - after[0]);
                double longest = std::max((after[1] - after[0]).length(), std::max((after[2] - after[1]).length(), (after[0] - after[2]).length()));
                double area = normal_after.length();
                if (area >= 0.001 && area / longest >= SLIVER_HEIGHT && dot(normal_before, normal_after) > 0.0)
                {
                    continue;
                }
                for (int v = 0; v < 3; v++)
                {
                    if (moved.erase(triangle.v[v]))
                    {
                        next.insert(next.end(), uses[triangle.v[v]].begin(), uses[triangle.v[v]].end());
                    }
                }
            }
            check.swap(next);
        }
        return moved.size();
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

    ////////////////////////////////////////////////////////////////
    // Terrain grids from the patch collision lump (CoD1)
    ////////////////////////////////////////////////////////////////
    //
    // The compiler simplifies the drawn terrain (it drops vertices of flat areas, leaving fans), so
    // the draw triangles only give many small patches. The collision surface of each terrain patch
    // keeps the source grid exactly: its vertices row by row and both triangles of every quad. The
    // colliding terrain is written from those grids; texture coordinates and colours are taken from
    // the draw triangles at each vertex. The draw triangles the grids cover are not written.

    class TerrainGridSet
    {
    public:
        static const double CELL;
        static const double MATCH; // max. distance of a grid vertex to the draw surface to take its attributes

        struct Grid
        {
            unsigned int material_id;
            std::vector<std::vector<DrawVertex1> > rows;
            std::vector<std::vector<bool> > turned;
        };

        std::vector<Grid> grids;
        std::unordered_map<unsigned int, std::vector<unsigned int> > soup_grids; // soup: the grids written with it
        CollisionLookup surface; // the triangles of the grids, to find the draw triangles they cover
        unsigned int rejected;   // collision patches which are not whole grids, or not drawn
        unsigned int dense;      // grids written as their draw triangles, to keep the map within q3map's limits

        TerrainGridSet() :
            rejected(0), dense(0)
        {
        }

        void build(BSP_Handle *bsp, bool portals)
        {
            if (!bsp->exists(PATCHCOLLISIONS) || !bsp->exists(PATCHCOLLISIONVERTICES) || !bsp->exists(PATCHCOLLISIONINDICES) ||
                !bsp->exists(TRIANGLESOUPS) || !bsp->exists(DRAWVERTICES) || !bsp->exists(DRAWINDICES))
            {
                return;
            }
            index_draw_triangles(bsp);

            const PatchCollision *patches = bsp->array<PatchCollision>(PATCHCOLLISIONS);
            const PatchCollisionVertex *vertices = bsp->array<PatchCollisionVertex>(PATCHCOLLISIONVERTICES);
            const PatchCollisionIndex *indices = bsp->array<PatchCollisionIndex>(PATCHCOLLISIONINDICES);
            unsigned int vertex_count = bsp->size(PATCHCOLLISIONVERTICES);
            unsigned int index_count = bsp->size(PATCHCOLLISIONINDICES);

            for (unsigned int i = 0; i < bsp->size(PATCHCOLLISIONS); i++)
            {
                const PatchCollision &patch = patches[i];
                if (patch.flags != 1)
                {
                    continue;
                }
                if (patch.vertex_offset + patch.width > vertex_count || patch.index_offset + patch.height > index_count || patch.height % 3)
                {
                    rejected++;
                    continue;
                }

                std::vector<Position> points;
                for (unsigned int v = 0; v < patch.width; v++)
                {
                    const float *position = vertices[patch.vertex_offset + v].position;
                    points.push_back(Position(position[0], position[1], position[2]));
                }
                std::vector<unsigned int> list;
                for (unsigned int j = 0; j < patch.height; j++)
                {
                    list.push_back(indices[patch.index_offset + j].vertex);
                }

                std::vector<std::vector<unsigned int> > rows;
                std::vector<std::vector<bool> > turned;
                if (!grid_layout(patch.width, list, rows, turned) || degenerate_cell(points, rows) || !add_grid(bsp, patch.material_id, points, rows, turned))
                {
                    rejected++;
                }
            }

            // The original compile drew flat or gently curved terrain with far fewer triangles than its
            // collision grid has (two for a whole flat grid); the grids put them all back. On a large
            // map that is too much for q3map: Brooklyn got 32 times the triangles of its drawn terrain
            // (MAX_WINDINGS_PER_CELL), debrecen_d's original already has 98 % of the draw indexes
            // allowed (MAX_MAP_DRAW_INDEXES). The grids adding the most triangles are then written as
            // their draw triangles, until the map is within the budget. Only then: the draw triangles
            // are the original's thin fans, which q3map often fails to triangulate (germanwood and
            // oasis_sd failed in them when every grid 8 times finer than its draw triangles fell back).
            double total = bsp->size(DRAWINDICES); // the lump holds triangles
            std::vector<size_t> order;
            for (size_t g = 0; g < pending.size(); g++)
            {
                total += pending[g].extra;
                order.push_back(g);
            }
            std::sort(order.begin(), order.end(), [this](size_t a, size_t b) { return pending[a].extra > pending[b].extra; });
            double budget = portals ? GRID_BUDGET : GRID_BUDGET_ONE_CELL;
            std::vector<bool> fallback(pending.size(), false);
            for (size_t k = 0; k < order.size() && total > budget && pending[order[k]].extra > 0.0; k++)
            {
                fallback[order[k]] = true;
                total -= pending[order[k]].extra;
                dense++;
            }
            for (size_t g = 0; g < pending.size(); g++)
            {
                if (fallback[g])
                {
                    continue;
                }
                soup_grids[pending[g].soup].push_back(grids.size());
                grids.push_back(pending[g].grid);
                const std::vector<Position> &q = pending[g].quads;
                for (size_t k = 0; k + 3 < q.size(); k += 4)
                {
                    surface.add(q[k], q[k + 1], q[k + 3], pending[g].grid.material_id);
                    surface.add(q[k], q[k + 3], q[k + 2], pending[g].grid.material_id);
                    surface.add(q[k], q[k + 1], q[k + 2], pending[g].grid.material_id);
                    surface.add(q[k + 2], q[k + 1], q[k + 3], pending[g].grid.material_id);
                }
            }
            pending.clear();
        }

    private:
        // whether a cell of the grid gives a triangle that is a line, split along either diagonal
        // (mp_porto_b1: a gable wall whose base has a vertex in its middle). The original compile
        // left that triangle out of the draw surfaces and the collision; written as a grid,
        // this q3map stops on it ("Degenerate triangle given to DeriveTextureVectors"). The draw
        // triangles are written for such a patch instead
        static bool degenerate_cell(const std::vector<Position> &points, const std::vector<std::vector<unsigned int> > &rows)
        {
            for (size_t r = 0; r + 1 < rows.size(); r++)
            {
                for (size_t c = 0; c + 1 < rows[r].size() && c + 1 < rows[r + 1].size(); c++)
                {
                    const Position &a = points[rows[r][c]], &b = points[rows[r][c + 1]], &d = points[rows[r + 1][c]], &e = points[rows[r + 1][c + 1]];
                    const Position *triangles[4][3] = { { &a, &b, &e }, { &a, &e, &d }, { &a, &b, &d }, { &b, &e, &d } };
                    for (int t = 0; t < 4; t++)
                    {
                        const Position &p = *triangles[t][0], &q = *triangles[t][1], &o = *triangles[t][2];
                        double longest = std::max((q - p).length(), std::max((o - q).length(), (p - o).length()));
                        if (longest <= 0.0 || cross(q - p, o - p).length() / longest < DEGENERATE_GRID_TRIANGLE)
                        {
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        struct DrawTriangle
        {
            unsigned int soup;
            unsigned int material_id;
            unsigned int v[3];
        };

        static const long long MAX_CELLS = 4096; // larger triangles are not put in the cells

        std::vector<DrawTriangle> draw_triangles;
        std::unordered_map<long long, std::vector<unsigned int> > cells;
        std::vector<unsigned int> large; // draw triangles spanning more than MAX_CELLS cells
        const DrawVertex1 *draw_vertices;

        // a grid read, kept until all are known (see build)
        struct Pending
        {
            Grid grid;
            unsigned int soup;
            std::vector<Position> quads; // 4 corners per quad: a b c d
            double extra;                // triangles it adds to the original's
        };
        std::vector<Pending> pending;

        static long long cell(double value)
        {
            return (long long) floor(value / CELL);
        }

        Position draw_position(unsigned int index) const
        {
            return vertex_position(draw_vertices[index]);
        }

        void index_draw_triangles(BSP_Handle *bsp)
        {
            draw_vertices = bsp->array<DrawVertex1>(DRAWVERTICES);
            const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
            const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
            unsigned int vertex_count = bsp->size(DRAWVERTICES), triangle_count = bsp->size(DRAWINDICES);

            // only the materials of the terrain collision patches
            std::set<std::string> terrain_materials;
            const PatchCollision *patches = bsp->array<PatchCollision>(PATCHCOLLISIONS);
            for (unsigned int i = 0; i < bsp->size(PATCHCOLLISIONS); i++)
            {
                if (patches[i].flags == 1)
                {
                    terrain_materials.insert(material_name(bsp, patches[i].material_id));
                }
            }

            for (unsigned int s = 0; s < bsp->size(TRIANGLESOUPS); s++)
            {
                const TriangleSoup &soup = soups[s];
                if ((soup.triangle_length % 3) || (soup.triangle_offset % 3) || !terrain_materials.count(material_name(bsp, soup.material_id)))
                {
                    continue;
                }
                for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
                {
                    unsigned int t = soup.triangle_offset / 3 + i;
                    if (t >= triangle_count)
                    {
                        break;
                    }
                    DrawTriangle triangle;
                    triangle.soup = s;
                    triangle.material_id = soup.material_id;
                    bool valid = true;
                    for (int v = 0; v < 3; v++)
                    {
                        triangle.v[v] = soup.vertex_offset + indices[t].vertex[v];
                        valid = valid && triangle.v[v] < vertex_count;
                    }
                    if (!valid)
                    {
                        continue;
                    }

                    Position a = draw_position(triangle.v[0]), b = draw_position(triangle.v[1]), c = draw_position(triangle.v[2]);
                    if (cross(b - a, c - a).length() < 0.001)
                    {
                        continue;
                    }
                    unsigned int id = draw_triangles.size();
                    draw_triangles.push_back(triangle);
                    long long x0 = cell(std::min(a.x, std::min(b.x, c.x)) - MATCH), x1 = cell(std::max(a.x, std::max(b.x, c.x)) + MATCH);
                    long long y0 = cell(std::min(a.y, std::min(b.y, c.y)) - MATCH), y1 = cell(std::max(a.y, std::max(b.y, c.y)) + MATCH);
                    long long z0 = cell(std::min(a.z, std::min(b.z, c.z)) - MATCH), z1 = cell(std::max(a.z, std::max(b.z, c.z)) + MATCH);
                    if ((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > MAX_CELLS)
                    {
                        large.push_back(id); // e.g. a sky or a big slanted face: checked everywhere
                        continue;
                    }
                    for (long long x = x0; x <= x1; x++)
                        for (long long y = y0; y <= y1; y++)
                            for (long long z = z0; z <= z1; z++)
                                cells[BrushLookup::key(x, y, z)].push_back(id);
                }
            }
        }

        // the rows of a collision patch: count vertices, row by row, and the triangles of the quads.
        // The compiler drops degenerate triangles, so a quad may have fewer than two; the column
        // count is the one for which every triangle lies within one quad (most whole quads first).
        static bool grid_layout(unsigned int count, const std::vector<unsigned int> &list, std::vector<std::vector<unsigned int> > &rows, std::vector<std::vector<bool> > &turned)
        {
            if (list.empty() || list.size() % 3)
            {
                return false;
            }
            unsigned int best_columns = 0, best_whole = 0;
            std::vector<bool> best_diagonal;
            for (unsigned int columns = 2; columns <= count / 2; columns++)
            {
                if (count % columns)
                {
                    continue;
                }
                unsigned int height = count / columns;
                // triangles per quad, and the quads split along their a-d diagonal
                std::vector<unsigned int> seen((height - 1) * (columns - 1), 0);
                std::vector<bool> diagonal((height - 1) * (columns - 1), false);
                bool valid = true;
                for (size_t t = 0; t + 2 < list.size() && valid; t += 3)
                {
                    unsigned int r[3], c[3];
                    for (int v = 0; v < 3; v++)
                    {
                        valid = valid && list[t + v] < count;
                        r[v] = list[t + v] / columns;
                        c[v] = list[t + v] % columns;
                    }
                    if (!valid)
                    {
                        break;
                    }
                    unsigned int r0 = std::min(r[0], std::min(r[1], r[2])), c0 = std::min(c[0], std::min(c[1], c[2]));
                    unsigned int r1 = std::max(r[0], std::max(r[1], r[2])), c1 = std::max(c[0], std::max(c[1], c[2]));
                    if (r1 != r0 + 1 || c1 != c0 + 1)
                    {
                        valid = false;
                        break;
                    }
                    unsigned int quad = r0 * (columns - 1) + c0;
                    seen[quad]++;
                    bool has_a = false, has_d = false;
                    for (int v = 0; v < 3; v++)
                    {
                        has_a = has_a || (r[v] == r0 && c[v] == c0);
                        has_d = has_d || (r[v] == r1 && c[v] == c1);
                    }
                    if (has_a && has_d)
                    {
                        diagonal[quad] = true;
                    }
                }
                unsigned int whole = 0;
                for (size_t q = 0; q < seen.size() && valid; q++)
                {
                    valid = seen[q] <= 2;
                    whole += seen[q] == 2;
                }
                if (valid && whole > best_whole)
                {
                    best_columns = columns;
                    best_whole = whole;
                    best_diagonal = diagonal;
                }
            }
            if (!best_columns)
            {
                return false;
            }

            unsigned int columns = best_columns, height = count / columns;
            rows.assign(height, std::vector<unsigned int>(columns));
            turned.assign(height - 1, std::vector<bool>(columns - 1));
            for (unsigned int i = 0; i < height; i++)
            {
                for (unsigned int j = 0; j < columns; j++)
                {
                    rows[i][j] = i * columns + j;
                    if (i + 1 < height && j + 1 < columns)
                    {
                        turned[i][j] = best_diagonal[i * (columns - 1) + j];
                    }
                }
            }
            return true;
        }

        // the nearest draw triangle of the material within MATCH, or -1
        int nearest_triangle(BSP_Handle *bsp, const Position &point, unsigned int material_id, double &distance) const
        {
            int best = -1;
            double best_squared = MATCH * MATCH;
            std::vector<unsigned int> candidates(large);
            std::unordered_map<long long, std::vector<unsigned int> >::const_iterator it = cells.find(BrushLookup::key(cell(point.x), cell(point.y), cell(point.z)));
            if (it != cells.end())
            {
                candidates.insert(candidates.end(), it->second.begin(), it->second.end());
            }
            for (size_t i = 0; i < candidates.size(); i++)
            {
                const DrawTriangle &triangle = draw_triangles[candidates[i]];
                if (triangle.material_id != material_id && strcmp(material_name(bsp, triangle.material_id), material_name(bsp, material_id)))
                {
                    continue;
                }
                CollisionLookup::Triangle candidate;
                for (int v = 0; v < 3; v++)
                {
                    candidate.p[v] = draw_position(triangle.v[v]);
                }
                double squared = CollisionLookup::distance_squared(point, candidate);
                if (squared <= best_squared)
                {
                    best_squared = squared;
                    best = candidates[i];
                }
            }
            distance = sqrt(best_squared);
            return best;
        }

        // texture coordinates and colour of a point on a draw triangle (barycentric, clamped)
        DrawVertex1 interpolate(const DrawTriangle &triangle, const Position &point) const
        {
            const DrawVertex1 &a = draw_vertices[triangle.v[0]], &b = draw_vertices[triangle.v[1]], &c = draw_vertices[triangle.v[2]];
            Position pa = vertex_position(a), pb = vertex_position(b), pc = vertex_position(c);
            Vector normal = cross(pb - pa, pc - pa);
            double area = dot(normal, normal);
            double w[3] = { 1.0 / 3, 1.0 / 3, 1.0 / 3 };
            if (area > 0.0)
            {
                w[0] = dot(cross(pc - pb, point - pb), normal) / area;
                w[1] = dot(cross(pa - pc, point - pc), normal) / area;
                w[2] = dot(cross(pb - pa, point - pa), normal) / area;
                double sum = 0.0;
                for (int k = 0; k < 3; k++)
                {
                    w[k] = std::max(0.0, w[k]);
                    sum += w[k];
                }
                for (int k = 0; k < 3; k++)
                {
                    w[k] = sum > 0.0 ? w[k] / sum : 1.0 / 3;
                }
            }

            DrawVertex1 vertex = a;
            vertex.position[0] = (float) point.x;
            vertex.position[1] = (float) point.y;
            vertex.position[2] = (float) point.z;
            for (int k = 0; k < 2; k++)
            {
                vertex.st[k] = (float) (w[0] * a.st[k] + w[1] * b.st[k] + w[2] * c.st[k]);
                vertex.lightmap[k] = (float) (w[0] * a.lightmap[k] + w[1] * b.lightmap[k] + w[2] * c.lightmap[k]);
            }
            unsigned int rgba = 0;
            for (int k = 0; k < 4; k++)
            {
                double channel = w[0] * ((a.rgba >> (8 * k)) & 0xff) + w[1] * ((b.rgba >> (8 * k)) & 0xff) + w[2] * ((c.rgba >> (8 * k)) & 0xff);
                rgba |= (unsigned int) std::min(255.0, std::max(0.0, floor(channel + 0.5))) << (8 * k);
            }
            vertex.rgba = rgba;
            return vertex;
        }

        bool add_grid(BSP_Handle *bsp, unsigned int material_id, const std::vector<Position> &points, std::vector<std::vector<unsigned int> > &rows, std::vector<std::vector<bool> > &turned)
        {
            unsigned int height = rows.size(), width = rows[0].size();
            if (height > MAX_PATCH_SIZE || width > MAX_PATCH_SIZE)
            {
                return false;
            }

            // attributes from the draw surface; vertices off it (parts the compiler did not draw)
            // copy them from the nearest vertex on it
            Grid grid;
            grid.material_id = material_id;
            grid.rows.assign(height, std::vector<DrawVertex1>(width));
            std::vector<std::vector<int> > source(height, std::vector<int>(width, -1));
            std::map<unsigned int, unsigned int> soup_votes;
            unsigned int matched = 0;
            for (unsigned int i = 0; i < height; i++)
            {
                for (unsigned int j = 0; j < width; j++)
                {
                    double distance;
                    const Position &point = points[rows[i][j]];
                    int t = nearest_triangle(bsp, point, material_id, distance);
                    if (t >= 0)
                    {
                        grid.rows[i][j] = interpolate(draw_triangles[t], point);
                        source[i][j] = t;
                        soup_votes[draw_triangles[t].soup]++;
                        matched++;
                    }
                }
            }
            if (matched * 2 < width * height) // mostly not drawn: left to the draw triangles
            {
                return false;
            }

            // the triangles the grid adds to the draw triangles it replaces (see build): one draw
            // triangle is found per vertex, an undecimated grid has about 2 per vertex
            std::set<int> drawn;
            for (unsigned int i = 0; i < height; i++)
            {
                drawn.insert(source[i].begin(), source[i].end());
            }
            drawn.erase(-1);
            double grid_triangles = 2.0 * (height - 1) * (width - 1);
            double extra = std::max(0.0, grid_triangles - 2.0 * drawn.size());
            for (unsigned int i = 0; i < height; i++)
            {
                for (unsigned int j = 0; j < width; j++)
                {
                    if (source[i][j] >= 0)
                    {
                        continue;
                    }
                    unsigned int best = 0xffffffff, bi = 0, bj = 0;
                    for (unsigned int y = 0; y < height; y++)
                    {
                        for (unsigned int x = 0; x < width; x++)
                        {
                            unsigned int d = (y > i ? y - i : i - y) + (x > j ? x - j : j - x);
                            if (source[y][x] >= 0 && d < best)
                            {
                                best = d;
                                bi = y;
                                bj = x;
                            }
                        }
                    }
                    const Position &point = points[rows[i][j]];
                    grid.rows[i][j] = grid.rows[bi][bj];
                    grid.rows[i][j].position[0] = (float) point.x;
                    grid.rows[i][j].position[1] = (float) point.y;
                    grid.rows[i][j].position[2] = (float) point.z;
                }
            }

            // the map writes quad (i, j) as (a, b, c) + (c, b, d); keep the side the draw
            // triangles face, mirroring the columns otherwise
            double facing = 0.0;
            for (unsigned int i = 0; i + 1 < height; i++)
            {
                for (unsigned int j = 0; j + 1 < width; j++)
                {
                    if (source[i][j] < 0)
                    {
                        continue;
                    }
                    const DrawTriangle &triangle = draw_triangles[source[i][j]];
                    Vector drawn = cross(draw_position(triangle.v[1]) - draw_position(triangle.v[0]), draw_position(triangle.v[2]) - draw_position(triangle.v[0]));
                    const Position &a = points[rows[i][j]], &b = points[rows[i][j + 1]], &c = points[rows[i + 1][j]], &d = points[rows[i + 1][j + 1]];
                    Vector written = cross(b - a, c - a) + cross(b - c, d - c);
                    double length = written.length() * drawn.length();
                    if (length > 0.0)
                    {
                        facing += dot(written, drawn) / length;
                    }
                }
            }
            if (facing < 0.0)
            {
                for (unsigned int i = 0; i < height; i++)
                {
                    std::reverse(grid.rows[i].begin(), grid.rows[i].end());
                    std::reverse(rows[i].begin(), rows[i].end());
                }
                for (unsigned int i = 0; i + 1 < height; i++)
                {
                    std::reverse(turned[i].begin(), turned[i].end());
                    for (unsigned int j = 0; j + 1 < width; j++)
                    {
                        turned[i][j] = !turned[i][j]; // the a-d diagonal becomes the b-c one
                    }
                }
            }
            grid.turned = turned;

            unsigned int soup = 0, votes = 0;
            for (std::map<unsigned int, unsigned int>::const_iterator it = soup_votes.begin(); it != soup_votes.end(); ++it)
            {
                if (it->second > votes)
                {
                    soup = it->first;
                    votes = it->second;
                }
            }
            Pending kept;
            kept.grid = grid;
            kept.soup = soup;
            kept.extra = extra;
            for (unsigned int i = 0; i + 1 < height; i++)
            {
                for (unsigned int j = 0; j + 1 < width; j++)
                {
                    kept.quads.push_back(points[rows[i][j]]);
                    kept.quads.push_back(points[rows[i][j + 1]]);
                    kept.quads.push_back(points[rows[i + 1][j]]);
                    kept.quads.push_back(points[rows[i + 1][j + 1]]);
                }
            }
            pending.push_back(kept);
            return true;
        }
    };

    const double TerrainGridSet::CELL = 64.0;
    const double TerrainGridSet::MATCH = 1.0;

    void write_terrain_grid(FILE *output, BSP_Handle *bsp, const TerrainGridSet::Grid &grid, unsigned int contents, unsigned int lightmap_sample_size, const Settings &settings, const Position &origin)
    {
        std::string name = map_texture_name(material_name(bsp, grid.material_id), settings, settings.caulk_triangles);
        unsigned int height = grid.rows.size(), width = grid.rows[0].size();

        fprintf(output, " {\n  patchTerrainDef3\n  {\n   %s\n   ( %u %u %u 0 0 %u 8 )\n(\n", name.c_str(), height, width, contents, lightmap_sample_size);
        for (unsigned int i = 0; i < height; i++)
        {
            fprintf(output, "(");
            for (unsigned int j = 0; j < width; j++)
            {
                bool turned = i + 1 < height && j + 1 < width && grid.turned[i][j];
                write_vertex(output, grid.rows[i][j], settings, turned, origin);
            }
            fprintf(output, " )\n");
        }
        fprintf(output, ")\n  }\n }\n");
    }

    // Draw vertices are rounded to about 0.25 units, so one source point can become several draw
    // vertices up to 0.5 apart, with slivers between them that q3map's merged terrain polygons
    // cannot be triangulated with ("triangulation failed!"). Vertices of a surface closer than
    // WELD_DISTANCE are welded onto the "roundest" of them (whole units before halves; the same
    // choice in every surface, so neighbouring surfaces stay closed): an edge collapse, the
    // triangles between them disappear. Returns the number of vertices welded.
    const double WELD_DISTANCE = 0.5;

    inline int roundness(const Position &p)
    {
        int score = 0;
        const double c[3] = { p.x, p.y, p.z };
        for (int i = 0; i < 3; i++)
        {
            score += (fabs(c[i] - floor(c[i] + 0.5)) < 0.001) ? 2 : (fabs(c[i] * 2.0 - floor(c[i] * 2.0 + 0.5)) < 0.001) ? 1 : 0;
        }
        return score;
    }

    template <typename DrawVertex>
    unsigned int weld_close_vertices(const DrawVertex *vertices, std::vector<IndexedTriangle> &triangles)
    {
        std::vector<unsigned int> used;
        for (size_t t = 0; t < triangles.size(); t++)
        {
            for (int v = 0; v < 3; v++)
            {
                used.push_back(triangles[t].v[v]);
            }
        }
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        if (used.size() < 2)
        {
            return 0;
        }

        // roundest first; ties by position, so the choice does not depend on the surface
        std::vector<std::pair<Position, unsigned int> > order;
        for (size_t i = 0; i < used.size(); i++)
        {
            order.push_back(std::make_pair(vertex_position(vertices[used[i]]), used[i]));
        }
        std::sort(order.begin(), order.end(), [](const std::pair<Position, unsigned int> &a, const std::pair<Position, unsigned int> &b)
        {
            int ra = roundness(a.first), rb = roundness(b.first);
            if (ra != rb) return ra > rb;
            if (a.first.x != b.first.x) return a.first.x < b.first.x;
            if (a.first.y != b.first.y) return a.first.y < b.first.y;
            if (a.first.z != b.first.z) return a.first.z < b.first.z;
            return a.second < b.second;
        });

        // grid of cells WELD_DISTANCE wide: the neighbours of a vertex are in the 27 cells around it
        std::unordered_map<long long, std::vector<size_t> > cells;
        auto cell_key = [](long long x, long long y, long long z) { return (x * 73856093LL) ^ (y * 19349663LL) ^ (z * 83492791LL); };
        auto cell_of = [](double c) { return (long long) floor(c / WELD_DISTANCE); };
        for (size_t i = 0; i < order.size(); i++)
        {
            const Position &p = order[i].first;
            cells[cell_key(cell_of(p.x), cell_of(p.y), cell_of(p.z))].push_back(i);
        }

        std::unordered_map<unsigned int, unsigned int> target; // vertex: the vertex it is welded onto
        std::vector<bool> assigned(order.size(), false);
        unsigned int count = 0;
        for (size_t i = 0; i < order.size(); i++)
        {
            if (assigned[i])
            {
                continue;
            }
            assigned[i] = true;
            const Position &p = order[i].first;
            long long cx = cell_of(p.x), cy = cell_of(p.y), cz = cell_of(p.z);
            for (long long dx = -1; dx <= 1; dx++)
                for (long long dy = -1; dy <= 1; dy++)
                    for (long long dz = -1; dz <= 1; dz++)
                    {
                        std::unordered_map<long long, std::vector<size_t> >::const_iterator it = cells.find(cell_key(cx + dx, cy + dy, cz + dz));
                        if (it == cells.end())
                        {
                            continue;
                        }
                        for (size_t k = 0; k < it->second.size(); k++)
                        {
                            size_t j = it->second[k];
                            if (!assigned[j] && (order[j].first - p).length() <= WELD_DISTANCE + 0.001)
                            {
                                assigned[j] = true;
                                target[order[j].second] = order[i].second;
                                count++;
                            }
                        }
                    }
        }
        if (!count)
        {
            return 0;
        }

        std::vector<IndexedTriangle> kept;
        for (size_t t = 0; t < triangles.size(); t++)
        {
            IndexedTriangle triangle = triangles[t];
            Position before[3], after[3];
            for (int v = 0; v < 3; v++)
            {
                before[v] = vertex_position(vertices[triangle.v[v]]);
                std::unordered_map<unsigned int, unsigned int>::const_iterator it = target.find(triangle.v[v]);
                if (it != target.end())
                {
                    triangle.v[v] = it->second;
                }
                after[v] = vertex_position(vertices[triangle.v[v]]);
            }
            if (triangle.v[0] == triangle.v[1] || triangle.v[1] == triangle.v[2] || triangle.v[0] == triangle.v[2])
            {
                continue;
            }
            // collapsed to a sliver, or turned over by the move
            Vector n_before = cross(before[1] - before[0], before[2] - before[0]);
            Vector n_after = cross(after[1] - after[0], after[2] - after[0]);
            double longest = std::max((after[1] - after[0]).length(), std::max((after[2] - after[1]).length(), (after[0] - after[2]).length()));
            if (n_after.length() < 0.001 || n_after.length() / longest < SLIVER_HEIGHT || dot(n_before, n_after) <= 0.0)
            {
                continue;
            }
            kept.push_back(triangle);
        }
        triangles.swap(kept);
        return count;
    }

    template <typename DrawVertex>
    void write_model_triangles(BSP_Handle *bsp, FILE *output, const Settings &settings, const Model &model, const BrushLookup &lookup, const CollisionLookup &collision, const CurveSet *curve_set, const TerrainGridSet *grid_set, const Position &origin, const std::vector<int> &soup_groups, int group, unsigned int &written, unsigned int &skipped, unsigned int &snapped, unsigned int &covered, unsigned int &welded_vertices)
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
            if ((soup.triangle_length % 3) || (soup.triangle_offset % 3) || (s < soup_groups.size() ? soup_groups[s] : -1) != group)
            {
                continue;
            }

            const char *material = material_name(bsp, soup.material_id);
            unsigned int lightmap_sample_size = (settings.map_version != 1) ? 0 :
                settings.face_sample_sizes ? coarse_sample_size(soup_sample_size<DrawVertex>(bsp, soup)) : patch_sample_size<DrawVertex>(bsp, soup, map_size);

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

                // drawn by a curve
                if (curve_set && curve_set->claimed.count(t))
                {
                    continue;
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

            if (settings.map_version == 1 && settings.weld_terrain)
            {
                welded_vertices += weld_close_vertices(vertices, triangles);
            }

            if (curve_set)
            {
                std::unordered_map<unsigned int, std::vector<unsigned int> >::const_iterator it = curve_set->soup_curves.find(s);
                if (it != curve_set->soup_curves.end())
                {
                    for (size_t c = 0; c < it->second.size(); c++)
                    {
                        curve_set->write(output, bsp, curve_set->curves[it->second[c]], lightmap_sample_size, settings, origin);
                    }
                }
            }

            if (grid_set)
            {
                std::unordered_map<unsigned int, std::vector<unsigned int> >::const_iterator it = grid_set->soup_grids.find(s);
                if (it != grid_set->soup_grids.end())
                {
                    for (size_t g = 0; g < it->second.size(); g++)
                    {
                        const TerrainGridSet::Grid &grid = grid_set->grids[it->second[g]];
                        write_terrain_grid(output, bsp, grid, material_contents(bsp, grid.material_id), lightmap_sample_size, settings, origin);
                    }
                }
            }

            TJunctionRemover<DrawVertex>(vertices, triangles).run();

            if (settings.map_version == 1)
            {
                MovedVertices moved;
                if (settings.map_brushes && settings.snap_terrain)
                {
                    snapped += snap_to_brush_corners(vertices, triangles, lookup, moved);
                }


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
                    if (solid && grid_set && grid_set->surface.collides(position, soup.material_id, bsp))
                    {
                        covered++; // drawn by a grid
                        continue;
                    }
                    groups[solid ? 0 : 1].push_back(triangles[i]);
                }

                for (int g = 0; g < 2; g++)
                {
                    write_patches(output, vertices, groups[g], material, g ? (contents | CONTENTS_NONCOLLIDING) : contents, lightmap_sample_size, settings, origin, moved);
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
    shared_plane_points.clear();
    exact_plane_points = settings.exact_plane_points;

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

namespace
{
    ////////////////////////////////////////////////////////////////
    // Occluders and cullgroups (CoD1)
    ////////////////////////////////////////////////////////////////
    //
    // common/occluder brushes hide what is behind them from the renderer; the compiler keeps
    // their planes (lumps 12 and 13). func_cullgroup entities group detail surfaces that are
    // culled together; the compiler keeps a range of triangle soups for each (lump 9).

    const double OCCLUDER_INSET = 0.25, OCCLUDER_GRID = 0.25;

    unsigned int write_occluder_brushes(BSP_Handle *bsp, FILE *output, const Settings &settings, unsigned int &brush_i)
    {
        if (!bsp->exists(OCCLUDER) || !bsp->exists(OCCLUDERPLANES))
        {
            return 0;
        }
        const Occluder *occluders = bsp->array<Occluder>(OCCLUDER);
        const OccluderPlane *occluder_planes = bsp->array<OccluderPlane>(OCCLUDERPLANES);
        const Plane *bsp_planes = bsp->array<Plane>(PLANES);
        unsigned int plane_count = bsp->size(PLANES);

        unsigned int written = 0;
        for (unsigned int o = 0; o < bsp->size(OCCLUDER); o++)
        {
            std::vector<BrushPlane> planes;
            for (unsigned int i = 0; i < occluders[o].plane_count; i++)
            {
                unsigned int k = occluders[o].first_plane + i;
                if (k >= bsp->size(OCCLUDERPLANES) || occluder_planes[k].plane >= plane_count)
                {
                    break;
                }
                const Plane &p = bsp_planes[occluder_planes[k].plane];
                BrushPlane plane;
                plane.normal = Normal(p.normal[0], p.normal[1], p.normal[2]);
                // a bit smaller: q3map also aborts when vertices of the surfaces around end up on
                // the occluder's edges; the occlusion hardly changes
                plane.distance = p.distance - OCCLUDER_INSET;
                plane.material_id = 0;
                planes.push_back(plane);
            }

            std::vector<Position> points;
            std::vector<unsigned int> materials;
            std::vector<Winding> windings;
            brush_faces(planes, points, materials, &windings);
            if (planes.size() != occluders[o].plane_count || materials.size() < 4)
            {
                fprintf(stderr, "WARNING: occluder %u has no volume, skipped\n", o);
                continue;
            }

            // each face through three of its corners, rounded to the grid: q3map aborts
            // ("unmatched edge") when the faces of an occluder do not meet in exactly the same
            // edges, which the float planes of slanted occluders do not quite do
            fprintf(output, "// brush %u\n{\n", brush_i);
            brush_i++;
            for (size_t f = 0; f < materials.size(); f++)
            {
                Normal normal = map_plane_normal(points[f * 3], points[f * 3 + 1], points[f * 3 + 2]);
                Winding corners;
                for (size_t v = 0; v < windings[f].size(); v++)
                {
                    const Position &w = windings[f][v];
                    Position c(floor(w.x / OCCLUDER_GRID + 0.5) * OCCLUDER_GRID, floor(w.y / OCCLUDER_GRID + 0.5) * OCCLUDER_GRID, floor(w.z / OCCLUDER_GRID + 0.5) * OCCLUDER_GRID);
                    if (corners.empty() || (c - corners.back()).length() > OCCLUDER_GRID * 0.5)
                    {
                        corners.push_back(c);
                    }
                }
                double best = 0.0;
                size_t a = 0, b = 1, c = 2;
                for (size_t i = 0; i < corners.size(); i++)
                    for (size_t j = i + 1; j < corners.size(); j++)
                        for (size_t k = j + 1; k < corners.size(); k++)
                        {
                            double area = cross(corners[j] - corners[i], corners[k] - corners[i]).length();
                            if (area > best)
                            {
                                best = area;
                                a = i;
                                b = j;
                                c = k;
                            }
                        }
                if (best < OCCLUDER_GRID)
                {
                    write_brush(output, points[f * 3], points[f * 3 + 1], points[f * 3 + 2], "textures/common/occluder", settings);
                    continue;
                }
                if (dot(map_plane_normal(corners[a], corners[b], corners[c]), normal) < 0.0)
                {
                    std::swap(a, c);
                }
                write_brush(output, corners[a], corners[b], corners[c], "textures/common/occluder", settings);
            }
            fprintf(output, "}\n");
            written++;
        }
        return written;
    }

    // the cullgroup of each triangle soup, -1 for none
    std::vector<int> soup_cullgroups(BSP_Handle *bsp)
    {
        std::vector<int> groups(bsp->size(TRIANGLESOUPS), -1);
        if (!bsp->exists(CULLGROUPS))
        {
            return groups;
        }
        const Cullgroup *cullgroups = bsp->array<Cullgroup>(CULLGROUPS);
        for (unsigned int g = 0; g < bsp->size(CULLGROUPS); g++)
        {
            for (unsigned int s = cullgroups[g].first_soup; s < cullgroups[g].first_soup + cullgroups[g].soup_count && s < groups.size(); s++)
            {
                if (groups[s] < 0)
                {
                    groups[s] = (int) g;
                }
            }
        }
        return groups;
    }

    template <typename DrawVertex>
    void vote_cullgroup_brushes(BSP_Handle *bsp, const BrushLookup &lookup, const std::vector<unsigned int> &brush_ids, const std::vector<int> &soup_groups, std::vector<std::map<int, unsigned int> > &votes)
    {
        const DrawVertex *vertices = bsp->array<DrawVertex>(DRAWVERTICES);
        const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
        const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
        for (unsigned int s = 0; s < soup_groups.size(); s++)
        {
            if (soup_groups[s] < 0)
            {
                continue;
            }
            const TriangleSoup &soup = soups[s];
            for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
            {
                unsigned int t = soup.triangle_offset / 3 + i;
                if (t >= bsp->size(DRAWINDICES))
                {
                    break;
                }
                Position p[3];
                bool valid = true;
                for (int v = 0; v < 3 && valid; v++)
                {
                    unsigned int k = soup.vertex_offset + indices[t].vertex[v];
                    valid = k < bsp->size(DRAWVERTICES);
                    if (valid)
                    {
                        p[v] = vertex_position(vertices[k]);
                    }
                }
                Normal normal = valid ? cross(p[1] - p[0], p[2] - p[0]) : Normal(0, 0, 0);
                if (normal.length() < 1e-6)
                {
                    continue;
                }
                int id = lookup.brush_with_face((p[0] + p[1] + p[2]) / 3.0, normal / normal.length(), soup.material_id, bsp);
                if (id >= 0)
                {
                    votes[brush_ids[id]][soup_groups[s]]++;
                }
            }
        }
    }

    // the cullgroup of each brush of the world, -1 for none: the cullgroup whose triangles lie on
    // most of the brush's faces
    std::vector<int> cullgroup_brushes(BSP_Handle *bsp, const Model &model, const std::vector<unsigned int> &offsets, const std::vector<int> &soup_groups, unsigned int cullgroup_count)
    {
        std::vector<int> groups(bsp->size(BRUSHES), -1);
        BrushLookup lookup;
        std::vector<unsigned int> brush_ids; // lookup id -> brush
        std::vector<BrushPlane> planes;
        for (unsigned int b = model.brushes_offset; b < model.brushes_offset + model.brushes_size && b < bsp->size(BRUSHES); b++)
        {
            brush_planes(bsp, b, offsets, planes);
            if (planes.size() >= 6)
            {
                lookup.add(planes);
                brush_ids.push_back(b);
            }
        }

        std::vector<std::map<int, unsigned int> > votes(bsp->size(BRUSHES));
        vote_cullgroup_brushes<DrawVertex1>(bsp, lookup, brush_ids, soup_groups, votes);
        const Brush *brushes = bsp->array<Brush>(BRUSHES);
        for (size_t b = 0; b < votes.size(); b++)
        {
            // structural brushes stay in the world, where they seal the cells
            unsigned int contents = material_contents(bsp, brushes[b].material_id);
            if ((contents & 1) && !(contents & 0x8000000))
            {
                continue;
            }
            unsigned int best = 0;
            for (std::map<int, unsigned int>::const_iterator it = votes[b].begin(); it != votes[b].end(); it++)
            {
                if (it->second > best && it->first < (int) cullgroup_count)
                {
                    best = it->second;
                    groups[b] = it->first;
                }
            }
        }
        return groups;
    }

    ////////////////////////////////////////////////////////////////
    // Portal brushes (CoD1)
    ////////////////////////////////////////////////////////////////
    //
    // The mapper splits the world into cells with thin portal brushes: one face common/portal on
    // the portal plane, the others common/portalnodraw. The compiler removes them, but keeps the
    // portal polygons it made (lump 18, vertices in lump 11), clipped by the structural brushes,
    // once for each of the two cells. Each polygon becomes a portal brush again, enlarged a bit so
    // that it reaches into the walls around the opening.

    const double PORTAL_THICKNESS = 8.0; // the original maps use 8 - 16 units
    const double PORTAL_MAX_OVERLAP = 16.0; // how far an edge may be moved into the walls
    const double PORTAL_STEP = 0.5;
    const unsigned int PORTAL_FACE = 0xfffffff0, PORTAL_NODRAW_FACE = 0xfffffff1; // pseudo material ids

    struct PortalPolygon
    {
        Winding points;
        Normal normal;
        double distance;
        Position center;
    };

    const unsigned int CONTENTS_SOLID = 1, CONTENTS_DETAIL = 0x8000000;

    // structural brushes seal the cells; detail brushes do not
    bool is_structural(unsigned int contents)
    {
        return (contents & CONTENTS_SOLID) && !(contents & CONTENTS_DETAIL);
    }

    struct SolidBrush
    {
        std::vector<BrushPlane> planes;
        Position mins, maxs;
        size_t first_plane; // the planes before it are the bounds

        explicit SolidBrush(const std::vector<BrushPlane> &brush_planes) : planes(brush_planes), first_plane(6)
        {
            // the first 6 sides of a CoD1 brush are its bounds: -x +x -y +y -z +z
            mins = Position(-planes[0].distance, -planes[2].distance, -planes[4].distance);
            maxs = Position(planes[1].distance, planes[3].distance, planes[5].distance);
        }

        SolidBrush(const std::vector<BrushPlane> &brush_planes, const Position &brush_mins, const Position &brush_maxs) :
            planes(brush_planes), mins(brush_mins), maxs(brush_maxs), first_plane(0)
        {
        }

        bool contains(const Position &p) const
        {
            const double INSIDE = 0.01;
            if (p.x <= mins.x || p.y <= mins.y || p.z <= mins.z || p.x >= maxs.x || p.y >= maxs.y || p.z >= maxs.z)
            {
                return false;
            }
            for (size_t i = first_plane; i < planes.size(); i++)
            {
                if (dot(planes[i].normal, p) > planes[i].distance - INSIDE)
                {
                    return false;
                }
            }
            return true;
        }
    };

    bool coplanar(const BrushPlane &a, const BrushPlane &b)
    {
        double d = dot(a.normal, b.normal);
        return fabs(fabs(d) - 1.0) < 1e-4 && fabs(a.distance - (d > 0.0 ? b.distance : -b.distance)) < 0.1;
    }

    // inside a structural brush, or inside the body of another portal brush (skip: the portal
    // itself); the bodies of portals in the same plane do not count, they must not overlap
    bool in_structure(const std::vector<SolidBrush> &structural, const std::vector<SolidBrush> &portal_bodies, size_t skip, const Position &p)
    {
        for (size_t i = 0; i < structural.size(); i++)
        {
            if (structural[i].contains(p))
            {
                return true;
            }
        }
        for (size_t i = 0; i < portal_bodies.size(); i++)
        {
            if (i != skip && portal_bodies[i].contains(p) && !coplanar(portal_bodies[i].planes[0], portal_bodies[skip].planes[0]))
            {
                return true;
            }
        }
        return false;
    }

    // How far the edge a-b of a portal can be moved outward (along side, in the portal plane)
    // into the wall it lies against. The stored polygon stops at the wall face, also where the
    // wall has a pocket (e.g. the slot between a window pane and the wall around it) that a
    // brush lost by the compiler closed; without the brush the pocket leaks past the portal.
    // The edge moves to where it is inside structural brushes along its whole length and
    // through the portal thickness. It stays where it is if no part of it lies against a wall
    // (it would cross an opening into another cell) or if no such position exists.
    double portal_edge_overlap(const std::vector<SolidBrush> &structural, const std::vector<SolidBrush> &portal_bodies, size_t skip, const Position &previous, const Position &a, const Position &b, const Position &next, const Normal &side, const Normal &body)
    {
        Vector edge = b - a;
        double length = edge.length();
        if (length < 2.0)
        {
            return 0.0;
        }
        int samples = std::max(2, (int) ceil(length / 4.0));
        const double depths[3] = { 0.05, PORTAL_THICKNESS * 0.5, PORTAL_THICKNESS - 0.25 }; // the portal face and the body
        int steps = (int) (PORTAL_MAX_OVERLAP / PORTAL_STEP);

        double enter = 0.0, leave = PORTAL_MAX_OVERLAP; // all samples are solid between these
        bool against_wall = false;
        for (int i = 0; i <= samples; i++)
        {
            double t = 1.0 + (length - 2.0) * i / samples;
            for (int d = 0; d < 3; d++)
            {
                Position base = a + edge * (t / length) + body * depths[d];
                int first = -1, last = -1;
                for (int k = 1; k <= steps; k++)
                {
                    bool solid = in_structure(structural, portal_bodies, skip, base + side * (k * PORTAL_STEP));
                    if (solid && first < 0)
                    {
                        first = k;
                    }
                    if (first >= 0)
                    {
                        if (!solid)
                        {
                            break;
                        }
                        last = k;
                    }
                }
                if (first < 0)
                {
                    return 0.0;
                }
                against_wall = against_wall || first == 1;
                enter = std::max(enter, first * PORTAL_STEP);
                leave = std::min(leave, last * PORTAL_STEP);
            }
        }
        if (!against_wall || enter > leave)
        {
            return 0.0;
        }

        // moving the edge also moves its ends along the neighbouring edges: the whole moved edge,
        // corners included, has to be inside the walls (a corner can be past the end of a wall)
        Vector to_a = a - previous, to_b = b - next;
        if (to_a.length() < 1e-6 || to_b.length() < 1e-6)
        {
            return 0.0;
        }
        to_a /= to_a.length();
        to_b /= to_b.length();
        if (fabs(dot(to_a, side)) < 0.05 || fabs(dot(to_b, side)) < 0.05)
        {
            return 0.0;
        }
        for (double overlap = std::min(enter + 1.0, (enter + leave) * 0.5); overlap >= enter - 1e-6; overlap -= PORTAL_STEP)
        {
            Position moved_a = a + to_a * (overlap / dot(to_a, side));
            Position moved_b = b + to_b * (overlap / dot(to_b, side));
            Vector moved = moved_b - moved_a;
            double moved_length = moved.length();
            if (moved_length < 1.0 || dot(moved, edge) <= 0.0)
            {
                continue;
            }
            int count = std::max(2, (int) ceil(moved_length / 2.0));
            bool solid = true;
            for (int i = 0; i <= count && solid; i++)
            {
                double t = 0.25 + (moved_length - 0.5) * i / count;
                for (int d = 0; d < 3 && solid; d++)
                {
                    solid = in_structure(structural, portal_bodies, skip, moved_a + moved * (t / moved_length) + body * depths[d]);
                }
            }
            if (solid)
            {
                return overlap;
            }
        }
        return 0.0;
    }

    // true if the edge a-b of one polygon lies on an edge of the other (coplanar) polygon
    bool shared_portal_edge(const Position &a, const Position &b, const PortalPolygon &other)
    {
        const double TOLERANCE = 0.1;
        Vector direction = b - a;
        double length = direction.length();
        if (length < TOLERANCE)
        {
            return false;
        }
        direction /= length;
        for (size_t v = 0; v < other.points.size(); v++)
        {
            const Position &c = other.points[v], &d = other.points[(v + 1) % other.points.size()];
            // both ends of the other edge on the line a-b, and the edges overlap
            Vector ca = c - a, da = d - a;
            if ((ca - direction * dot(ca, direction)).length() > TOLERANCE || (da - direction * dot(da, direction)).length() > TOLERANCE)
            {
                continue;
            }
            double t0 = dot(ca, direction), t1 = dot(da, direction);
            if (std::max(t0, t1) > TOLERANCE && std::min(t0, t1) < length - TOLERANCE)
            {
                return true;
            }
        }
        return false;
    }

    // Two pieces of an opening in the same plane can leave a sliver between them where their
    // edges are not quite parallel (one was clipped by a sloped brush). If the edge a-b has such
    // a neighbour edge a few units outward, the side plane becomes that edge's line: the
    // sliver is covered, and the pieces still do not overlap.
    bool coplanar_neighbour_edge(const std::vector<PortalPolygon> &polygons, size_t i, const Position &a, const Position &b, const Normal &side, BrushPlane &plane)
    {
        const double MAX_GAP = 4.0, MIN_PARALLEL = 0.995;
        const PortalPolygon &polygon = polygons[i];
        Vector edge = b - a;
        double length = edge.length();
        if (length < 1.0)
        {
            return false;
        }
        Vector direction = edge / length;
        for (size_t j = 0; j < polygons.size(); j++)
        {
            const PortalPolygon &other = polygons[j];
            if (j == i || fabs(fabs(dot(other.normal, polygon.normal)) - 1.0) > 1e-4 || fabs(dot(polygon.normal, other.center) - polygon.distance) > 0.1)
            {
                continue;
            }
            for (size_t v = 0; v < other.points.size(); v++)
            {
                const Position &c = other.points[v], &d = other.points[(v + 1) % other.points.size()];
                Vector other_edge = d - c;
                double other_length = other_edge.length();
                if (other_length < 1.0 || fabs(dot(other_edge / other_length, direction)) < MIN_PARALLEL)
                {
                    continue;
                }
                // the other edge, as a side plane of this polygon (facing away from it)
                Normal normal = cross(other_edge, polygon.normal);
                normal /= normal.length();
                if (dot(normal, side) < 0.0)
                {
                    normal = -normal;
                }
                double distance = dot(normal, c);
                double gap_a = distance - dot(normal, a), gap_b = distance - dot(normal, b);
                if (gap_a < -0.1 || gap_b < -0.1 || std::max(gap_a, gap_b) > MAX_GAP || std::max(gap_a, gap_b) < 0.1)
                {
                    continue;
                }
                // the edges must lie side by side
                double t0 = dot(c - a, direction), t1 = dot(d - a, direction);
                if (std::max(t0, t1) < 1.0 || std::min(t0, t1) > length - 1.0)
                {
                    continue;
                }
                plane.normal = normal;
                plane.distance = distance;
                return true;
            }
        }
        return false;
    }

    // the part of a convex polygon on the front (keep_front) or back side of a plane
    Winding clip_winding(const Winding &points, const Normal &normal, double distance, bool keep_front)
    {
        const double ON = 0.01;
        Winding result;
        for (size_t i = 0; i < points.size(); i++)
        {
            const Position &a = points[i], &b = points[(i + 1) % points.size()];
            double da = dot(normal, a) - distance, db = dot(normal, b) - distance;
            if (!keep_front)
            {
                da = -da;
                db = -db;
            }
            if (da >= -ON)
            {
                result.push_back(a);
            }
            if ((da > ON && db < -ON) || (da < -ON && db > ON))
            {
                result.push_back(a + (b - a) * (da / (da - db)));
            }
        }
        return result;
    }

    double winding_area(const Winding &points, const Normal &normal)
    {
        Vector sum(0.0, 0.0, 0.0);
        for (size_t i = 0; i < points.size(); i++)
        {
            sum += cross(points[i], points[(i + 1) % points.size()]);
        }
        return fabs(dot(sum, normal)) * 0.5;
    }

    PortalPolygon portal_piece(const PortalPolygon &polygon, const Winding &points)
    {
        PortalPolygon piece = polygon;
        piece.points = points;
        piece.center = Position(0.0, 0.0, 0.0);
        for (size_t i = 0; i < points.size(); i++)
        {
            piece.center += points[i];
        }
        piece.center /= (double) points.size();
        return piece;
    }

    // the portal face of a portal brush (its first plane), clipped by the other planes
    Winding portal_face(const std::vector<BrushPlane> &planes)
    {
        const double SIZE = 262144.0;
        const Normal &normal = planes[0].normal;
        Vector u = fabs(normal.z) < 0.9 ? cross(normal, Normal(0, 0, 1)) : cross(normal, Normal(1, 0, 0));
        u /= u.length();
        Vector v = cross(normal, u);
        Position center = normal * planes[0].distance;
        Winding face;
        face.push_back(center + (-u - v) * SIZE);
        face.push_back(center + (u - v) * SIZE);
        face.push_back(center + (u + v) * SIZE);
        face.push_back(center + (-u + v) * SIZE);
        for (size_t p = 1; p < planes.size() && face.size() >= 3; p++)
        {
            face = clip_winding(face, planes[p].normal, planes[p].distance, false);
        }
        return face;
    }

    // true if the face (in the same plane) reaches into the portal brush given by its planes
    bool portal_faces_overlap(const Winding &face, const std::vector<BrushPlane> &other, const Normal &normal)
    {
        const double MIN_AREA = 0.01;
        Winding inside = face;
        for (size_t p = 2; p < other.size() && inside.size() >= 3; p++)
        {
            inside = clip_winding(inside, other[p].normal, other[p].distance - 0.01, false);
        }
        return inside.size() >= 3 && winding_area(inside, normal) > MIN_AREA;
    }

    // The corners of a fitted portal brush that are outside the walls. Each side is moved into its
    // wall on its own (portal_edge_overlap), as if the sides next to it stayed where they are;
    // where two moved sides meet, the corner can end up past the end of both walls, e.g. above
    // a door frame next to the ceiling. The brush then reaches into the gap behind the walls,
    // and q3map finds the same cell on both sides of the portal and ignores it.
    std::vector<Position> portal_corners_outside(const std::vector<SolidBrush> &structural, const std::vector<SolidBrush> &portal_bodies, size_t i, const std::vector<BrushPlane> &planes)
    {
        const double NUDGE = 0.25, SAMPLES = 8;
        const double depths[3] = { 0.05, PORTAL_THICKNESS * 0.5, PORTAL_THICKNESS - 0.25 };
        const std::vector<BrushPlane> &original = portal_bodies[i].planes; // the sides as the polygon gives them
        const Normal body = -planes[0].normal;
        std::vector<Position> outside;

        Winding face = portal_face(planes), polygon = portal_face(original);
        if (face.size() < 3 || polygon.size() < 3)
        {
            return outside;
        }
        Position centre(0.0, 0.0, 0.0);
        for (size_t v = 0; v < face.size(); v++)
        {
            centre += face[v];
        }
        centre /= (double) face.size();

        for (size_t v = 0; v < face.size(); v++)
        {
            const Position &corner = face[v];
            bool beyond = false;
            for (size_t p = 2; p < original.size() && !beyond; p++)
            {
                beyond = dot(original[p].normal, corner) > original[p].distance + 0.05;
            }
            if (!beyond)
            {
                continue;
            }

            // the area between the corner and the nearest corner of the polygon
            size_t nearest = 0;
            for (size_t k = 1; k < polygon.size(); k++)
            {
                if ((polygon[k] - corner).length() < (polygon[nearest] - corner).length())
                {
                    nearest = k;
                }
            }
            bool solid = true;
            for (int s = 0; s <= SAMPLES && solid; s++)
            {
                Position p = polygon[nearest] + (corner - polygon[nearest]) * (s / SAMPLES);
                Vector in = centre - p;
                if (in.length() > NUDGE)
                {
                    p += in * (NUDGE / in.length());
                }
                bool in_polygon = true;
                for (size_t k = 2; k < original.size() && in_polygon; k++)
                {
                    in_polygon = dot(original[k].normal, p) < original[k].distance - 0.01;
                }
                for (int d = 0; d < 3 && solid && !in_polygon; d++)
                {
                    solid = in_structure(structural, portal_bodies, i, p + body * depths[d]);
                }
            }
            if (!solid)
            {
                outside.push_back(corner);
            }
        }
        return outside;
    }

    // Moves sides of a fitted portal brush back (overlaps: how far each side, planes[2 + k], was
    // moved) until no corner is outside the walls: one of the sides at the corner if that is
    // enough, else all of them.
    void fit_portal_corners(const std::vector<SolidBrush> &structural, const std::vector<SolidBrush> &portal_bodies, size_t i, std::vector<BrushPlane> &planes, std::vector<double> &overlaps)
    {
        for (;;)
        {
            std::vector<Position> outside = portal_corners_outside(structural, portal_bodies, i, planes);
            if (outside.empty())
            {
                return;
            }
            const Position &corner = outside[0];
            std::vector<size_t> sides; // the moved sides at the corner, the least moved first
            for (size_t k = 0; k < overlaps.size(); k++)
            {
                if (overlaps[k] > 0.0 && fabs(dot(planes[k + 2].normal, corner) - planes[k + 2].distance) < 0.01)
                {
                    sides.push_back(k);
                }
            }
            if (sides.empty())
            {
                return; // not made by moving the sides
            }
            std::sort(sides.begin(), sides.end(), [&overlaps](size_t a, size_t b) { return overlaps[a] < overlaps[b]; });

            bool fixed = false;
            for (size_t s = 0; s < sides.size() && !fixed && sides.size() > 1; s++)
            {
                std::vector<BrushPlane> trial = planes;
                trial[sides[s] + 2].distance -= overlaps[sides[s]];
                if (portal_corners_outside(structural, portal_bodies, i, trial).size() < outside.size())
                {
                    planes = trial;
                    overlaps[sides[s]] = 0.0;
                    fixed = true;
                }
            }
            if (!fixed)
            {
                for (size_t s = 0; s < sides.size(); s++)
                {
                    planes[sides[s] + 2].distance -= overlaps[sides[s]];
                    overlaps[sides[s]] = 0.0;
                }
            }
        }
    }

    // The compiler can store portals of the same plane that overlap (between different cells);
    // overlapping portal brushes make q3map abort. The part of a portal that is covered by an
    // earlier one is cut away; the rest is split into convex pieces.
    std::vector<PortalPolygon> remove_portal_overlaps(const std::vector<PortalPolygon> &polygons)
    {
        const double MIN_AREA = 0.5;
        std::vector<PortalPolygon> result;
        for (size_t i = 0; i < polygons.size(); i++)
        {
            std::vector<PortalPolygon> pieces(1, polygons[i]);
            for (size_t j = 0; j < result.size() && !pieces.empty(); j++)
            {
                const PortalPolygon &other = result[j];
                double d = dot(other.normal, polygons[i].normal);
                if (fabs(fabs(d) - 1.0) > 1e-4 || fabs(dot(polygons[i].normal, other.center) - polygons[i].distance) > 0.1)
                {
                    continue;
                }

                std::vector<PortalPolygon> next;
                for (size_t k = 0; k < pieces.size(); k++)
                {
                    // the part inside the other polygon (clipped by all its sides)
                    Winding inside = pieces[k].points;
                    std::vector<std::pair<Normal, double> > sides;
                    for (size_t v = 0; v < other.points.size() && inside.size() >= 3; v++)
                    {
                        const Position &a = other.points[v], &b = other.points[(v + 1) % other.points.size()];
                        Normal side = cross(b - a, other.normal);
                        if (side.length() < 1e-6)
                        {
                            continue;
                        }
                        side /= side.length();
                        if (dot(side, other.center - a) > 0.0)
                        {
                            side = -side;
                        }
                        sides.push_back(std::make_pair(side, dot(side, a)));
                        inside = clip_winding(inside, side, dot(side, a), false);
                    }
                    if (inside.size() < 3 || winding_area(inside, other.normal) < MIN_AREA)
                    {
                        next.push_back(pieces[k]);
                        continue;
                    }

                    // the rest: outside the first side, else outside the second side, ...
                    Winding rest = pieces[k].points;
                    for (size_t e = 0; e < sides.size() && rest.size() >= 3; e++)
                    {
                        Winding outside = clip_winding(rest, sides[e].first, sides[e].second, true);
                        if (outside.size() >= 3 && winding_area(outside, other.normal) >= MIN_AREA)
                        {
                            next.push_back(portal_piece(pieces[k], outside));
                        }
                        rest = clip_winding(rest, sides[e].first, sides[e].second, false);
                    }
                }
                pieces.swap(next);
            }
            result.insert(result.end(), pieces.begin(), pieces.end());
        }
        return result;
    }

    ////////////////////////////////////////////////////////////////
    // Sealing brushes (CoD1)
    ////////////////////////////////////////////////////////////////

    // The cluster of the leaf holding a point in the original BSP tree (-1: solid or outside).
    // Lump problems answer 0 (open), which never asks for a sealing brush.
    struct OriginalTree
    {
        const Node *nodes;
        const Leaf *leaves;
        const Plane *planes;
        unsigned int node_count, leaf_count, plane_count;

        explicit OriginalTree(BSP_Handle *bsp) :
            nodes(bsp->array<Node>(NODES)), leaves(bsp->array<Leaf>(LEAVES)), planes(bsp->array<Plane>(PLANES)),
            node_count(bsp->size(NODES)), leaf_count(bsp->size(LEAVES)), plane_count(bsp->size(PLANES))
        {
        }

        int cluster(const Position &p) const
        {
            int n = 0;
            for (unsigned int depth = 0; n >= 0; depth++)
            {
                if ((unsigned int) n >= node_count || depth > 4096 || (unsigned int) nodes[n].unknown[0] >= plane_count)
                {
                    return 0;
                }
                const Plane &plane = planes[nodes[n].unknown[0]];
                double d = plane.normal[0] * p.x + plane.normal[1] * p.y + plane.normal[2] * p.z - plane.distance;
                n = d >= 0.0 ? nodes[n].unknown[1] : nodes[n].unknown[2];
            }
            unsigned int leaf = (unsigned int) (-(n + 1));
            return leaf < leaf_count ? leaves[leaf].unknown[0] : 0;
        }
    };

    // Point entities in the original's solid or outside space (a leaf of cluster -1) with no brush
    // there: added to the BSP after it was compiled sealed (an entity editor), so q3map would find
    // the decompiled map leaking from them and skip vis. Only for originals with vis: those were
    // compiled sealed; one without vis may have leaked from the start. Also used to keep
    // separate_touching_faces from opening the map to the void (SkyContacts).
    class StrayEntityTest
    {
    public:
        explicit StrayEntityTest(BSP_Handle *bsp) : tree(bsp), active(false)
        {
            const RawWord *vis = bsp->array<RawWord>(VISIBILITY);
            if (!vis || bsp->size(VISIBILITY) < 2 || vis[0].value <= 1 || !bsp->size(NODES) || !bsp->size(LEAVES) ||
                !bsp->size(PLANES) || !bsp->size(BRUSHES) || !bsp->size(BRUSHSIDES))
            {
                return;
            }
            std::vector<unsigned int> offsets = brushside_offsets(bsp);
            if (offsets.back() > bsp->size(BRUSHSIDES))
            {
                return;
            }
            for (unsigned int b = 0; b < bsp->size(BRUSHES); b++)
            {
                std::vector<BrushPlane> planes;
                brush_planes(bsp, b, offsets, planes);
                if (planes.size() >= 6)
                {
                    brushes.push_back(planes);
                }
            }
            active = true;
        }

        bool stray(const Position &p) const
        {
            if (!active || tree.cluster(p) >= 0)
            {
                return false;
            }
            const double ON = 0.1; // an entity on a brush face (a spawn on the floor) is in it
            for (size_t b = 0; b < brushes.size(); b++)
            {
                bool inside = true;
                for (size_t i = 0; i < brushes[b].size() && inside; i++)
                {
                    inside = dot(brushes[b][i].normal, p) - brushes[b][i].distance <= ON;
                }
                if (inside)
                {
                    return false;
                }
            }
            return true;
        }

    private:
        OriginalTree tree;
        std::vector<std::vector<BrushPlane> > brushes;
        bool active;
    };

    // A brush touching a face cuts a hole into it. The narrow end of a slab, plank or wall against
    // the sky gives a long thin hole, and q3map cannot triangulate the merged sky polygon around it
    // ("code bug: triangulation failed!", "Problem face"). Such faces (at most NARROW across) are
    // moved GAP into their brush, so they no longer touch the sky face (separate_touching_faces).
    // The gap can open the map to the void: the top of an outer wall under a sky ceiling has the
    // void behind it (108_manoir, Streetswar: they leaked). A face is moved only if no end of its
    // gap is in the original's void (StrayEntityTest); originals without vis are not checked.
    // test_custom_map.py did this at the polygons q3map reported (repair_sky_contact).
    class SkyContacts
    {
    public:
        static const double NARROW, GAP;

        void build(BSP_Handle *bsp, const Model &model, const std::vector<unsigned int> &offsets)
        {
            std::vector<BrushPlane> planes;
            for (unsigned int b = model.brushes_offset; b < model.brushes_offset + model.brushes_size && b < bsp->size(BRUSHES); b++)
            {
                brush_planes(bsp, b, offsets, planes);
                if (planes.size() < 6)
                {
                    continue;
                }
                for (int i = 0; i < 6; i++)
                {
                    if (sky(bsp, planes[i].material_id))
                    {
                        Face face;
                        face.side = i;
                        face.value = planes[i].distance * ((i % 2) ? 1.0 : -1.0);
                        bounds(planes, face.mins, face.maxs);
                        faces.push_back(face);
                    }
                }
            }
        }

        // moves the faces of a (not sky) brush that press against a sky face; returns how many
        unsigned int separate(BSP_Handle *bsp, std::vector<BrushPlane> &planes, const StrayEntityTest &void_test) const
        {
            if (faces.empty() || planes.size() < 6)
            {
                return 0;
            }
            for (int i = 0; i < 6; i++)
            {
                if (sky(bsp, planes[i].material_id))
                {
                    return 0;
                }
            }
            Position mins, maxs;
            bounds(planes, mins, maxs);
            unsigned int moved = 0;
            for (int i = 0; i < 6; i++)
            {
                int axis = i / 2;
                double value = planes[i].distance * ((i % 2) ? 1.0 : -1.0);
                double thickness = component(maxs, axis) - component(mins, axis);
                int a1 = (axis + 1) % 3, a2 = (axis + 2) % 3;
                double w1 = component(maxs, a1) - component(mins, a1), w2 = component(maxs, a2) - component(mins, a2);
                if (thickness < 4.0 * GAP || std::min(w1, w2) > NARROW)
                {
                    continue;
                }
                for (size_t f = 0; f < faces.size(); f++)
                {
                    const Face &face = faces[f];
                    // the sky face looks the other way, in the same plane, around this face
                    if (face.side / 2 != axis || face.side % 2 == i % 2 || fabs(face.value - value) > 0.01 ||
                        component(mins, a1) < component(face.mins, a1) - 0.01 || component(maxs, a1) > component(face.maxs, a1) + 0.01 ||
                        component(mins, a2) < component(face.mins, a2) - 0.01 || component(maxs, a2) > component(face.maxs, a2) + 0.01)
                    {
                        continue;
                    }
                    // the ends of the gap, half a unit past the brush, halfway into the gap
                    double depth = value - ((i % 2) ? 1.0 : -1.0) * GAP * 0.5;
                    // probed along each edge of the gap, every PROBE units and at its corners
                    const double PROBE = 8.0;
                    bool opens = false;
                    for (int e = 0; e < 4 && !opens; e++)
                    {
                        int across = (e < 2) ? a1 : a2, along = (e < 2) ? a2 : a1;
                        double low = component(mins, along) - 0.5, high = component(maxs, along) + 0.5;
                        int steps = std::max(1, (int) ceil((high - low) / PROBE));
                        for (int k = 0; k <= steps && !opens; k++)
                        {
                            double coordinates[3];
                            coordinates[axis] = depth;
                            coordinates[across] = (e % 2) ? component(maxs, across) + 0.5 : component(mins, across) - 0.5;
                            coordinates[along] = low + (high - low) * k / steps;
                            opens = void_test.stray(Position(coordinates[0], coordinates[1], coordinates[2]));
                        }
                    }
                    if (opens)
                    {
                        break;
                    }
                    planes[i].distance -= GAP;
                    moved++;
                    break;
                }
            }
            return moved;
        }

    private:
        struct Face
        {
            int side; // 0 -x, 1 +x, 2 -y, 3 +y, 4 -z, 5 +z (outward)
            double value;
            Position mins, maxs;
        };
        std::vector<Face> faces;

        static bool sky(BSP_Handle *bsp, unsigned int material_id)
        {
            std::string name = material_name(bsp, material_id);
            std::transform(name.begin(), name.end(), name.begin(), ::tolower);
            return name.find("sky") != std::string::npos;
        }

        static double component(const Position &p, int axis)
        {
            return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
        }

        static void bounds(const std::vector<BrushPlane> &planes, Position &mins, Position &maxs)
        {
            mins = Position(-planes[0].distance, -planes[2].distance, -planes[4].distance);
            maxs = Position(planes[1].distance, planes[3].distance, planes[5].distance);
        }
    };

    const double SkyContacts::NARROW = 16.0;
    const double SkyContacts::GAP = 0.25;

    // writes one face of a brush through a, b, c, turned so its normal points away from inside
    void write_sealing_face(FILE *output, Position a, const Position &b, Position c, const Position &inside, const Settings &settings)
    {
        if (dot(cross(a - b, c - b), inside - b) > 0.0)
        {
            std::swap(a, c);
        }
        write_brush(output, a, b, c, "textures/common/caulk", settings, 1);
    }

    // Whether the solid or outside space at a point of the original tree reaches past the world's
    // bounds (straight along one of the axes) without passing an open leaf or a brush: then a
    // surface in front of it sealed the map. Pockets the original filled because no entity could
    // reach them (inside pipes, under terrain mounds) end at a brush or an open leaf.
    bool reaches_outside(const OriginalTree &tree, const std::vector<SolidBrush> &solids, const Position &start, const Position &world_mins, const Position &world_maxs)
    {
        const double STEP = 4.0, MARGIN = 16.0;
        for (int axis = 0; axis < 6; axis++)
        {
            Normal direction(axis == 0 ? 1.0 : axis == 1 ? -1.0 : 0.0, axis == 2 ? 1.0 : axis == 3 ? -1.0 : 0.0, axis == 4 ? 1.0 : axis == 5 ? -1.0 : 0.0);
            double limit = axis == 0 ? world_maxs.x - start.x : axis == 1 ? start.x - world_mins.x :
                           axis == 2 ? world_maxs.y - start.y : axis == 3 ? start.y - world_mins.y :
                           axis == 4 ? world_maxs.z - start.z : start.z - world_mins.z;
            limit = std::max(0.0, limit) + MARGIN;
            Position end = start + direction * limit;
            std::vector<const SolidBrush *> near;
            for (size_t b = 0; b < solids.size(); b++)
            {
                if (solids[b].mins.x <= std::max(start.x, end.x) && solids[b].maxs.x >= std::min(start.x, end.x) &&
                    solids[b].mins.y <= std::max(start.y, end.y) && solids[b].maxs.y >= std::min(start.y, end.y) &&
                    solids[b].mins.z <= std::max(start.z, end.z) && solids[b].maxs.z >= std::min(start.z, end.z))
                {
                    near.push_back(&solids[b]);
                }
            }
            bool blocked = false;
            for (double d = 0.0; d <= limit && !blocked; d += STEP)
            {
                Position p = start + direction * d;
                blocked = tree.cluster(p) >= 0;
                for (size_t n = 0; n < near.size() && !blocked; n++)
                {
                    blocked = near[n]->contains(p);
                }
            }
            if (!blocked)
            {
                return true;
            }
        }
        return false;
    }

    // The original compile may seal the map with surfaces that have no brush behind them in the
    // brush lump: terrain (which this q3map never seals with) and faces of brushes the brush lump
    // does not hold. Without them the recompiled map leaks. Where a world triangle has open space
    // (a cluster) on one side and, in the original tree, solid or outside space on the other that
    // no solid brush fills, a caulk prism is put behind the triangle: extruded straight down (or
    // up) for floors and ceilings, so neighbouring prisms share their side planes, else along the
    // triangle's normal.
    // the convex quad of two triangles that share an edge and lie in one plane, or an empty winding
    Winding join_triangles(const Winding &first, const Winding &second, const Normal &normal)
    {
        for (int k = 0; k < 3; k++)
        {
            const Position &a = first[k], &b = first[(k + 1) % 3];
            int ia = -1, ib = -1;
            for (int m = 0; m < 3; m++)
            {
                if ((second[m] - a).length() < 0.01) ia = m;
                if ((second[m] - b).length() < 0.01) ib = m;
            }
            if (ia < 0 || ib < 0 || ia == ib)
            {
                continue;
            }
            const Position &d = second[3 - ia - ib];
            if (fabs(dot(normal, d - a)) > 0.01)
            {
                return Winding();
            }
            Winding quad;
            quad.push_back(a);
            quad.push_back(d);
            quad.push_back(b);
            quad.push_back(first[(k + 2) % 3]);
            // strictly convex: every corner turns the same way, none is straight
            int turn = 0;
            for (int v = 0; v < 4; v++)
            {
                Vector e1 = quad[(v + 1) % 4] - quad[v], e2 = quad[(v + 2) % 4] - quad[(v + 1) % 4];
                double sine = dot(cross(e1, e2), normal) / std::max(e1.length() * e2.length(), 1e-9);
                int this_turn = sine > 1e-3 ? 1 : (sine < -1e-3 ? -1 : 0);
                if (this_turn == 0 || (turn && this_turn != turn))
                {
                    return Winding();
                }
                turn = this_turn;
            }
            return quad;
        }
        return Winding();
    }

    unsigned int write_sealing_brushes(BSP_Handle *bsp, FILE *output, const Settings &settings, const Model &model, const std::vector<SolidBrush> &solids, unsigned int &brush_i)
    {
        if (!bsp->size(NODES) || !bsp->size(LEAVES) || !bsp->size(PLANES) || !bsp->size(DRAWVERTICES) || !bsp->size(DRAWINDICES))
        {
            return 0;
        }
        const OriginalTree tree(bsp);
        const DrawVertex1 *vertices = bsp->array<DrawVertex1>(DRAWVERTICES);
        const DrawIndex *indices = bsp->array<DrawIndex>(DRAWINDICES);
        const TriangleSoup *soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
        unsigned int vertex_count = bsp->size(DRAWVERTICES);
        unsigned int triangle_count = bsp->size(DRAWINDICES);
        const double OFFSET = 0.25, INSET = 0.5, MIN_PIECE = 1.0, EXPAND = 1.0, MAX_SPIKE = 4.0; // OFFSET: less than the thinnest brushes (1 unit beams); MIN_PIECE: square units
        const size_t MAX_PIECES = 1024;
        const double DEPTHS[] = { 16.0, 8.0, 4.0, 2.0, 1.0 };

        const Position world_mins(model.position[0][0], model.position[0][1], model.position[0][2]);
        const Position world_maxs(model.position[1][0], model.position[1][1], model.position[1][2]);
        unsigned int written = 0;
        for (unsigned int s = model.trianglesoups_offset; s < model.trianglesoups_offset + model.trianglesoups_size && s < bsp->size(TRIANGLESOUPS); s++)
        {
            const TriangleSoup &soup = soups[s];
            if ((soup.triangle_length % 3) || (soup.triangle_offset % 3))
            {
                continue;
            }
            std::vector<Winding> triangles;
            std::vector<Normal> normals;
            for (unsigned int i = 0; i < soup.triangle_length / 3; i++)
            {
                unsigned int t = (soup.triangle_offset / 3) + i;
                if (t >= triangle_count)
                {
                    break;
                }
                Winding triangle;
                for (int v = 0; v < 3; v++)
                {
                    unsigned int index = soup.vertex_offset + indices[t].vertex[v];
                    if (index < vertex_count)
                    {
                        triangle.push_back(vertex_position(vertices[index]));
                    }
                }
                if (triangle.size() < 3)
                {
                    continue;
                }
                Normal normal = cross(triangle[1] - triangle[0], triangle[2] - triangle[0]);
                if (normal.length() < 1e-3)
                {
                    continue;
                }
                triangles.push_back(triangle);
                normals.push_back(normal / normal.length());
            }
            // two triangles sharing an edge in one plane that make a convex quad are one prism: the
            // prisms of the two, each grown past their common edge, leave thin wedges along it
            // that q3map drops as tiny brush fragments (Storage_Facility leaked through them)
            std::vector<Winding> polygons;
            std::vector<Normal> polygon_normals;
            std::vector<bool> used(triangles.size(), false);
            for (size_t t = 0; t < triangles.size(); t++)
            {
                if (used[t])
                {
                    continue;
                }
                used[t] = true;
                Winding polygon = triangles[t];
                for (size_t o = t + 1; o < triangles.size(); o++)
                {
                    if (!used[o] && dot(normals[t], normals[o]) > 0.9999)
                    {
                        Winding quad = join_triangles(triangles[t], triangles[o], normals[t]);
                        if (!quad.empty())
                        {
                            polygon = quad;
                            used[o] = true;
                            break;
                        }
                    }
                }
                polygons.push_back(polygon);
                polygon_normals.push_back(normals[t]);
            }

            for (size_t g = 0; g < polygons.size(); g++)
            {
                Winding p = polygons[g];
                const Normal normal = polygon_normals[g];
                const size_t count = p.size();
                Position middle(0, 0, 0);
                for (size_t v = 0; v < count; v++)
                {
                    middle += p[v];
                }
                middle = middle / (double) count;

                // the solid brushes near the polygon
                Position mins = p[0], maxs = p[0];
                for (size_t v = 1; v < count; v++)
                {
                    mins = Position(std::min(mins.x, p[v].x), std::min(mins.y, p[v].y), std::min(mins.z, p[v].z));
                    maxs = Position(std::max(maxs.x, p[v].x), std::max(maxs.y, p[v].y), std::max(maxs.z, p[v].z));
                }
                std::vector<const SolidBrush *> near;
                for (size_t b = 0; b < solids.size(); b++)
                {
                    if (solids[b].mins.x <= maxs.x + 2.0 && solids[b].maxs.x >= mins.x - 2.0 &&
                        solids[b].mins.y <= maxs.y + 2.0 && solids[b].maxs.y >= mins.y - 2.0 &&
                        solids[b].mins.z <= maxs.z + 2.0 && solids[b].maxs.z >= mins.z - 2.0)
                    {
                        near.push_back(&solids[b]);
                    }
                }

                // the edges' outward directions in the plane
                std::vector<Normal> out(count);
                for (size_t e = 0; e < count; e++)
                {
                    out[e] = cross(p[(e + 1) % count] - p[e], normal);
                    out[e] = out[e] / out[e].length();
                    if (dot(out[e], middle - p[e]) > 0.0)
                    {
                        out[e] = out[e] * -1.0;
                    }
                }

                // the polygon, moved just behind either side, less what the brushes there fill;
                // the pieces left decide (a gap between brushes may be only a few units wide)
                int side = 0; // +1: open in front of the normal, -1: open behind it
                for (int sign = 1; sign >= -1 && !side; sign -= 2)
                {
                    Winding start;
                    for (size_t v = 0; v < count; v++)
                    {
                        start.push_back(p[v] - normal * (OFFSET * sign));
                    }
                    // kept INSET inside its edges: moved off a slanted face, a corner would reach past
                    // the bounds of the brush behind it
                    for (size_t e = 0; e < count && start.size() >= 3; e++)
                    {
                        double distance = dot(out[e], p[e] - normal * (OFFSET * sign));
                        start = clip_winding(start, out[e], distance - INSET, false);
                    }
                    if (start.size() < 3)
                    {
                        continue;
                    }
                    std::vector<Winding> pieces(1, start);
                    for (size_t n = 0; n < near.size() && !pieces.empty(); n++)
                    {
                        std::vector<Winding> left;
                        for (size_t w = 0; w < pieces.size(); w++)
                        {
                            Winding rest = pieces[w];
                            for (size_t k = 0; k < near[n]->planes.size() && rest.size() >= 3; k++)
                            {
                                Winding outside = clip_winding(rest, near[n]->planes[k].normal, near[n]->planes[k].distance, true);
                                if (outside.size() >= 3 && winding_area(outside, normal) > MIN_PIECE)
                                {
                                    left.push_back(outside);
                                }
                                rest = clip_winding(rest, near[n]->planes[k].normal, near[n]->planes[k].distance, false);
                            }
                        }
                        pieces.swap(left);
                        if (pieces.size() > MAX_PIECES)
                        {
                            pieces.clear(); // too fragmented to tell (and to keep): no sealing brush
                        }
                    }
                    for (size_t w = 0; w < pieces.size() && !side; w++)
                    {
                        Position center(0, 0, 0);
                        for (size_t v = 0; v < pieces[w].size(); v++)
                        {
                            center += pieces[w][v];
                        }
                        center = center / (double) pieces[w].size();
                        for (size_t v = 0; v <= pieces[w].size() && !side; v++)
                        {
                            Position q = v == 0 ? center : center + (pieces[w][v - 1] - center) * 0.75;
                            if (tree.cluster(q) < 0 && tree.cluster(q + normal * (2.0 * OFFSET * sign)) >= 0 &&
                                reaches_outside(tree, solids, q, world_mins, world_maxs))
                            {
                                side = sign;
                            }
                        }
                    }
                }
                if (!side)
                {
                    continue;
                }

                // the prism: the polygon on the open side, grown by EXPAND in its plane so the prisms
                // of neighbouring polygons overlap (the tip of a triangle between two sealed ones
                // can be the only gap left), extruded into the solid side
                {
                    Winding grown(count);
                    for (size_t v = 0; v < count; v++)
                    {
                        const Normal &a = out[(v + count - 1) % count], &b = out[v]; // the edges ending and starting at v
                        double scale = EXPAND / std::max(1.0 + dot(a, b), 1e-6);
                        Normal move = (a + b) * scale;
                        if (move.length() > MAX_SPIKE)
                        {
                            move = move * (MAX_SPIKE / move.length());
                        }
                        grown[v] = p[v] + move;
                    }
                    p = grown;
                }
                Normal open = normal * (double) side;
                bool vertical = fabs(open.z) >= 0.5;
                Normal extrude = vertical ? Normal(0.0, 0.0, open.z > 0.0 ? -1.0 : 1.0) : open * -1.0;
                Position center(0, 0, 0);
                for (size_t v = 0; v < count; v++)
                {
                    center += p[v];
                }
                center = center / (double) count;
                double depth = DEPTHS[sizeof(DEPTHS) / sizeof(DEPTHS[0]) - 1];
                for (size_t d = 0; d < sizeof(DEPTHS) / sizeof(DEPTHS[0]); d++)
                {
                    if (tree.cluster(center - open * (OFFSET * 0.5) + extrude * DEPTHS[d]) < 0)
                    {
                        depth = DEPTHS[d];
                        break;
                    }
                }
                Winding bottom(count);
                double low = p[0].z, high = p[0].z;
                for (size_t v = 1; v < count; v++)
                {
                    low = std::min(low, p[v].z);
                    high = std::max(high, p[v].z);
                }
                for (size_t v = 0; v < count; v++)
                {
                    bottom[v] = vertical ? Position(p[v].x, p[v].y, floor((extrude.z < 0.0 ? low - depth : high + depth) + 0.5)) : p[v] + extrude * depth;
                }
                Position inside(0, 0, 0);
                for (size_t v = 0; v < count; v++)
                {
                    inside += p[v] + bottom[v];
                }
                inside = inside / (2.0 * count);

                fprintf(output, "// brush %u\n{\n", brush_i++);
                write_sealing_face(output, p[0], p[1], p[2], inside, settings);
                write_sealing_face(output, bottom[0], bottom[1], bottom[2], inside, settings);
                for (size_t v = 0; v < count; v++)
                {
                    write_sealing_face(output, p[v], p[(v + 1) % count], bottom[v], inside, settings);
                }
                fprintf(output, "}\n");
                written++;
            }
        }
        return written;
    }

    unsigned int write_portal_brushes(BSP_Handle *bsp, FILE *output, const Settings &settings, const std::vector<SolidBrush> &structural, unsigned int &brush_i)
    {
        if (!bsp->exists(PORTALS) || !bsp->exists(PORTALVERTICES) || !bsp->size(PORTALS))
        {
            return 0;
        }
        const Portal *portals = bsp->array<Portal>(PORTALS);
        const PortalVertex *vertices = bsp->array<PortalVertex>(PORTALVERTICES);
        unsigned int vertex_count = bsp->size(PORTALVERTICES);

        // the polygons, each once (they are stored for both cells, in reverse order)
        std::set<std::vector<long long> > seen;
        std::vector<PortalPolygon> polygons;
        for (unsigned int p = 0; p < bsp->size(PORTALS); p++)
        {
            unsigned int first = portals[p].unknown[2], count = portals[p].unknown[3];
            if (count < 3 || first + count > vertex_count)
            {
                continue;
            }

            PortalPolygon polygon;
            std::vector<long long> key;
            for (unsigned int v = 0; v < count; v++)
            {
                const float *position = vertices[first + v].unknown;
                polygon.points.push_back(Position(position[0], position[1], position[2]));
                key.push_back(((long long) floor(position[0] * 8.0 + 0.5) * 4000003LL + (long long) floor(position[1] * 8.0 + 0.5)) * 4000003LL + (long long) floor(position[2] * 8.0 + 0.5));
            }
            std::sort(key.begin(), key.end());
            if (!seen.insert(key).second)
            {
                continue;
            }

            // plane (Newell's method)
            Normal normal(0, 0, 0);
            Position center(0, 0, 0);
            for (size_t v = 0; v < polygon.points.size(); v++)
            {
                const Position &a = polygon.points[v], &b = polygon.points[(v + 1) % polygon.points.size()];
                normal += Normal((a.y - b.y) * (a.z + b.z), (a.z - b.z) * (a.x + b.x), (a.x - b.x) * (a.y + b.y));
                center += a;
            }
            center /= (double) polygon.points.size();
            double length = normal.length();
            if (length < 1e-6)
            {
                continue;
            }
            polygon.normal = normal / length;
            polygon.distance = dot(polygon.normal, center);
            polygon.center = center;
            polygons.push_back(polygon);
        }
        polygons = remove_portal_overlaps(polygons);

        // the portal brushes as the polygons give them; where two portals meet at an angle, one
        // can end a bit short of the other (the polygons are clipped by different brushes)
        std::vector<SolidBrush> portal_bodies;
        for (size_t i = 0; i < polygons.size(); i++)
        {
            const PortalPolygon &polygon = polygons[i];
            std::vector<BrushPlane> planes(2);
            planes[0].normal = polygon.normal;
            planes[0].distance = polygon.distance;
            planes[1].normal = -polygon.normal;
            planes[1].distance = -(polygon.distance - PORTAL_THICKNESS);
            Position mins = polygon.points[0], maxs = polygon.points[0];
            for (size_t v = 0; v < polygon.points.size(); v++)
            {
                const Position &a = polygon.points[v], &b = polygon.points[(v + 1) % polygon.points.size()];
                Normal side = cross(b - a, polygon.normal);
                if (side.length() < 1e-6)
                {
                    continue;
                }
                side /= side.length();
                if (dot(side, polygon.center - a) > 0.0)
                {
                    side = -side;
                }
                BrushPlane plane;
                plane.normal = side;
                plane.distance = dot(side, a);
                planes.push_back(plane);
                for (int k = 0; k < 2; k++)
                {
                    Position p = a - polygon.normal * (k * PORTAL_THICKNESS);
                    mins = Position(std::min(mins.x, p.x), std::min(mins.y, p.y), std::min(mins.z, p.z));
                    maxs = Position(std::max(maxs.x, p.x), std::max(maxs.y, p.y), std::max(maxs.z, p.z));
                }
            }
            portal_bodies.push_back(SolidBrush(planes, mins, maxs));
        }

        std::vector<std::vector<BrushPlane> > fitted(polygons.size());
        std::vector<std::vector<double> > overlaps(polygons.size()); // how far each side was moved
        for (size_t i = 0; i < polygons.size(); i++)
        {
            const PortalPolygon &polygon = polygons[i];

            std::vector<BrushPlane> &planes = fitted[i];
            BrushPlane front;
            front.normal = polygon.normal;
            front.distance = polygon.distance;
            front.material_id = PORTAL_FACE;
            planes.push_back(front);

            BrushPlane back;
            back.normal = -front.normal;
            back.distance = -(front.distance - PORTAL_THICKNESS);
            back.material_id = PORTAL_NODRAW_FACE;
            planes.push_back(back);

            for (size_t v = 0; v < polygon.points.size(); v++)
            {
                const Position &a = polygon.points[v], &b = polygon.points[(v + 1) % polygon.points.size()];
                Normal side = cross(b - a, polygon.normal);
                double side_length = side.length();
                if (side_length < 1e-6)
                {
                    continue;
                }
                side /= side_length;
                if (dot(side, polygon.center - a) > 0.0)
                {
                    side = -side;
                }

                // edges against walls are moved into them; edges shared with another piece of the
                // same opening stay, or the pieces would overlap. Where two portals meet at an
                // angle (e.g. the wall and the ceiling of an open box) and both bodies lean into
                // the other, the side is mitred: overlapping portal brushes break the cell.
                bool shared = false;
                for (size_t j = 0; j < polygons.size() && !shared; j++)
                {
                    if (j == i || !shared_portal_edge(a, b, polygons[j]))
                    {
                        continue;
                    }
                    if (fabs(fabs(dot(polygons[j].normal, polygon.normal)) - 1.0) < 1e-4)
                    {
                        shared = fabs(dot(polygon.normal, polygons[j].center) - polygon.distance) < 0.1;
                        continue;
                    }
                    const PortalPolygon &other = polygons[j];
                    Normal other_side = cross(b - a, other.normal);
                    other_side /= other_side.length();
                    if (dot(other_side, other.center - a) > 0.0)
                    {
                        other_side = -other_side;
                    }
                    Normal body = -polygon.normal, other_body = -other.normal;
                    if (dot(body, -other_side) > 1e-4 && dot(other_body, -side) > 1e-4)
                    {
                        Normal miter = cross(b - a, body + other_body);
                        double miter_length = miter.length();
                        if (miter_length > 1e-6)
                        {
                            miter /= miter_length;
                            if (dot(miter, polygon.center - a) > 0.0)
                            {
                                miter = -miter;
                            }
                            side = miter;
                            shared = true;
                        }
                    }
                }

                BrushPlane plane;
                plane.normal = side;
                plane.distance = dot(side, a);
                plane.material_id = PORTAL_NODRAW_FACE;
                double overlap = 0.0;
                if (!shared && !coplanar_neighbour_edge(polygons, i, a, b, side, plane))
                {
                    overlap = portal_edge_overlap(structural, portal_bodies, i, polygon.points[(v + polygon.points.size() - 1) % polygon.points.size()], a, b, polygon.points[(v + 2) % polygon.points.size()], side, -polygon.normal);
                    plane.distance += overlap;
                }
                planes.push_back(plane);
                overlaps[i].push_back(overlap);
            }
            fit_portal_corners(structural, portal_bodies, i, planes, overlaps[i]);
        }

        // the moved edges must not make portals of the same plane overlap (q3map aborts): such
        // portals keep the polygon as it is
        std::vector<bool> plain(polygons.size(), false);
        for (bool changed = true; changed; )
        {
            changed = false;
            std::vector<Winding> faces(polygons.size());
            for (size_t i = 0; i < polygons.size(); i++)
            {
                faces[i] = portal_face(plain[i] ? portal_bodies[i].planes : fitted[i]);
            }
            for (size_t i = 0; i < polygons.size(); i++)
            {
                for (size_t j = i + 1; j < polygons.size(); j++)
                {
                    if ((plain[i] && plain[j]) || !coplanar(portal_bodies[i].planes[0], portal_bodies[j].planes[0]) ||
                        !portal_faces_overlap(faces[i], plain[j] ? portal_bodies[j].planes : fitted[j], polygons[i].normal))
                    {
                        continue;
                    }
                    plain[i] = plain[j] = true;
                    changed = true;
                }
            }
        }

        unsigned int written = 0;
        for (size_t i = 0; i < polygons.size(); i++)
        {
            std::vector<BrushPlane> planes = plain[i] ? portal_bodies[i].planes : fitted[i];
            for (size_t p = 0; p < planes.size(); p++)
            {
                planes[p].material_id = p ? PORTAL_NODRAW_FACE : PORTAL_FACE;
            }

            std::vector<Position> points;
            std::vector<unsigned int> materials;
            brush_faces(planes, points, materials);
            if (materials.size() < 4)
            {
                continue;
            }

            fprintf(output, "// brush %u\n{\n", brush_i);
            brush_i++;
            for (size_t f = 0; f < materials.size(); f++)
            {
                write_brush(output, points[f * 3], points[f * 3 + 1], points[f * 3 + 2], materials[f] == PORTAL_FACE ? "textures/common/portal" : "textures/common/portalnodraw", settings);
            }
            fprintf(output, "}\n");
            written++;
        }
        return written;
    }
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

    unsigned int brush_total = 0, brush_failed = 0, side_dropped = 0, sliver_dropped = 0;
    unsigned int triangles_written = 0, triangles_skipped = 0, triangles_snapped = 0, triangles_covered = 0, triangles_welded = 0;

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
    unsigned int faces_aligned = 0, faces_unaligned = 0, faces_hidden = 0, faces_coarse = 0, faces_separated = 0;
    unsigned int portals_written = 0;

    // collision surfaces of the solid patches (CoD1), shared by all models
    CollisionLookup collision;
    if (settings.map_version == 1)
    {
        collision.build(bsp);
    }

    // terrain grids (CoD1), from the patch collision lump
    TerrainGridSet grids;
    const TerrainGridSet *grid_set = NULL;
    if (settings.map_version == 1 && bsp->cod_version == 1 && settings.map_triangles && settings.terrain_from_collision)
    {
        grids.build(bsp, settings.map_portals);
        grid_set = &grids;
    }

    // curves (CoD1), fitted from their draw triangles
    CurveSet curves;
    unsigned int flat_curves_lifted = 0;
    if (settings.map_version == 1 && bsp->cod_version == 1 && settings.map_triangles)
    {
        curves.approximate = settings.approximate_curves;
        curves.build(bsp);
        if (settings.lift_flat_curves)
        {
            flat_curves_lifted = curves.lift_overlapping_flat();
        }
    }

    // cullgroups (CoD1): their soups are written in func_cullgroup entities, not in the world
    std::vector<int> soup_groups;
    unsigned int cullgroup_count = 0;
    if (settings.map_version == 1)
    {
        soup_groups = soup_cullgroups(bsp);
        cullgroup_count = bsp->exists(CULLGROUPS) ? bsp->size(CULLGROUPS) : 0;
    }
    unsigned int occluders_written = 0;
    unsigned int sealing_written = 0;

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
        std::vector<SolidBrush> structural; // for fitting the portal brushes into the walls
        std::vector<SolidBrush> solids;     // all world brushes, for the sealing brushes
        FaceTextureLookup face_textures;
        if (!texture_sizes.empty())
        {
            face_textures.build(bsp, model, texture_sizes);
        }
        DrawnFaceLookup drawn_faces;
        if (settings.map_version == 1 && (settings.caulk_hidden_faces || settings.face_sample_sizes))
        {
            drawn_faces.build(bsp, model);
        }
        std::unordered_map<int, unsigned int> soup_sample_sizes; // face_sample_sizes: per soup

        // the brushes of the cullgroups (world only), collected per entity in temporary files
        std::vector<int> brush_groups;
        std::vector<FILE *> group_files;
        std::vector<unsigned int> group_brush_counts;
        if (m == 0 && cullgroup_count && have_brushes && have_triangles && settings.map_brushes && settings.map_triangles)
        {
            brush_groups = cullgroup_brushes(bsp, model, offsets, soup_groups, cullgroup_count);
            group_files.assign(cullgroup_count, NULL);
            group_brush_counts.assign(cullgroup_count, 0);
            for (size_t b = 0; b < brush_groups.size(); b++)
            {
                if (brush_groups[b] >= 0 && !group_files[brush_groups[b]])
                {
                    group_files[brush_groups[b]] = tmpfile();
                }
            }
        }

        SkyContacts sky_contacts;
        std::unique_ptr<StrayEntityTest> void_test;
        if (m == 0 && have_brushes && settings.map_brushes && settings.separate_touching_faces && settings.map_version == 1)
        {
            sky_contacts.build(bsp, model, offsets);
            void_test.reset(new StrayEntityTest(bsp));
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
                if (m == 0 && settings.separate_touching_faces && settings.map_version == 1)
                {
                    faces_separated += sky_contacts.separate(bsp, planes, *void_test);
                }
                lookup.add(planes);
                if (m == 0 && is_structural(material_contents(bsp, bsp->array<Brush>(BRUSHES)[b].material_id)))
                {
                    structural.push_back(SolidBrush(planes));
                }
                if (m == 0)
                {
                    solids.push_back(SolidBrush(planes)); // any brush: clip brushes fill pipes and the like
                }
                brush_total++;

                std::vector<Position> side_points;
                std::vector<unsigned int> side_materials;
                std::vector<Winding> side_windings;
                side_dropped += brush_faces(planes, side_points, side_materials, &side_windings, settings.drop_sliver_faces, &sliver_dropped);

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
                // the lightmap sample size of the original, where it is coarse (face_sample_sizes)
                std::vector<unsigned int> side_sample_sizes(side_materials.size(), 0);
                if (settings.map_version == 1 && settings.face_sample_sizes)
                {
                    for (size_t i = 0; i < side_materials.size(); i++)
                    {
                        if (!strncmp(brush_side_texture(bsp, side_materials[i]), "textures/common/", 16))
                        {
                            continue;
                        }
                        BrushPlane plane;
                        plane.normal = map_plane_normal(side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2]);
                        plane.distance = dot(plane.normal, side_points[i * 3]);
                        plane.material_id = side_materials[i];
                        int soup = drawn_faces.soup(side_windings[i], plane, bsp);
                        if (soup < 0)
                        {
                            continue;
                        }
                        std::unordered_map<int, unsigned int>::const_iterator known = soup_sample_sizes.find(soup);
                        if (known == soup_sample_sizes.end())
                        {
                            const TriangleSoup *all_soups = bsp->array<TriangleSoup>(TRIANGLESOUPS);
                            known = soup_sample_sizes.insert(std::make_pair(soup, coarse_sample_size(soup_sample_size<DrawVertex1>(bsp, all_soups[soup])))).first;
                        }
                        side_sample_sizes[i] = known->second;
                        if (known->second)
                        {
                            faces_coarse++;
                        }
                    }
                }

                // faces the original compile did not draw are written as caulk
                std::vector<bool> side_hidden(side_materials.size(), false);
                if (settings.map_version == 1 && settings.caulk_hidden_faces)
                {
                    for (size_t i = 0; i < side_materials.size(); i++)
                    {
                        if (!strncmp(brush_side_texture(bsp, side_materials[i]), "textures/common/", 16))
                        {
                            continue; // tool textures are not drawn anyway
                        }
                        BrushPlane plane;
                        plane.normal = map_plane_normal(side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2]);
                        plane.distance = dot(plane.normal, side_points[i * 3]);
                        plane.material_id = side_materials[i];
                        if (side_textures[i].empty() && !drawn_faces.drawn(side_windings[i], plane, bsp))
                        {
                            side_hidden[i] = true;
                            faces_hidden++;
                        }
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

                // a brush of a cullgroup is written into its entity
                int group = (m == 0 && b < brush_groups.size()) ? brush_groups[b] : -1;
                FILE *target = (group >= 0 && group_files[group]) ? group_files[group] : output;
                fprintf(target, "// brush %u\n{\n", group >= 0 ? group_brush_counts[group]++ : brush_i++);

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
                    fprintf(target, tool ? "layer \"Brushes/Tools\"\n" : "layer \"Brushes\"\n");
                }

                // q3map takes a brush's contents from its first side. The original first side has the
                // brush's material, but it may have been dropped (a redundant bound), leaving e.g.
                // common/nodraw first, whose shader is "trans": the brush then no longer seals and
                // the map leaks. So a side with the brush's material goes first, or else (for a
                // structural brush) a caulk side.
                size_t first = 0;
                {
                    const char *brush_material = material_name(bsp, bsp->array<Brush>(BRUSHES)[b].material_id);
                    bool solid = is_structural(material_contents(bsp, bsp->array<Brush>(BRUSHES)[b].material_id));
                    size_t caulk = side_materials.size();
                    for (size_t i = 0; i < side_materials.size(); i++)
                    {
                        const char *name = side_hidden[i] ? "textures/common/caulk" : material_name(bsp, side_materials[i]);
                        if (!strcmp(name, brush_material))
                        {
                            caulk = side_materials.size();
                            first = i;
                            break;
                        }
                        if (caulk == side_materials.size() && !strcmp(name, "textures/common/caulk"))
                        {
                            caulk = i;
                        }
                    }
                    if (solid && caulk < side_materials.size())
                    {
                        first = caulk;
                    }
                }
                for (size_t k = 0; k < side_materials.size(); k++)
                {
                    size_t i = k == 0 ? first : (k <= first ? k - 1 : k);
                    write_brush(target, side_points[i * 3], side_points[i * 3 + 1], side_points[i * 3 + 2], side_hidden[i] ? "textures/common/caulk" : brush_side_texture(bsp, side_materials[i]), settings, material_contents(bsp, side_materials[i]), side_hidden[i] || side_textures[i].empty() ? NULL : &side_textures[i][0], side_hidden[i] ? 0 : side_sample_sizes[i]);
                }

                fprintf(target, "}\n");
            }

            // the cell portals (world only)
            if (m == 0 && settings.map_version == 1)
            {
                if (settings.seal_like_original && have_brushes && settings.map_brushes)
                {
                    sealing_written = write_sealing_brushes(bsp, output, settings, model, solids, brush_i);
                }
                if (settings.map_portals)
                {
                    portals_written = write_portal_brushes(bsp, output, settings, structural, brush_i);
                }
                occluders_written = write_occluder_brushes(bsp, output, settings, brush_i);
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
                write_model_triangles<DrawVertex1>(bsp, output, settings, model, lookup, collision, &curves, grid_set, origin, soup_groups, -1, triangles_written, triangles_skipped, triangles_snapped, triangles_covered, triangles_welded);

                // the curves which are not drawn (tool materials) collide in the world
                if (m == 0)
                {
                    for (size_t c = 0; c < curves.curves.size(); c++)
                    {
                        if (curves.curves[c].soup < 0 && !curves.curves[c].skip)
                        {
                            curves.write(output, bsp, curves.curves[c], 0, settings, origin);
                        }
                    }
                }
            }
            else if (bsp->cod_version == 2)
            {
                write_model_triangles<DrawVertex2>(bsp, output, settings, model, lookup, collision, NULL, NULL, origin, soup_groups, -1, triangles_written, triangles_skipped, triangles_snapped, triangles_covered, triangles_welded);
            }
        }

        fprintf(output, "}\n");

        // the cullgroups of the world, each a func_cullgroup entity with its patches (brush faces
        // stay with their brushes in the world)
        if (m == 0 && bsp->cod_version == 1 && have_triangles && settings.map_triangles)
        {
            for (unsigned int g = 0; g < cullgroup_count; g++)
            {
                fprintf(output, "// entity %u\n{\n\"classname\" \"func_cullgroup\"\n", entity_i);
                entity_i++;
                if (group_files[g])
                {
                    char buffer[65536];
                    size_t n;
                    rewind(group_files[g]);
                    while ((n = fread(buffer, 1, sizeof(buffer), group_files[g])) > 0)
                    {
                        fwrite(buffer, 1, n, output);
                    }
                    fclose(group_files[g]);
                    group_files[g] = NULL;
                }
                write_model_triangles<DrawVertex1>(bsp, output, settings, model, lookup, collision, &curves, grid_set, origin, soup_groups, (int) g, triangles_written, triangles_skipped, triangles_snapped, triangles_covered, triangles_welded);
                fprintf(output, "}\n");
            }
        }
    }

    restore_cursor_position();
    printf("100.0%%\n");

    printf("    %u brushes written, %u skipped, %u bevel / degenerate sides removed\n", brush_total - brush_failed, brush_failed, side_dropped - sliver_dropped);
    if (settings.drop_sliver_faces)
    {
        printf("    %u sliver brush faces dropped (thinner than %g units)\n", sliver_dropped, SLIVER_FACE);
    }
    if (sealing_written)
    {
        printf("    %u sealing brushes written (behind surfaces that sealed the original without a brush)\n", sealing_written);
    }
    if (portals_written)
    {
        printf("    %u portal brushes written\n", portals_written);
    }
    if (occluders_written || cullgroup_count)
    {
        printf("    %u occluder brushes, %u func_cullgroup entities written\n", occluders_written, cullgroup_count);
    }
    if (!texture_sizes.empty())
    {
        printf("    %u brush faces with recovered texture alignment, %u without (not drawn, or image unreadable)\n", faces_aligned, faces_unaligned);
        if (faces_separated)
        {
            printf("    %u brush faces against the sky moved %g units into their brush\n", faces_separated, SkyContacts::GAP);
        }
        if (faces_coarse)
        {
            printf("    %u brush faces written with the original's coarser lightmap sample size\n", faces_coarse);
        }
        if (faces_hidden)
        {
            printf("    %u brush faces written as caulk (the original compile did not draw them)\n", faces_hidden);
        }
        if (texture_sizes.missing)
        {
            printf("    %u materials have no image in the .pk3 files: aligned for q3map's default size (%ux%u)\n", texture_sizes.missing, TextureSizes::MISSING_IMAGE_SIZE, TextureSizes::MISSING_IMAGE_SIZE);
        }
    }
    if (!curves.curves.empty())
    {
        printf("    %u curves written (%u fitted from their triangles, %u approximately, %u not drawn), %u left as terrain\n", curves.fitted + curves.approximated + curves.undrawn, curves.fitted, curves.approximated, curves.undrawn, curves.skipped);
    }
    printf("    %u triangles written, %u skipped (part of a brush face)\n", triangles_written - triangles_covered, triangles_skipped);
    if (grid_set)
    {
        printf("    %u terrain grids written from the patch collision lump (%u not whole grids or not drawn), %u draw triangles covered by them\n", (unsigned int) grids.grids.size(), grids.rejected, triangles_covered);
        if (grids.dense)
        {
            printf("    %u terrain grids written as their draw triangles, to keep the map within q3map's limits\n", grids.dense);
        }
    }
    if (sliver_patches_dropped)
    {
        printf("    %u terrain patches of slivers only dropped (thinner than %g units)\n", sliver_patches_dropped, SLIVER_HEIGHT);
    }
    if (settings.map_version == 1 && bsp->cod_version == 1)
    {
        // a map released without vis (compiled leaking, or not vised): a leak or a vis failure
        // of the recompiled map is then like the original, not something the decompile broke
        const RawWord *vis = bsp->array<RawWord>(VISIBILITY);
        if (!vis || bsp->size(VISIBILITY) < 2 || vis[0].value <= 1)
        {
            printf("    the original has no vis (released leaking or not vised): if q3map finds the map leaking or\n"
                   "      vis fails, that is like the original\n");
        }
        // q3map holds at most 21 lightmaps of 512 x 512 (MAX_MAP_LIGHTING, 16 MB); the recompiled map
        // easily needs a little more than the original
        double lightmaps = bsp->size(LIGHTMAPS) * 4.0 / (512.0 * 512.0 * 3.0);
        if (lightmaps >= 19.0)
        {
            printf("    the original uses %.0f of the 21 lightmaps q3map allows: if it stops with MAX_MAP_LIGHTING or\n"
                   "      \"Lightmap allocation failed\", compile with -samplesize 32\n", lightmaps);
        }
    }
    // with map_portals = 0 the recompiled map is one cell; large maps hold more surfaces than q3map
    // allows in one (MAX_WINDINGS_PER_CELL, seen from 97000 drawn triangles of the original on;
    // many larger maps compile though, so portals are not turned on by themselves)
    if (settings.map_version == 1 && !settings.map_portals && bsp->size(DRAWINDICES) > 95000)
    {
        printf("    a large map (%u drawn triangles): if q3map stops with MAX_WINDINGS_PER_CELL, decompile it\n"
               "      again with map_portals = 1 (the cells of the original)\n", bsp->size(DRAWINDICES));
    }
    if (settings.map_version == 1 && bsp->cod_version == 1 && bsp->size(TRIANGLESOUPS))
    {
        printf("    lightmap sample size of the original: about %g units per texel (q3map -samplesize)\n", map_sample_size<DrawVertex1>(bsp));
    }
    if (flat_curves_lifted)
    {
        printf("    %u flat curves on a coplanar curve moved 0.5 units forward\n", flat_curves_lifted);
    }
    if (thin_strips_dropped)
    {
        printf("    %u flat terrain strips dropped (narrower than %g units)\n", thin_strips_dropped, THIN_STRIP);
    }
    if (triangles_snapped)
    {
        printf("    %u terrain vertices moved onto brush corners (up to %g units; the draw vertices are rounded)\n", triangles_snapped, CORNER_SNAP);
    }
    if (triangles_welded)
    {
        printf("    %u terrain vertices welded onto one closer than %g units (rounded copies of one point)\n", triangles_welded, WELD_DISTANCE);
    }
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
    StrayEntityTest *stray_test = (settings.map_version == 1 && settings.comment_stray_entities) ? new StrayEntityTest(bsp) : NULL;
    std::vector<std::string> strays;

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

        if (stray_test)
        {
            pair = (*entity).pairs.find("origin");
            Position origin;
            if (pair != (*entity).pairs.end() && sscanf(pair->second.c_str(), "%lf %lf %lf", &origin.x, &origin.y, &origin.z) == 3 &&
                stray_test->stray(origin))
            {
                strays.push_back(classname + " at (" + pair->second + ")");
                // commented out: q3map would find the map leaking from it (see StrayEntityTest)
                fprintf(output, "// entity outside the map (added after the original was compiled), commented out:\n// {\n");
                for (pair = (*entity).pairs.begin(); pair != (*entity).pairs.end(); pair++)
                {
                    fprintf(output, "// \"%s\" \"%s\"\n", (*pair).first.c_str(), (*pair).second.c_str());
                }
                fprintf(output, "// }\n");
                continue;
            }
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
    delete stray_test;
    if (!strays.empty())
    {
        printf("%u entities outside the map commented out (added to the BSP after it was compiled; q3map would\n"
               "  find the map leaking from them). Move them into the map or delete them:\n", (unsigned int) strays.size());
        for (size_t i = 0; i < strays.size(); i++)
        {
            printf("    %s\n", strays[i].c_str());
        }
    }
}
