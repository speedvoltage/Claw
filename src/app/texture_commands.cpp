#include "main_window.h"

#include "map_views.h"
#include "map_window.h"
#include "texture_library.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QRadioButton>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QPixmap>
#include <QSignalBlocker>
#include <QStatusBar>

#include <algorithm>

namespace pble
{
    namespace
    {
        QString TextureMountKey( const QString &strPath )
        {
            const auto Digest = QCryptographicHash::hash( strPath.toUtf8(), QCryptographicHash::Sha256 ).toHex();

            return "Files/textureMounts/" + QString::fromLatin1( Digest );
        }

        QString InitialTexture( const OpenMap_t &Map )
        {
            const auto &Textures = Map.TextureCatalog.Textures();

            if ( Textures.isEmpty() )
                return {};

            for ( const auto &[ID, Brush] : Map.Document.Brushes() )
            {
                for ( const auto &Face : Brush.Faces() )
                {
                    if ( const auto *pTexture = Map.TextureCatalog.Find( QString::fromStdString( Face.Texture.strName ) ) )
                        return pTexture->strName;
                }
            }

            static const QStringList Tools{ "aaatrigger", "bevel", "bevelbrush", "clip", "hint", "null", "origin", "skip", "sky", "trigger" };

            for ( auto It = Textures.cbegin(); It != Textures.cend(); ++It )
                if ( It.key().front().isLetterOrNumber() && !Tools.contains( It.key() ) )
                    return It->strName;

            return Textures.first().strName;
        }

        QStringList UsedMaterials( const CDocument &Document )
        {
            QStringList Used;

            for ( const auto &[ID, Brush] : Document.Brushes() )
                for ( const auto &Face : Brush.Faces() )
                    if ( !Face.Texture.strName.empty() )
                        Used.push_back( QString::fromStdString( Face.Texture.strName ) );

            return Used;
        }

        QLineEdit *TextureField( QGroupBox &Group, const QString &strID, OpenMap_t &Map, QSettings &Settings )
        {
            auto pLayout = new QGridLayout( &Group );
            auto pName = new QLineEdit;
            pName->setObjectName( strID );
            pName->setAccessibleName( Group.title() );
            pLayout->addWidget( pName, 0, 0 );

            auto pBrowse = new QPushButton( "..." );
            pBrowse->setObjectName( strID + "Browse" );
            pBrowse->setAccessibleName( QObject::tr( "Browse textures for %1" ).arg( Group.title() ) );
            pBrowse->setAutoDefault( false );
            pBrowse->setFixedWidth( pBrowse->sizeHint().height() + 4 );
            pLayout->addWidget( pBrowse, 0, 1 );

            auto pImage = new QLabel;
            pImage->setObjectName( strID + "Preview" );
            pImage->setAlignment( Qt::AlignCenter );
            const int iExtent = 7 * Group.fontMetrics().height();
            pImage->setMinimumSize( iExtent, iExtent );
            pLayout->addWidget( pImage, 1, 0, 1, 2 );

            QObject::connect( pName, &QLineEdit::textChanged, pImage, [pImage, iExtent, &Map]( const QString &strName )
                              {
                                  const auto *pTexture = Map.TextureCatalog.Find( strName );

                                  if ( !pTexture || pTexture->Image.isNull() )
                                  {
                                      pImage->clear();

                                      return;
                                  }

                                  const auto &Image = pTexture->Image;
                                  const auto Size = Image.size().boundedTo( QSize( iExtent, iExtent ) );
                                  pImage->setPixmap( QPixmap::fromImage( Image.scaled( Size, Qt::KeepAspectRatio, Qt::SmoothTransformation ) ) );
                              } );
            QObject::connect( pBrowse, &QPushButton::clicked, pName, [pName, &Settings, &Map]
                              {
                                  const auto Choice = BrowseTextures( *pName->window(), Settings, Map.TextureCatalog, pName->text(),
                                                                      UsedMaterials( Map.Document ), Map.RecentTextures, {}, true );

                                  if ( Choice )
                                      pName->setText( Choice->strMaterial );

                                  pName->setFocus();
                              } );

            return pName;
        }

