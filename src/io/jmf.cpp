#include "map_import.h"
#include "source_plane.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <set>

namespace claw
{

namespace
{

double Distance( Vec3 vecA, Vec3 vecB )
{
    const auto vecDelta = vecA - vecB;

    return std::sqrt( Dot( vecDelta, vecDelta ) );
}

Vec3 FloatPoint( Vec3 vecPoint )
{
    return { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) };
}

// Peter: A real short edge must also appear on its neighbour. Only coalesce unmatched
// adjacent samples for the fit, then check every original sample at strict precision.
bool HasNeighbour( const std::vector<ImportFace_t> &Faces, const ImportFace_t &Owner, Vec3 vecA, Vec3 vecB )
{
    const double dblRadius = Distance( vecA, vecB ) * 0.5;

    for ( const auto &Face : Faces )
    {
        if ( &Owner == &Face )
            continue;

        bool bFirst = false;
        bool bSecond = false;

        for ( auto vecPoint : Face.Points )
        {
            bFirst |= Distance( vecPoint, vecA ) < dblRadius;
            bSecond |= Distance( vecPoint, vecB ) < dblRadius;
        }

        if ( bFirst && bSecond )
            return true;
    }

    return false;
}

bool JoinSplitCorners( const std::vector<ImportFace_t> &Faces, std::vector<ImportFace_t> &Joined )
{
    std::size_t nPoints = 0;

    for ( const auto &Face : Faces )
        nPoints += Face.Points.size();

    // Peter: Bound this retry to at most two samples per corner of a convex solid.
    if ( nPoints > 2 * ( 6 * Faces.size() - 12 ) )
        return false;

    bool bJoined = false;
    Joined = Faces;

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        auto &Loop = Joined[i].Points;
        const auto &Points = Faces[i].Points;
        Loop.clear();

        for ( std::size_t j = 0; j < Points.size(); ++j )
        {
            const auto vecA = Points[( j + Points.size() - 1 ) % Points.size()];
            const auto vecB = Points[j];

            if ( vecA == vecB )
                return false;

            if ( Distance( vecA, vecB ) <= 1.0 / 128 && !HasNeighbour( Faces, Faces[i], vecA, vecB ) )
                bJoined = true;
            else
                Loop.push_back( vecB );
        }

        if ( Loop.size() < 3 )
            return false;
    }

    return bJoined;
}

struct Joint_t
{
    Bounds_t Bounds;
    std::size_t nFaces{};
    double dblRadius{};

    Vec3 Center() const
    {
        return ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
    }
};

struct Boundary_t
{
    std::vector<Joint_t> Corners;
    std::vector<std::vector<std::size_t>> Loops;

    // Peter: The first fits use one tolerance for the entire brush. The last
    // resort compares each copy with its own local edge lengths and shared center.
    double dblLimit = 0.25;
    Vec3 vecCenter;
};

// Peter: Each incident face saves its own copy of a corner. Bound the cluster by the
// edges meeting there so a short edge elsewhere cannot split a distant corner.
bool ReadBoundary( const std::vector<ImportFace_t> &Faces, Boundary_t &Boundary, std::string &strReason )
{
    std::size_t nPoints = 0;

    for ( const auto &Face : Faces )
    {
        const auto &Points = Face.Points;
        nPoints += Points.size();

        for ( std::size_t i = 0; i < Points.size(); ++i )
            Boundary.dblLimit = std::min( Boundary.dblLimit, Distance( Points[i], Points[( i + 1 ) % Points.size()] ) / 8 );
    }

    // Peter: A closed convex polyhedron has at most 3F - 6 edges, each used twice.
    if ( nPoints > 6 * Faces.size() - 12 || !Boundary.dblLimit )
    {
        strReason = "Zero length edge or too many corners for a closed convex boundary.";

        return false;
    }

    // Peter: Start with the short edges. Otherwise the two broad faces of a
    // taper can join the ends of a narrow side before we see that side.
    struct Sample_t
    {
        std::size_t iFace;
        std::size_t iPoint;
        double dblRadius;
    };

    std::vector<Sample_t> Samples;
    Samples.reserve( nPoints );

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        const auto &Points = Faces[i].Points;
        Boundary.Loops.emplace_back( Points.size(), nPoints );

        for ( std::size_t j = 0; j < Points.size(); ++j )
        {
            const double dblBefore = Distance( Points[j], Points[( j + Points.size() - 1 ) % Points.size()] );
            const double dblAfter = Distance( Points[j], Points[( j + 1 ) % Points.size()] );
            Samples.push_back( { i, j, std::min( dblBefore, dblAfter ) * 0.25 } );
        }
    }

    std::ranges::stable_sort( Samples, {}, &Sample_t::dblRadius );

    for ( const auto &Sample : Samples )
    {
        const auto vecPoint = Faces[Sample.iFace].Points[Sample.iPoint];
        auto &Loop = Boundary.Loops[Sample.iFace];
        std::size_t iCorner = Boundary.Corners.size();
        double dblBest = std::numeric_limits<double>::infinity();

        for ( std::size_t i = 0; i < Boundary.Corners.size(); ++i )
        {
            const auto &Other = Boundary.Corners[i];
            const double dblDistance = Distance( Other.Center(), vecPoint );

            if ( dblDistance <= Other.dblRadius && dblDistance < dblBest )
            {
                iCorner = i;
                dblBest = dblDistance;
            }
        }

        if ( iCorner == Boundary.Corners.size() )
            Boundary.Corners.push_back( { { vecPoint, vecPoint }, 0, std::min( 1.0, Sample.dblRadius ) } );

        auto &Corner = Boundary.Corners[iCorner];
        Corner.Bounds.Include( vecPoint );

        if ( Distance( Corner.Bounds.vecMins, Corner.Bounds.vecMaxs ) > Corner.dblRadius ||
             std::ranges::find( Loop, iCorner ) != Loop.end() )
        {
            strReason = std::format( "Ambiguous or repeated corner on face {}.", Sample.iFace + 1 );

            return false;
        }

        ++Corner.nFaces;
        Loop[Sample.iPoint] = iCorner;
    }

    for ( const auto &Corner : Boundary.Corners )
        Boundary.vecCenter = Boundary.vecCenter + Corner.Center();

    Boundary.vecCenter = Boundary.vecCenter * ( 1.0 / Boundary.Corners.size() );

    for ( std::size_t i = 0; i < Faces.size(); ++i )
        for ( auto iCorner : Boundary.Loops[i] )
            if ( Boundary.Corners[iCorner].nFaces < 3 )
            {
                strReason = std::format( "Unshared corner on face {}.", i + 1 );

                return false;
            }

    return true;
}

