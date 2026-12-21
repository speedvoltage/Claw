#include "geometry.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <tuple>
#include <utility>

namespace claw
{
    Vec3 operator+( Vec3 vecLeft, Vec3 vecRight )
    {
        return { vecLeft.dblX + vecRight.dblX, vecLeft.dblY + vecRight.dblY, vecLeft.dblZ + vecRight.dblZ };
    }

    Vec3 operator-( Vec3 vecLeft, Vec3 vecRight )
    {
        return { vecLeft.dblX - vecRight.dblX, vecLeft.dblY - vecRight.dblY, vecLeft.dblZ - vecRight.dblZ };
    }

    Vec3 operator*( Vec3 vecVector, double dblScalar )
    {
        return { vecVector.dblX * dblScalar, vecVector.dblY * dblScalar, vecVector.dblZ * dblScalar };
    }

    double Dot( Vec3 vecLeft, Vec3 vecRight )
    {
        return vecLeft.dblX * vecRight.dblX + vecLeft.dblY * vecRight.dblY + vecLeft.dblZ * vecRight.dblZ;
    }

    Vec3 Cross( Vec3 vecLeft, Vec3 vecRight )
    {
        return { vecLeft.dblY * vecRight.dblZ - vecLeft.dblZ * vecRight.dblY, vecLeft.dblZ * vecRight.dblX - vecLeft.dblX * vecRight.dblZ,
                 vecLeft.dblX * vecRight.dblY - vecLeft.dblY * vecRight.dblX };
    }

    bool IsFinite( Vec3 vecVector )
    {
        return std::isfinite( vecVector.dblX ) && std::isfinite( vecVector.dblY ) && std::isfinite( vecVector.dblZ );
    }

    namespace
    {
        constexpr double ROUNDOFF = 32 * std::numeric_limits<double>::epsilon();
        constexpr double RIGID_TOLERANCE = 1e-10;

        Vec3 LinearPart( const BrushTransform_t &Transform, Vec3 vecPoint )
        {
            return Transform.vecXAxis * vecPoint.dblX + Transform.vecYAxis * vecPoint.dblY + Transform.vecZAxis * vecPoint.dblZ;
        }

        std::pair<double, double> CosineSine( double dblDegrees )
        {
            const double dblAngle = std::remainder( dblDegrees, 360.0 );

            if ( dblAngle == 0 )
            {
                return { 1, 0 };
            }

            if ( std::abs( dblAngle ) == 90 )
            {
                return { 0, std::copysign( 1.0, dblAngle ) };
            }

            if ( std::abs( dblAngle ) == 180 )
            {
                return { -1, 0 };
            }

            const double dblRadians = dblAngle * ( std::numbers::pi / 180 );

            return { std::cos( dblRadians ), std::sin( dblRadians ) };
        }

        Vec3 Divided( Vec3 vecValue, double dblDivisor )
        {
            return { vecValue.dblX / dblDivisor, vecValue.dblY / dblDivisor, vecValue.dblZ / dblDivisor };
        }

        double MaxComponent( Vec3 vecValue )
        {
            return std::max( { std::abs( vecValue.dblX ), std::abs( vecValue.dblY ), std::abs( vecValue.dblZ ) } );
        }

        Plane_t ScaledForConstruction( Plane_t Plane, Plane_t Metric )
        {
            const int iExponent = std::ilogb( MaxComponent( Plane.vecNormal ) );
            Vec3 vecNormal{ std::scalbn( Plane.vecNormal.dblX, -iExponent ), std::scalbn( Plane.vecNormal.dblY, -iExponent ),
                            std::scalbn( Plane.vecNormal.dblZ, -iExponent ) };
            const double dblDistance = std::scalbn( Plane.dblDistance, -iExponent );

            if ( !std::isfinite( dblDistance ) )
            {
                return Metric;
            }

            return { vecNormal, dblDistance };
        }

        std::optional<Plane_t> Normalized( Plane_t Plane )
        {
            const double dblScale = MaxComponent( Plane.vecNormal );

            if ( !IsFinite( Plane.vecNormal ) || !std::isfinite( Plane.dblDistance ) || dblScale == 0 )
            {
                return std::nullopt;
            }

            const Vec3 vecDirection = Divided( Plane.vecNormal, dblScale );
            const double dblLength = std::sqrt( Dot( vecDirection, vecDirection ) );
            const double dblScaledDistance = Plane.dblDistance / dblScale;
            const double dblDistance = std::isfinite( dblScaledDistance )
                                           ? dblScaledDistance / dblLength
                                           : ( Plane.dblDistance / dblLength ) / dblScale;

            if ( !std::isfinite( dblDistance ) || ( Plane.dblDistance != 0 && dblDistance == 0 ) )
            {
                return std::nullopt;
            }

            return Plane_t{ Divided( vecDirection, dblLength ), dblDistance };
        }

        double DotMagnitude( Vec3 vecLeft, Vec3 vecRight )
        {
            return std::abs( vecLeft.dblX * vecRight.dblX ) + std::abs( vecLeft.dblY * vecRight.dblY ) + std::abs( vecLeft.dblZ * vecRight.dblZ );
        }

        struct TransformedBasis_t
        {
            BrushTransform_t Dual;
            double dblVolume;
        };

        std::optional<TransformedBasis_t> TransformBasis( const BrushTransform_t &Transform, double dblVolume )
        {
            const Vec3 vecScales{ MaxComponent( Transform.vecXAxis ), MaxComponent( Transform.vecYAxis ), MaxComponent( Transform.vecZAxis ) };

            if ( vecScales.dblX == 0 || vecScales.dblY == 0 || vecScales.dblZ == 0 )
            {
                return {};
            }

            const Vec3 vecX = Divided( Transform.vecXAxis, vecScales.dblX );
            const Vec3 vecY = Divided( Transform.vecYAxis, vecScales.dblY );
            const Vec3 vecZ = Divided( Transform.vecZAxis, vecScales.dblZ );
            const Vec3 vecYZ = Cross( vecY, vecZ );
            const double dblDeterminant = Dot( vecX, vecYZ );

            if ( !std::isfinite( dblDeterminant ) || std::abs( dblDeterminant ) <= ROUNDOFF * DotMagnitude( vecX, vecYZ ) )
            {
                return {};
            }

            const BrushTransform_t Dual{ Divided( Divided( vecYZ, dblDeterminant ), vecScales.dblX ),
                                         Divided( Divided( Cross( vecZ, vecX ), dblDeterminant ), vecScales.dblY ),
                                         Divided( Divided( Cross( vecX, vecY ), dblDeterminant ), vecScales.dblZ ),
                                         {} };
            double dblMantissa = 1;
            int iTotalExponent = 0;

            for ( double dblFactor : { dblVolume, vecScales.dblX, vecScales.dblY, vecScales.dblZ, std::abs( dblDeterminant ) } )
            {
                int iExponent;
                dblMantissa *= std::frexp( dblFactor, &iExponent );
                iTotalExponent += iExponent;
            }

            dblVolume = std::ldexp( dblMantissa, iTotalExponent );

            if ( !IsFinite( Dual.vecXAxis ) || !IsFinite( Dual.vecYAxis ) || !IsFinite( Dual.vecZAxis ) || !std::isfinite( dblVolume ) || dblVolume <= 0 )
            {
                return {};
            }

            return TransformedBasis_t{ Dual, dblVolume };
        }

