#include "brush_viewport.h"
#include "platform/diagnostics.h"

#include "vulkan_setup.h"
#include "material_preview.h"
#include "lighting_preview.h"
#include "lighting_materials.h"
#include "selection_outline.h"
#include "../app/camera_material.h"
#include "../app/compiler_overlay.h"
#include "../app/skybox_preview.h"
#include "../app/view_state.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHashFunctions>
#include <QLabel>
#include <QLineF>
#include <QPainter>
#include <QPointer>
#include <QScopeGuard>
#include <QScreen>
#include <QVector4D>
#include <rhi/qrhi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <vector>

static void RegisterViewportShaders()
{
    static const bool bLoaded = []
    {
        Q_INIT_RESOURCE( viewport_shaders );

        return true;
    }();
    Q_UNUSED( bLoaded );
}

namespace claw
{

using std::array;
using std::unique_ptr;
using std::vector;

namespace
{

std::shared_ptr<const TextureLights_t> CameraLightingInputs( const ViewState_t &State )
{
    if ( State.bFastLightingBake )
        return State.pTextureLights;

    if ( State.pTextureLights && State.pTextureLights->pClassic )
        return State.pTextureLights->pClassic;

    if ( State.pTextureLights )
        return State.pTextureLights;

    static const auto pDefaults = ReadTextureLights( {} )->pClassic;

    return pDefaults;
}

struct Vertex_t
{
    float PositionValue[3];
    float Coordinates[2];
    float Color[3];
    float flDash{ -1 };
    float flDashDuty{ 0.5f };
    float flGripPixels{};
    float flOpacity{ 1 };

    bool operator==( const Vertex_t & ) const = default;
};

struct SurfaceVertex_t
{
    float PositionValue[3];
    float Texels[2];
    float flLight;
    float GridOffsets[3];
    quint32 iSurfaceFlags;
    float Color[4];
    float flScroll;
    float LightUVWave[3];
};

struct SpriteVertex_t
{
    float PositionValue[3];
    float Coordinates[2];
    float Color[4];
    float flAlphaTest;
    float flSelected{};

    bool operator==( const SpriteVertex_t & ) const = default;
};

struct CameraUniform_t
{
    array<float, 16> ProjectionValue;
    array<float, 4> PixelScale;
    array<float, 4> Grid;
    array<float, 4> Style;
    array<float, 4> GridTransform;
    array<float, 4> EyeTime;
    array<float, 4> LightTransfer;
    array<float, 4> MaterialFilter;
    array<float, 4> OrthoRay;
    array<float, 4> Background;
    array<float, 4> MinorGrid;
    array<float, 4> MajorGrid;
};

struct Stream_t
{
    unique_ptr<QRhiBuffer> pBuffer;
    quint32 nCount{};
};

struct FaceDraw_t
{
    QString strMaterial;
    quint32 iFirst{};
    quint32 nCount{};
    ToolMaterial Tool{};
    int nTransparency{};
    std::optional<Vec2_t> TileMinimum;
};

enum class BrushHighlight : quint32
{
    None = 0,
    Vertex = 8,
    SelectedTextured = 16,
    SelectedFlat = 32
};

constexpr Vec3 SELECTED_CAMERA_EDGES{ 1, 1, 0 };
constexpr Vec3 SELECTED_ORTHO_EDGES{ 1, 0, 0 };

struct BrushMesh_t
{
    std::optional<bool> MaterialVisible;
    Stream_t Triangles;
    Stream_t Edges;
    vector<FaceDraw_t> Faces;
    Vec3 vecLineColor;
    std::optional<Vec3> VertexColor;
    bool bCenterMark{};
    bool bShowNullEdges = true;
    bool bShowSolidHintEdges = true;
    BrushHighlight Highlight{};
    EntityAppearance_t Appearance;
    bool bToolTransparency{};
    bool bNullTransparency{};
    std::shared_ptr<const QMap<QString, int>> pTransparency;
    bool bDirectionalShade{};
    bool bMapLighting{};
    bool bCurrentTileGeometry{};
    bool bSky{};
    std::shared_ptr<const GeometryOverlay_t> pVertexPreview;
    std::optional<BrushTransform_t> Motion;
    std::optional<CBrush> Posed;
};

struct Material_t
{
    unique_ptr<QRhiTexture> pTexture;
    array<unique_ptr<QRhiShaderResourceBindings>, 2> Bindings;
};

enum class Pipeline
{
    Surface,
    VertexSurface,
    SurfaceAlpha,
    SurfaceAdditive,
    MaskSurface,
    MaskPoint,
    Edges,
    OrthoEdges,
    Grid,
    WorkplaneGrid,
    Handles,
    DepthHandles,
    BlockPreview,
    SpriteOpaque,
    SpriteAlpha,
    SpriteAdditive
};

void Require( bool bCondition, const char *pszMessage )
{
    if ( !bCondition )
        throw std::runtime_error( pszMessage );
}

Vertex_t Vertex( Vec3 vecPosition, Vec2_t vecCoordinates, Vec3 vecColor )
{
    return { { float( vecPosition.dblX ), float( vecPosition.dblY ), float( vecPosition.dblZ ) },
             { float( vecCoordinates.dblX ), float( vecCoordinates.dblY ) },
             { float( vecColor.dblX ), float( vecColor.dblY ), float( vecColor.dblZ ) } };
}

QShader Shader( const QString &strName )
{
    QFile File( QStringLiteral( ":/claw/shaders/" ) + strName + QStringLiteral( ".qsb" ) );

    if ( !File.open( QIODevice::ReadOnly ) )
        throw std::runtime_error( ( "Could not open shader " + File.fileName() ).toStdString() );

    auto ResultValue = QShader::fromSerialized( File.readAll() );

    if ( !ResultValue.isValid() )
        throw std::runtime_error( ( "Invalid viewport shader " + File.fileName() ).toStdString() );

    return ResultValue;
}

void ConnectionVertices( const EntityGuideLine_t &Guide, const ViewState_t &View, vector<Vertex_t> &Vertices )
{
    const auto vecColor = View.Preferences.Colors.RGB( ViewColors_t::Connection, Guide.vecColor );
    const auto vecDelta = Guide.vecEnd - Guide.vecStart;
    const double dblDistance = std::sqrt( Dot( vecDelta, vecDelta ) );

    if ( dblDistance < 1e-5 )
        return;

    const auto fnLine = [&]( Vec3 vecFrom, Vec3 vecTo )
    {
        Vertices.push_back( Vertex( vecFrom, {}, vecColor ) );
        Vertices.push_back( Vertex( vecTo, {}, vecColor ) );
    };

    fnLine( Guide.vecStart, Guide.vecEnd );

    if ( Guide.bDashed )
    {
        auto &Start = Vertices[Vertices.size() - 2];
        auto &End = Vertices.back();
        Start.flDash = 0;
        End.flDash = float( std::max( 1.0, dblDistance / 16.0 ) );
        Start.flDashDuty = End.flDashDuty = 0.6f;
    }

    const int nCount = int( std::clamp( std::round( dblDistance / 128 ), 1.0, 256.0 ) );
    const auto vecAlong = vecDelta * ( 1 / dblDistance );
    const double dblLength = std::min( 12.0, dblDistance * 0.23 );
    const auto fnVector = []( QVector3D vecV )
    {
        return Vec3{ vecV.x(), vecV.y(), vecV.z() };
    };

    const auto vecScreenRight = fnVector( View.RightAxis() );
    const auto vecNormal = Cross( vecScreenRight, fnVector( View.UpAxis() ) );

    for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
    {
        const auto vecTip = Guide.vecStart + vecDelta * ( ( iLoopIndex + 0.5 ) / nCount );
        const auto vecTowardEye = View.ProjectionValue == Projection::Camera ? View.TowardEye( vecTip ) : vecNormal;
        auto vecAcross = Cross( vecTowardEye, vecAlong );

        if ( Dot( vecAcross, vecAcross ) < 1e-10 )
            vecAcross = vecScreenRight - vecAlong * Dot( vecScreenRight, vecAlong );

        const auto dblWidth = std::sqrt( Dot( vecAcross, vecAcross ) );

        if ( dblWidth > 1e-8 )
        {
            const auto vecWing = vecAcross * ( 0.53 * dblLength / dblWidth );
            const auto vecBase = vecTip - vecAlong * dblLength;
            fnLine( vecBase + vecWing, vecTip );
            fnLine( vecBase - vecWing, vecTip );
        }
    }
}

template <typename T>
void Upload( QRhi &Device, QRhiResourceUpdateBatch &Updates, Stream_t &Stream, const vector<T> &Vertices )
{
    Require( Vertices.size() <= std::numeric_limits<quint32>::max() / sizeof( T ),
             "Brush vertices exceeded the Vulkan buffer limit." );

    Stream.nCount = quint32( Vertices.size() );
    const auto nBytes = quint32( Vertices.size() * sizeof( T ) );

    if ( !nBytes )
        return;

    if ( !Stream.pBuffer || Stream.pBuffer->size() < nBytes )
    {
        Stream.pBuffer.reset( Device.newBuffer( QRhiBuffer::Static, QRhiBuffer::VertexBuffer, nBytes ) );
        Require( Stream.pBuffer->create(), "Could not allocate brush vertex data." );
    }

    Updates.uploadStaticBuffer( Stream.pBuffer.get(), 0, nBytes, Vertices.data() );
}

struct CompilerMesh_t
{
    std::shared_ptr<const CompilerOverlay_t> pSource;
    QColor Color;
    std::optional<Bounds_t> Selection;
    Stream_t Edges;
    Stream_t Faces;

    void Update( QRhi &Device, QRhiResourceUpdateBatch &Updates, const std::shared_ptr<const CompilerOverlay_t> &pOverlay, const ViewState_t &State, const QColor &Choice )
    {
        const auto Bounds = pOverlay && pOverlay->bSelection ? State.Overlay.Bounds : std::nullopt;

        if ( pSource == pOverlay && Bounds == Selection && Color == Choice )
            return;

        if ( !pOverlay )
        {
            *this = {};

            return;
        }

        vector<Vertex_t> Lines;
        vector<Vertex_t> Fill;
        Color = Choice;
        const Vec3 vecColor{ Color.redF(), Color.greenF(), Color.blueF() };

        int iPolygon{};

        for ( const auto &Polygon : pOverlay->Polygons )
        {
            ++iPolygon;

            if ( pOverlay->iInspect && pOverlay->iInspect != iPolygon )
                continue;

            if ( pOverlay->bSelection )
            {
                const auto &Box = Polygon.Bounds;

                if ( !Bounds || Box.vecMaxs.dblX < Bounds->vecMins.dblX || Box.vecMins.dblX > Bounds->vecMaxs.dblX ||
                     Box.vecMaxs.dblY < Bounds->vecMins.dblY || Box.vecMins.dblY > Bounds->vecMaxs.dblY ||
                     Box.vecMaxs.dblZ < Bounds->vecMins.dblZ || Box.vecMins.dblZ > Bounds->vecMaxs.dblZ )
                    continue;
            }

            const auto &Points = Polygon.Points;

            for ( std::size_t i = 0; i < Points.size(); ++i )
            {
                Lines.push_back( Vertex( Points[i], {}, vecColor ) );
                Lines.push_back( Vertex( Points[( i + 1 ) % Points.size()], {}, vecColor ) );

                if ( pOverlay->bFill && i >= 2 )
                {
                    for ( auto Point : { Points[0], Points[i - 1], Points[i] } )
                    {
                        auto Corner = Vertex( Point, {}, vecColor );
                        Corner.flOpacity = pOverlay->nOpacity / 100.0f;
                        Fill.push_back( Corner );
                    }
                }
            }
        }

        Upload( Device, Updates, Edges, Lines );
        Upload( Device, Updates, Faces, Fill );
        Selection = Bounds;
        pSource = pOverlay;
    }
};

template <typename Winding, typename Position, typename Emit>
void PolygonTriangles( const Winding &WindingValue, const Position &fnPosition, const Emit &fnEmitTriangle )
{
    if ( WindingValue.size() < 3 )
        return;

    const auto fnRenderPosition = [&]( const auto &Corner )
    {
        const auto P = fnPosition( Corner );

        return array{ float( P.dblX ), float( P.dblY ), float( P.dblZ ) };
    };

    const auto iFirst = std::size_t( std::ranges::min_element( WindingValue, {}, fnRenderPosition ) - WindingValue.begin() );
    const auto fnCorner = [&]( std::size_t iOffset )
    {
        return fnPosition( WindingValue[( iFirst + iOffset ) % WindingValue.size()] );
    };

    const auto Anchor = fnCorner( 0 );
    auto Previous = fnCorner( 1 );

    for ( std::size_t iLoopIndex = 2; iLoopIndex < WindingValue.size(); ++iLoopIndex )
    {
        const auto Next = fnCorner( iLoopIndex );
        fnEmitTriangle( Anchor, Previous, Next );
        Previous = Next;
    }
}

template <typename Emit>
void FaceTriangles( const CBrush &Brush, const BrushFace_t &Face, const Emit &fnEmitTriangle )
{
    PolygonTriangles( Face.Winding, [&]( std::size_t iIndex )
                      {
                          return Brush.Vertices()[iIndex];
                      },
                      fnEmitTriangle );
}

template <typename Emit>
void WaterTriangles( const CBrush &Brush, const BrushFace_t &Face, const Emit &fnEmitTriangle )
{
    vector<Vec3> WindingValue;

    for ( const auto iLoopIndex : Face.Winding )
        WindingValue.push_back( Brush.Vertices()[iLoopIndex] );

    const auto vecSize = Brush.Bounds().vecMaxs - Brush.Bounds().vecMins;
    const double dblStep = 32 * std::max( 1.0, std::ceil( std::max( { vecSize.dblX, vecSize.dblY, vecSize.dblZ } ) / 2048 ) );
    const auto fnSplit = [&]( auto &fnSelf, const vector<Vec3> &PolygonValue ) -> void
    {
        for ( auto pChannel : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            double dblLow = PolygonValue.front().*pChannel;
            double dblHigh = dblLow;

            for ( const auto vecP : PolygonValue )
            {
                dblLow = std::min( dblLow, vecP.*pChannel );
                dblHigh = std::max( dblHigh, vecP.*pChannel );
            }

            const double dblCut = dblStep * std::round( ( dblLow + dblHigh ) / ( 2 * dblStep ) );

            if ( dblCut - dblLow < 1 || dblHigh - dblCut < 1 )
                continue;

            vector<Vec3> Below;
            vector<Vec3> Above;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
            {
                const auto vecA = PolygonValue[iLoopIndex];
                const auto vecB = PolygonValue[( iLoopIndex + 1 ) % PolygonValue.size()];
                const double dblDa = vecA.*pChannel - dblCut;
                const double dblDb = vecB.*pChannel - dblCut;

                if ( dblDa <= 0 )
                    Below.push_back( vecA );

                if ( dblDa >= 0 )
                    Above.push_back( vecA );

                if ( ( dblDa < 0 && dblDb > 0 ) || ( dblDa > 0 && dblDb < 0 ) )
                {
                    auto vecPoint = vecA + ( vecB - vecA ) * ( dblDa / ( dblDa - dblDb ) );
                    vecPoint.*pChannel = dblCut;
                    Below.push_back( vecPoint );
                    Above.push_back( vecPoint );
                }
            }

            if ( Below.size() >= 3 && Above.size() >= 3 )
            {
                fnSelf( fnSelf, Below );
                fnSelf( fnSelf, Above );

                return;
            }
        }

        for ( std::size_t iLoopIndex = 2; iLoopIndex < PolygonValue.size(); ++iLoopIndex )
            fnEmitTriangle( PolygonValue[0], PolygonValue[iLoopIndex - 1], PolygonValue[iLoopIndex] );
    };

    fnSplit( fnSplit, WindingValue );
}

void PrepareTriangles( QRhi &Device, QRhiResourceUpdateBatch &Updates, BrushMesh_t &Mesh, ObjectID_t ID, const CBrush &Brush,
                       const std::set<FaceID_t> *pMask, BrushHighlight Highlight, const EntityAppearance_t &Appearance,
                       const std::shared_ptr<const QMap<QString, int>> &pTransparency, bool bTransparentTools, bool bTransparentNull,
                       bool bSky, bool bDirectionalShade, bool bMapLighting, const BakedLighting_t *pLighting,
                       bool bCurrentLighting )
{
    const bool bCurrentTiles = bCurrentLighting && !Mesh.pVertexPreview;
    const bool bTilesChanged = Mesh.bCurrentTileGeometry != bCurrentTiles &&
                               std::ranges::any_of( Mesh.Faces, []( const FaceDraw_t &Draw )
                                                    {
                                                        return Draw.TileMinimum.has_value();
                                                    } );
    Mesh.bCurrentTileGeometry = bCurrentTiles;

    if ( Mesh.Triangles.nCount && !bTilesChanged && Mesh.Highlight == Highlight && Mesh.Appearance == Appearance &&
         Mesh.bToolTransparency == bTransparentTools && Mesh.bNullTransparency == bTransparentNull && Mesh.pTransparency == pTransparency &&
         Mesh.bSky == bSky && Mesh.bDirectionalShade == bDirectionalShade &&
         Mesh.bMapLighting == bMapLighting )
        return;

    Mesh.Appearance = Appearance;
    Mesh.bToolTransparency = bTransparentTools;
    Mesh.bNullTransparency = bTransparentNull;
    Mesh.pTransparency = pTransparency;
    Mesh.bDirectionalShade = bDirectionalShade;
    Mesh.bMapLighting = bMapLighting;
    Mesh.bSky = bSky;
    Mesh.Highlight = Highlight;
    Mesh.Faces.clear();
    vector<SurfaceVertex_t> Triangles;
    const vector<LightChart_t> *pCharts = nullptr;

    if ( pLighting )
    {
        const auto Found = pLighting->Charts.find( ID );

        if ( Found != pLighting->Charts.end() )
            pCharts = &Found->second;
    }

    for ( std::size_t iIndex = 0; iIndex < Brush.Faces().size(); ++iIndex )
    {
        const auto &Face = Brush.Faces()[iIndex];
        const auto *pChart = pCharts && iIndex < pCharts->size() ? &( *pCharts )[iIndex] : nullptr;
        const bool bTiled = bMapLighting && IsTiledMaterial( Face.Texture.strName );
        const auto vecN = Face.Plane.vecNormal;
        const float flLight = float( bDirectionalShade ? std::clamp( 0.74 + Dot( vecN, { -0.16, -0.21, 0.26 } ), 0.38, 1.0 ) : 1 ) *
                              ( pMask && pMask->contains( { ID, iIndex } ) ? -1.0f : 1.0f );
        const auto strName = QString::fromStdString( Face.Texture.strName ).toCaseFolded();
        const auto Tool = GetToolMaterial( strName );
        const bool bEnvironment = bSky && strName == "sky";
        const bool bWaves = strName.startsWith( '!' ) || strName.startsWith( '*' );
        const bool bScroll = strName.startsWith( "scroll" );
        const bool bFade = Tool == ToolMaterial::Null ? bTransparentNull : bTransparentTools;
        int nTransparency = 0;

        if ( bFade )
            nTransparency = pTransparency ? pTransparency->value( strName ) : ( Tool == ToolMaterial::None ? 0 : 65 );

        const auto vecTint = Appearance.iMode == 1 ? Appearance.vecColor : Vec3{ 1, 1, 1 };
        const auto flOpacity = float( std::max( EntityAppearance_t::MINIMUM_OPACITY, Appearance.dblAmount ) * ( 100 - nTransparency ) / 100.0 );
        const quint32 iSurfaceFlags = static_cast<quint32>( Highlight ) | ( bEnvironment ? 64u : 0u ) |
                                      ( strName.startsWith( '{' ) ? 2048u | ( Appearance.iMode == 4 ? 128u : 0u ) : 0u ) |
                                      ( Appearance.iMode == 1 ? 256u : 0u ) | ( bWaves ? 512u : 0u ) |
                                      ( bMapLighting && strName != "sky" && Tool == ToolMaterial::None ? 1024u : 0u ) |
                                      ( vecN.dblY != 0 || vecN.dblZ != 0 ? 1u : 0u ) |
                                      ( vecN.dblX != 0 || vecN.dblZ != 0 ? 2u : 0u ) |
                                      ( vecN.dblX != 0 || vecN.dblY != 0 ? 4u : 0u );
        const auto fnTriangle = [&]( Vec3 vecAnchor, Vec3 vecB, Vec3 vecC )
        {
            const Vec3 vecOrigin{ std::round( vecAnchor.dblX ), std::round( vecAnchor.dblY ), std::round( vecAnchor.dblZ ) };

            for ( const auto vecP : { vecAnchor, vecB, vecC } )
            {
                const auto vecTexels = Face.Texture.Texels( vecP );
                const auto vecOffset = vecP - vecOrigin;
                const auto vecUV = pLighting ? pLighting->Coordinates( pChart, vecP ) : Vec2_t{};
                Triangles.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) },
                                       { float( vecTexels.dblX ), float( vecTexels.dblY ) },
                                       flLight,
                                       { float( vecOffset.dblX ), float( vecOffset.dblY ), float( vecOffset.dblZ ) },
                                       iSurfaceFlags,
                                       { float( vecTint.dblX ), float( vecTint.dblY ), float( vecTint.dblZ ), flOpacity },
                                       bScroll ? float( Appearance.dblConveyor ) : 0.0f,
                                       { float( vecUV.dblX ), float( vecUV.dblY ), bWaves ? float( Appearance.dblWaveHeight ) : 0.0f } } );
            }
        };

        const auto fnFinishDraw = [&]( quint32 iFirst, std::optional<Vec2_t> TileMinimum )
        {
            const auto nCount = quint32( Triangles.size() ) - iFirst;

            if ( !Mesh.Faces.empty() && Mesh.Faces.back().strMaterial == strName && Mesh.Faces.back().TileMinimum == TileMinimum )
                Mesh.Faces.back().nCount += nCount;
            else
                Mesh.Faces.push_back( { strName, iFirst, nCount, Tool, nTransparency, TileMinimum } );
        };

        if ( bTiled && bCurrentTiles && pChart && pChart->pMaterialTiles )
        {
            for ( const auto &Surface : *pChart->pMaterialTiles )
            {
                const auto iFirst = quint32( Triangles.size() );
                PolygonTriangles( Surface.Winding, [&]( Vec3 vecP )
                                  {
                                      return Mesh.Posed ? Mesh.Motion->Apply( vecP ) : vecP;
                                  },
                                  fnTriangle );
                fnFinishDraw( iFirst, Surface.vecMinimumTexels );
            }
        }
        else
        {
            const auto iFirst = quint32( Triangles.size() );

            if ( bWaves && Appearance.dblWaveHeight != 0 )
                WaterTriangles( Brush, Face, fnTriangle );
            else
                FaceTriangles( Brush, Face, fnTriangle );

            fnFinishDraw( iFirst, bTiled ? std::optional( FaceTextureMinimum( Brush, Face ) ) : std::nullopt );
        }
    }

    Upload( Device, Updates, Mesh.Triangles, Triangles );
}

Vec3 OrthographicBrushColor( const CDocument &Document, const ViewState_t &State, ObjectID_t ID )
{
    const auto fnRGB = []( MapColor Color ) -> Vec3
    {
        return { Color[0] / 255.0, Color[1] / 255.0, Color[2] / 255.0 };
    };

    if ( const auto Owner = Document.OwnerOf( ID ) )
    {
        if ( State.pBrushEntityColors )
        {
            const auto Color = State.pBrushEntityColors->find( *Owner );

            if ( Color != State.pBrushEntityColors->end() )
                return fnRGB( Color->second );
        }

        return fnRGB( { 220, 30, 220 } );
    }

    if ( State.Preferences.Colors.Values[ViewColors_t::World].isValid() && !State.VISGroupMembers.contains( ID ) )
        return State.Preferences.Colors.RGB( ViewColors_t::World, {} );

    if ( !State.Preferences.bVISGroupColors )
        return State.Preferences.bWhiteOnBlack ? Vec3{ 1, 1, 1 } : Vec3{ 0, 0, 0 };

    if ( State.VISGroupMembers.contains( ID ) )
    {
        if ( State.pVISGroupColors )
        {
            const auto Color = State.pVISGroupColors->find( ID );

            if ( Color != State.pVISGroupColors->end() )
                return Color->second;
        }

        return State.Preferences.bWhiteOnBlack ? Vec3{ 0.25, 0.88, 0.46 } : Vec3{ 0.0, 0.48, 0.19 };
    }

    return fnRGB( Document.BrushOutlineColor( ID ) );
}

void AppendEdges( const CBrush &Brush, Vec3 vecColor, std::optional<Vec3> VertexColor, bool bCenterMark,
                  const ViewPreferences_t &Prefs, vector<Vertex_t> &Edges )
{
    std::set<std::pair<std::size_t, std::size_t>> VisibleEdges;
    const bool bAllFaces = Prefs.bShowNullFaces && Prefs.bShowHintSkip;

    for ( const auto &Face : Brush.Faces() )
    {
        if ( !VisibleMaterialFace( Face, Prefs ) )
            continue;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
        {
            const auto iA = Face.Winding[iLoopIndex];
            const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

            if ( bAllFaces ? iA < iB : VisibleEdges.emplace( std::min( iA, iB ), std::max( iA, iB ) ).second )
            {
                Edges.push_back( Vertex( Brush.Vertices()[iA], {}, vecColor ) );
                Edges.push_back( Vertex( Brush.Vertices()[iB], {}, vecColor ) );
            }
        }
    }

    if ( VertexColor )
    {
        for ( const auto &vecPosition : Brush.Vertices() )
        {
            Edges.push_back( Vertex( vecPosition, { -2.5, 0 }, *VertexColor ) );
            Edges.push_back( Vertex( vecPosition, { 2.5, 0 }, *VertexColor ) );
            Edges.push_back( Vertex( vecPosition, { 0, -2.5 }, *VertexColor ) );
            Edges.push_back( Vertex( vecPosition, { 0, 2.5 }, *VertexColor ) );
        }
    }

    if ( bCenterMark )
    {
        const auto vecCenter = ( Brush.Bounds().vecMins + Brush.Bounds().vecMaxs ) * 0.5;
        const Vec3 vecGray{ 0.5, 0.5, 0.5 };

        for ( const auto vecOffset : { Vec2_t{ -3, -3 }, Vec2_t{ 3, 3 }, Vec2_t{ -3, 3 }, Vec2_t{ 3, -3 } } )
            Edges.push_back( Vertex( vecCenter, vecOffset, vecGray ) );
    }
}

void PrepareEdges( QRhi &Device, QRhiResourceUpdateBatch &Updates, BrushMesh_t &Mesh, const CBrush &Brush,
                   Vec3 vecColor, std::optional<Vec3> VertexColor, bool bCenterMark, const ViewPreferences_t &Prefs )
{
    if ( Mesh.Edges.nCount && Mesh.vecLineColor == vecColor && Mesh.VertexColor == VertexColor &&
         Mesh.bCenterMark == bCenterMark && Mesh.bShowNullEdges == Prefs.bShowNullFaces && Mesh.bShowSolidHintEdges == Prefs.bShowHintSkip )
        return;

    vector<Vertex_t> Edges;
    AppendEdges( Brush, vecColor, VertexColor, bCenterMark, Prefs, Edges );
    Upload( Device, Updates, Mesh.Edges, Edges );
    Mesh.vecLineColor = vecColor;
    Mesh.bShowNullEdges = Prefs.bShowNullFaces;
    Mesh.bShowSolidHintEdges = Prefs.bShowHintSkip;
    Mesh.VertexColor = VertexColor;
    Mesh.bCenterMark = bCenterMark;
}