        struct TextureReplacement_t
        {
            QString strFind;
            QString strReplace;
            bool bSelectedOnly;
            bool bHidden;
            bool bExact;
            bool bSubstitute;
            bool bMark;
            double dblFactor;
        };

        class CReplaceTexturesDialog final : public QDialog
        {
        public:
            CReplaceTexturesDialog( QWidget *pParent, OpenMap_t &Map, QSettings &Settings, const QString &strMatch,
                                    bool bVisibleSelection, bool bHiddenSelection )
                : QDialog( pParent )
            {
                setWindowTitle( tr( "Replace Textures" ) );
                auto pLayout = new QGridLayout( this );
                pLayout->setColumnStretch( 0, 1 );
                pLayout->setColumnStretch( 1, 1 );

                auto pFind = new QGroupBox( tr( "Find" ) );
                auto pReplace = new QGroupBox( tr( "Replace" ) );
                pLayout->addWidget( pFind, 0, 0 );
                pLayout->addWidget( pReplace, 0, 1 );
                m_pFind = TextureField( *pFind, "TextureMatch", Map, Settings );
                m_pReplacement = TextureField( *pReplace, "TextureReplacement", Map, Settings );

                auto pScope = new QGroupBox( tr( "Replace in" ) );
                pLayout->addWidget( pScope, 1, 0 );
                auto pScopeLayout = new QVBoxLayout( pScope );
                m_pMarked = new QRadioButton( tr( "Marked Objects" ) );
                m_pMarked->setObjectName( "TextureReplaceSelectedOnly" );
                auto pAll = new QRadioButton( tr( "Everything" ) );
                pAll->setObjectName( "TextureReplaceEverything" );
                pAll->setChecked( true );
                m_pHidden = new QCheckBox( tr( "Hidden objects too" ) );
                m_pHidden->setObjectName( "TextureReplaceHidden" );
                pScopeLayout->addWidget( m_pMarked );
                pScopeLayout->addWidget( pAll );
                pScopeLayout->addWidget( m_pHidden );

                auto pAction = new QGroupBox( tr( "Action" ) );
                pLayout->addWidget( pAction, 1, 1 );
                auto pActionLayout = new QVBoxLayout( pAction );
                m_pExact = new QRadioButton( tr( "Replace Exact Matches" ) );
                m_pExact->setObjectName( "TextureReplaceExact" );
                m_pExact->setChecked( true );
                auto pPartial = new QRadioButton( tr( "Replace Partial Matches" ) );
                pPartial->setObjectName( "TextureReplacePartial" );
                m_pSubstitute = new QRadioButton( tr( "Substitute Partial Matches" ) );
                m_pSubstitute->setObjectName( "TextureReplaceSubstitute" );
                pActionLayout->addWidget( m_pExact );
                pActionLayout->addWidget( pPartial );
                pActionLayout->addWidget( m_pSubstitute );

                m_pMark = new QCheckBox( tr( "Do not replace textures (mark found solids)" ) );
                m_pMark->setObjectName( "TextureReplaceMarkOnly" );
                pLayout->addWidget( m_pMark, 2, 0, 1, 2 );
                auto pScale = new QCheckBox( tr( "Modify texture scale by factor:" ) );
                pScale->setObjectName( "TextureReplaceScale" );
                pLayout->addWidget( pScale, 3, 0 );
                const auto strTip = tr( "Marking with scaling changes every matching face in the Face Tool, or only the first matching face of each marked solid in object mode." );
                m_pMark->setToolTip( strTip );
                pScale->setToolTip( strTip );
                m_pFactor = new QDoubleSpinBox;
                m_pFactor->setObjectName( "TextureReplaceFactor" );
                m_pFactor->setDecimals( 4 );
                m_pFactor->setRange( 0.0001, 10.0 );
                m_pFactor->setSingleStep( 0.5 );
                m_pFactor->setValue( 1 );
                m_pFactor->setEnabled( false );
                pLayout->addWidget( m_pFactor, 3, 1, Qt::AlignLeft );

                auto pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
                pLayout->addWidget( pButtons, 4, 0, 1, 2 );
                auto pOK = pButtons->button( QDialogButtonBox::Ok );
                pOK->setDefault( true );
                connect( pButtons, &QDialogButtonBox::accepted, this, &CReplaceTexturesDialog::accept );
                connect( pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject );
                connect( pScale, &QCheckBox::toggled, m_pFactor, &QWidget::setEnabled );
                connect( m_pMark, &QCheckBox::toggled, pReplace, &QWidget::setDisabled );

                const auto fnUpdate = [this, pOK, pAll, bVisibleSelection, bHiddenSelection]
                {
                    const bool bEligible = bVisibleSelection || ( bHiddenSelection && m_pHidden->isChecked() );
                    m_pMarked->setEnabled( bEligible );

                    if ( !bEligible )
                        pAll->setChecked( true );

                    pOK->setEnabled( Valid() );
                };

                connect( m_pFind, &QLineEdit::textChanged, this, fnUpdate );
                connect( m_pReplacement, &QLineEdit::textChanged, this, fnUpdate );
                connect( m_pHidden, &QCheckBox::toggled, this, fnUpdate );
                connect( m_pMark, &QCheckBox::toggled, this, fnUpdate );
                m_pFind->setText( strMatch );
                m_pFind->selectAll();
                m_pFind->setFocus();
                fnUpdate();
                ApplyDialogStyle( *this );
            }

