#include "bsp_lighting.h"

#include "entity_editing.h"
#include "entity_links.h"
#include "platform/resource_file.h"

#include <QFile>
#include <QCryptographicHash>
#include <QtEndian>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

namespace pble
{
    namespace
    {
        using Bytes = QByteArrayView;

        int I32( Bytes B, qsizetype iLoopIndex )
        {
            return qFromLittleEndian<qint32>( B.data() + iLoopIndex );
        }

        int I16( Bytes B, qsizetype iLoopIndex )
        {
            return qFromLittleEndian<qint16>( B.data() + iLoopIndex );
        }

        int U16( Bytes B, qsizetype iLoopIndex )
        {
            return qFromLittleEndian<quint16>( B.data() + iLoopIndex );
        }

        double Real( Bytes B, qsizetype iLoopIndex )
        {
            return std::bit_cast<float>( qFromLittleEndian<quint32>( B.data() + iLoopIndex ) );
        }

        Vec3 XYZ( Bytes B, qsizetype iLoopIndex )
        {
            return { Real( B, iLoopIndex ), Real( B, iLoopIndex + 4 ), Real( B, iLoopIndex + 8 ) };
        }

        bool Fits( Bytes BytesValue, qint64 iOffset, qint64 nSize )
        {
            return iOffset >= 0 && nSize >= 0 && nSize <= BytesValue.size() && iOffset <= BytesValue.size() - nSize;
        }

        std::vector<MapEntity_t> ReadEntities( Bytes BytesValue )
        {
            std::vector<MapEntity_t> ResultValue;
            qsizetype iPos = 0;
            const auto fnSkip = [&]
            {
                while ( iPos < BytesValue.size() && quint8( BytesValue[iPos] ) <= ' ' )
                    ++iPos;
            };

            const auto fnQuoted = [&]() -> std::optional<std::string>
            {
                fnSkip();

                if ( iPos == BytesValue.size() || BytesValue[iPos++] != '"' )
                    return {};

                const auto iStart = iPos;

                while ( iPos < BytesValue.size() && BytesValue[iPos] != '"' && BytesValue[iPos] )
                    ++iPos;

                if ( iPos == BytesValue.size() || BytesValue[iPos] != '"' )
                    return {};

                return std::string( BytesValue.data() + iStart, size_t( iPos++ - iStart ) );
            };

            fnSkip();

            while ( iPos < BytesValue.size() )
            {
                if ( BytesValue[iPos++] != '{' )
                    return {};

                MapEntity_t Entity;
                fnSkip();

                while ( iPos < BytesValue.size() && BytesValue[iPos] != '}' )
                {
                    const auto Key = fnQuoted();
                    const auto Value = fnQuoted();

                    if ( !Key || !Value )
                        return {};

                    if ( *Key == "classname" )
                        Entity.strClassName = *Value;
                    else
                        Entity.Properties.emplace_back( *Key, *Value );

                    fnSkip();
                }

                if ( iPos == BytesValue.size() )
                    return {};

                ++iPos;
                ResultValue.push_back( std::move( Entity ) );
                fnSkip();
            }

            return ResultValue;
        }

        int StyleIndex( const MapEntity_t &Entity )
        {
            const auto strValue = EntityProperty( Entity, "style" );
            int nNumber{};
            const auto Parsed = std::from_chars( strValue.data(), strValue.data() + strValue.size(), nNumber );

            return Parsed.ec == std::errc{} && Parsed.ptr == strValue.data() + strValue.size() && nNumber >= 0 && nNumber < 255 ? nNumber : 0;
        }

        std::array<std::string, 256> StylePatterns( const std::vector<MapEntity_t> &Entities )
        {
            std::array<std::string, 256> Styles;

            for ( int iLoopIndex = 0; iLoopIndex < 255; ++iLoopIndex )
                Styles[iLoopIndex] = LightStylePattern( iLoopIndex );

            for ( const auto &Entity : Entities )
            {
                if ( !FoldedEntityName( Entity.strClassName ).starts_with( "light" ) )
                    continue;

                const int iStyle = StyleIndex( Entity );

                if ( iStyle >= 32 && !EntityProperty( Entity, "targetname" ).empty() )
                    Styles[iStyle] = LightAppearance( Entity, true );
            }

            return Styles;
        }