// Peter: A camera marker or animated model can repaint all three 2D panes. Keep
// unchanged world-space lines in batches and draw selected brushes separately.
struct OrthoBrushLayer_t
{
    static constexpr std::size_t BRUSHES_PER_BATCH = 128;

    std::map<std::uint64_t, Stream_t> Batches;
    std::set<ObjectID_t> Selection;
    std::set<ObjectID_t> Hidden;
    std::set<ObjectID_t> VISGroupMembers;
    std::shared_ptr<const std::map<ObjectID_t, Vec3>> pVISGroupColors;
    std::shared_ptr<const BrushEntityColors> pEntityColors;
    array<bool, 3> Options{};
    QColor WorldColor;

    void Invalidate( ObjectID_t ID )
    {
        Batches.erase( ID.nNumber / BRUSHES_PER_BATCH );
    }

    void Update( QRhi &Device, QRhiResourceUpdateBatch &Updates, const CDocument &Document, const ViewState_t &State,
                 std::optional<Vec3> VertexColor )
    {
        const auto &Prefs = State.Preferences;
        const array Current{ Prefs.bDrawVertices, Prefs.bWhiteOnBlack, Prefs.bVISGroupColors };

        if ( Options != Current || WorldColor != Prefs.Colors.Values[ViewColors_t::World] || pVISGroupColors != State.pVISGroupColors || pEntityColors != State.pBrushEntityColors ||
             VISGroupMembers != State.VISGroupMembers || Hidden != State.HiddenBrushes )
        {
            Batches.clear();
            Options = Current;
            WorldColor = Prefs.Colors.Values[ViewColors_t::World];
            pVISGroupColors = State.pVISGroupColors;
            pEntityColors = State.pBrushEntityColors;
            VISGroupMembers = State.VISGroupMembers;
            Hidden = State.HiddenBrushes;
        }

        if ( Selection != State.SelectionValue )
        {
            for ( auto ID : Selection )
                Invalidate( ID );

            for ( auto ID : State.SelectionValue )
                Invalidate( ID );

            Selection = State.SelectionValue;
        }

        const auto &Brushes = Document.Brushes();
        vector<Vertex_t> Lines;

        for ( auto It = Brushes.begin(); It != Brushes.end(); )
        {
            const auto ID = It->first;
            const auto iBatch = ID.nNumber / BRUSHES_PER_BATCH;
            auto [Batch, bAdded] = Batches.try_emplace( iBatch );
            const auto End = Brushes.upper_bound( { ID.iDocumentID, iBatch * BRUSHES_PER_BATCH + ( BRUSHES_PER_BATCH - 1 ) } );

            if ( bAdded )
            {
                Lines.clear();

                for ( auto Item = It; Item != End; ++Item )
                {
                    const auto &[BrushID, Brush] = *Item;

                    if ( !Selection.contains( BrushID ) && VisibleViewportBrush( State, BrushID, Brush ) )
                        AppendEdges( Brush, OrthographicBrushColor( Document, State, BrushID ), VertexColor, true, Prefs, Lines );
                }

                Upload( Device, Updates, Batch->second, Lines );
            }

            It = End;
        }
    }
};

QImage MissingMaterial()
{
    QImage Pattern( 64, 64, QImage::Format_RGBA8888 );

    for ( int iY = 0; iY < Pattern.height(); ++iY )
        for ( int iX = 0; iX < Pattern.width(); ++iX )
            Pattern.setPixelColor( iX, iY, ( ( iX / 16 ) ^ ( iY / 16 ) ) & 1 ? QColor( 207, 63, 180 ) : QColor( 58, 31, 64 ) );

    return Pattern;
}

void OutlinedGrip( Vec3 vecPosition, Vec3 vecFill, qreal dblRatio, vector<Vertex_t> &Handles, bool bDiamond = false )
{
    const auto fnGrip = [&]( double dblRadius, Vec3 vecColor )
    {
        const double dblPoint = dblRadius * 1.5;
        const array<Vec2_t, 4> Corners = bDiamond
                                             ? array<Vec2_t, 4>{ { { 0, -dblPoint }, { dblPoint, 0 }, { 0, dblPoint }, { -dblPoint, 0 } } }
                                             : array<Vec2_t, 4>{ { { -dblRadius, -dblRadius }, { dblRadius, -dblRadius }, { dblRadius, dblRadius }, { -dblRadius, dblRadius } } };

        for ( const int iCorner : { 0, 1, 2, 0, 2, 3 } )
        {
            auto V = Vertex( vecPosition, Corners[iCorner], vecColor );

            if ( !bDiamond )
                V.flGripPixels = float( qRound( 2 * dblRadius * dblRatio ) );

            Handles.push_back( V );
        }
    };

    fnGrip( VERTEX_GRIP_DIAMETER * 0.5, { 0, 0, 0 } );
    fnGrip( 3.5, vecFill );
}

void SelectionGizmo( const CDocument &Document, const ViewState_t &State, QSize Size, bool bYUp, vector<Vertex_t> &Vertices )
{
    const auto Camera = State.vecCameraPosition + State.CameraForward() * 32;
    const auto vecPivot = ( State.Overlay.CameraBox || !State.CandidateOutline.empty() ) ? Vec3{ Camera.x(), Camera.y(), Camera.z() } : *State.Overlay.GizmoPivot;
    constexpr Vec3 Border{ 0.06, 0.06, 0.06 };

    const auto fnVertex = [&]( QPointF Pixel, Vec3 vecColor, float flOpacity = 1 )
    {
        auto V = Vertex( vecPivot, { Pixel.x(), bYUp ? -Pixel.y() : Pixel.y() }, vecColor );
        V.flOpacity = flOpacity;

        return V;
    };

    const auto fnTriangle = [&]( QPointF A, QPointF B, QPointF C, Vec3 vecColor, float flOpacity = 1 )
    {
        for ( const auto Pixel : { A, B, C } )
            Vertices.push_back( fnVertex( Pixel, vecColor, flOpacity ) );
    };

    const auto fnSegment = [&]( QPointF A, QPointF B, double dblWidth, Vec3 vecColor )
    {
        const auto Delta = B - A;
        const auto Across = QPointF( -Delta.y(), Delta.x() ) * ( 0.5 * dblWidth / QLineF( A, B ).length() );
        fnTriangle( A + Across, A - Across, B + Across, vecColor );
        fnTriangle( B + Across, A - Across, B - Across, vecColor );
    };

    if ( !State.CandidateOutline.empty() )
    {
        const QPointF Center( Size.width() * 0.5, Size.height() * 0.5 );

        for ( const auto &Line : State.CandidateOutline )
            fnSegment( Line.p1() - Center, Line.p2() - Center, 2, { 1, 0.82, 0.12 } );

        return;
    }

    if ( State.Overlay.CameraBox )
    {
        const auto Box = *State.Overlay.CameraBox;
        const auto Area = Box.normalized().translated( -Size.width() * 0.5, -Size.height() * 0.5 );
        const Vec3 vecTint = State.Overlay.bEnclose ? Vec3{ 0.2, 0.75, 1 } : Vec3{ 0.3, 1, 0.52 };
        fnTriangle( Area.topLeft(), Area.topRight(), Area.bottomRight(), vecTint, 0.12f );
        fnTriangle( Area.topLeft(), Area.bottomRight(), Area.bottomLeft(), vecTint, 0.12f );

        if ( !Area.isEmpty() )
        {
            fnSegment( Area.topLeft(), Area.topRight(), 1.5, vecTint );
            fnSegment( Area.topRight(), Area.bottomRight(), 1.5, vecTint );
            fnSegment( Area.bottomRight(), Area.bottomLeft(), 1.5, vecTint );
            fnSegment( Area.bottomLeft(), Area.topLeft(), 1.5, vecTint );
        }

        return;
    }

    auto Gizmos = State.GizmoHandles( Document, Size );
    const bool bRings = State.Overlay.GizmoModeValue == GizmoMode::Rotate;

    if ( bRings )
    {
        // Peter: Draw the highlighted ring last at crossings.
        const auto Active = std::find_if( Gizmos.begin(), Gizmos.end(), [&]( const auto &Handle )
                                          {
                                              return Handle.Kind == State.Overlay.Highlight;
                                          } );

        if ( Active != Gizmos.end() )
            std::rotate( Active, Active + 1, Gizmos.end() );
    }

    for ( const auto &Handle : Gizmos )
    {
        const bool bActive = Handle.Kind == State.Overlay.Highlight;
        Vec3 vecColor{ 0.18, 0.52, 1 };

        if ( bActive )
            vecColor = { 1, 0.9, 0.05 };
        else if ( Handle.Kind == GizmoHandle::X || Handle.Kind == GizmoHandle::YZ )
            vecColor = { 1, 0.22, 0.19 };
        else if ( Handle.Kind == GizmoHandle::Y || Handle.Kind == GizmoHandle::XZ )
            vecColor = { 0.2, 0.95, 0.32 };

        const auto &Points = Handle.Polygon;

        if ( bRings || Handle.dblDepthRadius > 0 )
        {
            // Peter: Join the projected segments across a coloured core, dark outline and soft outer edge.
            const int nPoints = int( Points.size() );
            array<Vertex_t, 6> Previous{};
            Vertices.reserve( Vertices.size() + 30 * nPoints );

            for ( int i = 0; i <= nPoints; ++i )
            {
                const auto Center = Points[i % nPoints];
                const auto Tangent = Points[( i + 1 ) % nPoints] - Points[( i + nPoints - 1 ) % nPoints];
                const auto Across = QPointF( -Tangent.y(), Tangent.x() ) / std::max( 1e-8, std::hypot( Tangent.x(), Tangent.y() ) );
                const array Section{
                    fnVertex( Center - Across * 3.4, Border, 0 ),
                    fnVertex( Center - Across * 2.4, Border ),
                    fnVertex( Center - Across * 1.4, vecColor ),
                    fnVertex( Center + Across * 1.4, vecColor ),
                    fnVertex( Center + Across * 2.4, Border ),
                    fnVertex( Center + Across * 3.4, Border, 0 ) };

                if ( i > 0 )
                {
                    for ( std::size_t j = 1; j < Section.size(); ++j )
                    {
                        Vertices.insert( Vertices.end(), { Previous[j - 1], Previous[j], Section[j],
                                                           Previous[j - 1], Section[j], Section[j - 1] } );
                    }
                }

                Previous = Section;
            }

            continue;
        }

        if ( State.Overlay.GizmoModeValue == GizmoMode::Scale )
        {
            if ( Handle.Kind == GizmoHandle::Uniform && !bActive )
                vecColor = { 0.94, 0.94, 0.94 };

            if ( !Handle.Shaft.isNull() )
            {
                fnSegment( Handle.Shaft.p1(), Handle.Shaft.p2(), 6, Border );
                fnSegment( Handle.Shaft.p1(), Handle.Shaft.p2(), 3.5, vecColor );
            }

            fnTriangle( Points[0], Points[1], Points[2], vecColor );
            fnTriangle( Points[0], Points[2], Points[3], vecColor );

            for ( int i = 0; i < 4; ++i )
                fnSegment( Points[i], Points[( i + 1 ) % 4], 2, Border );

            continue;
        }

        if ( Handle.Shaft.isNull() )
        {
            const float flOpacity = bActive ? 0.55f : 0.3f;
            fnTriangle( Points[0], Points[1], Points[2], vecColor, flOpacity );
            fnTriangle( Points[0], Points[2], Points[3], vecColor, flOpacity );

            for ( int i = 0; i < 4; ++i )
                fnSegment( Points[i], Points[( i + 1 ) % 4], 4, Border );

            for ( int i = 0; i < 4; ++i )
                fnSegment( Points[i], Points[( i + 1 ) % 4], 1.8, vecColor );

            continue;
        }

        fnSegment( Handle.Shaft.p1(), Handle.Shaft.p2(), 6, Border );

        for ( int i = 0; i < 3; ++i )
            fnSegment( Points[i], Points[( i + 1 ) % 3], 2.5, Border );

        fnSegment( Handle.Shaft.p1(), Handle.Shaft.p2(), 3.5, vecColor );
        fnTriangle( Points[0], Points[1], Points[2], vecColor );
    }

    if ( State.Overlay.GizmoModeValue == GizmoMode::Pivot && !Gizmos.empty() )
    {
        constexpr Vec3 White{ 1, 1, 1 };
        fnSegment( { -11, 0 }, { 11, 0 }, 5, Border );
        fnSegment( { 0, -11 }, { 0, 11 }, 5, Border );
        fnSegment( { -10, 0 }, { 10, 0 }, 2, White );
        fnSegment( { 0, -10 }, { 0, 10 }, 2, White );
        fnSegment( { -3, 0 }, { 3, 0 }, 6, Border );
        fnSegment( { -1.5, 0 }, { 1.5, 0 }, 3, { 1, 0.9, 0.05 } );
    }
}

constexpr Vec3 MOVE_ORIGIN_COLOR{ 1, 0.06, 0.06 };

bool MovingSelection( const EditOverlay_t &Edit )
{
    if ( !Edit.bDragging || !Edit.Transform || *Edit.Transform == BrushTransform_t{} )
        return false;

    if ( Edit.DragFace || ( Edit.GizmoModeValue != GizmoMode::Move && Edit.Highlight != GizmoHandle::None ) )
        return true;

    return *Edit.Transform == BrushTransform_t::Translation( Edit.Transform->vecOffset );
}

// Peter: Expand real edges in logical pixels without relying on wide-line support.
void CameraEdge( const ViewState_t &State, QSize Size, bool bYUp, Vec3 vecA, Vec3 vecB, Vec3 vecColor,
                 double dblHalfWidth, vector<Vertex_t> &Vertices )
{
    const auto A = State.HandleScreenPosition( vecA, Size );
    const auto B = State.HandleScreenPosition( vecB, Size );

    if ( !A || !B )
        return;

    const auto Dir = *B - *A;
    const double dblLength = std::hypot( Dir.x(), Dir.y() );

    if ( dblLength < 1e-5 )
        return;

    const double dblX = -dblHalfWidth * Dir.y() / dblLength;
    const double dblY = ( bYUp ? -dblHalfWidth : dblHalfWidth ) * Dir.x() / dblLength;
    const auto A1 = Vertex( vecA, { dblX, dblY }, vecColor );
    const auto A2 = Vertex( vecA, { -dblX, -dblY }, vecColor );
    const auto B1 = Vertex( vecB, { dblX, dblY }, vecColor );
    const auto B2 = Vertex( vecB, { -dblX, -dblY }, vecColor );
    Vertices.insert( Vertices.end(), { A1, A2, B1, B1, A2, B2 } );
}

void TrainGeometry( const CDocument &Document, const ViewState_t &State, vector<Vertex_t> &Draft, vector<Vertex_t> &Lines )
{
    const auto &Preview = *State.pTrainPreview;
    const auto fnLine = [&]( Vec3 A, Vec3 B, Vec3 Color )
    {
        Lines.push_back( Vertex( A, {}, Color ) );
        Lines.push_back( Vertex( B, {}, Color ) );
    };

    for ( std::size_t i = 1; i < Preview.Route.size(); ++i )
        fnLine( Preview.Route[i - 1], Preview.Route[i], { 0.6, 1, 0.25 } );

    const auto fnBody = [&]( const CBrush &Brush )
    {
        for ( const auto &Face : Brush.Faces() )
        {
            const auto &Winding = Face.Winding;
            const auto fnPosition = [&]( std::size_t i )
            {
                return Preview.Pose.Apply( Brush.Vertices()[Winding[i]] );
            };

            for ( std::size_t i = 0; i < Winding.size(); ++i )
                fnLine( fnPosition( i ), fnPosition( ( i + 1 ) % Winding.size() ), { 1, 0.8, 0.22 } );

            if ( State.ProjectionValue != Projection::Camera )
                continue;

            for ( std::size_t i = 2; i < Winding.size(); ++i )
            {
                for ( auto P : { fnPosition( 0 ), fnPosition( i - 1 ), fnPosition( i ) } )
                {
                    auto V = Vertex( P, {}, { 1, 0.65, 0.15 } );
                    V.flOpacity = 0.28f;
                    Draft.push_back( V );
                }
            }
        }
    };

    if ( Preview.Proxy )
        fnBody( *Preview.Proxy );

    for ( auto ID : Preview.Brushes )
        if ( const auto pBrush = Document.FindBrush( ID ); pBrush && VisibleViewportBrush( State, ID, *pBrush ) )
            fnBody( *pBrush );
}

void EditingGeometry( const CDocument &Document, const ViewState_t &State, QSize Size, qreal dblRatio, bool bYUp, vector<Vertex_t> &Draft,
                      vector<Vertex_t> &Lines, vector<Vertex_t> &Handles )
{
    const auto &Edit = State.Overlay;

    if ( Edit.BlockGuide )
    {
        const auto &Frame = *Edit.BlockGuide;
        const auto vecAt = Frame.vecOffset;
        const double dblSpan = std::clamp( double( State.SnapStep() ), 16.0, 64.0 );
        const auto vecX = Frame.vecXAxis * dblSpan;
        const auto vecY = Frame.vecYAxis * dblSpan;

        for ( double dblSign : { -1.0, 1.0 } )
        {
            const auto vecA = vecAt + vecX * dblSign;
            const auto vecB = vecAt + vecY * dblSign;
            CameraEdge( State, Size, bYUp, vecA - vecY, vecA + vecY, { 0.27, 0.86, 1 }, dblRatio, Handles );
            CameraEdge( State, Size, bYUp, vecB - vecX, vecB + vecX, { 0.27, 0.86, 1 }, dblRatio, Handles );
        }
    }

    if ( Edit.BlockSnap )
        OutlinedGrip( Edit.BlockSnap->vecPosition, { 1, 0.9, 0.15 }, dblRatio, Handles, Edit.BlockSnap->bEdge );

    if ( !Edit.Bounds || Edit.KindValue == OverlayKind::None )
        return;

    const bool bCamera = State.ProjectionValue == Projection::Camera;
    const bool bSelected = Edit.KindValue == OverlayKind::Selection;
    const Vec3 vecOutline = bCamera || State.Preferences.bWhiteOnBlack ? Vec3{ 1, 1, 1 } : Vec3{ 0, 0, 0 };
    const auto BoundsFace = bCamera && Edit.Grip ? Edit.Grip->Face : std::nullopt;
    const Vec3 vecColor = BoundsFace          ? Vec3{ 0.12, 0.95, 1.0 }
                          : Edit.bCameraBlock ? Vec3{ 70.0 / 255, 220.0 / 255, 1 }
                                              : vecOutline;
    const auto fnAddLine = [&]( Vec3 vecA, Vec3 vecB, bool bDashed )
    {
        Vertex_t First = Vertex( vecA, {}, vecColor );
        Vertex_t Last = Vertex( vecB, {}, vecColor );

        if ( bDashed && !bCamera )
        {
            const auto vecDisplacement = vecB - vecA;
            const QVector3D vecD( float( vecDisplacement.dblX ), float( vecDisplacement.dblY ), float( vecDisplacement.dblZ ) );
            First.flDash = 0;
            Last.flDash = float( State.dblZoom * std::hypot( QVector3D::dotProduct( vecD, State.RightAxis() ), QVector3D::dotProduct( vecD, State.UpAxis() ) ) / 8.0 );

            if ( Last.flDash == 0 )
                return;
        }

        Lines.push_back( First );
        Lines.push_back( Last );
    };

    if ( !bSelected )
    {
        const bool bLocal = Edit.DraftFrame && Edit.GridBounds;
        const auto fnCorner = [&]( int iMask )
        {
            const auto &[vecLo, vecHi] = bLocal ? *Edit.GridBounds : *Edit.Bounds;
            const Vec3 vecPoint{ iMask & 1 ? vecHi.dblX : vecLo.dblX, iMask & 2 ? vecHi.dblY : vecLo.dblY, iMask & 4 ? vecHi.dblZ : vecLo.dblZ };

            return bLocal ? Edit.DraftFrame->Apply( vecPoint ) : vecPoint;
        };

        const bool bFootprint = Edit.bCameraBlock && bLocal && Edit.GridBounds->vecMins.dblZ == Edit.GridBounds->vecMaxs.dblZ;
        if ( State.pGeometryOverlay && !State.pGeometryOverlay->PrimitiveTriangles.empty() )
        {
            for ( auto Point : State.pGeometryOverlay->PrimitiveTriangles )
            {
                auto V = Vertex( Point, {}, { 50.0 / 255, 185.0 / 255, 235.0 / 255 } );
                V.flOpacity = 0.35f;
                Draft.push_back( V );
            }
        }
        else if ( Edit.bCameraBlock && bLocal && bCamera )
        {
            constexpr Vec3 FILL{ 50.0 / 255, 185.0 / 255, 235.0 / 255 };
            constexpr int FACES[][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 3, 7, 5 } };

            for ( int i = 0; i < ( bFootprint ? 1 : 6 ); ++i )
            {
                for ( int j : { 0, 1, 2, 0, 2, 3 } )
                {
                    auto V = Vertex( fnCorner( FACES[i][j] ), {}, FILL );
                    V.flOpacity = 45.0f / 255;
                    Draft.push_back( V );
                }
            }
        }

        const int nCorners = bFootprint ? 4 : 8;

        for ( int iLoopIndex = 0; iLoopIndex < nCorners; ++iLoopIndex )
            for ( int iBit = 1; iBit < nCorners; iBit *= 2 )
                if ( !( iLoopIndex & iBit ) )
                {
                    const auto vecA = fnCorner( iLoopIndex );
                    const auto vecB = fnCorner( iLoopIndex | iBit );

                    if ( !Edit.bCameraBlock || !bCamera )
                    {
                        fnAddLine( vecA, vecB, !Edit.bCameraBlock );

                        continue;
                    }

                    CameraEdge( State, Size, bYUp, vecA, vecB, vecColor, 0.75, Draft );
                }
    }
    else if ( Edit.Transform && !Edit.bDuplicate )
    {
        for ( auto ID : State.SelectionValue )
        {
            const auto *pBrush = Document.FindBrush( ID );

            if ( !pBrush || State.HiddenBrushes.contains( ID ) )
                continue;

            for ( const auto &Face : pBrush->Faces() )
                for ( std::size_t iLoopIndex = 0; iLoopIndex < Face.Winding.size(); ++iLoopIndex )
                {
                    const auto iA = Face.Winding[iLoopIndex];
                    const auto iB = Face.Winding[( iLoopIndex + 1 ) % Face.Winding.size()];

                    if ( iA >= iB )
                        continue;

                    const auto vecA = pBrush->Vertices()[iA];
                    const auto vecB = pBrush->Vertices()[iB];

                    if ( MovingSelection( Edit ) )
                    {
                        Lines.push_back( Vertex( vecA, {}, MOVE_ORIGIN_COLOR ) );
                        Lines.push_back( Vertex( vecB, {}, MOVE_ORIGIN_COLOR ) );
                    }
                    else
                    {
                        fnAddLine( Edit.Transform->Apply( vecA ), Edit.Transform->Apply( vecB ), false );
                    }
                }
        }
    }

    if ( State.ShowBounds() && !Edit.bDragging )
    {
        const auto &[vecLo, vecHi] = Edit.GridBounds ? *Edit.GridBounds : *Edit.Bounds;
        const auto Basis = Edit.GridBounds ? Edit.GizmoBasis : BrushTransform_t{};

        for ( int i = 0; i < 8; ++i )
        {
            const Vec3 vecAt{ i & 1 ? vecHi.dblX : vecLo.dblX, i & 2 ? vecHi.dblY : vecLo.dblY, i & 4 ? vecHi.dblZ : vecLo.dblZ };

            for ( const auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                if ( vecAt.*pAxis != vecLo.*pAxis )
                    continue;

                auto vecTo = vecAt;
                vecTo.*pAxis = vecHi.*pAxis;
                Lines.push_back( Vertex( Basis.Apply( vecAt ), {}, { 0.18, 0.78, 0.95 } ) );
                Lines.push_back( Vertex( Basis.Apply( vecTo ), {}, { 0.18, 0.78, 0.95 } ) );
            }
        }
    }

    if ( BoundsFace )
    {
        const auto fnCorner = [&]( int iX, int iY )
        {
            const auto vecPoint = BoundsFace->Position( iX, iY );

            return Edit.DragFace && Edit.Transform ? Edit.Transform->Apply( vecPoint ) : vecPoint;
        };

        for ( int i : { -1, 1 } )
        {
            CameraEdge( State, Size, bYUp, fnCorner( i, -1 ), fnCorner( i, 1 ), vecColor, 1.15, Handles );
            CameraEdge( State, Size, bYUp, fnCorner( -1, i ), fnCorner( 1, i ), vecColor, 1.15, Handles );
        }
    }

    for ( const auto &Handle : State.EditHandles( Size ) )
    {
        if ( bCamera && Edit.Grip && QLineF( Edit.Grip->Center, Handle.Center ).length() < 3 )
            continue;

        auto vecAt = Handle.vecPosition;

        if ( !bCamera )
        {
            const auto vecCenter = State.WorldAt( Handle.Center, Size );
            vecAt = { vecCenter.x(), vecCenter.y(), vecCenter.z() };
        }

        if ( Edit.Handles == HandleMode::Rotate )
        {
            constexpr int SEGMENTS = 12;
            Vec2_t vecPrevious{ 3, 0 };

            for ( int iLoopIndex = 1; iLoopIndex <= SEGMENTS; ++iLoopIndex )
            {
                const double dblAngle = 2 * std::numbers::pi * iLoopIndex / SEGMENTS;
                const Vec2_t vecNext{ 3 * std::cos( dblAngle ), 3 * std::sin( dblAngle ) };
                Handles.push_back( Vertex( vecAt, {}, vecColor ) );
                Handles.push_back( Vertex( vecAt, vecPrevious, vecColor ) );
                Handles.push_back( Vertex( vecAt, vecNext, vecColor ) );
                vecPrevious = vecNext;
            }
        }
        else if ( bSelected )
        {
            OutlinedGrip( vecAt, { 1, 1, 1 }, dblRatio, Handles );
        }
        else
        {
            for ( const auto vecOffset : { Vec2_t{ -2.5, -2.5 }, Vec2_t{ 2.5, -2.5 }, Vec2_t{ 2.5, 2.5 },
                                           Vec2_t{ -2.5, -2.5 }, Vec2_t{ 2.5, 2.5 }, Vec2_t{ -2.5, 2.5 } } )
                Handles.push_back( Vertex( vecAt, vecOffset, vecColor ) );
        }
    }
}

void ClipNumber( Vec3 vecPoint, int nPoint, double dblScale, bool bYUp, vector<Vertex_t> &Handles )
{
    const auto fnRect = [&]( int x, int y, int w, int h, Vec3 vecColor )
    {
        for ( auto Pixel : { QPoint( x, y ), QPoint( x + w, y ), QPoint( x + w, y + h ), QPoint( x, y ), QPoint( x + w, y + h ), QPoint( x, y + h ) } )
            Handles.push_back( Vertex( vecPoint, { Pixel.x() * dblScale, Pixel.y() * ( bYUp ? -dblScale : dblScale ) }, vecColor ) );
    };

    fnRect( 6, -12, 10, 14, { 0.06, 0.06, 0.06 } );
    constexpr Vec3 WHITE{ 1, 1, 1 };

    if ( nPoint == 1 )
        fnRect( 10, -10, 2, 10, WHITE );
    else
    {
        for ( int y : { -10, -6, -2 } )
            fnRect( 8, y, 6, 2, WHITE );

        fnRect( 12, -8, 2, 2, WHITE );
        fnRect( nPoint == 2 ? 8 : 12, -4, 2, 2, WHITE );
    }
}

