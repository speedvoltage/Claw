#include "face_construction.h"
#include "brush_partition.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pble
{
    std::optional<BrushTransform_t> RotationAboutAxis( Vec3 vecAxis, double dblDegrees, Vec3 vecPivot )
    {
        const auto Axis = Plane_t{ vecAxis, 0 }.Unit();

        if ( !Axis || !std::isfinite( dblDegrees ) || !IsFinite( vecPivot ) )
            return {};

        const auto N = Axis->vecNormal;
        const double dblAngle = dblDegrees * std::numbers::pi / 180;
        const auto fnRotate = [&]( Vec3 P )
        {
            return P * std::cos( dblAngle ) + Cross( N, P ) * std::sin( dblAngle ) + N * ( Dot( N, P ) * ( 1 - std::cos( dblAngle ) ) );
        };

        BrushTransform_t Rotation{ fnRotate( { 1, 0, 0 } ), fnRotate( { 0, 1, 0 } ), fnRotate( { 0, 0, 1 } ), {} };

        return Rotation.Around( vecPivot );
    }

    BrushFragment_t OriginalFragment( const CBrush &Brush )
    {
        BrushFragment_t Part{ Brush, {} };

        for ( std::size_t i = 0; i < Brush.Faces().size(); ++i )
            Part.SourceFaces.push_back( i );

        return Part;
    }

    namespace
    {
        bool SamePlane( Plane_t A, Plane_t B )
        {
            return Dot( A.vecNormal, B.vecNormal ) > 1 - 1e-8 && std::abs( A.dblDistance - B.dblDistance ) < 0.001;
        }

        std::optional<std::vector<Vec3>> InsetLoop( const CBrush &Source, const BrushFace_t &Face, double dblInset )
        {
            const auto &Loop = Face.Winding;
            const auto &Vertices = Source.Vertices();
            std::vector<Vec3> Result;
            std::vector<Vec3> Normals;
            Vec3 vecCenter{};

            for ( auto i : Loop )
                vecCenter = vecCenter + Vertices[i];

            vecCenter = vecCenter * ( 1.0 / Loop.size() );

            for ( std::size_t i = 0; i < Loop.size(); ++i )
            {
                const auto P = Vertices[Loop[i]];
                const auto Edge = Vertices[Loop[( i + 1 ) % Loop.size()]] - P;
                auto Normal = Plane_t{ Cross( Face.Plane.vecNormal, Edge ), 0 }.Unit();

                if ( !Normal )
                    return {};

                const auto N = Normal->vecNormal;
                Normals.push_back( Dot( vecCenter - P, N ) < 0 ? N * -1 : N );
            }

            for ( std::size_t i = 0; i < Loop.size(); ++i )
            {
                const auto A = Normals[( i + Loop.size() - 1 ) % Loop.size()];
                const auto B = Normals[i];
                const double dblScale = 1 + Dot( A, B );

                if ( dblScale < 1e-8 )
                    return {};

                const auto P = Vertices[Loop[i]] + ( A + B ) * ( dblInset / dblScale );

                for ( std::size_t j = 0; j < Loop.size(); ++j )
                    if ( Dot( P - Vertices[Loop[j]], Normals[j] ) < dblInset - 1e-5 )
                        return {};

                Result.push_back( P );
            }

            return Result;
        }

        std::optional<BrushFragment_t> Sweep( const CBrush &Source, std::size_t iFace, const std::vector<Vec3> &Loop,
                                              const BrushTransform_t &Transform, bool bLock )
        {
            const auto &Face = Source.Faces()[iFace];
            auto End = Source.Transformed( Transform, bLock );

            if ( !End || End->Faces().size() != Source.Faces().size() )
                return {};

            const auto &Cap = End->Faces()[iFace];
            const auto &N = Face.Plane.vecNormal;
            std::vector<Vec3> Points = Loop;

            for ( auto P : Loop )
            {
                const auto Q = Transform.Apply( P );

                if ( Dot( N, Q ) < Face.Plane.dblDistance - 0.0001 || Dot( Cap.Plane.vecNormal, P ) > Cap.Plane.dblDistance + 0.0001 )
                    return {};

                if ( Dot( Q - P, Q - P ) > 1e-12 )
                    Points.push_back( Q );
            }

            auto Brush = ConvexBrushFromPoints( Points, Face.Texture.strName );

            if ( !Brush )
                return {};

            std::vector<FaceTextureChange_t> Textures;
            std::vector<std::optional<std::size_t>> Sources( Brush->Faces().size() );
            bool bStart = false;
            bool bEnd = false;

            for ( std::size_t i = 0; i < Brush->Faces().size(); ++i )
            {
                const auto Plane = Brush->Faces()[i].Plane;

                if ( SamePlane( Plane, Cap.Plane ) )
                {
                    bEnd = true;
                    Sources[i] = iFace;
                    Textures.push_back( { i, Cap.Texture } );
                }
                else if ( SamePlane( Plane, { N * -1, -Face.Plane.dblDistance } ) )
                {
                    bStart = true;
                    Textures.push_back( { i, Face.Texture } );
                }
                else
                {
                    for ( std::size_t j = 0; j < Source.Faces().size(); ++j )
                    {
                        if ( SamePlane( Plane, Source.Faces()[j].Plane ) )
                        {
                            Sources[i] = j;
                            Textures.push_back( { i, Source.Faces()[j].Texture } );

                            break;
                        }
                    }
                }
            }

            if ( !bStart || !bEnd )
                return {};

            auto Mapped = Brush->WithFaceTextures( Textures );

            if ( !Mapped )
                return {};

            return BrushFragment_t{ std::move( *Mapped ), std::move( Sources ) };
        }

        std::optional<BrushFragment_t> Resize( const CBrush &Source, std::span<const std::size_t> Faces, const FaceConstruction_t &Settings )
        {
            std::vector<FacePlane_t> Planes;

            for ( const auto &Face : Source.Faces() )
                Planes.push_back( { Face.Plane, Face.Texture } );

            for ( auto i : Faces )
            {
                auto &Face = Planes[i];
                const auto vecMove = Settings.Axis.value_or( Face.Plane.vecNormal ) * Settings.dblDistance;
                const auto dblChange = Dot( vecMove, Face.Plane.vecNormal );

                if ( std::abs( dblChange ) < 0.01 )
                    return {};

                Face.Plane.dblDistance += dblChange;

                if ( Settings.bTextureLock )
                {
                    const auto Shifted = Source.Transformed( BrushTransform_t::Translation( vecMove ), true );

                    if ( !Shifted )
                        return {};

                    Face.Texture = Shifted->Faces()[i].Texture;
                }
            }

            auto Brush = CBrush::FromPlanes( Planes );

            if ( !Brush || Brush->Faces().size() != Planes.size() || Brush->Vertices().size() != Source.Vertices().size() )
                return {};

            auto Part = OriginalFragment( *Brush );

            for ( std::size_t i = 0; i < Planes.size(); ++i )
                if ( !SamePlane( Planes[i].Plane, Brush->Faces()[i].Plane ) || Source.Faces()[i].Winding.size() != Brush->Faces()[i].Winding.size() )
                    return {};

            return Part;
        }

        std::optional<std::vector<BrushFragment_t>> Panel( const CBrush &Source, std::size_t iFace,
                                                           const std::vector<Vec3> &Inner, const FaceConstruction_t &Settings )
        {
            const auto &Face = Source.Faces()[iFace];
            const auto &Loop = Face.Winding;
            std::vector<Plane_t> Edges;
            std::vector<BrushFragment_t> Parts{ OriginalFragment( Source ) };

            if ( Loop.size() > 64 )
                return {};

            for ( std::size_t i = 0; i < Loop.size(); ++i )
            {
                const auto P = Source.Vertices()[Loop[i]];
                const auto Q = Source.Vertices()[Loop[( i + 1 ) % Loop.size()]];
                auto Side = Plane_t{ Cross( Q - P, Face.Plane.vecNormal ), 0 }.Unit();

                if ( !Side )
                    return {};

                if ( Dot( Side->vecNormal, Inner[i] - P ) > 0 )
                    Side->vecNormal = Side->vecNormal * -1;

                Side->dblDistance = Dot( Side->vecNormal, Inner[i] );
                Edges.push_back( *Side );

                auto Split = partition::SplitFragment( Parts.front(), *Side, Face.Texture.strName );

                if ( !Split || !Split->Behind || !Split->Beyond )
                    return {};

                Parts.front() = std::move( *Split->Behind );
            }

            // Peter: Assign each rim to its nearest edge. Adjacent edges meet on their bisector.
            double dblTotal = Parts.front().Brush.Volume();

            for ( const auto &A : Edges )
            {
                auto Rim = partition::SplitFragment( OriginalFragment( Source ), A, Face.Texture.strName );

                if ( !Rim || !Rim->Beyond )
                    return {};

                auto Piece = std::move( *Rim->Beyond );

                for ( const auto &B : Edges )
                {
                    if ( &A == &B )
                        continue;

                    const auto Bisector = Plane_t{ B.vecNormal - A.vecNormal, B.dblDistance - A.dblDistance }.Unit();

                    if ( !Bisector )
                        return {};

                    auto Split = partition::SplitFragment( Piece, *Bisector, Face.Texture.strName );

                    if ( !Split || !Split->Behind )
                        return {};

                    Piece = std::move( *Split->Behind );
                }

                dblTotal += Piece.Brush.Volume();
                Parts.push_back( std::move( Piece ) );
            }

            if ( std::abs( dblTotal - Source.Volume() ) > std::max( 1e-6, Source.Volume() * 1e-8 ) )
                return {};

            if ( Settings.dblDistance == 0 )
                return Parts;

            auto &Core = Parts.front();
            const auto It = std::find( Core.SourceFaces.begin(), Core.SourceFaces.end(), iFace );

            if ( It == Core.SourceFaces.end() )
                return {};

            const std::size_t iCap = It - Core.SourceFaces.begin();
            auto Moved = Resize( Core.Brush, { &iCap, 1 }, Settings );

            if ( !Moved )
                return {};

            Core.Brush = std::move( Moved->Brush );

            for ( std::size_t i = 1; i < Parts.size(); ++i )
                if ( !partition::Separated( Core.Brush, Parts[i].Brush ) )
                    return {};

            return Parts;
        }
    }

    std::optional<std::vector<BrushFragment_t>> ConstructFaces( const CBrush &Source, std::span<const std::size_t> Faces, const FaceConstruction_t &Settings )
    {
        const auto Op = Settings.Operation;
        const auto dblAmount = Settings.dblDistance;

        if ( Faces.empty() || !std::isfinite( dblAmount ) || !std::isfinite( Settings.dblBorder ) ||
             ( Op != FaceOperation::Rotate && Op != FaceOperation::Panel && std::abs( dblAmount ) < 0.01 ) )
            return {};

        for ( auto i : Faces )
            if ( i >= Source.Faces().size() )
                return {};

        if ( Op == FaceOperation::Resize )
        {
            auto Resized = Resize( Source, Faces, Settings );

            if ( !Resized )
                return {};

            return std::vector<BrushFragment_t>{ std::move( *Resized ) };
        }

        if ( ( Op == FaceOperation::Panel || Op == FaceOperation::Inset ) && Faces.size() != 1 )
            return {};

        std::vector<BrushFragment_t> Parts{ OriginalFragment( Source ) };

        for ( auto iFace : Faces )
        {
            const auto &Face = Source.Faces()[iFace];
            const auto N = Face.Plane.vecNormal;
            const auto Axis = Settings.Axis.value_or( N );
            auto Transform = BrushTransform_t::Translation( Axis * dblAmount );
            std::vector<Vec3> Loop;

            for ( auto i : Face.Winding )
                Loop.push_back( Source.Vertices()[i] );

            if ( Op == FaceOperation::Inset || Op == FaceOperation::Panel )
            {
                if ( Op == FaceOperation::Panel && Settings.dblBorder < 0.01 )
                    return {};

                auto Inner = InsetLoop( Source, Face, Op == FaceOperation::Inset ? dblAmount : Settings.dblBorder );

                if ( !Inner )
                    return {};

                if ( Op == FaceOperation::Inset )
                {
                    std::vector<MappedVertex_t> Points;

                    for ( std::size_t i = 0; i < Source.Vertices().size(); ++i )
                        Points.push_back( { Source.Vertices()[i], i } );

                    for ( std::size_t i = 0; i < Loop.size(); ++i )
                        Points[Face.Winding[i]].vecPosition = ( *Inner )[i];

                    auto Edited = ReshapeBrush( Source, Points );

                    if ( !Edited || Edited->Brush.Vertices().size() != Source.Vertices().size() || Edited->Brush.Faces().size() != Source.Faces().size() )
                        return {};

                    Parts.front() = std::move( *Edited );

                    return Parts;
                }

                return Panel( Source, iFace, *Inner, Settings );
            }
            else if ( Op == FaceOperation::Rotate )
            {
                if ( std::abs( Settings.dblAngle ) >= 179.9 || std::abs( Settings.dblAngle ) < 0.001 )
                    return {};

                auto Rotation = RotationAboutAxis( Axis, Settings.dblAngle, Settings.vecPivot );

                if ( !Rotation )
                    return {};

                Transform = *Rotation;
            }

            auto Part = Sweep( Source, iFace, Loop, Transform, Settings.bTextureLock );

            if ( !Part )
                return {};

            for ( const auto &Existing : Parts )
                if ( !partition::Separated( Existing.Brush, Part->Brush ) )
                    return {};

            Parts.push_back( std::move( *Part ) );
        }

        if ( Op == FaceOperation::Extend )
        {
            std::vector<const CBrush *> Pieces;
            double dblVolume = 0;

            for ( const auto &Part : Parts )
            {
                Pieces.push_back( &Part.Brush );
                dblVolume += Part.Brush.Volume();
            }

            auto Merged = MergeBrushes( Pieces );

            if ( !Merged || std::abs( Merged->Brush.Volume() - dblVolume ) > std::max( 1e-6, dblVolume * 1e-8 ) )
                return {};

            for ( std::size_t i = 0; i < Merged->SourceFaces.size(); ++i )
            {
                if ( Merged->SourceFaces[i] )
                    continue;

                for ( const auto &Part : Parts )
                    for ( std::size_t j = 0; j < Part.SourceFaces.size(); ++j )
                        if ( Part.SourceFaces[j] && SamePlane( Merged->Brush.Faces()[i].Plane, Part.Brush.Faces()[j].Plane ) )
                            Merged->SourceFaces[i] = Part.SourceFaces[j];
            }

            Parts = { std::move( *Merged ) };
        }

        return Parts;
    }
}
