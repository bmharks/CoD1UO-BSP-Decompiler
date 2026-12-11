#ifndef COMMON_H
#define COMMON_H

#include "settings.hpp"
#include "math.hpp"

#include <bsp/bsp.hpp>

struct Brushplane
{
    Normal normal;
    double distance;
    unsigned int material_id;

    Brushplane()
    {
    }
};

std::string to_str(unsigned int number);
int to_int(const std::string &text);

// formats a coordinate: integers without decimals, otherwise up to 4 decimals (no trailing zeros)
std::string format_number(double value);

// turned: CoD1 terrain vertex flag selecting the diagonal of the quad starting at this vertex
// offset: added to the position (brush models are stored relative to their origin)
void write_vertex(FILE *output, const BSP::DrawVertex1 &vertex, const Settings &settings, bool turned = false, const Position &offset = Position(0, 0, 0));
void write_vertex(FILE *output, const BSP::DrawVertex2 &vertex, const Settings &settings, bool turned = false, const Position &offset = Position(0, 0, 0));
void write_vertex(FILE *output, double x, double y, double z);

// returns the texture name as it has to be written in a map of settings.map_version
std::string map_texture_name(const char *texture, const Settings &settings, bool caulk);

// contents: content flags of the side's material, written for CoD1 maps; q3map uses them
// instead of the shader's (detail, non-solid structural brushes, ...)
// texture_parameters (CoD1): shift x, shift y, rotation, scale x, scale y; NULL writes 0 0 0 1 1
void write_brush(FILE *output, Position position1, Position position2, Position position3, const char *texture, const Settings &settings, unsigned int contents = 0, const double *texture_parameters = NULL, unsigned int sample_size = 0);


void push_if_unique(std::vector<Position> &positions, const Position &position);

bool str_prefix(const char *prefix, const char *string);

#endif // COMMON_H
