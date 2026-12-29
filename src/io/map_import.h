#pragma once

#include "map_file.h"

#include <map>

namespace claw
{

bool ValidMapUTF8( std::string_view strBytes );
std::optional<CBrush> ReopenJMFFaces( std::string_view strBytes, std::size_t nFaces, bool &bAdjusted );

struct ImportFace_t
{
    std::vector<Vec3> Points;
    std::optional<Plane_t> Plane;
    TextureProjection_t Texture;
    std::vector<Vec3> TextureCoordinates{};
};

MapRetainedBrush_t RetainFaces( const std::vector<ImportFace_t> &Faces, const MapObjectHeader_t &Header );

// Peter: Starting immediately after the opening brace, find the end of
// the same record without matching braces inside quoted strings or comments.
std::optional<std::size_t> BlockExtent( std::string_view strBody, bool bMap = false );

std::array<Vec3, 3> FaceTriangle( const std::vector<Vec3> &Points, bool bKeepEdge = false );
bool MatchesBoundary( const std::vector<Vec3> &Points, const CBrush &Brush, const BrushFace_t &Face );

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
    std::optional<CBrush> BuildBrush( std::span<const FacePlane_t> Planes );
    void EntityFields( MapEntity_t &Entity, bool bWorldspawn, MapRecovery_t *pRecovery, std::size_t iOffset );

    // Peter: Only errors returned after a complete solid record allow recovery.
    // Invalid record lengths and exhausted budgets still abort the read.
    MapResult<MapSolid_t> Solid( const std::vector<ImportFace_t> &Faces, MapObjectHeader_t Header, bool bMatchNormal = false );
    MapFile_t Finish( std::vector<std::string> *pWarnings );
};

}