// Peter: A warped quad cannot be represented by one Claw plane. Move its shared
// corners towards the plane through the loop's mean, using the whole area vector.
// Apply corrections together so adjacent faces keep the same edge endpoints.
bool FitSharedCorners( Boundary_t &Boundary, int nPasses, double dblMomentum )
{
    std::vector<Vec3> Corrections( Boundary.Corners.size() );

    for ( int iPass = 0; iPass < nPasses; ++iPass )
    {
        // Peter: On dense rings a correction takes many passes to reach the
        // opposite side. Carry a fraction of the last step into the next
        // one during the precision retry so these small moves accumulate.
        for ( auto &Correction : Corrections )
            Correction = Correction * dblMomentum;

        for ( const auto &Loop : Boundary.Loops )
        {
            if ( Loop.size() == 3 )
                continue;

            const auto vecOrigin = Boundary.Corners[Loop.front()].Center();
            Vec3 vecArea;
            Vec3 vecMean;

            for ( std::size_t j = 0; j < Loop.size(); ++j )
            {
                const auto vecA = Boundary.Corners[Loop[j]].Center() - vecOrigin;
                const auto vecB = Boundary.Corners[Loop[( j + 1 ) % Loop.size()]].Center() - vecOrigin;
                vecMean = vecMean + vecA;
                vecArea = vecArea + Cross( vecA, vecB );
            }

            const double dblAreaSquared = Dot( vecArea, vecArea );

            if ( !( dblAreaSquared > 0 ) || !std::isfinite( dblAreaSquared ) )
                return false;

            vecMean = vecMean * ( 1.0 / Loop.size() );

            for ( auto i : Loop )
            {
                const auto vecDelta = Boundary.Corners[i].Center() - vecOrigin - vecMean;
                Corrections[i] = Corrections[i] - vecArea * ( Dot( vecDelta, vecArea ) / dblAreaSquared );
            }
        }

        bool bChanged = false;

        for ( std::size_t i = 0; i < Boundary.Corners.size(); ++i )
        {
            auto &Corner = Boundary.Corners[i];
            const auto vecPoint = Corner.Center() + Corrections[i] * ( 2.0 / std::max<std::size_t>( 4, Corner.nFaces ) );

            if ( !IsFinite( vecPoint ) )
                return false;

            bChanged |= vecPoint != Corner.Center();
            Corner.Bounds = { vecPoint, vecPoint };
        }

        if ( !bChanged )
            break;
    }

    return true;
}

enum class Source
{
    Vertices,
    Shared,
    Aligned,
    Fitted,
    Stored,
    Mixed,
    Projected,
    Precise
};

// Peter: Anchor high-valence corners first. A tiny disagreement at a common tip can otherwise
// create extra edges that disappear when the winding is stored as float32.
std::array<Vec3, 3> SharedTriangle( const Boundary_t &Boundary, std::size_t iFace, Source Candidate )
{
    std::vector<Vec3> Points;
    std::size_t nTips = 0;

    for ( auto iCorner : Boundary.Loops[iFace] )
    {
        const auto &Corner = Boundary.Corners[iCorner];
        auto vecPoint = Candidate == Source::Precise ? Corner.Center() : FloatPoint( Corner.Center() );

        if ( Corner.nFaces > 3 )
        {
            // Peter: Several shared tips on one face may round in opposite directions.
            // Try a common binary grid one eighth of the strict boundary tolerance.
            if ( Candidate == Source::Aligned )
                for ( auto pAxis : { &vecPoint.dblX, &vecPoint.dblY, &vecPoint.dblZ } )
                    *pAxis = std::round( *pAxis * 1024 ) / 1024;

            Points.insert( Points.begin() + nTips, vecPoint );
            ++nTips;
        }
        else
            Points.push_back( vecPoint );
    }

    if ( nTips >= 3 )
        Points.resize( nTips );

    return FaceTriangle( Points, nTips == 2 );
}