        bool Overlaps( const Bounds_t &A, const Bounds_t &B )
        {
            constexpr double TOLERANCE = 0.5;

            return A.vecMins.dblX <= B.vecMaxs.dblX + TOLERANCE && A.vecMaxs.dblX >= B.vecMins.dblX - TOLERANCE &&
                   A.vecMins.dblY <= B.vecMaxs.dblY + TOLERANCE && A.vecMaxs.dblY >= B.vecMins.dblY - TOLERANCE &&
                   A.vecMins.dblZ <= B.vecMaxs.dblZ + TOLERANCE && A.vecMaxs.dblZ >= B.vecMins.dblZ - TOLERANCE;
        }

        void Include( Bounds_t &Bounds, Vec3 vecPoint )
        {
            Bounds.vecMins = { std::min( Bounds.vecMins.dblX, vecPoint.dblX ), std::min( Bounds.vecMins.dblY, vecPoint.dblY ), std::min( Bounds.vecMins.dblZ, vecPoint.dblZ ) };
            Bounds.vecMaxs = { std::max( Bounds.vecMaxs.dblX, vecPoint.dblX ), std::max( Bounds.vecMaxs.dblY, vecPoint.dblY ), std::max( Bounds.vecMaxs.dblZ, vecPoint.dblZ ) };
        }
    }

    std::string LightStylePattern( int iStyle )
    {
        static constexpr std::array<std::string_view, 13> STANDARD{
            "m", "mmnmmommommnonmmonqnmmo", "abcdefghijklmnopqrstuvwxyzyxwvutsrqponmlkjihgfedcba",
            "mmmmmaaaaammmmmaaaaaabcdefgabcdefg", "mamamamamama", "jklmnopqrstuvwxyzyxwvutsrqponmlkj",
            "nmonqnmomnmomomno", "mmmaaaabcdefgmmmmaaaammmaamm", "mmmaaammmaaammmabcdefaaaammmmabcdefmmmaaaa",
            "aaaaaaaazzzzzzzz", "mmamammmmammamamaaamammma", "abcdefghijklmnopqrrqponmlkjihgfedcba", "mmnnmmnnnmmnn" };

        if ( iStyle >= 0 && iStyle < int( STANDARD.size() ) )
            return std::string( STANDARD[iStyle] );

        return iStyle == 63 ? "a" : "";
    }

    std::string LightAppearance( const MapEntity_t &Entity, bool bCompiled )
    {
        const int iStyle = StyleIndex( Entity );
        const bool bNamed = !EntityProperty( Entity, "targetname" ).empty();

        if ( bNamed && ( !bCompiled || iStyle >= 32 ) )
        {
            if ( EntitySpawnFlags( Entity ).value_or( 0 ) & 1u )
                return "a";

            const auto strPattern = EntityProperty( Entity, "pattern" );

            if ( !strPattern.empty() && std::ranges::all_of( strPattern, []( char iC )
                                                             {
                                                                 return iC >= 'a' && iC <= 'z';
                                                             } ) )
                return std::string( strPattern );

            return "m";
        }

        return LightStylePattern( iStyle );
    }

    bool AnimatedPattern( std::string_view strPattern )
    {
        return strPattern.size() > 1 && strPattern.find_first_not_of( strPattern.front() ) != std::string_view::npos;
    }

    int LightStyleValue( std::string_view strPattern, qint64 iTick )
    {
        return strPattern.empty() ? 256 : 22 * ( strPattern[size_t( std::max<qint64>( iTick, 0 ) ) % strPattern.size()] - 'a' );
    }

    double LightGamma_t::MaterialModulation() const
    {
        if ( bClassicPreview )
            return 1.0;

        return Engine == GameEngine::GoldSrc || bOverbright ? 4.0 / 3.0 : 1.0;
    }

    double ClassicDisplay( double dblRadiance )
    {
        return std::pow( -std::expm1( -std::max( 0.0, dblRadiance ) ), 1.0 / 2.2 );
    }

    double PackClassicRadiance( double dblRadiance )
    {
        const double dblLevel = std::max( 0.0, dblRadiance );

        return std::sqrt( dblLevel / ( 1.0 + dblLevel ) );
    }

