#include <iostream>
#include <bsp/bsp.hpp>

namespace BSP
{
    BSP_Handle *bsp;

    ////////////////////////////////////////////////////////////////

    BSP_Handle::BSP_Handle(std::string filename) :
        cod_version(0),
        cod_size(0),
        success(false)
    {
        bsp = this;
        map = filename.substr(filename.find_last_of("/\\") + 1);

        // opening input file
        FILE *input;
        input = fopen(filename.c_str(), "rb");
        if (!input)
        {
            printf("ERROR: Could not open input BSP file `%s'.\n", filename.c_str());
            return;
        }

        // reading input file
        fseek(input, 0, SEEK_END);
        data = Data(new char[ftell(input)], ftell(input));
        fseek(input, 0, SEEK_SET);

        if (fread(data.buffer, 1, data.size, input) != data.size)
        {
            printf("ERROR: Could not read BSP file `%s'.\n", filename.c_str());
            delete[] data.buffer;
            data.buffer = NULL;
            fclose(input);
            return;
        }
        fclose(input);

        // checking file format
        if (data.size < 9 || data.buffer[0] != 'I' || data.buffer[1] != 'B' || data.buffer[2] != 'S' || data.buffer[3] != 'P')
        {
            printf("ERROR: The BSP's file format is unsupported.\n");
            delete[] data.buffer;
            data.buffer = NULL;
            return;
        }

        // initialising data access variable
        i = data.buffer;
        i += 4;

        // version check
        DoubleWord version;
        version.b[0] = *i; i++;
        version.b[1] = *i; i++;
        version.b[2] = *i; i++;
        version.b[3] = *i; i++;

        // check if this is CoD1, CoD2, ...
        switch (version.u)
        {
            case COD1_VERSION:
            {
                cod1();
                break;
            }
            case COD2_VERSION:
            {
                cod2();
                break;
            }
            case COD4_VERSION:
            {
                cod4();
                break;
            }
            case COD5_VERSION:
            {
                cod5();
                break;
            }
            default:
            {
                printf("ERROR: The BSP's file version is unsupported.\n");
                delete[] data.buffer;
                data.buffer = NULL;
                return;
            }
        }

        read();
    }

    BSP_Handle::~BSP_Handle()
    {
        delete[] data.buffer;

        std::map<LumpReference, _Lump *>::iterator it;
        for (it = lumps.begin(); it != lumps.end(); it++)
        {
            delete (*it).second;
        }
    }

