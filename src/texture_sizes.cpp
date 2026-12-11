#include "texture_sizes.hpp"

#include <cstdio>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cctype>
#include <zlib.h>
#include <filesystem>

namespace
{
    unsigned int u16(const unsigned char *p)
    {
        return p[0] | (p[1] << 8);
    }

    unsigned int u32(const unsigned char *p)
    {
        return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int) p[3] << 24);
    }

    unsigned int be16(const unsigned char *p)
    {
        return (p[0] << 8) | p[1];
    }

    std::string lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), ::tolower);
        return text;
    }

    // width and height from the start of a DDS, TGA or JPEG file
    bool image_size(const std::vector<unsigned char> &data, const std::string &extension, unsigned int &width, unsigned int &height)
    {
        if (extension == "dds")
        {
            if (data.size() < 20 || memcmp(&data[0], "DDS ", 4))
            {
                return false;
            }
            height = u32(&data[12]);
            width = u32(&data[16]);
            return true;
        }
        if (extension == "tga")
        {
            if (data.size() < 18)
            {
                return false;
            }
            width = u16(&data[12]);
            height = u16(&data[14]);
            return true;
        }
        if (extension == "jpg")
        {
            // walk the segments up to the frame header (SOFn)
            size_t i = 2;
            while (i + 9 < data.size())
            {
                if (data[i] != 0xff)
                {
                    i++;
                    continue;
                }
                unsigned char marker = data[i + 1];
                if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
                {
                    height = be16(&data[i + 5]);
                    width = be16(&data[i + 7]);
                    return true;
                }
                if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7) || marker == 0xff)
                {
                    i += (marker == 0xff) ? 1 : 2;
                    continue;
                }
                i += 2 + be16(&data[i + 2]);
            }
        }
        return false;
    }
}

unsigned int TextureSizes::load(const std::string &folder)
{
    namespace fs = std::filesystem;
    if (folder.empty() || !fs::is_directory(folder))
    {
        return 0;
    }

    // pk3 files are read in name order; a later file overrides an earlier one, like the game does.
    // q3map -game uo also reads United Offensive's uo folder after main: it is read too, as a
    // folder inside the game path (paks/uo) or next to it (Call of Duty/main and Call of Duty/uo).
    std::vector<fs::path> folders(1, fs::path(folder));
    fs::path base = fs::absolute(fs::path(folder));
    if (!base.has_filename()) // a trailing slash: "Call of Duty/main/"
    {
        base = base.parent_path();
    }
    fs::path inside = fs::path(folder) / "uo", beside = base.parent_path() / "uo";
    if (fs::is_directory(inside))
    {
        folders.push_back(inside);
    }
    else if (lower(base.filename().string()) != "uo" && fs::is_directory(beside))
    {
        folders.push_back(beside);
    }
    for (size_t f = 0; f < folders.size(); f++)
    {
        std::vector<std::string> files;
        for (fs::directory_iterator it(folders[f]); it != fs::directory_iterator(); ++it)
        {
            if (fs::is_regular_file(it->status()) && lower(it->path().extension().string()) == ".pk3")
            {
                files.push_back(it->path().string());
            }
        }
        std::sort(files.begin(), files.end());

        for (size_t i = 0; i < files.size(); i++)
        {
            index(files[i]);
        }
    }

    for (std::map<std::string, Entry>::const_iterator it = shader_files.begin(); it != shader_files.end(); it++)
    {
        std::string text;
        if (read(it->second, it->second.size, text))
        {
            parse_shaders(text);
        }
    }
    return entries.size();
}