    double UnpackClassicRadiance( double dblPacked )
    {
        const double dblSquared = dblPacked * dblPacked;

        return dblSquared / std::max( 1.0 / 65536, 1.0 - dblSquared );
    }

    LightTransfer_t::LightTransfer_t( const LightGamma_t &Settings )
        : bClassicPreview( Settings.bClassicPreview )
    {
        iScale = Settings.MaterialModulation() > 1.0 ? 256 : int( std::lround( 256 * std::pow( 2.0, 1.0 / Settings.dblLight ) ) );
        const double dblKnee = 0.125 - 0.075 * std::pow( std::clamp( Settings.dblBrightness, 0.0, 1.0 ), 2 );
        const double dblExponent = Settings.Engine == GameEngine::GoldSrc ? double( float( 1.0 / Settings.dblGamma ) ) : 1.0 / Settings.dblGamma;

        for ( size_t iLoopIndex = 0; iLoopIndex < Channel.size(); ++iLoopIndex )
        {
            double dblLight = std::pow( iLoopIndex / 1023.0, Settings.dblLight ) * std::max( 1.0, Settings.dblBrightness );

            if ( Settings.Engine == GameEngine::GoldSrc )
                dblLight = float( dblLight );

            dblLight = dblLight <= dblKnee ? dblLight * 0.125 / dblKnee : 0.125 + ( dblLight - dblKnee ) * 0.875 / ( 1 - dblKnee );
            Channel[iLoopIndex] = uchar( std::clamp( int( 1023 * std::pow( dblLight, dblExponent ) ), 0, 1023 ) >> 2 );
        }
    }

    unsigned char LightTransfer_t::operator()( int iSum ) const
    {
        return Channel[std::min( qint64( 1023 ), qint64( iScale ) * iSum >> 14 )];
    }

    std::vector<LightmapRGB> StyledLightmap_t::Colors( const LightTransfer_t &Transfer, qint64 iTick ) const
    {
        std::vector<int> Weights;

        for ( const auto &Layer : Layers )
            Weights.push_back( LightStyleValue( Layer.strPattern, iTick ) );

        std::vector<LightmapRGB> Out( size_t( nWidth ) * nHeight );

        if ( Transfer.bClassicPreview )
        {
            static const auto Radiance = []
            {
                std::array<double, 256> Values{};

                for ( size_t iLoopIndex = 0; iLoopIndex < Values.size(); ++iLoopIndex )
                    Values[iLoopIndex] = UnpackClassicRadiance( iLoopIndex / 255.0 );

                return Values;
            }();

            for ( size_t iLoopIndex = 0; iLoopIndex < Out.size(); ++iLoopIndex )
            {
                for ( int iC = 0; iC < 3; ++iC )
                {
                    double dblSum = 0;

                    for ( size_t iThirdIndex = 0; iThirdIndex < Layers.size(); ++iThirdIndex )
                        dblSum += Radiance[Layers[iThirdIndex].Pixels[iLoopIndex][iC]] * ( Weights[iThirdIndex] / 264.0 );

                    Out[iLoopIndex][iC] = uchar( std::lround( 255 * PackClassicRadiance( dblSum ) ) );
                }
            }

            return Out;
        }

        for ( size_t iLoopIndex = 0; iLoopIndex < Out.size(); ++iLoopIndex )
        {
            std::array<int, 3> Sum{};

            for ( size_t iThirdIndex = 0; iThirdIndex < Layers.size(); ++iThirdIndex )
                for ( int iC = 0; iC < 3; ++iC )
                    Sum[iC] += Weights[iThirdIndex] * Layers[iThirdIndex].Pixels[iLoopIndex][iC];

            for ( int iC = 0; iC < 3; ++iC )
                Out[iLoopIndex][iC] = Transfer( Sum[iC] );
        }

        return Out;
    }

    std::array<unsigned char, 256> StyleZeroTransfer( const LightGamma_t &Settings )
    {
        const LightTransfer_t Transfer( Settings );
        std::array<unsigned char, 256> ResultValue{};

        for ( int iLoopIndex = 0; iLoopIndex < int( ResultValue.size() ); ++iLoopIndex )
            ResultValue[iLoopIndex] = Transfer( 264 * iLoopIndex );

        return ResultValue;
    }