// Peter: For a warped polygon use the whole loop's area vector and mean position.
// Project the anchors too, so MAP and RMF can reproduce the adopted plane.
std::array<Vec3, 3> FittedTriangle( const std::vector<Vec3> &Points, const Boundary_t &Boundary, std::size_t iFace )
{
    auto Triangle = SharedTriangle( Boundary, iFace, Source::Shared );
    Vec3 vecArea;
    Vec3 vecCenter;

    for ( std::size_t i = 0; i < Points.size(); ++i )
    {
        vecArea = vecArea + Cross( Points[i] - Points[0], Points[( i + 1 ) % Points.size()] - Points[0] );
        vecCenter = vecCenter + Points[i];
    }

    if ( vecArea == Vec3{} )
        return {};

    vecCenter = vecCenter * ( 1.0 / Points.size() );

    // Peter: Keep a common tip fixed when the plane pivots.
    for ( auto iCorner : Boundary.Loops[iFace] )
        if ( Boundary.Corners[iCorner].nFaces > 3 )
        {
            vecCenter = Triangle[0];

            break;
        }

    for ( auto &vecPoint : Triangle )
        vecPoint = FloatPoint( vecPoint + vecArea * ( Dot( vecCenter - vecPoint, vecArea ) / Dot( vecArea, vecArea ) ) );

    return Triangle;
}

struct Agreement_t
{
    double dblDistance{};
    double dblTexels{};
    std::size_t iFace{};

    std::size_t Sample( const CBrush &Brush, std::size_t i, Vec3 vecPoint )
    {
        const auto &Face = Brush.Faces()[i];
        const auto &Vertices = Brush.Vertices();
        const auto iVertex = *std::ranges::min_element( Face.Winding, {}, [&]( auto k )
                                                        {
                                                            return Distance( vecPoint, Vertices[k] );
                                                        } );
        const double dblShift = Distance( vecPoint, Vertices[iVertex] );

        if ( dblShift > dblDistance )
        {
            dblDistance = dblShift;
            iFace = i;
        }

        const auto Before = Face.Texture.Texels( vecPoint );
        const auto After = Face.Texture.Texels( Vertices[iVertex] );
        dblTexels = std::max( { dblTexels, std::abs( After.dblX - Before.dblX ), std::abs( After.dblY - Before.dblY ) } );

        return iVertex;
    }
};

// Peter: Match each source corner to exactly one vertex across all its incident faces.
// The cyclic winding check then proves edge adjacency in both directions.
bool Measure( const Boundary_t &Boundary, const std::vector<ImportFace_t> &Faces, const std::vector<ImportFace_t> &Original,
              const CBrush &Brush, Agreement_t &Agreement, std::string &strReason, bool bProjected )
{
    const auto &Vertices = Brush.Vertices();
    std::vector<std::size_t> Matches( Boundary.Corners.size(), Vertices.size() );
    std::vector<bool> Used( Vertices.size() );

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        const auto &Face = Brush.Faces()[i];
        const auto &Points = Faces[i].Points;
        const auto &Loop = Boundary.Loops[i];
        const auto Stored = Faces[i].Plane->Unit();

        if ( Points.size() != Face.Winding.size() )
        {
            strReason = std::format( "Face {} has {} corners, rebuilt with {}.", i + 1, Points.size(), Face.Winding.size() );

            return false;
        }

        double dblTurn = 0;

        for ( std::size_t j = 0; j < Points.size(); ++j )
        {
            const auto vecA = Points[( j + Points.size() - 1 ) % Points.size()];
            const auto vecB = Points[( j + 1 ) % Points.size()];
            const auto dblNext = Dot( Cross( Points[j] - vecA, vecB - Points[j] ), Face.Plane.vecNormal );

            if ( !dblNext || dblTurn * dblNext < 0 )
            {
                strReason = std::format( "Nonconvex or degenerate turn on face {} corner {}.", i + 1, j + 1 );

                return false;
            }

            dblTurn = dblNext;

            const auto vecPoint = Points[j];
            const auto iCorner = Loop[j];
            const auto iVertex = Agreement.Sample( Brush, i, vecPoint );
            auto &iMatch = Matches[iCorner];

            const auto &Corner = Boundary.Corners[iCorner];
            const double dblDistance = Distance( vecPoint, Vertices[iVertex] );
            const double dblLimit = bProjected ? Corner.dblRadius * 0.5 : Boundary.dblLimit;

            if ( dblDistance > dblLimit )
            {
                strReason = std::format( "Face {} corner {} differs by {:.6f} units (limit {:.6f}).", i + 1, j + 1, dblDistance, dblLimit );

                return false;
            }

            if ( bProjected && Distance( Vertices[iVertex], Corner.Center() ) > 0.25 )
            {
                strReason = std::format( "Face {} corner {} would move more than a quarter unit from its shared center.", i + 1, j + 1 );

                return false;
            }

            const bool bNew = iMatch == Vertices.size();

            if ( ( bNew && Used[iVertex] ) || ( !bNew && iMatch != iVertex ) )
            {
                strReason = std::format( "Face {} corner {} changes edge adjacency.", i + 1, j + 1 );

                return false;
            }

            iMatch = iVertex;
            Used[iVertex] = true;

            const double dblResidual = std::abs( Dot( Face.Plane.vecNormal, vecPoint ) - Face.Plane.dblDistance );
            const double dblDisagreement = std::abs( Dot( Face.Plane.vecNormal, vecPoint - Corner.Center() ) );

            // Peter: A face may have moved as a whole relative to the other copies
            // of its corners. Require its own plane to corroborate a displaced sample.
            const bool bSupported = bProjected && Stored && std::abs( Dot( Stored->vecNormal, vecPoint ) - Stored->dblDistance ) <= 1.0 / 128;

            if ( dblResidual > ( bProjected ? 0.25 : 1.0 / 16 ) || ( dblDisagreement > 1.0 / 128 && !bSupported ) )
            {
                strReason = std::format( "Face {} corner {} is {:.6f} units off its plane. Corner copies disagree by {:.6f} along the normal.",
                                         i + 1, j + 1, dblResidual, dblDisagreement );

                return false;
            }
        }

        if ( &Faces != &Original )
        {
            if ( !MatchesBoundary( Original[i].Points, Brush, Face ) )
            {
                strReason = std::format( "Split corners on face {} exceed the original boundary tolerance.", i + 1 );

                return false;
            }

            for ( auto vecPoint : Original[i].Points )
                Agreement.Sample( Brush, i, vecPoint );
        }

        if ( !MapWindingMatches( Points, Vertices, Face, bProjected ? Agreement.dblDistance : Boundary.dblLimit ) )
        {
            strReason = std::format( "Face {} changes winding order.", i + 1 );

            return false;
        }
    }

    if ( Vertices.size() != Boundary.Corners.size() )
    {
        strReason = std::format( "Expected {} shared corners, rebuilt with {}.", Boundary.Corners.size(), Vertices.size() );

        return false;
    }

    return true;
}

