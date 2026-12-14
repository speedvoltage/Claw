#include "studio_preview.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QQuaternion>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <set>

namespace pble
{
    namespace
    {
        struct InvalidStudio_t
        {
        };

        void Require( bool bValid )
        {
            if ( !bValid )
                throw InvalidStudio_t{};
        }

        class CStudioFile
        {
        public:
            explicit CStudioFile( QByteArrayView BytesValue, bool bGroup = false )
                : m_Bytes( BytesValue )
            {
                const int iHeader = bGroup ? 76 : 244;
                Require( m_Bytes.size() >= iHeader && m_Bytes.size() <= MAX_STUDIO_FILE_BYTES && m_Bytes.first( 4 ) == ( bGroup ? "IDSQ" : "IDST" ) &&
                         Integer( 4 ) == 10 );

                const auto nSize = Integer( 72 );
                Require( nSize >= iHeader && nSize <= m_Bytes.size() );

                m_Bytes = m_Bytes.first( nSize );
            }

            int Table( int iOffset, int nCount, int iStride, int nLimit ) const
            {
                Require( iOffset >= 0 && iOffset <= m_Bytes.size() && nCount >= 0 && nCount <= nLimit &&
                         nCount <= ( m_Bytes.size() - iOffset ) / iStride );

                return iOffset;
            }

            int Integer( int iOffset ) const
            {
                return qFromLittleEndian<qint32>( m_Bytes.data() + Table( iOffset, 1, 4, 1 ) );
            }

            int Word( int iOffset ) const
            {
                return qFromLittleEndian<qint16>( m_Bytes.data() + Table( iOffset, 1, 2, 1 ) );
            }

            int UnsignedWord( int iOffset ) const
            {
                return qFromLittleEndian<quint16>( m_Bytes.data() + Table( iOffset, 1, 2, 1 ) );
            }

            int Byte( int iOffset ) const
            {
                return static_cast<unsigned char>( m_Bytes[Table( iOffset, 1, 1, 1 )] );
            }

            float Real( int iOffset ) const
            {
                const auto flValue = std::bit_cast<float>( Integer( iOffset ) );
                Require( std::isfinite( flValue ) );

                return flValue;
            }

            QString Label( int iOffset ) const
            {
                const auto BytesValue = m_Bytes.sliced( Table( iOffset, 1, 32, 1 ), 32 );
                const auto iEnd = BytesValue.indexOf( '\0' );

                return QString::fromLatin1( BytesValue.first( iEnd < 0 ? BytesValue.size() : iEnd ) );
            }

            Vec3 Vector( int iOffset ) const
            {
                const Vec3 vecV{ std::bit_cast<float>( Integer( iOffset ) ), std::bit_cast<float>( Integer( iOffset + 4 ) ),
                                 std::bit_cast<float>( Integer( iOffset + 8 ) ) };
                Require( IsFinite( vecV ) );

                return vecV;
            }

            std::optional<Bounds_t> SequenceBounds( int iOffset ) const
            {
                const auto fnComponent = [&]( int iLoopIndex )
                {
                    return std::bit_cast<float>( Integer( iOffset + iLoopIndex * 4 ) );
                };

                const Bounds_t Value{ { fnComponent( 0 ), fnComponent( 1 ), fnComponent( 2 ) }, { fnComponent( 3 ), fnComponent( 4 ), fnComponent( 5 ) } };

                if ( !IsFinite( Value.vecMins ) || !IsFinite( Value.vecMaxs ) || Value.vecMins.dblX >= Value.vecMaxs.dblX ||
                     Value.vecMins.dblY >= Value.vecMaxs.dblY || Value.vecMins.dblZ >= Value.vecMaxs.dblZ )
                    return {};

                return Value;
            }

        private:
            QByteArrayView m_Bytes;
        };

        constexpr std::size_t MAX_DECODED = 64 * 1024 * 1024;
        constexpr int MAX_TRIANGLES = 65536;

        std::vector<StudioBone_t> ReadBones( const CStudioFile &File )
        {
            const int nCount = File.Integer( 140 );
            const int iStart = File.Table( File.Integer( 144 ), nCount, 112, 256 );
            std::vector<StudioBone_t> Bones;

            for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const int iBone = iStart + iLoopIndex * 112;
                const int iParent = File.Integer( iBone + 32 );
                Require( iParent >= -1 && iParent < iLoopIndex );

                Bones.push_back( { iParent, File.Vector( iBone + 64 ), File.Vector( iBone + 76 ), File.Vector( iBone + 88 ), File.Vector( iBone + 100 ), {} } );
            }