            void accept() override
            {
                if ( Valid() )
                    QDialog::accept();
            }

            TextureReplacement_t Options() const
            {
                const double dblFactor = m_pFactor->isEnabled() ? m_pFactor->value() : 1;

                return { m_pFind->text(), m_pReplacement->text(), m_pMarked->isChecked(), m_pHidden->isChecked(),
                         m_pExact->isChecked(), m_pSubstitute->isChecked(), m_pMark->isChecked(), dblFactor < 0.001 ? 1 : dblFactor };
            }

        private:
            QLineEdit *m_pFind;
            QLineEdit *m_pReplacement;
            QRadioButton *m_pMarked;
            QRadioButton *m_pExact;
            QRadioButton *m_pSubstitute;
            QCheckBox *m_pHidden;
            QCheckBox *m_pMark;
            QDoubleSpinBox *m_pFactor;

            bool Valid() const
            {
                const QString strFind = m_pFind->text();
                const QString strReplace = m_pReplacement->text();

                return !strFind.trimmed().isEmpty() && ( m_pMark->isChecked() || ( !strReplace.trimmed().isEmpty() && strReplace != strFind ) );
            }
        };
    }

    void CMainWindow::InitializeTextureCommands( QMenu *pMenu, QMenu *pAdditional )
    {
        MapAction( pAdditional, "Texture Library...", {}, [this]( CMapWindow &Window )
                   {
                       const auto Target = Window.Map()->Tool == ViewTool::Face ? TextureBrowseTarget::Faces : TextureBrowseTarget::Solids;
                       BrowseMapTextures( Window, Target );
                   } );

        m_pReplaceTexturesAction = MapAction( pMenu, "Replace Textures...", {}, [this]( CMapWindow &Window )
                                              {
                                                  const auto pMap = Window.Map();
                                                  ReplaceTextures( Window, pMap->Tool == ViewTool::Face ? pMap->FaceMaterial() : pMap->strCurrentTexture );
                                              } );

        MapAction( pAdditional, "Face Properties", {}, [this]( CMapWindow &Window )
                   {
                       SetMapTool( Window, ViewTool::Face );
                   } );
    }