std::optional<CBrush> BuildCandidate( MapImport_t &Data, const Boundary_t &Boundary,
                                      const std::vector<ImportFace_t> &Faces, Source Candidate,
                                      std::vector<std::array<Vec3, 3>> &Anchors )
{
    std::vector<FacePlane_t> Planes;

    for ( std::size_t i = 0; i < Faces.size(); ++i )
    {
        const auto &Face = Faces[i];
        std::array<Vec3, 3> Triangle;

        if ( Candidate == Source::Shared || Candidate == Source::Aligned || Candidate == Source::Projected || Candidate == Source::Precise )
            Triangle = SharedTriangle( Boundary, i, Candidate );
        else if ( Candidate == Source::Fitted )
            Triangle = FittedTriangle( Face.Points, Boundary, i );
        else
            Triangle = FaceTriangle( Face.Points );

        auto Plane = MapFacePlane( Triangle );

        if ( !Plane || !Face.Texture.ProjectionNormal() )
            return {};

        if ( Candidate == Source::Stored || Candidate == Source::Mixed )
        {
            const auto Stored = Face.Plane->Unit();

            // Peter: The mixed candidate uses cached planes only where all saved
            // vertices lie close to them. Always verify the resulting hull.
            if ( Candidate == Source::Stored )
                Plane = Stored;
            else if ( Stored && std::ranges::all_of( Face.Points, [&]( Vec3 vecPoint )
                                                     {
                                                         return std::abs( Dot( Stored->vecNormal, vecPoint ) - Stored->dblDistance ) <= 1.0 / 128;
                                                     } ) )
                Plane = Stored;

            if ( !Plane )
                return {};
        }
        else
            Anchors.push_back( Triangle );

        if ( Dot( Plane->vecNormal, Boundary.vecCenter ) > Plane->dblDistance )
            Plane = Plane_t{ Plane->vecNormal * -1, -Plane->dblDistance };

        Planes.push_back( { *Plane, Face.Texture } );
    }

    return Data.BuildBrush( Planes );
}