    void BSP_Handle::cod1()
    {
        cod_version = 1;
        cod_size = 33;

        lump_reference[ 0] = MATERIALS;
        lump_reference[ 1] = LIGHTMAPS;
        lump_reference[ 2] = PLANES;
        lump_reference[ 3] = BRUSHSIDES;
        lump_reference[ 4] = BRUSHES;
        lump_reference[ 6] = TRIANGLESOUPS;
        lump_reference[ 7] = DRAWVERTICES;
        lump_reference[ 8] = DRAWINDICES;
        /*lump_reference[11] = PORTALVERTICES;
        lump_reference[16] = AABBTREES;
        lump_reference[17] = CELLS;
        lump_reference[18] = PORTALS;
        lump_reference[20] = NODES;
        lump_reference[21] = LEAVES;
        lump_reference[22] = LEAFBRUSHES;
        //lump_reference[29] = COLLISIONVERTICES;
        //lump_reference[30] = COLLISIONEDGES;
        //lump_reference[31] = COLLISIONTRIANGLES;
        //lump_reference[32] = COLLISIONBORDERS;
        //lump_reference[33] = COLLISIONPARTS;
        //lump_reference[34] = COLLISIONAABBS;*/
        lump_reference[ 9] = CULLGROUPS;
        lump_reference[10] = CULLGROUPINDICES;
        lump_reference[11] = PORTALVERTICES;
        lump_reference[12] = OCCLUDER;
        lump_reference[13] = OCCLUDERPLANES;
        lump_reference[18] = PORTALS;
        lump_reference[24] = PATCHCOLLISIONS;
        lump_reference[25] = PATCHCOLLISIONVERTICES;
        lump_reference[26] = PATCHCOLLISIONINDICES;
        lump_reference[20] = NODES;
        lump_reference[21] = LEAVES;
        lump_reference[27] = MODELS;
        lump_reference[28] = VISIBILITY;
        lump_reference[29] = ENTITIES;

        lumps[MATERIALS] =          new Lump<Material>;
        lumps[PLANES] =             new Lump<Plane>;
        lumps[BRUSHSIDES] =         new Lump<Brushside>;
        lumps[BRUSHES] =            new Lump<Brush>;
        lumps[TRIANGLESOUPS] =      new Lump<TriangleSoup>;
        lumps[DRAWVERTICES] =       new Lump<DrawVertex1>;
        lumps[DRAWINDICES] =        new Lump<DrawIndex>;
        /*lumps[PORTALVERTICES] =     new Lump<PortalVertex>;
        lumps[AABBTREES] =          new Lump<AABBTree>;
        lumps[CELLS] =              new Lump<Cell>;
        lumps[PORTALS] =            new Lump<Portal>;
        lumps[NODES] =              new Lump<Node>;
        lumps[LEAVES] =             new Lump<Leaf>;
        lumps[LEAFBRUSHES] =        new Lump<LeafBrush>;
        //lumps[COLLISIONVERTICES] =  new Lump<CollisionVertex>;
        //lumps[COLLISIONEDGES] =     new Lump<CollisionEdge>;
        //lumps[COLLISIONTRIANGLES] = new Lump<CollisionTriangle>;
        //lumps[COLLISIONBORDERS] =   new Lump<CollisionBorder>;
        //lumps[COLLISIONPARTS] =     new Lump<CollisionPart>;
        //lumps[COLLISIONAABBS] =     new Lump<CollisionAABB>;*/
        lumps[NODES] =              new Lump<Node>;
        lumps[LEAVES] =             new Lump<Leaf>;
        lumps[CULLGROUPS] =             new Lump<Cullgroup>;
        lumps[CULLGROUPINDICES] =       new Lump<CullgroupIndex>;
        lumps[PORTALVERTICES] =         new Lump<PortalVertex>;
        lumps[OCCLUDER] =               new Lump<Occluder>;
        lumps[OCCLUDERPLANES] =         new Lump<OccluderPlane>;
        lumps[PORTALS] =                new Lump<Portal>;
        lumps[PATCHCOLLISIONS] =        new Lump<PatchCollision>;
        lumps[PATCHCOLLISIONVERTICES] = new Lump<PatchCollisionVertex>;
        lumps[PATCHCOLLISIONINDICES] =  new Lump<PatchCollisionIndex>;
        lumps[MODELS] =             new Lump<Model>;
        lumps[VISIBILITY] =         new Lump<RawWord>;
        lumps[LIGHTMAPS] =          new Lump<RawWord>;
        lumps[ENTITIES] =           new Lump<Entity>;
    }

    void BSP_Handle::cod2()
    {
        cod_version = 2;
        cod_size = -1;

        lump_reference[ 0] = MATERIALS;
        lump_reference[ 4] = PLANES;
        lump_reference[ 5] = BRUSHSIDES;
        lump_reference[ 6] = BRUSHES;
        lump_reference[ 7] = TRIANGLESOUPS;
        lump_reference[ 8] = DRAWVERTICES;
        lump_reference[ 9] = DRAWINDICES;
        lump_reference[17] = PORTALVERTICES;
        lump_reference[22] = AABBTREES;
        lump_reference[23] = CELLS;
        lump_reference[24] = PORTALS;
        lump_reference[25] = NODES;
        lump_reference[26] = LEAVES;
        lump_reference[27] = LEAFBRUSHES;
        lump_reference[29] = COLLISIONVERTICES;
        lump_reference[30] = COLLISIONEDGES;
        lump_reference[31] = COLLISIONTRIANGLES;
        lump_reference[32] = COLLISIONBORDERS;
        lump_reference[33] = COLLISIONPARTS;
        lump_reference[34] = COLLISIONAABBS;
        lump_reference[35] = MODELS;
        lump_reference[37] = ENTITIES;

        lumps[MATERIALS] =          new Lump<Material>;
        lumps[PLANES] =             new Lump<Plane>;
        lumps[BRUSHSIDES] =         new Lump<Brushside>;
        lumps[BRUSHES] =            new Lump<Brush>;
        lumps[TRIANGLESOUPS] =      new Lump<TriangleSoup>;
        lumps[DRAWVERTICES] =       new Lump<DrawVertex2>;
        lumps[DRAWINDICES] =        new Lump<DrawIndex>;
        lumps[PORTALVERTICES] =     new Lump<PortalVertex>;
        lumps[AABBTREES] =          new Lump<AABBTree>;
        lumps[CELLS] =              new Lump<Cell>;
        lumps[PORTALS] =            new Lump<Portal>;
        lumps[NODES] =              new Lump<Node>;
        lumps[LEAVES] =             new Lump<Leaf>;
        lumps[LEAFBRUSHES] =        new Lump<LeafBrush>;
        lumps[COLLISIONVERTICES] =  new Lump<CollisionVertex>;
        lumps[COLLISIONEDGES] =     new Lump<CollisionEdge>;
        lumps[COLLISIONTRIANGLES] = new Lump<CollisionTriangle>;
        lumps[COLLISIONBORDERS] =   new Lump<CollisionBorder>;
        lumps[COLLISIONPARTS] =     new Lump<CollisionPart>;
        lumps[COLLISIONAABBS] =     new Lump<CollisionAABB>;
        lumps[MODELS] =             new Lump<Model>;
        lumps[ENTITIES] =           new Lump<Entity>;
    }