    std::shared_ptr<CBSPLighting> CBSPLighting::Read( const QString &strPath, const LightGamma_t &Gamma, const QByteArray &ExpectedHash )
    {
        QFile File( strPath );

        if ( !OpenResourceForReading( File ) || File.size() < 124 || File.size() > 256 * 1024 * 1024 )
            return {};

        const auto Data = File.readAll();

        if ( Data.size() != File.size() || I32( Data, 0 ) != 30 )
            return {};

        if ( !ExpectedHash.isEmpty() && QCryptographicHash::hash( Data, QCryptographicHash::Sha256 ) != ExpectedHash )
            return {};

        std::array<Bytes, 15> Lump;

        for ( int iLoopIndex = 0; iLoopIndex < int( Lump.size() ); ++iLoopIndex )
        {
            const int iOffset = I32( Data, 4 + 8 * iLoopIndex );
            const int nSize = I32( Data, 8 + 8 * iLoopIndex );

            if ( !Fits( Data, iOffset, nSize ) )
                return {};

            Lump[iLoopIndex] = Bytes( Data ).sliced( iOffset, nSize );
        }

        const auto Planes = Lump[1];
        const auto Textures = Lump[2];
        const auto Verts = Lump[3];
        const auto Info = Lump[6];
        const auto Faces = Lump[7];
        const auto Samples = Lump[8];
        const auto Edges = Lump[12];
        const auto Surfedges = Lump[13];
        const auto Models = Lump[14];

        if ( !Fits( Textures, 0, 4 ) || Samples.empty() || !Fits( Models, 0, 64 ) || Faces.size() % 20 || Models.size() % 64 )
            return {};

        const int nTextureCount = I32( Textures, 0 );

        if ( nTextureCount > 32768 || !Fits( Textures, 4, 4LL * nTextureCount ) || Models.size() / 64 > 65536 || Faces.size() / 20 > 1000000 )
            return {};

        std::vector<std::string> Names( nTextureCount );

        for ( int iLoopIndex = 0; iLoopIndex < nTextureCount; ++iLoopIndex )
        {
            const int iOffset = I32( Textures, 4 + 4 * iLoopIndex );

            if ( !Fits( Textures, iOffset, 40 ) )
                continue;

            const char *pszName = Textures.data() + iOffset;
            Names[iLoopIndex] = FoldedEntityName( std::string_view( pszName, std::find( pszName, pszName + 16, '\0' ) - pszName ) );
        }

        auto pResult = std::make_shared<CBSPLighting>();
        const auto Entities = ReadEntities( Lump[0] );

        struct Owner_t
        {
            std::string strName;
            Vec3 vecOrigin;
        };

        std::vector<Owner_t> Owners( Models.size() / 64 );
        Owners[0].strName = "worldspawn";

        for ( const auto &E : Entities )
        {
            const auto strModel = EntityProperty( E, "model" );
            int iIndex{};

            if ( strModel.size() > 1 && strModel[0] == '*' &&
                 std::from_chars( strModel.data() + 1, strModel.data() + strModel.size(), iIndex ).ec == std::errc{} && iIndex > 0 && size_t( iIndex ) < Owners.size() )
                Owners[iIndex] = { FoldedEntityName( E.strClassName ), EntityOrigin( E ).value_or( Vec3{} ) };
        }

        const auto Styles = StylePatterns( Entities );
        const LightTransfer_t Transfer( Gamma );
        qint64 iDecodedLuxels = 0;
        qint64 iWindingVertices = 0;

        for ( size_t iModel = 0; iModel < Owners.size(); ++iModel )
        {
            const auto &Owner = Owners[iModel];

            if ( Owner.strName.empty() )
                continue;

            const int iFirst = I32( Models, iModel * 64 + 56 );
            const int nFaceCount = I32( Models, iModel * 64 + 60 );

            if ( !Fits( Faces, 20LL * iFirst, 20LL * nFaceCount ) )
                return {};

            for ( int iF = iFirst; iF < iFirst + nFaceCount; ++iF )
            {
                const auto Row = Faces.sliced( 20 * iF, 20 );
                const int iLight = I32( Row, 16 );
                const int iTextureInfo = I16( Row, 10 );
                const int iPlane = U16( Row, 0 );

                if ( iLight < 0 )
                    continue;

                if ( !Fits( Planes, 20 * iPlane, 20 ) || !Fits( Info, 40LL * iTextureInfo, 40 ) )
                    return {};

                const auto Definition = Info.sliced( 40 * iTextureInfo, 40 );

                if ( I32( Definition, 36 ) & 1 )
                    continue;

                const int iTex = I32( Definition, 32 );

                if ( iTex < 0 || iTex >= nTextureCount || Names[iTex].empty() )
                    continue;

                BSPLightFace_t Face;
                const int iSign = I16( Row, 2 ) ? -1 : 1;
                Face.Plane.vecNormal = XYZ( Planes, 20 * iPlane ) * iSign;
                Face.Plane.dblDistance = Real( Planes, 20 * iPlane + 12 ) * iSign + Dot( Face.Plane.vecNormal, Owner.vecOrigin );
                Face.vecU = XYZ( Definition, 0 );
                Face.vecV = XYZ( Definition, 16 );
                Face.vecOffset = { Real( Definition, 12 ) - Dot( Face.vecU, Owner.vecOrigin ), Real( Definition, 28 ) - Dot( Face.vecV, Owner.vecOrigin ) };
                const int iBegin = I32( Row, 4 );
                const int nEdgeCount = I16( Row, 8 );
                iWindingVertices += nEdgeCount;

                if ( nEdgeCount < 3 || nEdgeCount > 4096 || iWindingVertices > 4000000 || !Fits( Surfedges, 4LL * iBegin, 4LL * nEdgeCount ) )
                    return {};

                Vec2_t vecLo{};
                Vec2_t vecHi{};

                for ( int iInnerIndex = 0; iInnerIndex < nEdgeCount; ++iInnerIndex )
                {
                    const int iEdge = I32( Surfedges, 4 * ( iBegin + iInnerIndex ) );
                    const qint64 iOff = 4 * std::abs( qint64( iEdge ) );

                    if ( !Fits( Edges, iOff, 4 ) )
                        return {};

                    const int iVi = U16( Edges, iOff + ( iEdge < 0 ? 2 : 0 ) );

                    if ( !Fits( Verts, 12 * iVi, 12 ) )
                        return {};

                    const auto vecPoint = XYZ( Verts, 12 * iVi ) + Owner.vecOrigin;
                    const double dblU = ( Dot( Face.vecU, vecPoint ) + Face.vecOffset.dblX ) / 16;
                    const double dblV = ( Dot( Face.vecV, vecPoint ) + Face.vecOffset.dblY ) / 16;

                    if ( !IsFinite( vecPoint ) || !std::isfinite( dblU ) || !std::isfinite( dblV ) || std::abs( dblU ) > 1e8 || std::abs( dblV ) > 1e8 )
                        return {};

                    Face.Winding.push_back( vecPoint );

                    if ( iInnerIndex == 0 )
                    {
                        Face.Bounds = { vecPoint, vecPoint };
                        vecLo = vecHi = { dblU, dblV };
                    }
                    else
                    {
                        Include( Face.Bounds, vecPoint );
                        vecLo = { std::min( vecLo.dblX, dblU ), std::min( vecLo.dblY, dblV ) };
                        vecHi = { std::max( vecHi.dblX, dblU ), std::max( vecHi.dblY, dblV ) };
                    }
                }

                Face.iS = int( std::floor( vecLo.dblX ) );
                Face.iT = int( std::floor( vecLo.dblY ) );
                Face.nWidth = int( std::ceil( vecHi.dblX ) ) - Face.iS + 1;
                Face.nHeight = int( std::ceil( vecHi.dblY ) ) - Face.iT + 1;
                const auto nSize = qint64( Face.nWidth ) * Face.nHeight;
                int iLayers = 0;

                while ( iLayers < 4 && quint8( Row[12 + iLayers] ) != 255 )
                    ++iLayers;

                iDecodedLuxels += nSize;

                if ( nSize > 65536 || iDecodedLuxels > 16000000 || !Fits( Samples, iLight, nSize * 3 * iLayers ) )
                    return {};

                bool bAnimated = false;
                std::array<int, 4> Weights{};

                for ( int iThirdIndex = 0; iThirdIndex < iLayers; ++iThirdIndex )
                {
                    const auto &strPattern = Styles[quint8( Row[12 + iThirdIndex] )];
                    Weights[iThirdIndex] = LightStyleValue( strPattern, 0 );
                    bAnimated |= AnimatedPattern( strPattern );
                }

                if ( bAnimated )
                {
                    auto pMap = std::make_shared<StyledLightmap_t>();
                    pMap->nWidth = Face.nWidth;
                    pMap->nHeight = Face.nHeight;

                    for ( int iThirdIndex = 0; iThirdIndex < iLayers; ++iThirdIndex )
                    {
                        auto &Layer = pMap->Layers.emplace_back();
                        Layer.strPattern = Styles[quint8( Row[12 + iThirdIndex] )];
                        Layer.Pixels.resize( nSize );
                        std::memcpy( Layer.Pixels.data(), Samples.data() + iLight + 3 * iThirdIndex * nSize, nSize * 3 );
                    }

                    Face.Light = pMap->Colors( Transfer, 0 );
                    Face.pAnimation = std::move( pMap );
                }
                else
                {
                    Face.Light.resize( nSize );

                    for ( int iLoopIndex = 0; iLoopIndex < nSize; ++iLoopIndex )
                    {
                        std::array<int, 3> Sum{};

                        for ( int iThirdIndex = 0; iThirdIndex < iLayers; ++iThirdIndex )
                            for ( int iC = 0; iC < 3; ++iC )
                                Sum[iC] += Weights[iThirdIndex] * quint8( Samples[iLight + 3 * ( iThirdIndex * nSize + iLoopIndex ) + iC] );

                        for ( int iC = 0; iC < 3; ++iC )
                            Face.Light[iLoopIndex][iC] = Transfer( Sum[iC] );
                    }
                }

                pResult->m_Surfaces[{ Owner.strName, Names[iTex] }].push_back( std::move( Face ) );
                ++pResult->m_nFaceCount;
            }
        }

        return pResult->m_Surfaces.empty() ? nullptr : pResult;
    }