MapResult<MapSolid_t> ResolveBrush( MapImport_t &Data, const std::vector<ImportFace_t> &Original,
                                    const MapObjectHeader_t &Header, std::string &strAdjustment )
{
    auto Result = Data.Solid( Original, Header );
    const auto pSolid = std::get_if<MapSolid_t>( &Result );
    const bool bStrict = pSolid != nullptr;

    // Peter: Keep a strict match. If it introduced short edges at shared corners,
    // prefer an equally close brush with the original edge graph.
    if ( pSolid )
    {
        const auto &Brush = std::get<CBrush>( pSolid->Geometry );
        bool bSplit = false;

        for ( std::size_t i = 0; i < Original.size(); ++i )
            bSplit |= Original[i].Points.size() != Brush.Faces()[i].Winding.size();

        if ( !bSplit )
            return Result;

        // Peter: If no closer fit preserves the original loops, report the
        // validated result's split or merged samples in the Messages pane.
        strAdjustment = "Matched all face boundaries within 1/128 unit per axis. The corner count changed on one or more faces.";
    }

    Boundary_t Boundary;
    std::string strReason;
    std::vector<ImportFace_t> Joined;

    if ( !ReadBoundary( Original, Boundary, strReason ) )
    {
        Boundary = {};

        if ( !JoinSplitCorners( Original, Joined ) || !ReadBoundary( Joined, Boundary, strReason ) )
        {
            if ( auto pError = std::get_if<MapFileError_t>( &Result ) )
                pError->strMessage += " " + strReason;

            return Result;
        }
    }

    const auto &Faces = Joined.empty() ? Original : Joined;
    double dblBest = std::numeric_limits<double>::infinity();
    std::string strFailure;
    Boundary_t Projected;

    for ( auto Candidate : { Source::Vertices, Source::Shared, Source::Aligned, Source::Fitted, Source::Stored, Source::Mixed,
                             Source::Projected, Source::Precise } )
    {
        const bool bProjected = Candidate == Source::Projected || Candidate == Source::Precise;

        if ( bProjected )
        {
            if ( std::isfinite( dblBest ) || !Joined.empty() )
                break;

            // Peter: Prefer anchors that survive float32 export. Four or more shared
            // tips on one face may need a tighter fit to avoid introducing sliver edges.
            constexpr int FIRST_PASSES = 32;
            constexpr int MAX_PASSES = 1024;
            constexpr double RETRY_MOMENTUM = 0.9;
            const bool bPrecise = Candidate == Source::Precise;

            if ( !bPrecise )
                Projected = Boundary;

            if ( !FitSharedCorners( Projected, bPrecise ? MAX_PASSES - FIRST_PASSES : FIRST_PASSES, bPrecise ? RETRY_MOMENTUM : 0.0 ) )
                break;
        }

        std::vector<std::array<Vec3, 3>> Anchors;
        auto Brush = BuildCandidate( Data, bProjected ? Projected : Boundary, Faces, Candidate, Anchors );

        if ( !Brush || Brush->Faces().size() != Faces.size() )
            continue;

        constexpr const char *NAMES[] = { "vertex", "shared corner", "aligned corner", "polygon fit", "stored", "mixed",
                                          "projected shared corner", "double precision shared corner" };
        const auto pszName = NAMES[static_cast<int>( Candidate )];
        Agreement_t Agreement;

        if ( !Measure( Boundary, Faces, Original, *Brush, Agreement, strReason, bProjected ) )
        {
            if ( strFailure.empty() )
                strFailure = std::format( " The {} candidate failed. {}", pszName, strReason );

            continue;
        }

        if ( Agreement.dblDistance >= dblBest || ( bStrict && Agreement.dblDistance > 1.0 / 128 ) )
            continue;

        dblBest = Agreement.dblDistance;
        strAdjustment = std::format( "{} planes, max corner shift {:.6f} units on face {}, max UV shift {:.6f} texels.",
                                     pszName, dblBest, Agreement.iFace + 1, Agreement.dblTexels );

        if ( !Joined.empty() )
            strAdjustment += " Reconciled split corner samples.";

        MapSolid_t Solid{ std::move( *Brush ), Header, {} };
        Solid.SourcePlanePoints = std::move( Anchors );
        Result = std::move( Solid );
    }

    if ( auto pError = std::get_if<MapFileError_t>( &Result ) )
        pError->strMessage += strFailure;

    return Result;
}

// Peter: The on-disk magic is JHMF. Version 122 adds three background records before the group table.
// https://github.com/pwitvoet/mess/blob/master/MESS/Formats/JMF/JmfFormat.cs
class CJMFReader
{
public:
    explicit CJMFReader( std::string_view strBytes )
        : m_strBytes( strBytes )
    {
    }

