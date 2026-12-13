#include "decal_view.h"

#include "assets/fgd.h"
#include "core/entity_editing.h"
#include "texture_catalog.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <utility>

namespace pble
{
    namespace
    {
        constexpr double PLANE_ALLOWANCE = 1.0 / 16;
        constexpr double EDGE_ALLOWANCE = 1.0 / 1024;

        bool FitsViewCoordinates( Vec3 vecPoint )
        {
            constexpr auto MAX_COORDINATE = double( std::numeric_limits<float>::max() );

            return std::abs( vecPoint.dblX ) <= MAX_COORDINATE && std::abs( vecPoint.dblY ) <= MAX_COORDINATE && std::abs( vecPoint.dblZ ) <= MAX_COORDINATE;
        }

        const CatalogTexture_t *DecalTexture( const MapEntity_t &Entity, const CTextureCatalog &Catalog )
        {
            const auto Texture = std::find_if( Entity.Properties.rbegin(), Entity.Properties.rend(), []( const auto &Property )
                                               {
                                                   return QString::fromStdString( Property.first ).compare( QStringLiteral( "texture" ), Qt::CaseInsensitive ) == 0;
                                               } );

            return Texture == Entity.Properties.rend() ? nullptr : Catalog.Find( QString::fromStdString( Texture->second ) );
        }

        bool NearBounds( Vec3 vecPoint, Bounds_t Bounds )
        {
            return vecPoint.dblX >= Bounds.vecMins.dblX - PLANE_ALLOWANCE && vecPoint.dblX <= Bounds.vecMaxs.dblX + PLANE_ALLOWANCE && vecPoint.dblY >= Bounds.vecMins.dblY - PLANE_ALLOWANCE && vecPoint.dblY <= Bounds.vecMaxs.dblY + PLANE_ALLOWANCE && vecPoint.dblZ >= Bounds.vecMins.dblZ - PLANE_ALLOWANCE && vecPoint.dblZ <= Bounds.vecMaxs.dblZ + PLANE_ALLOWANCE;
        }

        bool InsideFace( Vec3 vecPoint, const BrushFace_t &Face, std::span<const Vec3> Vertices )
        {
            const auto &Winding = Face.Winding;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Winding.size(); ++iLoopIndex )
            {
                const auto vecFirst = Vertices[Winding[iLoopIndex]];
                const auto vecNext = Vertices[Winding[( iLoopIndex + 1 ) % Winding.size()]];

                if ( !FitsViewCoordinates( vecFirst ) || !FitsViewCoordinates( vecNext ) )
                    return false;

                const auto vecEdge = vecNext - vecFirst;
                const auto dblLength = std::hypot( vecEdge.dblX, vecEdge.dblY, vecEdge.dblZ );

                if ( dblLength == 0 )
                    return false;

                const auto vecInward = Cross( Face.Plane.vecNormal, vecEdge );
                const auto dblDistance = Dot( vecInward, vecPoint - vecFirst ) / dblLength;

                if ( !std::isfinite( dblDistance ) || dblDistance < -EDGE_ALLOWANCE )
                    return false;
            }

            return true;
        }

        struct HostFace_t
        {
            ObjectID_t ID;
            const CBrush *pBrush;
            std::size_t iIndex;
            Vec3 vecOrigin;
        };

        std::optional<HostFace_t> NearestFace( const CDocument &Document, Vec3 vecOrigin, const std::set<ObjectID_t> &HiddenBrushes )
        {
            std::optional<HostFace_t> ResultValue;
            double dblBestDistance = std::numeric_limits<double>::infinity();

            for ( const auto &[ID, Brush] : Document.Brushes() )
            {
                if ( HiddenBrushes.contains( ID ) || !NearBounds( vecOrigin, Brush.Bounds() ) )
                    continue;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
                {
                    const auto &Face = Brush.Faces()[iLoopIndex];

                    if ( Face.Winding.size() < 3 )
                        continue;

                    const auto vecAnchor = Brush.Vertices()[Face.Winding.front()];
                    const double dblDistance = Dot( Face.Plane.vecNormal, vecOrigin - vecAnchor );
                    const double dblAbsolute = std::abs( dblDistance );

                    if ( !std::isfinite( dblDistance ) || dblAbsolute > PLANE_ALLOWANCE || dblAbsolute >= dblBestDistance )
                        continue;

                    const auto vecProjected = vecOrigin - Face.Plane.vecNormal * dblDistance;

                    if ( InsideFace( vecProjected, Face, Brush.Vertices() ) )
                    {
                        dblBestDistance = dblAbsolute;
                        ResultValue = HostFace_t{ ID, &Brush, iLoopIndex, vecProjected };
                    }
                }
            }

            return ResultValue;
        }

