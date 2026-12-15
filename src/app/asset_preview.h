#pragma once

#include "studio_preview.h"

#include <QWidget>
#include <memory>

namespace pble
{
    struct MapEntity_t;
    struct GameProfile_t;
    struct PointEntityAsset_t;

    class CAssetPreview final : public QWidget
    {
        Q_OBJECT

    public:
        explicit CAssetPreview( QWidget *pParent = nullptr, Qt::Orientation Orientation = Qt::Vertical );
        ~CAssetPreview() override;
        void ShowModel( const QString &strPath, const MapEntity_t *pEntity = nullptr, const PointEntityAsset_t *pAsset = nullptr,
                        const GameProfile_t *pProfile = nullptr );
        void ShowSprite( const QString &strPath );
        void StopPlayback();
        void Clear( const QString &strMessage = {} );

    signals:
        void modelFrameChanged( const QString &strFile, const PointStudioView_t &Model, double dblSeconds );
        void spriteFrameChanged( const QString &strFile, const QImage &Frame, QRect Canvas, bool bAdditive );

    protected:
        bool eventFilter( QObject *pObject, QEvent *pEvent ) override;
        void showEvent( QShowEvent *pEvent ) override;
        void hideEvent( QHideEvent *pEvent ) override;

    private:
        struct Contents_t;
        std::unique_ptr<Contents_t> m_pView;
    };
}
