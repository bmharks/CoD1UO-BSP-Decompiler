#include "common.hpp"
#include "cod.hpp"

#include <sstream>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

std::string to_str(unsigned int number)
{
    std::string text;
    std::stringstream stream;
    stream << number;
    stream >> text;
    return text;
}

int to_int(const std::string &text)
{
    int number;
    std::stringstream stream(text);
    stream >> number;
    return number;
}

std::string format_number(double value)
{
    char buffer[64];
    double rounded = floor(value + 0.5);
    if (fabs(value - rounded) < 0.0005)
    {
        if (rounded == 0.0)
        {
            rounded = 0.0; // no "-0"
        }
        snprintf(buffer, sizeof(buffer), "%.0f", rounded);
        return buffer;
    }

    snprintf(buffer, sizeof(buffer), "%.4f", value);
    std::string text(buffer);
    while (text[text.size() - 1] == '0')
    {
        text.erase(text.size() - 1);
    }
    if (text[text.size() - 1] == '.')
    {
        text.erase(text.size() - 1);
    }
    return text;
}

// brush points: a float value (plane_exact_point places the points of sloped planes on float
// values that lie on the plane) is written exactly, in the fewest decimals that read back as it;
// other values as format_number
static std::string format_point(double value)
{
    if ((double) (float) value != value || fabs(value) >= 1e6)
    {
        return format_number(value);
    }
    char buffer[64];
    for (int decimals = 0; decimals <= 30; decimals++)
    {
        snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
        if (strtod(buffer, NULL) == value)
        {
            break;
        }
    }
    return (strcmp(buffer, "-0") == 0) ? "0" : buffer;
}

void write_vertex(FILE *output, const BSP::DrawVertex1 &vertex, const Settings &settings, bool turned, const Position &offset)
{
    // DrawVertex1::rgba holds the bytes R, G, B, A in memory (little endian)
    unsigned int r = (vertex.rgba >> 0) & 0xff,
                 g = (vertex.rgba >> 8) & 0xff,
                 b = (vertex.rgba >> 16) & 0xff,
                 a = (vertex.rgba >> 24) & 0xff;

    std::string x = format_number(vertex.position[0] + offset.x),
                y = format_number(vertex.position[1] + offset.y),
                z = format_number(vertex.position[2] + offset.z);

    if (settings.map_version == 1)
    {
        fprintf(
            output,
            " ( %s %s %s %.6g %.6g %u %u %u %u %u )",
            x.c_str(), y.c_str(), z.c_str(),
            vertex.st[0],
            vertex.st[1],
            r, g, b, a,
            turned ? 1 : 0
        );
    }
    else if (settings.map_version == 2)
    {
        fprintf(
            output,
            "    v %s %s %s c %u %u %u %u t %.6g %.6g %.6g %.6g\n",
            x.c_str(), y.c_str(), z.c_str(),
            r, g, b, a,
            vertex.st[0] * 1024,
            vertex.st[1] * 1024,
            vertex.st[0] * 1024,
            vertex.st[1] * 1024
        );
    }
    else if (settings.map_version > 3)
    {
        fprintf(
            output,
            "    v %s %s %s t %.6g %.6g\n",
            x.c_str(), y.c_str(), z.c_str(),
            vertex.st[0] * 1024,
            vertex.st[1] * 1024
        );
    }
}

void write_vertex(FILE *output, const BSP::DrawVertex2 &vertex, const Settings &settings, bool turned, const Position &offset)
{
    (void) turned;
    (void) offset; // TODO: CoD2 brush model origins are not handled

    if (settings.map_version == 1)
    {
        fprintf(
            output,
            " ( %g %g %g %g %g %u %u %u %u 0 )",
            vertex.position[0],
            vertex.position[1],
            vertex.position[2],
            vertex.uv[0] * 1024,
            vertex.uv[1] * 1024,
            (vertex.rgba & 0x0000ff00) >> 8, // B
            (vertex.rgba & 0x00ff0000) >> 16, // G
            (vertex.rgba & 0xff000000) >> 24, // R
            (vertex.rgba & 0x000000ff) >> 0 // A
        );
    }
    else if (settings.map_version == 2)
    {
        fprintf(
            output,
            "    v %g %g %g c %u %u %u %u t %g %g %g %g\n",
            vertex.position[0],
            vertex.position[1],
            vertex.position[2],
            (vertex.rgba & 0x0000ff00) >> 8, // B
            (vertex.rgba & 0x00ff0000) >> 16, // G
            (vertex.rgba & 0xff000000) >> 24, // R
            (vertex.rgba & 0x000000ff) >> 0, // A
            vertex.uv[0] * 1024,
            vertex.uv[1] * 1024,
            (vertex.st[0] * 1024) + 2,
            -((vertex.st[1] * 1024) + 2)
        );
    }
    else
    {
        fprintf(
            output,
            "    v %g %g %g t %g %g %g %g\n",
            vertex.position[0],
            vertex.position[1],
            vertex.position[2],
            vertex.uv[0] * 1024,
            vertex.uv[1] * 1024,
            (vertex.st[0] * 1024) + 2,
            -((vertex.st[1] * 1024) + 2)
        );
    }
}

