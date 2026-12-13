#include "resource_file.h"
#include <QCryptographicHash>

#ifdef Q_OS_WIN
#include <QDir>
#include <QFileInfo>
#include <qt_windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace pble
{
    bool OpenResourceForReading( QFile &File )
    {
#ifdef Q_OS_WIN
        const QFileInfo Info( File.fileName() );

        if ( Info.isNativePath() )
        {
            auto strPath = QDir::toNativeSeparators( Info.absoluteFilePath() );

            if ( strPath.size() >= MAX_PATH && !strPath.startsWith( u"\\\\?\\" ) && !strPath.startsWith( u"\\\\.\\" ) )
            {
                if ( strPath.startsWith( u"\\\\" ) )
                    strPath = QStringLiteral( "\\\\?\\UNC\\" ) + strPath.mid( 2 );
                else
                    strPath.prepend( QStringLiteral( "\\\\?\\" ) );
            }

            const auto pHandle = CreateFileW( reinterpret_cast<LPCWSTR>( strPath.utf16() ), GENERIC_READ,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr );

            if ( pHandle != INVALID_HANDLE_VALUE )
            {
                const auto iDescriptor = _open_osfhandle( reinterpret_cast<intptr_t>( pHandle ), _O_RDONLY | _O_BINARY | _O_NOINHERIT );

                if ( iDescriptor < 0 )
                {
                    CloseHandle( pHandle );

                    return false;
                }

                if ( File.open( iDescriptor, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle ) )
                    return true;

                _close( iDescriptor );

                return false;
            }

            return false;
        }
#endif

        return File.open( QIODevice::ReadOnly );
    }

    bool CopyResourceFile( const QString &strSourcePath, const QString &strDestinationPath, QByteArray *pDigest )
    {
#ifndef Q_OS_WIN
        if ( !pDigest )
            return QFile::copy( strSourcePath, strDestinationPath );
#endif
        QFile SourceValue( strSourcePath );
        QFile Destination( strDestinationPath );

        if ( !OpenResourceForReading( SourceValue ) || !Destination.open( QIODevice::WriteOnly | QIODevice::NewOnly ) )
            return false;

        QByteArray Buffer( 256 * 1024, Qt::Uninitialized );
        QCryptographicHash Hash( QCryptographicHash::Sha256 );

        for ( ;; )
        {
            const auto nCount = SourceValue.read( Buffer.data(), Buffer.size() );

            if ( nCount == 0 && Destination.flush() )
            {
                if ( pDigest )
                    *pDigest = Hash.result();

                return true;
            }

            if ( nCount <= 0 || Destination.write( Buffer.constData(), nCount ) != nCount )
            {
                Destination.remove();

                return false;
            }

            if ( pDigest )
                Hash.addData( QByteArrayView( Buffer.constData(), nCount ) );
        }
    }
}