    MapReadResult Read( std::vector<std::string> *pWarnings )
    {
        try
        {
            if ( m_strBytes.size() > MAX_MAP_FILE_BYTES )
                throw MapFileError_t{ "File exceeds the JMF size limit." };

            if ( Take( 4 ) != "JHMF" )
                throw MapFileError_t{ "Expected JHMF signature." };

            const auto iVersion = Integer();

            if ( iVersion != 121 && iVersion != 122 )
                throw MapFileError_t{ "Unsupported version " + std::to_string( iVersion ) };

            m_Data.Map.RMF.emplace();

            for ( auto n = Count( 4 ); n; --n )
            {
                String();
                ++m_Data.Warnings["Export paths ignored"];
            }

            if ( iVersion == 122 )
            {
                // Peter: JMF stores XZ, YZ and XY. Keep the references inert until the user picks a local image.
                for ( int i : { 2, 1, 0 } )
                {
                    auto &Image = m_Data.Map.RMF->Backgrounds[i];
                    Image.strPath = String();

                    if ( !Image.strPath.empty() )
                        ++m_Data.Warnings["Reference images need local confirmation under View > Set Background Image"];

                    const auto iLow = std::uint32_t( Integer() );
                    const auto iHigh = std::uint64_t( Integer() );

                    Image.dblScale = std::bit_cast<double>( ( iHigh << 32 ) | iLow );

                    if ( !std::isfinite( Image.dblScale ) )
                        throw MapFileError_t{ "Non-finite background scale." };

                    Image.iBrightness = Integer();
                    Image.iFilter = Integer();
                    Image.iInvert = Integer();
                    Image.iX = Integer();
                    Image.iY = Integer();
                    Take( 4 );

                    if ( Image.strPath.empty() )
                        Image = {};
                }
            }

            Groups();
            const auto vecMin = Point();
            const auto vecMax = Point();

            if ( vecMin.dblX < vecMax.dblX && vecMin.dblY < vecMax.dblY && vecMin.dblZ < vecMax.dblZ )
                m_Data.Map.RMF->Cordon = Bounds_t{ vecMin, vecMax };
            else if ( vecMin != Vec3{} || vecMax != Vec3{} )
                ++m_Data.Warnings["Invalid cordon bounds ignored"];

            Cameras();

            for ( auto n = Count( 24 ); n; --n )
                Path();

            while ( m_iOffset < m_strBytes.size() )
                Entity();

            for ( auto &[iID, Group] : m_Groups )
                if ( !Group.iParent )
                    m_Data.Map.Objects.push_back( { Assemble( iID ) } );

            if ( pWarnings && !m_Adjustments.empty() )
            {
                pWarnings->push_back( std::format( "Reconstructed {} JMF solids from their face boundaries. See Messages for details.", m_Adjustments.size() ) );
                pWarnings->insert( pWarnings->end(), m_Adjustments.begin(), m_Adjustments.end() );
            }

            return m_Data.Finish( pWarnings );
        }
        catch ( const MapFileError_t &Error )
        {
            return MapFileError_t{ std::format( "JMF byte {}{}: {}", m_iOffset, m_strContext, Error.strMessage ) };
        }
    }

private:
    struct Group_t
    {
        int iParent{};
        MapGroup_t Group;
        std::vector<int> Children;
        bool bHidden{};
    };

    std::string_view Take( std::size_t nBytes )
    {
        if ( nBytes > m_strBytes.size() - m_iOffset )
            throw MapFileError_t{ "Truncated record." };

        const auto Bytes = m_strBytes.substr( m_iOffset, nBytes );
        m_iOffset += nBytes;

        return Bytes;
    }

    std::int32_t Integer()
    {
        const auto Bytes = Take( 4 );
        std::uint32_t iValue = 0;

        for ( unsigned i = 0; i < 4; ++i )
            iValue |= std::uint32_t( std::uint8_t( Bytes[i] ) ) << ( 8 * i );

        return std::bit_cast<std::int32_t>( iValue );
    }

    std::size_t Count( std::size_t nSize, std::size_t nLimit = MAX_MAP_OBJECTS )
    {
        const int n = Integer();

        if ( n < 0 || std::size_t( n ) > nLimit || std::size_t( n ) > ( m_strBytes.size() - m_iOffset ) / nSize )
            throw MapFileError_t{ "Invalid count or truncated list." };

        return n;
    }

    double Number()
    {
        const auto flValue = std::bit_cast<float>( Integer() );

        if ( !std::isfinite( flValue ) )
            throw MapFileError_t{ "Non-finite number." };

        return flValue;
    }

    Vec3 Point()
    {
        return { Number(), Number(), Number() };
    }

    std::string String()
    {
        const int n = Integer();

        if ( n < -1 )
            throw MapFileError_t{ "Invalid string length." };

        if ( n <= 0 )
            return {};

        const auto Bytes = Take( n );

        if ( Bytes.find( '\0' ) != std::string_view::npos )
            throw MapFileError_t{ "Embedded null in string." };

        if ( !ValidMapUTF8( Bytes ) )
            ++m_Data.Warnings["Non-UTF-8 strings preserved as original bytes. Display may differ"];

        m_Data.Charge( n );

        return std::string( Bytes );
    }

    MapColor Color()
    {
        const auto Bytes = Take( 4 );

        return { std::uint8_t( Bytes[0] ), std::uint8_t( Bytes[1] ), std::uint8_t( Bytes[2] ) };
    }

    MapProperties Properties()
    {
        MapProperties Fields;

        for ( auto n = Count( 8, MAX_RECORD_PROPERTIES ); n; --n )
        {
            m_Data.Charge( sizeof( MapProperties::value_type ) );
            auto strName = String();
            Fields.emplace_back( std::move( strName ), String() );
        }

        return Fields;
    }

    int Root( int iID )
    {
        int iRoot = 0;

        for ( std::size_t i = 0; iID; ++i )
        {
            const auto Found = m_Groups.find( iID );

            if ( Found == m_Groups.end() || i >= MAX_MAP_GROUP_DEPTH )
                throw MapFileError_t{ "Invalid, cyclic or overly deep group reference." };

            iRoot = iID;
            iID = Found->second.iParent;
        }

        return iRoot;
    }