void GeometryToolOverlay( const GeometryOverlay_t *pOverlay, bool bCamera, vector<Vertex_t> &Lines,
                          vector<Vertex_t> &Handles, const ViewColors_t &Colors, qreal dblVertexGripScale = 0 )
{
    if ( !pOverlay )
        return;

    if ( !bCamera || dblVertexGripScale == 0 || pOverlay->VertexScaleOrigin )
    {
        for ( const auto &Line : pOverlay->Lines )
        {
            const auto vecColor = Line.bClipPlane ? Colors.RGB( ViewColors_t::Clip, Line.vecColor ) : Line.vecColor;
            Lines.push_back( Vertex( Line.vecStart, {}, vecColor ) );
            Lines.push_back( Vertex( Line.vecEnd, {}, Line.EndColor.value_or( vecColor ) ) );
        }
    }

    if ( bCamera && dblVertexGripScale == 0 )
        return;

    for ( const auto &Handle : pOverlay->Handles )
    {
        const auto vecColor = Handle.bVertex ? Colors.RGB( ViewColors_t::Vertex, Handle.vecColor ) : Handle.vecColor;

        if ( dblVertexGripScale > 0 )
        {
            OutlinedGrip( Handle.vecPosition, vecColor, dblVertexGripScale, Handles );

            continue;
        }

        const array<Vec2_t, 4> Corners = Handle.bEdge ? array<Vec2_t, 4>{ { { 0, -4 }, { 4, 0 }, { 0, 4 }, { -4, 0 } } }
                                                      : array<Vec2_t, 4>{ { { -3, -3 }, { 3, -3 }, { 3, 3 }, { -3, 3 } } };

        for ( auto iCorner : { 0, 1, 2, 0, 2, 3 } )
            Handles.push_back( Vertex( Handle.vecPosition, Corners[iCorner], vecColor ) );
    }
}

void FaceTextureArrows( const CDocument &Document, const ViewState_t &State, vector<Vertex_t> &Lines )
{
    for ( const auto &ID : *State.pFaceMask )
    {
        const auto pBrush = Document.FindBrush( ID.Brush );

        if ( !pBrush || ID.iFace >= pBrush->Faces().size() || State.HiddenBrushes.contains( ID.Brush ) )
            continue;

        const auto &Face = pBrush->Faces()[ID.iFace];
        const auto vecNormal = Face.Plane.vecNormal;
        Vec3 vecCenter{}, vecU, vecV;

        for ( auto iVertex : Face.Winding )
            vecCenter = vecCenter + pBrush->Vertices()[iVertex];

        vecCenter = vecCenter * ( 1.0 / double( Face.Winding.size() ) );

        if ( !VisibleMaterialFace( Face, State.Preferences ) || Dot( State.TowardEye( vecCenter ), vecNormal ) <= 0 || !Face.Texture.SurfaceDirections( vecNormal, vecU, vecV ) )
            continue;

        double dblSize = 48;

        for ( std::size_t i = 0; i < Face.Winding.size(); ++i )
        {
            const auto vecA = pBrush->Vertices()[Face.Winding[i]];
            const auto vecEdge = pBrush->Vertices()[Face.Winding[( i + 1 ) % Face.Winding.size()]] - vecA;
            const auto vecSide = Cross( vecEdge, vecNormal );
            dblSize = std::min( dblSize, 0.85 * std::abs( Dot( vecSide, vecCenter - vecA ) ) / std::sqrt( Dot( vecSide, vecSide ) ) );
        }

        vecCenter = vecCenter + vecNormal * 0.05;
        const auto fnArrow = [&]( Vec3 vecDir, Vec3 vecColor )
        {
            const auto vecTip = vecCenter + vecDir * dblSize;
            const auto vecWing = Cross( vecDir, vecNormal ) * ( 0.12 * dblSize );
            const auto vecBase = vecTip - vecDir * ( 0.25 * dblSize );

            for ( auto vecEnd : { vecCenter, vecBase + vecWing, vecBase - vecWing } )
            {
                Lines.push_back( Vertex( vecTip, {}, vecColor ) );
                Lines.push_back( Vertex( vecEnd, {}, vecColor ) );
            }
        };

        fnArrow( vecU, { 1, 0.15, 0.1 } );
        fnArrow( vecV, { 0.1, 1, 0.25 } );
    }
}

void FaceMaskEdges( const CDocument &Document, const ViewState_t &State, const std::set<FaceID_t> &Mask,
                    vector<Vertex_t> &Lines )
{
    const Vec3 vecColor{ 1.0, 0.43, 0.12 };

    for ( const auto &ID : Mask )
    {
        const auto *pBrush = Document.FindBrush( ID.Brush );

        if ( !pBrush || ID.iFace >= pBrush->Faces().size() || State.HiddenBrushes.contains( ID.Brush ) )
            continue;

        const auto &WindingValue = pBrush->Faces()[ID.iFace].Winding;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < WindingValue.size(); ++iLoopIndex )
        {
            Lines.push_back( Vertex( pBrush->Vertices()[WindingValue[iLoopIndex]], {}, vecColor ) );
            Lines.push_back( Vertex( pBrush->Vertices()[WindingValue[( iLoopIndex + 1 ) % WindingValue.size()]], {}, vecColor ) );
        }
    }
}

std::array<Vec3, 6> LightCorners( const Bounds_t &Bounds )
{
    const auto vecCenter = ( Bounds.vecMins + Bounds.vecMaxs ) * 0.5;
    const auto vecRadius = Bounds.vecMaxs - vecCenter;

    return { vecCenter + Vec3{ vecRadius.dblX, 0, 0 }, vecCenter + Vec3{ 0, vecRadius.dblY, 0 },
             vecCenter - Vec3{ vecRadius.dblX, 0, 0 }, vecCenter - Vec3{ 0, vecRadius.dblY, 0 },
             vecCenter + Vec3{ 0, 0, vecRadius.dblZ }, vecCenter - Vec3{ 0, 0, vecRadius.dblZ } };
}

void PointBounds( const PointEntityView_t &Point, Vec3 vecSelectionColor, vector<Vertex_t> &Lines, const ViewState_t *pExteriorView, double dblModelTime )
{
    auto [vecLow, vecHigh] = Point.Bounds;

    if ( Point.bSelected && Point.Studio )
    {
        auto Model = Point.Studio->AnimationBounds( Point.vecOrigin );

        if ( !Model )
            Model = Point.Studio->PosedBounds( Point.Studio->Pose( dblModelTime ), Point.vecOrigin );

        for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
        {
            vecLow.*pAxis = std::min( vecLow.*pAxis, Model->vecMins.*pAxis );
            vecHigh.*pAxis = std::max( vecHigh.*pAxis, Model->vecMaxs.*pAxis );
        }
    }

    if ( !IsFinite( vecLow ) || !IsFinite( vecHigh ) || !IsFinite( Point.vecColor ) )
        return;

    const Vec3 vecColor = Point.bSelected ? vecSelectionColor : Point.vecColor;

    if ( Point.bLight && !Point.Studio )
    {
        const auto Corners = LightCorners( Point.Bounds );

        for ( int i = 0; i < 4; ++i )
        {
            for ( int j : { ( i + 1 ) % 4, 4, 5 } )
            {
                Lines.push_back( Vertex( Corners[i], {}, vecColor ) );
                Lines.push_back( Vertex( Corners[j], {}, vecColor ) );
            }
        }

        if ( !Point.bSelected )
            return;
    }

    const auto fnCorner = [&]( int nBits )
    {
        return Vec3{ nBits & 1 ? vecHigh.dblX : vecLow.dblX, nBits & 2 ? vecHigh.dblY : vecLow.dblY, nBits & 4 ? vecHigh.dblZ : vecLow.dblZ };
    };

    for ( int iLoopIndex = 0; iLoopIndex < 8; ++iLoopIndex )
    {
        const auto vecCorner = fnCorner( iLoopIndex );
        int nFacingAxes = 7;

        if ( pExteriorView )
        {
            // Peter: An edge belongs to the two faces perpendicular to the other axes. Either face can expose it.
            const auto vecEye = pExteriorView->TowardEye( vecCorner );
            nFacingAxes = ( ( iLoopIndex & 1 ? vecEye.dblX : -vecEye.dblX ) > 0 ? 1 : 0 ) |
                          ( ( iLoopIndex & 2 ? vecEye.dblY : -vecEye.dblY ) > 0 ? 2 : 0 ) |
                          ( ( iLoopIndex & 4 ? vecEye.dblZ : -vecEye.dblZ ) > 0 ? 4 : 0 );
        }

        for ( const int iAxis : { 1, 2, 4 } )
        {
            if ( !( iLoopIndex & iAxis ) && ( nFacingAxes & ~iAxis ) )
            {
                Lines.push_back( Vertex( vecCorner, {}, vecColor ) );
                Lines.push_back( Vertex( fnCorner( iLoopIndex | iAxis ), {}, vecColor ) );
            }
        }
    }
}

void DrawEntityRadius( const PointEntityView_t &Point, const ViewState_t &View, Vec3 vecColor, vector<Vertex_t> &Lines )
{
    const auto fnAxis = []( QVector3D vecAxis ) -> Vec3
    {
        return { vecAxis.x(), vecAxis.y(), vecAxis.z() };
    };

    const auto vecRight = fnAxis( View.RightAxis() ) * Point.dblRadius;
    const auto vecUp = fnAxis( View.UpAxis() ) * Point.dblRadius;
    constexpr int SEGMENTS = 64;
    auto vecPrevious = Point.vecOrigin + vecRight;

    for ( int i = 1; i <= SEGMENTS; ++i )
    {
        const auto dblAngle = i * ( 2 * std::numbers::pi / SEGMENTS );
        const auto vecNext = Point.vecOrigin + vecRight * std::cos( dblAngle ) + vecUp * std::sin( dblAngle );
        Lines.push_back( Vertex( vecPrevious, {}, vecColor ) );
        Lines.push_back( Vertex( vecNext, {}, vecColor ) );
        vecPrevious = vecNext;
    }
}

void DrawEntityDirection( const PointEntityView_t &Point, vector<Vertex_t> &Lines )
{
    if ( !Point.Direction )
        return;

    const auto vecDirection = *Point.Direction;
    const auto vecSide = Cross( vecDirection, std::abs( vecDirection.dblZ ) < 0.9 ? Vec3{ 0, 0, 1 } : Vec3{ 0, 1, 0 } );
    const auto vecAcross = vecSide * ( 1.0 / std::sqrt( Dot( vecSide, vecSide ) ) );
    const auto vecUp = Cross( vecAcross, vecDirection );
    const auto vecCenter = ( Point.Bounds.vecMins + Point.Bounds.vecMaxs ) * 0.5;
    const auto vecHalf = ( Point.Bounds.vecMaxs - Point.Bounds.vecMins ) * 0.5;
    const auto vecTip = vecCenter + vecDirection * ( std::abs( vecDirection.dblX ) * vecHalf.dblX + std::abs( vecDirection.dblY ) * vecHalf.dblY +
                                                     std::abs( vecDirection.dblZ ) * vecHalf.dblZ + 24 );
    const auto fnLine = [&]( Vec3 vecFrom, Vec3 vecTo )
    {
        constexpr Vec3 COLOR{ 1.0, 0.9, 0.28 };
        Lines.push_back( Vertex( vecFrom, {}, COLOR ) );
        Lines.push_back( Vertex( vecTo, {}, COLOR ) );
    };

    fnLine( vecCenter, vecTip );

    for ( auto vecWing : { vecAcross, vecAcross * -1, vecUp, vecUp * -1 } )
        fnLine( vecTip, vecTip - vecDirection * 9 + vecWing * 4 );
}

void DrawPlacementMarker( const ViewState_t &State, Vec3 vecOrigin, QSize Size, vector<Vertex_t> &Lines )
{
    const auto Center = State.ScreenAt( { float( vecOrigin.dblX ), float( vecOrigin.dblY ), float( vecOrigin.dblZ ) }, Size );
    const auto fnLine = [&]( QPointF From, QPointF To )
    {
        for ( auto Pixel : { From, To } )
        {
            const auto vecP = State.WorldAt( Pixel, Size );
            Lines.push_back( Vertex( { vecP.x(), vecP.y(), vecP.z() }, {}, { 35.0 / 255, 1, 75.0 / 255 } ) );
        }
    };

    fnLine( { 0, Center.y() }, { qreal( Size.width() ), Center.y() } );
    fnLine( { Center.x(), 0 }, { Center.x(), qreal( Size.height() ) } );
    const QPointF Corners[]{ Center + QPointF( -6, -6 ), Center + QPointF( 6, -6 ),
                             Center + QPointF( 6, 6 ), Center + QPointF( -6, 6 ) };

    for ( int iLoopIndex = 0; iLoopIndex < 4; ++iLoopIndex )
        fnLine( Corners[iLoopIndex], Corners[( iLoopIndex + 1 ) % 4] );
}

QImage FilteredTexture( const QImage &Image )
{
    auto Upload = Image.convertToFormat( QImage::Format_RGBA8888_Premultiplied );
    Upload.reinterpretAsFormat( QImage::Format_RGBA8888 );

    return Upload;
}

struct SpriteBatchEntry_t
{
    const QImage *pImage;
    quint32 iFirst;
    quint32 nCount;
    SpriteBlend Blend;
    double dblDepth;
    double dblDelay;
    std::optional<QRhiScissor> Scissor{};
    bool bOutline{};
    std::optional<Vec3> Origin{};
    bool bCullBackFaces{};
};

Vec3 BeamNoise( EntityId SourceValue, int iKnot, qint64 iTick )
{
    const auto nBits = qHash( qHashMulti( 0, SourceValue.nNumber, iKnot, iTick ) );
    const auto fnComponent = [&]( int iShift )
    {
        return double( ( nBits >> iShift ) & 1023 ) / 511.5 - 1;
    };

    return { fnComponent( 0 ), fnComponent( 10 ), fnComponent( 20 ) };
}

void AppendBeam( const EntityBeam_t &Beam, const ViewState_t &View, double dblMotionSeconds, double dblSeconds, const QImage &White,
                 vector<SpriteVertex_t> &Vertices, vector<SpriteBatchEntry_t> &Draws )
{
    auto [vecStart, vecEnd] = View.pPointEntities->BeamEndpoints( Beam, dblMotionSeconds );

    if ( const auto &Preview = View.pTrainPreview )
    {
        if ( Preview->BeamStarts.contains( Beam.SourceValue ) )
            vecStart = Preview->Pose.Apply( Beam.vecStart );

        if ( Preview->BeamEnds.contains( Beam.SourceValue ) )
            vecEnd = Preview->Pose.Apply( Beam.vecEnd );
    }

    if ( vecStart == vecEnd )
        return;

    const auto vecMiddle = ( vecStart + vecEnd ) * 0.5;
    const auto fnVector = []( QVector3D vecV ) -> Vec3
    {
        return { vecV.x(), vecV.y(), vecV.z() };
    };

    const auto vecSight = View.OrthoCamera() ? fnVector( View.CameraForward() ) : vecMiddle - fnVector( View.vecCameraPosition );
    const auto vecNormal = Cross( vecEnd - vecStart, vecSight );
    const auto dblLength = std::sqrt( Dot( vecNormal, vecNormal ) );
    Vec3 vecHalfWidth{};

    if ( dblLength > 1e-8 )
    {
        vecHalfWidth = vecNormal * ( 0.5 * Beam.dblWidth / dblLength );
    }
    else
    {
        const auto vecUp = fnVector( View.UpAxis() ) * ( 0.5 * Beam.dblWidth );
        const auto vecFront = Dot( vecEnd - vecStart, fnVector( View.CameraForward() ) ) > 0 ? vecStart : vecEnd;
        vecStart = vecFront - vecUp;
        vecEnd = vecFront + vecUp;
        vecHalfWidth = fnVector( View.RightAxis() ) * ( 0.5 * Beam.dblWidth );
    }

    const auto iFirst = quint32( Vertices.size() );
    const QImage *pImage = &White;
    const auto vecSpan = vecEnd - vecStart;
    const double dblDistance = std::sqrt( Dot( vecSpan, vecSpan ) );
    const double dblAmplitude = dblLength > 1e-8 ? std::min( Beam.dblNoiseAmplitude, 0.035 * dblDistance ) : 0;
    double dblDelay = dblAmplitude > 0 ? 1.0 / 30 : std::numeric_limits<double>::infinity();
    float flV0 = 0;
    float flV1 = 1;

    if ( Beam.pSprite && !Beam.pSprite->FramesValue.empty() )
    {
        const auto &FramesValue = Beam.pSprite->FramesValue;
        const double dblFrame = dblSeconds * Beam.dblFrameRate + Beam.iFirstFrame;
        pImage = &FramesValue[std::size_t( std::fmod( dblFrame, double( FramesValue.size() ) ) )].Image;

        if ( FramesValue.size() > 1 && Beam.dblFrameRate > 0 )
            dblDelay = std::min( dblDelay, ( std::floor( dblFrame ) + 1 - dblFrame ) / Beam.dblFrameRate );

        if ( Beam.dblScrollRate != 0 )
            dblDelay = std::min( dblDelay, 1.0 / 30 );

        flV0 = float( std::fmod( dblSeconds * Beam.dblScrollRate, 1.0 ) );
        flV1 = flV0 + float( dblDistance / ( Beam.dblWidth * pImage->height() / pImage->width() ) );
    }

    const auto fnEmitVertex = [&]( Vec3 vecP, float flU, float flV )
    {
        Vertices.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) }, { flU, flV }, { float( Beam.vecColor.dblX ), float( Beam.vecColor.dblY ), float( Beam.vecColor.dblZ ), float( Beam.dblOpacity ) }, 5 } );
    };

    const auto vecAxis = vecSpan * ( 1 / dblDistance );
    const int nSegments = dblAmplitude > 0 ? 8 : 1;
    const double dblPhase = dblSeconds * 7;
    const auto iTick = qint64( std::floor( dblPhase ) );
    const double dblFraction = dblPhase - iTick;
    const double dblBlend = dblFraction * dblFraction * ( 3 - 2 * dblFraction );
    Vec3 vecPrevious = vecStart;
    float flPreviousV = flV0;

    for ( int iKnot = 1; iKnot <= nSegments; ++iKnot )
    {
        const double dblT = double( iKnot ) / nSegments;
        auto vecNext = vecEnd;

        if ( iKnot < nSegments )
        {
            const auto vecFrom = BeamNoise( Beam.SourceValue, iKnot, iTick );
            const auto vecTo = BeamNoise( Beam.SourceValue, iKnot, iTick + 1 );
            const auto vecDisplacement = vecFrom * ( 1 - dblBlend ) + vecTo * dblBlend;
            const auto vecLateral = vecDisplacement - vecAxis * Dot( vecDisplacement, vecAxis );
            vecNext = vecStart + vecSpan * dblT + vecLateral * ( dblAmplitude * 4 * dblT * ( 1 - dblT ) );
        }

        const float flNextV = std::lerp( flV0, flV1, float( dblT ) );
        fnEmitVertex( vecPrevious - vecHalfWidth, 0, flPreviousV );
        fnEmitVertex( vecNext - vecHalfWidth, 0, flNextV );
        fnEmitVertex( vecNext + vecHalfWidth, 1, flNextV );
        fnEmitVertex( vecPrevious - vecHalfWidth, 0, flPreviousV );
        fnEmitVertex( vecNext + vecHalfWidth, 1, flNextV );
        fnEmitVertex( vecPrevious + vecHalfWidth, 1, flPreviousV );
        vecPrevious = vecNext;
        flPreviousV = flNextV;
    }

    Draws.push_back( { pImage, iFirst, quint32( Vertices.size() ) - iFirst, SpriteBlend::Additive, 0, dblDelay, {}, false, vecMiddle } );
}

void AppendSpotLightVolume( const PointEntityView_t &Point, const QImage &White, vector<SpriteVertex_t> &Vertices,
                            vector<SpriteBatchEntry_t> &Draws )
{
    const auto &Light = *Point.SpotLight;

    if ( Light.dblBrightness <= 0 || Light.dblOuterAngle <= 0 )
        return;

    const auto Outer = Light.RimOffsets( Light.dblOuterAngle );
    const auto Inner = Light.RimOffsets( Light.dblInnerAngle );
    const auto vecAxis = Light.vecDirection * SpotLightGuide_t::RANGE;
    const bool bSeparateCore = Light.dblInnerAngle < Light.dblOuterAngle;
    const double dblGain = 2 * ( Light.dblBrightness / ( Light.dblBrightness + 200 ) );
    const auto fnEmitVertex = [&]( Vec3 vecOffset, double dblOpacity )
    {
        const auto vecP = Point.vecOrigin + vecOffset;
        Vertices.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) },
                              {},
                              { float( Light.vecColor.dblX ), float( Light.vecColor.dblY ), float( Light.vecColor.dblZ ), float( std::clamp( dblOpacity * dblGain, 0.0, 1.0 ) ) },
                              0 } );
    };

    const auto fnQuad = [&]( Vec3 vecA, Vec3 vecB, double dblFrontAlpha, Vec3 vecC, Vec3 vecD, double dblBackAlpha )
    {
        fnEmitVertex( vecA, dblFrontAlpha );
        fnEmitVertex( vecB, dblFrontAlpha );
        fnEmitVertex( vecC, dblBackAlpha );
        fnEmitVertex( vecA, dblFrontAlpha );
        fnEmitVertex( vecC, dblBackAlpha );
        fnEmitVertex( vecD, dblBackAlpha );
    };

    const auto fnDensity = []( double dblFraction )
    {
        return ( 1 - dblFraction ) * ( 1 - dblFraction );
    };

    constexpr int SECTIONS = 4;

    for ( int iSection = 1; iSection <= SECTIONS; ++iSection )
    {
        const auto iFirst = quint32( Vertices.size() );
        const double dblStart = double( iSection - 1 ) / SECTIONS;
        const double dblEnd = double( iSection ) / SECTIONS;
        const double dblNearDensity = fnDensity( dblStart );
        const double dblFarDensity = fnDensity( dblEnd );
        const double dblCoreAlpha = 0.12 + 0.12 * dblFarDensity;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Outer.size(); ++iLoopIndex )
        {
            const auto iNext = ( iLoopIndex + 1 ) % Outer.size();
            const auto fnShell = [&]( const auto &Rim, double dblBaseAlpha )
            {
                fnQuad( Rim[iLoopIndex] * dblStart, Rim[iNext] * dblStart, dblBaseAlpha + 0.29 * dblNearDensity,
                        Rim[iNext] * dblEnd, Rim[iLoopIndex] * dblEnd, dblBaseAlpha + 0.29 * dblFarDensity );
                fnQuad( Rim[iLoopIndex] * ( dblEnd - 0.012 ), Rim[iNext] * ( dblEnd - 0.012 ), 0.26,
                        Rim[iNext] * dblEnd, Rim[iLoopIndex] * dblEnd, 0.26 );
            };

            fnShell( Outer, 0.055 );

            if ( bSeparateCore && Light.dblInnerAngle > 0 )
                fnShell( Inner, 0.10 );

            fnEmitVertex( vecAxis * dblEnd, 0.20 + 0.16 * dblFarDensity );
            fnEmitVertex( Inner[iLoopIndex] * dblEnd, dblCoreAlpha );
            fnEmitVertex( Inner[iNext] * dblEnd, dblCoreAlpha );

            if ( bSeparateCore )
                fnQuad( Inner[iLoopIndex] * dblEnd, Inner[iNext] * dblEnd, dblCoreAlpha, Outer[iNext] * dblEnd, Outer[iLoopIndex] * dblEnd, 0.025 );
        }

        const auto vecMiddle = Point.vecOrigin + Light.vecDirection * ( Dot( Inner.front() + Outer.front(), Light.vecDirection ) * ( dblStart + dblEnd ) / 4 );
        Draws.push_back( { &White, iFirst, quint32( Vertices.size() ) - iFirst, SpriteBlend::Alpha, 0, std::numeric_limits<double>::infinity(), {}, false, vecMiddle } );
    }
}

void AppendStudioWireframe( const PointEntityView_t &Point, Vec3 vecColor, double dblSeconds, vector<Vertex_t> &Lines )
{
    const auto &Studio = *Point.Studio;
    const auto Pose = Studio.Pose( dblSeconds );
    Studio.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t * )
                        {
                            for ( std::size_t iLoopIndex = 0; iLoopIndex < Mesh.Triangles.size(); iLoopIndex += 3 )
                            {
                                const auto iMask = Mesh.EdgeMasks.empty() ? 7 : Mesh.EdgeMasks[iLoopIndex / 3];

                                if ( !iMask )
                                    continue;

                                array<Vertex_t, 3> Corners;

                                for ( int iInnerIndex = 0; iInnerIndex < 3; ++iInnerIndex )
                                {
                                    const auto &Corner = Mesh.Triangles[iLoopIndex + iInnerIndex];
                                    const auto &vecP = Corner.vecPosition;
                                    Corners[iInnerIndex] = Vertex( Point.vecOrigin + Pose[Corner.iBone].Apply( { vecP.x(), vecP.y(), vecP.z() } ), {}, vecColor );
                                }

                                for ( int iInnerIndex = 0; iInnerIndex < 3; ++iInnerIndex )
                                    if ( iMask & ( 1 << iInnerIndex ) )
                                    {
                                        Lines.push_back( Corners[iInnerIndex] );
                                        Lines.push_back( Corners[( iInnerIndex + 1 ) % 3] );
                                    }
                            }
                        } );
}