        bool ValidTextureName( const std::string &strName )
        {
            return std::none_of( strName.begin(), strName.end(), []( unsigned char iCh )
                                 {
                                     return iCh < 32 || iCh == 127;
                                 } );
        }

        bool TransformProjection( TextureProjection_t &Texture, Vec3 vecNormal, const BrushTransform_t &Dual, Vec3 vecOffset, bool bLocked )
        {
            if ( bLocked )
            {
                Texture.vecUAxis = LinearPart( Dual, Texture.vecUAxis );
                Texture.vecVAxis = LinearPart( Dual, Texture.vecVAxis );
                Texture.vecOffset.dblX -= Dot( Texture.vecUAxis, vecOffset ) / Texture.vecScale.dblX;
                Texture.vecOffset.dblY -= Dot( Texture.vecVAxis, vecOffset ) / Texture.vecScale.dblY;
            }
            else
            {
                const Vec3 vecU = Divided( Texture.vecUAxis, MaxComponent( Texture.vecUAxis ) );
                const Vec3 vecV = Divided( Texture.vecVAxis, MaxComponent( Texture.vecVAxis ) );
                const Vec3 vecProjectionNormal = Cross( vecU, vecV );

                if ( std::abs( Dot( vecNormal, vecProjectionNormal ) ) > ROUNDOFF * MaxComponent( vecProjectionNormal ) )
                {
                    return true;
                }

                const auto OldAxes = TextureProjection_t::ForNormal( vecProjectionNormal );
                const auto NewAxes = TextureProjection_t::ForNormal( vecNormal );
                auto fnReproject = [&]( Vec3 vecAxis )
                {
                    return NewAxes.vecUAxis * Dot( OldAxes.vecUAxis, vecAxis ) + NewAxes.vecVAxis * Dot( OldAxes.vecVAxis, vecAxis );
                };

                Texture.vecUAxis = fnReproject( Texture.vecUAxis );
                Texture.vecVAxis = fnReproject( Texture.vecVAxis );
            }

            return Texture.ProjectionNormal().has_value();
        }

        double Residual( const Plane_t &Plane, Vec3 vecPoint )
        {
            return std::fma( Plane.vecNormal.dblX, vecPoint.dblX,
                             std::fma( Plane.vecNormal.dblY, vecPoint.dblY, std::fma( Plane.vecNormal.dblZ, vecPoint.dblZ, -Plane.dblDistance ) ) );
        }

        double ResidualTolerance( const Plane_t &Plane, Vec3 vecPoint )
        {
            return ROUNDOFF * ( std::abs( Plane.dblDistance ) + DotMagnitude( Plane.vecNormal, vecPoint ) );
        }

        Vec3 Intersection( const Plane_t &A, const Plane_t &B, const Plane_t &C )
        {
            const Vec3 vecBc = Cross( B.vecNormal, C.vecNormal );
            const Vec3 vecCa = Cross( C.vecNormal, A.vecNormal );
            const Vec3 vecAb = Cross( A.vecNormal, B.vecNormal );

            return Divided( vecBc * A.dblDistance + vecCa * B.dblDistance + vecAb * C.dblDistance, Dot( vecAb, C.vecNormal ) );
        }

        std::optional<Vec3> ReferencePoint( const std::vector<Plane_t> &Planes )
        {
            const Plane_t &A = *std::min_element( Planes.begin(), Planes.end(), []( const Plane_t &Left, const Plane_t &Right )
                                                  {
                                                      return std::abs( Left.dblDistance ) < std::abs( Right.dblDistance );
                                                  } );

            const Plane_t *pB = nullptr;
            Vec3 vecAb{};

            for ( const Plane_t &Candidate : Planes )
            {
                const Vec3 vecArea = Cross( A.vecNormal, Candidate.vecNormal );

                if ( Dot( vecArea, vecArea ) > Dot( vecAb, vecAb ) )
                {
                    vecAb = vecArea;
                    pB = &Candidate;
                }
            }

            const Plane_t &C = *std::max_element( Planes.begin(), Planes.end(), [&]( const Plane_t &Left, const Plane_t &Right )
                                                  {
                                                      return std::abs( Dot( vecAb, Left.vecNormal ) ) < std::abs( Dot( vecAb, Right.vecNormal ) );
                                                  } );

            if ( !pB || std::abs( Dot( vecAb, C.vecNormal ) ) <= ROUNDOFF * DotMagnitude( vecAb, C.vecNormal ) )
            {
                return std::nullopt;
            }

            const Vec3 vecPoint = Intersection( A, *pB, C );

            return IsFinite( vecPoint ) ? std::optional<Vec3>{ vecPoint } : std::nullopt;
        }

        struct LocalPlane_t
        {
            Plane_t Plane;
            double dblUncertainty;
        };

        bool BoundedDirections( const std::vector<LocalPlane_t> &Planes )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Planes.size(); ++iLoopIndex )
            {
                for ( std::size_t iInnerIndex = iLoopIndex + 1; iInnerIndex < Planes.size(); ++iInnerIndex )
                {
                    const auto vecDirection = Cross( Planes[iLoopIndex].Plane.vecNormal, Planes[iInnerIndex].Plane.vecNormal );

                    if ( vecDirection == Vec3{} )
                        continue;

                    bool bPositive = false;
                    bool bNegative = false;

                    for ( const auto &Candidate : Planes )
                    {
                        const auto vecN = Candidate.Plane.vecNormal;
                        const double dblSlope = Dot( vecDirection, vecN );
                        const double dblTolerance = ROUNDOFF * DotMagnitude( vecDirection, vecN );
                        bPositive |= dblSlope > dblTolerance;
                        bNegative |= dblSlope < -dblTolerance;
                    }

                    if ( !bPositive || !bNegative )
                        return false;
                }
            }