    void Groups()
    {
        for ( auto n = Count( 20 ); n; --n )
        {
            m_Data.CountObject();
            const int iID = Integer();

            if ( iID <= 0 || m_Groups.contains( iID ) )
                throw MapFileError_t{ "Invalid or duplicate group ID." };

            auto &Record = m_Groups[iID];
            Record.iParent = Integer();
            const int iFlags = Integer();

            if ( Integer() < 0 )
                throw MapFileError_t{ "Negative group size." };

            Record.Group.Header.Color = Color();

            Record.bHidden = ( iFlags & 8 ) != 0;
        }

        for ( const auto &[iID, Group] : m_Groups )
        {
            Root( iID );

            if ( Group.iParent )
                m_Groups.at( Group.iParent ).Children.push_back( iID );
        }

        for ( auto n = Count( 13 ); n; --n )
        {
            auto &VIS = m_Data.Map.RMF->VISGroupsValue.emplace_back();
            VIS.strName = String();
            VIS.iID = Integer();

            if ( VIS.iID <= 0 || !m_VIS.insert( VIS.iID ).second )
                throw MapFileError_t{ "Invalid or duplicate VIS group ID." };

            const auto Bytes = Take( 4 );
            std::copy( Bytes.begin(), Bytes.end(), VIS.Color.begin() );
            VIS.bVisible = Take( 1 )[0] != 0;
        }
    }

    void Hide( MapObjectHeader_t &Header )
    {
        if ( !m_iHidden )
        {
            auto &Groups = m_Data.Map.RMF->VISGroupsValue;

            if ( Groups.size() >= MAX_MAP_OBJECTS )
                throw MapFileError_t{ "No space for hidden object membership." };

            m_iHidden = 1;

            while ( m_VIS.contains( m_iHidden ) )
                ++m_iHidden;

            auto &Group = Groups.emplace_back();
            Group.strName = "JMF hidden objects";
            Group.iID = m_iHidden;
            Group.bVisible = false;
        }

        if ( Header.iVISGroupID )
            Header.AdditionalVISGroups.push_back( m_iHidden );
        else
            Header.iVISGroupID = m_iHidden;

        ++m_Data.Warnings["Individual hidden flags represented by a hidden VIS group"];
    }

    MapGroup_t Assemble( int iID )
    {
        auto &Record = m_Groups.at( iID );

        if ( Record.bHidden )
            Hide( Record.Group.Header );

        for ( int iChild : Record.Children )
            Record.Group.Objects.push_back( { Assemble( iChild ) } );

        return std::move( Record.Group );
    }

    std::vector<MapObject_t> &Members( int iID )
    {
        return iID ? m_Groups.at( iID ).Group.Objects : m_Data.Map.Objects;
    }

    int Header( MapObjectHeader_t &Value, bool &bHidden )
    {
        const int iFlags = Integer();
        const int iGroup = Integer();
        const int iRoot = Integer();

        if ( Root( iGroup ) != iRoot )
            throw MapFileError_t{ "Invalid root group reference." };

        Value.Color = Color();

        bHidden = ( iFlags & 8 ) != 0;

        return iGroup;
    }

    void Membership( MapObjectHeader_t &Header )
    {
        std::set<int> Seen;

        for ( auto n = Count( 4, m_VIS.size() ); n; --n )
        {
            const int iID = Integer();

            if ( !m_VIS.contains( iID ) || !Seen.insert( iID ).second )
                throw MapFileError_t{ "Unknown or duplicate VIS membership." };

            if ( !Header.iVISGroupID )
                Header.iVISGroupID = iID;
            else
                Header.AdditionalVISGroups.push_back( iID );
        }
    }

    void Cameras()
    {
        const auto n = Count( 32 );

        if ( !n )
            return;

        auto &Set = m_Data.Map.RMF->Cameras.emplace();
        Set.flVersion = 0.2f;

        for ( std::size_t i = 0; i < n; ++i )
        {
            Set.Cameras.push_back( { Point(), Point() } );

            if ( Integer() & 2 )
                Set.iActive = int( i );

            Take( 4 );
        }
    }

    void Path()
    {
        auto &Path = m_Data.Map.RMF->Paths.emplace_back();
        Path.strClassName = String();
        Path.strName = String();
        Path.iType = Integer();

        if ( Path.iType < 0 || Path.iType > 2 )
            throw MapFileError_t{ "Invalid path direction." };

        Take( 8 );

        for ( auto n = Count( 44, MAX_MAP_OBJECTS - m_Data.nNodes ); n; --n )
        {
            ++m_Data.nNodes;
            auto &Node = Path.Nodes.emplace_back();
            Node.iIndex = int( Path.Nodes.size() );
            Node.strNameOverride = String();
            auto strMessage = String();
            Node.vecPosition = Point();
            const auto vecAngles = Point();
            Take( 8 );
            Node.Properties = Properties();

            if ( !strMessage.empty() && std::ranges::none_of( Node.Properties, []( const auto &Field )
                                                              {
                                                                  return Field.first == "message";
                                                              } ) )
                Node.Properties.emplace_back( "message", std::move( strMessage ) );

            if ( vecAngles != Vec3{} && std::ranges::none_of( Node.Properties, []( const auto &Field )
                                                              {
                                                                  return Field.first == "angles";
                                                              } ) )
                Node.Properties.emplace_back( "angles", std::format( "{} {} {}", vecAngles.dblX, vecAngles.dblY, vecAngles.dblZ ) );

            m_Data.nProperties += Node.Properties.size();

            if ( Node.Properties.size() > MAX_RECORD_PROPERTIES )
                throw MapFileError_t{ "Too many path node properties." };
        }
    }

