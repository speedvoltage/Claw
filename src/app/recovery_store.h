#pragma once

#include "io/map_file.h"

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <cstdint>
#include <limits>
#include <optional>
#include <variant>

namespace claw
{
    struct RecoveryMetadata_t
    {
        QUuid ID;
        QString strSourcePath;
        QString strTitle;
        QString strProfileID;
        std::optional<QStringList> TextureMounts;
        std::uint64_t iRevision{};
    };

    struct RecoveryInfo_t
    {
        RecoveryMetadata_t Metadata;
        QDateTime SavedAt;
    };

    struct RecoveryDraft_t
    {
        RecoveryInfo_t Info;
        MapFile_t Map;
    };

    struct RecoveryEntry_t
    {
        QUuid ID;
        std::optional<RecoveryInfo_t> Info;
        QString strProblem;
        std::optional<std::uint64_t> ArchivedRevision;
        QString strDirectory;
    };

    struct RecoveryListing_t
    {
        QList<RecoveryEntry_t> Entries;
        QString strProblem;
    };

    using RecoveryReadResult = std::variant<RecoveryDraft_t, QString>;

    class CRecoveryStore
    {
    public:
        CRecoveryStore();
        explicit CRecoveryStore( QString strDirectory, int nIterations = 1,
                                 qint64 nByteLimit = std::numeric_limits<qint64>::max() );

        const QString &Directory() const
        {
            return m_strDirectory;
        }

        bool Contains( QUuid ID ) const;
        QString Save( RecoveryMetadata_t Metadata, const MapFile_t &Snapshot, QString *pRetentionProblem = nullptr ) const;
        RecoveryListing_t List() const;
        RecoveryReadResult Read( QUuid ID, std::optional<std::uint64_t> ArchivedRevision = {} ) const;
        QString Discard( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                         std::optional<std::uint64_t> ArchivedRevision = {}, QByteArray DamagedFingerprint = {} ) const;
        QByteArray DamagedFingerprint( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                                       std::optional<std::uint64_t> ArchivedRevision = {} ) const;
        QString Finish( QUuid ID, std::uint64_t iExpectedRevision ) const;
        QString EnforceLimits() const;

    private:
        QString Release( QUuid ID, std::optional<std::uint64_t> ExpectedRevision,
                         std::optional<std::uint64_t> ArchivedRevision, bool bRetain, const QByteArray &Damage = {} ) const;
        QString m_strDirectory;
        int m_nIterations;
        qint64 m_nByteLimit;
    };
}