    void BSP_Handle::cod4()
    {
        cod_version = 4;

        DoubleWord size;
        size.b[0] = *i; i++;
        size.b[1] = *i; i++;
        size.b[2] = *i; i++;
        size.b[3] = *i; i++;

        cod_size = size.i;

        lump_reference[ 0] = MATERIALS;
        lump_reference[ 1] = LIGHTMAPS;
        lump_reference[ 2] = LIGHTGRIDPONTS;
        lump_reference[ 3] = LIGHTGRIDCOLOURS;
        lump_reference[ 4] = PLANES;
        lump_reference[ 5] = BRUSHSIDES;
        lump_reference[ 6] = UNKNOWN;
        lump_reference[ 7] = UNKNOWN;
        lump_reference[ 8] = BRUSHES;
        lump_reference[ 9] = LAYEREDTRIANGLESOUPS;
        lump_reference[10] = LAYEREDDRAWVERTICES;
        lump_reference[11] = LAYEREDDRAWINDICES;
        lump_reference[19] = PORTALVERTICES;
        lump_reference[24] = LAYEREDAABBTREES;
        lump_reference[25] = CELLS;
        lump_reference[26] = PORTALS;
        lump_reference[27] = NODES;
        lump_reference[28] = LEAVES;
        lump_reference[29] = LEAFBRUSHES;
        lump_reference[31] = COLLISIONVERTICES;
        lump_reference[32] = COLLISIONTRIANGLES;
        lump_reference[33] = COLLISIONEDGES;
        lump_reference[34] = COLLISIONBORDERS;
        lump_reference[35] = COLLISIONPARTS;
        lump_reference[36] = COLLISIONAABBS;
        lump_reference[37] = MODELS;
        lump_reference[39] = ENTITIES;
        lump_reference[40] = PATHS;
        lump_reference[41] = REFLECTIONPROBES;
        lump_reference[42] = LAYEREDDATA;
        lump_reference[43] = PRIMARYLIGHTS;
        lump_reference[44] = LIGHTGRIDHEADER;
        lump_reference[45] = LIGHTGRIDROWS;
        lump_reference[47] = SIMPLETRIANGLESOUPS;
        lump_reference[48] = SIMPLEVERTICES;
        lump_reference[49] = SIMPLEINDICES;
        lump_reference[51] = SIMPLEAABBTREES;
        lump_reference[52] = LIGHTREGIONS;
        lump_reference[53] = LIGHTREGIONHULLS;
        lump_reference[54] = LIGHTREGIONAXES;
    }

    void BSP_Handle::cod5()
    {
        cod_version = 5;

        DoubleWord size;
        size.b[0] = *i; i++;
        size.b[1] = *i; i++;
        size.b[2] = *i; i++;
        size.b[3] = *i; i++;

        cod_size = size.i;
    }