void write_vertex(FILE *output, double x, double y, double z)
{
    fprintf(
        output,
        "    v %g %g %g t 0 0 0 0\n",
        x,
        y,
        z
    );
}

std::string map_texture_name(const char *texture, const Settings &settings, bool caulk)
{
    // CoD1 / CoD:UO materials are named "textures/<path>" in the BSP but "<path>" in a map,
    // e.g. "textures/common/caulk" -> "common/caulk". The "common/" folder must be kept,
    // otherwise q3map does not find the tool shaders (caulk, clip, portal, origin, ...).
    if (settings.map_version == 1)
    {
        if (caulk)
        {
            return "common/caulk";
        }
        if (str_prefix("textures/", texture))
        {
            texture += strlen("textures/");
        }
        return texture;
    }

    // CoD2 and later name their tool materials without a folder (e.g. "caulk")
    if (caulk)
    {
        return "caulk";
    }
    if (str_prefix("textures/common/", texture) && tool_texture(texture + strlen("textures/common/"), settings.map_version))
    {
        texture += strlen("textures/common/");
    }
    return texture;
}

// texture parameters need more precision than points: a scale error shifts the texture across a large face
static std::string format_parameter(double value)
{
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.6f", value);
    std::string text(buffer);
    while (text[text.size() - 1] == '0')
    {
        text.erase(text.size() - 1);
    }
    if (text[text.size() - 1] == '.')
    {
        text.erase(text.size() - 1);
    }
    return (text == "-0") ? "0" : text;
}

void write_brush(FILE *output, Position position1, Position position2, Position position3, const char *texture, const Settings &settings, unsigned int contents, const double *texture_parameters, unsigned int sample_size)
{
    bool is_tool = false;
    if (tool_texture(texture, settings.map_version))
    {
        is_tool = true;
    }
    else if (str_prefix("textures/common/", texture) && tool_texture(texture + strlen("textures/common/"), settings.map_version))
    {
        is_tool = true;
    }

    bool caulk = (settings.caulk_brushes && settings.caulk_tool_brushes) || (settings.caulk_brushes && !is_tool);
    std::string name = map_texture_name(texture, settings, caulk);

    // exact_plane_points: the points are float values on the plane, written exactly
    std::string (*format)(double) = settings.exact_plane_points ? format_point : format_number;
    std::string p[9] = {
        format(position1.x), format(position1.y), format(position1.z),
        format(position2.x), format(position2.y), format(position2.z),
        format(position3.x), format(position3.y), format(position3.z)
    };

    if (settings.map_version > 1)
    {
        fprintf(output, " ( %s %s %s ) ( %s %s %s ) ( %s %s %s ) %s 128 128 0 0 0 0 lightmap_gray 16384 16384 0 0 0 0\n",
            p[0].c_str(), p[1].c_str(), p[2].c_str(),
            p[3].c_str(), p[4].c_str(), p[5].c_str(),
            p[6].c_str(), p[7].c_str(), p[8].c_str(),
            name.c_str()
        );
    }
    else
    {
        // the original content flags: detail brushes do not split the BSP tree, and some
        // structural brushes are not solid, which keeps the number of vis clusters down
        static const double no_parameters[5] = { 0.0, 0.0, 0.0, 1.0, 1.0 };
        const double *t = texture_parameters ? texture_parameters : no_parameters;
        fprintf(output, " ( %s %s %s ) ( %s %s %s ) ( %s %s %s ) %s %s %s %s %s %s %u 0 0 %u\n",
            p[0].c_str(), p[1].c_str(), p[2].c_str(),
            p[3].c_str(), p[4].c_str(), p[5].c_str(),
            p[6].c_str(), p[7].c_str(), p[8].c_str(),
            name.c_str(),
            format_parameter(t[0]).c_str(), format_parameter(t[1]).c_str(), format_parameter(t[2]).c_str(),
            format_parameter(t[3]).c_str(), format_parameter(t[4]).c_str(),
            contents, sample_size // the face's lightmap sample size (0: q3map's -samplesize)
        );
    }
}

void push_if_unique(std::vector<Position> &positions, const Position &position)
{
    bool found = false;
    std::vector<Position>::iterator it;
    for (it = positions.begin(); it < positions.end(); it++)
    {
        if (*it == position)
        {
            found = true;
            break;
        }
    }

    if (!found)
    {
        positions.push_back(position);
    }
}

bool str_prefix(const char *prefix, const char *string)
{
    while (*prefix)
    {
        if (*prefix != *string)
        {
            return false;
        }
        prefix++;
        string++;
    }
    return true;
}