void TextureSizes::index(const std::string &pk3)
{
    FILE *file = fopen(pk3.c_str(), "rb");
    if (!file)
    {
        return;
    }

    // end of central directory record: within the last 64 KiB + 22 bytes
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    long tail = std::min(size, 65557L);
    std::vector<unsigned char> buffer(tail);
    fseek(file, size - tail, SEEK_SET);
    if (tail < 22 || fread(&buffer[0], 1, tail, file) != (size_t) tail)
    {
        fclose(file);
        return;
    }

    long end = -1;
    for (long i = tail - 22; i >= 0; i--)
    {
        if (u32(&buffer[i]) == 0x06054b50)
        {
            end = i;
            break;
        }
    }
    if (end < 0)
    {
        fclose(file);
        return;
    }

    unsigned int count = u16(&buffer[end + 10]);
    unsigned int directory_size = u32(&buffer[end + 12]);
    unsigned int directory_offset = u32(&buffer[end + 16]);

    std::vector<unsigned char> directory(directory_size);
    fseek(file, directory_offset, SEEK_SET);
    if (!directory_size || fread(&directory[0], 1, directory_size, file) != directory_size)
    {
        fclose(file);
        return;
    }
    fclose(file);

    size_t p = 0;
    for (unsigned int e = 0; e < count && p + 46 <= directory.size(); e++)
    {
        if (u32(&directory[p]) != 0x02014b50)
        {
            break;
        }
        unsigned int name_length = u16(&directory[p + 28]);
        unsigned int extra_length = u16(&directory[p + 30]);
        unsigned int comment_length = u16(&directory[p + 32]);
        if (p + 46 + name_length > directory.size())
        {
            break;
        }

        std::string name = lower(std::string((const char *) &directory[p + 46], name_length));
        size_t dot = name.rfind('.');
        if (dot != std::string::npos)
        {
            std::string extension = name.substr(dot + 1);
            Entry entry;
            entry.pk3 = pk3;
            entry.extension = extension;
            entry.method = u16(&directory[p + 10]);
            entry.compressed_size = u32(&directory[p + 20]);
            entry.size = u32(&directory[p + 24]);
            entry.offset = u32(&directory[p + 42]);
            if (extension == "dds" || extension == "jpg" || extension == "tga")
            {
                entries[name.substr(0, dot)] = entry;
            }
            else if (extension == "shader" && name.compare(0, 8, "scripts/") == 0)
            {
                shader_files[name] = entry;
            }
        }

        p += 46 + name_length + extra_length + comment_length;
    }
}

bool TextureSizes::read(const Entry &entry, unsigned int limit, std::string &data)
{
    data.clear();
    FILE *file = fopen(entry.pk3.c_str(), "rb");
    if (!file)
    {
        return false;
    }

    unsigned char header[30];
    fseek(file, entry.offset, SEEK_SET);
    if (fread(header, 1, 30, file) != 30 || u32(header) != 0x04034b50)
    {
        fclose(file);
        return false;
    }
    fseek(file, entry.offset + 30 + u16(header + 26) + u16(header + 28), SEEK_SET);

    if (entry.method == 0)
    {
        data.resize(std::min(limit, entry.compressed_size));
        data.resize(data.empty() ? 0 : fread(&data[0], 1, data.size(), file));
    }
    else if (entry.method == 8)
    {
        z_stream stream;
        memset(&stream, 0, sizeof(stream));
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
        {
            fclose(file);
            return false;
        }

        data.resize(limit);
        stream.next_out = (unsigned char *) &data[0];
        stream.avail_out = limit;

        unsigned char input[16384];
        unsigned int remaining = entry.compressed_size;
        int result = Z_OK;
        while (result == Z_OK && stream.avail_out && remaining)
        {
            size_t n = fread(input, 1, std::min((unsigned int) sizeof(input), remaining), file);
            if (!n)
            {
                break;
            }
            remaining -= n;
            stream.next_in = input;
            stream.avail_in = n;
            while (stream.avail_in && stream.avail_out && result == Z_OK)
            {
                result = inflate(&stream, Z_NO_FLUSH);
            }
        }
        data.resize(limit - stream.avail_out);
        inflateEnd(&stream);
    }
    fclose(file);
    return !data.empty();
}

