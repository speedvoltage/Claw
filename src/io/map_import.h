#pragma once

#include "map_file.h"

#include <map>

namespace claw
{

bool ValidMapUTF8( std::string_view strBytes );

struct ImportFace_t
{
    std::vector<Vec3> Points;
    std::optional<Plane_t> Plane;
    TextureProjection_t Texture;
};

struct MapImport_t
{
    MapFile_t Map;
    std::map<std::string, std::size_t> Warnings;
    std::size_t nObjects{};
    std::size_t nProperties{};
    std::size_t nNodes{};
    std::size_t nPlaneWork{};
    std::size_t nDecodedBytes{};
    bool bWorld{};

    void Charge( std::size_t nBytes );
    void CountObject();
    void EntityFields( MapEntity_t &Entity, bool bWorldspawn );
    MapSolid_t Solid( std::vector<ImportFace_t> &Faces, MapObjectHeader_t Header );
    MapFile_t Finish( std::vector<std::string> *pWarnings );
};

}
