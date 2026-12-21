#include "map_views.h"
#include "../render/brush_viewport.h"
#include "core/number_token.h"

#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

namespace claw
{
    namespace
    {
        using Fields = std::array<QLineEdit *, 3>;

        void SetVector( Fields Row, Vec3 vecValue )
        {
            Row[0]->setText( QString::number( vecValue.dblX, 'g', 16 ) );
            Row[1]->setText( QString::number( vecValue.dblY, 'g', 16 ) );
            Row[2]->setText( QString::number( vecValue.dblZ, 'g', 16 ) );
        }

        Fields AddVector( QFormLayout &Form, const QString &strLabel, Vec3 vecValue )
        {
            Fields Row;
            auto pLayout = new QHBoxLayout;

            for ( auto &pField : Row )
            {
                pField = new QLineEdit;
                pField->setMinimumWidth( 54 );
                pLayout->addWidget( pField );
            }

            SetVector( Row, vecValue );
            Form.addRow( strLabel, pLayout );

            return Row;
        }

        std::optional<Vec3> ReadVector( Fields Row )
        {
            Vec3 vecResult;
            int i = 0;

            for ( auto pAxis : { &Vec3::dblX, &Vec3::dblY, &Vec3::dblZ } )
            {
                const auto Value = ParseFiniteNumber<double>( Row[i++]->text().trimmed().toStdString() );

                if ( !Value )
                    return {};

                vecResult.*pAxis = *Value;
            }

            return vecResult;
        }

        void Dimensions( QDialog &Dialog, BrushEditing &Editing )
        {
            const auto &Draft = Editing.Overlay();
            auto Bounds = *Draft.GridBounds;
            const double dblDepth = Bounds.vecMins.dblZ + Bounds.vecMaxs.dblZ;
            Bounds.vecMins.dblZ = 0;
            auto vecSize = Bounds.vecMaxs - Bounds.vecMins;
            vecSize.dblZ = dblDepth;

            auto pForm = new QFormLayout( &Dialog );
            const auto Origin = AddVector( *pForm, "Base X / Y / Z", Draft.DraftFrame->Apply( Bounds.vecMins ) );
            const auto Dimensions = AddVector( *pForm, "Width / length / depth", vecSize );
            auto pMessage = new QLabel;
            pMessage->setWordWrap( true );
            pForm->addRow( pMessage );
            auto pResume = new QPushButton( "Resume mouse" );
            auto pCreate = new QPushButton( "Create" );
            pResume->setAutoDefault( false );
            pCreate->setDefault( true );
            pForm->addRow( pResume, pCreate );

            const auto fnUpdate = [=, &Editing]
            {
                auto Base = ReadVector( Origin );
                auto Size = ReadVector( Dimensions );

                const bool bValid = Base && Size && Editing.SetDimensions( *Base, *Size );
                pCreate->setEnabled( bValid );
                pResume->setEnabled( bValid );
                pMessage->setText( bValid ? "Signed depth follows the plane normal." : "Enter a valid base, positive spans and nonzero depth." );
            };

            for ( auto Row : { Origin, Dimensions } )
                for ( auto pField : Row )
                    QObject::connect( pField, &QLineEdit::textEdited, &Dialog, fnUpdate );

            QObject::connect( pCreate, &QPushButton::clicked, &Dialog, [&Editing]
                              {
                                  Editing.ConfirmDimensions();
                              } );
            QObject::connect( pResume, &QPushButton::clicked, &Dialog, &QDialog::accept );
            QObject::connect( &Dialog, &QDialog::rejected, &Editing, &BrushEditing::Cancel );
            QObject::connect( &Editing, &BrushEditing::changed, &Dialog, [&Dialog, &Editing]
                              {
                                  if ( !Editing.DrawingCameraBlock() )
                                      Dialog.accept();
                              } );

            pCreate->setEnabled( dblDepth != 0 );
            Dimensions[0]->setFocus();
            Dimensions[0]->selectAll();
        }
    }

    void MapViews::OpenBlockDimensions()
    {
        if ( !ActiveState().Preferences.bWorldBuilding || !m_Editing.DrawingCameraBlock() || m_Editing.PointerDown() || !m_Editing.Overlay().GridBounds )
            return;

        const auto strName = "ConstructionDimensions";

        if ( auto pExisting = findChild<QDialog *>( strName ); pExisting && pExisting->isVisible() )
        {
            pExisting->raise();
            pExisting->activateWindow();

            return;
        }

        auto pDialog = new QDialog( this, Qt::Tool );
        pDialog->setObjectName( strName );
        pDialog->setWindowTitle( tr( "Brush dimensions" ) );
        pDialog->setAttribute( Qt::WA_DeleteOnClose );

        m_bEditingDimensions = true;
        Dimensions( *pDialog, m_Editing );
        connect( pDialog, &QDialog::finished, this, [this]
                 {
                     m_bEditingDimensions = false;

                     if ( m_iGesturePane >= 0 )
                     {
                         auto &Pane = m_Panes[m_iGesturePane];
                         Pane.pViewport->setFocus();

                         if ( Pane.Cursor )
                             m_Editing.ReanchorBlockHeight( Pane.State, Pane.pViewport->size(), *Pane.Cursor );
                     }
                 } );

        pDialog->resize( 348, 1 );
        pDialog->show();
    }
}