// Notes for each shader the image q3map takes the texture size from: the editor image, else an
// image with the shader's name, else the first stage's map.
void TextureSizes::parse_shaders(const std::string &text)
{
    // tokens without comments
    std::vector<std::string> tokens;
    size_t i = 0;
    while (i < text.size())
    {
        char c = text[i];
        if (isspace((unsigned char) c))
        {
            i++;
        }
        else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/')
        {
            while (i < text.size() && text[i] != '\n') i++;
        }
        else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*')
        {
            size_t end = text.find("*/", i + 2);
            i = (end == std::string::npos) ? text.size() : end + 2;
        }
        else if (c == '{' || c == '}')
        {
            tokens.push_back(std::string(1, c));
            i++;
        }
        else
        {
            size_t start = i;
            while (i < text.size() && !isspace((unsigned char) text[i]) && text[i] != '{' && text[i] != '}') i++;
            tokens.push_back(lower(text.substr(start, i - start)));
        }
    }

    std::string name, editor_image, stage_image;
    int depth = 0;
    for (size_t t = 0; t < tokens.size(); t++)
    {
        const std::string &token = tokens[t];
        if (token == "{")
        {
            depth++;
        }
        else if (token == "}")
        {
            depth--;
            if (depth == 0 && !name.empty())
            {
                std::string image = editor_image;
                if (image.empty() && entries.find(name) == entries.end())
                {
                    image = stage_image;
                }
                if (!image.empty())
                {
                    size_t dot = image.rfind('.');
                    if (dot != std::string::npos && image.find('/', dot) == std::string::npos)
                    {
                        image.erase(dot);
                    }
                    if (shader_images.find(name) == shader_images.end())
                    {
                        shader_images[name] = image;
                    }
                }
                name.clear();
            }
            depth = std::max(depth, 0);
        }
        else if (depth == 0)
        {
            name = token;
            editor_image.clear();
            stage_image.clear();
        }
        else if (depth == 1 && token == "qer_editorimage" && t + 1 < tokens.size())
        {
            editor_image = tokens[t + 1];
        }
        else if (depth == 2 && (token == "map" || token == "clampmap") && t + 1 < tokens.size() && stage_image.empty() && tokens[t + 1][0] != '$')
        {
            stage_image = tokens[t + 1];
        }
    }
}

bool TextureSizes::get(const std::string &material, unsigned int &width, unsigned int &height)
{
    std::string key = lower(material);

    std::map<std::string, std::pair<unsigned int, unsigned int> >::const_iterator cached = cache.find(key);
    if (cached != cache.end())
    {
        width = cached->second.first;
        height = cached->second.second;
        return width && height;
    }
    cache[key] = std::make_pair(0u, 0u);

    std::string image = key;
    std::map<std::string, std::string>::const_iterator shader = shader_images.find(key);
    if (shader != shader_images.end())
    {
        image = shader->second;
    }

    std::map<std::string, Entry>::const_iterator it = entries.find(image);
    if (it == entries.end() && image.compare(0, 9, "textures/") != 0)
    {
        it = entries.find("textures/" + image);
    }
    if (it == entries.end())
    {
        // q3map does not find the image either (some materials of the original maps have none,
        // e.g. crates/wood@tancrate1a_weathered_np on mp_harbor) and takes its default size
        width = height = MISSING_IMAGE_SIZE;
        cache[key] = std::make_pair(width, height);
        missing++;
        return true;
    }

    // the image header is at the start; JPEG frame headers can follow large metadata
    std::string data;
    if (!read(it->second, 65536, data))
    {
        return false;
    }
    std::vector<unsigned char> bytes(data.begin(), data.end());
    if (!image_size(bytes, it->second.extension, width, height) || !width || !height)
    {
        return false;
    }
    cache[key] = std::make_pair(width, height);
    return true;
}