void AppendPointSurfaces( const PointEntityView_t &Point, bool bTextured, bool bSelected, double dblSeconds,
                          const EntityAppearance_t &Appearance, double dblDepth, const QImage &White, Vec3 vecIrradiance,
                          vector<SpriteVertex_t> &Vertices, vector<SpriteBatchEntry_t> &Draws )
{
    const Vec3 vecUntexturedColor = bSelected ? Vec3{ 1, 1, 1 } : Point.vecColor;
    const auto fnFinish = [&]( std::size_t iFirst, const QImage &Image, bool bAdditive = false )
    {
        const auto nCount = quint32( Vertices.size() - iFirst );

        if ( nCount )
            Draws.push_back( { &Image, quint32( iFirst ), nCount, bAdditive ? SpriteBlend::Additive : Appearance.Blend(), dblDepth, std::numeric_limits<double>::infinity(), {}, Point.bSelected, Point.vecOrigin, true } );
    };

    const auto fnEmitVertex = [&]( Vec3 vecP, Vec2_t vecUV, Vec3 vecTint, bool bMasked )
    {
        Vertices.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) },
                              { float( vecUV.dblX ), float( vecUV.dblY ) },
                              { float( vecTint.dblX ), float( vecTint.dblY ), float( vecTint.dblZ ), float( Appearance.dblAmount ) },
                              bMasked ? 1.0f : 0.0f,
                              bSelected ? 1.0f : 0.0f } );
    };

    if ( Point.Studio )
    {
        if ( Appearance.iEffect == 17 )
            return;

        const auto &Studio = *Point.Studio;
        const auto Pose = Studio.Pose( dblSeconds );
        Studio.VisitMeshes( [&]( const StudioMesh_t &Mesh, const StudioTexture_t *pTexture )
                            {
                                const auto iFirst = Vertices.size();
                                const bool bUseTexture = bTextured && pTexture && Appearance.iMode != 1;
                                const auto &Image = bUseTexture || ( pTexture && pTexture->bMasked ) ? pTexture->Image : White;
                                Vec3 vecBase = vecUntexturedColor;

                                if ( Point.SpotLight )
                                    vecBase = Point.SpotLight->vecColor;
                                else if ( Appearance.iMode == 1 )
                                    vecBase = Appearance.vecColor;
                                else if ( bUseTexture )
                                    vecBase = { 1, 1, 1 };

                                const Vec3 vecLitColor{ vecBase.dblX * vecIrradiance.dblX, vecBase.dblY * vecIrradiance.dblY, vecBase.dblZ * vecIrradiance.dblZ };

                                for ( std::size_t iLoopIndex = 0; iLoopIndex < Mesh.Triangles.size(); iLoopIndex += 3 )
                                {
                                    const auto TriangleValue = std::span( Mesh.Triangles ).subspan( iLoopIndex ).first<3>();

                                    for ( const auto &V : PoseStudioTriangle( TriangleValue, Pose, pTexture ) )
                                    {
                                        const auto vecColor = vecLitColor * V.dblLight;
                                        auto vecPosition = V.vecPosition;
                                        const auto vecSide = Studio.Rotation.vecYAxis;
                                        vecPosition = vecPosition + vecSide * ( Dot( vecPosition, vecSide ) * ( Appearance.dblStretch - 1 ) );
                                        fnEmitVertex( Point.vecOrigin + vecPosition, { double( V.Texel.x() ) / Image.width(), double( V.Texel.y() ) / Image.height() },
                                                      vecColor, pTexture && pTexture->bMasked );

                                        if ( Appearance.iMode == 1 && pTexture && pTexture->bMasked )
                                            Vertices.back().flAlphaTest = 2;
                                        else if ( ( pTexture && pTexture->bAdditive ) || Appearance.Blend() == SpriteBlend::Additive )
                                            Vertices.back().flAlphaTest = pTexture && pTexture->bMasked ? 4.0f : 3.0f;
                                    }
                                }

                                fnFinish( iFirst, Image, pTexture && pTexture->bAdditive );

                                if ( Appearance.dblShellWidth > 0 )
                                {
                                    const auto iShell = Vertices.size();

                                    for ( std::size_t iLoopIndex = 0; iLoopIndex < Mesh.Triangles.size(); iLoopIndex += 3 )
                                    {
                                        const auto TriangleValue = std::span( Mesh.Triangles ).subspan( iLoopIndex ).first<3>();
                                        const auto Posed = PoseStudioTriangle( TriangleValue, Pose, pTexture );

                                        for ( int iThirdIndex = 0; iThirdIndex < 3; ++iThirdIndex )
                                        {
                                            const auto &V = TriangleValue[iThirdIndex];
                                            const auto &Bone = Pose[V.iNormalBone];
                                            Vec3 vecNormal = Bone.vecXAxis * V.vecNormal.x() + Bone.vecYAxis * V.vecNormal.y() + Bone.vecZAxis * V.vecNormal.z();

                                            if ( vecNormal == Vec3{} )
                                                vecNormal = Cross( Posed[1].vecPosition - Posed[0].vecPosition, Posed[2].vecPosition - Posed[0].vecPosition );

                                            const auto dblScale = Appearance.dblShellWidth / std::max( 1e-12, std::sqrt( Dot( vecNormal, vecNormal ) ) );
                                            fnEmitVertex( Point.vecOrigin + Posed[iThirdIndex].vecPosition + vecNormal * dblScale, {}, Appearance.vecColor, false );
                                            Vertices.back().Color[3] = 0.45f;
                                        }
                                    }

                                    fnFinish( iShell, White, true );
                                }
                            } );

        return;
    }

    const auto &[vecLow, vecHigh] = Point.Bounds;

    if ( !IsFinite( vecLow ) || !IsFinite( vecHigh ) || !IsFinite( Point.vecColor ) )
        return;

    const auto iFirst = Vertices.size();
    if ( Point.bLight )
    {
        const auto Corners = LightCorners( Point.Bounds );

        for ( int i = 0; i < 4; ++i )
        {
            const int iNext = ( i + 1 ) % 4;

            for ( int iCorner : { i, iNext, 4, iNext, i, 5 } )
                fnEmitVertex( Corners[iCorner], {}, vecUntexturedColor, false );
        }

        fnFinish( iFirst, White );

        return;
    }

    constexpr int FACES[6][4]{ { 0, 4, 6, 2 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 2, 3, 1 }, { 4, 5, 7, 6 } };
    constexpr double LIGHT[]{ 0.9, 0.62, 0.95, 0.55, 0.48, 1.0 };

    for ( int iLoopIndex = 0; iLoopIndex < 6; ++iLoopIndex )
    {
        for ( const int iIndex : { 0, 1, 2, 0, 2, 3 } )
        {
            const int nBits = FACES[iLoopIndex][iIndex];
            fnEmitVertex( { nBits & 1 ? vecHigh.dblX : vecLow.dblX, nBits & 2 ? vecHigh.dblY : vecLow.dblY, nBits & 4 ? vecHigh.dblZ : vecLow.dblZ },
                          {}, ( Appearance.iMode == 1 ? Appearance.vecColor : vecUntexturedColor ) * LIGHT[iLoopIndex], false );
        }
    }

    fnFinish( iFirst, White );
}

struct DimensionLabel_t
{
    QString strText;
    qreal dblScale{};
    QImage Image;

    void SetDistance( double dblDistance, qreal dblRatio )
    {
        const auto strValue = dblDistance > 0 && dblDistance < 0.05 ? QString::number( dblDistance, 'g', 3 )
                                                                    : QString::number( dblDistance, 'f', 1 );

        if ( strValue == strText && dblScale == dblRatio )
            return;

        strText = strValue;
        dblScale = dblRatio;

        QFont Font;
        Font.setPixelSize( qRound( 12 * dblRatio ) );
        const QRect Ink = QFontMetrics( Font ).tightBoundingRect( strText );
        Image = QImage( Ink.size(), QImage::Format_RGBA8888 );
        Image.fill( Qt::transparent );

        QPainter Painter( &Image );
        Painter.setFont( Font );
        Painter.setPen( Qt::white );
        Painter.drawText( -Ink.topLeft(), strText );
    }
};

void ScreenSprite( const ViewState_t &State, QSize Size, const QImage &Image, QRectF Target, Vec3 vecTint,
                   vector<SpriteBatchEntry_t> &Sprites, vector<SpriteVertex_t> &Vertices )
{
    const array Corners{ Target.topLeft(), Target.topRight(), Target.bottomRight(), Target.bottomLeft() };
    constexpr array<Vec2_t, 4> UV{ { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } } };
    const auto iFirst = quint32( Vertices.size() );

    for ( const int iCorner : { 0, 1, 2, 0, 2, 3 } )
    {
        const auto vecP = State.WorldAt( Corners[iCorner], Size );
        Vertices.push_back( { { vecP.x(), vecP.y(), vecP.z() }, { float( UV[iCorner].dblX ), float( UV[iCorner].dblY ) }, { float( vecTint.dblX ), float( vecTint.dblY ), float( vecTint.dblZ ), 1 }, 0 } );
    }

    Sprites.push_back( { &Image, iFirst, 6, SpriteBlend::Alpha, 0, std::numeric_limits<double>::infinity() } );
}

struct OrthoEntityLabels_t
{
    struct Layout_t
    {
        DocumentVersion_t Version;
        std::shared_ptr<const PointEntityDisplay_t> pDisplay;
        Projection View;
        QVector3D vecCenter;
        double dblZoom;
        std::optional<BrushTransform_t> Workplane;
        QSize Size;
        QFont Font;
        bool bDark;
        bool bOriginTool;

        bool operator==( const Layout_t & ) const = default;
    };

    std::optional<Layout_t> Layout;
    std::set<ObjectID_t> Hidden;
    vector<Vertex_t> CachedLines;
    vector<SpriteVertex_t> CachedVertices;
    vector<SpriteBatchEntry_t> CachedSprites;
    std::map<QString, QImage> ImagesValue;
    qreal dblScale{};

    void Draw( const CDocument &Document, const ViewState_t &State, QSize Size, qreal dblRatio, vector<Vertex_t> &Lines,
               vector<SpriteBatchEntry_t> &Sprites, vector<SpriteVertex_t> &Vertices )
    {
        if ( dblRatio != dblScale )
        {
            Layout.reset();
            ImagesValue.clear();
            dblScale = dblRatio;
        }

        QFont Font;
        Font.setPixelSize( qRound( 11 * dblRatio ) );

        // Peter: Labels depend on the 2D view and the displayed entities. Camera
        // movement and animation alone do not change their placement.
        const Layout_t Current{ Document.Version(), State.pPointEntities, State.ProjectionValue, State.vecCenter, State.dblZoom,
                                State.OrthoWorkplane, Size, Font, State.Preferences.bWhiteOnBlack, State.Tool == ViewTool::Selection };
        const bool bCache = State.pPointEntities && !State.BrushOriginPreview && !State.Overlay.bDragging;

        if ( bCache && Layout == Current && Hidden == State.HiddenBrushes )
        {
            Lines.insert( Lines.end(), CachedLines.begin(), CachedLines.end() );

            for ( auto Sprite : CachedSprites )
            {
                Sprite.iFirst += quint32( Vertices.size() );
                Sprites.push_back( Sprite );
            }

            Vertices.insert( Vertices.end(), CachedVertices.begin(), CachedVertices.end() );

            return;
        }

        Layout.reset();
        CachedSprites.clear();
        const auto iFirstLine = Lines.size();
        const auto iFirst = Vertices.size();
        const auto iSprite = Sprites.size();

        std::set<QString> Used;
        QRegion Occupied;
        const QRectF Screen( QPointF{}, Size );
        const QFontMetrics Metrics( Font );
        const auto fnLabel = [&]( const QString &strName, QPointF Pos, Vec3 vecColor, bool bPriority )
        {
            const auto Ink = Metrics.tightBoundingRect( strName );

            if ( Ink.isEmpty() )
                return;

            const QRectF Target( QPointF( std::round( Pos.x() * dblRatio ), std::round( Pos.y() * dblRatio ) ) / dblRatio,
                                 QSizeF( Ink.size() ) / dblRatio );

            if ( !Screen.intersects( Target ) || ( !bPriority && Occupied.intersects( Target.toAlignedRect() ) ) )
                return;

            Used.insert( strName );
            auto [Entry, bAdded] = ImagesValue.try_emplace( strName );

            if ( bAdded )
            {
                Entry->second = QImage( Ink.size(), QImage::Format_RGBA8888 );
                Entry->second.fill( Qt::transparent );

                QPainter Painter( &Entry->second );
                Painter.setFont( Font );
                Painter.setPen( Qt::white );
                Painter.drawText( -Ink.topLeft(), strName );
            }

            ScreenSprite( State, Size, Entry->second, Target, vecColor, Sprites, Vertices );
            Occupied += Target.toAlignedRect().adjusted( -2, -1, 2, 1 );
        };

        const auto fnScreenPoint = [&]( Vec3 vecP )
        {
            return State.ScreenAt( { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) }, Size );
        };

        const auto fnWorld = [&]( QPointF P )
        {
            const auto vecW = State.WorldAt( P, Size );

            return Vec3{ vecW.x(), vecW.y(), vecW.z() };
        };

        const bool bDark = State.Preferences.bWhiteOnBlack;
        const Vec3 vecYellow = bDark ? Vec3{ 1, 1, 0.2 } : Vec3{ 0.44, 0.30, 0 };
        const Vec3 vecRed = bDark ? Vec3{ 1, 0.32, 0.24 } : Vec3{ 0.65, 0, 0 };
        const auto fnEntityBounds = [&]( EntityId ID, bool bVisibleOnly ) -> std::optional<Bounds_t>
        {
            std::optional<Bounds_t> Bounds;
            const auto *pEntity = Document.FindEntity( ID );

            if ( !pEntity )
                return {};

            const auto fnInclude = [&]( Vec3 vecP )
            {
                if ( !Bounds )
                    Bounds = Bounds_t{ vecP, vecP };
                else
                    Bounds->Include( vecP );
            };

            for ( const auto &Member : pEntity->Solids )
            {
                const auto *pBrushID = std::get_if<ObjectID_t>( &Member.Geometry );
                const auto *pBrush = pBrushID ? Document.FindBrush( *pBrushID ) : nullptr;

                if ( !pBrush || ( bVisibleOnly && !VisibleViewportBrush( State, *pBrushID, *pBrush ) ) )
                    continue;

                if ( State.Overlay.bDragging && State.Overlay.Transform && State.SelectionValue.contains( *pBrushID ) )
                {
                    for ( const auto vecP : pBrush->Vertices() )
                        fnInclude( State.Overlay.Transform->Apply( vecP ) );
                }
                else
                {
                    fnInclude( pBrush->Bounds().vecMins );
                    fnInclude( pBrush->Bounds().vecMaxs );
                }
            }

            return Bounds;
        };

        if ( State.Tool == ViewTool::Selection && State.pPointEntities && State.pPointEntities->BrushOrigin &&
             fnEntityBounds( State.pPointEntities->BrushOrigin->ID, true ) )
        {
            const auto &Handle = *State.pPointEntities->BrushOrigin;
            auto vecCenter = Handle.vecCenter;
            auto vecPosition = State.BrushOriginPreview.value_or( Handle.vecOrigin );

            if ( !State.BrushOriginPreview && State.Overlay.bDragging && State.Overlay.Transform )
            {
                if ( const auto Preview = fnEntityBounds( Handle.ID, false ) )
                    vecCenter = ( Preview->vecMins + Preview->vecMaxs ) * 0.5;

                const auto *pOwner = Document.FindEntity( Handle.ID );

                if ( pOwner && std::ranges::all_of( pOwner->Solids, [&]( const MapSolid_t &Member )
                                                    {
                                                        const auto *pID = std::get_if<ObjectID_t>( &Member.Geometry );

                                                        return pID && State.SelectionValue.contains( *pID );
                                                    } ) )
                    vecPosition = State.Overlay.Transform->Apply( vecPosition );
            }

            const auto Start = fnScreenPoint( vecCenter );
            const auto End = fnScreenPoint( vecPosition );
            auto A = Vertex( vecCenter, {}, vecRed );
            auto B = Vertex( vecPosition, {}, vecRed );
            A.flDash = 0;
            B.flDash = float( QLineF( Start, End ).length() / 8.0 );
            A.flDashDuty = B.flDashDuty = 0.5f;
            Lines.insert( Lines.end(), { A, B } );
            const Vec3 vecRing = bDark ? Vec3{ 1, 1, 1 } : Vec3{ 0.12, 0.12, 0.12 };
            QPointF Previous = End + QPointF{ 4, 0 };

            for ( int iLoopIndex = 1; iLoopIndex <= 16; ++iLoopIndex )
            {
                const double dblAngle = iLoopIndex * ( 2 * std::numbers::pi / 16 );
                const QPointF Next = End + QPointF{ 4 * std::cos( dblAngle ), 4 * std::sin( dblAngle ) };
                Lines.push_back( Vertex( fnWorld( Previous ), {}, vecRing ) );
                Lines.push_back( Vertex( fnWorld( Next ), {}, vecRing ) );
                Previous = Next;
            }

            if ( State.BrushOriginPreview )
                fnLabel( QStringLiteral( "[%1, %2, %3]" ).arg( vecPosition.dblX ).arg( vecPosition.dblY ).arg( vecPosition.dblZ ),
                         End + QPointF{ 7, 5 }, vecRing, true );
        }

        if ( State.pPointEntities )
            for ( const bool bSelected : { true, false } )
                for ( const auto &Item : State.pPointEntities->Labels )
                {
                    if ( Item.bSelected != bSelected )
                        continue;

                    const auto Bounds = Item.BrushOwner ? fnEntityBounds( *Item.BrushOwner, true ) : std::optional( Item.Bounds );

                    if ( !Bounds )
                        continue;

                    auto Rect = State.GridRect( State.GridBounds( *Bounds ), Size );

                    if ( !Item.BrushOwner && bSelected && State.Overlay.bDragging && State.Overlay.Transform )
                    {
                        QPolygonF Corners;

                        for ( int nBits = 0; nBits < 8; ++nBits )
                        {
                            const auto &B = *Bounds;
                            const Vec3 vecP{ nBits & 1 ? B.vecMaxs.dblX : B.vecMins.dblX, nBits & 2 ? B.vecMaxs.dblY : B.vecMins.dblY, nBits & 4 ? B.vecMaxs.dblZ : B.vecMins.dblZ };
                            Corners << fnScreenPoint( State.Overlay.Transform->Apply( vecP ) );
                        }

                        Rect = Corners.boundingRect();
                    }

                    if ( !Screen.intersects( Rect ) || Rect.bottom() >= Size.height() )
                        continue;

                    const auto strName = Metrics.elidedText( Item.strText, Qt::ElideRight, qRound( std::min( 512, Size.width() ) * dblRatio ) );
                    fnLabel( strName, { std::max( 1.0, Rect.left() ), Rect.bottom() + ( bSelected ? 9 : 3 ) }, bSelected ? vecRed : vecYellow, bSelected );
                }

        std::erase_if( ImagesValue, [&]( const auto &Pair )
                       {
                           return !Used.contains( Pair.first );
                       } );

        if ( bCache )
        {
            Layout = Current;
            Hidden = State.HiddenBrushes;
            CachedLines.assign( Lines.begin() + iFirstLine, Lines.end() );
            CachedVertices.assign( Vertices.begin() + iFirst, Vertices.end() );
            CachedSprites.assign( Sprites.begin() + iSprite, Sprites.end() );

            for ( auto &Sprite : CachedSprites )
                Sprite.iFirst -= quint32( iFirst );
        }
    }
};

void SelectionFrame( const ViewState_t &State, QSize Size, qreal dblRatio, const Bounds_t &LocalBounds,
                     array<DimensionLabel_t, 2> &Labels, vector<Vertex_t> &Lines,
                     vector<SpriteBatchEntry_t> &Sprites, vector<SpriteVertex_t> &Vertices, bool bSelection, Vec3 vecClipSide = {} )
{
    const auto Rect = State.GridRect( LocalBounds, Size );
    const auto vecSpan = LocalBounds.vecMaxs - LocalBounds.vecMins;
    const auto dblRight = State.ProjectionValue == Projection::Front ? vecSpan.dblY : vecSpan.dblX;
    const auto dblUp = State.ProjectionValue == Projection::Top ? vecSpan.dblY : vecSpan.dblZ;
    const auto fnWorld = [&]( QPointF P )
    {
        const auto vecV = State.WorldAt( P, Size );

        return Vec3{ vecV.x(), vecV.y(), vecV.z() };
    };

    const Vec3 vecYellow = State.Preferences.bWhiteOnBlack ? Vec3{ 1, 1, 0 } : Vec3{ 0.6, 0.45, 0 };
    const auto fnEdge = [&]( QPointF A, QPointF B, double dblLength )
    {
        auto First = Vertex( fnWorld( A ), {}, vecYellow );
        auto Last = Vertex( fnWorld( B ), {}, vecYellow );
        First.flDash = 0;
        Last.flDash = float( dblLength / 16 );
        First.flDashDuty = Last.flDashDuty = 7.0f / 16.0f;
        Lines.push_back( First );
        Lines.push_back( Last );
    };

    if ( bSelection )
    {
        fnEdge( Rect.topLeft(), Rect.topRight(), Rect.width() );
        fnEdge( Rect.bottomLeft(), Rect.bottomRight(), Rect.width() );
        fnEdge( Rect.topLeft(), Rect.bottomLeft(), Rect.height() );
        fnEdge( Rect.topRight(), Rect.bottomRight(), Rect.height() );
    }

    const QRectF Visible( QPointF{}, Size );
    const float flTint = State.Preferences.bWhiteOnBlack ? 1.0f : 0.0f;
    const QVector3D vecSide( float( vecClipSide.dblX ), float( vecClipSide.dblY ), float( vecClipSide.dblZ ) );
    const bool bRight = QVector3D::dotProduct( vecSide, State.RightAxis() ) > 1e-6f;
    const bool bBottom = QVector3D::dotProduct( vecSide, State.UpAxis() ) < -1e-6f;

    for ( int iLoopIndex = 0; iLoopIndex < 2; ++iLoopIndex )
    {
        auto &Label = Labels[iLoopIndex];
        Label.SetDistance( iLoopIndex == 0 ? dblRight : dblUp, dblRatio );
        const auto Extent = QSizeF( Label.Image.size() ) / dblRatio;
        const double dblX = bRight ? Rect.right() + 14 : Rect.left() - 14 - Extent.width();
        const double dblY = bBottom ? Rect.bottom() + 14 : Rect.top() - 14 - Extent.height();
        const QPointF Origin = iLoopIndex == 0 ? QPointF( Rect.center().x() - Extent.width() / 2, dblY )
                                               : QPointF( dblX, Rect.center().y() - Extent.height() / 2 );
        const QRectF Target( QPointF( std::round( Origin.x() * dblRatio ), std::round( Origin.y() * dblRatio ) ) / dblRatio, Extent );

        if ( !Visible.intersects( Target ) )
            continue;

        ScreenSprite( State, Size, Label.Image, Target, { flTint, flTint, flTint }, Sprites, Vertices );
    }
}

template <std::size_t nN>
bool intersectsFrustum( const array<QVector4D, nN> &Corners )
{
    for ( int iAxis = 0; iAxis < 3; ++iAxis )
        for ( const float flSide : { -1.0f, 1.0f } )
            if ( std::ranges::all_of( Corners, [&]( QVector4D vecP )
                                      {
                                          return vecP[iAxis] * flSide > vecP.w();
                                      } ) )
                return false;

    return true;
}

bool IntersectsFrustum( const Bounds_t &Bounds, const QMatrix4x4 &ProjectionValue )
{
    array<QVector4D, 8> Corners;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Corners.size(); ++iLoopIndex )
        Corners[iLoopIndex] = ProjectionValue * QVector4D( float( iLoopIndex & 1 ? Bounds.vecMaxs.dblX : Bounds.vecMins.dblX ),
                                                           float( iLoopIndex & 2 ? Bounds.vecMaxs.dblY : Bounds.vecMins.dblY ), float( iLoopIndex & 4 ? Bounds.vecMaxs.dblZ : Bounds.vecMins.dblZ ), 1 );

    return intersectsFrustum( Corners );
}

std::optional<SpriteBatchEntry_t> AppendSprite( const PointEntityView_t &Point, const EntityAppearance_t &EntityAppearance, const ViewState_t &View,
                                                const QMatrix4x4 &ProjectionValue, double dblNow, vector<SpriteVertex_t> &Vertices )
{
    const auto Frame = SpriteViewportFrame( Point, View, dblNow );

    if ( !Frame )
        return {};

    const auto &Sprite = *Point.Sprite;
    const auto Appearance = Sprite.bLightIcon ? EntityAppearance_t{} : EntityAppearance;
    const auto &Corners = Frame->Corners;
    array<QVector4D, 4> Clip;

    for ( std::size_t iLoopIndex = 0; iLoopIndex < Corners.size(); ++iLoopIndex )
    {
        const auto vecP = Corners[iLoopIndex];
        Clip[iLoopIndex] = ProjectionValue * QVector4D( float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ), 1.0f );

        if ( !std::isfinite( Clip[iLoopIndex].x() ) || !std::isfinite( Clip[iLoopIndex].y() ) ||
             !std::isfinite( Clip[iLoopIndex].z() ) || !std::isfinite( Clip[iLoopIndex].w() ) )
            return {};
    }

    if ( !intersectsFrustum( Clip ) )
        return {};

    const auto Format = Sprite.pPreview->Format;
    const auto Blend = Appearance.iMode || Appearance.iEffect ? Appearance.Blend() : Sprite.DrawBlend();
    const auto flOpacity = float( std::max( EntityAppearance_t::MINIMUM_OPACITY,
                                            Appearance.iMode || Appearance.iEffect ? Appearance.dblAmount : Sprite.dblOpacity ) );
    const auto vecColor = Appearance.iMode == 1 || ( Appearance.iMode && Appearance.vecColor != Vec3{} ) ? Appearance.vecColor : Sprite.vecColor;
    const bool bKeyed = Format == SpriteTextureFormat::AlphaTest;
    float flCutout = bKeyed ? 1.0f : 0.0f;

    if ( Blend == SpriteBlend::Additive )
        flCutout = bKeyed ? 4.0f : 3.0f;

    constexpr array<Vec2_t, 4> UV{ { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } } };
    const auto iFirst = quint32( Vertices.size() );

    for ( const auto iLoopIndex : { 0, 1, 2, 0, 2, 3 } )
    {
        const auto vecP = Corners[iLoopIndex];
        Vertices.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) },
                              { float( UV[iLoopIndex].dblX ), float( UV[iLoopIndex].dblY ) },
                              { float( vecColor.dblX ), float( vecColor.dblY ), float( vecColor.dblZ ), flOpacity },
                              flCutout,
                              Appearance.iMode == 1 ? -1.0f : 0.0f } );
    }

    const double dblDepth = QVector3D::dotProduct( QVector3D( float( Point.vecOrigin.dblX ), float( Point.vecOrigin.dblY ), float( Point.vecOrigin.dblZ ) ) - View.vecCameraPosition, View.CameraForward() );

    return SpriteBatchEntry_t{ Frame->pImage, iFirst, 6, Blend, dblDepth, Frame->dblDelay, {}, Point.bSelected };
}

QRhiScissor DecalScissor( const DecalView_t &Decal, const QMatrix4x4 &ProjectionValue, QSize Pixels )
{
    float flLeft = 1;
    float flRight = -1;
    float flBottom = 1;
    float flTop = -1;

    for ( const auto &Vertex : Decal.PolygonValue )
    {
        const auto vecP = Vertex.vecPosition;
        const auto vecClip = ProjectionValue * QVector4D( float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ), 1 );

        if ( !( vecClip.w() > 0 ) )
            return { 0, 0, Pixels.width(), Pixels.height() };

        const float flX = std::clamp( vecClip.x() / vecClip.w(), -1.0f, 1.0f );
        const float flY = std::clamp( vecClip.y() / vecClip.w(), -1.0f, 1.0f );
        flLeft = std::min( flLeft, flX );
        flRight = std::max( flRight, flX );
        flBottom = std::min( flBottom, flY );
        flTop = std::max( flTop, flY );
    }

    const int iX = std::max( 0, qFloor( ( flLeft + 1 ) * 0.5 * Pixels.width() ) - 1 );
    const int iY = std::max( 0, qFloor( ( flBottom + 1 ) * 0.5 * Pixels.height() ) - 1 );
    const int iXEnd = std::min( Pixels.width(), qCeil( ( flRight + 1 ) * 0.5 * Pixels.width() ) + 1 );
    const int iYEnd = std::min( Pixels.height(), qCeil( ( flTop + 1 ) * 0.5 * Pixels.height() ) + 1 );

    return { iX, iY, iXEnd - iX, iYEnd - iY };
}