        using Coordinate = double Vec2_t::*;

        std::vector<Vec2_t> ClipAxis( std::span<const Vec2_t> PolygonValue, Coordinate pCoordinate, double dblBoundary, bool bLower )
        {
            if ( PolygonValue.empty() )
                return {};

            std::vector<Vec2_t> ResultValue;
            ResultValue.reserve( PolygonValue.size() + 1 );
            const auto fnInside = [=]( Vec2_t vecPoint )
            {
                return bLower ? vecPoint.*pCoordinate >= dblBoundary : vecPoint.*pCoordinate <= dblBoundary;
            };

            auto vecPrevious = PolygonValue.back();
            bool bPreviousInside = fnInside( vecPrevious );

            for ( const auto vecCurrent : PolygonValue )
            {
                const bool bCurrentInside = fnInside( vecCurrent );
                const auto dblFirst = vecPrevious.*pCoordinate;
                const auto dblSecond = vecCurrent.*pCoordinate;

                if ( bPreviousInside != bCurrentInside && dblFirst != dblBoundary && dblSecond != dblBoundary )
                {
                    const auto dblFraction = ( dblBoundary - dblFirst ) / ( dblSecond - dblFirst );
                    Vec2_t vecIntersection{ std::lerp( vecPrevious.dblX, vecCurrent.dblX, dblFraction ), std::lerp( vecPrevious.dblY, vecCurrent.dblY, dblFraction ) };
                    vecIntersection.*pCoordinate = dblBoundary;
                    ResultValue.push_back( vecIntersection );
                }

                if ( bCurrentInside )
                    ResultValue.push_back( vecCurrent );

                vecPrevious = vecCurrent;
                bPreviousInside = bCurrentInside;
            }

            return ResultValue;
        }

        bool HasArea( std::span<const Vec2_t> PolygonValue )
        {
            if ( PolygonValue.size() < 3 )
                return false;

            const auto vecCenter = PolygonValue.front();
            double dblTwiceArea{};

            for ( std::size_t iLoopIndex = 1; iLoopIndex + 1 < PolygonValue.size(); ++iLoopIndex )
            {
                const auto vecFirst = PolygonValue[iLoopIndex];
                const auto vecSecond = PolygonValue[iLoopIndex + 1];
                dblTwiceArea += ( vecFirst.dblX - vecCenter.dblX ) * ( vecSecond.dblY - vecCenter.dblY ) - ( vecFirst.dblY - vecCenter.dblY ) * ( vecSecond.dblX - vecCenter.dblX );
            }

            return std::isfinite( dblTwiceArea ) && dblTwiceArea != 0;
        }