    void CMainWindow::RememberTexture( OpenMap_t &Map, const QString &strName )
    {
        const auto *pTexture = Map.TextureCatalog.Find( strName );
        const QString strMaterial = pTexture ? pTexture->strName : strName;

        if ( strMaterial.isEmpty() )
            return;

        Map.RecentTextures.removeAll( strMaterial );
        Map.RecentTextures.prepend( strMaterial );

        if ( Map.RecentTextures.size() > 12 )
            Map.RecentTextures.removeLast();

        const int iRow = m_pTextures->findText( strMaterial, Qt::MatchFixedString );

        if ( iRow != 0 && ( iRow > 0 || Map.strTextureGroup.isEmpty() ) && CurrentMapWindow() && CurrentMapWindow()->Map().get() == &Map )
        {
            const QSignalBlocker Quiet( m_pTextures );
            const auto strCurrent = m_pTextures->currentText();

            if ( iRow > 0 )
                m_pTextures->removeItem( iRow );

            m_pTextures->insertItem( 0, strMaterial );
            m_pTextures->setCurrentIndex( m_pTextures->findText( strCurrent, Qt::MatchFixedString ) );
            m_pTextures->setEditText( strCurrent );
        }
    }

    void CMainWindow::SetCurrentTexture( OpenMap_t &Map, const QString &strName, bool bExplicitChoice )
    {
        Map.strCurrentTexture = strName;

        if ( Map.FaceTextureOverride ||
             ( bExplicitChoice && ( Map.Tool == ViewTool::Face || Map.LiftedFace ||
                                    !Map.FaceSelection.Faces().empty() || !Map.Editing.GetSelection().empty() ) ) )
            Map.FaceTextureOverride = strName;

        Map.Editing.SetCurrentTexture( strName.toStdString() );
        const auto *pActive = CurrentMapWindow();

        if ( pActive && pActive->Map().get() == &Map )
        {
            if ( m_pTextures->currentText() != strName )
            {
                const QSignalBlocker Quiet( m_pTextures );
                m_pTextures->setEditText( strName );
            }

            UpdateTexturePreview( &Map );
            UpdateActions();
        }
    }

    void CMainWindow::UpdateTexturePreview( const OpenMap_t *pMap )
    {
        const auto *pTexture = pMap ? pMap->TextureCatalog.Find( pMap->strCurrentTexture ) : nullptr;
        m_pTexturePreview->setWordWrap( !pTexture );
        m_pTextureDimensions->setText( pTexture ? tr( "%1x%2" ).arg( pTexture->Image.width() ).arg( pTexture->Image.height() ) : QString{} );

        if ( pTexture )
        {
            const auto Scaled = pTexture->Image.scaled( m_pTexturePreview->contentsRect().size(), Qt::KeepAspectRatio );
            m_pTexturePreview->setPixmap( QPixmap::fromImage( Scaled ) );
            m_pTexturePreview->setToolTip( QString( "%1 × %2" ).arg( pTexture->Image.width() ).arg( pTexture->Image.height() ) );
        }
        else
        {
            if ( pMap )
                m_pTexturePreview->setText( pMap->TextureCatalog.Textures().isEmpty() ? tr( "Add a WAD in the Texture Library." )
                                                                                      : tr( "Choose a loaded texture to preview it." ) );
            else
                m_pTexturePreview->clear();

            m_pTexturePreview->setToolTip( {} );
        }

        UpdateFaceTexturePreview( pMap );
    }

    void CMainWindow::UpdateFaceTexturePreview( const OpenMap_t *pMap )
    {
        if ( !m_pFaceInspector )
            return;

        const auto strName = pMap ? pMap->FaceMaterial() : QString{};
        const auto *pTexture = pMap ? pMap->TextureCatalog.Find( strName ) : nullptr;
        m_pFaceInspector->SetCurrentTexture( strName, pTexture ? pTexture->Image : QImage{}, m_pTextureGroups->currentIndex() );
    }