std::optional<SpriteBatchEntry_t> AppendDecal( const DecalView_t &Decal, bool bSelected, const CDocument &Document, const ViewState_t &View,
                                               const QMatrix4x4 &ProjectionValue, QSize Pixels, vector<SpriteVertex_t> &Vertices,
                                               const BakedLighting_t *pLighting,
                                               const EntityAppearance_t &Appearance = {} )
{
    const Vec3 vecCamera{ View.vecCameraPosition.x(), View.vecCameraPosition.y(), View.vecCameraPosition.z() };
    const auto *pBrush = Document.FindBrush( Decal.Brush );

    if ( !pBrush || !VisibleViewportBrush( View, Decal.Brush, *pBrush ) ||
         ( View.pTerrainOverlay && View.pTerrainOverlay->pGenerated && View.pTerrainOverlay->Members.contains( Decal.Brush ) ) ||
         Decal.iFace >= pBrush->Faces().size() || !VisibleMaterialFace( pBrush->Faces()[Decal.iFace], View.Preferences ) ||
         Dot( Decal.vecNormal, View.TowardEye( Decal.vecOrigin ) ) <= 0 || Decal.PolygonValue.size() < 3 || Decal.Image.isNull() )
        return {};

    const auto iFirst = quint32( Vertices.size() );
    const auto fnTriangle = [&]( Vec3 vecA, Vec3 vecB, Vec3 vecC )
    {
        for ( const auto vecPoint : { vecA, vecB, vecC } )
        {
            const auto vecRelative = vecPoint - Decal.vecOrigin;
            const float flU = float( 0.5 + Dot( vecRelative, Decal.vecRight ) / Decal.Image.width() );
            const float flV = float( 0.5 + Dot( vecRelative, Decal.vecDown ) / Decal.Image.height() );
            const auto vecTint = Appearance.iMode == 1 ? Appearance.vecColor : Vec3{ 1, 1, 1 };
            Vertices.push_back( { { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) },
                                  { flU, flV },
                                  { float( vecTint.dblX ), float( vecTint.dblY ), float( vecTint.dblZ ), float( Appearance.dblAmount ) },
                                  Appearance.Blend() == SpriteBlend::Additive ? -2.0f : -1.0f,
                                  bSelected ? 1.0f : Appearance.iMode == 1 ? -1.0f
                                                                           : 0.0f } );
        }
    };

    const vector<TiledMaterialSurface_t> *pTiles = nullptr;

    if ( pLighting && pLighting->Version == Document.Version() &&
         !( View.pGeometryOverlay && View.pGeometryOverlay->VertexPreviews.contains( Decal.Brush ) ) )
    {
        const auto Host = pLighting->Charts.find( Decal.Brush );

        if ( Host != pLighting->Charts.end() && Decal.iFace < Host->second.size() )
            pTiles = Host->second[Decal.iFace].pMaterialTiles.get();
    }

    if ( pTiles )
    {
        for ( const auto &Tile : *pTiles )
            PolygonTriangles( Tile.Winding, std::identity{}, fnTriangle );
    }
    else
    {
        FaceTriangles( *pBrush, pBrush->Faces()[Decal.iFace], fnTriangle );
    }

    const auto vecDirection = View.CameraForward();
    const auto dblDepth = Dot( Decal.vecOrigin - vecCamera, { vecDirection.x(), vecDirection.y(), vecDirection.z() } );
    const auto Blend = Appearance.Blend() == SpriteBlend::Additive ? SpriteBlend::Additive : SpriteBlend::Alpha;

    return SpriteBatchEntry_t{ &Decal.Image, iFirst, quint32( Vertices.size() ) - iFirst, Blend, dblDepth,
                               std::numeric_limits<double>::infinity(), Blend == SpriteBlend::Alpha ? std::optional{ DecalScissor( Decal, ProjectionValue, Pixels ) } : std::nullopt, bSelected };
}

vector<Vertex_t> GridVertices( const ViewState_t &State, const QMatrix4x4 &ViewProjection )
{
    float flHalfExtent = float( State.Preferences.nGridExtent );
    const bool bCamera = State.ProjectionValue == Projection::Camera;

    if ( bCamera )
    {
        // Peter: Keep distant corners out of the rasterizer's precision limit without moving the grid origin.
        const auto &vecOrigin = State.WorkplaneGridBasis.vecOffset;
        const QVector3D vecAnchor( float( vecOrigin.dblX ), float( vecOrigin.dblY ), float( vecOrigin.dblZ ) );
        const auto vecFarCorner = ViewProjection.inverted().map( QVector3D( 1, 1, 1 ) );
        const float flReach = State.vecCameraPosition.distanceToPoint( vecAnchor ) + State.vecCameraPosition.distanceToPoint( vecFarCorner );

        while ( flHalfExtent > 2.0f * std::max( 1.0f, flReach ) )
            flHalfExtent *= 0.5f;
    }

    const auto vecRight = State.RightAxis();
    const auto vecUp = State.UpAxis();
    const auto fnCorner = [&]( int iX, int iY )
    {
        if ( bCamera )
        {
            const Vec2_t Local{ flHalfExtent * iX, flHalfExtent * iY };

            return Vertex( State.WorkplaneGridBasis.Apply( { Local.dblX, Local.dblY, 0 } ), Local, {} );
        }

        const auto vecAnchor = State.OrthoWorkplane ? State.OrthoWorkplane->vecOffset : Vec3{};
        const auto vecPoint = ( vecRight * iX + vecUp * iY ) * flHalfExtent + QVector3D( float( vecAnchor.dblX ), float( vecAnchor.dblY ), float( vecAnchor.dblZ ) );

        return Vertex( { vecPoint.x(), vecPoint.y(), vecPoint.z() }, {}, {} );
    };

    const auto A = fnCorner( -1, -1 );
    const auto B = fnCorner( 1, -1 );
    const auto C = fnCorner( 1, 1 );
    const auto D = fnCorner( -1, 1 );

    return { A, B, C, A, C, D };
}

void BindVertices( QRhiCommandBuffer &Commands, const Stream_t &Stream )
{
    const QRhiCommandBuffer::VertexInput Input( Stream.pBuffer.get(), 0 );
    Commands.setVertexInput( 0, 1, &Input );
}

}

struct CBrushViewport::Resources_t
{
    QRhi *pDevice{};
    quint64 iRenderPassID{};
    bool bNeedsInitialFrame{ true };
    unique_ptr<QRhiBuffer> pCamera;
    CLightingPreview Lighting;
    std::shared_ptr<const BakedLighting_t> pUploadedLighting;
    QImage DisplayedLightAtlas;
    qint64 iNextLightStyle{};
    unique_ptr<QRhiTexture> pLightAtlas;
    array<unique_ptr<QRhiSampler>, 2> Samplers;
    array<unique_ptr<QRhiSampler>, 2> SpriteSamplers;
    Material_t Flat;
    Material_t Missing;
    std::weak_ptr<const MaterialImages> pMaterialImages;
    std::map<QString, Material_t> Materials;
    std::weak_ptr<CLightingMaterials> pFilterProfile;
    std::map<QString, Material_t> LitMaterials;
    array<unique_ptr<QRhiSampler>, 2> MipSamplers;
    std::map<EntityId, EntityAppearance_t> Appearances;
    std::map<EntityId, std::pair<EntityAppearance_t, double>> EffectStart;
    QElapsedTimer MaterialTime;
    double dblNextCameraFrame{};
    std::weak_ptr<const SkyboxPreview_t> pCurrentSky;
    Material_t Sky;
    std::map<qint64, Material_t> SpriteMaterials;
    unique_ptr<QRhiShaderResourceBindings> pOverlayBindings;
    unique_ptr<QRhiShaderResourceBindings> pGridBindings;
    unique_ptr<QRhiGraphicsPipeline> pSurfaces;
    array<unique_ptr<QRhiGraphicsPipeline>, 2> TranslucentSurfaces;
    unique_ptr<CSelectionOutline> pOutline;
    unique_ptr<QRhiGraphicsPipeline> pBrushMask;
    unique_ptr<QRhiGraphicsPipeline> pPointMask;
    unique_ptr<QRhiGraphicsPipeline> pSolidPointMask;
    unique_ptr<QRhiGraphicsPipeline> pVertexSurfaces;
    unique_ptr<QRhiGraphicsPipeline> pWireframeContours;
    unique_ptr<QRhiGraphicsPipeline> pEdges;
    unique_ptr<QRhiGraphicsPipeline> pOrthoEdges;
    unique_ptr<QRhiGraphicsPipeline> pHandles;
    unique_ptr<QRhiGraphicsPipeline> pBlockPreview;
    unique_ptr<QRhiGraphicsPipeline> pDepthHandles;
    unique_ptr<QRhiGraphicsPipeline> pGridPipeline;
    unique_ptr<QRhiGraphicsPipeline> pWorkplaneGridPipeline;
    array<unique_ptr<QRhiGraphicsPipeline>, 3> SpritePipelines;
    array<unique_ptr<QRhiGraphicsPipeline>, 3> SolidPointPipelines;
    std::size_t nLastFaceDraws{};
    Stream_t GridMesh;
    Stream_t OriginAxes;
    vector<Vertex_t> LastGrid;
    Stream_t EditLines;
    Stream_t Connections;
    Stream_t EditHandles;
    CompilerMesh_t Hull;
    CompilerMesh_t Portals;
    Stream_t BlockPreview;
    vector<Vertex_t> LastPreview;
    Stream_t PointLines;
    Stream_t PointTriangles;
    std::shared_ptr<const PointEntityDisplay_t> pPointDisplay;
    std::optional<BrushTransform_t> PointTransform;
    bool bPointsFilled{};
    bool bOrthoModelsShown{};
    Stream_t StudioEdges;
    bool bPointsTextured{};
    bool bPointsLit{};
    bool bSpritesShown{};
    double dblPointSeconds{};
    double dblModelDistance{};
    QMatrix4x4 PointProjection;
    vector<std::size_t> VisibleModels;
    vector<std::size_t> DistantModels;
    vector<std::size_t> VisibleVolumes;
    bool bHighlightPointSurfaces{};
    bool bPointEffects{};
    QImage White{ 1, 1, QImage::Format_RGBA8888 };
    vector<SpriteBatchEntry_t> PointDraws;
    Stream_t SpriteTriangles;
    array<DimensionLabel_t, 2> DimensionLabels;
    vector<array<DimensionLabel_t, 2>> ClipLabels;
    OrthoEntityLabels_t EntityLabels;
    vector<Vertex_t> LastEditLines;
    std::shared_ptr<const PointEntityDisplay_t> pConnectionDisplay;
    QMatrix4x4 ConnectionProjection;
    QColor ConnectionColor;
    vector<Vertex_t> LastHandles;
    vector<Vertex_t> LastPointLines;
    vector<SpriteVertex_t> LastSpriteTriangles;
    OrthoBrushLayer_t OrthoBrushes;
    array<bool, 4> MaterialFilter{};
    std::map<ObjectID_t, BrushMesh_t> Brushes;
    std::map<ObjectID_t, BrushMesh_t> CopyMeshes;
    vector<BrushMesh_t> TerrainMeshes;
    std::shared_ptr<const vector<CBrush>> pTerrainGeometry;
    std::shared_ptr<const TerrainOverlay_t> pTerrainOverlay;
    std::shared_ptr<const vector<TerrainGridPatch_t>> pTerrainGrid;
    Stream_t TerrainGridLines;
    qreal dblTerrainGripScale{};
    Stream_t TerrainLines;
    Stream_t TerrainHandle;
    std::shared_ptr<const std::set<FaceID_t>> pFaceMask;
    std::optional<DocumentVersion_t> Version;

    Material_t CreateMaterial( const QImage &Image, bool bSprite = false, bool bMipmapped = false )
    {
        Material_t ResultValue;
        const auto Usage = bMipmapped ? QRhiTexture::MipMapped : QRhiTexture::Flags{};
        ResultValue.pTexture.reset( pDevice->newTexture( QRhiTexture::RGBA8, Image.size(), 1, Usage ) );
        Require( ResultValue.pTexture->create(), "Could not allocate a brush material." );

        using Binding = QRhiShaderResourceBinding;
        const auto &Filtering = bSprite ? SpriteSamplers : Samplers;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Filtering.size(); ++iLoopIndex )
        {
            auto &pBindings = ResultValue.Bindings[iLoopIndex];
            pBindings.reset( pDevice->newShaderResourceBindings() );
            pBindings->setBindings( { Binding::uniformBuffer( 0, Binding::VertexStage | Binding::FragmentStage, pCamera.get() ),
                                      Binding::sampledTexture( 1, Binding::FragmentStage, ResultValue.pTexture.get(),
                                                               bMipmapped ? MipSamplers[iLoopIndex].get() : Filtering[iLoopIndex].get() ),
                                      Binding::sampledTexture( 2, Binding::FragmentStage, pLightAtlas.get(), SpriteSamplers[1].get() ) } );
            Require( pBindings->create(), "Could not bind a brush material." );
        }

        return ResultValue;
    }

    void CreateScene( QRhiCommandBuffer &Commands )
    {
        MaterialTime.start();
        White.fill( Qt::white );
        pCamera.reset( pDevice->newBuffer( QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof( CameraUniform_t ) ) );
        Require( pCamera->create(), "Could not allocate the camera uniform buffer." );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Samplers.size(); ++iLoopIndex )
        {
            auto Filter = iLoopIndex == 0 ? QRhiSampler::Nearest : QRhiSampler::Linear;
            Samplers[iLoopIndex].reset( pDevice->newSampler( Filter, Filter, QRhiSampler::None, QRhiSampler::Repeat, QRhiSampler::Repeat ) );
            Require( Samplers[iLoopIndex]->create(), "Could not initialize texture filtering." );

            MipSamplers[iLoopIndex].reset( pDevice->newSampler( Filter, Filter, Filter, QRhiSampler::Repeat, QRhiSampler::Repeat ) );
            Require( MipSamplers[iLoopIndex]->create(), "Could not initialize lighting texture filtering." );

            SpriteSamplers[iLoopIndex].reset( pDevice->newSampler( Filter, Filter, QRhiSampler::None,
                                                                   QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge ) );
            Require( SpriteSamplers[iLoopIndex]->create(), "Could not initialize sprite filtering." );
        }

        QImage Solid( 1, 1, QImage::Format_RGBA8888 );
        pLightAtlas.reset( pDevice->newTexture( QRhiTexture::RGBA8, QSize( 1, 1 ) ) );
        Require( pLightAtlas->create(), "Could not allocate the lighting atlas." );

        Solid.fill( QColor( 193, 205, 217 ) );
        auto Pattern = MissingMaterial();
        Flat = CreateMaterial( Solid );
        Missing = CreateMaterial( Pattern );
        using Binding = QRhiShaderResourceBinding;
        pOverlayBindings.reset( pDevice->newShaderResourceBindings() );
        pOverlayBindings->setBindings( { Binding::uniformBuffer( 0, Binding::VertexStage, pCamera.get() ) } );
        Require( pOverlayBindings->create(), "Could not bind edge uniforms." );

        pGridBindings.reset( pDevice->newShaderResourceBindings() );
        pGridBindings->setBindings( { Binding::uniformBuffer( 0, Binding::VertexStage | Binding::FragmentStage, pCamera.get() ) } );
        Require( pGridBindings->create(), "Could not bind grid uniforms." );

        auto pUpdates = pDevice->nextResourceUpdateBatch();
        auto Release = qScopeGuard( [pUpdates]
                                    {
                                        pUpdates->release();
                                    } );

        pUpdates->uploadTexture( Flat.pTexture.get(), Solid );
        pUpdates->uploadTexture( Missing.pTexture.get(), Pattern );

        QImage Ambient( 1, 1, QImage::Format_RGBA8888 );
        Ambient.fill( QColor( 31, 31, 31 ) );
        pUpdates->uploadTexture( pLightAtlas.get(), Ambient );
        Commands.resourceUpdate( pUpdates );
        Release.dismiss();
    }

    unique_ptr<QRhiGraphicsPipeline> CreatePipeline( Pipeline KindValue, QRhiRenderPassDescriptor *pPass,
                                                     QRhiGraphicsPipeline::CullMode Cull = QRhiGraphicsPipeline::None )
    {
        const bool bLine = KindValue == Pipeline::Edges || KindValue == Pipeline::OrthoEdges;
        const bool bPreview = KindValue == Pipeline::BlockPreview;
        const bool bOverlay = bPreview || bLine || KindValue == Pipeline::Handles || KindValue == Pipeline::DepthHandles;
        const bool bBlendedSprite = KindValue == Pipeline::SpriteAlpha || KindValue == Pipeline::SpriteAdditive;
        const bool bSprite = bBlendedSprite || KindValue == Pipeline::SpriteOpaque || KindValue == Pipeline::MaskPoint;
        const bool bWorkplane = KindValue == Pipeline::WorkplaneGrid;
        const bool bGrid = KindValue == Pipeline::Grid || bWorkplane;
        QString strSource = QStringLiteral( "surface" );

        if ( bOverlay )
            strSource = QStringLiteral( "overlay" );
        else if ( bGrid )
            strSource = bWorkplane ? QStringLiteral( "workplane" ) : QStringLiteral( "grid" );
        else if ( bSprite )
            strSource = QStringLiteral( "sprite" );

        QRhiVertexInputLayout Layout;
        using Attribute = QRhiVertexInputAttribute;
        const Attribute PositionValue( 0, 0, Attribute::Float3, offsetof( Vertex_t, PositionValue ) );
        const Attribute UV( 0, 1, Attribute::Float2, offsetof( Vertex_t, Coordinates ) );
        const Attribute Color( 0, 2, Attribute::Float3, offsetof( Vertex_t, Color ) );
        const bool bTranslucentSurface = KindValue == Pipeline::SurfaceAlpha || KindValue == Pipeline::SurfaceAdditive;
        const bool bSurface = KindValue == Pipeline::Surface || KindValue == Pipeline::VertexSurface || bTranslucentSurface || KindValue == Pipeline::MaskSurface;

        if ( bSurface )
        {
            Layout.setBindings( { { sizeof( SurfaceVertex_t ) } } );
            Layout.setAttributes( { { 0, 0, Attribute::Float3, offsetof( SurfaceVertex_t, PositionValue ) },
                                    { 0, 1, Attribute::Float2, offsetof( SurfaceVertex_t, Texels ) },
                                    { 0, 2, Attribute::Float, offsetof( SurfaceVertex_t, flLight ) },
                                    { 0, 3, Attribute::Float3, offsetof( SurfaceVertex_t, GridOffsets ) },
                                    { 0, 4, Attribute::UInt, offsetof( SurfaceVertex_t, iSurfaceFlags ) },
                                    { 0, 5, Attribute::Float4, offsetof( SurfaceVertex_t, Color ) },
                                    { 0, 6, Attribute::Float, offsetof( SurfaceVertex_t, flScroll ) },
                                    { 0, 7, Attribute::Float3, offsetof( SurfaceVertex_t, LightUVWave ) } } );
        }
        else if ( bSprite )
        {
            Layout.setBindings( { { sizeof( SpriteVertex_t ) } } );
            Layout.setAttributes( { { 0, 0, Attribute::Float3, offsetof( SpriteVertex_t, PositionValue ) },
                                    { 0, 1, Attribute::Float2, offsetof( SpriteVertex_t, Coordinates ) },
                                    { 0, 2, Attribute::Float4, offsetof( SpriteVertex_t, Color ) },
                                    { 0, 3, Attribute::Float, offsetof( SpriteVertex_t, flAlphaTest ) },
                                    { 0, 4, Attribute::Float, offsetof( SpriteVertex_t, flSelected ) } } );
        }
        else if ( bWorkplane )
        {
            Layout.setBindings( { { sizeof( Vertex_t ) } } );
            Layout.setAttributes( { PositionValue, UV } );
        }
        else if ( KindValue == Pipeline::Grid )
        {
            Layout.setBindings( { { sizeof( Vertex_t ) } } );
            Layout.setAttributes( { PositionValue } );
        }
        else
        {
            Layout.setBindings( { { sizeof( Vertex_t ) } } );
            Layout.setAttributes( { PositionValue, UV, Color, { 0, 3, Attribute::Float4, offsetof( Vertex_t, flDash ) } } );
        }

        auto pPipeline = unique_ptr<QRhiGraphicsPipeline>( pDevice->newGraphicsPipeline() );
        pPipeline->setVertexInputLayout( Layout );
        const auto strFragment = KindValue == Pipeline::MaskSurface ? QStringLiteral( "brushmask" ) : KindValue == Pipeline::MaskPoint ? QStringLiteral( "pointmask" )
                                                                                                                                       : strSource;
        pPipeline->setShaderStages( { { QRhiShaderStage::Vertex, Shader( strSource + ".vert" ) },
                                      { QRhiShaderStage::Fragment, Shader( strFragment + ".frag" ) } } );
        pPipeline->setTopology( bLine ? QRhiGraphicsPipeline::Lines : QRhiGraphicsPipeline::Triangles );
        pPipeline->setCullMode( Cull );
        const bool bWritesDepth = ( bSurface && !bTranslucentSurface && KindValue != Pipeline::MaskSurface ) || KindValue == Pipeline::Edges ||
                                  KindValue == Pipeline::DepthHandles || KindValue == Pipeline::SpriteOpaque;
        pPipeline->setDepthTest( bPreview || bWritesDepth || bBlendedSprite || bTranslucentSurface || bWorkplane );
        pPipeline->setDepthWrite( bWritesDepth );
        pPipeline->setDepthOp( QRhiGraphicsPipeline::LessOrEqual );

        if ( KindValue == Pipeline::SpriteAlpha )
            pPipeline->setFlags( QRhiGraphicsPipeline::UsesScissor );

        if ( KindValue == Pipeline::VertexSurface )
        {
            pPipeline->setDepthBias( 1 );
            pPipeline->setSlopeScaledDepthBias( 1.0f );
        }

        // Peter: Vertex grips precede opaque walls. Mask them out of the grid unless a nearer face covers them.
        if ( KindValue == Pipeline::DepthHandles || KindValue == Pipeline::Surface || bWorkplane )
        {
            QRhiGraphicsPipeline::StencilOpState Stencil;

            if ( KindValue == Pipeline::DepthHandles )
            {
                Stencil.passOp = QRhiGraphicsPipeline::IncrementAndClamp;
                Stencil.depthFailOp = QRhiGraphicsPipeline::IncrementAndClamp;
            }
            else if ( KindValue == Pipeline::Surface )
            {
                Stencil.passOp = QRhiGraphicsPipeline::StencilZero;
            }
            else
            {
                Stencil.compareOp = QRhiGraphicsPipeline::Equal;
            }

            pPipeline->setStencilTest( true );
            pPipeline->setStencilFront( Stencil );
            pPipeline->setStencilBack( Stencil );
        }

        if ( bWorkplane || bPreview )
        {
            pPipeline->setDepthBias( -2 );
            pPipeline->setSlopeScaledDepthBias( -1.0f );
        }

        if ( bPreview || bBlendedSprite || bTranslucentSurface || bWorkplane || KindValue == Pipeline::Handles )
        {
            QRhiGraphicsPipeline::TargetBlend Blend;
            Blend.enable = true;
            Blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
            Blend.dstColor = KindValue == Pipeline::SpriteAdditive || KindValue == Pipeline::SurfaceAdditive ? QRhiGraphicsPipeline::One : QRhiGraphicsPipeline::OneMinusSrcAlpha;
            pPipeline->setTargetBlends( { Blend } );
        }

        pPipeline->setSampleCount( 1 );
        pPipeline->setShaderResourceBindings( bOverlay ? pOverlayBindings.get() : bGrid ? pGridBindings.get()
                                                                                        : Flat.Bindings[0].get() );
        pPipeline->setRenderPassDescriptor( pPass );
        DiagnosticEvent( "Create viewport graphics pipeline" );
        Require( pPipeline->create(), "Could not create a viewport graphics pipeline." );

        return pPipeline;
    }
};

CBrushViewport::CBrushViewport( const CDocument &Document, const ViewState_t &State, QWidget *pParent )
    : QRhiWidget( pParent ), m_Document( Document ), m_State( State )
{
    RegisterViewportShaders();
    setApi( Api::Vulkan );
    setColorBufferFormat( TextureFormat::RGBA8 );
    setSampleCount( 1 );
    m_SpriteTimer.setSingleShot( true );
    m_SpriteTimer.setTimerType( Qt::PreciseTimer );
    connect( &m_SpriteTimer, &QTimer::timeout, this, &CBrushViewport::RequestFrame );
    m_LightingFrameTimer.setSingleShot( true );
    m_LightingFrameTimer.setTimerType( Qt::PreciseTimer );
    connect( &m_LightingFrameTimer, &QTimer::timeout, this, &CBrushViewport::RequestFrame );
    connect( this, &QRhiWidget::frameSubmitted, this, [this]
             {
                 if ( m_iLastSubmittedRecording != m_nRenderedFrames )
                 {
                     m_iLastSubmittedRecording = m_nRenderedFrames;
                     ++m_iSubmittedDraws;
                     m_LastSubmission.start();
                 }
             } );
    connect( this, &QRhiWidget::renderFailed, this, [this]
             {
                 Fail( QStringLiteral( "Qt could not initialize the Vulkan viewport." ) );
             } );
    connect( qApp, &QGuiApplication::applicationStateChanged, this, [this]( Qt::ApplicationState State )
             {
                 if ( State != Qt::ApplicationActive )
                     m_SpriteTimer.stop();
                 else if ( m_State.ProjectionValue == Projection::Camera )
                     RequestFrame();
             } );
}

CBrushViewport::~CBrushViewport() = default;

void CBrushViewport::Fail( const QString &strError )
{
    m_SpriteTimer.stop();

    if ( strError == m_strError )
        return;

    m_strError = strError;
    qWarning().noquote() << "Claw viewport:" << strError;

    if ( !m_pErrorLabel )
    {
        m_pErrorLabel = new QLabel( this );
        m_pErrorLabel->setWordWrap( true );
        m_pErrorLabel->setMargin( 8 );
        m_pErrorLabel->setAlignment( Qt::AlignCenter );
        m_pErrorLabel->setAutoFillBackground( true );
        m_pErrorLabel->setAttribute( Qt::WA_TransparentForMouseEvents );
        m_pErrorLabel->setGeometry( rect() );
    }

    m_pErrorLabel->setText( strError );
    m_pErrorLabel->show();
    m_pErrorLabel->raise();
}

bool CBrushViewport::CanRender() const
{
    return m_State.ProjectionValue != Projection::Camera ||
           QGuiApplication::applicationState() == Qt::ApplicationActive;
}

void CBrushViewport::RetryFailedLightingBake()
{
    if ( m_pResources )
        m_pResources->Lighting.RetryFailedBake();

    RequestFrame();
}

void CBrushViewport::RequestFrame()
{
    if ( CanRender() && isVisible() )
    {
        if ( m_pResources && m_State.FilledCamera() && m_State.DisplayModeValue == DisplayMode::LightingPreview )
            UpdateLighting();

        m_LightingFrameTimer.stop();
        m_bFrameRequested = true;
        ++m_nScheduledFrames;
        update();
    }
}

void CBrushViewport::UpdateLighting()
{
    static const std::map<EntityId, Vec3> NoDrag;
    const auto &Moving = m_State.pPointEntities ? m_State.pPointEntities->LightingDrag : NoDrag;
    m_pResources->Lighting.Update( m_Document, CameraLightingInputs( m_State ), Moving, [pView = QPointer<CBrushViewport>( this )]
                                   {
                                       if ( pView )
                                           pView->QueueLightingFrame();
                                   },
                                   m_State.bFastLightingBake );
}

