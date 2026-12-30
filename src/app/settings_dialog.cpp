#include "settings_transfer.h"
#include "editor_options.h"

#include <algorithm>
#include <utility>

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace claw
{

namespace
{

SettingsGroups ChooseGroups( QWidget &Parent, bool bImport, const SettingsGroups &Available )
{
    QDialog Dialog( &Parent );
    Dialog.setObjectName( "SettingsCategories" );
    Dialog.setWindowTitle( bImport ? QObject::tr( "Import Settings" ) : QObject::tr( "Export Settings" ) );
    auto *pLayout = new QVBoxLayout( &Dialog );
    auto *pDescription = new QLabel( bImport ? QObject::tr( "Replace the selected preferences in Options. Shortcuts replace all bindings. Game profiles update by ID and keep other profiles. Click Apply or OK to save." )
                                             : QObject::tr( "Export selected preferences, including unsaved edits." ) );
    pDescription->setWordWrap( true );
    pDescription->setMinimumWidth( 320 );
    pLayout->addWidget( pDescription );
    QMap<SettingsGroup, QCheckBox *> Checks;
    const auto fnAdd = [&]( SettingsGroup Group, const QString &strLabel )
    {
        if ( bImport && !Available.contains( Group ) )
            return;

        auto *pBox = new QCheckBox( strLabel );
        pBox->setChecked( Group != SettingsGroup::Games );
        pLayout->addWidget( pBox );
        Checks.insert( Group, pBox );
    };

    fnAdd( SettingsGroup::General, QObject::tr( "General preferences" ) );
    fnAdd( SettingsGroup::Appearance, QObject::tr( "Appearance and colours" ) );
    fnAdd( SettingsGroup::Camera, QObject::tr( "Camera" ) );
    fnAdd( SettingsGroup::Viewports, QObject::tr( "Viewports" ) );
    fnAdd( SettingsGroup::Grid, QObject::tr( "Grid" ) );
    fnAdd( SettingsGroup::Snapping, QObject::tr( "Snapping" ) );
    fnAdd( SettingsGroup::Editing, QObject::tr( "Editing" ) );
    fnAdd( SettingsGroup::Tools, QObject::tr( "Tools" ) );
    fnAdd( SettingsGroup::Autosave, QObject::tr( "Autosave" ) );
    fnAdd( SettingsGroup::Shortcuts, QObject::tr( "Keyboard shortcuts" ) );
    fnAdd( SettingsGroup::Games, QObject::tr( "Game profiles, FGD and WAD paths, compilers and commands" ) );

    if ( auto *pGames = Checks.value( SettingsGroup::Games ) )
    {
        auto *pNotice = new QLabel( bImport ? QObject::tr( "Only import trusted profiles. They can run external programs when you compile or launch a map." )
                                            : QObject::tr( "Profiles include local paths and command arguments. Check them for secrets before sharing. Environment variables are excluded." ) );
        pNotice->setWordWrap( true );
        pNotice->hide();
        pLayout->addWidget( pNotice );
        QObject::connect( pGames, &QCheckBox::toggled, pNotice, &QLabel::setVisible );
    }

    auto *pButtons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    auto *pOK = pButtons->button( QDialogButtonBox::Ok );
    pOK->setText( bImport ? QObject::tr( "Import" ) : QObject::tr( "Export..." ) );
    pLayout->addWidget( pButtons );
    const auto fnUpdate = [&]
    {
        pOK->setEnabled( std::ranges::any_of( Checks, &QCheckBox::isChecked ) );
    };

    for ( auto *pCheck : std::as_const( Checks ) )
        QObject::connect( pCheck, &QCheckBox::toggled, &Dialog, fnUpdate );

    fnUpdate();
    QObject::connect( pButtons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept );
    QObject::connect( pButtons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject );
    ApplyDialogStyle( Dialog );
    SettingsGroups Groups;

    if ( Dialog.exec() == QDialog::Accepted )
        for ( auto It = Checks.cbegin(); It != Checks.cend(); ++It )
            if ( It.value()->isChecked() )
                Groups.insert( It.key() );

    return Groups;
}

}

bool ImportSettingsDialog( QWidget &Parent, QJsonObject &Draft )
{
    const auto strTitle = QObject::tr( "Import Settings" );
    const auto strPath = QFileDialog::getOpenFileName( &Parent, strTitle, {}, QObject::tr( "Claw settings (*.json)" ) );

    if ( strPath.isEmpty() )
        return false;

    QJsonObject Source;
    auto strProblem = ReadSettingsFile( strPath, Source );

    if ( !strProblem.isEmpty() )
    {
        QMessageBox::warning( &Parent, strTitle, strProblem );

        return false;
    }

    const auto Groups = ChooseGroups( Parent, true, AvailableSettings( Source ) );

    if ( Groups.isEmpty() )
        return false;

    auto Proposed = Draft;
    QStringList Missing;
    strProblem = ImportPreferences( Source, Groups, Proposed, Missing );

    if ( !strProblem.isEmpty() )
    {
        QMessageBox::warning( &Parent, strTitle, strProblem );

        return false;
    }

    if ( Groups.contains( SettingsGroup::Games ) )
    {
        QMessageBox Confirm( QMessageBox::Warning, strTitle, QObject::tr( "Import game profiles and external commands from this file?" ),
                             QMessageBox::Yes | QMessageBox::Cancel, &Parent );
        Confirm.setDefaultButton( QMessageBox::Cancel );
        auto strInfo = QObject::tr( "Only continue if you trust the source. These programs may run when you build or launch a map. No commands run during import." );

        if ( !Missing.isEmpty() )
        {
            strInfo += QObject::tr( "\n\nSome paths are unavailable here. They will be kept. See details for examples." );
            Confirm.setDetailedText( Missing.join( '\n' ) );
        }

        Confirm.setInformativeText( strInfo );

        if ( Confirm.exec() != QMessageBox::Yes )
            return false;
    }

    Draft = Proposed;

    return true;
}

void ExportSettingsDialog( QWidget &Parent, const QString &strDirectory, const QJsonObject &Draft )
{
    const auto Groups = ChooseGroups( Parent, false, {} );

    if ( Groups.isEmpty() )
        return;

    const auto strTitle = QObject::tr( "Export Settings" );
    QFileDialog Save( &Parent, strTitle, "Claw-Settings.json", QObject::tr( "Claw settings (*.json)" ) );
    Save.setAcceptMode( QFileDialog::AcceptSave );
    Save.setDefaultSuffix( "json" );

    if ( Save.exec() != QDialog::Accepted || Save.selectedFiles().isEmpty() )
        return;

    const auto strProblem = ExportSettingsFile( Save.selectedFiles().first(), strDirectory, Draft, Groups );

    if ( !strProblem.isEmpty() )
        QMessageBox::warning( &Parent, strTitle, strProblem );
}

bool RestoreSettingsDialog( QWidget &Parent, QJsonObject &Draft )
{
    const auto strMessage = QObject::tr( "Reset editor preferences, colours, viewports, tools, autosave and keyboard shortcuts to their original defaults?\n\n"
                                         "Game profiles, compilers, maps, prefabs, recovery files, recent files and window layouts will be kept. "
                                         "Click Apply or OK to save the reset." );

    if ( QMessageBox::question( &Parent, QObject::tr( "Restore Defaults" ), strMessage, QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel ) != QMessageBox::Yes )
        return false;

    RestorePreferences( Draft );

    return true;
}

}
