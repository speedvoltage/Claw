#pragma once

#include <QElapsedTimer>
#include <QImage>
#include <QMap>
#include <QRhiWidget>
#include <QTimer>

#include <memory>

class QLabel;

namespace claw
{
    class CDocument;
    struct EditResult;
    struct ViewState_t;

    class CBrushViewport final : public QRhiWidget
    {
    public:
        CBrushViewport( const CDocument &Document, const ViewState_t &State, QWidget *pParent = nullptr );
        ~CBrushViewport() override;

        void RequestFrame();
        void ApplyEdit( const EditResult &ResultValue );
        void SetMaterialImage( const QString &strName, const QImage &Image );

        quint64 RenderedFrames() const
        {
            return m_nRenderedFrames;
        }

        quint64 ScheduledFrames() const
        {
            return m_nScheduledFrames;
        }

        quint64 SubmittedDraws() const
        {
            return m_iSubmittedDraws;
        }

        qint64 LastFrameNanoseconds() const
        {
            return m_nLastFrameNanoseconds;
        }

        double SpriteSeconds() const
        {
            return m_dblSpriteSeconds;
        }

        QString GraphicsError() const
        {
            return m_strError;
        }

        const QString &LightingStatus() const
        {
            return m_strLightingStatus;
        }

        void RetryFailedLightingBake();

        const QString &LightingDiagnostic() const
        {
            return m_strLightingDiagnostic;
        }

    protected:
        void initialize( QRhiCommandBuffer *pCommands ) override;
        void render( QRhiCommandBuffer *pCommands ) override;
        void releaseResources() override;
        void hideEvent( QHideEvent *pEvent ) override;
        void resizeEvent( QResizeEvent *pEvent ) override;

    private:
        struct Resources_t;
        void Fail( const QString &strError );
        bool CanRender() const;
        void UpdateLighting();
        void QueueLightingFrame();

        const CDocument &m_Document;
        const ViewState_t &m_State;
        QMap<QString, QImage> m_Materials;
        std::unique_ptr<Resources_t> m_pResources;
        QTimer m_SpriteTimer;
        QTimer m_LightingFrameTimer;
        QElapsedTimer m_LastSubmission;
        bool m_bFrameRequested{};
        QString m_strError;
        QString m_strLightingStatus;
        QString m_strLightingDiagnostic;
        QLabel *m_pErrorLabel{};
        quint64 m_nRenderedFrames{};
        quint64 m_nScheduledFrames{};
        quint64 m_iSubmittedDraws{};
        quint64 m_iLastSubmittedRecording{};
        qint64 m_nLastFrameNanoseconds{};
        double m_dblSpriteSeconds{};
    };
}