    std::vector<const BSPLightFace_t *> CBSPLighting::Patches( const CBrush &Brush, const BrushFace_t &Face, const std::string &strOwner ) const
    {
        std::vector<const BSPLightFace_t *> ResultValue;
        const auto Found = m_Surfaces.find( { strOwner, FoldedEntityName( Face.Texture.strName ) } );

        if ( Found == m_Surfaces.end() || Face.Winding.empty() )
            return ResultValue;

        const auto vecPoint = Brush.Vertices()[Face.Winding.front()];
        Bounds_t Bounds{ vecPoint, vecPoint };
        std::vector<Vec3> PolygonValue;

        for ( const auto iLoopIndex : Face.Winding )
        {
            Include( Bounds, Brush.Vertices()[iLoopIndex] );
            PolygonValue.push_back( Brush.Vertices()[iLoopIndex] );
        }

        const auto fnSeparates = [&]( const auto &A, const auto &B )
        {
            for ( size_t iInnerIndex = 0; iInnerIndex < A.size(); ++iInnerIndex )
            {
                const auto vecAxis = Cross( A[( iInnerIndex + 1 ) % A.size()] - A[iInnerIndex], Face.Plane.vecNormal );
                const auto fnRange = [&]( const auto &Points )
                {
                    double dblLo = Dot( Points[0], vecAxis );
                    double dblHi = dblLo;

                    for ( const auto P : Points )
                    {
                        const auto K = Dot( P, vecAxis );
                        dblLo = std::min( dblLo, K );
                        dblHi = std::max( dblHi, K );
                    }

                    return std::pair{ dblLo, dblHi };
                };

                const auto [Low, High] = fnRange( A );
                const auto [First, Last] = fnRange( B );
                const double dblLength = std::sqrt( Dot( vecAxis, vecAxis ) );

                if ( dblLength > 1e-6 && std::min( High, Last ) - std::max( Low, First ) < 0.01 * dblLength )
                    return true;
            }

            return false;
        };

        for ( const auto &Patch : Found->second )
        {
            if ( Dot( Face.Plane.vecNormal, Patch.Plane.vecNormal ) < 0.99999 || !Overlaps( Bounds, Patch.Bounds ) )
                continue;

            if ( std::ranges::all_of( Face.Winding, [&]( auto I )
                                      {
                                          return std::abs( Dot( Patch.Plane.vecNormal, Brush.Vertices()[I] ) - Patch.Plane.dblDistance ) < 0.5;
                                      } ) &&
                 !fnSeparates( PolygonValue, Patch.Winding ) && !fnSeparates( Patch.Winding, PolygonValue ) )
                ResultValue.push_back( &Patch );
        }

        return ResultValue;
    }

