#pragma once

#include "../core/AppSettings.h"
#include "../core/DatabaseManager.h"
#include "../core/Models.h"
#include <QAbstractListModel>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

namespace Tsuki {

class DownloadManager;
class GameManager;
class GogService;

class GogLibraryModel : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(QString searchQuery READ searchQuery WRITE setSearchQuery NOTIFY
                 searchQueryChanged)
  Q_PROPERTY(
      int sortMode READ sortMode WRITE setSortMode NOTIFY sortModeChanged)
  Q_PROPERTY(bool showHidden READ showHidden WRITE setShowHidden NOTIFY
                 showHiddenChanged)
  Q_PROPERTY(QString platformFilter READ platformFilter WRITE setPlatformFilter
                 NOTIFY platformFilterChanged)
  Q_PROPERTY(int hiddenCount READ hiddenCount NOTIFY countChanged)
  Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
  enum GogRoles {
    GameIdRole = Qt::UserRole + 1,
    TitleRole,
    DeveloperRole,
    PublisherRole,
    DescriptionRole,
    SlugRole,
    StoreUrlRole,
    CoverPathRole,
    BannerPathRole,
    HasCoverUrlRole,
    HasWindowsBuildRole,
    HasLinuxBuildRole,
    WindowsSizeRole,
    LinuxSizeRole,
    WindowsSizeFormattedRole,
    LinuxSizeFormattedRole,
    IsInstalledRole,
    InstalledGameIdRole,
    IsHiddenRole,
    IsDownloadingRole,
    IsPausedRole,
    DownloadProgressRole,
    DownloadSpeedTextRole
  };

  explicit GogLibraryModel(GogService *service, DatabaseManager *db,
                           QObject *parent = nullptr);

  int rowCount(const QModelIndex &parent = QModelIndex()) const override;
  QVariant data(const QModelIndex &index,
                int role = Qt::DisplayRole) const override;
  QHash<int, QByteArray> roleNames() const override;

  QString searchQuery() const { return m_searchQuery; }
  void setSearchQuery(const QString &query);

  int sortMode() const { return m_sortMode; }
  void setSortMode(int mode);

  bool showHidden() const { return m_showHidden; }
  void setShowHidden(bool show);

  QString platformFilter() const { return m_platformFilter; }
  void setPlatformFilter(const QString &platform);

  int hiddenCount() const { return m_hiddenCount; }

  Q_INVOKABLE QVariantMap get(int row) const;
  Q_INVOKABLE void reload();
  void notifyItemChanged(const QString &gameId, const QList<int> &roles = {});

signals:
  void searchQueryChanged();
  void sortModeChanged();
  void showHiddenChanged();
  void platformFilterChanged();
  void countChanged();

private:
  GogService *m_service;
  DatabaseManager *m_db;
  QString m_searchQuery;
  QString m_platformFilter; // "", "linux", "windows"
  int m_sortMode = 0; // 0: A->Z, 1: Installed First, 2: Z->A
  bool m_showHidden = false;
  int m_hiddenCount = 0;
  QList<GogLibraryItem> m_visibleItems;
  QHash<QString, QString> m_installedGameIdsByGogId;
};

class GogService : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool isSignedIn READ isSignedIn NOTIFY authStateChanged)
  Q_PROPERTY(bool isSigningIn READ isSigningIn NOTIFY authStateChanged)
  Q_PROPERTY(bool isSyncing READ isSyncing NOTIFY syncingChanged)
  Q_PROPERTY(QString accountDisplayName READ accountDisplayName NOTIFY
                 authStateChanged)
  Q_PROPERTY(QString authError READ authError NOTIFY authStateChanged)
  Q_PROPERTY(Tsuki::GogLibraryModel *libraryModel READ libraryModel CONSTANT)

public:
  explicit GogService(DatabaseManager *db, AppSettings *settings,
                      QObject *parent = nullptr);

  void setDownloadManager(DownloadManager *dlMgr);
  void setGameManager(GameManager *gameMgr);

  bool isSignedIn() const { return m_isSignedIn; }
  bool isSigningIn() const { return m_isSigningIn; }
  bool isSyncing() const { return m_isSyncing; }
  QString accountDisplayName() const { return m_accountDisplayName; }
  QString authError() const { return m_authError; }
  GogLibraryModel *libraryModel() const { return m_model; }

  // Zero-WebEngine Browser OAuth
  Q_INVOKABLE QString loginUrl() const;
  Q_INVOKABLE void openLoginInBrowser();
  Q_INVOKABLE void signInWithAuthCode(const QString &rawInput);
  Q_INVOKABLE void setClipboardWatchActive(bool active);
  Q_INVOKABLE void signOut();

  // Library Sync & Details
  Q_INVOKABLE void syncLibrary();
  Q_INVOKABLE void requestCoverArtwork(const QString &gameId);
  Q_INVOKABLE void requestBannerArtwork(const QString &gameId);
  Q_INVOKABLE void resetCachedArtworkState();
  Q_INVOKABLE void setGameHidden(const QString &gameId, bool hidden);
  Q_INVOKABLE void openStorePage(const QString &gameId);
  Q_INVOKABLE QVariantMap getGameItem(const QString &gameId) const;
  Q_INVOKABLE QVariantMap getDownloadState(const QString &gameId) const;

  // Platform Build Download / Install ("linux" or "windows")
  Q_INVOKABLE void installGame(
      const QString &gameId, const QString &platform,
      const QString &installDir = QString(),
      const QString &runnerId = QString(),
      const QString &prefixMode = QStringLiteral("default-prefix"),
      const QString &customPrefixName = QString(),
      const QString &customPrefixLocation = QString(),
      const QString &prefixArch = QStringLiteral("win64"));
  Q_INVOKABLE void togglePauseDownload(const QString &gameId);
  Q_INVOKABLE void cancelDownload(const QString &gameId);

  static QString extractAuthCode(const QString &rawInput);
  static QString normalizeImageUrl(const QString &rawUrl);
  Q_INVOKABLE static QString sanitizeDirName(
      const QString &rawName,
      const QString &fallback = QStringLiteral("GOG_Game"));
  static QString extractFilenameFromUrl(const QUrl &url,
                                        const QString &fallback);

  struct ResolvedLaunchTarget {
    QString executablePath;
    QString workingDirectory;
  };
  static ResolvedLaunchTarget findGogWindowsExecutable(
      const QString &installDir, const QString &gameId = QString());
  static ResolvedLaunchTarget findGogLinuxExecutable(const QString &installDir);
  static void cleanupCancelledInstallDir(const QString &installDir);

