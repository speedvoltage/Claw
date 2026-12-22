#include "text_primitive.h"

#include <QObject>
#include <QFontMetricsF>
#include <QPainterPath>
#include <QTextLayout>
#include <QtGui/private/qtriangulator_p.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace claw
{

using std::vector;

namespace
{

// Peter: Bound the work before tessellation as well as before constructing solid previews.
constexpr int MAX_OUTLINE_POINTS = 8192;
constexpr int MAX_TEXT_BRUSHES = 1024;

struct Glyph_t
{
    QPointF Position;
    QPainterPath Path;
    qsizetype iCluster;
};

QString GlyphOutlines( const TextParameters_t &Settings, QSizeF Box, QPainterPath &Outline )
{
    const auto Text = Settings.strText.normalized( QString::NormalizationForm_C );

    if ( Text.trimmed().isEmpty() )
        return QObject::tr( "Enter some text." );

    if ( Text.size() > MAX_TEXT_LENGTH )
        return QObject::tr( "Split long text into shorter signs." );

    if ( Text.contains( '\n' ) || Text.contains( '\r' ) || Text.contains( QChar::LineSeparator ) || Text.contains( QChar::ParagraphSeparator ) )
        return QObject::tr( "Enter one line of text." );

    auto Font = Settings.Font;
    Font.setPixelSize( 512 );
    Font.setHintingPreference( QFont::PreferNoHinting );
    QTextLayout Layout( Text, Font );
    Layout.beginLayout();
    auto Line = Layout.createLine();

    if ( Line.isValid() )
        Line.setNumColumns( int( Text.size() ) );

    Layout.endLayout();

    vector<Glyph_t> Glyphs;
    QRectF Ink;
    int nElements = 0;

    for ( const auto &Run : Layout.glyphRuns( 0, -1, QTextLayout::RetrieveAll ) )
    {
        const auto Indices = Run.glyphIndexes();
        const auto Positions = Run.positions();
        const auto Clusters = Run.stringIndexes();

        for ( qsizetype i = 0; i < Indices.size(); ++i )
        {
            if ( i >= Clusters.size() || i >= Positions.size() || Clusters[i] < 0 || Clusters[i] >= Text.size() )
                return QObject::tr( "The font returned an invalid glyph position." );

            const auto iCluster = Clusters[i];

            if ( Text.at( iCluster ).isSpace() )
                continue;

            auto Path = Run.rawFont().pathForGlyph( Indices[i] );

            if ( !Indices[i] || Path.isEmpty() )
                return QObject::tr( "No vector outline at character %1. Try another font." ).arg( iCluster + 1 );

            nElements += Path.elementCount();

            if ( nElements > MAX_OUTLINE_POINTS * 4 )
                return QObject::tr( "Too many font outlines. Use fewer letters or a simpler font." );

            Ink |= Path.boundingRect().translated( Positions[i] );
            Glyphs.push_back( { Positions[i], std::move( Path ), iCluster } );
        }
    }

    if ( Glyphs.empty() || Ink.isEmpty() )
        return QObject::tr( "No usable glyphs. Try another font." );

    std::stable_sort( Glyphs.begin(), Glyphs.end(), []( const Glyph_t &A, const Glyph_t &B )
                      {
                          return A.Position.x() < B.Position.x();
                      } );

    const auto iFirst = Glyphs.front().iCluster;
    const auto iLast = Glyphs.back().iCluster;
    const double dblTracking = std::abs( iLast - iFirst ) * Settings.dblSpacing;
    double dblX = Settings.dblHeight / QFontMetricsF( Font ).capHeight();
    double dblY = dblX;

    if ( !Settings.bFixedHeight )
    {
        dblX = ( Box.width() - dblTracking ) / Ink.width();
        dblY = Box.height() / Ink.height();

        if ( Settings.bKeepProportions )
            dblX = dblY = std::min( dblX, dblY );
    }

    if ( !( dblX > 0 && dblY > 0 ) || !std::isfinite( dblX + dblY + dblTracking ) || Settings.dblSpacing < 0 )
        return QObject::tr( "Enlarge the box or reduce the spacing." );

    // Peter: Font contours can overlap. Let Qt evaluate the whole winding, including nested holes.
    // https://doc.qt.io/qt-6/qpainterpath.html#addText
    Outline.setFillRule( Qt::WindingFill );

    for ( const auto &Glyph : Glyphs )
    {
        const double dblOffset = std::abs( Glyph.iCluster - iFirst ) * Settings.dblSpacing;
        const double dblLeft = ( Glyph.Position.x() - Ink.left() ) * dblX + dblOffset;
        const double dblBottom = ( Ink.bottom() - Glyph.Position.y() ) * dblY;
        Outline.addPath( QTransform( dblX, 0, 0, -dblY, dblLeft, dblBottom ).map( Glyph.Path ) );
    }

    return {};
}

double Turn( Vec2_t A, Vec2_t B, Vec2_t C )
{
    return ( B.dblX - A.dblX ) * ( C.dblY - A.dblY ) - ( B.dblY - A.dblY ) * ( C.dblX - A.dblX );
}

bool CanJoin( Vec2_t A, Vec2_t B, Vec2_t C )
{
    const double dblTurn = Turn( A, B, C );

    if ( dblTurn <= 0 )
        return dblTurn == 0;

    // Peter: ReSDHLT lost a side of an A when the two planes were almost parallel.
    // Keep that seam instead of rounding the shared outline.
    const double dblAB = std::hypot( B.dblX - A.dblX, B.dblY - A.dblY );
    const double dblBC = std::hypot( C.dblX - B.dblX, C.dblY - B.dblY );

    return dblTurn >= 0.1 * dblAB * dblBC;
}

bool MergeEdge( vector<Vec2_t> &A, std::size_t i, const vector<Vec2_t> &B, std::size_t j )
{
    const auto n = A.size();
    const auto m = B.size();

    if ( n + m > CBrush::MAX_FACES )
        return false;

    // Peter: Only the two ends of the shared edge can become concave.
    if ( !CanJoin( A[( i + n - 1 ) % n], A[i], B[( j + 2 ) % m] ) ||
         !CanJoin( B[( j + m - 1 ) % m], B[j], A[( i + 2 ) % n] ) )
        return false;

    vector<Vec2_t> Joined;
    Joined.reserve( n + m - 2 );

    for ( std::size_t k = 1; k <= n; ++k )
        Joined.push_back( A[( i + k ) % n] );

    for ( std::size_t k = 2; k < m; ++k )
        Joined.push_back( B[( j + k ) % m] );

    A = std::move( Joined );

    return true;
}

double DistanceSquared( Vec2_t A, Vec2_t B )
{
    const double dblX = B.dblX - A.dblX;
    const double dblY = B.dblY - A.dblY;

    return dblX * dblX + dblY * dblY;
}

bool ShortenDiagonal( vector<Vec2_t> &First, std::size_t i, vector<Vec2_t> &Second, std::size_t j )
{
    const auto A = First[i];
    const auto B = First[( i + 1 ) % 3];
    const auto P = First[( i + 2 ) % 3];
    const auto Q = Second[( j + 2 ) % 3];

    if ( DistanceSquared( P, Q ) >= DistanceSquared( A, B ) )
        return false;

    const double dblSmallest = std::min( Turn( A, B, P ), Turn( B, A, Q ) );

    if ( Turn( P, A, Q ) < dblSmallest || Turn( Q, B, P ) < dblSmallest )
        return false;

    First = { P, A, Q };
    Second = { Q, B, P };

    return true;
}

void MergeTriangles( vector<vector<Vec2_t>> &Parts )
{
    struct Edge_t
    {
        std::size_t iPart;
        std::size_t iStart;
    };

    // Peter: Long, narrow triangles can lose a corner at RMF precision on a sloped plane.
    // Shorten internal diagonals before merging. Never change the boundary or shrink the smaller triangle.
    constexpr int MAX_DIAGONAL_PASSES = 12;
    int nPasses = 0;
    bool bShorten = true;

    for ( ;; )
    {
        bool bChanged = false;
        std::map<std::array<double, 4>, Edge_t> Edges;

        for ( std::size_t i = 0; i < Parts.size(); ++i )
        {
            auto &Part = Parts[i];

            for ( std::size_t j = 0; j < Part.size(); ++j )
            {
                const auto A = Part[j];
                const auto B = Part[( j + 1 ) % Part.size()];
                const auto It = Edges.find( { B.dblX, B.dblY, A.dblX, A.dblY } );

                if ( It != Edges.end() )
                {
                    const auto Other = It->second;
                    auto &Neighbor = Parts[Other.iPart];

                    if ( Neighbor.empty() || Neighbor[Other.iStart] != B || Neighbor[( Other.iStart + 1 ) % Neighbor.size()] != A )
                        continue;

                    if ( bShorten )
                    {
                        if ( !ShortenDiagonal( Part, j, Neighbor, Other.iStart ) )
                            continue;
                    }
                    else
                    {
                        if ( !MergeEdge( Part, j, Neighbor, Other.iStart ) )
                            continue;

                        Neighbor.clear();
                    }

                    bChanged = true;

                    break;
                }
            }

            for ( std::size_t j = 0; j < Part.size(); ++j )
            {
                const auto A = Part[j];
                const auto B = Part[( j + 1 ) % Part.size()];
                Edges[{ A.dblX, A.dblY, B.dblX, B.dblY }] = { i, j };
            }
        }

        if ( bShorten )
        {
            bShorten = bChanged && ++nPasses < MAX_DIAGONAL_PASSES;

            continue;
        }

        if ( !bChanged )
            break;

        std::erase_if( Parts, []( const auto &Part )
                       {
                           return Part.empty();
                       } );
    }

    for ( auto &Part : Parts )
    {
        for ( auto i = Part.size(); i-- > 0 && Part.size() > 3; )
        {
            const auto n = Part.size();

            if ( Turn( Part[( i + n - 1 ) % n], Part[i], Part[( i + 1 ) % n] ) == 0 )
                Part.erase( Part.begin() + i );
        }
    }
}

QString Tessellate( const QPainterPath &Outline, TextQuality Quality, TextGeometry_t &Result )
{
    const auto Bounds = Outline.boundingRect();
    const double dblExtent = std::max( Bounds.width(), Bounds.height() );

    if ( Bounds.isEmpty() || !std::isfinite( dblExtent ) || dblExtent > 65536 )
        return QObject::tr( "Text exceeds the construction limits." );

    // Peter: Flatten at the final map size. Magnification controls the curve error independently of viewport zoom.
    const double dblDetail = Quality == TextQuality::Coarse ? 0.25 : Quality == TextQuality::Medium ? 0.75
                                                                                                    : 2;
    const auto Contours = Outline.toSubpathPolygons( QTransform::fromScale( dblDetail, dblDetail ) );
    QPainterPath Flat;
    Flat.setFillRule( Outline.fillRule() );

    // Peter: Qt triangulates on a 1/32 lattice. Use one scale for every contour so adjacent faces share identical vertices.
    // https://github.com/qt/qtbase/blob/v6.10.2/src/gui/painting/qtriangulator_p.h
    const double dblScale = std::min( 8.0, 16000 / dblExtent );

    for ( auto Polygon : Contours )
    {
        if ( Flat.elementCount() + Polygon.size() > MAX_OUTLINE_POINTS )
            return QObject::tr( "Too many outline points. Reduce curve quality or shorten the text." );

        for ( auto &Point : Polygon )
            Point = ( Point / dblDetail - Bounds.topLeft() ) * dblScale;

        const auto Size = Polygon.boundingRect().size();

        if ( Polygon.size() < 3 || std::min( Size.width(), Size.height() ) < 0.1 * dblScale )
            return QObject::tr( "A contour collapsed. Increase the letter size." );

        Flat.addPolygon( Polygon );
        Flat.closeSubpath();
    }

    const auto Triangles = qTriangulate( Flat, QTransform(), 1, false );
    const auto &Indices = Triangles.indices;

    if ( !Indices.size() || Indices.size() % 3 || Indices.type() != QVertexIndexVector::UnsignedShort || Indices.size() > MAX_OUTLINE_POINTS * 6 )
        return QObject::tr( "The outline is too complex. Reduce curve quality." );

    const auto pIndices = static_cast<const quint16 *>( Indices.data() );
    const auto fnPoint = [&]( int i )
    {
        const auto j = pIndices[i] * 2;

        return Vec2_t{ Triangles.vertices[j], Triangles.vertices[j + 1] };
    };

    for ( int i = 0; i < Indices.size(); i += 3 )
    {
        auto A = fnPoint( i );
        auto B = fnPoint( i + 1 );
        auto C = fnPoint( i + 2 );
        const double dblTurn = Turn( A, B, C );

        if ( dblTurn == 0 )
            continue;

        if ( dblTurn < 0 )
            std::swap( B, C );

        Result.Parts.push_back( { A, B, C } );
    }

    Result.nTriangles = int( Result.Parts.size() );
    MergeTriangles( Result.Parts );

    if ( Result.Parts.empty() || Result.Parts.size() > MAX_TEXT_BRUSHES )
        return QObject::tr( "Use larger letters or reduce detail. A sign can contain up to %1 brushes." ).arg( MAX_TEXT_BRUSHES );

    for ( auto &Part : Result.Parts )
    {
        for ( std::size_t i = 0; i < Part.size(); ++i )
        {
            const auto A = Part[i];
            const auto B = Part[( i + 1 ) % Part.size()];

            if ( std::hypot( B.dblX - A.dblX, B.dblY - A.dblY ) / dblScale < 0.01 )
                return QObject::tr( "A text edge is too small. Enlarge the text or reduce detail." );
        }

        for ( auto &Point : Part )
        {
            Point.dblX /= dblScale;
            Point.dblY /= dblScale;
        }
    }

    Result.Size = Bounds.size();

    return {};
}

}

TextGeometry_t BuildTextGeometry( const TextParameters_t &Settings, QSizeF Box )
{
    TextGeometry_t Result;
    QPainterPath Outline;
    Result.strIssue = GlyphOutlines( Settings, Box, Outline );

    if ( Result.strIssue.isEmpty() )
        Result.strIssue = Tessellate( Outline, Settings.Quality, Result );

    if ( !Result.strIssue.isEmpty() )
        Result.Parts.clear();

    return Result;
}

}