    std::optional<Vec3> CBSPLighting::Sample( const std::vector<const BSPLightFace_t *> &Patches, Vec3 vecPoint, double dblPadding,
                                              const BSPLightFace_t **ppSource, LightmapTap_t *pLocation )
    {
        const BSPLightFace_t *pBest = nullptr;
        double dblNearest = dblPadding * dblPadding;

        for ( const auto *pFace : Patches )
        {
            const Bounds_t Area{ vecPoint - Vec3{ dblPadding, dblPadding, dblPadding }, vecPoint + Vec3{ dblPadding, dblPadding, dblPadding } };

            if ( !Overlaps( Area, pFace->Bounds ) )
                continue;

            bool bPositive = false;
            bool bNegative = false;
            double dblD = std::numeric_limits<double>::infinity();

            for ( size_t iLoopIndex = 0; iLoopIndex < pFace->Winding.size(); ++iLoopIndex )
            {
                const auto vecA = pFace->Winding[iLoopIndex];
                const auto vecEdge = pFace->Winding[( iLoopIndex + 1 ) % pFace->Winding.size()] - vecA;
                const auto vecDelta = vecPoint - vecA;
                const auto dblSide = Dot( Cross( vecEdge, vecDelta ), pFace->Plane.vecNormal );
                bPositive |= dblSide > 1e-4;
                bNegative |= dblSide < -1e-4;
                const auto vecAway = vecDelta - vecEdge * std::clamp( Dot( vecDelta, vecEdge ) / std::max( 1e-12, Dot( vecEdge, vecEdge ) ), 0.0, 1.0 );
                dblD = std::min( dblD, Dot( vecAway, vecAway ) );
            }

            if ( !( bPositive && bNegative ) )
            {
                pBest = pFace;

                break;
            }

            if ( dblD <= dblNearest )
            {
                dblNearest = dblD;
                pBest = pFace;
            }
        }

        if ( !pBest )
            return {};

        const auto &F = *pBest;
        const double dblS = std::clamp( ( Dot( vecPoint, F.vecU ) + F.vecOffset.dblX ) / 16 - F.iS, 0.0, double( F.nWidth - 1 ) );
        const double dblT = std::clamp( ( Dot( vecPoint, F.vecV ) + F.vecOffset.dblY ) / 16 - F.iT, 0.0, double( F.nHeight - 1 ) );
        const LightmapTap_t Tap{ int( dblS ), int( dblT ), float( dblS - int( dblS ) ), float( dblT - int( dblT ) ) };

        if ( ppSource )
            *ppSource = pBest;

        if ( pLocation )
            *pLocation = Tap;

        return Tap.Sample( F.Light, F.nWidth, F.nHeight );
    }

    Vec3 LightmapTap_t::Sample( const std::vector<LightmapRGB> &Pixels, int nWidth, int nHeight ) const
    {
        const auto fnPixel = [&]( int iPx, int iPy )
        {
            const auto &C = Pixels[std::min( iPy, nHeight - 1 ) * nWidth + std::min( iPx, nWidth - 1 )];

            return Vec3{ double( C[0] ), double( C[1] ), double( C[2] ) } * ( 1.0 / 255 );
        };

        const auto vecTop = fnPixel( iX, iY ) * ( 1 - flFx ) + fnPixel( iX + 1, iY ) * flFx;
        const auto vecBottom = fnPixel( iX, iY + 1 ) * ( 1 - flFx ) + fnPixel( iX + 1, iY + 1 ) * flFx;

        return vecTop * ( 1 - flFy ) + vecBottom * flFy;
    }
}