    void BSP_Handle::read()
    {
        DoubleWord offset, size, id;
        offset.u = id.u = 0;

        unsigned int padded = 0, n = 0;

        // read size and offset of each lump
        while (((size_t) (i + 7) - (size_t) data.buffer) < data.size)
        {
            if (cod_version < 3)
            {
                if (index.size())
                {
                    id.u++;
                }

                size.b[0] = *i; i++;
                size.b[1] = *i; i++;
                size.b[2] = *i; i++;
                size.b[3] = *i; i++;

                offset.b[0] = *i; i++;
                offset.b[1] = *i; i++;
                offset.b[2] = *i; i++;
                offset.b[3] = *i; i++;
            }
            else if (cod_version > 3)
            {
                if (!index.size())
                {
                    offset.i += 12 + ((cod_size * 2) * 4);
                }
                else
                {
                    unsigned int length = index[index.size() - 1].offset + index[index.size() - 1].size;
                    unsigned int padding = 0;

                    // variance
                    if (id.u != 7 && id.u != 39)
                    {
                        padding = (length % 4); // make it a multiple of 4 bytes

                        if (padding)
                        {
                            padding = (4 - padding);
                        }
                    }
                    else if (id.u == 39)
                    {
                        padding = 1;
                    }

                    offset.i = length + padding;
                    padded += padding;
                }

                id.b[0] = *i; i++;
                id.b[1] = *i; i++;
                id.b[2] = *i; i++;
                id.b[3] = *i; i++;

                size.b[0] = *i; i++;
                size.b[1] = *i; i++;
                size.b[2] = *i; i++;
                size.b[3] = *i; i++;

                if (id.u == 39)
                {
                    size.u--; // we know your length, no need for 0x00
                }
            }

            // if we reached the number of lumps used by this CoD
            if (cod_size == -1 && offset.u == 0 && size.u == 0)
            {
                break;
            }

            // as long as the end of the file is not too close...
            if ((offset.u + size.u) <= data.size)
            {
                if (size.u)
                {
                    index.push_back(Index(id.u, offset.u, size.u));
                }
            }
            else
            {
                printf("WARNING: The bsp's file is too short, the lump's directory is pointing outside the file by `%u' bytes, starting at lump `%u'.\n", ((offset.u + size.u) - data.size), id.u);
                break;
            }

            if (cod_size != -1 && (n + 1) == (unsigned int) cod_size)
            {
                break;
            }
            n++;
        }

        ////////

        // run a function for each lump
        std::vector<Index>::iterator it;
        for (it = index.begin(); it < index.end(); it++)
        {
            if (lump_reference.find((*it).id) != lump_reference.end())
            {
                LumpReference reference = lump_reference[(*it).id];
                if ((*it).size && exists(reference))
                {
                    lumps[reference]->read(data.buffer + (*it).offset, (*it).size);
                }
            }
        }

        success = true;
    }

    bool BSP_Handle::exists(LumpReference reference)
    {
        return (lumps.find(reference) != lumps.end());
    }

    unsigned int BSP_Handle::size(LumpReference reference)
    {
        if (exists(reference))
        {
            return lumps[reference]->size();
        }
        return 0;
    }

    void BSP_Handle::write(FILE *output, LumpReference reference)
    {
        if (exists(reference) && size(reference))
        {
            lumps[reference]->write(output);
        }
    }

