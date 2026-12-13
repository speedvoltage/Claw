#include "brush_clipboard.h"

#include <QDataStream>
#include <QIODevice>

#include <algorithm>
#include <cmath>
#include <map>

namespace pble
{
    namespace
    {
        constexpr quint32 SIGNATURE = 0x50574252;
        constexpr quint32 LEGACY_VERSION = 1;
        constexpr quint32 VERSION = 2;
        constexpr quint32 MAX_BRUSHES = 16384;
        constexpr qsizetype MAX_BYTES = 32 * 1024 * 1024;
        constexpr qsizetype HEADER_BYTES = 12;
        constexpr qsizetype LEGACY_FACE_BYTES = 14 * 8 + 4;
        constexpr qsizetype FACE_BYTES = LEGACY_FACE_BYTES + 8;
        constexpr qsizetype BRUSH_HEADER_BYTES = 8;

        void IncludeBounds( Bounds_t &Bounds, const Bounds_t &Other )
        {
            Bounds.vecMins = { std::min( Bounds.vecMins.dblX, Other.vecMins.dblX ), std::min( Bounds.vecMins.dblY, Other.vecMins.dblY ),
                               std::min( Bounds.vecMins.dblZ, Other.vecMins.dblZ ) };
            Bounds.vecMaxs = { std::max( Bounds.vecMaxs.dblX, Other.vecMaxs.dblX ), std::max( Bounds.vecMaxs.dblY, Other.vecMaxs.dblY ),
                               std::max( Bounds.vecMaxs.dblZ, Other.vecMaxs.dblZ ) };
        }

        QDataStream &operator<<( QDataStream &Stream, Vec3 vecV )
        {
            return Stream << vecV.dblX << vecV.dblY << vecV.dblZ;
        }

        QDataStream &operator>>( QDataStream &Stream, Vec3 &vecV )
        {
            return Stream >> vecV.dblX >> vecV.dblY >> vecV.dblZ;
        }
    }

    std::optional<QByteArray> EncodeBrushes( const CDocument &Document, const std::set<ObjectID_t> &SelectionValue )
    {
        if ( SelectionValue.empty() || SelectionValue.size() > MAX_BRUSHES )
            return {};

        QByteArray BytesValue;
        QDataStream Out( &BytesValue, QIODevice::WriteOnly );
        Out.setVersion( QDataStream::Qt_6_10 );
        Out << SIGNATURE << VERSION << quint32( SelectionValue.size() );
        std::map<ObjectID_t, quint32> Labels;

        for ( auto ID : SelectionValue )
        {
            const auto *pBrush = Document.FindBrush( ID );

            if ( !pBrush || BytesValue.size() + BRUSH_HEADER_BYTES > MAX_BYTES )
                return {};

            quint32 iLabel = 0;

            if ( const auto Group = Document.GroupOf( ID ) )
                iLabel = Labels.try_emplace( *Group, quint32( Labels.size() + 1 ) ).first->second;

            Out << iLabel << quint32( pBrush->Faces().size() );

            for ( const auto &Face : pBrush->Faces() )
            {
                const auto &T = Face.Texture;
                const auto iAvailable = MAX_BYTES - BytesValue.size() - FACE_BYTES;

                if ( iAvailable < 0 || T.strName.size() > std::size_t( iAvailable ) )
                    return {};

                Out << Face.Plane.vecNormal << Face.Plane.dblDistance << T.vecUAxis << T.vecVAxis
                    << T.vecOffset.dblX << T.vecOffset.dblY << T.vecScale.dblX << T.vecScale.dblY << T.dblRotation << quint32( T.strName.size() );

                if ( Out.writeRawData( T.strName.data(), qsizetype( T.strName.size() ) ) != qsizetype( T.strName.size() ) )
                    return {};
            }
        }

        if ( Out.status() != QDataStream::Ok )
            return {};

        return BytesValue;
    }