void CBrushViewport::QueueLightingFrame()
{
    if ( m_bFrameRequested || m_LightingFrameTimer.isActive() || !m_pResources || !CanRender() || !isVisible() ||
         !m_State.FilledCamera() || m_State.DisplayModeValue != DisplayMode::LightingPreview )
        return;

    UpdateLighting();
    static const std::map<EntityId, Vec3> NoDrag;
    const auto &Moving = m_State.pPointEntities ? m_State.pPointEntities->LightingDrag : NoDrag;
    const auto &Lighting = m_pResources->Lighting;

    if ( Lighting.GetResult() == m_pResources->pUploadedLighting && Lighting.FrameStatus( m_Document.Version(), Moving ) == m_strLightingStatus &&
         Lighting.Diagnostic() == m_strLightingDiagnostic )
        return;

    const double dblHz = screen() ? screen()->refreshRate() : 60.0;
    const int iInterval = int( std::ceil( 1000.0 / std::clamp( dblHz, 60.0, 240.0 ) ) );
    const int nDelay = m_LastSubmission.isValid() ? int( std::max<qint64>( 0, iInterval - m_LastSubmission.elapsed() ) ) : 0;
    m_LightingFrameTimer.start( nDelay );
}

void CBrushViewport::ApplyEdit( const EditResult &ResultValue )
{
    if ( ResultValue.Version.iDocumentID != m_Document.Version().iDocumentID )
        return;

    if ( m_pResources && m_pResources->Version && ResultValue.Version == m_Document.Version() &&
         ResultValue.Version.iRevision - m_pResources->Version->iRevision == 1 )
    {
        for ( const auto &Change : ResultValue.Changes )
        {
            m_pResources->Brushes.erase( Change.ID );
            m_pResources->OrthoBrushes.Invalidate( Change.ID );
        }

        if ( ResultValue.bMetadataChanged )
            m_pResources->OrthoBrushes.Batches.clear();

        m_pResources->Appearances.clear();
        m_pResources->Version = ResultValue.Version;
    }

    RequestFrame();
}

void CBrushViewport::SetMaterialImage( const QString &strName, const QImage &Image )
{
    const auto strKey = strName.toCaseFolded();

    if ( Image.isNull() )
        m_Materials.remove( strKey );
    else
        m_Materials.insert( strKey, Image.convertToFormat( QImage::Format_RGBA8888 ).copy() );

    if ( m_pResources )
    {
        m_pResources->Materials.erase( strKey );
        m_pResources->LitMaterials.erase( strKey );
    }

    RequestFrame();
}

void CBrushViewport::initialize( QRhiCommandBuffer *pCommands )
{
    try
    {
        if ( m_pResources && m_pResources->pDevice != rhi() )
            releaseResources();

        if ( !m_strError.isEmpty() )
            return;

        Require( renderTarget() && renderTarget()->sampleCount() == 1 && depthStencilBuffer() &&
                     colorTexture() && colorTexture()->format() == QRhiTexture::RGBA8,
                 "The viewport requires a single-sample RGBA8 target with depth." );

        if ( !m_pResources )
        {
            QString strError;

            if ( !VerifyViewportVulkan( rhi(), strError ) )
            {
                Fail( strError );

                return;
            }

            m_pResources = std::make_unique<Resources_t>();
            m_pResources->pDevice = rhi();
            m_pResources->CreateScene( *pCommands );
        }

        auto &Res = *m_pResources;
        auto pPass = renderTarget()->renderPassDescriptor();

        if ( !Res.pSurfaces || Res.iRenderPassID != pPass->globalResourceId() )
        {
            Res.pSurfaces = Res.CreatePipeline( Pipeline::Surface, pPass, QRhiGraphicsPipeline::Back );
            Res.pBrushMask.reset();
            Res.pPointMask.reset();
            Res.pSolidPointMask.reset();
            Res.pOutline.reset();

            for ( auto &pPipeline : Res.TranslucentSurfaces )
                pPipeline.reset();

            Res.pVertexSurfaces.reset();
            Res.pWireframeContours = Res.CreatePipeline( Pipeline::Surface, pPass );
            Res.pEdges = Res.CreatePipeline( Pipeline::Edges, pPass );
            Res.pOrthoEdges = Res.CreatePipeline( Pipeline::OrthoEdges, pPass );
            Res.pHandles = Res.CreatePipeline( Pipeline::Handles, pPass );
            Res.pBlockPreview.reset();
            Res.pDepthHandles.reset();
            Res.pGridPipeline = Res.CreatePipeline( Pipeline::Grid, pPass );
            Res.pWorkplaneGridPipeline.reset();

            Res.SpritePipelines = {};
            Res.SolidPointPipelines = {};

            Res.iRenderPassID = pPass->globalResourceId();
        }

        Res.bNeedsInitialFrame = true;
    }
    catch ( const std::exception &Error )
    {
        Fail( QString::fromUtf8( Error.what() ) );
    }
}

void CBrushViewport::releaseResources()
{
    m_SpriteTimer.stop();
    m_pResources.reset();
    m_strError.clear();

    if ( m_pErrorLabel )
        m_pErrorLabel->hide();
}

void CBrushViewport::hideEvent( QHideEvent *pEvent )
{
    m_SpriteTimer.stop();
    m_LightingFrameTimer.stop();
    m_bFrameRequested = false;
    QRhiWidget::hideEvent( pEvent );
}

void CBrushViewport::resizeEvent( QResizeEvent *pEvent )
{
    QRhiWidget::resizeEvent( pEvent );

    if ( m_pErrorLabel )
        m_pErrorLabel->setGeometry( rect() );
}