    template<>
    void Lump<Entity>::read(char *i, unsigned int isize)
    {
        // Line by line: the compiler writes "{", "}" and one "key" "value" pair per line. A line
        // with a broken pair (custom maps have e.g. angles" "0 1 0", the key's opening quote
        // missing; the game accepts it) is repaired where possible and skipped otherwise, so it
        // does not shift the pairs after it.
        std::vector<Entity> vector;
        std::string text(i, isize);
        size_t nul = text.find('\0');
        if (nul != std::string::npos)
        {
            text.resize(nul);
        }

        bool in_entity = false;
        Entity entity;
        size_t position = 0;
        while (position < text.size())
        {
            // lines end with "\n", "\r\n" or a bare "\r" (mp_desert_stormc2: the whole lump)
            size_t end = text.find_first_of("\r\n", position);
            if (end == std::string::npos)
            {
                end = text.size();
            }
            std::string line = text.substr(position, end - position);
            position = end + 1;

            size_t first = line.find_first_not_of(" \t\r");
            size_t last = line.find_last_not_of(" \t\r");
            if (first == std::string::npos)
            {
                continue;
            }
            line = line.substr(first, last - first + 1);

            if (line == "{")
            {
                in_entity = true;
                entity = Entity();
                continue;
            }
            if (line == "}")
            {
                if (in_entity)
                {
                    vector.push_back(entity);
                }
                in_entity = false;
                continue;
            }
            if (!in_entity)
            {
                continue;
            }

            std::vector<size_t> quotes;
            for (size_t q = 0; q < line.size(); q++)
            {
                if (line[q] == '"')
                {
                    quotes.push_back(q);
                }
            }
            if (line[0] == '"' && quotes.size() == 7 && quotes[3] + 1 < line.size() && line[quotes[3] + 1] != ' ' && line[quotes[3] + 1] != '\t')
            {
                // two pairs run together, the second key's opening quote missing (mp_st_come_dumont:
                // "origin" "-1076 -2320 -76"angles" "0 90 0"); the game reads both. Kept as one
                // value, the line made q3map stop ("ParseEpair: key 'angles"' contains a "")
                entity.pairs[line.substr(1, quotes[1] - 1)] = line.substr(quotes[2] + 1, quotes[3] - quotes[2] - 1);
                std::string key = line.substr(quotes[3] + 1, quotes[4] - quotes[3] - 1);
                size_t key_end = key.find_last_not_of(" \t");
                key = (key_end == std::string::npos) ? "" : key.substr(0, key_end + 1);
                if (!key.empty())
                {
                    entity.pairs[key] = line.substr(quotes[5] + 1, quotes[6] - quotes[5] - 1);
                }
            }
            else if (line[0] == '"' && quotes.size() >= 4)
            {
                // "key" "value" (a quote inside the value is kept: the value ends at the last one).
                // A key of only spaces (mp_uo_warehouse: "                     " "   ") is
                // skipped: the game ignores it, but q3map strips it to "" "" in the BSP and vis
                // then stops with "ParseEntity: EOF without closing brace"
                std::string key = line.substr(1, quotes[1] - 1);
                if (key.find_first_not_of(" \t") != std::string::npos)
                {
                    entity.pairs[key] = line.substr(quotes[2] + 1, quotes.back() - quotes[2] - 1);
                }
            }
            else if (line[0] != '"' && quotes.size() == 3)
            {
                // key" "value": the key's opening quote is missing
                std::string key = line.substr(0, quotes[0]);
                size_t key_end = key.find_last_not_of(" \t");
                key = (key_end == std::string::npos) ? "" : key.substr(0, key_end + 1);
                if (!key.empty())
                {
                    entity.pairs[key] = line.substr(quotes[1] + 1, quotes[2] - quotes[1] - 1);
                }
            }
        }

        _size = vector.size();
        _array = new Entity[_size];

        for (unsigned int n = 0; n < _size; n++)
        {
            _array[n] = vector[n];
        }
    }

    template<>
    Lump<Entity>::~Lump()
    {
        delete[] _array;
    }

    template<>
    void Lump<Brushside>::write(FILE *output) const
    {
        unsigned int n = 0, offset = 0, side = 0;

        Brush *brush;
        for (brush = bsp->array<Brush>(BRUSHES); brush < bsp->array<Brush>(BRUSHES) + bsp->size(BRUSHES); brush++)
        {
            side = 0;
            Brushside *brushside;
            for (brushside = _array + offset; brushside < (_array + offset + (*brush).sides); brushside++)
            {
                if (side < 6)
                {
                    fprintf(output, "[%6u] %12g %6u\r\n", n, (*brushside).column1.distance, (*brushside).material_id);
                }
                else
                {
                    fprintf(output, "[%6u] %11u# %6u\r\n", n, (*brushside).column1.plane, (*brushside).material_id);
                }
                side++;
                n++;
            }
            offset += (*brush).sides;
        }
    }

    template<>
    void Lump<Entity>::write(FILE *output) const
    {
        unsigned int n = 0;
        Entity *entity;
        for (entity = _array; entity < (_array + _size); entity++)
        {
            unsigned int m = 0;
            std::map<std::string, std::string>::const_iterator it;
            for (it = (*entity).pairs.begin(); it != (*entity).pairs.end(); it++)
            {
                fprintf(output, "[%6u.%02u] %s %s\r\n", n, m, (*it).first.c_str(), (*it).second.c_str());
                m++;
            }
            fprintf(output, "\r\n");
            n++;
        }
    }

    ////////////////////////////////////////////////////////////////
}