    std::optional<ClipboardSelection_t> DecodeBrushes( const QByteArray &BytesValue )
    {
        if ( BytesValue.size() > MAX_BYTES || BytesValue.size() < HEADER_BYTES )
            return {};

        QDataStream In( BytesValue );
        In.setVersion( QDataStream::Qt_6_10 );
        quint32 iMagic{};
        quint32 iFormat{};
        quint32 nCount{};
        In >> iMagic >> iFormat >> nCount;

        if ( iMagic != SIGNATURE || ( iFormat != VERSION && iFormat != LEGACY_VERSION ) || nCount == 0 || nCount > MAX_BRUSHES )
            return {};

        const bool bHasRotation = iFormat == VERSION;
        const qsizetype nFixedFaceBytes = bHasRotation ? FACE_BYTES : LEGACY_FACE_BYTES;
        const qsizetype nMinBrushBytes = BRUSH_HEADER_BYTES + 4 * nFixedFaceBytes;

        if ( nCount > In.device()->bytesAvailable() / nMinBrushBytes )
            return {};

        ClipboardSelection_t ResultValue{};
        ResultValue.nEncodedSize = BytesValue.size();
        ResultValue.Brushes.reserve( nCount );

        for ( quint32 iLoopIndex = 0; iLoopIndex < nCount; ++iLoopIndex )
        {
            quint32 iGroup{};
            quint32 nFaceCount{};
            In >> iGroup >> nFaceCount;
            const qsizetype iFollowingBrushes = qsizetype( nCount - iLoopIndex - 1 ) * nMinBrushBytes;
            qsizetype nRemainingFixedBytes = iFollowingBrushes + qsizetype( nFaceCount ) * nFixedFaceBytes;

            if ( In.status() != QDataStream::Ok || iGroup > nCount || nFaceCount < 4 || nFaceCount > CBrush::MAX_FACES || nRemainingFixedBytes > In.device()->bytesAvailable() )
                return {};

            std::vector<FacePlane_t> Definitions( nFaceCount );

            for ( auto &Face : Definitions )
            {
                auto &T = Face.Texture;
                quint32 nNameLength{};
                In >> Face.Plane.vecNormal >> Face.Plane.dblDistance >> T.vecUAxis >> T.vecVAxis >> T.vecOffset.dblX >> T.vecOffset.dblY >> T.vecScale.dblX >> T.vecScale.dblY;

                if ( bHasRotation )
                    In >> T.dblRotation;

                In >> nNameLength;
                nRemainingFixedBytes -= nFixedFaceBytes;
                const auto iAvailable = In.device()->bytesAvailable() - nRemainingFixedBytes;

                if ( In.status() != QDataStream::Ok || !std::isfinite( T.dblRotation ) || nNameLength > iAvailable )
                    return {};

                T.strName.resize( nNameLength );

                if ( In.readRawData( T.strName.data(), nNameLength ) != nNameLength )
                    return {};
            }

            auto Brush = CBrush::FromPlanes( Definitions );

            if ( !Brush )
                return {};

            if ( iLoopIndex == 0 )
                ResultValue.Bounds = Brush->Bounds();
            else
                IncludeBounds( ResultValue.Bounds, Brush->Bounds() );

            ResultValue.Brushes.push_back( { std::move( *Brush ), iGroup } );
        }

        if ( !In.atEnd() || In.status() != QDataStream::Ok )
            return {};

        return ResultValue;
    }

    std::optional<EditResult> PasteBrushesAtCenter( CDocument &Document, const ClipboardSelection_t &SourceValue,
                                                    Vec3 vecViewCenter, bool bTextureLock )
    {
        const auto vecOffset = vecViewCenter - ( SourceValue.Bounds.vecMins + SourceValue.Bounds.vecMaxs ) * 0.5;
        const auto Transform = BrushTransform_t::Translation( vecOffset );
        auto Edit = Document.BeginEdit();

        for ( const auto &Member : SourceValue.Brushes )
        {
            auto Moved = Member.Brush.Transformed( Transform, bTextureLock );

            if ( !Moved )
                return {};

            const auto Group = Member.iGroup ? std::optional<std::size_t>{ Member.iGroup } : std::nullopt;
            Edit.Add( std::move( *Moved ), Group );
        }

        return Document.Commit( Edit );
    }

    std::optional<EditResult> PasteSpecialBrushes( CDocument &Document, const ClipboardSelection_t &SourceValue,
                                                   const PasteSettings_t &Settings, Vec3 vecViewCenter )
    {
        if ( Settings.iCopies <= 0 || SourceValue.Brushes.empty() || !IsFinite( vecViewCenter ) || !IsFinite( Settings.vecOffset ) || !IsFinite( Settings.angRotation ) || SourceValue.Brushes.size() > MAX_BRUSHES / std::size_t( Settings.iCopies ) || SourceValue.nEncodedSize > MAX_BYTES / Settings.iCopies )
            return {};

        MapFile_t Map;
        std::map<std::uint32_t, std::size_t> Groups;
        std::size_t nNumber{};

        for ( const auto &Entry : SourceValue.Brushes )
        {
            MapObject_t Object{ MapSolid_t{ Entry.Brush, MapObjectHeader_t::ForNewBrush( ++nNumber ), {} } };

            if ( Entry.iGroup )
            {
                const auto [Group, bInserted] = Groups.try_emplace( Entry.iGroup, Map.Objects.size() );

                if ( bInserted )
                    Map.Objects.emplace_back( MapGroup_t{ MapObjectHeader_t::ForNewGroup( Entry.iGroup ), {} } );

                std::get<MapGroup_t>( Map.Objects[Group->second].Data ).Objects.push_back( std::move( Object ) );
            }
            else
            {
                Map.Objects.push_back( std::move( Object ) );
            }
        }

        return PastePrefabCopies( Document, std::move( Map ), Settings, vecViewCenter, {}, true );
    }
}