    void CMainWindow::UpdateMaterialImages( OpenMap_t &Map, bool bCurrentWasLoaded )
    {
        if ( Map.strCurrentTexture.isEmpty() || ( bCurrentWasLoaded && !Map.TextureCatalog.Find( Map.strCurrentTexture ) ) )
            SetCurrentTexture( Map, InitialTexture( Map ) );

        for ( auto pWindow : Windows( &Map ) )
            pWindow->Views()->SetMaterialImages( Map.TextureCatalog.GetImages() );

        if ( !Map.DecalOrigins.empty() )
            UpdatePointEntities( Map );

        if ( ActiveDocument() == &Map.Document )
            UpdatePanels();
    }

    QStringList CMainWindow::LoadReferencedWads( OpenMap_t &Map, const std::optional<QString> &SourceOverride, QStringList *pMissing )
    {
        const auto strKey = TextureMountKey( Map.strFilePath );
        QStringList Problems;

        if ( !SourceOverride && m_Settings.contains( strKey ) )
            Map.TextureMounts = m_Settings.value( strKey ).toStringList();

        if ( Map.TextureMounts )
        {
            for ( const auto &strPath : *Map.TextureMounts )
            {
                const auto strError = Map.TextureCatalog.AddWAD( strPath );

                if ( !strError.isEmpty() )
                    Problems.push_back( QString( "%1 - %2" ).arg( QFileInfo( strPath ).fileName(), strError ) );
            }

            return Problems;
        }

        const auto &Properties = Map.Document.Metadata().WorldProperties;
        const auto Entry = std::find_if( Properties.rbegin(), Properties.rend(), []( const auto &Property )
                                         {
                                             return QString::fromStdString( Property.first ).compare( "wad", Qt::CaseInsensitive ) == 0;
                                         } );

        if ( Entry == Properties.rend() )
            return {};

        const auto Root = QFileInfo( SourceOverride.value_or( Map.strFilePath ) ).dir();
        const auto References = QString::fromStdString( Entry->second ).split( ';', Qt::SkipEmptyParts );

        for ( auto strReference : References )
        {
            strReference = QDir::cleanPath( strReference.trimmed().replace( '\\', '/' ) );
            const QFileInfo Info( strReference );

            if ( Info.suffix().compare( "wad", Qt::CaseInsensitive ) != 0 )
                continue;

            const bool bRelative = QDir::isRelativePath( strReference ) && !strReference.startsWith( "../" ) && !strReference.contains( ':' );
            const auto strBesideMap = Root.filePath( Info.fileName() );
            const auto strSubdirectory = bRelative ? Root.filePath( strReference ) : QString();
            const auto &strLocalPath = QFileInfo( strSubdirectory ).isFile() ? strSubdirectory : strBesideMap;

            if ( pMissing && !QFileInfo::exists( strLocalPath ) )
            {
                pMissing->append( Info.fileName() );
                continue;
            }

            const auto strError = Map.TextureCatalog.AddWAD( strLocalPath );

            if ( !strError.isEmpty() )
                Problems.push_back( QString( "%1 - %2" ).arg( Info.fileName(), strError ) );
        }

        return Problems;
    }

    void CMainWindow::RememberTextureMounts( const QString &strPath, const OpenMap_t &Map )
    {
        if ( strPath.isEmpty() )
            return;

        const auto strKey = TextureMountKey( strPath );

        if ( Map.TextureMounts )
        {
            m_Settings.setValue( strKey, *Map.TextureMounts );
        }
        else if ( const auto &Paths = Map.TextureCatalog.LocalArchivePaths(); !Paths.isEmpty() )
        {
            m_Settings.setValue( strKey, Paths );
        }
        else
        {
            m_Settings.remove( strKey );
        }
    }

