#include "terrain_edit.h"
#include "core/map_organization.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pble
{
    namespace
    {
        constexpr double PLANE_TOLERANCE = 0.002;

        template <typename Objects>
        std::conditional_t<std::is_const_v<Objects>, const MapGroup_t, MapGroup_t> *FindTerrainGroup( Objects &ObjectsValue, ObjectID_t ID )
        {
            for ( auto &Obj : ObjectsValue )
            {
                if ( auto pGroup = std::get_if<MapGroup_t>( &Obj.Data ) )
                {
                    if ( pGroup->ID == ID )
                        return pGroup;

                    if ( auto pFound = FindTerrainGroup( pGroup->Objects, ID ) )
                        return pFound;
                }
            }

            return nullptr;
        }

        MapObject_t *FindSolid( std::vector<MapObject_t> &ObjectsValue, ObjectID_t ID )
        {
            for ( auto &Obj : ObjectsValue )
            {
                if ( const auto *pRecord = std::get_if<MapSolid_t>( &Obj.Data ) )
                {
                    const auto *pMember = std::get_if<ObjectID_t>( &pRecord->Geometry );

                    if ( pMember && *pMember == ID )
                        return &Obj;
                }

                if ( auto pGroup = std::get_if<MapGroup_t>( &Obj.Data ) )
                    if ( auto pMatch = FindSolid( pGroup->Objects, ID ) )
                        return pMatch;
            }

            return nullptr;
        }

        bool SamePlane( const Plane_t &A, const Plane_t &B )
        {
            const auto vecDelta = A.vecNormal - B.vecNormal;

            return Dot( vecDelta, vecDelta ) < 1e-12 && std::abs( A.dblDistance - B.dblDistance ) < PLANE_TOLERANCE;
        }

        bool HasBoxShape( const CBrush &Brush )
        {
            const auto Box = CBrush::FromBox( Brush.Bounds().vecMins, Brush.Bounds().vecMaxs );

            return Box && std::ranges::all_of( Box->Faces(), [&]( const BrushFace_t &SideValue )
                                               {
                                                   return std::ranges::any_of( Brush.Faces(), [&]( const BrushFace_t &F )
                                                                               {
                                                                                   return SamePlane( F.Plane, SideValue.Plane );
                                                                               } );
                                               } );
        }

        bool OnTriangleCap( const CBrush &Brush, const std::array<Vec3, 3> &Points )
        {
            bool bCap = false;

            for ( const auto &Face : Brush.Faces() )
            {
                bool bOnPlane = true;

                for ( auto vecP : Points )
                {
                    const double dblDistance = Dot( Face.Plane.vecNormal, vecP ) - Face.Plane.dblDistance;

                    if ( dblDistance > PLANE_TOLERANCE )
                        return false;

                    bOnPlane &= std::abs( dblDistance ) <= PLANE_TOLERANCE;
                }

                bCap |= bOnPlane && Face.Plane.vecNormal.dblZ > 0;
            }

            return bCap;
        }

        std::optional<double> HeightAt( const CBrush &Brush, double dblX, double dblY )
        {
            double dblZ = std::numeric_limits<double>::infinity();

            for ( const auto &Face : Brush.Faces() )
            {
                const auto vecN = Face.Plane.vecNormal;
                const double dblResidual = Face.Plane.dblDistance - vecN.dblX * dblX - vecN.dblY * dblY;

                if ( std::abs( vecN.dblZ ) < 1e-8 && dblResidual < -PLANE_TOLERANCE )
                    return {};

                if ( vecN.dblZ > 1e-8 )
                    dblZ = std::min( dblZ, dblResidual / vecN.dblZ );
            }

            return std::isfinite( dblZ ) ? std::optional{ dblZ } : std::nullopt;
        }

        using SurfaceSides = std::vector<std::vector<std::optional<TerrainFace>>>;

        std::optional<SurfaceSides> MatchSurface( const TerrainPatch_t &Patch, const std::vector<const CBrush *> &PiecesValue )
        {
            if ( Patch.Surface.empty() || Patch.Surface.size() != TerrainSurfaceSize( Patch.iCells, Patch.Borders ) )
                return {};

            SurfaceSides Sides;
            double dblBrushVolume = 0;

            for ( const CBrush *pBrush : PiecesValue )
            {
                Sides.emplace_back( pBrush->Faces().size() );
                dblBrushVolume += pBrush->Volume();
            }

            double dblSurfaceVolume = 0;
            double dblSurfaceArea = 0;

            for ( const auto SideValue : { TerrainFace::Top, TerrainFace::Bottom, TerrainFace::West, TerrainFace::East,
                                           TerrainFace::South, TerrainFace::North } )
            {
                for ( const auto Tri : TerrainSurfaceTriangles( Patch, SideValue ) )
                {
                    const auto vecA = Patch.Surface[Tri[0]];
                    const auto vecB = Patch.Surface[Tri[1]];
                    const auto vecC = Patch.Surface[Tri[2]];
                    const auto vecNormal = Cross( vecB - vecA, vecC - vecA );
                    const double dblTwiceArea = std::sqrt( Dot( vecNormal, vecNormal ) );

                    if ( !( dblTwiceArea > 0 ) )
                        return {};

                    dblSurfaceArea += 0.5 * dblTwiceArea;
                    dblSurfaceVolume += Dot( vecA - Patch.Bounds.vecMins, vecNormal ) / 6;
                    bool bMatched = false;

                    for ( std::size_t iLoopIndex = 0; iLoopIndex < PiecesValue.size() && !bMatched; ++iLoopIndex )
                    {
                        const auto &Brush = *PiecesValue[iLoopIndex];
                        std::optional<std::size_t> Coplanar;

                        for ( std::size_t iF = 0; iF < Brush.Faces().size(); ++iF )
                        {
                            const auto &Plane = Brush.Faces()[iF].Plane;
                            const auto dblDa = Dot( vecA, Plane.vecNormal ) - Plane.dblDistance;
                            const auto dblDb = Dot( vecB, Plane.vecNormal ) - Plane.dblDistance;
                            const auto dblDc = Dot( vecC, Plane.vecNormal ) - Plane.dblDistance;

                            if ( std::max( { dblDa, dblDb, dblDc } ) > PLANE_TOLERANCE )
                            {
                                Coplanar.reset();

                                break;
                            }

                            if ( std::min( { dblDa, dblDb, dblDc } ) >= -PLANE_TOLERANCE && Dot( vecNormal, Plane.vecNormal ) > 0.99999 * dblTwiceArea )
                                Coplanar = iF;
                        }

                        if ( Coplanar )
                        {
                            auto &Logical = Sides[iLoopIndex][*Coplanar];

                            if ( Logical && Logical != SideValue )
                                return {};

                            Logical = SideValue;
                            bMatched = true;
                        }
                    }

                    if ( !bMatched )
                        return {};
                }
            }

            if ( dblSurfaceArea <= 0 || std::abs( dblSurfaceVolume - dblBrushVolume ) > dblSurfaceArea * PLANE_TOLERANCE )
                return {};

            return Sides;
        }

        std::optional<TerrainTarget_t> ReadPatch( const CDocument &Document, const MapGroup_t &Group, ObjectID_t HitValue )
        {
            const bool bShell = !Group.TerrainSurface.empty();

            if ( Group.iTerrainCells < 1 || Group.iTerrainCells > MAX_TERRAIN_CELLS ||
                 Group.Objects.size() > std::size_t( ( bShell ? 12 * Group.iTerrainCells : 2 ) * Group.iTerrainCells * Group.iTerrainCells ) )
                return {};

            const auto Header = Document.BrushRecord( HitValue ).Header;
            auto Bounds = Document.FindBrush( HitValue )->Bounds();
            std::vector<ObjectID_t> IDs;
            std::vector<const CBrush *> PiecesValue;

            for ( const auto &Obj : Group.Objects )
            {
                const auto *pSolid = std::get_if<MapSolid_t>( &Obj.Data );

                if ( !pSolid || pSolid->Header != Header )
                    return {};

                const auto *pID = std::get_if<ObjectID_t>( &pSolid->Geometry );
                const auto *pBrush = pID ? Document.FindBrush( *pID ) : nullptr;

                if ( !pBrush )
                    return {};

                IDs.push_back( *pID );
                PiecesValue.push_back( pBrush );
                const auto &B = pBrush->Bounds();

                if ( !bShell )
                {
                    if ( std::abs( B.vecMins.dblZ - Bounds.vecMins.dblZ ) > PLANE_TOLERANCE )
                        return {};

                    for ( const auto &Face : pBrush->Faces() )
                        if ( Face.Plane.vecNormal.dblZ < -1e-8 && !SamePlane( Face.Plane, { { 0, 0, -1 }, -Bounds.vecMins.dblZ } ) )
                            return {};
                }

                Bounds.vecMins.dblZ = std::min( Bounds.vecMins.dblZ, B.vecMins.dblZ );
                Bounds.vecMins.dblX = std::min( Bounds.vecMins.dblX, B.vecMins.dblX );
                Bounds.vecMins.dblY = std::min( Bounds.vecMins.dblY, B.vecMins.dblY );
                Bounds.vecMaxs.dblX = std::max( Bounds.vecMaxs.dblX, B.vecMaxs.dblX );
                Bounds.vecMaxs.dblY = std::max( Bounds.vecMaxs.dblY, B.vecMaxs.dblY );
                Bounds.vecMaxs.dblZ = std::max( Bounds.vecMaxs.dblZ, B.vecMaxs.dblZ );
            }

            auto SourceValue = CBrush::FromBox( Bounds.vecMins, Bounds.vecMaxs );

            if ( !SourceValue )
                return {};

            TerrainPatch_t Patch{ Bounds, Group.iTerrainCells };
            std::optional<SurfaceSides> SurfaceSidesValue;

            if ( bShell )
            {
                Patch.Borders = Group.TerrainBorders;

                if ( !Group.TerrainLayout.empty() || Group.TerrainSurface.size() != TerrainSurfaceSize( Patch.iCells, Patch.Borders ) )
                    return {};

                for ( const auto vecUvw : Group.TerrainSurface )
                    Patch.Surface.push_back( { std::lerp( Bounds.vecMins.dblX, Bounds.vecMaxs.dblX, vecUvw.dblX ), std::lerp( Bounds.vecMins.dblY, Bounds.vecMaxs.dblY, vecUvw.dblY ),
                                               std::lerp( Bounds.vecMins.dblZ, Bounds.vecMaxs.dblZ, vecUvw.dblZ ) } );

                SurfaceSidesValue = MatchSurface( Patch, PiecesValue );

                if ( !SurfaceSidesValue )
                    return {};
            }
            else
            {
                Patch.Heights.assign( std::size_t( ( Patch.iCells + 1 ) * ( Patch.iCells + 1 ) ), Bounds.vecMaxs.dblZ );
            }

            if ( !Group.TerrainLayout.empty() && Group.TerrainLayout.size() != Patch.Heights.size() )
                return {};

            for ( const Vec2_t vecUV : Group.TerrainLayout )
                Patch.Positions.push_back( { std::lerp( Bounds.vecMins.dblX, Bounds.vecMaxs.dblX, vecUV.dblX ),
                                             std::lerp( Bounds.vecMins.dblY, Bounds.vecMaxs.dblY, vecUV.dblY ) } );

            auto Vertices = bShell ? std::vector<Vec3>{} : TerrainVertices( Patch );

            if ( !bShell && Vertices.size() != Patch.Heights.size() )
                return {};

            std::vector<FaceTextureChange_t> Textures;
            std::vector<MapFaceFields_t> Fields( SourceValue->Faces().size() );

            if ( bShell )
                Patch.SurfaceTextures.resize( 6 );

            for ( std::size_t iSide = 0; iSide < SourceValue->Faces().size(); ++iSide )
            {
                const auto &Plane = SourceValue->Faces()[iSide].Plane;
                std::vector<const BrushFace_t *> Samples;
                const auto vecNormal = bShell ? TerrainFaceNormal( static_cast<TerrainFace>( iSide ) ) : Plane.vecNormal;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < PiecesValue.size(); ++iLoopIndex )
                {
                    const auto &Faces = PiecesValue[iLoopIndex]->Faces();
                    const auto &Record = std::get<MapSolid_t>( Group.Objects[iLoopIndex].Data );

                    for ( std::size_t iInnerIndex = 0; iInnerIndex < Faces.size(); ++iInnerIndex )
                    {
                        const auto &F = Faces[iInnerIndex];

                        if ( SurfaceSidesValue )
                        {
                            const auto LogicalFace = ( *SurfaceSidesValue )[iLoopIndex][iInnerIndex];

                            if ( !LogicalFace || TerrainFaceNormal( *LogicalFace ) != vecNormal )
                                continue;
                        }
                        else if ( Plane.vecNormal.dblZ > 0.99 )
                        {
                            if ( F.Plane.vecNormal.dblZ <= 1e-8 )
                                continue;
                        }
                        else if ( Plane.vecNormal.dblZ < -0.99 || Patch.Positions.empty() )
                        {
                            if ( !SamePlane( F.Plane, Plane ) )
                                continue;
                        }
                        else if ( std::abs( F.Plane.vecNormal.dblZ ) > 1e-8 ||
                                  TerrainBoundaryDirection( Patch, *PiecesValue[iLoopIndex], F ) != Plane.vecNormal )
                        {
                            continue;
                        }

                        const auto Field = Record.FaceFields.size() == Faces.size() ? Record.FaceFields[iInnerIndex] : MapFaceFields_t{};

                        if ( !Samples.empty() && Fields[iSide] != Field )
                            return {};

                        Samples.push_back( &F );
                        Fields[iSide] = Field;
                    }
                }

                const auto ProjectionValue = TerrainSourceProjection( vecNormal, Samples, bShell );

                if ( !ProjectionValue )
                    return {};

                if ( bShell )
                    Patch.SurfaceTextures[iSide] = *ProjectionValue;
                else
                    Textures.push_back( { iSide, *ProjectionValue } );
            }

            if ( bShell )
                return TerrainTarget_t{ Document.Version(), std::move( Patch ), std::move( *SourceValue ), std::move( IDs ), Group.ID, std::move( Fields ) };

            SourceValue = SourceValue->WithFaceTextures( Textures );

            if ( !SourceValue )
                return {};

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Vertices.size(); ++iLoopIndex )
            {
                auto &vecP = Vertices[iLoopIndex];
                std::optional<double> Z;

                for ( const auto *pBrush : PiecesValue )
                {
                    if ( const auto H = HeightAt( *pBrush, vecP.dblX, vecP.dblY ) )
                    {
                        if ( Z && std::abs( *Z - *H ) > PLANE_TOLERANCE )
                            return {};

                        Z = H;
                    }
                }

                if ( !Z || *Z <= Bounds.vecMins.dblZ )
                    return {};

                Patch.Heights[iLoopIndex] = vecP.dblZ = *Z;
            }

            double dblArea = 0;
            double dblVolume = 0;

            for ( const auto &Tri : TerrainTriangles( Patch ) )
            {
                const std::array Points{ Vertices[Tri[0]], Vertices[Tri[1]], Vertices[Tri[2]] };

                if ( !std::ranges::any_of( PiecesValue, [&]( const CBrush *pB )
                                           {
                                               return OnTriangleCap( *pB, Points );
                                           } ) )
                    return {};

                const double dblTriangleArea = Cross( Points[1] - Points[0], Points[2] - Points[0] ).dblZ * 0.5;

                if ( dblTriangleArea <= 0 )
                    return {};

                dblArea += dblTriangleArea;
                dblVolume += dblTriangleArea * ( ( Points[0].dblZ + Points[1].dblZ + Points[2].dblZ ) / 3 - Bounds.vecMins.dblZ );
            }

            for ( const auto *pB : PiecesValue )
                dblVolume -= pB->Volume();

            if ( dblArea <= 0 || std::abs( dblVolume ) > dblArea * PLANE_TOLERANCE )
                return {};

            return TerrainTarget_t{ Document.Version(), std::move( Patch ), std::move( *SourceValue ), std::move( IDs ), Group.ID, std::move( Fields ) };
        }
    }

    bool IsTerrainBrush( const CDocument &Document, ObjectID_t ID )
    {
        if ( Document.OwnerOf( ID ) )
            return Document.BrushRecord( ID ).pEntityTerrain != nullptr;

        if ( const auto Group = Document.GroupOf( ID ) )
        {
            const auto pGroup = FindTerrainGroup( Document.Metadata().Objects, *Group );

            return pGroup && pGroup->iTerrainCells != 0;
        }

        return false;
    }

    std::optional<TerrainTarget_t> TerrainTarget( const CDocument &Document, FaceID_t HitValue )
    {
        const auto *pBrush = Document.FindBrush( HitValue.Brush );

        if ( !pBrush || HitValue.iFace >= pBrush->Faces().size() )
            return {};

        if ( const auto Owner = Document.OwnerOf( HitValue.Brush ) )
        {
            if ( const auto pPatch = Document.BrushRecord( HitValue.Brush ).pEntityTerrain )
            {
                const auto *pEntity = Document.FindEntity( *Owner );
                MapGroup_t Group{ {}, {}, {}, pPatch->iCells, pPatch->Layout, pPatch->Surface, pPatch->Borders };

                for ( const auto &Solid : pEntity->Solids )
                    if ( Solid.pEntityTerrain == pPatch )
                        Group.Objects.push_back( { Solid } );

                if ( Group.Objects.size() == pPatch->nCount )
                {
                    if ( auto Target = ReadPatch( Document, Group, HitValue.Brush ) )
                    {
                        Target->Group.reset();
                        Target->bEntityPatch = true;

                        return Target;
                    }
                }
            }
        }
        else if ( const auto ID = Document.GroupOf( HitValue.Brush ) )
        {
            const auto *pGroup = FindTerrainGroup( Document.Metadata().Objects, *ID );

            if ( pGroup && pGroup->iTerrainCells )
                return ReadPatch( Document, *pGroup, HitValue.Brush );
        }

        if ( pBrush->Faces().size() != 6 )
            return {};

        TerrainPatch_t Patch{ pBrush->Bounds(), 4 };
        auto Fields = Document.BrushRecord( HitValue.Brush ).FaceFields;

        if ( HasBoxShape( *pBrush ) )
        {
            Patch.Heights.assign( ( Patch.iCells + 1 ) * ( Patch.iCells + 1 ), Patch.Bounds.vecMaxs.dblZ );
        }
        else
        {
            const auto Order = InitializeTerrainSurface( Patch, *pBrush );

            if ( Patch.Surface.empty() )
                return {};

            if ( Fields.size() == Order.size() )
            {
                const auto Original = Fields;

                for ( std::size_t i = 0; i < Order.size(); ++i )
                    Fields[i] = Original[Order[i]];
            }
        }

        return TerrainTarget_t{ Document.Version(), std::move( Patch ), *pBrush, { HitValue.Brush }, {}, std::move( Fields ) };
    }

    namespace
    {
        bool SelectedTerrainGroup( const MapGroup_t &Group, const std::set<ObjectID_t> &SelectionValue )
        {
            return !Group.Objects.empty() && std::ranges::all_of( Group.Objects, [&]( const MapObject_t &Child )
                                                                  {
                                                                      const auto *pSolid = std::get_if<MapSolid_t>( &Child.Data );
                                                                      const auto *pID = pSolid ? std::get_if<ObjectID_t>( &pSolid->Geometry ) : nullptr;

                                                                      return pID && SelectionValue.contains( *pID );
                                                                  } );
        }

        MapGroup_t *PatchGroup( MapFile_t &Metadata, const CDocument &Document, const TerrainTarget_t &Target, MapGroup_t &EntityPatch )
        {
            if ( Target.Group )
                return FindTerrainGroup( Metadata.Objects, *Target.Group );

            const auto First = Target.Members.front();

            if ( Document.OwnerOf( First ) )
            {
                EntityPatch.iTerrainCells = Target.Patch.iCells;
                EntityPatch.Objects.push_back( { Document.BrushRecord( First ) } );

                return &EntityPatch;
            }

            auto pSlot = FindSolid( Metadata.Objects, First );

            if ( !pSlot )
                return nullptr;

            MapGroup_t Group{ MapObjectHeader_t::ForNewGroup( First.nNumber ), { { Document.BrushRecord( First ) } }, {}, Target.Patch.iCells };
            pSlot->Data = std::move( Group );

            return &std::get<MapGroup_t>( pSlot->Data );
        }

        bool StoreEntityPatch( MapFile_t &Metadata, const CDocument &Document, const TerrainTarget_t &Target, MapGroup_t &Patch )
        {
            const auto Owner = Document.OwnerOf( Target.Members.front() );

            if ( !Owner )
                return true;

            MapEntity_t *pEntity = nullptr;
            VisitMapEntities( Metadata.Objects, [&]( MapEntity_t &Entity )
                              {
                                  if ( Entity.ID != *Owner )
                                      return true;

                                  pEntity = &Entity;

                                  return false;
                              } );

            if ( !pEntity || Patch.Objects.empty() )
                return false;

            auto &Solids = pEntity->Solids;
            auto First = std::ranges::find_if( Solids, [&]( const auto &Solid )
                                               {
                                                   const auto *pID = std::get_if<ObjectID_t>( &Solid.Geometry );

                                                   return pID && *pID == Target.Members.front();
                                               } );
            auto End = First;

            for ( auto ID : Target.Members )
            {
                const auto *pID = End == Solids.end() ? nullptr : std::get_if<ObjectID_t>( &End->Geometry );

                if ( !pID || *pID != ID )
                    return false;

                ++End;
            }

            const auto pPatch = std::make_shared<const TerrainGroupRange_t>( TerrainGroupRange_t{ Patch.Objects.size(), Patch.iTerrainCells,
                                                                                                  std::move( Patch.TerrainLayout ), std::move( Patch.TerrainSurface ),
                                                                                                  std::move( Patch.TerrainBorders ), true } );
            std::vector<MapSolid_t> Parts;
            Parts.reserve( Patch.Objects.size() );

            for ( auto &Object : Patch.Objects )
            {
                auto &Solid = std::get<MapSolid_t>( Object.Data );
                Solid.pEntityTerrain = pPatch;
                Parts.push_back( std::move( Solid ) );
            }

            First = Solids.erase( First, End );
            Solids.insert( First, std::make_move_iterator( Parts.begin() ), std::make_move_iterator( Parts.end() ) );

            return true;
        }

        bool StoreSurface( MapGroup_t &Group, const TerrainPatch_t &Patch )
        {
            const auto [Xmin, Xmax] = std::ranges::minmax_element( Patch.Surface, {}, &Vec3::dblX );
            const auto [Ymin, Ymax] = std::ranges::minmax_element( Patch.Surface, {}, &Vec3::dblY );
            const auto [Zmin, Zmax] = std::ranges::minmax_element( Patch.Surface, {}, &Vec3::dblZ );
            const Vec3 vecSize{ Xmax->dblX - Xmin->dblX, Ymax->dblY - Ymin->dblY, Zmax->dblZ - Zmin->dblZ };

            if ( vecSize.dblX <= 0 || vecSize.dblY <= 0 || vecSize.dblZ <= 0 )
                return false;

            Group.TerrainBorders = Patch.Borders;

            for ( const auto vecP : Patch.Surface )
                Group.TerrainSurface.push_back( { ( vecP.dblX - Xmin->dblX ) / vecSize.dblX, ( vecP.dblY - Ymin->dblY ) / vecSize.dblY, ( vecP.dblZ - Zmin->dblZ ) / vecSize.dblZ } );

            return true;
        }

        bool StageStroke( const CDocument &Document, CBrushEdit &Edit, MapFile_t &Metadata, const TerrainStrokePart_t &Part )
        {
            const auto &[Target, Patch, Generated] = Part;

            if ( Target.Version != Document.Version() || Target.Members.empty() || Generated.empty() || Patch == Target.Patch ||
                 Patch.iCells != Target.Patch.iCells || Patch.Bounds != Target.Patch.Bounds )
                return false;

            const auto First = Target.Members.front();
            MapGroup_t EntityPatch;
            auto pGroup = PatchGroup( Metadata, Document, Target, EntityPatch );

            if ( !pGroup )
                return false;

            pGroup->TerrainLayout.clear();
            pGroup->TerrainSurface.clear();
            std::optional<SurfaceSides> Sides;

            if ( !Patch.Surface.empty() )
            {
                std::vector<const CBrush *> PiecesValue;

                for ( const auto &Brush : Generated )
                    PiecesValue.push_back( &Brush );

                Sides = MatchSurface( Patch, PiecesValue );

                if ( !Sides || !StoreSurface( *pGroup, Patch ) )
                    return {};
            }
            else if ( !Patch.Positions.empty() )
            {
                const auto [Xmin, Xmax] = std::ranges::minmax_element( Patch.Positions, {}, &Vec2_t::dblX );
                const auto [Ymin, Ymax] = std::ranges::minmax_element( Patch.Positions, {}, &Vec2_t::dblY );
                const double dblWidth = Xmax->dblX - Xmin->dblX;
                const double dblDepth = Ymax->dblY - Ymin->dblY;

                if ( dblWidth <= 0 || dblDepth <= 0 )
                    return false;

                bool bRegular = true;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Patch.Positions.size(); ++iLoopIndex )
                {
                    const auto vecP = Patch.Positions[iLoopIndex];
                    const Vec2_t vecUV{ ( vecP.dblX - Xmin->dblX ) / dblWidth, ( vecP.dblY - Ymin->dblY ) / dblDepth };
                    const auto iStride = std::size_t( Patch.iCells + 1 );
                    bRegular &= std::abs( vecUV.dblX - double( iLoopIndex % iStride ) / Patch.iCells ) < 1e-13 &&
                                std::abs( vecUV.dblY - double( iLoopIndex / iStride ) / Patch.iCells ) < 1e-13;
                    pGroup->TerrainLayout.push_back( vecUV );
                }

                if ( bRegular )
                    pGroup->TerrainLayout.clear();
            }

            const auto Header = Document.BrushRecord( First ).Header;
            std::set<ObjectID_t> Available( Target.Members.begin(), Target.Members.end() );
            std::vector<std::optional<ObjectID_t>> Reuse( Generated.size() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Generated.size(); ++iLoopIndex )
            {
                const auto Found = std::ranges::find_if( Available, [&]( ObjectID_t ID )
                                                         {
                                                             return *Document.FindBrush( ID ) == Generated[iLoopIndex];
                                                         } );

                if ( Found != Available.end() )
                {
                    Reuse[iLoopIndex] = *Found;
                    Available.erase( Found );
                }
            }

            pGroup->Objects.clear();

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Generated.size(); ++iLoopIndex )
            {
                const auto &Brush = Generated[iLoopIndex];

                if ( Reuse[iLoopIndex] )
                {
                    pGroup->Objects.push_back( { Document.BrushRecord( *Reuse[iLoopIndex] ) } );

                    continue;
                }

                MapSolid_t Record{ Brush, Header, {} };

                if ( Target.SourceFields.size() == Target.SourceValue.Faces().size() )
                {
                    for ( std::size_t iInnerIndex = 0; iInnerIndex < Brush.Faces().size(); ++iInnerIndex )
                    {
                        const auto &Face = Brush.Faces()[iInnerIndex];
                        auto vecDirection = Face.Plane.vecNormal;

                        if ( Sides )
                        {
                            if ( const auto SideValue = ( *Sides )[iLoopIndex][iInnerIndex] )
                            {
                                if ( !Target.Patch.Surface.empty() )
                                {
                                    Record.FaceFields.push_back( Target.SourceFields[static_cast<std::size_t>( *SideValue )] );

                                    continue;
                                }

                                vecDirection = TerrainFaceNormal( *SideValue );
                            }
                        }
                        else if ( vecDirection.dblZ > 1e-8 )
                            vecDirection = { 0, 0, 1 };
                        else if ( std::abs( vecDirection.dblZ ) <= 1e-8 && !Patch.Positions.empty() )
                            vecDirection = TerrainBoundaryDirection( Patch, Brush, Face ).value_or( vecDirection );

                        const auto Match = std::ranges::max_element( Target.SourceValue.Faces(), {}, [&]( const BrushFace_t &F )
                                                                     {
                                                                         return Dot( F.Plane.vecNormal, vecDirection );
                                                                     } );

                        Record.FaceFields.push_back( Target.SourceFields[Match - Target.SourceValue.Faces().begin()] );
                    }
                }

                if ( !Available.empty() )
                {
                    const auto ID = *Available.begin();
                    Available.erase( Available.begin() );
                    Edit.Replace( ID, Brush );
                    Record.Geometry = ID;
                }

                pGroup->Objects.push_back( { std::move( Record ) } );
            }

            for ( const auto ID : Available )
                Edit.Remove( ID );

            return StoreEntityPatch( Metadata, Document, Target, EntityPatch );
        }

        void CollectTerrainPatches( const CDocument &Document, const std::vector<MapObject_t> &ObjectsValue,
                                    std::set<ObjectID_t> &Remaining, std::vector<TerrainTarget_t> &Targets )
        {
            for ( const auto &Object : ObjectsValue )
            {
                const auto *pGroup = std::get_if<MapGroup_t>( &Object.Data );

                if ( !pGroup )
                    continue;

                if ( !pGroup->iTerrainCells )
                {
                    CollectTerrainPatches( Document, pGroup->Objects, Remaining, Targets );

                    continue;
                }

                std::optional<ObjectID_t> First;

                for ( const auto &Member : pGroup->Objects )
                {
                    const auto *pSolid = std::get_if<MapSolid_t>( &Member.Data );
                    const auto *pID = pSolid ? std::get_if<ObjectID_t>( &pSolid->Geometry ) : nullptr;

                    if ( !pID )
                        continue;

                    Remaining.erase( *pID );

                    if ( !First && Document.FindBrush( *pID ) )
                        First = *pID;
                }

                if ( First )
                {
                    if ( auto Target = ReadPatch( Document, *pGroup, *First ) )
                        Targets.push_back( std::move( *Target ) );
                }
            }
        }
    }

    std::vector<TerrainTarget_t> TerrainSelectedTargets( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue )
    {
        std::vector<TerrainTarget_t> ResultValue;
        std::set<ObjectID_t> Visited;

        for ( const auto Brush : SelectionValue )
        {
            if ( const auto Parent = Document.GroupOf( Brush ) )
            {
                if ( Visited.contains( *Parent ) )
                    continue;

                const auto *pGroup = FindTerrainGroup( Document.Metadata().Objects, *Parent );

                if ( pGroup && pGroup->iTerrainCells )
                {
                    Visited.insert( *Parent );

                    if ( SelectedTerrainGroup( *pGroup, SelectionValue ) )
                        if ( auto Target = ReadPatch( Document, *pGroup, Brush ) )
                            ResultValue.push_back( std::move( *Target ) );

                    continue;
                }
            }

            if ( Visited.contains( Brush ) )
                continue;

            if ( auto Target = TerrainTarget( Document, { Brush, 0 } ) )
            {
                if ( Target->bEntityPatch )
                {
                    Visited.insert( Target->Members.begin(), Target->Members.end() );

                    if ( !std::ranges::all_of( Target->Members, [&]( auto ID )
                                               {
                                                   return SelectionValue.contains( ID );
                                               } ) )
                        continue;
                }

                ResultValue.push_back( std::move( *Target ) );
            }
        }

        return ResultValue;
    }

    std::vector<TerrainTarget_t> TerrainGridTargets( const CDocument &Document, const std::set<ObjectID_t> &SelectedBoxes )
    {
        std::vector<TerrainTarget_t> ResultValue;
        auto Remaining = SelectedBoxes;

        CollectTerrainPatches( Document, Document.Metadata().Objects, Remaining, ResultValue );

        while ( !Remaining.empty() )
        {
            const auto ID = *Remaining.begin();
            Remaining.erase( Remaining.begin() );

            if ( auto Target = TerrainTarget( Document, { ID, 0 } ) )
            {
                for ( auto Member : Target->Members )
                    Remaining.erase( Member );

                ResultValue.push_back( std::move( *Target ) );
            }
        }

        return ResultValue;
    }

    std::set<ObjectID_t> PartialTerrainGroups( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue )
    {
        std::set<ObjectID_t> Partial;
        std::set<ObjectID_t> Checked;

        for ( const auto Brush : SelectionValue )
        {
            const auto Parent = Document.GroupOf( Brush );

            if ( !Parent || !Checked.insert( *Parent ).second )
                continue;

            const auto *pGroup = FindTerrainGroup( Document.Metadata().Objects, *Parent );

            if ( pGroup && pGroup->iTerrainCells && !SelectedTerrainGroup( *pGroup, SelectionValue ) )
                Partial.insert( *Parent );
        }

        return Partial;
    }

    std::set<ObjectID_t> TerrainSelectionAfterEdit( const CDocument &Document, const EditResult &Edit,
                                                    std::set<ObjectID_t> SelectionValue, const std::set<ObjectID_t> &Partial )
    {
        std::set<ObjectID_t> Added;
        std::set<ObjectID_t> Groups;
        std::set<EntityId> Owners;

        for ( const auto &Change : Edit.Changes )
        {
            if ( !Change.AfterBounds )
            {
                SelectionValue.erase( Change.ID );
            }
            else if ( !Change.BeforeBounds )
            {
                Added.insert( Change.ID );

                if ( const auto Owner = Document.OwnerOf( Change.ID ) )
                    Owners.insert( *Owner );
                else if ( const auto Parent = Document.GroupOf( Change.ID ); Parent && !Partial.contains( *Parent ) )
                    Groups.insert( *Parent );
            }
        }

        for ( auto Owner : Owners )
        {
            const auto &Solids = Document.FindEntity( Owner )->Solids;
            std::set<const TerrainGroupRange_t *> SelectedPatches;

            for ( const auto &Solid : Solids )
                if ( Solid.pEntityTerrain && SelectionValue.contains( std::get<ObjectID_t>( Solid.Geometry ) ) )
                    SelectedPatches.insert( Solid.pEntityTerrain.get() );

            for ( const auto &Solid : Solids )
                if ( SelectedPatches.contains( Solid.pEntityTerrain.get() ) && Added.contains( std::get<ObjectID_t>( Solid.Geometry ) ) )
                    SelectionValue.insert( std::get<ObjectID_t>( Solid.Geometry ) );
        }

        for ( const auto Parent : Groups )
        {
            const auto *pGroup = FindTerrainGroup( Document.Metadata().Objects, Parent );

            if ( !pGroup || !pGroup->iTerrainCells )
                continue;

            bool bSelectedSource = false;
            std::vector<ObjectID_t> Children;

            for ( const auto &Obj : pGroup->Objects )
            {
                const auto *pSolid = std::get_if<MapSolid_t>( &Obj.Data );
                const auto *pID = pSolid ? std::get_if<ObjectID_t>( &pSolid->Geometry ) : nullptr;

                if ( !pID || ( !Added.contains( *pID ) && !SelectionValue.contains( *pID ) ) )
                    break;

                bSelectedSource |= SelectionValue.contains( *pID );
                Children.push_back( *pID );
            }

            if ( bSelectedSource && Children.size() == pGroup->Objects.size() )
                SelectionValue.insert( Children.begin(), Children.end() );
        }

        return SelectionValue;
    }

    std::optional<EditResult> CreateTerrainPatch( CDocument &Document, const TerrainTarget_t &Target )
    {
        if ( Target.Enrolled() || Target.Version != Document.Version() || Target.Members.size() != 1 )
            return {};

        auto Metadata = MetadataWithLooseBrushes( Document );

        MapGroup_t EntityPatch;
        auto pGroup = PatchGroup( Metadata, Document, Target, EntityPatch );

        if ( !pGroup || ( !Target.Patch.Surface.empty() && !StoreSurface( *pGroup, Target.Patch ) ) ||
             !StoreEntityPatch( Metadata, Document, Target, EntityPatch ) )
            return {};

        auto Edit = Document.BeginEdit();
        Edit.SetMetadata( std::move( Metadata ) );

        return Document.Commit( Edit );
    }

    std::optional<EditResult> ApplyTerrainStrokes( CDocument &Document, std::span<const TerrainStrokePart_t> Parts )
    {
        if ( Parts.empty() )
            return {};

        auto Metadata = MetadataWithLooseBrushes( Document );
        auto Edit = Document.BeginEdit();

        for ( const auto &Part : Parts )
            if ( !StageStroke( Document, Edit, Metadata, Part ) )
                return {};

        Edit.SetMetadata( std::move( Metadata ) );

        return Document.Commit( Edit );
    }
}