            return Bones;
        }

        void ReadTextures( const CStudioFile &File, StudioPreview_t &Preview )
        {
            const int nCount = File.Integer( 180 );
            const int iStart = File.Table( File.Integer( 184 ), nCount, 80, 1024 );

            for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const int iTexture = iStart + iLoopIndex * 80;
                const int nWidth = File.Integer( iTexture + 68 );
                const int nHeight = File.Integer( iTexture + 72 );
                Require( nWidth > 0 && nWidth <= 4096 && nHeight > 0 && nHeight <= 4096 );

                const int iArea = nWidth * nHeight;
                const int iData = File.Table( File.Integer( iTexture + 76 ), iArea + 768, 1, 4096 * 4096 + 768 );
                Require( std::size_t( iArea ) * 4 <= MAX_DECODED - Preview.nBytes );

                const int iFlags = File.Integer( iTexture + 64 );
                const bool bMasked = ( iFlags & 0x40 ) != 0;
                std::array<std::array<unsigned char, 4>, 256> PaletteValue{};

                for ( int iInnerIndex = 0; iInnerIndex < 256; ++iInnerIndex )
                {
                    const int iRGB = iData + iArea + iInnerIndex * 3;
                    PaletteValue[iInnerIndex] = { static_cast<unsigned char>( File.Byte( iRGB ) ), static_cast<unsigned char>( File.Byte( iRGB + 1 ) ),
                                                  static_cast<unsigned char>( File.Byte( iRGB + 2 ) ), static_cast<unsigned char>( bMasked && iInnerIndex == 255 ? 0 : 255 ) };
                }

                QImage Image( nWidth, nHeight, QImage::Format_RGBA8888 );
                Require( !Image.isNull() );

                for ( int iY = 0; iY < nHeight; ++iY )
                {
                    auto *pOut = Image.scanLine( iY );

                    for ( int iX = 0; iX < nWidth; ++iX )
                    {
                        const auto &Pixel = PaletteValue[File.Byte( iData + iY * nWidth + iX )];
                        std::copy( Pixel.begin(), Pixel.end(), pOut + iX * 4 );
                    }
                }

                Preview.nBytes += std::size_t( iArea ) * 4;
                Preview.Textures.push_back( { std::move( Image ), bMasked, ( iFlags & 4 ) != 0, ( iFlags & 32 ) != 0, ( iFlags & 1 ) != 0 } );
            }

            const int iMaterials = File.Integer( 192 );
            const int iSkins = File.Integer( 196 );
            Require( iMaterials >= 0 && iMaterials <= 1024 && iSkins >= 0 && iSkins <= 256 );

            int iOffset = File.Table( File.Integer( 200 ), iMaterials * iSkins, 2, 1024 * 256 );