    void CMainWindow::BrowseMapTextures( CMapWindow &Window, TextureBrowseTarget Target )
    {
        const auto pMap = Window.Map();
        const auto Used = UsedMaterials( pMap->Document );
        const auto MountedBefore = pMap->TextureCatalog.LocalArchivePaths();
        const bool bCurrentWasLoaded = pMap->TextureCatalog.Find( pMap->strCurrentTexture ) != nullptr;
        const auto strCurrent = Target == TextureBrowseTarget::Faces ? pMap->FaceMaterial() : pMap->strCurrentTexture;
        auto pParent = Target == TextureBrowseTarget::Faces && m_pFaceSheet->isVisible() ? static_cast<QWidget *>( m_pFaceSheet ) : this;
        const auto Choice = BrowseTextures( *pParent, m_Settings, pMap->TextureCatalog, strCurrent, Used, pMap->RecentTextures, pMap->strTextureGroup );

        if ( Choice )
            pMap->strTextureGroup = Choice->strGroup;

        if ( const auto &MountedAfter = pMap->TextureCatalog.LocalArchivePaths(); MountedAfter != MountedBefore )
        {
            pMap->TextureMounts = MountedAfter;
            pMap->LastAutosave.reset();
            RememberTextureMounts( pMap->strFilePath, *pMap );

            if ( const auto *pProfile = m_GameProfiles.Find( pMap->strProfileID ) )
                UpdateMapLighting( *pMap, *pProfile );
        }

        UpdateMaterialImages( *pMap, bCurrentWasLoaded );

        if ( !Choice )
            return;

        if ( Choice->ActionValue == TextureLibraryAction::Replace )
        {
            ReplaceTextures( Window, Choice->strMaterial );

            return;
        }

        RememberTexture( *pMap, Choice->strMaterial );
        SetCurrentTexture( *pMap, Choice->strMaterial, true );

        if ( Choice->ActionValue != TextureLibraryAction::Mark )
            return;

        const auto fnMatches = [&]( const BrushFace_t &Face )
        {
            return QString::fromStdString( Face.Texture.strName ).compare( Choice->strMaterial, Qt::CaseInsensitive ) == 0;
        };

        if ( Target == TextureBrowseTarget::Faces )
        {
            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
            {
                if ( pMap->Hidden.contains( ID ) )
                    continue;

                for ( std::size_t iLoopIndex = 0; iLoopIndex < Brush.Faces().size(); ++iLoopIndex )
                    if ( fnMatches( Brush.Faces()[iLoopIndex] ) )
                        pMap->FaceSelection.Select( { ID, iLoopIndex } );
            }

            pMap->bNeedsFaceSeed = false;
            UpdateFaceViews( *pMap );
        }
        else
        {
            auto SelectionValue = pMap->Editing.GetSelection();

            for ( const auto &[ID, Brush] : pMap->Document.Brushes() )
                if ( !pMap->Hidden.contains( ID ) && std::ranges::any_of( Brush.Faces(), fnMatches ) )
                    SelectionValue.insert( ID );

            SetMapSelection( *pMap, std::move( SelectionValue ), pMap->PointSelection, true );
        }
    }

