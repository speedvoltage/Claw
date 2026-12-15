#pragma once

#include <QBitArray>
#include <QListView>

namespace pble
{
    enum class AssetKind;
    struct GameProfile_t;
    struct PointStudioView_t;

    class AssetGallery final : public QListView
    {
        Q_OBJECT

    public:
        static constexpr int FILE_PATH_ROLE = Qt::UserRole + 1;
        static constexpr int FILENAME_ROLE = Qt::UserRole + 2;
        static constexpr int GAME_PATH_ROLE = Qt::UserRole + 3;

        AssetGallery( AssetKind KindValue, const GameProfile_t &Profile, QAbstractItemModel *pFiles, QWidget *pParent = nullptr );
        ~AssetGallery() override;

        static constexpr int DEFAULT_TILE_WIDTH = 178;
        static constexpr int MIN_TILE_WIDTH = 96;
        static constexpr int MAX_TILE_WIDTH = 320;

        void SetModelFrame( const QString &strFile, const PointStudioView_t &Model, double dblSeconds );
        void SetSpriteFrame( const QString &strFile, const QImage &Frame, QRect Canvas, bool bAdditive );
        void SetTileWidth( int iWidth );
        void SetVisibleFiles( QBitArray Visible );
        void SetSelectedFile( const QModelIndex &SourceValue );
        void ClearThumbnails();

    signals:
        void fileSelected( const QModelIndex &source );
        void fileActivated();

    protected:
        void mousePressEvent( QMouseEvent *pEvent ) override;
        void mouseMoveEvent( QMouseEvent *pEvent ) override;
        void mouseReleaseEvent( QMouseEvent *pEvent ) override;
        void wheelEvent( QWheelEvent *pEvent ) override;

    private:
        class CFiles;
        CFiles *m_pFiles;
        bool m_bModelTiles;
        bool m_bOrbiting{};
        QPersistentModelIndex m_PressedTile;
        QPoint m_PressPosition;
        QPoint m_LastPosition;
    };
}