    ImportFace_t Face()
    {
        ImportFace_t Value;
        const int iFlags = Integer();
        const auto nVertices = Count( 24, CBrush::MAX_FACES );
        auto &Texture = Value.Texture;
        Texture.vecUAxis = Point();
        Texture.vecOffset.dblX = Number();
        Texture.vecVAxis = Point();
        Texture.vecOffset.dblY = Number();
        Texture.vecScale = { Number(), Number() };
        Texture.dblRotation = Number();
        Take( 4 );
        const auto Surface = Take( 16 );

        if ( iFlags || Surface.find_first_not_of( '\0' ) != std::string_view::npos )
            ++m_Data.Warnings["Unsupported surface attributes"];

        const auto Name = Take( 64 );
        Texture.strName = Name.substr( 0, Name.find( '\0' ) );
        if ( !ValidMapUTF8( Texture.strName ) )
            ++m_Data.Warnings["Non-UTF-8 texture names preserved as original bytes. Display may differ"];

        Value.Plane = Plane_t{ Point(), Number() };
        Take( 4 );

        for ( std::size_t i = 0; i < nVertices; ++i )
        {
            Value.Points.push_back( Point() );
            Number();
            Number();
            Take( 4 );
        }

        return Value;
    }

    void Entity()
    {
        m_strContext = std::format( ", entity {}", ++m_nEntities );
        m_Data.CountObject();
        MapEntity_t Entity;
        Entity.strClassName = String();
        const bool bWorld = Entity.strClassName == "worldspawn";
        Entity.RMFOrigin = Point();
        bool bHidden = false;
        const int iGroup = Header( Entity.Header, bHidden );

        if ( bWorld && iGroup )
            throw MapFileError_t{ "World cannot belong to a group." };

        for ( int i = 0; i < 13; ++i )
            String();

        Entity.RMFSpawnFlags = Integer();
        Point();
        Take( 24 );
        Number();
        Number();
        Number();
        Take( 28 );
        Entity.Properties = Properties();
        Membership( Entity.Header );

        if ( bHidden )
            Hide( Entity.Header );

        const auto nBrushes = Count( 28 );

        for ( std::size_t i = 0; i < nBrushes; ++i )
        {
            const auto iBrushStart = m_iOffset;
            m_strContext = std::format( ", entity {}, brush {}", m_nEntities, i + 1 );
            m_Data.CountObject();
            const int iKind = Integer();

            if ( iKind )
                throw MapFileError_t{ "Unsupported brush kind " + std::to_string( iKind ) };

            MapObjectHeader_t HeaderValue;
            const int iBrushGroup = Header( HeaderValue, bHidden );
            Membership( HeaderValue );

            if ( bHidden )
                Hide( HeaderValue );

            const auto nFaces = Count( 228, CBrush::MAX_FACES );
            std::vector<ImportFace_t> Faces;

            for ( std::size_t j = 0; j < nFaces; ++j )
            {
                m_strContext = std::format( ", entity {}, brush {}, face {}", m_nEntities, i + 1, j + 1 );
                Faces.push_back( Face() );
            }

            m_strContext = std::format( ", entity {}, brush {}", m_nEntities, i + 1 );
            std::string strAdjustment;
            auto Result = ResolveBrush( m_Data, Faces, HeaderValue, strAdjustment );

            if ( auto pError = std::get_if<MapFileError_t>( &Result ) )
                throw MapFileError_t{ std::format( "Record starts at byte {}. {}", iBrushStart, pError->strMessage ) };

            if ( !strAdjustment.empty() )
            {
                auto strDetail = std::format( "JMF byte {}{}. {}", iBrushStart, m_strContext, strAdjustment );
                m_Data.Charge( sizeof( std::string ) + strDetail.size() );
                m_Adjustments.push_back( std::move( strDetail ) );
            }

            auto &Solid = std::get<MapSolid_t>( Result );

            if ( bWorld )
                Members( iBrushGroup ).push_back( { std::move( Solid ) } );
            else
            {
                if ( iBrushGroup && iBrushGroup != iGroup )
                    ++m_Data.Warnings["Group assignments flattened inside brush entities"];

                Entity.Solids.push_back( std::move( Solid ) );
            }
        }

        m_Data.EntityFields( Entity, bWorld );

        if ( !bWorld )
            Members( iGroup ).push_back( { std::move( Entity ) } );
    }

    std::string_view m_strBytes;
    std::size_t m_iOffset{};
    std::size_t m_nEntities{};
    std::string m_strContext;
    MapImport_t m_Data;
    std::vector<std::string> m_Adjustments;
    std::map<int, Group_t> m_Groups;
    std::set<int> m_VIS;
    int m_iHidden{};
};

}

MapReadResult ReadJMF( std::string_view strBytes, std::vector<std::string> *pWarnings )
{
    return CJMFReader( strBytes ).Read( pWarnings );
}

}