            for ( int iLoopIndex = 0; iLoopIndex < iSkins; ++iLoopIndex )
            {
                auto &Mapping = Preview.Skins.emplace_back();

                for ( int iInnerIndex = 0; iInnerIndex < iMaterials; ++iInnerIndex, iOffset += 2 )
                {
                    const int iIndex = File.Word( iOffset );
                    Require( iIndex >= 0 && iIndex < nCount );

                    Mapping.push_back( iIndex );
                }
            }
        }

        void Extend( Bounds_t &Bounds, Vec3 vecPoint )
        {
            for ( auto pComponent : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                Bounds.vecMins.*pComponent = std::min( Bounds.vecMins.*pComponent, vecPoint.*pComponent );
                Bounds.vecMaxs.*pComponent = std::max( Bounds.vecMaxs.*pComponent, vecPoint.*pComponent );
            }
        }

        struct BoneVector_t
        {
            QVector3D vecValue;
            std::uint8_t iBone{};
        };

        std::vector<BoneVector_t> ReadVectors( const CStudioFile &File, int iTable, std::vector<StudioBone_t> &Bones, bool bNormals )
        {
            const int nCount = File.Integer( iTable );
            const int iBoneIDs = File.Table( File.Integer( iTable + 4 ), nCount, 1, 65536 );
            const int iPositions = File.Table( File.Integer( iTable + 8 ), nCount, 12, 65536 );
            std::vector<BoneVector_t> ResultValue;
            ResultValue.reserve( nCount );

            for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const int iBone = File.Byte( iBoneIDs + iLoopIndex );
                Require( std::size_t( iBone ) < Bones.size() );

                const auto vecP = File.Vector( iPositions + iLoopIndex * 12 );
                Require( std::max( { std::abs( vecP.dblX ), std::abs( vecP.dblY ), std::abs( vecP.dblZ ) } ) < 1e7 );

                if ( !bNormals )
                {
                    auto &Box = Bones[iBone].VertexBounds;

                    if ( !Box )
                        Box = Bounds_t{ vecP, vecP };
                    else
                        Extend( *Box, vecP );
                }

                ResultValue.push_back( { { float( vecP.dblX ), float( vecP.dblY ), float( vecP.dblZ ) }, std::uint8_t( iBone ) } );
            }

            return ResultValue;
        }

        StudioMesh_t ReadMesh( const CStudioFile &File, int iMesh, const std::vector<BoneVector_t> &Positions,
                               const std::vector<BoneVector_t> &Normals, int &iTriangleBudget )
        {
            const int nCount = File.Integer( iMesh );
            Require( nCount >= 0 && nCount <= iTriangleBudget );

            iTriangleBudget -= nCount;

            StudioMesh_t ResultValue{ File.Integer( iMesh + 8 ), {} };
            ResultValue.Triangles.reserve( nCount * 3 );
            ResultValue.EdgeMasks.reserve( nCount );
            std::set<std::pair<int, int>> Edges;
            int iCursor = File.Integer( iMesh + 4 );

            while ( const int iCommand = File.Word( iCursor ) )
            {
                const int nLength = std::abs( iCommand );
                Require( nLength >= 3 && nLength - 2 <= nCount - int( ResultValue.Triangles.size() / 3 ) );

                iCursor = File.Table( iCursor + 2, nLength, 8, 32768 );
                std::pair<int, StudioVertex_t> First;
                std::pair<int, StudioVertex_t> Previous;

                for ( int iLoopIndex = 0; iLoopIndex < nLength; ++iLoopIndex, iCursor += 8 )
                {
                    const int iVertex = File.Word( iCursor );
                    Require( iVertex >= 0 && std::size_t( iVertex ) < Positions.size() );

                    const auto iNormal = File.Word( iCursor + 2 );
                    Require( Normals.empty() || ( iNormal >= 0 && std::size_t( iNormal ) < Normals.size() ) );

                    const auto N = Normals.empty() ? BoneVector_t{} : Normals[iNormal];
                    const StudioVertex_t Current{ Positions[iVertex].vecValue, { File.Word( iCursor + 4 ), File.Word( iCursor + 6 ) }, N.vecValue, Positions[iVertex].iBone, N.iBone };

                    if ( iLoopIndex >= 2 )
                    {
                        const bool bReverse = iCommand > 0 && iLoopIndex % 2;

                        // Peter: Studio triangle commands wind clockwise on the exterior. Store the same outward winding as editor geometry.
                        const auto &A = bReverse ? First : Previous;
                        const auto &B = bReverse ? Previous : First;
                        ResultValue.Triangles.insert( ResultValue.Triangles.end(), { A.second, B.second, Current } );
                        const std::array Corners{ A.first, B.first, iVertex };
                        std::uint8_t iMask{};

                        for ( int iInnerIndex = 0; iInnerIndex < 3; ++iInnerIndex )
                        {
                            const auto iFrom = Corners[iInnerIndex];
                            const auto iTo = Corners[( iInnerIndex + 1 ) % 3];

                            if ( iFrom != iTo && Edges.emplace( std::min( iFrom, iTo ), std::max( iFrom, iTo ) ).second )
                                iMask |= std::uint8_t( 1u << iInnerIndex );
                        }

                        ResultValue.EdgeMasks.push_back( iMask );
                    }

                    if ( iLoopIndex == 0 || ( iCommand > 0 && iLoopIndex >= 2 ) )
                        First = iLoopIndex == 0 ? std::pair{ iVertex, Current } : Previous;

                    Previous = { iVertex, Current };
                }
            }

            Require( ResultValue.Triangles.size() == std::size_t( nCount ) * 3 );

            return ResultValue;
        }

        void ReadChannels( const CStudioFile &Data, int iStart, int iBlends, StudioSequence_t &Sequence, StudioPreview_t &Preview )
        {
            const int iBones = int( Preview.Bones.size() );
            Require( iBlends >= 1 && iBlends <= 16 );

            Data.Table( iStart, iBones * iBlends, 12, 256 * 16 );

            for ( int iBone = 0; iBone < iBones; ++iBone )
            {
                const int iChannels = iStart + iBone * 12;

                for ( int iAxis = 0; iAxis < 6; ++iAxis )
                {
                    const auto iDisplacement = Data.UnsignedWord( iChannels + iAxis * 2 );

                    if ( !iDisplacement )
                        continue;

                    const auto nBytes = sizeof( StudioChannel_t ) + std::size_t( Sequence.nFrames ) * sizeof( std::int16_t );
                    Require( nBytes <= MAX_DECODED - Preview.nBytes );

                    Preview.nBytes += nBytes;
                    auto &Channel = Sequence.Channels.emplace_back( StudioChannel_t{ iBone, iAxis, {} } );
                    Channel.Samples.reserve( Sequence.nFrames );
                    int iCursor = iChannels + iDisplacement;

                    while ( int( Channel.Samples.size() ) < Sequence.nFrames )
                    {
                        const int iValues = Data.Byte( iCursor );
                        const int iDuration = Data.Byte( iCursor + 1 );
                        Require( iValues > 0 && iValues <= iDuration );

                        iCursor = Data.Table( iCursor + 2, iValues, 2, 255 );
                        const int iNeeded = std::min( iDuration, Sequence.nFrames - int( Channel.Samples.size() ) );

                        for ( int iFrame = 0; iFrame < iNeeded; ++iFrame )
                            Channel.Samples.push_back( std::int16_t( Data.Word( iCursor + std::min( iFrame, iValues - 1 ) * 2 ) ) );

                        iCursor += iValues * 2;
                    }
                }
            }

            Sequence.bAvailable = true;
        }

        void ReadSequences( const CStudioFile &Model, StudioPreview_t &Preview, const StudioGroupLoader &fnLoadGroup )
        {
            const int nCount = Model.Integer( 164 );
            const int iStart = Model.Table( Model.Integer( 168 ), nCount, 176, 2048 );

            if ( !nCount )
                return;

            const int iGroups = Model.Integer( 172 );
            const int iGroupTable = Model.Table( Model.Integer( 176 ), iGroups, 104, 32 );
            Require( iGroups > 0 );

            std::vector<std::vector<int>> ByGroup( iGroups );

            for ( int iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
            {
                const int iSeq = iStart + iLoopIndex * 176;
                auto &Sequence = Preview.Sequences.emplace_back();
                Sequence.strLabel = Model.Label( iSeq );
                Sequence.dblFPS = Model.Real( iSeq + 32 );
                Sequence.bLoop = ( Model.Integer( iSeq + 36 ) & 1 ) != 0;
                Sequence.iActivity = Model.Integer( iSeq + 40 );
                Sequence.nFrames = Model.Integer( iSeq + 56 );
                Sequence.iMotionFlags = Model.Integer( iSeq + 68 );
                Sequence.iMotionBone = Model.Integer( iSeq + 72 );
                Sequence.Bounds = Model.SequenceBounds( iSeq + 96 );
                const int iGroup = Model.Integer( iSeq + 156 );
                Require( iGroup >= 0 && iGroup < iGroups && Sequence.nFrames >= 1 && Sequence.nFrames <= 65536 &&
                         Sequence.dblFPS >= 0 && Sequence.dblFPS <= 10000 );

                ByGroup[iGroup].push_back( iSeq );
            }

            for ( int iG = 0; iG < iGroups; ++iG )
            {
                if ( ByGroup[iG].empty() )
                    continue;

                QByteArray External;
                std::optional<CStudioFile> GroupFile;

                if ( iG != 0 )
                {
                    if ( !fnLoadGroup || ( External = fnLoadGroup( iG ) ).isEmpty() )
                        continue;

                    GroupFile.emplace( External, true );
                }

                const auto &File = iG == 0 ? Model : *GroupFile;
                const int iBase = iG == 0 ? Model.Table( Model.Integer( iGroupTable + 100 ), 0, 1, 0 ) : 0;

                for ( const int iSeq : ByGroup[iG] )
                {
                    auto &Sequence = Preview.Sequences[( iSeq - iStart ) / 176];
                    const int iOffset = File.Table( Model.Integer( iSeq + 124 ), 0, 1, 0 );
                    ReadChannels( File, iBase + iOffset, Model.Integer( iSeq + 120 ), Sequence, Preview );
                }
            }
        }

        QQuaternion BoneRotation( Vec3 angAngles )
        {
            const auto angDegrees = angAngles * ( 180.0 / std::numbers::pi );

            return QQuaternion::fromAxisAndAngle( 0, 0, 1, float( angDegrees.dblZ ) ) *
                   QQuaternion::fromAxisAndAngle( 0, 1, 0, float( angDegrees.dblY ) ) *
                   QQuaternion::fromAxisAndAngle( 1, 0, 0, float( angDegrees.dblX ) );
        }

        BrushTransform_t LocalTransform( Vec3 vecPosition, Vec3 angAngles, Vec3 angNextAngles, double dblFraction )
        {
            if ( angAngles == angNextAngles || dblFraction == 0 )
            {
                auto Transform = BrushTransform_t::Rotation( angAngles * ( 180.0 / std::numbers::pi ) );
                Transform.vecOffset = vecPosition;

                return Transform;
            }

            const auto Rotation = QQuaternion::slerp( BoneRotation( angAngles ), BoneRotation( angNextAngles ), float( dblFraction ) ).toRotationMatrix();

            return { { Rotation( 0, 0 ), Rotation( 1, 0 ), Rotation( 2, 0 ) },
                     { Rotation( 0, 1 ), Rotation( 1, 1 ), Rotation( 2, 1 ) },
                     { Rotation( 0, 2 ), Rotation( 1, 2 ), Rotation( 2, 2 ) },
                     vecPosition };
        }
    }

    std::array<PosedStudioVertex_t, 3> PoseStudioTriangle( std::span<const StudioVertex_t, 3> TriangleValue,
                                                           const std::vector<BrushTransform_t> &Pose, const StudioTexture_t *pTexture )
    {
        std::array<PosedStudioVertex_t, 3> ResultValue;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < ResultValue.size(); ++iLoopIndex )
        {
            const auto &V = TriangleValue[iLoopIndex];
            ResultValue[iLoopIndex].vecPosition = Pose[V.iBone].Apply( { V.vecPosition.x(), V.vecPosition.y(), V.vecPosition.z() } );
            ResultValue[iLoopIndex].Texel = V.Texel;
        }

        const auto vecFaceNormal = Cross( ResultValue[1].vecPosition - ResultValue[0].vecPosition, ResultValue[2].vecPosition - ResultValue[0].vecPosition );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < ResultValue.size(); ++iLoopIndex )
        {
            const auto &V = TriangleValue[iLoopIndex];
            auto vecNormal = vecFaceNormal;

            if ( !V.vecNormal.isNull() && !( pTexture && pTexture->bFlatShade ) )
            {
                const auto &Bone = Pose[V.iNormalBone];
                vecNormal = Bone.vecXAxis * V.vecNormal.x() + Bone.vecYAxis * V.vecNormal.y() + Bone.vecZAxis * V.vecNormal.z();
            }

            ResultValue[iLoopIndex].dblLight = pTexture && pTexture->bFullbright ? 1.0 : std::clamp( 0.75 + Dot( vecNormal, { -0.16, -0.21, 0.26 } ) / std::max( 1e-12, std::sqrt( Dot( vecNormal, vecNormal ) ) ), 0.38, 1.0 );
        }

        return ResultValue;
    }

    std::shared_ptr<const StudioPreview_t> ReadStudioPreviewFile( const QString &strAbsoluteFile, const StudioCompanionFinder &fnFindCompanion )
    {
        const QFileInfo Model( strAbsoluteFile );

        if ( !Model.isFile() )
            return {};

        const auto fnRead = []( const QString &strPath )
        {
            QFile Input( strPath );

            if ( !Input.open( QIODevice::ReadOnly ) || Input.size() > MAX_STUDIO_FILE_BYTES )
                return QByteArray{};

            return Input.read( MAX_STUDIO_FILE_BYTES );
        };

        const auto BytesValue = fnRead( strAbsoluteFile );

        if ( BytesValue.size() < 244 || !BytesValue.startsWith( "IDST" ) )
            return {};

        const auto fnCompanion = [&]( QString strName )
        {
            strName = QDir::cleanPath( strName.replace( '\\', '/' ) );

            if ( !strName.endsWith( ".mdl", Qt::CaseInsensitive ) || !QDir::isRelativePath( strName ) || strName.contains( ':' ) || strName.startsWith( "../" ) )
                return QByteArray{};

            if ( fnFindCompanion )
            {
                const auto strPath = fnFindCompanion( strName );

                return strPath.isEmpty() ? QByteArray{} : fnRead( strPath );
            }

            auto Directory = Model.dir();

            if ( strName.startsWith( "models/", Qt::CaseInsensitive ) )
            {
                auto Ancestor = Directory;

                while ( Ancestor.dirName().compare( "models", Qt::CaseInsensitive ) != 0 )
                {
                    if ( !Ancestor.cdUp() )
                        break;
                }

                if ( Ancestor.dirName().compare( "models", Qt::CaseInsensitive ) == 0 )
                    Directory = Ancestor;

                strName.remove( 0, 7 );
            }

            const auto strDirect = Directory.filePath( strName );

            if ( QFileInfo( strDirect ).isFile() )
                return fnRead( strDirect );

            const auto strLeaf = QFileInfo( strName ).fileName();
            Directory.setPath( QFileInfo( strDirect ).absolutePath() );

            for ( const auto &strSibling : Directory.entryList( { strLeaf }, QDir::Files ) )
                if ( strSibling.compare( strLeaf, Qt::CaseInsensitive ) == 0 )
                    return fnRead( Directory.filePath( strSibling ) );

            return QByteArray{};
        };

        QByteArray Textures;

        if ( qFromLittleEndian<qint32>( BytesValue.constData() + 180 ) == 0 )
            Textures = fnCompanion( Model.completeBaseName() + QStringLiteral( "T.mdl" ) );

        return ReadStudioPreview( BytesValue, Textures, [&]( int iGroup )
                                  {
                                      const auto iTable = qFromLittleEndian<qint32>( BytesValue.constData() + 176 );
                                      const auto iEntry = qint64( iTable ) + 104 * iGroup + 32;

                                      if ( iTable >= 0 && iEntry <= BytesValue.size() - 64 )
                                      {
                                          const auto *pszStart = BytesValue.constData() + iEntry;
                                          const auto *pszEnd = std::find( pszStart, pszStart + 64, '\0' );

                                          if ( auto Declared = fnCompanion( QString::fromLatin1( pszStart, pszEnd - pszStart ) ); !Declared.isEmpty() )
                                              return Declared;
                                      }

                                      return fnCompanion( Model.completeBaseName() + QStringLiteral( "%1.mdl" ).arg( iGroup, 2, 10, QLatin1Char( '0' ) ) );
                                  } );
    }

    int StudioPreview_t::SequenceIndex( QStringView strName, int iFallback ) const
    {
        const auto Found = std::ranges::find_if( Sequences, [&]( const StudioSequence_t &Seq )
                                                 {
                                                     return strName.compare( Seq.strLabel, Qt::CaseInsensitive ) == 0;
                                                 } );

        return Found == Sequences.end() ? iFallback : int( Found - Sequences.begin() );
    }

    double PointStudioView_t::SequenceFrame( double dblSeconds ) const
    {
        if ( !pPreview || std::size_t( iSequence ) >= pPreview->Sequences.size() )
            return 0;

        const auto &Seq = pPreview->Sequences[iSequence];

        if ( !Seq.bAvailable || Seq.nFrames <= 1 )
            return 0;

        const double dblLast = Seq.nFrames - 1;
        const double dblFrame = std::clamp( dblInitialFrame, 0.0, 255.0 ) * dblLast / 256.0 + dblSeconds * dblFrameRate * Seq.dblFPS;

        if ( !std::isfinite( dblFrame ) )
            return 0;

        if ( !Seq.bLoop )
            return std::clamp( dblFrame, 0.0, dblLast - 0.001 );

        const double dblWrapped = std::fmod( dblFrame, dblLast );

        return dblWrapped < 0 ? dblWrapped + dblLast : dblWrapped;
    }

    bool PointStudioView_t::AnimatesAfter( double dblSeconds ) const
    {
        if ( !pPreview || std::size_t( iSequence ) >= pPreview->Sequences.size() || !dblFrameRate || dblOpacity <= 0 )
            return false;

        const auto &Seq = pPreview->Sequences[iSequence];

        if ( !Seq.bAvailable || !Seq.dblFPS || Seq.nFrames <= 1 || Seq.Channels.empty() )
            return false;

        return Seq.bLoop || ( dblFrameRate > 0 ? SequenceFrame( dblSeconds ) < Seq.nFrames - 1.001 : SequenceFrame( dblSeconds ) > 0 );
    }

    std::vector<BrushTransform_t> PointStudioView_t::Pose( double dblSeconds ) const
    {
        if ( !pPreview )
            return {};

        struct BonePose_t
        {
            Vec3 vecPosition;
            Vec3 angAngles;
            Vec3 angNextAngles;
        };

        std::vector<BonePose_t> Local;
        Local.reserve( pPreview->Bones.size() );

        for ( const auto &Bone : pPreview->Bones )
            Local.push_back( { Bone.vecPosition, Bone.angAngles, Bone.angAngles } );

        const auto dblFrame = SequenceFrame( dblSeconds );
        const int iCurrent = int( dblFrame );
        const double dblFraction = dblFrame - iCurrent;

        if ( std::size_t( iSequence ) < pPreview->Sequences.size() )
        {
            const auto &Seq = pPreview->Sequences[iSequence];
            const int iNext = std::min( iCurrent + 1, Seq.nFrames - 1 );
            constexpr std::array COMPONENTS{ &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ };

            for ( const auto &Channel : Seq.Channels )
            {
                const auto pComponent = COMPONENTS[Channel.iAxis % 3];
                const auto &Bone = pPreview->Bones[Channel.iBone];
                auto &Target = Local[Channel.iBone];

                if ( Channel.iAxis < 3 )
                {
                    Target.vecPosition.*pComponent += Bone.vecPositionScale.*pComponent *
                                                      std::lerp( double( Channel.Samples[iCurrent] ), double( Channel.Samples[iNext] ), dblFraction );
                }
                else
                {
                    Target.angAngles.*pComponent += Bone.angAngleScale.*pComponent * Channel.Samples[iCurrent];
                    Target.angNextAngles.*pComponent += Bone.angAngleScale.*pComponent * Channel.Samples[iNext];
                }
            }

            if ( Seq.bAvailable && std::size_t( Seq.iMotionBone ) < Local.size() )
                for ( int iLoopIndex = 0; iLoopIndex < 3; ++iLoopIndex )
                    if ( Seq.iMotionFlags & ( 1 << iLoopIndex ) )
                        Local[Seq.iMotionBone].vecPosition.*COMPONENTS[iLoopIndex] = 0;
        }

        auto PlacementValue = BrushTransform_t::Scaling( { dblScale, dblScale, dblScale } ).Then( Rotation );
        std::vector<BrushTransform_t> ResultValue;
        ResultValue.reserve( Local.size() );

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Local.size(); ++iLoopIndex )
        {
            const auto &P = Local[iLoopIndex];
            const int iParent = pPreview->Bones[iLoopIndex].iParent;
            ResultValue.push_back( LocalTransform( P.vecPosition, P.angAngles, P.angNextAngles, dblFraction ).Then( iParent < 0 ? PlacementValue : ResultValue[iParent] ) );
        }

        return ResultValue;
    }

    std::optional<Bounds_t> PointStudioView_t::AnimationBounds( Vec3 vecOrigin ) const
    {
        if ( !pPreview || !IsFinite( vecOrigin ) || !std::isfinite( dblScale ) || dblScale <= 0 )
            return {};

        std::optional<Bounds_t> Local;

        if ( std::size_t( iSequence ) < pPreview->Sequences.size() && pPreview->Sequences[iSequence].bAvailable )
            Local = pPreview->Sequences[iSequence].Bounds;
        else
            Local = pPreview->Bounds;

        if ( !Local || Local->vecMins.dblX >= Local->vecMaxs.dblX || Local->vecMins.dblY >= Local->vecMaxs.dblY || Local->vecMins.dblZ >= Local->vecMaxs.dblZ )
            return {};

        std::optional<Bounds_t> ResultValue;

        for ( const double dblX : { Local->vecMins.dblX, Local->vecMaxs.dblX } )
            for ( const double dblY : { Local->vecMins.dblY, Local->vecMaxs.dblY } )
                for ( const double dblZ : { Local->vecMins.dblZ, Local->vecMaxs.dblZ } )
                {
                    const auto vecPoint = Rotation.Apply( Vec3{ dblX, dblY, dblZ } * dblScale ) + vecOrigin;

                    if ( !IsFinite( vecPoint ) )
                        return {};

                    if ( ResultValue )
                        Extend( *ResultValue, vecPoint );
                    else
                        ResultValue = Bounds_t{ vecPoint, vecPoint };
                }

        return ResultValue;
    }

    Bounds_t PointStudioView_t::PosedBounds( const std::vector<BrushTransform_t> &Pose, Vec3 vecOrigin ) const
    {
        if ( !pPreview || Pose.size() != pPreview->Bones.size() )
            return { vecOrigin, vecOrigin };

        std::optional<Bounds_t> ResultValue;

        for ( std::size_t iLoopIndex = 0; iLoopIndex < Pose.size(); ++iLoopIndex )
        {
            const auto &Local = pPreview->Bones[iLoopIndex].VertexBounds;

            if ( !Local )
                continue;

            for ( const auto dblX : { Local->vecMins.dblX, Local->vecMaxs.dblX } )
                for ( const auto dblY : { Local->vecMins.dblY, Local->vecMaxs.dblY } )
                    for ( const auto dblZ : { Local->vecMins.dblZ, Local->vecMaxs.dblZ } )
                    {
                        const auto vecP = Pose[iLoopIndex].Apply( { dblX, dblY, dblZ } ) + vecOrigin;

                        if ( !ResultValue )
                            ResultValue = Bounds_t{ vecP, vecP };
                        else
                            Extend( *ResultValue, vecP );
                    }
        }

        return ResultValue.value_or( Bounds_t{ vecOrigin, vecOrigin } );
    }

    std::shared_ptr<const StudioPreview_t> ReadStudioPreview( QByteArrayView Model, QByteArrayView Companion,
                                                              const StudioGroupLoader &fnLoadGroup )
    {
        try
        {
            const CStudioFile File( Model );
            auto pPreview = std::make_shared<StudioPreview_t>();
            pPreview->Bones = ReadBones( File );

            if ( File.Integer( 180 ) != 0 )
                ReadTextures( File, *pPreview );
            else if ( !Companion.isEmpty() )
                ReadTextures( CStudioFile( Companion ), *pPreview );

            int iTriangleBudget = MAX_TRIANGLES;
            int iMeshBudget = 4096;
            int iVertexBudget = 262144;
            int iNormalBudget = 262144;
            const int iParts = File.Integer( 204 );
            const int iStart = File.Table( File.Integer( 208 ), iParts, 76, 64 );

            for ( int iLoopIndex = 0; iLoopIndex < iParts; ++iLoopIndex )
            {
                const int iPart = iStart + iLoopIndex * 76;
                const int nCount = File.Integer( iPart + 64 );
                const int iModels = File.Table( File.Integer( iPart + 72 ), nCount, 112, 64 );
                const int iBase = File.Integer( iPart + 68 );
                Require( nCount > 0 && iBase > 0 );

                auto &Body = pPreview->BodyParts.emplace_back( StudioBodyPart_t{ iBase, {} } );

                for ( int iInnerIndex = 0; iInnerIndex < nCount; ++iInnerIndex )
                {
                    const int iModelOffset = iModels + iInnerIndex * 112;
                    const int nVertexCount = File.Integer( iModelOffset + 80 );
                    Require( nVertexCount >= 0 && nVertexCount <= iVertexBudget );

                    iVertexBudget -= nVertexCount;
                    const int nNormalCount = File.Integer( iModelOffset + 92 );
                    Require( nNormalCount >= 0 && nNormalCount <= iNormalBudget );

                    iNormalBudget -= nNormalCount;
                    const auto Vertices = ReadVectors( File, iModelOffset + 80, pPreview->Bones, false );
                    const auto Normals = ReadVectors( File, iModelOffset + 92, pPreview->Bones, true );
                    const int nMeshCount = File.Integer( iModelOffset + 72 );
                    Require( nMeshCount >= 0 && nMeshCount <= iMeshBudget );

                    iMeshBudget -= nMeshCount;
                    const int iMeshes = File.Table( File.Integer( iModelOffset + 76 ), nMeshCount, 20, 1024 );
                    auto &Group = Body.Models.emplace_back();

                    for ( int iThirdIndex = 0; iThirdIndex < nMeshCount; ++iThirdIndex )
                        Group.push_back( ReadMesh( File, iMeshes + iThirdIndex * 20, Vertices, Normals, iTriangleBudget ) );
                }
            }

            Require( iTriangleBudget < MAX_TRIANGLES );

            pPreview->nBytes += std::size_t( MAX_TRIANGLES - iTriangleBudget ) * ( 3 * sizeof( StudioVertex_t ) + sizeof( std::uint8_t ) );
            Require( pPreview->nBytes <= MAX_DECODED );

            PointStudioView_t Rest{ pPreview, {} };
            pPreview->Bounds = Rest.PosedBounds( Rest.Pose( 0 ), {} );
            ReadSequences( File, *pPreview, fnLoadGroup );

            return pPreview;
        }
        catch ( const InvalidStudio_t & )
        {
            return {};
        }
    }
}