signals:
  void authStateChanged();
  void syncingChanged();
  void libraryUpdated();
  void downloadStateChanged(const QString &gameId);
  void operationStatus(const QString &message, bool isError);

private:
  QString authFilePath() const;
  QString artworkDirForGame(const QString &gameId) const;
  void loadAuthSession();
  void saveAuthSession();
  void clearAuthSession();
  void ensureValidToken(std::function<void(bool ok)> callback);
  void fetchUserDisplayName();
  void pumpDetailQueue();
  void fetchGameDetails(const QString &gameId);
  void queueCatalogMeta(const QString &gameId);
  void pumpCatalogMetaQueue();
  void fetchGameCatalogMeta(const QString &gameId);
  void backfillMissingMetadata();
  bool autoFetchArtworkEnabled() const {
    return !m_settings || m_settings->autoFetchGogArtwork();
  }
  void queueArtwork(const QString &gameId, bool isBanner);
  void pumpArtworkQueue();
  void downloadNextPart(const QString &gameId);
  struct PendingPart {
    int partIndex = 0;
    QString title;
    QString platform;
    QString manualUrl;
    QString fallbackFilename;
    QString installDir;
    QString runnerId;
    QString prefixMode;
    QString customPrefixName;
    QString customPrefixLocation;
    QString prefixArch;
    bool registerWhenDone = false;
  };
  QHash<QString, QQueue<PendingPart>> m_pendingParts;
  QHash<QString, QString> m_primaryInstallerPath;
  QHash<QString, QString> m_activeInstallDirs;
  QHash<QString, QProcess *> m_activeExtractions;
  void resolveCdnUrlAndDownload(const QString &gameId,
                                const PendingPart &part);
  void downloadInstallerForBuild(const QString &gameId,
                                 const PendingPart &part,
                                 const QString &downloadUrl);
  void extractAndRegisterGogGame(const QString &gameId,
                                 const PendingPart &part,
                                 const QString &primaryInstallerPath);
  void finalizeGogRegistration(const QString &gameId, const PendingPart &part,
                               const QString &launchPath,
                               const QString &workingDir,
                               const QString &statusMessage,
                               bool isError = false);
  void handleClipboardChanged();

  DatabaseManager *m_db;
  AppSettings *m_settings;
  DownloadManager *m_dlMgr = nullptr;
  GameManager *m_gameMgr = nullptr;
  QNetworkAccessManager *m_nam;
  GogLibraryModel *m_model;

  bool m_isSignedIn = false;
  bool m_isSigningIn = false;
  bool m_isSyncing = false;
  bool m_isRefreshingToken = false;
  bool m_clipboardWatchActive = false;
  QString m_lastAutoTriedCode;
  QString m_accessToken;
  QString m_refreshToken;
  QString m_userId;
  QString m_accountDisplayName;
  qint64 m_expiresAtEpoch = 0;
  QString m_authError;
  QList<std::function<void(bool)>> m_pendingRefreshCallbacks;

  QQueue<QString> m_detailQueue;
  QSet<QString> m_activeDetails;
  QQueue<QString> m_catalogMetaQueue;
  QSet<QString> m_queuedCatalogMeta;
  QSet<QString> m_activeCatalogMeta;
  struct ArtworkTask {
    QString gameId;
    bool isBanner = false;
  };
  QQueue<ArtworkTask> m_artworkQueue;
  QSet<QString> m_queuedArtworkKeys;
  QSet<QString> m_activeArtworkKeys;
  QSet<QString> m_failedArtworkKeys;

  struct ActiveDownload {
    QString downloadId;
    double progress = 0.0;
    QString speedText;
    QString eta;
    QString downloadedSizeStr;
    QString totalSizeStr;
    bool isPaused = false;
    bool isQueued = false;
    QString platform;
  };
  void syncActiveDownloadsFromManager();
  QHash<QString, ActiveDownload> m_activeDownloads;
};

} // namespace Tsuki