        std::vector<DecalVertex_t> ClippedPolygon( const DecalView_t &Decal, const CBrush &Brush, const BrushFace_t &Face )
        {
            std::vector<Vec2_t> Footprint;
            Footprint.reserve( Face.Winding.size() );

            for ( const auto iVertex : Face.Winding )
            {
                const auto vecLocal = Brush.Vertices()[iVertex] - Decal.vecOrigin;
                Footprint.push_back( { Dot( vecLocal, Decal.vecRight ), Dot( vecLocal, Decal.vecDown ) } );
            }

            const Vec2_t vecImageSize{ double( Decal.Image.width() ), double( Decal.Image.height() ) };

            for ( const auto pCoordinate : { &Vec2_t::dblX, &Vec2_t::dblY } )
            {
                const auto dblHalf = vecImageSize.*pCoordinate / 2;
                Footprint = ClipAxis( Footprint, pCoordinate, -dblHalf, true );
                Footprint = ClipAxis( Footprint, pCoordinate, dblHalf, false );
            }

            if ( !HasArea( Footprint ) )
                return {};

            const auto dblDeterminant = Dot( Decal.vecRight, Cross( Decal.vecDown, Decal.vecNormal ) );

            if ( std::abs( dblDeterminant ) < 1e-12 )
                return {};

            const auto vecWorldU = Cross( Decal.vecDown, Decal.vecNormal ) * ( 1 / dblDeterminant );
            const auto vecWorldV = Cross( Decal.vecNormal, Decal.vecRight ) * ( 1 / dblDeterminant );
            std::vector<DecalVertex_t> PolygonValue;
            PolygonValue.reserve( Footprint.size() );

            for ( const auto vecPoint : Footprint )
            {
                const auto vecPosition = Decal.vecOrigin + vecWorldU * vecPoint.dblX + vecWorldV * vecPoint.dblY;

                if ( !FitsViewCoordinates( vecPosition ) )
                    return {};

                PolygonValue.push_back( { vecPosition, { 0.5 + vecPoint.dblX / vecImageSize.dblX, 0.5 + vecPoint.dblY / vecImageSize.dblY } } );
            }

            return PolygonValue;
        }
    }

    std::optional<DecalView_t> ProjectDecal( const MapEntity_t &Entity, const FGDClass_t *pDefinition,
                                             const CTextureCatalog &Catalog, const CDocument &Document, const std::set<ObjectID_t> &HiddenBrushes )
    {
        const bool bEnabled = pDefinition ? ( pDefinition->KindValue == FGDClassKind::Point && pDefinition->bDecal )
                                          : QString::fromStdString( Entity.strClassName ).compare( QStringLiteral( "infodecal" ), Qt::CaseInsensitive ) == 0;

        if ( !bEnabled || !Entity.IsPoint() )
            return {};

        const auto *pTexture = DecalTexture( Entity, Catalog );
        const auto Origin = EntityOrigin( Entity );

        if ( !pTexture || pTexture->Image.isNull() || !Origin || !FitsViewCoordinates( *Origin ) )
            return {};

        const auto Host = NearestFace( Document, *Origin, HiddenBrushes );

        if ( !Host )
            return {};

        return ProjectDecalOnFace( Host->ID, *Host->pBrush, Host->iIndex, Host->vecOrigin,
                                   pTexture->DecalImage.isNull() ? pTexture->Image : pTexture->DecalImage );
    }

    std::optional<DecalView_t> ProjectDecalOnFace( ObjectID_t BrushID, const CBrush &Brush, std::size_t iFaceIndex,
                                                   Vec3 vecOrigin, const QImage &Image )
    {
        if ( iFaceIndex >= Brush.Faces().size() || Image.isNull() )
            return {};

        const auto &Face = Brush.Faces()[iFaceIndex];
        const auto vecU = Face.Texture.vecUAxis * ( 1 / Face.Texture.vecScale.dblX );
        const auto vecV = Face.Texture.vecVAxis * ( 1 / Face.Texture.vecScale.dblY );
        const auto dblScale = std::sqrt( Dot( vecU, vecU ) );

        if ( !( dblScale > 0 ) || !std::isfinite( dblScale ) )
            return {};

        const auto vecNormal = Face.Plane.vecNormal;
        const auto vecRight = ( vecU - vecNormal * Dot( vecU, vecNormal ) ) * ( 1 / dblScale );
        const auto vecDown = ( vecV - vecNormal * Dot( vecV, vecNormal ) ) * ( 1 / dblScale );
        DecalView_t ResultValue{ BrushID, iFaceIndex, vecOrigin, Face.Plane.vecNormal, vecRight, vecDown, Image, {} };
        ResultValue.PolygonValue = ClippedPolygon( ResultValue, Brush, Face );

        if ( ResultValue.PolygonValue.empty() )
            return {};

        return ResultValue;
    }
}