    void CMainWindow::ReplaceTextures( CMapWindow &Window, const QString &strInitialMatch )
    {
        const auto pMap = Window.Map();
        const bool bFaceMode = pMap->Tool == ViewTool::Face;
        const auto Faces = bFaceMode ? pMap->FaceSelection.Faces() : std::set<FaceID_t>{};
        const auto Brushes = bFaceMode ? std::set<ObjectID_t>{} : pMap->Editing.GetSelection();
        const auto &Document = pMap->Document;
        bool bVisibleSelection = false;
        bool bHiddenSelection = false;

        const auto fnCheckVisibility = [&]( ObjectID_t ID )
        {
            if ( pMap->Hidden.contains( ID ) )
                bHiddenSelection = true;
            else
                bVisibleSelection = true;
        };

        if ( bFaceMode )
        {
            for ( const auto Face : Faces )
                if ( const auto *pBrush = Document.FindBrush( Face.Brush ); pBrush && Face.iFace < pBrush->Faces().size() )
                    fnCheckVisibility( Face.Brush );
        }
        else
        {
            for ( const auto ID : Brushes )
                if ( Document.FindBrush( ID ) )
                    fnCheckVisibility( ID );
        }

        auto pParent = bFaceMode && m_pFaceSheet->isVisible() ? static_cast<QWidget *>( m_pFaceSheet ) : this;
        CReplaceTexturesDialog Dialog( pParent, *pMap, m_Settings, strInitialMatch, bVisibleSelection, bHiddenSelection );

        if ( Dialog.exec() != QDialog::Accepted )
            return;

        const auto Options = Dialog.Options();
        const auto *pMaterial = pMap->TextureCatalog.Find( Options.strReplace );
        const auto strWholeName = ( pMaterial ? pMaterial->strName : Options.strReplace ).toStdString();
        std::vector<std::pair<FaceID_t, TextureProjection_t>> Changes;
        std::set<ObjectID_t> MarkedBrushes;
        std::vector<FaceID_t> MarkedFaces;
        std::size_t nMatches = 0;

        for ( const auto &[ID, Brush] : Document.Brushes() )
        {
            if ( !Options.bHidden && pMap->Hidden.contains( ID ) )
                continue;

            if ( Options.bSelectedOnly && !bFaceMode && !Brushes.contains( ID ) )
                continue;

            for ( std::size_t i = 0; i < Brush.Faces().size(); ++i )
            {
                const FaceID_t Face{ ID, i };

                if ( Options.bSelectedOnly && bFaceMode && !Faces.contains( Face ) )
                    continue;

                const auto &Original = Brush.Faces()[i].Texture;
                auto strName = QString::fromStdString( Original.strName );

                if ( Options.bExact ? strName.compare( Options.strFind, Qt::CaseInsensitive ) != 0 : !strName.contains( Options.strFind, Qt::CaseInsensitive ) )
                    continue;

                ++nMatches;
                auto Texture = Original;

                if ( !Options.bMark )
                {
                    if ( Options.bSubstitute )
                        Texture.strName = strName.replace( Options.strFind, Options.strReplace, Qt::CaseInsensitive ).toStdString();
                    else
                        Texture.strName = strWholeName;
                }

                if ( Options.dblFactor != 1 )
                {
                    Texture.vecScale.dblX *= Options.dblFactor;
                    Texture.vecScale.dblY *= Options.dblFactor;
                    Texture.vecOffset.dblX /= Options.dblFactor;
                    Texture.vecOffset.dblY /= Options.dblFactor;
                }

                if ( Texture != Original )
                    Changes.emplace_back( Face, std::move( Texture ) );

                // Peter: J.A.C.K. finishes marking a solid on its first match, so only that face receives the scale change.
                if ( Options.bMark && !bFaceMode )
                {
                    MarkedBrushes.insert( ID );

                    break;
                }

                if ( Options.bMark )
                    MarkedFaces.push_back( Face );
            }
        }

        if ( !Changes.empty() && !CommitFaceTextures( *pMap, Changes ) )
            return;

        if ( Options.bMark && bFaceMode )
        {
            pMap->ResetFaceSelection();

            for ( auto ID : MarkedFaces )
                pMap->FaceSelection.Select( ID );

            UpdateFaceViews( *pMap );
        }
        else if ( Options.bMark )
        {
            SetMapSelection( *pMap, std::move( MarkedBrushes ), {}, Options.bHidden );
        }

        QString strCount = tr( "%1 matching faces" );

        if ( Options.bMark )
            strCount = bFaceMode ? tr( "%1 matching faces selected" ) : tr( "%1 matching brushes selected" );

        if ( !Options.bMark && !Changes.empty() )
        {
            const auto strResult = Changes.size() == 1 ? tr( "1 texture replaced." ) : tr( "%1 textures replaced." ).arg( Changes.size() );
            QMessageBox::information( pParent, tr( "P.B.L.E." ), strResult );
        }

        statusBar()->showMessage( strCount.arg( nMatches ), 5000 );
    }
}