            return true;
        }

        using Incidence = std::vector<std::size_t>;
        using CornerMap = std::map<Incidence, Vec3>;

        bool AddCorner( CornerMap &Corners, const std::vector<LocalPlane_t> &Planes,
                        std::size_t iFirst, std::size_t iSecond, std::size_t iThird )
        {
            const LocalPlane_t &A = Planes[iFirst];
            const LocalPlane_t &B = Planes[iSecond];
            const LocalPlane_t &C = Planes[iThird];
            Vec3 vecPoint = Intersection( A.Plane, B.Plane, C.Plane );
            vecPoint = vecPoint + Intersection( { A.Plane.vecNormal, -Residual( A.Plane, vecPoint ) },
                                                { B.Plane.vecNormal, -Residual( B.Plane, vecPoint ) },
                                                { C.Plane.vecNormal, -Residual( C.Plane, vecPoint ) } );

            if ( !IsFinite( vecPoint ) )
            {
                return false;
            }

            const Vec3 vecAb = Cross( A.Plane.vecNormal, B.Plane.vecNormal );
            const Vec3 vecBc = Cross( B.Plane.vecNormal, C.Plane.vecNormal );
            const Vec3 vecCa = Cross( C.Plane.vecNormal, A.Plane.vecNormal );
            const double dblDeterminant = std::abs( Dot( vecAb, C.Plane.vecNormal ) );
            Incidence IncidenceValue;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Planes.size(); ++iLoopIndex )
            {
                const double dblError = Residual( Planes[iLoopIndex].Plane, vecPoint );
                const Vec3 vecN = Planes[iLoopIndex].Plane.vecNormal;
                const double dblPropagated = ( std::abs( Dot( vecN, vecBc ) ) * A.dblUncertainty + std::abs( Dot( vecN, vecCa ) ) * B.dblUncertainty + std::abs( Dot( vecN, vecAb ) ) * C.dblUncertainty ) / dblDeterminant;
                const double dblTolerance = Planes[iLoopIndex].dblUncertainty + ResidualTolerance( Planes[iLoopIndex].Plane, vecPoint ) + dblPropagated;

                if ( !std::isfinite( dblError ) || !std::isfinite( dblTolerance ) || dblError > dblTolerance )
                {
                    return false;
                }

                if ( std::abs( dblError ) <= dblTolerance )
                {
                    IncidenceValue.push_back( iLoopIndex );
                }
                else if ( iLoopIndex == iFirst || iLoopIndex == iSecond || iLoopIndex == iThird )
                {
                    return false;
                }
            }

            Corners.try_emplace( std::move( IncidenceValue ), vecPoint );

            return true;
        }

        bool ClipPlanePair( CornerMap &Corners, const std::vector<LocalPlane_t> &Planes,
                            std::size_t iFirst, std::size_t iSecond )
        {
            const Plane_t &A = Planes[iFirst].Plane;
            const Plane_t &B = Planes[iSecond].Plane;
            const Vec3 vecDirection = Cross( A.vecNormal, B.vecNormal );
            const double dblDirectionScale = MaxComponent( vecDirection );

            if ( dblDirectionScale == 0 )
            {
                return true;
            }

            const Vec3 vecAxis = Divided( vecDirection, dblDirectionScale );
            const Vec3 vecAnchor = Intersection( A, B, { vecAxis, 0 } );

            if ( !IsFinite( vecAnchor ) )
            {
                return false;
            }

            double dblLow = -std::numeric_limits<double>::infinity();
            double dblHigh = std::numeric_limits<double>::infinity();
            std::size_t iLowerPlane = 0;
            std::size_t iUpperPlane = 0;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Planes.size(); ++iLoopIndex )
            {
                if ( iLoopIndex == iFirst || iLoopIndex == iSecond )
                {
                    continue;
                }

                const Plane_t &Clipper = Planes[iLoopIndex].Plane;
                const double dblSlope = Dot( Clipper.vecNormal, vecAxis );
                const double dblOffset = Residual( Clipper, vecAnchor );

                if ( !std::isfinite( dblOffset ) )
                {
                    return false;
                }

                if ( std::abs( dblSlope ) <= ROUNDOFF * DotMagnitude( Clipper.vecNormal, vecAxis ) )
                {
                    if ( dblOffset > Planes[iLoopIndex].dblUncertainty + ResidualTolerance( Clipper, vecAnchor ) )
                    {
                        return true;
                    }

                    continue;
                }

                const double dblLimit = -dblOffset / dblSlope;

                if ( dblSlope > 0 && dblLimit < dblHigh )
                {
                    dblHigh = dblLimit;
                    iUpperPlane = iLoopIndex;
                }

                if ( dblSlope < 0 && dblLimit > dblLow )
                {
                    dblLow = dblLimit;
                    iLowerPlane = iLoopIndex;
                }

                if ( dblLow >= dblHigh )
                {
                    return true;
                }
            }

            if ( !std::isfinite( dblLow ) || !std::isfinite( dblHigh ) )
            {
                return false;
            }

            return AddCorner( Corners, Planes, iFirst, iSecond, iLowerPlane ) && AddCorner( Corners, Planes, iFirst, iSecond, iUpperPlane );
        }

        Vec3 AverageOffset( std::span<const Vec3> Vertices, std::span<const std::size_t> Winding )
        {
            const Vec3 vecOrigin = Vertices[Winding.front()];
            Vec3 vecOffset{};

            for ( const auto iIndex : Winding )
            {
                vecOffset = vecOffset + Divided( Vertices[iIndex] - vecOrigin, static_cast<double>( Winding.size() ) );
            }

            return vecOffset;
        }

        bool RepresentableProjection( const TextureProjection_t &Texture, Vec3 vecNormal, std::span<const std::size_t> Winding,
                                      std::span<const Vec3> Vertices )
        {
            const Vec2_t vecOrigin = Texture.Texels( Vertices[Winding.front()] );
            std::vector<Vec2_t> Displacements;
            Vec2_t vecExtent{};

            for ( const auto iIndex : Winding )
            {
                const Vec2_t vecUV = Texture.Texels( Vertices[iIndex] );
                const Vec2_t vecDisplacement{ vecUV.dblX - vecOrigin.dblX, vecUV.dblY - vecOrigin.dblY };

                if ( !std::isfinite( vecDisplacement.dblX ) || !std::isfinite( vecDisplacement.dblY ) )
                {
                    return false;
                }

                vecExtent.dblX = std::max( vecExtent.dblX, std::abs( vecDisplacement.dblX ) );
                vecExtent.dblY = std::max( vecExtent.dblY, std::abs( vecDisplacement.dblY ) );
                Displacements.push_back( vecDisplacement );
            }

            // Peter: Independent Valve 220 rows can intentionally sample just a line on the receiving face.
            if ( !Texture.ValidForNormal( vecNormal ) )
                return vecExtent.dblX > 0 || vecExtent.dblY > 0;

            if ( vecExtent.dblX == 0 || vecExtent.dblY == 0 )
            {
                return false;
            }

            const auto Widest = std::max_element( Displacements.begin(), Displacements.end(), []( Vec2_t vecA, Vec2_t vecB )
                                                  {
                                                      return std::abs( vecA.dblX ) < std::abs( vecB.dblX );
                                                  } );

            const Vec2_t vecReference{ Widest->dblX / vecExtent.dblX, Widest->dblY / vecExtent.dblY };

            return std::any_of( Displacements.begin(), Displacements.end(), [&]( Vec2_t vecUV )
                                {
                                    const double dblLeft = vecReference.dblX * ( vecUV.dblY / vecExtent.dblY );
                                    const double dblRight = vecReference.dblY * ( vecUV.dblX / vecExtent.dblX );

                                    return std::abs( dblLeft - dblRight ) > ROUNDOFF * ( std::abs( dblLeft ) + std::abs( dblRight ) );
                                } );
        }

        bool OrderWinding( BrushFace_t &Face, std::span<const Vec3> Vertices )
        {
            if ( Face.Winding.size() < 3 )
            {
                return false;
            }

            const Vec3 vecOrigin = Vertices[Face.Winding.front()];
            const Vec3 vecCenterOffset = AverageOffset( Vertices, Face.Winding );
            const Vec3 vecNormal = Face.Plane.vecNormal;
            const Vec3 vecU = Cross( vecNormal, std::abs( vecNormal.dblX ) < 0.8 ? Vec3{ 1, 0, 0 } : Vec3{ 0, 1, 0 } );
            const Vec3 vecV = Cross( vecNormal, vecU );
            std::vector<std::pair<double, std::size_t>> Angles;

            for ( const auto iIndex : Face.Winding )
            {
                const Vec3 vecRadial = ( Vertices[iIndex] - vecOrigin ) - vecCenterOffset;
                const double dblAngle = std::atan2( Dot( vecRadial, vecV ), Dot( vecRadial, vecU ) );

                if ( !std::isfinite( dblAngle ) )
                {
                    return false;
                }

                Angles.emplace_back( dblAngle, iIndex );
            }

            std::sort( Angles.begin(), Angles.end() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Angles.size(); ++iLoopIndex )
            {
                Face.Winding[iLoopIndex] = Angles[iLoopIndex].second;
            }

            auto &Winding = Face.Winding;
            std::rotate( Winding.begin(), std::min_element( Winding.begin(), Winding.end() ), Winding.end() );

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Winding.size(); ++iLoopIndex )
            {
                const Vec3 vecA = Vertices[Winding[iLoopIndex]];
                const Vec3 vecB = Vertices[Winding[( iLoopIndex + 1 ) % Winding.size()]];
                const Vec3 vecC = Vertices[Winding[( iLoopIndex + 2 ) % Winding.size()]];
                const double dblTurn = Dot( Cross( vecB - vecA, vecC - vecB ), vecNormal );

                if ( !( dblTurn > 0 ) || !std::isfinite( dblTurn ) )
                {
                    return false;
                }
            }

            return RepresentableProjection( Face.Texture, Face.Plane.vecNormal, Face.Winding, Vertices );
        }

        bool ClosedSurface( const std::vector<BrushFace_t> &Faces, std::size_t nVertexCount )
        {
            using Edge = std::pair<std::size_t, std::size_t>;
            std::map<Edge, std::array<unsigned, 2>> Counts;

            for ( const auto &Face : Faces )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iFrom = Face.Winding[iLoopIndex];
                    const auto iTo = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];
                    auto &nCount = Counts[std::minmax( iFrom, iTo )][iFrom < iTo ? 0 : 1];

                    if ( ++nCount != 1 )
                    {
                        return false;
                    }
                }
            }

            return Counts.size() + 2 == nVertexCount + Faces.size() && std::all_of( Counts.begin(), Counts.end(), []( const auto &EdgeValue )
                                                                                    {
                                                                                        return EdgeValue.second[0] == 1 && EdgeValue.second[1] == 1;
                                                                                    } );
        }

        Bounds_t MeasureBounds( const std::vector<Vec3> &Vertices )
        {
            Bounds_t Bounds{ Vertices.front(), Vertices.front() };

            for ( const auto vecP : Vertices )
                Bounds.Include( vecP );

            return Bounds;
        }

        double MeasureVolume( const std::vector<BrushFace_t> &Faces, const std::vector<Vec3> &Vertices )
        {
            const Vec3 vecOrigin = Vertices.front();
            double dblSixVolumes = 0;

            for ( const auto &Face : Faces )
            {
                const Vec3 vecA = Vertices[Face.Winding.front()] - vecOrigin;

                for ( std::size_t iLoopIndex = 2; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const Vec3 vecB = Vertices[Face.Winding[iLoopIndex - 1]] - vecOrigin;
                    const Vec3 vecC = Vertices[Face.Winding[iLoopIndex]] - vecOrigin;
                    dblSixVolumes += Dot( vecA, Cross( vecB, vecC ) );
                }
            }

            return dblSixVolumes / 6;
        }

        auto Coordinates( Vec3 vecP )
        {
            return std::tuple{ vecP.dblX, vecP.dblY, vecP.dblZ };
        }
    }

    Bounds_t Bounds_t::Between( Vec3 vecA, Vec3 vecB )
    {
        Bounds_t Bounds{ vecA, vecA };
        Bounds.Include( vecB );

        return Bounds;
    }

    void Bounds_t::Include( Vec3 vecPoint )
    {
        vecMins.dblX = std::min( vecMins.dblX, vecPoint.dblX );
        vecMins.dblY = std::min( vecMins.dblY, vecPoint.dblY );
        vecMins.dblZ = std::min( vecMins.dblZ, vecPoint.dblZ );

        vecMaxs.dblX = std::max( vecMaxs.dblX, vecPoint.dblX );
        vecMaxs.dblY = std::max( vecMaxs.dblY, vecPoint.dblY );
        vecMaxs.dblZ = std::max( vecMaxs.dblZ, vecPoint.dblZ );
    }

    void Bounds_t::Include( const Bounds_t &Other )
    {
        Include( Other.vecMins );
        Include( Other.vecMaxs );
    }

    Bounds_t TransformBounds( Bounds_t Bounds, const BrushTransform_t &Transform )
    {
        const auto vecStart = Transform.Apply( Bounds.vecMins );
        Bounds_t ResultValue{ vecStart, vecStart };

        for ( const double dblX : { Bounds.vecMins.dblX, Bounds.vecMaxs.dblX } )
            for ( const double dblY : { Bounds.vecMins.dblY, Bounds.vecMaxs.dblY } )
                for ( const double dblZ : { Bounds.vecMins.dblZ, Bounds.vecMaxs.dblZ } )
                    ResultValue.Include( Transform.Apply( { dblX, dblY, dblZ } ) );

        return ResultValue;
    }

    BrushTransform_t InverseOrthonormalFrame( const BrushTransform_t &Frame )
    {
        const auto &X = Frame.vecXAxis;
        const auto &Y = Frame.vecYAxis;
        const auto &Z = Frame.vecZAxis;
        const Vec3 vecOffset{ -Dot( Frame.vecOffset, X ), -Dot( Frame.vecOffset, Y ), -Dot( Frame.vecOffset, Z ) };

        return { { X.dblX, Y.dblX, Z.dblX }, { X.dblY, Y.dblY, Z.dblY }, { X.dblZ, Y.dblZ, Z.dblZ }, vecOffset };
    }

    Vec3 BrushTransform_t::Apply( Vec3 vecPoint ) const
    {
        return LinearPart( *this, vecPoint ) + vecOffset;
    }

    BrushTransform_t BrushTransform_t::Around( Vec3 vecPivot ) const
    {
        auto ResultValue = *this;
        ResultValue.vecOffset = vecOffset + ( vecPivot - LinearPart( *this, vecPivot ) );

        return ResultValue;
    }

    BrushTransform_t BrushTransform_t::Then( const BrushTransform_t &Next ) const
    {
        return { LinearPart( Next, vecXAxis ), LinearPart( Next, vecYAxis ), LinearPart( Next, vecZAxis ), Next.Apply( vecOffset ) };
    }

    BrushTransform_t BrushTransform_t::Translation( Vec3 vecDelta )
    {
        BrushTransform_t ResultValue;
        ResultValue.vecOffset = vecDelta;

        return ResultValue;
    }

    BrushTransform_t BrushTransform_t::Scaling( Vec3 vecFactors, Vec3 vecPivot )
    {
        return BrushTransform_t{ { vecFactors.dblX, 0, 0 }, { 0, vecFactors.dblY, 0 }, { 0, 0, vecFactors.dblZ }, {} }.Around( vecPivot );
    }

    BrushTransform_t BrushTransform_t::Rotation( Vec3 angDegrees, Vec3 vecPivot )
    {
        const auto [dblCx, dblSx] = CosineSine( angDegrees.dblX );
        const auto [dblCy, dblSy] = CosineSine( angDegrees.dblY );
        const auto [dblCz, dblSz] = CosineSine( angDegrees.dblZ );
        const BrushTransform_t X{ { 1, 0, 0 }, { 0, dblCx, dblSx }, { 0, -dblSx, dblCx }, {} };
        const BrushTransform_t Y{ { dblCy, 0, -dblSy }, { 0, 1, 0 }, { dblSy, 0, dblCy }, {} };
        const BrushTransform_t Z{ { dblCz, dblSz, 0 }, { -dblSz, dblCz, 0 }, { 0, 0, 1 }, {} };

        return X.Then( Y ).Then( Z ).Around( vecPivot );
    }

    TextureProjection_t TextureProjection_t::ForNormal( Vec3 vecNormal )
    {
        TextureProjection_t ProjectionValue;

        if ( std::abs( vecNormal.dblZ ) >= std::max( std::abs( vecNormal.dblX ), std::abs( vecNormal.dblY ) ) )
        {
            return ProjectionValue;
        }

        ProjectionValue.vecVAxis = { 0, 0, -1 };

        if ( std::abs( vecNormal.dblX ) >= std::abs( vecNormal.dblY ) )
        {
            ProjectionValue.vecUAxis = { 0, 1, 0 };
        }

        return ProjectionValue;
    }

    bool TextureProjection_t::SurfaceDirections( Vec3 vecNormal, Vec3 &vecU, Vec3 &vecV ) const
    {
        if ( !ValidForNormal( vecNormal ) )
            return false;

        // Peter: Follow increasing U at constant V and vice versa, including skewed projections.
        vecU = Cross( vecVAxis, vecNormal );
        vecV = Cross( vecNormal, vecUAxis );
        const bool bReversed = Dot( vecU, vecUAxis ) < 0;
        vecU = vecU * ( ( bReversed != ( vecScale.dblX < 0 ) ? -1.0 : 1.0 ) / std::sqrt( Dot( vecU, vecU ) ) );
        vecV = vecV * ( ( bReversed != ( vecScale.dblY < 0 ) ? -1.0 : 1.0 ) / std::sqrt( Dot( vecV, vecV ) ) );

        return IsFinite( vecU ) && IsFinite( vecV );
    }

    Vec2_t TextureProjection_t::Texels( Vec3 vecPosition ) const
    {
        return { Dot( vecUAxis, vecPosition ) / vecScale.dblX + vecOffset.dblX, Dot( vecVAxis, vecPosition ) / vecScale.dblY + vecOffset.dblY };
    }

    std::optional<Vec3> TextureProjection_t::ProjectionNormal() const
    {
        const auto U = Normalized( { vecUAxis, 0 } );
        const auto V = Normalized( { vecVAxis, 0 } );

        if ( !U || !V || !std::isfinite( vecOffset.dblX ) || !std::isfinite( vecOffset.dblY ) ||
             !std::isfinite( vecScale.dblX ) || !std::isfinite( vecScale.dblY ) || !std::isfinite( dblRotation ) ||
             vecScale.dblX == 0 || vecScale.dblY == 0 || !ValidTextureName( strName ) )
            return {};

        const auto Normal = Normalized( { Cross( U->vecNormal, V->vecNormal ), 0 } );

        if ( !Normal )
            return {};

        return Normal->vecNormal;
    }

    bool TextureProjection_t::ValidForNormal( Vec3 vecNormal ) const
    {
        const auto AreaNormal = ProjectionNormal();
        const double dblNormalScale = MaxComponent( vecNormal );

        if ( !AreaNormal || !IsFinite( vecNormal ) || dblNormalScale == 0 )
            return false;

        if ( dblNormalScale > 1 || dblNormalScale < 0.5 )
        {
            vecNormal = Divided( vecNormal, dblNormalScale );
        }

        return std::abs( Dot( vecNormal, *AreaNormal ) ) > ROUNDOFF * DotMagnitude( vecNormal, *AreaNormal );
    }

    std::optional<Plane_t> Plane_t::Unit() const
    {
        return Normalized( *this );
    }

    std::optional<CBrush> CBrush::FromBox( Vec3 vecMins, Vec3 vecMaxs )
    {
        if ( !IsFinite( vecMins ) || !IsFinite( vecMaxs ) || vecMins.dblX >= vecMaxs.dblX || vecMins.dblY >= vecMaxs.dblY || vecMins.dblZ >= vecMaxs.dblZ )
        {
            return std::nullopt;
        }

        const std::array<Plane_t, 6> Planes{ { { { -1, 0, 0 }, -vecMins.dblX }, { { 1, 0, 0 }, vecMaxs.dblX }, { { 0, -1, 0 }, -vecMins.dblY }, { { 0, 1, 0 }, vecMaxs.dblY }, { { 0, 0, -1 }, -vecMins.dblZ }, { { 0, 0, 1 }, vecMaxs.dblZ } } };

        return FromPlanes( Planes );
    }

    std::optional<CBrush> CBrush::FromPlanes( std::span<const Plane_t> Planes )
    {
        if ( Planes.size() < 4 || Planes.size() > MAX_FACES )
        {
            return std::nullopt;
        }

        std::vector<FacePlane_t> Definitions;
        Definitions.reserve( Planes.size() );

        for ( const auto &Plane : Planes )
        {
            Definitions.push_back( { Plane, TextureProjection_t::ForNormal( Plane.vecNormal ) } );
        }

        return FromPlanes( Definitions );
    }

    std::optional<CBrush> CBrush::FromPlanes( std::span<const FacePlane_t> Planes )
    {
        return BuildFromPlanes( Planes, nullptr );
    }

    std::optional<CBrush> CBrush::FromHalfSpaces( std::span<const FacePlane_t> Planes, HalfSpaceIntersection_t &ResultValue )
    {
        ResultValue = {};

        return BuildFromPlanes( Planes, &ResultValue );
    }

    std::optional<CBrush> CBrush::BuildFromPlanes( std::span<const FacePlane_t> Planes, HalfSpaceIntersection_t *pResult )
    {
        if ( Planes.size() < 4 || Planes.size() > ( pResult ? MAX_HALF_SPACES : MAX_FACES ) )
        {
            return std::nullopt;
        }

        CBrush Brush;
        std::vector<std::size_t> FaceOrder;
        std::vector<std::size_t> SourceIndices;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Planes.size(); ++iLoopIndex )
        {
            const auto &Definition = Planes[iLoopIndex];
            const auto Plane = Normalized( Definition.Plane );

            if ( !Plane || !Definition.Texture.ProjectionNormal() )
            {
                return std::nullopt;
            }

            if ( pResult && std::ranges::any_of( Brush.m_Faces, [&]( const BrushFace_t &Face )
                                                 {
                                                     return Face.Plane == *Plane;
                                                 } ) )
            {
                pResult->Redundant.push_back( iLoopIndex );

                continue;
            }

            if ( pResult )
                SourceIndices.push_back( iLoopIndex );

            FaceOrder.push_back( Brush.m_Faces.size() );
            Brush.m_Faces.push_back( { *Plane, Definition.Texture, {} } );
        }

        std::sort( FaceOrder.begin(), FaceOrder.end(), [&]( std::size_t iLoopIndex, std::size_t iInnerIndex )
                   {
                       const auto &A = Brush.m_Faces[iLoopIndex].Plane;
                       const auto &B = Brush.m_Faces[iInnerIndex].Plane;

                       return std::pair{ Coordinates( A.vecNormal ), A.dblDistance } < std::pair{ Coordinates( B.vecNormal ), B.dblDistance };
                   } );

        std::vector<Plane_t> Ordered;

        for ( const auto iIndex : FaceOrder )
        {
            Ordered.push_back( ScaledForConstruction( Planes[pResult ? SourceIndices[iIndex] : iIndex].Plane, Brush.m_Faces[iIndex].Plane ) );
        }

        const auto Origin = ReferencePoint( Ordered );

        if ( !Origin )
        {
            return std::nullopt;
        }

        std::vector<LocalPlane_t> Local;

        for ( auto Plane : Ordered )
        {
            const Vec3 vecNormal = Plane.vecNormal;
            const bool bAxial = ( vecNormal.dblX != 0 ) + ( vecNormal.dblY != 0 ) + ( vecNormal.dblZ != 0 ) == 1;
            const double dblUncertainty = bAxial ? 0 : 4 * std::numeric_limits<double>::epsilon() * ( std::abs( Plane.dblDistance ) + DotMagnitude( vecNormal, *Origin ) );
            Plane.dblDistance = -Residual( Plane, *Origin );

            if ( !std::isfinite( Plane.dblDistance ) || !std::isfinite( dblUncertainty ) )
            {
                return std::nullopt;
            }

            Local.push_back( { Plane, dblUncertainty } );
        }

        CornerMap Corners;

        for ( std::size_t iFirst = 0; iFirst < Local.size(); ++iFirst )
        {
            for ( std::size_t iSecond = iFirst + 1; iSecond < Local.size(); ++iSecond )
            {
                if ( !ClipPlanePair( Corners, Local, iFirst, iSecond ) )
                {
                    return std::nullopt;
                }
            }
        }

        if ( Corners.size() < 4 || Corners.size() > 2 * Planes.size() - 4 )
        {
            if ( pResult && Corners.size() < 4 )
                pResult->bBoundedWithoutVolume = BoundedDirections( Local );

            return std::nullopt;
        }

        std::vector<std::pair<Vec3, const Incidence *>> Positions;

        for ( const auto &[IncidenceValue, vecLocalPoint] : Corners )
        {
            Vec3 vecPosition = vecLocalPoint + *Origin;

            for ( const auto iLoopIndex : IncidenceValue )
            {
                const Plane_t &Plane = Brush.m_Faces[FaceOrder[iLoopIndex]].Plane;

                if ( Plane.vecNormal.dblY == 0 && Plane.vecNormal.dblZ == 0 )
                {
                    vecPosition.dblX = Plane.dblDistance / Plane.vecNormal.dblX;
                }
                else if ( Plane.vecNormal.dblX == 0 && Plane.vecNormal.dblZ == 0 )
                {
                    vecPosition.dblY = Plane.dblDistance / Plane.vecNormal.dblY;
                }
                else if ( Plane.vecNormal.dblX == 0 && Plane.vecNormal.dblY == 0 )
                {
                    vecPosition.dblZ = Plane.dblDistance / Plane.vecNormal.dblZ;
                }
            }

            if ( !IsFinite( vecPosition ) )
            {
                return std::nullopt;
            }

            Positions.emplace_back( vecPosition, &IncidenceValue );
        }

        std::sort( Positions.begin(), Positions.end(), []( const auto &A, const auto &B )
                   {
                       return Coordinates( A.first ) < Coordinates( B.first );
                   } );

        for ( const auto &[vecPosition, pIncidence] : Positions )
        {
            if ( !Brush.m_Vertices.empty() && Brush.m_Vertices.back() == vecPosition )
            {
                return std::nullopt;
            }

            for ( const auto iIndex : *pIncidence )
            {
                Brush.m_Faces[FaceOrder[iIndex]].Winding.push_back( Brush.m_Vertices.size() );
            }

            Brush.m_Vertices.push_back( vecPosition );
        }

        if ( pResult )
        {
            for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.m_Faces.size(); ++iLoopIndex )
            {
                if ( Brush.m_Faces[iLoopIndex].Winding.size() < 3 )
                    pResult->Redundant.push_back( SourceIndices[iLoopIndex] );
            }

            std::erase_if( Brush.m_Faces, []( const BrushFace_t &Face )
                           {
                               return Face.Winding.size() < 3;
                           } );

            if ( Brush.m_Faces.size() > MAX_FACES || pResult->Redundant.size() > MAX_REDUNDANT_PLANES )
                return {};

            std::ranges::sort( pResult->Redundant );
        }

        for ( auto &Face : Brush.m_Faces )
        {
            if ( !OrderWinding( Face, Brush.m_Vertices ) )
            {
                return std::nullopt;
            }
        }

        if ( !ClosedSurface( Brush.m_Faces, Brush.m_Vertices.size() ) )
        {
            return std::nullopt;
        }

        Brush.m_Bounds = MeasureBounds( Brush.m_Vertices );
        Brush.m_dblVolume = MeasureVolume( Brush.m_Faces, Brush.m_Vertices );

        if ( !std::isfinite( Brush.m_dblVolume ) || !( Brush.m_dblVolume > 0 ) )
        {
            if ( pResult && Brush.m_dblVolume == 0 )
                pResult->bBoundedWithoutVolume = BoundedDirections( Local );

            return std::nullopt;
        }

        return Brush;
    }

    std::optional<CBrush> CBrush::Translated( Vec3 vecDelta ) const
    {
        return Transformed( BrushTransform_t::Translation( vecDelta ) );
    }

    std::optional<CBrush> CBrush::FromHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces )
    {
        return BuildHull( Vertices, Faces, false );
    }

    std::optional<CBrush> CBrush::FromStoredHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces )
    {
        return BuildHull( Vertices, Faces, true );
    }

    std::optional<CBrush> CBrush::BuildHull( std::span<const Vec3> Vertices, std::span<const BrushFace_t> Faces,
                                             bool bStoredPlanes )
    {
        if ( Faces.size() < 4 || Faces.size() > MAX_FACES || Vertices.size() < 4 || Vertices.size() > 2 * Faces.size() - 4 || !std::ranges::all_of( Vertices, IsFinite ) )
        {
            return {};
        }

        std::vector<std::pair<Vec3, std::size_t>> Ordered;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Vertices.size(); ++iLoopIndex )
        {
            Ordered.emplace_back( Vertices[iLoopIndex], iLoopIndex );
        }

        std::ranges::sort( Ordered, {}, []( const auto &Entry )
                           {
                               return Coordinates( Entry.first );
                           } );

        std::vector<std::size_t> Remap( Vertices.size() );
        std::vector<bool> Used( Vertices.size() );
        CBrush Brush;

        for ( const auto &[vecVertex, iSource] : Ordered )
        {
            if ( !Brush.m_Vertices.empty() && Brush.m_Vertices.back() == vecVertex )
            {
                return {};
            }

            Remap[iSource] = Brush.m_Vertices.size();
            Brush.m_Vertices.push_back( vecVertex );
        }

        Brush.m_Bounds = MeasureBounds( Brush.m_Vertices );
        const auto dblExtent = MaxComponent( Brush.m_Bounds.vecMaxs - Brush.m_Bounds.vecMins );

        if ( !std::isfinite( dblExtent ) )
        {
            return {};
        }

        Brush.m_Faces.reserve( Faces.size() );

        for ( const auto &Face : Faces )
        {
            std::optional<Plane_t> Plane;

            if ( bStoredPlanes )
            {
                const auto dblLengthSquared = Dot( Face.Plane.vecNormal, Face.Plane.vecNormal );

                if ( std::abs( dblLengthSquared - 1 ) <= ROUNDOFF && std::isfinite( Face.Plane.dblDistance ) )
                    Plane = Face.Plane;
            }
            else
            {
                Plane = Normalized( Face.Plane );
            }

            if ( !Plane || !Face.Texture.ProjectionNormal() || Face.Winding.size() < 3 || Face.Winding.size() > Vertices.size() )
            {
                return {};
            }

            const auto fnOnPlane = [&]( Vec3 vecPoint, bool bIncident )
            {
                const auto dblTolerance = ResidualTolerance( *Plane, vecPoint ) + ROUNDOFF * dblExtent;
                const auto dblError = Residual( *Plane, vecPoint );

                return std::isfinite( dblTolerance ) && std::isfinite( dblError ) && ( bIncident ? std::abs( dblError ) : dblError ) <= dblTolerance;
            };

            if ( std::ranges::any_of( Brush.m_Vertices, [&]( Vec3 vecVertex )
                                      {
                                          return !fnOnPlane( vecVertex, false );
                                      } ) )
            {
                return {};
            }

            const auto Support = std::ranges::find_if( Brush.m_Faces, [&]( const BrushFace_t &SideValue )
                                                       {
                                                           return Dot( SideValue.Plane.vecNormal, Plane->vecNormal ) > 0 && MaxComponent( Cross( SideValue.Plane.vecNormal, Plane->vecNormal ) ) <= ROUNDOFF &&
                                                                  std::abs( SideValue.Plane.dblDistance - Plane->dblDistance ) <= ROUNDOFF * std::max( { std::abs( Plane->dblDistance ), dblExtent, 1.0 } );
                                                       } );

            if ( Support != Brush.m_Faces.end() )
            {
                Plane = Support->Plane;
                Brush.m_bSubdividedFaces = true;
            }

            auto &Copy = Brush.m_Faces.emplace_back( BrushFace_t{ *Plane, Face.Texture, {} } );

            for ( const auto iIndex : Face.Winding )
            {
                if ( iIndex >= Vertices.size() || !fnOnPlane( Vertices[iIndex], true ) )
                {
                    return {};
                }

                Used[iIndex] = true;
                Copy.Winding.push_back( Remap[iIndex] );
            }

            if ( !OrderWinding( Copy, Brush.m_Vertices ) )
            {
                return {};
            }
        }

        if ( !std::ranges::all_of( Used, []( bool bReferenced )
                                   {
                                       return bReferenced;
                                   } ) ||
             !ClosedSurface( Brush.m_Faces, Brush.m_Vertices.size() ) )
        {
            return {};
        }

        Brush.m_dblVolume = MeasureVolume( Brush.m_Faces, Brush.m_Vertices );

        if ( !std::isfinite( Brush.m_dblVolume ) || !( Brush.m_dblVolume > 0 ) )
        {
            return {};
        }

        return Brush;
    }

    std::optional<CBrush> CBrush::WithTextureName( const std::string &strName ) const
    {
        if ( m_Faces.empty() || !ValidTextureName( strName ) )
        {
            return {};
        }

        CBrush Brush = *this;

        for ( auto &Face : Brush.m_Faces )
        {
            Face.Texture.strName = strName;
        }

        return Brush;
    }

    std::optional<CBrush> CBrush::WithFaceTextures( std::span<const FaceTextureChange_t> Changes ) const
    {
        if ( Changes.empty() || Changes.size() > m_Faces.size() )
        {
            return {};
        }

        std::bitset<MAX_FACES> Changed;

        for ( const auto &Change : Changes )
        {
            if ( Change.iIndex >= m_Faces.size() || Changed.test( Change.iIndex ) )
            {
                return {};
            }

            const auto &Face = m_Faces[Change.iIndex];

            if ( !Change.ProjectionValue.ProjectionNormal() || !RepresentableProjection( Change.ProjectionValue, Face.Plane.vecNormal, Face.Winding, m_Vertices ) )
            {
                return {};
            }

            Changed.set( Change.iIndex );
        }

        CBrush Brush = *this;

        for ( const auto &Change : Changes )
        {
            Brush.m_Faces[Change.iIndex].Texture = Change.ProjectionValue;
        }

        return Brush;
    }

    std::optional<CBrush> CBrush::Transformed( const BrushTransform_t &Transform, bool bTextureLock, bool bAdjustTextureScale ) const
    {
        if ( m_Faces.empty() || !IsFinite( Transform.vecOffset ) || !IsFinite( Transform.vecXAxis ) || !IsFinite( Transform.vecYAxis ) || !IsFinite( Transform.vecZAxis ) )
        {
            return std::nullopt;
        }

        if ( Transform == BrushTransform_t{} )
        {
            return *this;
        }

        const bool bTranslation = Transform == BrushTransform_t::Translation( Transform.vecOffset );
        const auto Basis = TransformBasis( Transform, m_dblVolume );

        if ( !Basis )
        {
            return std::nullopt;
        }

        const Vec3 vecOrigin = m_Vertices.front();
        const Vec3 vecMovedOrigin = Transform.Apply( vecOrigin );
        const Vec3 vecExtent = m_Bounds.vecMaxs - m_Bounds.vecMins;
        const Vec3 vecNewExtent{ DotMagnitude( { Transform.vecXAxis.dblX, Transform.vecYAxis.dblX, Transform.vecZAxis.dblX }, vecExtent ),
                                 DotMagnitude( { Transform.vecXAxis.dblY, Transform.vecYAxis.dblY, Transform.vecZAxis.dblY }, vecExtent ),
                                 DotMagnitude( { Transform.vecXAxis.dblZ, Transform.vecYAxis.dblZ, Transform.vecZAxis.dblZ }, vecExtent ) };
        const Vec3 vecTolerance = vecNewExtent * RIGID_TOLERANCE;
        auto fnFits = [&]( Vec3 vecError )
        {
            return std::abs( vecError.dblX ) <= vecTolerance.dblX && std::abs( vecError.dblY ) <= vecTolerance.dblY && std::abs( vecError.dblZ ) <= vecTolerance.dblZ;
        };

        if ( !IsFinite( vecTolerance ) || !fnFits( ( vecMovedOrigin - LinearPart( Transform, vecOrigin ) ) - Transform.vecOffset ) )
        {
            return std::nullopt;
        }

        std::vector<std::pair<Vec3, std::size_t>> Positions;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < m_Vertices.size(); ++iLoopIndex )
        {
            const Vec3 vecMoved = Transform.Apply( m_Vertices[iLoopIndex] );

            if ( !IsFinite( vecMoved ) || !fnFits( ( vecMoved - vecMovedOrigin ) - LinearPart( Transform, m_Vertices[iLoopIndex] - vecOrigin ) ) )
            {
                return std::nullopt;
            }

            Positions.emplace_back( vecMoved, iLoopIndex );
        }

        std::sort( Positions.begin(), Positions.end(), []( const auto &A, const auto &B )
                   {
                       return Coordinates( A.first ) < Coordinates( B.first );
                   } );

        CBrush Moved;
        std::vector<std::size_t> NewIndex( m_Vertices.size() );

        for ( const auto &[vecPosition, iOldIndex] : Positions )
        {
            if ( !Moved.m_Vertices.empty() && Moved.m_Vertices.back() == vecPosition )
            {
                return std::nullopt;
            }

            NewIndex[iOldIndex] = Moved.m_Vertices.size();
            Moved.m_Vertices.push_back( vecPosition );
        }

        Moved.m_Faces = m_Faces;
        Moved.m_bSubdividedFaces = m_bSubdividedFaces;

        for ( std::size_t iFaceIndex = 0; iFaceIndex < Moved.m_Faces.size(); ++iFaceIndex )
        {
            auto &Face = Moved.m_Faces[iFaceIndex];
            const Plane_t OriginalPlane = Face.Plane;
            double dblNormalLength = 1;

            if ( !bTranslation )
            {
                const Vec3 vecDualNormal = LinearPart( Basis->Dual, Face.Plane.vecNormal );
                const auto Plane = Normalized( { vecDualNormal, Face.Plane.dblDistance } );

                if ( !Plane )
                {
                    return {};
                }

                Face.Plane = *Plane;
                dblNormalLength = std::hypot( vecDualNormal.dblX, vecDualNormal.dblY, vecDualNormal.dblZ );
            }

            Face.Plane.dblDistance += Dot( Face.Plane.vecNormal, Transform.vecOffset );

            if ( !std::isfinite( Face.Plane.dblDistance ) )
            {
                return std::nullopt;
            }

            auto &Texture = Face.Texture;

            if ( ( bTextureLock || !bTranslation ) && !TransformProjection( Texture, Face.Plane.vecNormal, Basis->Dual, Transform.vecOffset, bTextureLock ) )
            {
                return {};
            }

            const double dblPlaneTolerance = DotMagnitude( Face.Plane.vecNormal, vecTolerance );
            const auto &OriginalTexture = m_Faces[iFaceIndex].Texture;

            if ( bTextureLock && bAdjustTextureScale )
            {
                const auto fnPreserveLength = []( Vec3 vecBefore, Vec3 &vecAxis, double &dblScale )
                {
                    const double dblFactor = std::hypot( vecBefore.dblX, vecBefore.dblY, vecBefore.dblZ ) / std::hypot( vecAxis.dblX, vecAxis.dblY, vecAxis.dblZ );
                    vecAxis = vecAxis * dblFactor;
                    dblScale *= dblFactor;
                };

                fnPreserveLength( OriginalTexture.vecUAxis, Texture.vecUAxis, Texture.vecScale.dblX );
                fnPreserveLength( OriginalTexture.vecVAxis, Texture.vecVAxis, Texture.vecScale.dblY );

                if ( !Texture.ProjectionNormal() )
                    return {};
            }

            const Vec2_t vecFirstTexel = OriginalTexture.Texels( m_Vertices[Face.Winding.front()] );
            Vec2_t vecTexelExtent{};
            Vec2_t vecTexelError{};

            for ( auto &iIndex : Face.Winding )
            {
                const double dblBefore = Residual( OriginalPlane, m_Vertices[iIndex] );
                const Vec3 vecNewPosition = Moved.m_Vertices[NewIndex[iIndex]];
                const double dblAfter = Residual( Face.Plane, vecNewPosition );

                if ( !std::isfinite( dblAfter ) || std::abs( dblAfter - dblBefore / dblNormalLength ) > dblPlaneTolerance )
                {
                    return std::nullopt;
                }

                if ( bTextureLock )
                {
                    const Vec2_t vecBeforeTexel = OriginalTexture.Texels( m_Vertices[iIndex] );
                    const Vec2_t vecAfterTexel = Texture.Texels( vecNewPosition );
                    vecTexelExtent.dblX = std::max( vecTexelExtent.dblX, std::abs( vecBeforeTexel.dblX - vecFirstTexel.dblX ) );
                    vecTexelExtent.dblY = std::max( vecTexelExtent.dblY, std::abs( vecBeforeTexel.dblY - vecFirstTexel.dblY ) );
                    vecTexelError.dblX = std::max( vecTexelError.dblX, std::abs( vecAfterTexel.dblX - vecBeforeTexel.dblX ) );
                    vecTexelError.dblY = std::max( vecTexelError.dblY, std::abs( vecAfterTexel.dblY - vecBeforeTexel.dblY ) );
                }

                iIndex = NewIndex[iIndex];
            }

            if ( vecTexelError.dblX > vecTexelExtent.dblX * RIGID_TOLERANCE || vecTexelError.dblY > vecTexelExtent.dblY * RIGID_TOLERANCE || !OrderWinding( Face, Moved.m_Vertices ) )
            {
                return std::nullopt;
            }

            if ( !bTranslation && std::any_of( Moved.m_Vertices.begin(), Moved.m_Vertices.end(), [&]( Vec3 vecPoint )
                                               {
                                                   const double dblDistance = Residual( Face.Plane, vecPoint );

                                                   return !std::isfinite( dblDistance ) || dblDistance > dblPlaneTolerance;
                                               } ) )
            {
                return {};
            }
        }

        if ( !bTranslation && !ClosedSurface( Moved.m_Faces, Moved.m_Vertices.size() ) )
        {
            return {};
        }

        Moved.m_Bounds = MeasureBounds( Moved.m_Vertices );
        Moved.m_dblVolume = MeasureVolume( Moved.m_Faces, Moved.m_Vertices );

        if ( !std::isfinite( Moved.m_dblVolume ) || !( Moved.m_dblVolume > 0 ) || std::abs( Moved.m_dblVolume - Basis->dblVolume ) > RIGID_TOLERANCE * Basis->dblVolume )
        {
            return std::nullopt;
        }

        return Moved;
    }

    CBrush &CBrush::operator=( const CBrush &Other )
    {
        if ( this != &Other )
        {
            *this = CBrush( Other );
        }

        return *this;
    }
}
