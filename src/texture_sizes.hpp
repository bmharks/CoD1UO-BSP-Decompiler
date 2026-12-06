#ifndef TEXTURE_SIZES_H
#define TEXTURE_SIZES_H

#include <string>
#include <map>

// Image sizes of the game's textures, read from the .pk3 files of a game folder (e.g. main).
// q3map divides brush texture coordinates by the image size, so the brush texture alignment
// can only be recovered with it.
class TextureSizes
{
public:
    // indexes all .pk3 files in the folder; returns the number of texture images found
    unsigned int load(const std::string &folder);

    // size of the image of a material ("textures/..."), false if it cannot be read; a material
    // without an image gets the size q3map gives it, MISSING_IMAGE_SIZE
    bool get(const std::string &material, unsigned int &width, unsigned int &height);

    static const unsigned int MISSING_IMAGE_SIZE = 64;
    unsigned int missing = 0; // materials without an image so far

    bool empty() const
    {
        return entries.empty();
    }

private:
    struct Entry
    {
        std::string pk3;
        std::string extension;
        unsigned int offset; // of the local file header
        unsigned int compressed_size;
        unsigned int size;
        unsigned short method;
    };

    std::map<std::string, Entry> entries; // images: lower case path without extension
    std::map<std::string, Entry> shader_files;
    std::map<std::string, std::string> shader_images; // material -> image q3map takes the size from
    std::map<std::string, std::pair<unsigned int, unsigned int> > cache;

    void index(const std::string &pk3);
    bool read(const Entry &entry, unsigned int limit, std::string &data);
    void parse_shaders(const std::string &text);
};

#endif // TEXTURE_SIZES_H