void CBrushViewport::render( QRhiCommandBuffer *pCommands )
{
    m_bFrameRequested = false;
    m_LightingFrameTimer.stop();

    if ( !m_pResources || !m_strError.isEmpty() || size().isEmpty() ||
         ( !CanRender() && !m_pResources->bNeedsInitialFrame ) )
        return;

    QElapsedTimer Elapsed;
    Elapsed.start();

    try
    {
        auto &Res = *m_pResources;
        Require( !Res.pDevice->isDeviceLost(), "The viewport Vulkan device was lost." );

        if ( Res.Version != m_Document.Version() )
        {
            Res.Brushes.clear();
            Res.OrthoBrushes.Batches.clear();
            Res.Appearances.clear();
            Res.Version = m_Document.Version();
        }

        const auto &pMaterialImages = m_State.pMaterialImages;

        if ( Res.pMaterialImages.owner_before( pMaterialImages ) || pMaterialImages.owner_before( Res.pMaterialImages ) )
        {
            Res.Materials.clear();
            Res.LitMaterials.clear();
            Res.pMaterialImages = pMaterialImages;
        }

        const auto pMask = m_State.bFaceMaskVisible ? m_State.pFaceMask : nullptr;

        if ( Res.pFaceMask != pMask )
        {
            const auto fnInvalidate = [&]( const std::shared_ptr<const std::set<FaceID_t>> &pFaces )
            {
                if ( pFaces )
                {
                    ObjectID_t Previous{};

                    for ( const auto &Face : *pFaces )
                    {
                        if ( Face.Brush == Previous )
                            continue;

                        if ( const auto Mesh = Res.Brushes.find( Face.Brush ); Mesh != Res.Brushes.end() )
                            Mesh->second.Triangles.nCount = 0;

                        Previous = Face.Brush;
                    }
                }
            };

            fnInvalidate( Res.pFaceMask );
            fnInvalidate( pMask );
            Res.pFaceMask = pMask;
        }

        const auto ViewProjection = m_State.ViewProjection( size() );
        const auto ProjectionValue = Res.pDevice->clipSpaceCorrMatrix() * ViewProjection;
        const auto &Prefs = m_State.Preferences;

        const array MaterialFilter{ Prefs.bShowHintSkip, Prefs.bShowTriggers, Prefs.bShowClip, Prefs.bShowNullFaces };

        if ( Res.MaterialFilter != MaterialFilter )
        {
            Res.MaterialFilter = MaterialFilter;
            Res.OrthoBrushes.Batches.clear();
            Res.EntityLabels.Layout.reset();

            for ( auto &[ID, Mesh] : Res.Brushes )
                Mesh.MaterialVisible.reset();
        }

        const bool bCamera = m_State.ProjectionValue == Projection::Camera;
        const double dblAnimationInterval = bCamera ? 1.0 / 60 : 1.0 / 30;
        const double dblSeconds = Res.MaterialTime.nsecsElapsed() / 1e9;
        const double dblMotionSeconds = EntityMotionSeconds();
        double dblMaterialDelay = std::numeric_limits<double>::infinity();
        const auto vecForward = m_State.CameraForward();
        const Vec3 vecDirection{ vecForward.x(), vecForward.y(), vecForward.z() };
        const Vec3 vecEye{ m_State.vecCameraPosition.x(), m_State.vecCameraPosition.y(), m_State.vecCameraPosition.z() };
        const auto fnDepthAt = [&]( Vec3 vecPoint )
        {
            return Dot( vecPoint - vecEye, vecDirection );
        };

        const auto fnStyleAt = [&]( std::optional<EntityId> Owner, double dblDepth, bool bPreviewOpacity = true )
        {
            if ( !Owner )
                return EntityAppearance_t{};

            auto [Entry, bAdded] = Res.Appearances.try_emplace( *Owner );

            if ( bAdded )
                if ( const auto *pEntity = m_Document.FindEntity( *Owner ) )
                    Entry->second = EntityAppearance( *pEntity );

            auto Style = Entry->second;

            // Peter: Alpha is an FGD preview rule. Resolve it after the cache
            // lookup so changing game data never changes an authored render mode.
            if ( m_State.pPointEntities && m_State.pPointEntities->AlphaEntities.contains( *Owner ) )
                Style.ApplyFGDAlpha();

            if ( !bPreviewOpacity )
            {
                Style.dblAmount = 1.0;

                return Style;
            }

            double dblElapsed = dblSeconds;

            if ( Style.TimeDependent() )
            {
                auto [Start, bInserted] = Res.EffectStart.try_emplace( *Owner, Style, dblSeconds );

                if ( !bInserted && Start->second.first != Style )
                    Start->second = { Style, dblSeconds };

                dblElapsed -= Start->second.second;
                dblMaterialDelay = std::min( dblMaterialDelay, dblAnimationInterval );
            }
            else
            {
                Res.EffectStart.erase( *Owner );
            }

            if ( Style.iEffect == 18 )
                Style.dblStretch += std::clamp( dblElapsed * 10, 0.0, 1.0 );

            Style.dblAmount = Style.Opacity( dblElapsed, dblDepth );

            return Style;
        };

        const bool bVertexCamera = bCamera && m_State.Tool == ViewTool::Vertex;

        if ( bVertexCamera && !Res.pVertexSurfaces )
        {
            auto pPass = renderTarget()->renderPassDescriptor();
            Res.pVertexSurfaces = Res.CreatePipeline( Pipeline::VertexSurface, pPass, QRhiGraphicsPipeline::Back );
        }

        const auto &pTerrain = m_State.pTerrainOverlay;

        if ( pTerrain && bCamera && !Res.pDepthHandles )
            Res.pDepthHandles = Res.CreatePipeline( Pipeline::DepthHandles, renderTarget()->renderPassDescriptor() );

        const bool bFilled = m_State.FilledCamera();
        const bool bTextured = bFilled && m_State.TexturedCamera();
        auto pUpdates = Res.pDevice->nextResourceUpdateBatch();
        auto Release = qScopeGuard( [pUpdates]
                                    {
                                        pUpdates->release();
                                    } );

        const bool bLit = bFilled && m_State.DisplayModeValue == DisplayMode::LightingPreview;
        const auto pInputs = bLit ? CameraLightingInputs( m_State ) : nullptr;
        const auto pFilteredMaterials = pInputs ? pInputs->pFilteredMaterials : nullptr;
        bool bMaterialPending = false;

        if ( Res.pFilterProfile.lock() != pFilteredMaterials )
        {
            Res.LitMaterials.clear();
            Res.pFilterProfile = pFilteredMaterials;
        }

        if ( bLit )
        {
            static const std::map<EntityId, Vec3> NoDrag;
            const auto &Moving = m_State.pPointEntities ? m_State.pPointEntities->LightingDrag : NoDrag;
            UpdateLighting();
            m_strLightingStatus = Res.Lighting.FrameStatus( m_Document.Version(), Moving );
            m_strLightingDiagnostic = Res.Lighting.Diagnostic();

            if ( m_State.pTextureLights && m_State.pTextureLights->pCompiled )
                dblMaterialDelay = std::min( dblMaterialDelay, 2.0 );
        }
        else
        {
            Res.Lighting.Cancel();
            m_strLightingStatus.clear();
            m_strLightingDiagnostic.clear();
        }

        const auto pLighting = bLit ? Res.Lighting.GetResult() : nullptr;

        if ( !pLighting && Res.pUploadedLighting )
        {
            Res.pUploadedLighting.reset();
            Res.DisplayedLightAtlas = {};
        }

        const bool bLightingChanged = pLighting && pLighting != Res.pUploadedLighting;
        const auto iLightTick = qint64( std::floor( 10 * dblMotionSeconds ) );
        const bool bStyleChanged = pLighting && pLighting->pAnimation && iLightTick >= Res.iNextLightStyle;

        if ( bLightingChanged || bStyleChanged )
        {
            if ( Res.pLightAtlas->pixelSize() != pLighting->Atlas.size() )
            {
                Res.pLightAtlas->setPixelSize( pLighting->Atlas.size() );
                Require( Res.pLightAtlas->create(), "Could not resize the lighting atlas." );
            }

            Res.DisplayedLightAtlas = pLighting->AtlasAt( iLightTick );
            pUpdates->uploadTexture( Res.pLightAtlas.get(), Res.DisplayedLightAtlas );
            Res.iNextLightStyle = pLighting->NextStyleChange( iLightTick );
        }

        if ( pLighting && pLighting->pAnimation )
            dblMaterialDelay = std::min( dblMaterialDelay, Res.iNextLightStyle / 10.0 - dblMotionSeconds );

        if ( bLightingChanged )
        {
            for ( auto &[ID, Mesh] : Res.Brushes )
            {
                const auto &pPrior = Res.pUploadedLighting;
                const auto Found = pLighting->Charts.find( ID );

                if ( !pPrior || pPrior->Atlas.size() != pLighting->Atlas.size() || Found == pLighting->Charts.end() )
                {
                    Mesh.Triangles.nCount = 0;
                }
                else
                {
                    const auto Old = pPrior->Charts.find( ID );

                    if ( Old == pPrior->Charts.end() || Old->second != Found->second )
                        Mesh.Triangles.nCount = 0;
                }
            }

            Res.pUploadedLighting = pLighting;
        }

        const bool bDirectionalShade = !bLit && m_State.DisplayModeValue != DisplayMode::Textured;
        const bool bObjectSelection = m_State.Tool != ViewTool::Face && m_State.Tool != ViewTool::Vertex;
        const bool bCameraClip = bCamera && m_State.Tool == ViewTool::Clip && Prefs.bWorldBuilding &&
                                 m_State.pGeometryOverlay && m_State.pGeometryOverlay->bClipping;
        const bool bFillSelection = bFilled && bObjectSelection && !bCameraClip;
        const bool bShowGrid = !bCamera && m_State.bGridVisible;
        const bool bSurfaceGrid = bCamera && m_State.bCameraGridVisible;
        const bool bWorkplaneGrid = bCamera && m_State.Preferences.bWorldBuilding && m_State.bWorkplaneGridVisible;
        const float flBackground = bCamera || Prefs.bWhiteOnBlack ? 0.0f : 1.0f;
        CameraUniform_t Uniform{};
        const auto fnColor = [&]( ViewColors_t::Index i ) -> array<float, 4>
        {
            const auto &Color = Prefs.Colors.Values[i];

            return { Color.redF(), Color.greenF(), Color.blueF(), Color.isValid() ? 1.0f : 0.0f };
        };
        Uniform.Background = fnColor( ViewColors_t::Background );
        Uniform.MinorGrid = fnColor( ViewColors_t::MinorGrid );
        Uniform.MajorGrid = fnColor( ViewColors_t::MajorGrid );
        Uniform.LightTransfer = { pLighting ? float( pLighting->dblTextureGamma ) : 1.0f,
                                  pLighting ? float( pLighting->dblOverbright ) : 1.0f,
                                  m_State.pTextureLights && m_State.pTextureLights->Gamma.Engine == GameEngine::Xash3D ? 1.0f : 0.0f,
                                  pLighting ? ( Prefs.bFilterTextures ? 2.0f : 1.0f ) : 0.0f };
        Uniform.MaterialFilter[0] = m_State.pTextureLights ? float( m_State.pTextureLights->dblMaxAnisotropy ) : 1.0f;
        Uniform.MaterialFilter[1] = pInputs && pInputs->Gamma.bClassicPreview ? 1.0f : 0.0f;
        Uniform.OrthoRay = { vecForward.x(), vecForward.y(), vecForward.z(), m_State.OrthoCamera() ? 1.0f : 0.0f };
        Uniform.EyeTime = { m_State.vecCameraPosition.x(), m_State.vecCameraPosition.y(), m_State.vecCameraPosition.z(),
                            Prefs.bAnimateMaterials ? float( dblSeconds ) : -1.0f };
        std::copy_n( ProjectionValue.constData(), 16, Uniform.ProjectionValue.begin() );
        const auto Pixels = renderTarget()->pixelSize();
        Uniform.PixelScale = { 2.0f / float( width() ), 2.0f / float( height() ), float( Pixels.width() ), float( Pixels.height() ) };
        int iDisplayStep = std::max( 1, m_State.nGridSize );
        const double dblPixelRatio = std::min( double( Pixels.width() ) / width(), double( Pixels.height() ) / height() );
        const double dblMinimumSpacing = Prefs.bHideSmallGrid ? 4.0 : 2.0 / dblPixelRatio;

        if ( bShowGrid )
        {
            while ( iDisplayStep < 4096 && m_State.dblZoom * iDisplayStep < dblMinimumSpacing )
                iDisplayStep *= 2;
        }

        const auto flGridStep = bWorkplaneGrid && m_State.dblWorkplaneStep > 0 ? float( m_State.dblWorkplaneStep ) : float( iDisplayStep );
        Uniform.Grid = { flGridStep, Prefs.bHighlightGridLines ? flGridStep * Prefs.iHighlightEvery : 0.0f,
                         Prefs.bHighlight64 && ( bCamera || 64 * m_State.dblZoom >= dblMinimumSpacing ) ? 64.0f : 0.0f, 0 };
        Uniform.Style = { flBackground, std::clamp( Prefs.iGridIntensity / 100.0f, 0.0f, 1.0f ),
                          Prefs.bDottedGrid && !bCamera ? 1.0f : 0.0f,
                          bSurfaceGrid ? ( bFilled ? 1.0f : 2.0f ) : 0.0f };

        if ( bShowGrid )
        {
            const auto vecAnchor = m_State.OrthoWorkplane ? m_State.OrthoWorkplane->vecOffset : Vec3{};
            const auto vecCenter = m_State.vecCenter - QVector3D( float( vecAnchor.dblX ), float( vecAnchor.dblY ), float( vecAnchor.dblZ ) );
            Uniform.GridTransform = { QVector3D::dotProduct( vecCenter, m_State.RightAxis() ),
                                      QVector3D::dotProduct( vecCenter, m_State.UpAxis() ),
                                      float( m_State.dblZoom * Pixels.width() / width() ),
                                      float( -m_State.dblZoom * Pixels.height() / height() ) };
        }

        pUpdates->updateDynamicBuffer( Res.pCamera.get(), 0, sizeof( Uniform ), &Uniform );

        if ( Res.pCurrentSky.owner_before( m_State.pSkybox ) || m_State.pSkybox.owner_before( Res.pCurrentSky ) )
        {
            Res.Sky = {};
            Res.pCurrentSky = m_State.pSkybox;

            if ( m_State.pSkybox && !m_State.pSkybox->Atlas.isNull() )
            {
                Res.Sky = Res.CreateMaterial( m_State.pSkybox->Atlas );
                pUpdates->uploadTexture( Res.Sky.pTexture.get(), FilteredTexture( m_State.pSkybox->Atlas ) );
            }
        }

        if ( bWorkplaneGrid && !Res.pWorkplaneGridPipeline )
            Res.pWorkplaneGridPipeline = Res.CreatePipeline( Pipeline::WorkplaneGrid, renderTarget()->renderPassDescriptor() );

        if ( bShowGrid || bWorkplaneGrid )
        {
            auto Grid = GridVertices( m_State, ViewProjection );

            if ( Grid != Res.LastGrid )
            {
                Upload( *Res.pDevice, *pUpdates, Res.GridMesh, Grid );
                Res.LastGrid = std::move( Grid );
            }
        }

        struct Draw_t
        {
            const Stream_t *pStream;
            QRhiShaderResourceBindings *pBindings;
            quint32 iFirst;
            quint32 nCount;
            QRhiGraphicsPipeline *pPipeline{};
            double dblDepth{};
            std::optional<QRhiScissor> Scissor{};
        };

        vector<Draw_t> Faces;
        vector<Draw_t> VertexFaces;
        vector<Draw_t> Edges;
        vector<Draw_t> Blended;
        vector<Draw_t> SelectedSurfaces;
        vector<Draw_t> SelectedEdges;
        Faces.reserve( Res.nLastFaceDraws );
        const auto iFilter = Prefs.bFilterTextures ? 1 : 0;
        const Vec3 vecSelectionEdges = bObjectSelection ? Prefs.Colors.RGB( ViewColors_t::Selection, bCamera ? SELECTED_CAMERA_EDGES : SELECTED_ORTHO_EDGES )
                                                        : Vec3{ 1.0, 0.24, 0.12 };
        const bool bDarkLines = !bCamera && !Prefs.bWhiteOnBlack;
        std::optional<Vec3> VertexColor;

        if ( !bCamera && Prefs.bDrawVertices )
            VertexColor = bDarkLines ? Vec3{ 0.12, 0.25, 0.63 } : Vec3{ 0.35, 0.8, 1.0 };

        const auto fnMaterialImage = [&]( const QString &strName ) -> const QImage *
        {
            if ( const auto Local = m_Materials.constFind( strName ); Local != m_Materials.constEnd() )
                return &Local.value();

            if ( pMaterialImages )
            {
                const auto Shared = pMaterialImages->constFind( strName );

                if ( Shared != pMaterialImages->constEnd() )
                    return &Shared.value();
            }

            return nullptr;
        };

        std::map<std::pair<QString, bool>, TiledMaterialFamily_t> TiledFamilies;

        // Peter: Reject off-screen brushes before looking up meshes. A preview
        // or moving entity can enter the view from outside its authored bounds.
        const bool bCullCommitted = bCamera && !MovingSelection( m_State.Overlay ) &&
                                    ( !m_State.pPointEntities || !m_State.pPointEntities->pMotion ) &&
                                    ( m_State.Tool == ViewTool::Face || !m_State.pGeometryOverlay || m_State.pGeometryOverlay->VertexPreviews.empty() );

        const auto fnDrawBrush = [&]( ObjectID_t ID, const CBrush &Committed, BrushMesh_t &Mesh, bool bDraft, bool bSource = false )
        {
            const bool bSelected = !bSource && ( bDraft || m_State.SelectionValue.contains( ID ) );
            const bool bVertexBrush = bVertexCamera && bSelected;
            const CBrush *pGeometry = &Committed;
            std::shared_ptr<const GeometryOverlay_t> pPreview;

            if ( ( bVertexBrush || m_State.Tool == ViewTool::Extrude || m_State.Tool == ViewTool::Face ) && m_State.pGeometryOverlay )
            {
                const auto &Previews = m_State.pGeometryOverlay->VertexPreviews;

                if ( const auto Found = Previews.find( ID ); Found != Previews.end() )
                {
                    pGeometry = &Found->second;
                    pPreview = m_State.pGeometryOverlay;
                }
            }

            const bool bMoving = bSelected && !bDraft && MovingSelection( m_State.Overlay );
            // Peter: Keep the authored train stationary under its scrubbed overlay, even during general motion preview.
            const bool bFocusedTrain = m_State.pTrainPreview && m_State.pTrainPreview->Contains( ID );
            const auto Pose = bMoving ? m_State.Overlay.Transform : bCamera && m_State.pPointEntities && !bVertexBrush && !bFocusedTrain ? m_State.pPointEntities->BrushPose( ID, dblMotionSeconds )
                                                                                                                                         : std::nullopt;

            const bool bScaling = bMoving && m_State.Overlay.Highlight != GizmoHandle::None &&
                                  ( m_State.Overlay.DragFace ? m_State.Overlay.Handles != HandleMode::Rotate
                                                             : m_State.Overlay.GizmoModeValue == GizmoMode::Scale );

            if ( Mesh.Motion != Pose || Mesh.pVertexPreview != pPreview )
            {
                Mesh.Motion = Pose;
                Mesh.pVertexPreview = std::move( pPreview );
                const bool bLock = bScaling ? m_State.Overlay.bScaleTextureLock : !bMoving || Prefs.bTextureLock;
                const auto &Source = m_State.Tool == ViewTool::Face ? *pGeometry : Committed;
                Mesh.Posed = Pose ? Source.Transformed( *Pose, bLock, bScaling && bLock ) : std::nullopt;
                Mesh.Triangles.nCount = Mesh.Edges.nCount = 0;
            }

            if ( Mesh.Posed )
                pGeometry = &*Mesh.Posed;

            const auto &Brush = *pGeometry;

            if ( bCamera && ( !bCullCommitted || bDraft ) && !IntersectsFrustum( Brush.Bounds(), ViewProjection ) )
                return;

            if ( bFilled || bSurfaceGrid )
            {
                auto &FaceDraws = bVertexBrush ? VertexFaces : Faces;
                auto Highlight = BrushHighlight::None;

                if ( bVertexBrush )
                    Highlight = BrushHighlight::Vertex;
                else if ( bFillSelection && bSelected && !( m_State.Tool == ViewTool::Terrain && m_State.bTerrainMaskHidden ) )
                    Highlight = bTextured ? BrushHighlight::SelectedTextured : BrushHighlight::SelectedFlat;

                const auto vecCenter = ( Brush.Bounds().vecMins + Brush.Bounds().vecMaxs ) * 0.5;
                const double dblDepth = fnDepthAt( vecCenter );
                const auto Style = fnStyleAt( m_Document.OwnerOf( ID ), dblDepth, Prefs.bBrushEntityOpacity );
                PrepareTriangles( *Res.pDevice, *pUpdates, Mesh, ID, Brush, pMask.get(), Highlight, Style,
                                  m_State.pTextureTransparency, Prefs.bTransparentToolTextures && bFilled, Prefs.bTransparentNullFaces && bFilled,
                                  bTextured && Prefs.bPreviewSky && bool( Res.Sky.pTexture ),
                                  bDirectionalShade, bLit && !bDraft, bDraft ? nullptr : pLighting.get(),
                                  !bDraft && !bScaling && pLighting && pLighting->Version == m_Document.Version() );

                for ( const auto &Face : Mesh.Faces )
                {
                    if ( !VisibleMaterialFace( Face.Tool, Prefs ) )
                        continue;

                    auto pMaterial = bTextured ? &Res.Missing : &Res.Flat;

                    if ( bTextured && Prefs.bPreviewSky && Res.Sky.pTexture && Face.strMaterial == "sky" )
                    {
                        pMaterial = &Res.Sky;
                    }
                    else if ( bTextured )
                    {
                        auto strName = Face.strMaterial;

                        if ( Face.TileMinimum )
                        {
                            auto [Family, bAdded] = TiledFamilies.try_emplace( { strName, Style.bAlternate } );

                            if ( bAdded )
                            {
                                Family->second = TiledMaterialFamily( strName, Style.bAlternate, [&]( const QString &strKey )
                                                                      {
                                                                          const auto *pImage = fnMaterialImage( strKey );

                                                                          return pImage ? pImage->size() : QSize{};
                                                                      } );
                            }

                            strName = Family->second.At( *Face.TileMinimum );
                        }
                        else if ( Prefs.bAnimateMaterials && !strName.isEmpty() )
                        {
                            if ( strName.startsWith( '+' ) || strName.startsWith( '-' ) )
                            {
                                strName = AnimatedMaterialName( strName, dblSeconds, Style.bAlternate, vecCenter, [&]( const QString &strKey )
                                                                {
                                                                    return fnMaterialImage( strKey ) != nullptr;
                                                                } );

                                if ( Face.strMaterial.startsWith( '+' ) )
                                    dblMaterialDelay = std::min( dblMaterialDelay, 0.1 - std::fmod( dblSeconds, 0.1 ) );
                            }
                            else if ( strName.startsWith( '!' ) || strName.startsWith( '*' ) || ( Style.dblConveyor && strName.startsWith( "scroll" ) ) )
                            {
                                dblMaterialDelay = std::min( dblMaterialDelay, dblAnimationInterval );
                            }
                        }

                        const auto Ready = pFilteredMaterials ? Res.Materials.end() : Res.Materials.find( strName );
                        const auto *pImage = Ready == Res.Materials.end() ? fnMaterialImage( strName ) : nullptr;

                        if ( Ready != Res.Materials.end() )
                        {
                            pMaterial = &Ready->second;
                        }
                        else if ( pImage && !pImage->isNull() )
                        {
                            auto Filtered = Res.LitMaterials.end();

                            if ( pFilteredMaterials &&
                                 Face.Tool == ToolMaterial::None && strName != QStringLiteral( "sky" ) &&
                                 std::max( pImage->width(), pImage->height() ) > 1 )
                            {
                                Filtered = Res.LitMaterials.find( strName );

                                if ( Filtered == Res.LitMaterials.end() )
                                {
                                    const auto pPrepared = pFilteredMaterials->Request( strName, *pImage, strName.startsWith( '{' ), this,
                                                                                        [pView = QPointer<CBrushViewport>( this )]
                                                                                        {
                                                                                            if ( pView && !pView->m_bFrameRequested )
                                                                                                pView->RequestFrame();
                                                                                        } );

                                    if ( pPrepared )
                                    {
                                        Filtered = Res.LitMaterials.emplace( strName, Res.CreateMaterial( pPrepared->front(), false, true ) ).first;
                                        vector<QRhiTextureUploadEntry> Entries;

                                        for ( size_t iLevel = 0; iLevel < pPrepared->size(); ++iLevel )
                                            Entries.emplace_back( 0, int( iLevel ), QRhiTextureSubresourceUploadDescription( ( *pPrepared )[iLevel] ) );

                                        QRhiTextureUploadDescription Upload;
                                        Upload.setEntries( Entries.begin(), Entries.end() );
                                        pUpdates->uploadTexture( Filtered->second.pTexture.get(), Upload );
                                    }
                                    else
                                    {
                                        bMaterialPending = true;
                                    }
                                }
                            }

                            if ( Filtered != Res.LitMaterials.end() )
                            {
                                pMaterial = &Filtered->second;
                            }
                            else
                            {
                                auto [Entry, bAdded] = Res.Materials.try_emplace( strName );

                                if ( bAdded )
                                {
                                    Entry->second = Res.CreateMaterial( *pImage );
                                    pUpdates->uploadTexture( Entry->second.pTexture.get(), FilteredTexture( *pImage ) );
                                }

                                pMaterial = &Entry->second;
                            }
                        }
                    }

                    Draw_t Draw{ &Mesh.Triangles, pMaterial->Bindings[iFilter].get(), Face.iFirst, Face.nCount };

                    if ( bSelected && Prefs.bSelectionOutline && bObjectSelection && !bCameraClip )
                        SelectedSurfaces.push_back( Draw );

                    auto Blend = Prefs.bBrushEntityOpacity ? Style.Blend() : SpriteBlend::Opaque;

                    if ( Face.nTransparency > 0 && Blend == SpriteBlend::Opaque )
                        Blend = SpriteBlend::Alpha;

                    if ( bFilled && Blend != SpriteBlend::Opaque && ( !bVertexBrush || Face.nTransparency > 0 ) )
                    {
                        auto &pPipeline = Res.TranslucentSurfaces[Blend == SpriteBlend::Additive ? 1 : 0];

                        if ( !pPipeline )
                            pPipeline = Res.CreatePipeline( Blend == SpriteBlend::Additive ? Pipeline::SurfaceAdditive : Pipeline::SurfaceAlpha, renderTarget()->renderPassDescriptor(), QRhiGraphicsPipeline::Back );

                        Draw.pPipeline = pPipeline.get();
                        Draw.dblDepth = dblDepth;
                        Blended.push_back( Draw );
                    }
                    else
                    {
                        FaceDraws.push_back( Draw );
                    }
                }
            }

            if ( !bFilled || bSelected )
            {
                Vec3 vecColor;

                if ( bVertexBrush )
                    vecColor = { 0.90, 0.90, 0.90 };
                else if ( bSelected )
                    vecColor = vecSelectionEdges;
                else if ( bCamera )
                    vecColor = { 1, 1, 1 };
                else
                    vecColor = OrthographicBrushColor( m_Document, m_State, ID );

                PrepareEdges( *Res.pDevice, *pUpdates, Mesh, Brush, vecColor, VertexColor,
                              !bCamera || ( !bFilled && Prefs.bSelectByHandles && !bVertexBrush ), Prefs );
                Draw_t Draw{ &Mesh.Edges, Res.pOverlayBindings.get(), 0, Mesh.Edges.nCount };

                if ( bSelected )
                    SelectedEdges.push_back( Draw );
                else
                    Edges.push_back( Draw );
            }
        };

        const auto pGenerated = pTerrain ? pTerrain->pGenerated : nullptr;

        if ( !m_State.Overlay.bDuplicate )
            Res.CopyMeshes.clear();

        const bool bBatchEdges = !bCamera && !pGenerated && !m_State.Overlay.bDuplicate &&
                                 ( m_State.Tool != ViewTool::Extrude || !m_State.pGeometryOverlay || m_State.pGeometryOverlay->VertexPreviews.empty() );

        if ( bBatchEdges )
        {
            Res.OrthoBrushes.Update( *Res.pDevice, *pUpdates, m_Document, m_State, VertexColor );

            for ( const auto &[iBatch, Stream] : Res.OrthoBrushes.Batches )
                if ( Stream.nCount )
                    Edges.push_back( { &Stream, Res.pOverlayBindings.get(), 0, Stream.nCount } );

            for ( auto ID : m_State.SelectionValue )
            {
                const auto pBrush = m_Document.FindBrush( ID );

                if ( pBrush && VisibleViewportBrush( m_State, ID, *pBrush ) )
                    fnDrawBrush( ID, *pBrush, Res.Brushes[ID], false );
            }
        }
        else
        {
            for ( const auto &[ID, Brush] : m_Document.Brushes() )
            {
                if ( ( pGenerated && pTerrain->Members.contains( ID ) ) || m_State.HiddenBrushes.contains( ID ) )
                    continue;

                if ( bCullCommitted && !IntersectsFrustum( Brush.Bounds(), ViewProjection ) )
                    continue;

                auto &Mesh = Res.Brushes[ID];

                if ( !Mesh.MaterialVisible )
                    Mesh.MaterialVisible = VisibleMaterialBrush( Brush, Prefs );

                if ( !*Mesh.MaterialVisible )
                    continue;

                const bool bCopy = m_State.Overlay.bDuplicate && m_State.SelectionValue.contains( ID );
                fnDrawBrush( ID, Brush, Mesh, false, bCopy );

                if ( bCopy )
                    fnDrawBrush( ID, Brush, Res.CopyMeshes[ID], false );
            }
        }

        if ( Res.pTerrainGeometry != pGenerated )
        {
            Res.pTerrainGeometry = pGenerated;
            std::size_t nCount = pGenerated ? pGenerated->size() : 0;

            if ( pGenerated )
                for ( const auto &pNeighbor : pTerrain->Adjoining )
                    nCount += pNeighbor->size();

            Res.TerrainMeshes.resize( nCount );

            for ( auto &Mesh : Res.TerrainMeshes )
                Mesh.Triangles.nCount = Mesh.Edges.nCount = 0;
        }

        if ( pGenerated )
        {
            std::size_t iIndex = 0;
            const auto fnDrawPatch = [&]( const vector<CBrush> &Solids )
            {
                for ( const auto &Brush : Solids )
                {
                    fnDrawBrush( { 0, iIndex + 1 }, Brush, Res.TerrainMeshes[iIndex], true );
                    ++iIndex;
                }
            };

            fnDrawPatch( *pGenerated );

            for ( const auto &pNeighbor : pTerrain->Adjoining )
                fnDrawPatch( *pNeighbor );
        }

        if ( bCamera && m_State.bShowWorldAxes )
        {
            if ( !Res.OriginAxes.nCount )
            {
                vector<Vertex_t> Axes;

                for ( Vec3 vecAxis : { Vec3{ 1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 0, 1 } } )
                {
                    Axes.push_back( Vertex( {}, {}, vecAxis ) );
                    Axes.push_back( Vertex( vecAxis * 96, {}, vecAxis ) );
                }

                Upload( *Res.pDevice, *pUpdates, Res.OriginAxes, Axes );
            }

            // Peter: Draw before vertex grips so the origin never obscures a handle.
            SelectedEdges.push_back( { &Res.OriginAxes, Res.pOverlayBindings.get(), 0, Res.OriginAxes.nCount } );
        }

        if ( !bVertexCamera )
            Edges.insert( Edges.end(), SelectedEdges.begin(), SelectedEdges.end() );

        vector<Vertex_t> EditLines;
        vector<Vertex_t> HandleVertices;
        vector<Vertex_t> Draft;
        EditingGeometry( m_Document, m_State, size(), devicePixelRatioF(), Res.pDevice->isYUpInNDC(), Draft, EditLines, HandleVertices );

        if ( m_State.pTrainPreview )
            TrainGeometry( m_Document, m_State, Draft, EditLines );

        if ( !Draft.empty() && !Res.pBlockPreview )
            Res.pBlockPreview = Res.CreatePipeline( Pipeline::BlockPreview, renderTarget()->renderPassDescriptor() );

        if ( Draft != Res.LastPreview )
        {
            Upload( *Res.pDevice, *pUpdates, Res.BlockPreview, Draft );
            Res.LastPreview = std::move( Draft );
        }

        if ( bCameraClip )
        {
            for ( const auto &Line : m_State.pGeometryOverlay->Lines )
                CameraEdge( m_State, size(), Res.pDevice->isYUpInNDC(), Line.vecStart, Line.vecEnd, Line.vecColor, 1.15, HandleVertices );
        }

        GeometryToolOverlay( m_State.pGeometryOverlay.get(), bCamera && m_State.Tool != ViewTool::Block && !bCameraClip, EditLines, HandleVertices,
                             Prefs.Colors, m_State.Tool == ViewTool::Vertex ? devicePixelRatioF() : 0 );

        if ( bCameraClip )
        {
            int nPoint = 0;

            for ( const auto &Handle : m_State.pGeometryOverlay->Handles )
                ClipNumber( Handle.vecPosition, ++nPoint, devicePixelRatioF(), Res.pDevice->isYUpInNDC(), HandleVertices );
        }

        if ( bCamera && m_State.Tool == ViewTool::Clip && Prefs.bWorldBuilding && m_State.ClipMarker )
            OutlinedGrip( *m_State.ClipMarker, { 0, 1, 1 }, devicePixelRatioF(), HandleVertices, true );

        if ( m_State.pPathPreview && ( m_State.ProjectionValue != Projection::Camera || m_State.Preferences.bWorldBuilding ) )
        {
            const auto &Preview = *m_State.pPathPreview;

            if ( bCamera )
            {
                for ( const auto &Line : Preview.Lines )
                    CameraEdge( m_State, size(), Res.pDevice->isYUpInNDC(), Line.vecStart, Line.vecEnd, Line.vecColor, 1.3, HandleVertices );

                for ( const auto &Grip : Preview.Handles )
                    OutlinedGrip( Grip.vecPosition, Grip.vecColor, devicePixelRatioF(), HandleVertices, Grip.bEdge );
            }
            else
                GeometryToolOverlay( &Preview, false, EditLines, HandleVertices, Prefs.Colors );
        }

        if ( Res.pTerrainGrid != m_State.pTerrainGrid )
        {
            vector<Vertex_t> Vertices;

            if ( m_State.pTerrainGrid )
            {
                for ( const auto &Patch : *m_State.pTerrainGrid )
                    for ( const auto &Line : Patch.Lines )
                    {
                        Vertices.push_back( Vertex( Line.vecStart, {}, Line.vecColor ) );
                        Vertices.push_back( Vertex( Line.vecEnd, {}, Line.vecColor ) );
                    }
            }

            Upload( *Res.pDevice, *pUpdates, Res.TerrainGridLines, Vertices );
            Res.pTerrainGrid = m_State.pTerrainGrid;
        }

        if ( Res.pTerrainOverlay != pTerrain || ( pTerrain && Res.dblTerrainGripScale != devicePixelRatioF() ) )
        {
            vector<Vertex_t> Lines;
            vector<Vertex_t> Handle;

            if ( pTerrain )
            {
                for ( const auto &Line : pTerrain->Lines )
                {
                    Lines.push_back( Vertex( Line.vecStart, {}, Line.vecColor ) );
                    Lines.push_back( Vertex( Line.vecEnd, {}, Line.vecColor ) );
                }

                OutlinedGrip( pTerrain->vecHandle + pTerrain->vecHandleNormal * 0.125, { 1, 0.88, 0.12 }, devicePixelRatioF(), Handle );
            }

            Upload( *Res.pDevice, *pUpdates, Res.TerrainLines, Lines );
            Upload( *Res.pDevice, *pUpdates, Res.TerrainHandle, Handle );
            Res.pTerrainOverlay = pTerrain;
            Res.dblTerrainGripScale = devicePixelRatioF();
        }

        if ( !bCamera && m_State.pGeometryOverlay && m_State.pGeometryOverlay->VertexScaleOrigin )
        {
            const auto vecOrigin = *m_State.pGeometryOverlay->VertexScaleOrigin;
            const Vec3 vecColor = bDarkLines ? Vec3{ 0, 0, 0 } : Vec3{ 1, 1, 1 };
            constexpr int SEGMENTS = 32;
            Vec2_t vecPrevious{ VERTEX_SCALE_ORIGIN_RADIUS, 0 };

            for ( int iLoopIndex = 1; iLoopIndex <= SEGMENTS; ++iLoopIndex )
            {
                const double dblAngle = 2 * std::numbers::pi * iLoopIndex / SEGMENTS;
                const Vec2_t vecNext{ VERTEX_SCALE_ORIGIN_RADIUS * std::cos( dblAngle ), VERTEX_SCALE_ORIGIN_RADIUS * std::sin( dblAngle ) };
                EditLines.push_back( Vertex( vecOrigin, vecPrevious, vecColor ) );
                EditLines.push_back( Vertex( vecOrigin, vecNext, vecColor ) );
                vecPrevious = vecNext;
            }
        }

        if ( bMaterialPending )
        {
            m_strLightingStatus += tr( " · Preparing materials" );

            if ( !m_strLightingDiagnostic.isEmpty() )
                m_strLightingDiagnostic += '\n';

            m_strLightingDiagnostic += tr( "Preparing texture filtering for the current lighting view." );
        }

        if ( const auto &pCordon = m_State.pCordonOverlay )
        {
            for ( const auto &Line : pCordon->Lines )
            {
                const auto A = m_State.HandleScreenPosition( Line.vecStart, size() );
                const auto B = m_State.HandleScreenPosition( Line.vecEnd, size() );
                auto First = Vertex( Line.vecStart, {}, Line.vecColor );
                auto Last = Vertex( Line.vecEnd, {}, Line.vecColor );
                const auto vecDelta = Line.vecEnd - Line.vecStart;
                First.flDash = 0;
                Last.flDash = float( A && B ? QLineF( *A, *B ).length() / 8.0 : std::sqrt( Dot( vecDelta, vecDelta ) ) / 16.0 );

                if ( Last.flDash > 0 )
                {
                    EditLines.push_back( First );
                    EditLines.push_back( Last );
                }
            }

            for ( const auto &Grip : pCordon->Handles )
                OutlinedGrip( Grip.vecPosition, { 1, 1, 1 }, devicePixelRatioF(), HandleVertices );
        }

        if ( !bCamera && m_State.CameraMarker )
        {
            const auto &Camera = *m_State.CameraMarker;
            const auto vecMarkerDirection = Camera.vecTarget - Camera.vecEye;
            const auto Right = m_State.RightAxis();
            const auto Up = m_State.UpAxis();
            const Vec3 vecRight{ Right.x(), Right.y(), Right.z() };
            const Vec3 vecUp{ Up.x(), Up.y(), Up.z() };
            const auto vecAim = vecRight * Dot( vecRight, vecMarkerDirection ) + vecUp * Dot( vecUp, vecMarkerDirection );
            const auto vecSide = Cross( Cross( vecRight, vecUp ), vecAim );
            const double dblUnit = 1.0 / m_State.dblZoom;
            const auto vecColor = Prefs.Colors.RGB( ViewColors_t::CameraMarker, { 0.14, 0.86, 1.0 } );
            const auto fnLine = [&]( Vec3 vecA, Vec3 vecB )
            {
                EditLines.push_back( Vertex( Camera.vecEye + vecA * dblUnit, {}, vecColor ) );
                EditLines.push_back( Vertex( Camera.vecEye + vecB * dblUnit, {}, vecColor ) );
            };

            fnLine( vecRight * 4, vecUp * 4 );
            fnLine( vecUp * 4, vecRight * -4 );
            fnLine( vecRight * -4, vecUp * -4 );
            fnLine( vecUp * -4, vecRight * 4 );

            if ( Dot( vecAim, vecAim ) > 0.04 )
            {
                fnLine( {}, vecAim * 26 );
                fnLine( vecAim * 26, vecAim * 19 + vecSide * 5 );
                fnLine( vecAim * 26, vecAim * 19 - vecSide * 5 );
            }
        }

        if ( !bCamera )
            GeometryToolOverlay( m_State.pMapAnnotations.get(), false, EditLines, HandleVertices, Prefs.Colors );
        else if ( m_State.pMapAnnotations )
            for ( const auto &Line : m_State.pMapAnnotations->Lines )
            {
                if ( !Line.bShowInCamera )
                    continue;

                EditLines.push_back( Vertex( Line.vecStart, {}, Line.vecColor ) );
                EditLines.push_back( Vertex( Line.vecEnd, {}, Line.EndColor.value_or( Line.vecColor ) ) );
            }

        const bool bUpdateConnections = Res.pConnectionDisplay != m_State.pPointEntities || Res.ConnectionProjection != ViewProjection || Res.ConnectionColor != Prefs.Colors.Values[ViewColors_t::Connection];
        vector<Vertex_t> Connections;

        if ( m_State.pPointEntities )
            for ( const auto &Guide : m_State.pPointEntities->Guides )
            {
                if ( ( bFilled && Guide.bWireOnly ) || ( !bCamera && !Prefs.bShowModels2D && Guide.bModelEdge ) )
                    continue;

                if ( Guide.bConnection )
                {
                    if ( bUpdateConnections )
                        ConnectionVertices( Guide, m_State, Connections );

                    continue;
                }

                if ( bCamera && !Guide.bWireOnly && !bUpdateConnections )
                    continue;

                auto &Lines = bCamera && !Guide.bWireOnly ? Connections : EditLines;
                Lines.push_back( Vertex( Guide.vecStart, {}, Guide.vecColor ) );
                Lines.push_back( Vertex( Guide.vecEnd, {}, Guide.EndColor.value_or( Guide.vecColor ) ) );
            }

        if ( bUpdateConnections )
        {
            Upload( *Res.pDevice, *pUpdates, Res.Connections, Connections );
            Res.ConnectionProjection = ViewProjection;
            Res.ConnectionColor = Prefs.Colors.Values[ViewColors_t::Connection];
            Res.pConnectionDisplay = m_State.pPointEntities;
        }

        vector<Vertex_t> PointLines;

        if ( bCamera && m_State.Tool == ViewTool::Face && Prefs.bShowUV && m_State.pFaceMask )
            FaceTextureArrows( m_Document, m_State, PointLines );

        if ( !bFilled && pMask )
            FaceMaskEdges( m_Document, m_State, *pMask, EditLines );

        if ( bCamera && !m_State.pPathPreview && !m_State.pTrainPreview && ( m_State.Overlay.GizmoPivot || m_State.Overlay.CameraBox || !m_State.CandidateOutline.empty() ) )
            SelectionGizmo( m_Document, m_State, size(), Res.pDevice->isYUpInNDC(), HandleVertices );

        if ( bCamera && m_State.Overlay.Grip )
        {
            const auto &Edit = m_State.Overlay;
            const auto vecAt = Edit.Grip->vecPosition;
            OutlinedGrip( Edit.Transform ? Edit.Transform->Apply( vecAt ) : vecAt, { 1, 0.93, 0 }, devicePixelRatioF(), HandleVertices );
        }

        if ( HandleVertices != Res.LastHandles )
        {
            Upload( *Res.pDevice, *pUpdates, Res.EditHandles, HandleVertices );
            Res.LastHandles = std::move( HandleVertices );
        }

        vector<SpriteBatchEntry_t> Sprites;
        vector<SpriteVertex_t> SpriteVertices;
        const auto pDisplay = bFilled || !bCamera ? m_State.pPointEntities : nullptr;
        const bool bOrthoModels = !bCamera && Prefs.bShowModels2D;
        const auto Transform = m_State.Overlay.bDragging ? m_State.Overlay.Transform : std::nullopt;
        const double dblNow = m_State.pPreviewClock->Seconds();
        const double dblModelTime = m_State.pPreviewClock->ModelSeconds( dblNow );
        double dblNextSpriteFrame = std::numeric_limits<double>::infinity();
        const bool bSceneChanged = pDisplay != Res.pPointDisplay || Transform != Res.PointTransform ||
                                   bFilled != Res.bPointsFilled || bOrthoModels != Res.bOrthoModelsShown || Prefs.dblModelDistance != Res.dblModelDistance;
        bool bModelsChanged = false;

        if ( bSceneChanged || ViewProjection != Res.PointProjection )
        {
            Res.PointProjection = ViewProjection;
            vector<std::size_t> Visible;
            vector<std::size_t> Distant;
            vector<std::size_t> Volumes;

            if ( pDisplay )
            {
                for ( std::size_t iLoopIndex = 0; iLoopIndex < pDisplay->Points.size(); ++iLoopIndex )
                {
                    const auto &Point = pDisplay->Points[iLoopIndex];

                    if ( !Point.Studio || ( !bFilled && !bOrthoModels ) )
                        continue;

                    const auto vecOrigin = Point.bSelected && Transform ? Transform->Apply( Point.vecOrigin ) : Point.vecOrigin;

                    if ( bFilled && Point.SpotLight && Point.bSelected )
                    {
                        const auto Rim = Point.SpotLight->RimOffsets( Point.SpotLight->dblOuterAngle );
                        const double dblR = std::sqrt( Dot( Rim.front(), Rim.front() ) );
                        const Vec3 vecExtent{ dblR, dblR, dblR };

                        if ( IntersectsFrustum( { vecOrigin - vecExtent, vecOrigin + vecExtent }, ViewProjection ) )
                            Volumes.push_back( iLoopIndex );
                    }

                    if ( !m_State.ModelInRange( vecOrigin ) )
                    {
                        Distant.push_back( iLoopIndex );
                        continue;
                    }

                    const auto Bounds = Point.Studio->AnimationBounds( vecOrigin );
                    const double dblMargin = std::max( 1.0, Point.Studio->dblScale );
                    const Vec3 vecPadding{ dblMargin, dblMargin, dblMargin };

                    if ( !Bounds || IntersectsFrustum( { Bounds->vecMins - vecPadding, Bounds->vecMaxs + vecPadding }, ViewProjection ) )
                        Visible.push_back( iLoopIndex );
                }
            }

            bModelsChanged = Visible != Res.VisibleModels || Distant != Res.DistantModels || Volumes != Res.VisibleVolumes;
            Res.DistantModels = std::move( Distant );
            Res.VisibleModels = std::move( Visible );
            Res.VisibleVolumes = std::move( Volumes );
        }

        bool bPoseChanged = false;

        for ( auto iLoopIndex : Res.VisibleModels )
        {
            const auto &Studio = *pDisplay->Points[iLoopIndex].Studio;
            bPoseChanged |= Studio.SequenceFrame( dblModelTime ) != Studio.SequenceFrame( Res.dblPointSeconds );

            if ( Prefs.bAnimateModels && Studio.AnimatesAfter( dblModelTime ) )
                dblNextSpriteFrame = std::min( dblNextSpriteFrame, dblAnimationInterval );
        }

        const bool bPointMeshChanged = bSceneChanged || bModelsChanged || bPoseChanged || Res.bPointEffects || bTextured != Res.bPointsTextured ||
                                       Res.bPointsLit != bLit || bLightingChanged || bStyleChanged ||
                                       bFillSelection != Res.bHighlightPointSurfaces || Res.bSpritesShown != Prefs.bShowEntitySprites;
        vector<SpriteVertex_t> PointVertices;
        vector<Vertex_t> StudioEdges;

        if ( bPointMeshChanged )
        {
            PointVertices.reserve( Res.PointTriangles.nCount );
            StudioEdges.reserve( Res.StudioEdges.nCount );
            Res.bPointEffects = false;
            Res.pPointDisplay = pDisplay;
            Res.PointTransform = Transform;
            Res.bPointsFilled = bFilled;
            Res.bOrthoModelsShown = bOrthoModels;
            Res.bPointsTextured = bTextured;
            Res.bPointsLit = bLit;
            Res.bSpritesShown = Prefs.bShowEntitySprites;
            Res.dblPointSeconds = dblModelTime;
            Res.dblModelDistance = Prefs.dblModelDistance;
            Res.bHighlightPointSurfaces = bFillSelection;
            Res.PointDraws.clear();
        }

        if ( bFilled && m_State.pMapAnnotations && !m_State.pMapAnnotations->PrimitiveTriangles.empty() )
        {
            const auto iFirst = quint32( SpriteVertices.size() );

            for ( const auto vecPoint : m_State.pMapAnnotations->PrimitiveTriangles )
                SpriteVertices.push_back( { { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) }, {}, { 1, 0.035f, 0.035f, 0.2f }, 0 } );

            Sprites.push_back( { &Res.White, iFirst, quint32( SpriteVertices.size() ) - iFirst, SpriteBlend::Alpha, 0, std::numeric_limits<double>::infinity(), {}, false, m_State.pMapAnnotations->PrimitiveTriangles.front() } );
        }

        if ( bCamera && pTerrain && !pTerrain->BrushTriangles.empty() )
        {
            const auto iFirst = quint32( SpriteVertices.size() );
            const auto vecC = pTerrain->vecBrushColor;

            for ( const auto vecP : pTerrain->BrushTriangles )
                SpriteVertices.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) }, {}, { float( vecC.dblX ), float( vecC.dblY ), float( vecC.dblZ ), 0.19f }, 0 } );

            Sprites.push_back( { &Res.White, iFirst, quint32( SpriteVertices.size() ) - iFirst, SpriteBlend::Alpha, 0, std::numeric_limits<double>::infinity(), {}, false, pTerrain->vecHandle } );
        }

        if ( bFilled && pDisplay && Prefs.bShowBeams )
            for ( const auto &Beam : pDisplay->Beams )
                AppendBeam( Beam, m_State, dblMotionSeconds, dblNow, Res.White, SpriteVertices, Sprites );

        if ( m_State.pPointEntities )
        {
            const auto &Points = m_State.pPointEntities->Points;

            for ( std::size_t iLoopIndex = 0; iLoopIndex < Points.size(); ++iLoopIndex )
            {
                const auto &Original = Points[iLoopIndex];
                std::optional<PointEntityView_t> Preview;

                if ( Original.MoveOrigin || ( Original.bSelected && !m_State.Overlay.bDuplicate && MovingSelection( m_State.Overlay ) ) )
                {
                    auto Start = Original;
                    Start.vecOrigin = Original.MoveOrigin.value_or( Original.vecOrigin );
                    Start.Bounds = Original.BoundsAt( Start.vecOrigin );

                    if ( Start.Studio && Original.OriginalStudioScale )
                        Start.Studio->dblScale = *Original.OriginalStudioScale;

                    if ( Start.Studio && ( bCamera ? m_State.ModelInRange( Start.vecOrigin ) : bOrthoModels ) && !Start.SpotLight )
                        AppendStudioWireframe( Start, MOVE_ORIGIN_COLOR, dblModelTime, StudioEdges );
                    else
                        PointBounds( Start, MOVE_ORIGIN_COLOR, PointLines, nullptr, dblModelTime );
                }

                if ( Original.bSelected && m_State.Overlay.bDragging && m_State.Overlay.Transform )
                {
                    Preview = Original;
                    Preview->vecOrigin = m_State.Overlay.Transform->Apply( Original.vecOrigin );
                    Preview->Bounds = Original.BoundsAt( Preview->vecOrigin );

                    if ( !m_State.pPointEntities->RotationPreview && !m_State.pPointEntities->ScalePreview )
                        Preview->pDecal.reset();
                }

                if ( Original.Studio && bFilled && std::binary_search( Res.DistantModels.begin(), Res.DistantModels.end(), iLoopIndex ) )
                {
                    if ( !Preview )
                        Preview = Original;

                    Preview->Studio.reset();
                }

                const auto &Point = Preview ? *Preview : Original;
                const bool bSelected = bFillSelection && Point.bSelected;
                const double dblDepth = fnDepthAt( Point.vecOrigin );
                const bool bAlpha = bCamera && m_State.pPointEntities->AlphaEntities.contains( Point.ID );
                const auto Appearance = bCamera && ( Point.Studio || Point.Sprite || Point.pDecal || bAlpha )
                                            ? fnStyleAt( Point.ID, dblDepth )
                                            : EntityAppearance_t{};

                if ( bFilled && Point.Studio && ( Appearance.TimeDependent() || Appearance.iMode == 3 ) )
                    Res.bPointEffects = true;

                const auto Sprite = !bCamera ? std::nullopt : Point.pDecal ? AppendDecal( *Point.pDecal, bSelected, m_Document, m_State, ViewProjection, Pixels, SpriteVertices, pLighting.get(), Appearance )
                                                                           : AppendSprite( Point, Appearance, m_State, ViewProjection, dblNow, SpriteVertices );

                if ( Sprite )
                    Sprites.push_back( *Sprite );

                if ( bPointMeshChanged )
                {
                    if ( std::ranges::binary_search( Res.VisibleVolumes, iLoopIndex ) )
                        AppendSpotLightVolume( Point, Res.White, PointVertices, Res.PointDraws );

                    const bool bVisibleModel = Point.Studio && std::ranges::binary_search( Res.VisibleModels, iLoopIndex );

                    if ( bOrthoModels && bVisibleModel && !Point.SpotLight )
                    {
                        AppendStudioWireframe( Point, Point.bSelected ? vecSelectionEdges : Point.vecColor, dblModelTime, StudioEdges );
                    }
                    else if ( ( bFilled || ( bOrthoModels && Point.SpotLight ) ) && !Point.pDecal &&
                              ( !Point.Sprite || !Prefs.bShowEntitySprites ) && ( !Point.Studio || bVisibleModel ) )
                    {
                        Vec3 vecIrradiance{ 1, 1, 1 };

                        if ( bLit && Point.Studio && !Point.SpotLight )
                        {
                            vecIrradiance = {};

                            if ( pLighting )
                            {
                                const auto Color = pLighting->ModelLight.find( Point.ID );

                                if ( Color != pLighting->ModelLight.end() )
                                    vecIrradiance = pLighting->pAnimation ? pLighting->ModelColor( Point.ID, Res.DisplayedLightAtlas ) : Color->second;

                                if ( pInputs && pInputs->Gamma.bClassicPreview )
                                    vecIrradiance = { ClassicDisplay( UnpackClassicRadiance( vecIrradiance.dblX ) ),
                                                      ClassicDisplay( UnpackClassicRadiance( vecIrradiance.dblY ) ),
                                                      ClassicDisplay( UnpackClassicRadiance( vecIrradiance.dblZ ) ) };
                            }
                        }

                        AppendPointSurfaces( Point, bTextured || !bCamera, bSelected && !Point.Studio, dblModelTime,
                                             Point.Studio || bAlpha ? Appearance : EntityAppearance_t{}, dblDepth,
                                             Res.White, vecIrradiance, PointVertices, Res.PointDraws );
                    }
                }

                DrawEntityDirection( Point, PointLines );

                if ( !bCamera && Point.bSelected && Point.dblRadius >= 1 )
                    DrawEntityRadius( Point, m_State, vecSelectionEdges, PointLines );

                if ( Point.bSelected || ( !bCamera ? !( bOrthoModels && Point.Studio ) : !Point.pDecal && ( !Point.Sprite || !Prefs.bShowEntitySprites ) && !( bFilled && Point.Studio ) ) )
                    PointBounds( Point, vecSelectionEdges, PointLines, bCamera && bFilled && !Point.bSelected ? &m_State : nullptr, dblModelTime );
            }
        }

        if ( m_State.EntityPlacement && !bCamera && m_State.Tool == ViewTool::Entity )
            DrawPlacementMarker( m_State, *m_State.EntityPlacement, size(), EditLines );

        if ( bFilled && m_State.pDecalPreview )
            if ( const auto Hover = AppendDecal( *m_State.pDecalPreview, false, m_Document, m_State, ViewProjection, Pixels, SpriteVertices, pLighting.get() ) )
                Sprites.push_back( *Hover );

        if ( bPointMeshChanged )
        {
            Upload( *Res.pDevice, *pUpdates, Res.PointTriangles, PointVertices );
            Upload( *Res.pDevice, *pUpdates, Res.StudioEdges, StudioEdges );
        }

        const auto BoundsKind = m_State.Overlay.KindValue;

        if ( !bCamera )
            Res.EntityLabels.Draw( m_Document, m_State, size(), devicePixelRatioF(), EditLines, Sprites, SpriteVertices );

        if ( !bCamera && m_State.pGeometryOverlay && m_State.pGeometryOverlay->bClipping )
        {
            const auto &Parts = m_State.pGeometryOverlay->ClipBounds;
            Res.ClipLabels.resize( Parts.size() );

            for ( std::size_t i = 0; i < Parts.size(); ++i )
                SelectionFrame( m_State, size(), devicePixelRatioF(), m_State.GridBounds( Parts[i].Retained ), Res.ClipLabels[i],
                                EditLines, Sprites, SpriteVertices, false, Parts[i].vecClipSide );
        }
        else if ( !bCamera && m_State.Overlay.Bounds && ( BoundsKind == OverlayKind::Selection || ( BoundsKind == OverlayKind::Block && Prefs.bDrawBrushDimensions ) ) )
        {
            const auto &Overlay = m_State.Overlay;
            auto Local = Overlay.GridBounds.value_or( m_State.GridBounds( *Overlay.Bounds ) );

            if ( Overlay.bCameraBlock && Overlay.GridBounds && Overlay.DraftFrame && Overlay.DraftFrame != m_State.OrthoWorkplane )
                Local = TransformBounds( *Overlay.GridBounds, Overlay.DraftFrame->Then( m_State.WorldToGrid() ) );

            SelectionFrame( m_State, size(), devicePixelRatioF(), Local, Res.DimensionLabels,
                            EditLines, Sprites, SpriteVertices, BoundsKind == OverlayKind::Selection );
        }

        if ( EditLines != Res.LastEditLines )
        {
            Upload( *Res.pDevice, *pUpdates, Res.EditLines, EditLines );
            Res.LastEditLines = std::move( EditLines );
        }

        if ( PointLines != Res.LastPointLines )
        {
            Upload( *Res.pDevice, *pUpdates, Res.PointLines, PointLines );
            Res.LastPointLines = std::move( PointLines );
        }

        const ReferenceImage_t *pBackground = bCamera ? nullptr : m_State.Backgrounds[int( m_State.ProjectionValue ) - 1].get();
        const quint32 iBackground = quint32( SpriteVertices.size() );

        if ( pBackground && pBackground->bShow && !pBackground->Image.isNull() )
        {
            const auto &Image = *pBackground;
            const double dblAngle = Image.dblRotation * 0.017453292519943295;
            const double dblSin = std::sin( dblAngle );
            const double dblCos = std::cos( dblAngle );
            const float flTint = float( Image.iBrightness ) / 255.0f;

            for ( int i : { 0, 1, 2, 1, 3, 2 } )
            {
                const float flU = float( i % 2 );
                const float flV = float( i / 2 );
                const double dblX = ( flU - 0.5 ) * Image.Image.width() * Image.dblScaleX;
                const double dblY = ( 0.5 - flV ) * Image.Image.height() * Image.dblScaleY;
                const double dblH = Image.dblX + dblX * dblCos - dblY * dblSin;
                const double dblV = Image.dblY + dblX * dblSin + dblY * dblCos;
                const auto vecPoint = m_State.GridPosition( m_State.ProjectionValue == Projection::Top ? Vec3{ dblH, dblV, 0 } : m_State.ProjectionValue == Projection::Front ? Vec3{ 0, dblH, dblV }
                                                                                                                                                                              : Vec3{ dblH, 0, dblV } );
                SpriteVertices.push_back( { { float( vecPoint.dblX ), float( vecPoint.dblY ), float( vecPoint.dblZ ) }, { flU, flV }, { flTint, flTint, flTint, float( Image.iOpacity ) / 100.0f }, 0 } );
            }
        }
        else
            pBackground = nullptr;

        if ( SpriteVertices != Res.LastSpriteTriangles )
        {
            Upload( *Res.pDevice, *pUpdates, Res.SpriteTriangles, SpriteVertices );
            Res.LastSpriteTriangles = std::move( SpriteVertices );
        }

        std::set<qint64> VisibleSpriteImages;
        const auto fnPrepareImage = [&]( const SpriteBatchEntry_t &Sprite )
        {
            const auto iKey = Sprite.pImage->cacheKey();
            VisibleSpriteImages.insert( iKey );
            auto [Material, bAdded] = Res.SpriteMaterials.try_emplace( iKey );

            if ( bAdded )
            {
                Material->second = Res.CreateMaterial( *Sprite.pImage, true );
                pUpdates->uploadTexture( Material->second.pTexture.get(), FilteredTexture( *Sprite.pImage ) );
            }

            const auto iIndex = static_cast<std::size_t>( Sprite.Blend );

            auto &pPipeline = ( bCamera && Sprite.bCullBackFaces ? Res.SolidPointPipelines : Res.SpritePipelines )[iIndex];

            if ( !pPipeline )
            {
                constexpr array KINDS{ Pipeline::SpriteOpaque, Pipeline::SpriteAlpha, Pipeline::SpriteAdditive };
                pPipeline = Res.CreatePipeline( KINDS[iIndex], renderTarget()->renderPassDescriptor(),
                                                bCamera && Sprite.bCullBackFaces ? QRhiGraphicsPipeline::Back : QRhiGraphicsPipeline::None );
            }

            dblNextSpriteFrame = std::min( dblNextSpriteFrame, Sprite.dblDelay );
        };

        if ( pBackground )
            fnPrepareImage( { &pBackground->Image, iBackground, 6, SpriteBlend::Alpha, 0, std::numeric_limits<double>::infinity() } );

        for ( const auto &Surface : Res.PointDraws )
            fnPrepareImage( Surface );

        for ( const auto &Sprite : Sprites )
            fnPrepareImage( Sprite );

        std::erase_if( Res.SpriteMaterials, [&]( const auto &Item )
                       {
                           return !VisibleSpriteImages.contains( Item.first );
                       } );

        vector<Draw_t> OpaquePoints;
        vector<Draw_t> SelectedPoints;
        vector<Draw_t> SelectedSolidPoints;
        const auto fnQueuePoint = [&]( const SpriteBatchEntry_t &Item, const Stream_t &Stream )
        {
            const auto &Material = Res.SpriteMaterials.at( Item.pImage->cacheKey() );
            const bool bCull = bCamera && Item.bCullBackFaces;
            Draw_t Draw{ &Stream, Material.Bindings[iFilter].get(), Item.iFirst, Item.nCount,
                         ( bCull ? Res.SolidPointPipelines : Res.SpritePipelines )[static_cast<std::size_t>( Item.Blend )].get(),
                         Item.Origin ? fnDepthAt( *Item.Origin ) : Item.dblDepth, Item.Scissor };

            if ( Item.bOutline && Prefs.bSelectionOutline && bObjectSelection )
                ( bCull ? SelectedSolidPoints : SelectedPoints ).push_back( Draw );

            if ( Item.Blend == SpriteBlend::Alpha && !Draw.Scissor )
                Draw.Scissor = QRhiScissor( 0, 0, Pixels.width(), Pixels.height() );

            ( Item.Blend == SpriteBlend::Opaque ? OpaquePoints : Blended ).push_back( std::move( Draw ) );
        };

        for ( const auto &Item : Res.PointDraws )
            fnQueuePoint( Item, Res.PointTriangles );

        for ( const auto &Item : Sprites )
            fnQueuePoint( Item, Res.SpriteTriangles );

        std::stable_sort( Blended.begin(), Blended.end(), []( const Draw_t &A, const Draw_t &B )
                          {
                              return A.dblDepth > B.dblDepth;
                          } );

        const QRhiViewport Viewport( 0, 0, float( Pixels.width() ), float( Pixels.height() ) );
        const auto &pHull = m_State.pHull;
        const bool bHull = pHull && ( bCamera ? pHull->bCamera : pHull->bOrtho );
        Res.Hull.Update( *Res.pDevice, *pUpdates, bHull ? pHull : nullptr, m_State, Prefs.Colors.Values[ViewColors_t::Hull0 + ( bHull ? pHull->iHull : 0 )] );
        const auto &pPortals = m_State.pPortals;
        const bool bPortals = pPortals && ( bCamera ? pPortals->bCamera : pPortals->bOrtho );
        Res.Portals.Update( *Res.pDevice, *pUpdates, bPortals ? pPortals : nullptr, m_State, Prefs.Colors.Values[ViewColors_t::Portal] );
        bool bHideScene = ( bHull && pHull->bOnly ) || ( bPortals && pPortals->bOnly );

        const auto fnDrawList = [&]( QRhiGraphicsPipeline *pPipeline, const vector<Draw_t> &Draws )
        {
            if ( Draws.empty() || bHideScene )
                return;

            pCommands->setGraphicsPipeline( pPipeline );
            pCommands->setViewport( Viewport );

            for ( const auto &Draw : Draws )
            {
                pCommands->setShaderResources( Draw.pBindings );
                BindVertices( *pCommands, *Draw.pStream );
                pCommands->draw( Draw.nCount, 1, Draw.iFirst );
            }
        };

        const bool bOutlineSelection = !bHideScene && bFilled && ( !SelectedSurfaces.empty() || !SelectedPoints.empty() || !SelectedSolidPoints.empty() );

        if ( bOutlineSelection )
        {
            if ( !Res.pOutline || Res.pOutline->Target()->pixelSize() != Pixels )
            {
                Res.pBrushMask.reset();
                Res.pPointMask.reset();
                Res.pSolidPointMask.reset();
                Res.pOutline = CSelectionOutline::Create( *Res.pDevice, Pixels, renderTarget()->renderPassDescriptor(),
                                                          Res.SpriteSamplers[0].get(), Shader( "outline.vert" ), Shader( "outline.frag" ) );
                Res.pBrushMask = Res.CreatePipeline( Pipeline::MaskSurface, Res.pOutline->Pass() );
                Res.pPointMask = Res.CreatePipeline( Pipeline::MaskPoint, Res.pOutline->Pass() );
                Res.pSolidPointMask = Res.CreatePipeline( Pipeline::MaskPoint, Res.pOutline->Pass(), QRhiGraphicsPipeline::Back );
            }

            pCommands->beginPass( Res.pOutline->Target(), Qt::black, { 1, 0 }, pUpdates );
            Release.dismiss();
            pUpdates = nullptr;
            fnDrawList( Res.pBrushMask.get(), SelectedSurfaces );
            fnDrawList( Res.pPointMask.get(), SelectedPoints );
            fnDrawList( Res.pSolidPointMask.get(), SelectedSolidPoints );
            pCommands->endPass();
        }

        const auto &Background = Prefs.Colors.Values[ViewColors_t::Background];
        const auto Clear = Background.isValid() ? Background : QColor::fromRgbF( flBackground, flBackground, flBackground );
        pCommands->beginPass( renderTarget(), bCamera ? m_State.CameraBackground : Clear, { 1.0f, 0 }, pUpdates );
        Release.dismiss();

        if ( !bHideScene && pBackground )
        {
            const auto &Material = Res.SpriteMaterials.at( pBackground->Image.cacheKey() );
            pCommands->setGraphicsPipeline( Res.SpritePipelines[static_cast<std::size_t>( SpriteBlend::Alpha )].get() );
            pCommands->setViewport( Viewport );
            pCommands->setScissor( QRhiScissor( 0, 0, Pixels.width(), Pixels.height() ) );
            pCommands->setShaderResources( Material.Bindings[pBackground->bFilter ? 1 : 0].get() );
            BindVertices( *pCommands, Res.SpriteTriangles );
            pCommands->draw( 6, 1, iBackground );
        }

        const auto fnDrawGrid = [&]( QRhiGraphicsPipeline *pPipeline )
        {
            if ( bHideScene )
                return;

            pCommands->setGraphicsPipeline( pPipeline );
            pCommands->setViewport( Viewport );
            pCommands->setShaderResources( Res.pGridBindings.get() );
            BindVertices( *pCommands, Res.GridMesh );
            pCommands->draw( Res.GridMesh.nCount );
        };

        if ( bShowGrid )
            fnDrawGrid( Res.pGridPipeline.get() );

        auto pSurfacePipeline = bFilled ? Res.pSurfaces.get() : Res.pWireframeContours.get();
        const bool bScaleReference = bVertexCamera && m_State.pGeometryOverlay && m_State.pGeometryOverlay->VertexScaleOrigin;

        if ( bVertexCamera )
        {
            fnDrawList( bFilled ? Res.pVertexSurfaces.get() : pSurfacePipeline, VertexFaces );

            if ( bScaleReference && Res.EditLines.nCount )
                fnDrawList( Res.pOrthoEdges.get(), { { &Res.EditLines, Res.pOverlayBindings.get(), 0, Res.EditLines.nCount } } );

            fnDrawList( Res.pEdges.get(), SelectedEdges );
        }

        Res.nLastFaceDraws = Faces.size();
        fnDrawList( pSurfacePipeline, Faces );

        if ( bWorkplaneGrid )
            fnDrawGrid( Res.pWorkplaneGridPipeline.get() );

        fnDrawList( bCamera ? Res.pEdges.get() : Res.pOrthoEdges.get(), Edges );

        if ( Res.TerrainGridLines.nCount )
        {
            vector<Draw_t> Grids;
            quint32 iFirst = 0;

            for ( const auto &Patch : *m_State.pTerrainGrid )
            {
                const auto nCount = quint32( 2 * Patch.Lines.size() );
                const bool bPreview = pTerrain && pTerrain->GridSources.contains( Patch.Members.front() );
                const bool bMoving = ( m_State.Overlay.bDragging || ( m_State.pGeometryOverlay && !m_State.pGeometryOverlay->VertexPreviews.empty() ) ) &&
                                     std::ranges::any_of( Patch.Members, [&]( auto ID )
                                                          {
                                                              return m_State.SelectionValue.contains( ID );
                                                          } );

                if ( !bPreview && !bMoving && VisibleTerrainMembers( Patch.Members, m_State, m_Document ) )
                {
                    if ( !Grids.empty() && Grids.back().iFirst + Grids.back().nCount == iFirst )
                        Grids.back().nCount += nCount;
                    else
                        Grids.push_back( { &Res.TerrainGridLines, Res.pOverlayBindings.get(), iFirst, nCount } );
                }

                iFirst += nCount;
            }

            fnDrawList( bCamera ? Res.pEdges.get() : Res.pOrthoEdges.get(), Grids );
        }

        if ( Res.TerrainLines.nCount )
        {
            fnDrawList( bCamera ? Res.pEdges.get() : Res.pOrthoEdges.get(),
                        { { &Res.TerrainLines, Res.pOverlayBindings.get(), 0, Res.TerrainLines.nCount } } );
            fnDrawList( bCamera ? Res.pDepthHandles.get() : Res.pHandles.get(),
                        { { &Res.TerrainHandle, Res.pOverlayBindings.get(), 0, Res.TerrainHandle.nCount } } );
        }

        const auto fnDrawScene = [&]( const vector<Draw_t> &Draws )
        {
            if ( bHideScene )
                return;

            QRhiGraphicsPipeline *pLastPipeline = nullptr;
            const Stream_t *pLastStream = nullptr;

            for ( const auto &Draw : Draws )
            {
                if ( Draw.pPipeline != pLastPipeline )
                {
                    pCommands->setGraphicsPipeline( Draw.pPipeline );
                    pCommands->setViewport( Viewport );
                    pLastPipeline = Draw.pPipeline;
                }

                if ( Draw.pStream != pLastStream )
                {
                    BindVertices( *pCommands, *Draw.pStream );
                    pLastStream = Draw.pStream;
                }

                if ( Draw.Scissor )
                    pCommands->setScissor( *Draw.Scissor );

                pCommands->setShaderResources( Draw.pBindings );
                pCommands->draw( Draw.nCount, 1, Draw.iFirst );
            }
        };

        fnDrawScene( OpaquePoints );

        if ( Res.StudioEdges.nCount )
            fnDrawList( Res.pOrthoEdges.get(), { { &Res.StudioEdges, Res.pOverlayBindings.get(), 0, Res.StudioEdges.nCount } } );

        if ( Res.Connections.nCount )
            fnDrawList( bCamera ? Res.pEdges.get() : Res.pOrthoEdges.get(),
                        { { &Res.Connections, Res.pOverlayBindings.get(), 0, Res.Connections.nCount } } );

        fnDrawScene( Blended );

        if ( Res.PointLines.nCount )
            fnDrawList( bCamera ? Res.pEdges.get() : Res.pOrthoEdges.get(),
                        { { &Res.PointLines, Res.pOverlayBindings.get(), 0, Res.PointLines.nCount } } );

        if ( bOutlineSelection )
            Res.pOutline->Composite( *pCommands, Viewport );

        if ( Res.BlockPreview.nCount )
            fnDrawList( Res.pBlockPreview.get(), { { &Res.BlockPreview, Res.pOverlayBindings.get(), 0, Res.BlockPreview.nCount } } );

        if ( !bScaleReference && Res.EditLines.nCount )
            fnDrawList( Res.pOrthoEdges.get(), { { &Res.EditLines, Res.pOverlayBindings.get(), 0, Res.EditLines.nCount } } );

        if ( Res.EditHandles.nCount )
            fnDrawList( Res.pHandles.get(), { { &Res.EditHandles, Res.pOverlayBindings.get(), 0, Res.EditHandles.nCount } } );

        bHideScene = false;

        const auto fnDrawDiagnostic = [&]( const CompilerMesh_t &Mesh )
        {
            if ( Mesh.Faces.nCount )
                fnDrawList( Res.pHandles.get(), { { &Mesh.Faces, Res.pOverlayBindings.get(), 0, Mesh.Faces.nCount } } );

            if ( Mesh.Edges.nCount )
                fnDrawList( Res.pOrthoEdges.get(), { { &Mesh.Edges, Res.pOverlayBindings.get(), 0, Mesh.Edges.nCount } } );
        };

        if ( bHull && !( bPortals && pPortals->bOnly ) )
            fnDrawDiagnostic( Res.Hull );

        if ( bPortals && !( bHull && pHull->bOnly ) )
            fnDrawDiagnostic( Res.Portals );

        pCommands->endPass();

        if ( bCamera && m_State.pPointEntities && m_State.pPointEntities->HasMotion() )
            dblMaterialDelay = std::min( dblMaterialDelay, dblAnimationInterval );

        if ( m_State.pPreviewClock->Playing() )
            dblMaterialDelay = std::min( dblMaterialDelay, dblNextSpriteFrame );

        if ( ( bCamera || bOrthoModels ) && std::isfinite( dblMaterialDelay ) && CanRender() && isVisible() )
        {
            // Peter: Keep continuous animation on its timeline. Restart after a
            // missed interval or a fresh input frame instead of catching up.
            if ( bCamera && dblMaterialDelay <= dblAnimationInterval )
            {
                const double dblLate = dblSeconds - Res.dblNextCameraFrame;

                if ( dblLate < 0 || dblLate >= dblAnimationInterval )
                    Res.dblNextCameraFrame = dblSeconds;

                Res.dblNextCameraFrame += dblAnimationInterval;
                dblMaterialDelay = Res.dblNextCameraFrame - dblSeconds;
            }
            else
            {
                dblMaterialDelay = std::max( dblMaterialDelay, 0.016 );
            }

            const double dblWork = bCamera ? Res.MaterialTime.nsecsElapsed() / 1e9 - dblSeconds : 0.0;
            const double dblDelay = std::clamp( ( dblMaterialDelay - dblWork ) * 1000, 1.0, double( std::numeric_limits<int>::max() ) );
            m_SpriteTimer.start( int( std::ceil( dblDelay ) ) );
        }
        else
        {
            m_SpriteTimer.stop();
        }

        Res.bNeedsInitialFrame = false;
        m_dblSpriteSeconds = dblNow;

        if ( bCamera )
            m_State.RenderedMotionSeconds = dblMotionSeconds;

        ++m_nRenderedFrames;
        m_nLastFrameNanoseconds = Elapsed.nsecsElapsed();
    }
    catch ( const std::exception &Error )
    {
        Fail( QString::fromUtf8( Error.what() ) );
    }
}

}
