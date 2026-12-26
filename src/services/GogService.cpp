#include "GogService.h"
#include "../core/SecretStore.h"
#include "DownloadManager.h"
#include "GameManager.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

namespace Tsuki {

namespace {
// GOG Galaxy official public OAuth client credentials (same as Heroic /
// lgogdownloader / Lutris)
constexpr const char *kGogClientId = "46899977096215655";
constexpr const char *kGogClientSecret =
    "9d85c43b1482497dbbce61f6e4aa173a433796eeae2ca8c5f6129f2dc4de46d9";
constexpr const char *kGogRedirectUri =
    "https://embed.gog.com/on_login_success?origin=client";
constexpr const char *kGogUserAgent =
    "Mozilla/5.0 (X11; Linux x86_64) Tsuki/1.0";
constexpr const char *kGogSecretKey = "gog_auth_session_v1";
constexpr int kMaxDetailWorkers = 4;
constexpr int kMaxCatalogMetaWorkers = 4;
constexpr int kMaxArtworkWorkers = 4;
} // namespace

// ─────────────────────────────────────────────────────────────────────────────
// GogLibraryModel
// ─────────────────────────────────────────────────────────────────────────────

GogLibraryModel::GogLibraryModel(GogService *service, DatabaseManager *db,
                                 QObject *parent)
    : QAbstractListModel(parent), m_service(service), m_db(db) {
  connect(m_service, &GogService::libraryUpdated, this,
          &GogLibraryModel::reload);
  connect(m_service, &GogService::downloadStateChanged, this,
          [this](const QString &gid) {
            notifyItemChanged(gid, {IsDownloadingRole, IsPausedRole,
                                    DownloadProgressRole,
                                    DownloadSpeedTextRole});
          });
  reload();
}

int GogLibraryModel::rowCount(const QModelIndex &parent) const {
  if (parent.isValid())
    return 0;
  return m_visibleItems.size();
}

QHash<int, QByteArray> GogLibraryModel::roleNames() const {
  return {{GameIdRole, "gameId"},
          {TitleRole, "title"},
          {DeveloperRole, "developer"},
          {PublisherRole, "publisher"},
          {DescriptionRole, "description"},
          {SlugRole, "slug"},
          {StoreUrlRole, "storeUrl"},
          {CoverPathRole, "coverPath"},
          {BannerPathRole, "bannerPath"},
          {HasCoverUrlRole, "hasCoverUrl"},
          {HasWindowsBuildRole, "hasWindowsBuild"},
          {HasLinuxBuildRole, "hasLinuxBuild"},
          {WindowsSizeRole, "windowsSize"},
          {LinuxSizeRole, "linuxSize"},
          {WindowsSizeFormattedRole, "windowsSizeFormatted"},
          {LinuxSizeFormattedRole, "linuxSizeFormatted"},
          {IsInstalledRole, "isInstalled"},
          {InstalledGameIdRole, "installedGameId"},
          {IsHiddenRole, "isHidden"},
          {IsDownloadingRole, "isDownloading"},
          {IsPausedRole, "isPaused"},
          {DownloadProgressRole, "downloadProgress"},
          {DownloadSpeedTextRole, "downloadSpeedText"}};
}

QVariant GogLibraryModel::data(const QModelIndex &index, int role) const {
  if (!index.isValid() || index.row() < 0 ||
      index.row() >= m_visibleItems.size()) {
    return QVariant();
  }
  const GogLibraryItem &item = m_visibleItems.at(index.row());
  const QString installedId = m_installedGameIdsByGogId.value(item.gameId);
  const QVariantMap dl =
      m_service ? m_service->getDownloadState(item.gameId) : QVariantMap();

  switch (role) {
  case GameIdRole:
    return item.gameId;
  case TitleRole:
    return item.title;
  case DeveloperRole:
    return item.developer;
  case PublisherRole:
    return item.publisher;
  case DescriptionRole:
    return item.description;
  case SlugRole:
    return item.slug;
  case StoreUrlRole:
    return item.effectiveStoreUrl();
  case CoverPathRole:
    return (!item.coverPath.isEmpty() && QFileInfo::exists(item.coverPath))
               ? QUrl::fromLocalFile(item.coverPath)
               : QUrl();
  case BannerPathRole:
    return (!item.bannerPath.isEmpty() && QFileInfo::exists(item.bannerPath))
               ? QUrl::fromLocalFile(item.bannerPath)
               : QUrl();
  case HasCoverUrlRole:
    return !item.coverUrl.trimmed().isEmpty();
  case HasWindowsBuildRole:
    return item.hasWindowsBuild;
  case HasLinuxBuildRole:
    return item.hasLinuxBuild;
  case WindowsSizeRole:
    return item.windowsSize;
  case LinuxSizeRole:
    return item.linuxSize;
  case WindowsSizeFormattedRole:
    return EpicLibraryItem::formatSize(item.windowsSize);
  case LinuxSizeFormattedRole:
    return EpicLibraryItem::formatSize(item.linuxSize);
  case IsInstalledRole:
    return !installedId.isEmpty();
  case InstalledGameIdRole:
    return installedId;
  case IsHiddenRole:
    return item.isHidden;
  case IsDownloadingRole:
    return dl.value(QStringLiteral("isDownloading"), false).toBool();
  case IsPausedRole:
    return dl.value(QStringLiteral("isPaused"), false).toBool();
  case DownloadProgressRole:
    return dl.value(QStringLiteral("progress"), 0.0).toDouble();
  case DownloadSpeedTextRole:
    return dl.value(QStringLiteral("speedText"), QString()).toString();
  default:
    return QVariant();
  }
}

void GogLibraryModel::setSearchQuery(const QString &query) {
  const QString trimmed = query.trimmed();
  if (m_searchQuery == trimmed)
    return;
  m_searchQuery = trimmed;
  emit searchQueryChanged();
  reload();
}

void GogLibraryModel::setSortMode(int mode) {
  if (m_sortMode == mode)
    return;
  m_sortMode = mode;
  emit sortModeChanged();
  reload();
}

void GogLibraryModel::setShowHidden(bool show) {
  if (m_showHidden == show)
    return;
  m_showHidden = show;
  emit showHiddenChanged();
  reload();
}

void GogLibraryModel::setPlatformFilter(const QString &platform) {
  const QString low = platform.trimmed().toLower();
  if (m_platformFilter == low)
    return;
  m_platformFilter = low;
  emit platformFilterChanged();
  reload();
}

QVariantMap GogLibraryModel::get(int row) const {
  if (row < 0 || row >= m_visibleItems.size())
    return QVariantMap();
  const GogLibraryItem &item = m_visibleItems.at(row);
  const QString installedId = m_installedGameIdsByGogId.value(item.gameId);
  QVariantMap m = item.toVariantMap(!installedId.isEmpty(), installedId);
  if (m_service) {
    const QVariantMap dl = m_service->getDownloadState(item.gameId);
    for (auto it = dl.constBegin(); it != dl.constEnd(); ++it) {
      m.insert(it.key(), it.value());
    }
  }
  return m;
}

void GogLibraryModel::notifyItemChanged(const QString &gameId,
                                        const QList<int> &roles) {
  for (int i = 0; i < m_visibleItems.size(); ++i) {
    if (m_visibleItems.at(i).gameId == gameId) {
      if (auto fresh = m_db->getGogLibraryItem(gameId); fresh.has_value()) {
        m_visibleItems[i] = *fresh;
      }
      const QModelIndex idx = createIndex(i, 0);
      if (roles.isEmpty()) {
        emit dataChanged(idx, idx);
      } else {
        emit dataChanged(idx, idx, roles);
      }
      return;
    }
  }
}

void GogLibraryModel::reload() {
  const int oldCount = m_visibleItems.size();
  const QHash<QString, QString> prevInstalledMap = m_installedGameIdsByGogId;
  m_installedGameIdsByGogId.clear();
  const QList<GameRecord> games = m_db->getAllGames();
  for (const GameRecord &g : games) {
    if (g.isGog()) {
      m_installedGameIdsByGogId.insert(g.gogGameId, g.id);
    }
  }

  const QList<GogLibraryItem> all = m_db->getAllGogLibraryItems();
  QList<GogLibraryItem> next;
  const QString q = m_searchQuery.toLower();
  m_hiddenCount = 0;
  for (const GogLibraryItem &item : all) {
    if (item.isHidden) {
      ++m_hiddenCount;
      if (!m_showHidden)
        continue;
    }
    if (m_platformFilter == QLatin1String("linux") && !item.hasLinuxBuild) {
      continue;
    }
    if (m_platformFilter == QLatin1String("windows") && !item.hasWindowsBuild) {
      continue;
    }
    if (!q.isEmpty() && !item.title.toLower().contains(q) &&
        !item.developer.toLower().contains(q) &&
        !item.slug.toLower().contains(q)) {
      continue;
    }
    next.append(item);
  }

  std::sort(next.begin(), next.end(),
            [this](const GogLibraryItem &a, const GogLibraryItem &b) {
              if (m_sortMode == 1) {
                const bool aInst = m_installedGameIdsByGogId.contains(a.gameId);
                const bool bInst = m_installedGameIdsByGogId.contains(b.gameId);
                if (aInst != bInst)
                  return aInst > bInst;
              } else if (m_sortMode == 2) {
                return a.title.compare(b.title, Qt::CaseInsensitive) > 0;
              }
              return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
            });

  if (oldCount == 0 || next.isEmpty()) {
    beginResetModel();
    m_visibleItems = next;
    endResetModel();
    if (oldCount != m_visibleItems.size()) {
      emit countChanged();
    }
    return;
  }

  QSet<QString> nextIds;
  nextIds.reserve(next.size());
  for (const GogLibraryItem &item : next) {
    nextIds.insert(item.gameId);
  }

  // 1. Remove items no longer visible
  for (int i = m_visibleItems.size() - 1; i >= 0; --i) {
    if (!nextIds.contains(m_visibleItems.at(i).gameId)) {
      beginRemoveRows(QModelIndex(), i, i);
      m_visibleItems.removeAt(i);
      endRemoveRows();
    }
  }

  // 2. Insert, move, or update in place to match `next` order
  for (int targetIdx = 0; targetIdx < next.size(); ++targetIdx) {
    const GogLibraryItem &targetItem = next.at(targetIdx);
    int curIdx = -1;
    for (int j = targetIdx; j < m_visibleItems.size(); ++j) {
      if (m_visibleItems.at(j).gameId == targetItem.gameId) {
        curIdx = j;
        break;
      }
    }

    if (curIdx == -1) {
      beginInsertRows(QModelIndex(), targetIdx, targetIdx);
      m_visibleItems.insert(targetIdx, targetItem);
      endInsertRows();
      continue;
    }

    if (curIdx != targetIdx) {
      beginMoveRows(QModelIndex(), curIdx, curIdx, QModelIndex(), targetIdx);
      m_visibleItems.move(curIdx, targetIdx);
      endMoveRows();
    }

    const GogLibraryItem &oldItem = m_visibleItems.at(targetIdx);
    const QString prevInstId = prevInstalledMap.value(targetItem.gameId);
    const QString nextInstId = m_installedGameIdsByGogId.value(targetItem.gameId);
    const bool changed =
        oldItem.title != targetItem.title ||
        oldItem.developer != targetItem.developer ||
        oldItem.publisher != targetItem.publisher ||
        oldItem.description != targetItem.description ||
        oldItem.slug != targetItem.slug ||
        oldItem.storeUrl != targetItem.storeUrl ||
        oldItem.coverUrl != targetItem.coverUrl ||
        oldItem.bannerUrl != targetItem.bannerUrl ||
        oldItem.coverPath != targetItem.coverPath ||
        oldItem.bannerPath != targetItem.bannerPath ||
        oldItem.hasWindowsBuild != targetItem.hasWindowsBuild ||
        oldItem.hasLinuxBuild != targetItem.hasLinuxBuild ||
        oldItem.windowsSize != targetItem.windowsSize ||
        oldItem.linuxSize != targetItem.linuxSize ||
        oldItem.isHidden != targetItem.isHidden ||
        prevInstId != nextInstId;
    if (changed) {
      m_visibleItems[targetIdx] = targetItem;
      const QModelIndex idx = createIndex(targetIdx, 0);
      emit dataChanged(idx, idx);
    }
  }

  if (oldCount != m_visibleItems.size()) {
    emit countChanged();
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// GogService
// ─────────────────────────────────────────────────────────────────────────────

GogService::GogService(DatabaseManager *db, AppSettings *settings,
                       QObject *parent)
    : QObject(parent), m_db(db), m_settings(settings),
      m_nam(new QNetworkAccessManager(this)),
      m_model(new GogLibraryModel(this, db, this)) {
  loadAuthSession();
  if (QGuiApplication::clipboard()) {
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this,
            &GogService::handleClipboardChanged);
  }
  if (m_isSignedIn) {
    backfillMissingMetadata();
  }
}

void GogService::backfillMissingMetadata() {
  if (!m_db || !m_isSignedIn)
    return;
  const QList<GogLibraryItem> all = m_db->getAllGogLibraryItems();
  for (const GogLibraryItem &item : all) {
    if (item.coverUrl.isEmpty() || item.storeUrl.isEmpty() ||
        item.bannerUrl.isEmpty()) {
      queueCatalogMeta(item.gameId);
    }
  }
}

void GogService::setClipboardWatchActive(bool active) {
  m_clipboardWatchActive = active;
  if (active && !m_isSignedIn) {
    handleClipboardChanged();
  }
}

void GogService::handleClipboardChanged() {
  if (!m_clipboardWatchActive || m_isSignedIn || m_isSigningIn)
    return;
  QClipboard *cb = QGuiApplication::clipboard();
  if (!cb)
    return;
  const QString text = cb->text().trimmed();
  if (!text.contains(QLatin1String("on_login_success")) ||
      !text.contains(QLatin1String("code="))) {
    return;
  }
  const QString code = extractAuthCode(text);
  if (code.isEmpty() || code == m_lastAutoTriedCode)
    return;
  m_lastAutoTriedCode = code;
  emit operationStatus(QStringLiteral("Signing in to GOG…"), false);
  signInWithAuthCode(text);
}

void GogService::setDownloadManager(DownloadManager *dlMgr) {
  if (m_dlMgr == dlMgr)
    return;
  if (m_dlMgr) {
    disconnect(m_dlMgr, &DownloadManager::activeDownloadsChanged, this,
               &GogService::syncActiveDownloadsFromManager);
    disconnect(m_dlMgr, &DownloadManager::downloadProgressDetailed, this,
               nullptr);
    disconnect(m_dlMgr, &DownloadManager::downloadPaused, this, nullptr);
    disconnect(m_dlMgr, &DownloadManager::downloadResumed, this, nullptr);
  }
  m_dlMgr = dlMgr;
  if (m_dlMgr) {
    connect(m_dlMgr, &DownloadManager::activeDownloadsChanged, this,
            &GogService::syncActiveDownloadsFromManager);
    connect(m_dlMgr, &DownloadManager::downloadPaused, this,
            [this](const QString &dlId) {
              for (auto it = m_activeDownloads.begin();
                   it != m_activeDownloads.end(); ++it) {
                if (it.value().downloadId != dlId)
                  continue;
                it.value().isPaused = true;
                it.value().speedText.clear();
                it.value().eta = QStringLiteral("Paused");
                emit downloadStateChanged(it.key());
                break;
              }
            });
    connect(m_dlMgr, &DownloadManager::downloadResumed, this,
            [this](const QString &dlId) {
              for (auto it = m_activeDownloads.begin();
                   it != m_activeDownloads.end(); ++it) {
                if (it.value().downloadId != dlId)
                  continue;
                it.value().isPaused = false;
                it.value().eta = QStringLiteral("Resuming…");
                emit downloadStateChanged(it.key());
                break;
              }
            });
    connect(m_dlMgr, &DownloadManager::downloadProgressDetailed, this,
            [this](const QString &dlId, double progress, qint64 downloadedBytes,
                   qint64 totalBytes, double speedBps, const QString &eta) {
              for (auto it = m_activeDownloads.begin();
                   it != m_activeDownloads.end(); ++it) {
                if (it.value().downloadId != dlId)
                  continue;
                it.value().progress = progress;
                it.value().downloadedSizeStr =
                    DownloadManager::formatBytes(downloadedBytes);
                it.value().totalSizeStr =
                    totalBytes > 0 ? DownloadManager::formatBytes(totalBytes)
                                   : QString();
                it.value().speedText =
                    speedBps > 0.0
                        ? (DownloadManager::formatBytes(
                               static_cast<qint64>(speedBps)) +
                           QStringLiteral("/s"))
                        : QString();
                it.value().eta = eta;
                emit downloadStateChanged(it.key());
                break;
              }
            });
  }
}

void GogService::syncActiveDownloadsFromManager() {
  if (!m_dlMgr || m_activeDownloads.isEmpty())
    return;
  const QVariantList active = m_dlMgr->activeDownloads();
  QHash<QString, QVariantMap> byId;
  for (const QVariant &v : active) {
    const QVariantMap m = v.toMap();
    byId.insert(m.value(QStringLiteral("id")).toString(), m);
  }
  QStringList changedIds;
  for (auto it = m_activeDownloads.begin(); it != m_activeDownloads.end();
       ++it) {
    const auto found = byId.constFind(it.value().downloadId);
    if (found == byId.constEnd())
      continue;
    const QVariantMap &m = found.value();
    const double prog = m.value(QStringLiteral("progress"), 0.0).toDouble();
    const QString spd = m.value(QStringLiteral("speedText")).toString();
    const QString eta = m.value(QStringLiteral("eta")).toString();
    const QString dlSz =
        m.value(QStringLiteral("downloadedSizeStr")).toString();
    const QString totSz = m.value(QStringLiteral("totalSizeStr")).toString();
    const bool paused = m.value(QStringLiteral("isPaused"), false).toBool();
    const bool queued = m.value(QStringLiteral("isQueued"), false).toBool();
    if (!qFuzzyCompare(it.value().progress + 1.0, prog + 1.0) ||
        it.value().speedText != spd || it.value().eta != eta ||
        it.value().downloadedSizeStr != dlSz ||
        it.value().totalSizeStr != totSz || it.value().isPaused != paused ||
        it.value().isQueued != queued) {
      it.value().progress = prog;
      it.value().speedText = spd;
      it.value().eta = eta;
      it.value().downloadedSizeStr = dlSz;
      it.value().totalSizeStr = totSz;
      it.value().isPaused = paused;
      it.value().isQueued = queued;
      changedIds.append(it.key());
    }
  }
  for (const QString &gid : changedIds) {
    emit downloadStateChanged(gid);
  }
}

void GogService::togglePauseDownload(const QString &gameId) {
  if (!m_dlMgr || !m_activeDownloads.contains(gameId))
    return;
  m_dlMgr->togglePauseDownload(m_activeDownloads.value(gameId).downloadId);
}

void GogService::cancelDownload(const QString &gameId) {
  m_pendingParts.remove(gameId);
  m_primaryInstallerPath.remove(gameId);
  const QString activeDir = m_activeInstallDirs.take(gameId);
  const bool wasExtracting = m_activeExtractions.contains(gameId);
  if (QProcess *proc = m_activeExtractions.take(gameId)) {
    proc->disconnect(this);
    proc->kill();
    proc->deleteLater();
  }
  if (!m_activeDownloads.contains(gameId)) {
    if (!activeDir.isEmpty()) {
      cleanupCancelledInstallDir(activeDir);
    }
    return;
  }
  const QString dlId = m_activeDownloads.value(gameId).downloadId;
  m_activeDownloads.remove(gameId);
  if (m_dlMgr && !dlId.isEmpty()) {
    m_dlMgr->cancelDownload(dlId);
  }
  if (!activeDir.isEmpty()) {
    cleanupCancelledInstallDir(activeDir);
  }
  if (wasExtracting) {
    emit operationStatus(QStringLiteral("Cancelled GOG installation."), false);
  }
  emit downloadStateChanged(gameId);
}

void GogService::setGameManager(GameManager *gameMgr) {
  m_gameMgr = gameMgr;
  if (m_gameMgr) {
    connect(m_gameMgr, &GameManager::gamesChanged, m_model,
            &GogLibraryModel::reload);
  }
}

QString GogService::loginUrl() const {
  QUrl url(QStringLiteral("https://auth.gog.com/auth"));
  QUrlQuery q;
  q.addQueryItem(QStringLiteral("client_id"), QLatin1String(kGogClientId));
  q.addQueryItem(QStringLiteral("redirect_uri"),
                 QLatin1String(kGogRedirectUri));
  q.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
  q.addQueryItem(QStringLiteral("layout"), QStringLiteral("client2"));
  url.setQuery(q);
  return url.toString();
}

QString GogService::authFilePath() const {
  return AppSettings::configDir() + QStringLiteral("/gog_auth.json");
}

QString GogService::artworkDirForGame(const QString &gameId) const {
  return AppSettings::artworkDir() + QStringLiteral("/gog_%1").arg(gameId);
}

QString GogService::extractAuthCode(const QString &rawInput) {
  QString s = rawInput.trimmed();
  if (s.isEmpty())
    return QString();

  // If user pasted the full redirect URL
  // (https://embed.gog.com/on_login_success?origin=client&code=...)
  if (s.contains(QStringLiteral("code="))) {
    const QUrl u(s);
    const QUrlQuery q(u);
    if (q.hasQueryItem(QStringLiteral("code"))) {
      return q.queryItemValue(QStringLiteral("code")).trimmed();
    }
    static const QRegularExpression re(QStringLiteral("[?&]code=([^&\\s]+)"));
    const QRegularExpressionMatch m = re.match(s);
    if (m.hasMatch())
      return m.captured(1).trimmed();
  }

  // If user pasted raw JSON
  if (s.startsWith(QLatin1Char('{'))) {
    const QJsonObject obj = QJsonDocument::fromJson(s.toUtf8()).object();
    if (obj.contains(QStringLiteral("code"))) {
      return obj.value(QStringLiteral("code")).toString().trimmed();
    }
  }

  return s;
}

QString GogService::normalizeImageUrl(const QString &rawUrl) {
  QString u = rawUrl.trimmed();
  if (u.isEmpty())
    return QString();
  if (u.startsWith(QStringLiteral("//"))) {
    u.prepend(QStringLiteral("https:"));
  }
  if (!u.contains(QStringLiteral(".jpg"), Qt::CaseInsensitive) &&
      !u.contains(QStringLiteral(".png"), Qt::CaseInsensitive) &&
      !u.contains(QStringLiteral(".webp"), Qt::CaseInsensitive)) {
    u += QStringLiteral("_product_card_v2_mobile_slider_639.jpg");
  }
  return u;
}

QString GogService::sanitizeDirName(const QString &rawName,
                                    const QString &fallback) {
  QString s = rawName.trimmed();
  static const QRegularExpression invalidChars(
      QStringLiteral("[/\\\\:*?\"<>|\\x00-\\x1F]"));
  s.replace(invalidChars, QStringLiteral("_"));
  static const QRegularExpression multiSpace(QStringLiteral("\\s+"));
  s.replace(multiSpace, QStringLiteral(" "));
  while (s.startsWith(QLatin1Char('.')) || s.startsWith(QLatin1Char(' '))) {
    s.remove(0, 1);
  }
  while (s.endsWith(QLatin1Char('.')) || s.endsWith(QLatin1Char(' '))) {
    s.chop(1);
  }
  if (s.isEmpty() || s == QLatin1String(".") || s == QLatin1String("..")) {
    return fallback.isEmpty() ? QStringLiteral("GOG_Game") : fallback;
  }
  return s;
}

QString GogService::extractFilenameFromUrl(const QUrl &url,
                                           const QString &fallback) {
  const QString decodedPath =
      QUrl::fromPercentEncoding(url.path(QUrl::FullyEncoded).toUtf8());
  QString name = QFileInfo(decodedPath).fileName().trimmed();
  name.replace(QLatin1Char('/'), QLatin1Char('_'));
  name.replace(QLatin1Char('\\'), QLatin1Char('_'));
  if (name.isEmpty() || name == QLatin1String(".") ||
      name == QLatin1String("..") || !name.contains(QLatin1Char('.'))) {
    return fallback;
  }
  return name;
}

GogService::ResolvedLaunchTarget
GogService::findGogWindowsExecutable(const QString &installDir,
                                     const QString &gameId) {
  ResolvedLaunchTarget result;
  const QString cleanRoot = QDir::cleanPath(installDir);
  if (cleanRoot.isEmpty() || !QDir(cleanRoot).exists()) {
    return result;
  }

  // 1. Prefer canonical GOG metadata files (goggame-<id>.info or goggame-*.info)
  QStringList infoFiles;
  const QStringList searchRoots = {cleanRoot,
                                   cleanRoot + QStringLiteral("/app")};
  for (const QString &dirPath : searchRoots) {
    QDir d(dirPath);
    if (!d.exists())
      continue;
    if (!gameId.isEmpty()) {
      const QString exact =
          d.filePath(QStringLiteral("goggame-%1.info").arg(gameId));
      if (QFileInfo::exists(exact))
        infoFiles.prepend(exact);
    }
    const QStringList matches =
        d.entryList({QStringLiteral("goggame-*.info")}, QDir::Files);
    for (const QString &m : matches) {
      const QString full = d.filePath(m);
      if (!infoFiles.contains(full))
        infoFiles.append(full);
    }
  }

  for (const QString &infoPath : infoFiles) {
    QFile f(infoPath);
    if (!f.open(QIODevice::ReadOnly))
      continue;
    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    const QJsonArray tasks = obj.value(QStringLiteral("playTasks")).toArray();
    const QString infoDir = QFileInfo(infoPath).absolutePath();

    auto resolveTask = [&](const QJsonObject &t) -> bool {
      if (t.value(QStringLiteral("type")).toString() !=
          QLatin1String("FileTask")) {
        return false;
      }
      QString relPath = t.value(QStringLiteral("path")).toString().trimmed();
      relPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
      if (relPath.isEmpty())
        return false;
      QString candidate = QDir::cleanPath(infoDir + QLatin1Char('/') + relPath);
      if (!QFileInfo::exists(candidate) || !QFileInfo(candidate).isFile()) {
        candidate = QDir::cleanPath(cleanRoot + QLatin1Char('/') + relPath);
      }
      if (!QFileInfo::exists(candidate) || !QFileInfo(candidate).isFile()) {
        return false;
      }
      result.executablePath = candidate;
      QString relWork =
          t.value(QStringLiteral("workingDir")).toString().trimmed();
      relWork.replace(QLatin1Char('\\'), QLatin1Char('/'));
      if (!relWork.isEmpty()) {
        const QString wCand =
            QDir::cleanPath(infoDir + QLatin1Char('/') + relWork);
        if (QDir(wCand).exists()) {
          result.workingDirectory = wCand;
        }
      }
      if (result.workingDirectory.isEmpty()) {
        result.workingDirectory = QFileInfo(candidate).absolutePath();
      }
      return true;
    };

    // Pass 1: primary FileTask
    for (const QJsonValue &tv : tasks) {
      const QJsonObject t = tv.toObject();
      if (t.value(QStringLiteral("isPrimary")).toBool(false) && resolveTask(t))
        return result;
    }
    // Pass 2: first non-hidden FileTask
    for (const QJsonValue &tv : tasks) {
      const QJsonObject t = tv.toObject();
      if (!t.value(QStringLiteral("isHidden")).toBool(false) && resolveTask(t))
        return result;
    }
  }

  // 2. Fallback: scan extracted tree for best non-utility .exe
  static const QStringList kSkipDirs = {
      QStringLiteral(".installers"), QStringLiteral("tmp"),
      QStringLiteral("__redist"),    QStringLiteral("_commonredist"),
      QStringLiteral("redist"),      QStringLiteral("directx"),
      QStringLiteral("support"),     QStringLiteral("galaxy")};
  static const QStringList kSkipExePrefixes = {
      QStringLiteral("unins"),       QStringLiteral("dxsetup"),
      QStringLiteral("vcredist"),    QStringLiteral("vc_redist"),
      QStringLiteral("dotnet"),      QStringLiteral("crash"),
      QStringLiteral("unitycrash"),  QStringLiteral("ue4prereq"),
      QStringLiteral("ueprereq"),    QStringLiteral("physx"),
      QStringLiteral("openal"),      QStringLiteral("setup"),
      QStringLiteral("redist"),      QStringLiteral("language_setup"),
      QStringLiteral("gog_"),        QStringLiteral("galaxy")};

  QString bestExe;
  int bestDepth = 999;
  qint64 bestSize = -1;
  QDirIterator it(cleanRoot, {QStringLiteral("*.exe")},
                  QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString path = it.next();
    const QString rel = QDir(cleanRoot).relativeFilePath(path);
    const QStringList segments = rel.split(QLatin1Char('/'));
    bool skip = false;
    for (int i = 0; i < segments.size() - 1; ++i) {
      if (kSkipDirs.contains(segments.at(i).toLower())) {
        skip = true;
        break;
      }
    }
    if (skip)
      continue;
    const QString baseLower = QFileInfo(path).baseName().toLower();
    for (const QString &pref : kSkipExePrefixes) {
      if (baseLower.startsWith(pref)) {
        skip = true;
        break;
      }
    }
    if (skip)
      continue;

    const int depth = segments.size();
    const qint64 sz = QFileInfo(path).size();
    if (bestExe.isEmpty() || depth < bestDepth ||
        (depth == bestDepth && sz > bestSize)) {
      bestExe = path;
      bestDepth = depth;
      bestSize = sz;
    }
  }
  if (!bestExe.isEmpty()) {
    result.executablePath = bestExe;
    result.workingDirectory = QFileInfo(bestExe).absolutePath();
  }
  return result;
}

GogService::ResolvedLaunchTarget
GogService::findGogLinuxExecutable(const QString &installDir) {
  ResolvedLaunchTarget result;
  const QString cleanRoot = QDir::cleanPath(installDir);
  if (cleanRoot.isEmpty() || !QDir(cleanRoot).exists()) {
    return result;
  }
  const QStringList candidates = {
      cleanRoot + QStringLiteral("/data/noarch/start.sh"),
      cleanRoot + QStringLiteral("/start.sh")};
  for (const QString &cand : candidates) {
    if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
      result.executablePath = QDir::cleanPath(cand);
      result.workingDirectory = QFileInfo(result.executablePath).absolutePath();
      return result;
    }
  }
  return result;
}

void GogService::cleanupCancelledInstallDir(const QString &installDir) {
  const QString cleanDir = QDir::cleanPath(installDir.trimmed());
  const QString homeClean = QDir::cleanPath(QDir::homePath());
  if (cleanDir.isEmpty() || cleanDir == QLatin1String("/") ||
      cleanDir == homeClean || !QDir(cleanDir).exists()) {
    return;
  }
  const QString installerDir = cleanDir + QStringLiteral("/.installers");
  if (QDir(installerDir).exists()) {
    QDir(installerDir).removeRecursively();
  }
  QDir dir(cleanDir);
  if (dir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty()) {
    QDir().rmdir(cleanDir);
  }
}

void GogService::openLoginInBrowser() {
  QDesktopServices::openUrl(QUrl(loginUrl()));
}

void GogService::loadAuthSession() {
  const QByteArray raw =
      SecretStore::loadSecret(QLatin1String(kGogSecretKey), authFilePath())
          .toUtf8();
  if (raw.isEmpty())
    return;

  const QJsonObject obj = QJsonDocument::fromJson(raw).object();
  m_accessToken = obj.value(QStringLiteral("access_token")).toString();
  m_refreshToken = obj.value(QStringLiteral("refresh_token")).toString();
  m_userId = obj.value(QStringLiteral("user_id")).toString();
  m_accountDisplayName = obj.value(QStringLiteral("display_name")).toString();
  m_expiresAtEpoch =
      obj.value(QStringLiteral("expires_at")).toVariant().toLongLong();
  m_isSignedIn = !m_refreshToken.isEmpty();
}

void GogService::saveAuthSession() {
  QJsonObject obj;
  obj[QStringLiteral("access_token")] = m_accessToken;
  obj[QStringLiteral("refresh_token")] = m_refreshToken;
  obj[QStringLiteral("user_id")] = m_userId;
  obj[QStringLiteral("display_name")] = m_accountDisplayName;
  obj[QStringLiteral("expires_at")] = m_expiresAtEpoch;
  const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);

  SecretStore::saveSecret(QLatin1String(kGogSecretKey),
                          QString::fromUtf8(bytes), authFilePath());
}

void GogService::clearAuthSession() {
  m_accessToken.clear();
  m_refreshToken.clear();
  m_userId.clear();
  m_accountDisplayName.clear();
  m_expiresAtEpoch = 0;
  m_isSignedIn = false;
  SecretStore::deleteSecret(QLatin1String(kGogSecretKey), authFilePath());
}

void GogService::signInWithAuthCode(const QString &rawInput) {
  const QString code = extractAuthCode(rawInput);
  if (code.isEmpty()) {
    m_authError = QStringLiteral(
        "Please paste the GOG redirect URL or authorization code.");
    emit authStateChanged();
    return;
  }

  m_isSigningIn = true;
  m_authError.clear();
  emit authStateChanged();

  const QByteArray encodedRedirect =
      QUrl::toPercentEncoding(QLatin1String(kGogRedirectUri));
  const QByteArray encodedCode = QUrl::toPercentEncoding(code);
  const QString tokenUrlStr =
      QStringLiteral("https://auth.gog.com/"
                     "token?client_id=%1&client_secret=%2&grant_type="
                     "authorization_code&code=%3&redirect_uri=%4")
          .arg(QLatin1String(kGogClientId), QLatin1String(kGogClientSecret),
               QString::fromLatin1(encodedCode),
               QString::fromLatin1(encodedRedirect));
  const QUrl url(tokenUrlStr, QUrl::StrictMode);

  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::UserAgentHeader, QLatin1String(kGogUserAgent));
  QNetworkReply *reply = m_nam->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply]() {
    reply->deleteLater();
    m_isSigningIn = false;
    const QByteArray body = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
      const QJsonObject errObj = QJsonDocument::fromJson(body).object();
      const QString desc = errObj.value(QStringLiteral("error_description"))
                               .toString()
                               .trimmed();
      m_authError =
          !desc.isEmpty()
              ? desc
              : QStringLiteral("Sign-in failed. Check the code and try again.");
      emit authStateChanged();
      return;
    }
    const QJsonObject obj = QJsonDocument::fromJson(body).object();
    const QString access = obj.value(QStringLiteral("access_token")).toString();
    const QString refresh =
        obj.value(QStringLiteral("refresh_token")).toString();
    if (access.isEmpty() || refresh.isEmpty()) {
      m_authError = QStringLiteral("Invalid token response from GOG.");
      emit authStateChanged();
      return;
    }
    m_accessToken = access;
    m_refreshToken = refresh;
    m_userId = obj.value(QStringLiteral("user_id")).toString();
    const qint64 expiresIn =
        obj.value(QStringLiteral("expires_in")).toInt(3600);
    m_expiresAtEpoch = QDateTime::currentSecsSinceEpoch() + expiresIn - 60;
    m_isSignedIn = true;
    saveAuthSession();
    emit authStateChanged();
    fetchUserDisplayName();
    syncLibrary();
  });
}

void GogService::signOut() {
  clearAuthSession();
  m_authError.clear();
  m_lastAutoTriedCode.clear();
  m_detailQueue.clear();
  m_catalogMetaQueue.clear();
  m_queuedCatalogMeta.clear();
  m_artworkQueue.clear();
  m_queuedArtworkKeys.clear();
  emit authStateChanged();
  emit libraryUpdated();
}

void GogService::ensureValidToken(std::function<void(bool ok)> callback) {
  if (!m_isSignedIn || m_refreshToken.isEmpty()) {
    if (callback)
      callback(false);
    return;
  }
  if (!m_accessToken.isEmpty() &&
      QDateTime::currentSecsSinceEpoch() < m_expiresAtEpoch) {
    if (callback)
      callback(true);
    return;
  }
  if (callback)
    m_pendingRefreshCallbacks.append(std::move(callback));
  if (m_isRefreshingToken)
    return;
  m_isRefreshingToken = true;

  QUrl url(QStringLiteral("https://auth.gog.com/token"));
  QUrlQuery q;
  q.addQueryItem(QStringLiteral("client_id"), QLatin1String(kGogClientId));
  q.addQueryItem(QStringLiteral("client_secret"),
                 QLatin1String(kGogClientSecret));
  q.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
  q.addQueryItem(QStringLiteral("refresh_token"), m_refreshToken);
  url.setQuery(q);

  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::UserAgentHeader, QLatin1String(kGogUserAgent));
  QNetworkReply *reply = m_nam->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply]() {
    reply->deleteLater();
    m_isRefreshingToken = false;
    bool ok = false;
    if (reply->error() == QNetworkReply::NoError) {
      const QJsonObject obj =
          QJsonDocument::fromJson(reply->readAll()).object();
      const QString access =
          obj.value(QStringLiteral("access_token")).toString();
      if (!access.isEmpty()) {
        m_accessToken = access;
        const QString newRefresh =
            obj.value(QStringLiteral("refresh_token")).toString();
        if (!newRefresh.isEmpty())
          m_refreshToken = newRefresh;
        const qint64 expiresIn =
            obj.value(QStringLiteral("expires_in")).toInt(3600);
        m_expiresAtEpoch = QDateTime::currentSecsSinceEpoch() + expiresIn - 60;
        saveAuthSession();
        ok = true;
      }
    }
    const auto cbs = m_pendingRefreshCallbacks;
    m_pendingRefreshCallbacks.clear();
    for (const auto &cb : cbs) {
      if (cb)
        cb(ok);
    }
  });
}

void GogService::fetchUserDisplayName() {
  ensureValidToken([this](bool ok) {
    if (!ok)
      return;
    QNetworkRequest req(
        QUrl(QStringLiteral("https://embed.gog.com/userData.json")));
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
      reply->deleteLater();
      if (reply->error() != QNetworkReply::NoError)
        return;
      const QJsonObject obj =
          QJsonDocument::fromJson(reply->readAll()).object();
      const QString name =
          obj.value(QStringLiteral("username")).toString().trimmed();
      if (!name.isEmpty()) {
        m_accountDisplayName = name;
        saveAuthSession();
        emit authStateChanged();
      }
    });
  });
}

void GogService::syncLibrary() {
  if (!m_isSignedIn || m_isSyncing)
    return;
  m_isSyncing = true;
  emit syncingChanged();

  ensureValidToken([this](bool ok) {
    if (!ok) {
      m_isSyncing = false;
      emit syncingChanged();
      emit operationStatus(
          QStringLiteral("GOG session expired. Please sign in again."), true);
      return;
    }
    if (m_accountDisplayName.isEmpty()) {
      fetchUserDisplayName();
    }
    QNetworkRequest req(
        QUrl(QStringLiteral("https://embed.gog.com/user/data/games")));
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
      reply->deleteLater();
      if (reply->error() != QNetworkReply::NoError) {
        m_isSyncing = false;
        emit syncingChanged();
        emit operationStatus(QStringLiteral("Failed to sync GOG library: %1")
                                 .arg(reply->errorString()),
                             true);
        return;
      }
      const QJsonObject obj =
          QJsonDocument::fromJson(reply->readAll()).object();
      const QJsonArray owned = obj.value(QStringLiteral("owned")).toArray();
      const qint64 now = QDateTime::currentSecsSinceEpoch();

      QList<GogLibraryItem> toSave;
      for (const QJsonValue &v : owned) {
        const QString gid = QString::number(v.toVariant().toLongLong());
        if (gid.isEmpty() || gid == QLatin1String("0"))
          continue;
        auto existing = m_db->getGogLibraryItem(gid);
        if (existing.has_value()) {
          if (existing->title.startsWith(QLatin1String("GOG Game "))) {
            if (!m_detailQueue.contains(gid) &&
                !m_activeDetails.contains(gid)) {
              m_detailQueue.enqueue(gid);
            }
          }
          if (existing->coverUrl.isEmpty() || existing->storeUrl.isEmpty() ||
              existing->bannerUrl.isEmpty()) {
            queueCatalogMeta(gid);
          } else if (autoFetchArtworkEnabled()) {
            if (existing->coverPath.isEmpty() ||
                !QFileInfo::exists(existing->coverPath)) {
              requestCoverArtwork(gid);
            }
            if (!existing->bannerUrl.isEmpty() &&
                (existing->bannerPath.isEmpty() ||
                 !QFileInfo::exists(existing->bannerPath))) {
              requestBannerArtwork(gid);
            }
          }
          continue;
        }
        GogLibraryItem item;
        item.gameId = gid;
        item.title = QStringLiteral("GOG Game %1").arg(gid);
        item.hasWindowsBuild = false;
        item.hasLinuxBuild = false;
        item.lastSynced = now;
        toSave.append(item);
        m_detailQueue.enqueue(gid);
      }
      if (!toSave.isEmpty()) {
        m_db->saveGogLibraryItems(toSave);
      }
      emit libraryUpdated();
      if (m_detailQueue.isEmpty() && m_activeDetails.isEmpty()) {
        m_isSyncing = false;
        emit syncingChanged();
      } else {
        pumpDetailQueue();
      }
    });
  });
}

void GogService::pumpDetailQueue() {
  while (m_activeDetails.size() < kMaxDetailWorkers &&
         !m_detailQueue.isEmpty()) {
    const QString gid = m_detailQueue.dequeue();
    if (m_activeDetails.contains(gid))
      continue;
    m_activeDetails.insert(gid);
    fetchGameDetails(gid);
  }
  if (m_activeDetails.isEmpty() && m_detailQueue.isEmpty() && m_isSyncing) {
    m_isSyncing = false;
    emit syncingChanged();
  }
}

void GogService::fetchGameDetails(const QString &gameId) {
  ensureValidToken([this, gameId](bool ok) {
    if (!ok) {
      m_activeDetails.remove(gameId);
      pumpDetailQueue();
      return;
    }
    const QUrl url(
        QStringLiteral("https://embed.gog.com/account/gameDetails/%1.json")
            .arg(gameId));
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, gameId]() {
      reply->deleteLater();
      m_activeDetails.remove(gameId);
      if (reply->error() == QNetworkReply::NoError) {
        const QJsonObject obj =
            QJsonDocument::fromJson(reply->readAll()).object();
        GogLibraryItem item =
            m_db->getGogLibraryItem(gameId).value_or(GogLibraryItem{});
        item.gameId = gameId;
        const QString title =
            obj.value(QStringLiteral("title")).toString().trimmed();
        if (!title.isEmpty())
          item.title = title;
        const QString slug =
            obj.value(QStringLiteral("slug")).toString().trimmed();
        if (!slug.isEmpty())
          item.slug = slug;
        const QString gameUrl =
            obj.value(QStringLiteral("url")).toString().trimmed();
        if (!gameUrl.isEmpty()) {
          item.storeUrl =
              gameUrl.startsWith(QLatin1String("http"))
                  ? gameUrl
                  : (QStringLiteral("https://www.gog.com") + gameUrl);
        }

        // Parse available Windows / Linux installers & approximate sizes
        bool hasWin = false;
        bool hasLin = false;
        qint64 winBytes = 0;
        qint64 linBytes = 0;
        const QJsonArray downloads =
            obj.value(QStringLiteral("downloads")).toArray();
        for (const QJsonValue &langEntry : downloads) {
          const QJsonArray pair = langEntry.toArray();
          if (pair.size() < 2)
            continue;
          const QJsonObject osObj = pair.at(1).toObject();
          if (osObj.contains(QStringLiteral("windows"))) {
            const QJsonArray winArr =
                osObj.value(QStringLiteral("windows")).toArray();
            if (!winArr.isEmpty())
              hasWin = true;
            qint64 sum = 0;
            for (const QJsonValue &wv : winArr) {
              const QString sz =
                  wv.toObject().value(QStringLiteral("size")).toString();
              static const QRegularExpression szRe(
                  QStringLiteral("([0-9.]+)\\s*(GB|MB|KB|B)"));
              const auto m = szRe.match(sz.toUpper());
              if (m.hasMatch()) {
                const double val = m.captured(1).toDouble();
                const QString unit = m.captured(2);
                if (unit == QLatin1String("GB"))
                  sum += static_cast<qint64>(val * 1024.0 * 1024.0 * 1024.0);
                else if (unit == QLatin1String("MB"))
                  sum += static_cast<qint64>(val * 1024.0 * 1024.0);
                else if (unit == QLatin1String("KB"))
                  sum += static_cast<qint64>(val * 1024.0);
                else
                  sum += static_cast<qint64>(val);
              }
            }
            if (sum > winBytes)
              winBytes = sum;
          }
          if (osObj.contains(QStringLiteral("linux"))) {
            const QJsonArray linArr =
                osObj.value(QStringLiteral("linux")).toArray();
            if (!linArr.isEmpty())
              hasLin = true;
            qint64 sum = 0;
            for (const QJsonValue &lv : linArr) {
              const QString sz =
                  lv.toObject().value(QStringLiteral("size")).toString();
              static const QRegularExpression szRe(
                  QStringLiteral("([0-9.]+)\\s*(GB|MB|KB|B)"));
              const auto m = szRe.match(sz.toUpper());
              if (m.hasMatch()) {
                const double val = m.captured(1).toDouble();
                const QString unit = m.captured(2);
                if (unit == QLatin1String("GB"))
                  sum += static_cast<qint64>(val * 1024.0 * 1024.0 * 1024.0);
                else if (unit == QLatin1String("MB"))
                  sum += static_cast<qint64>(val * 1024.0 * 1024.0);
                else if (unit == QLatin1String("KB"))
                  sum += static_cast<qint64>(val * 1024.0);
                else
                  sum += static_cast<qint64>(val);
              }
            }
            if (sum > linBytes)
              linBytes = sum;
          }
        }
        item.hasWindowsBuild = hasWin || !hasLin;
        item.hasLinuxBuild = hasLin;
        item.windowsSize = winBytes;
        item.linuxSize = linBytes;
        item.lastSynced = QDateTime::currentSecsSinceEpoch();
        m_db->saveGogLibraryItem(item);
        m_model->notifyItemChanged(gameId);
      }
      queueCatalogMeta(gameId);
      pumpDetailQueue();
    });
  });
}

void GogService::queueCatalogMeta(const QString &gameId) {
  if (gameId.isEmpty() || m_queuedCatalogMeta.contains(gameId) ||
      m_activeCatalogMeta.contains(gameId)) {
    return;
  }
  m_queuedCatalogMeta.insert(gameId);
  m_catalogMetaQueue.enqueue(gameId);
  pumpCatalogMetaQueue();
}

void GogService::pumpCatalogMetaQueue() {
  while (m_activeCatalogMeta.size() < kMaxCatalogMetaWorkers &&
         !m_catalogMetaQueue.isEmpty()) {
    const QString gid = m_catalogMetaQueue.dequeue();
    m_queuedCatalogMeta.remove(gid);
    if (m_activeCatalogMeta.contains(gid))
      continue;
    m_activeCatalogMeta.insert(gid);
    fetchGameCatalogMeta(gid);
  }
}

void GogService::fetchGameCatalogMeta(const QString &gameId) {
  const QUrl url(QStringLiteral("https://api.gog.com/v2/games/%1").arg(gameId));
  QNetworkRequest req(url);
  req.setHeader(QNetworkRequest::UserAgentHeader, QLatin1String(kGogUserAgent));
  QNetworkReply *reply = m_nam->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply, gameId]() {
    reply->deleteLater();
    m_activeCatalogMeta.remove(gameId);
    if (reply->error() != QNetworkReply::NoError) {
      pumpCatalogMetaQueue();
      return;
    }
    const QJsonObject root = QJsonDocument::fromJson(reply->readAll()).object();
    auto opt = m_db->getGogLibraryItem(gameId);
    if (!opt.has_value()) {
      pumpCatalogMetaQueue();
      return;
    }
    GogLibraryItem item = *opt;

    const QJsonObject links = root.value(QStringLiteral("_links")).toObject();
    const QString boxArt = links.value(QStringLiteral("boxArtImage"))
                               .toObject()
                               .value(QStringLiteral("href"))
                               .toString()
                               .trimmed();
    const QString galaxyBg =
        links.value(QStringLiteral("galaxyBackgroundImage"))
            .toObject()
            .value(QStringLiteral("href"))
            .toString()
            .trimmed();
    const QJsonObject embedded = root.value(QStringLiteral("_embedded")).toObject();
    QString screenshotBg;
    const QJsonArray screenshots =
        embedded.value(QStringLiteral("screenshots")).toArray();
    if (!screenshots.isEmpty()) {
      const QString selfHref = screenshots.at(0)
                                   .toObject()
                                   .value(QStringLiteral("_links"))
                                   .toObject()
                                   .value(QStringLiteral("self"))
                                   .toObject()
                                   .value(QStringLiteral("href"))
                                   .toString()
                                   .trimmed();
      if (!selfHref.isEmpty()) {
        screenshotBg = selfHref;
        screenshotBg.replace(QStringLiteral("{formatter}"),
                             QStringLiteral("1600"));
      }
    }
    const QString bgArt = !galaxyBg.isEmpty()
                              ? galaxyBg
                              : (!screenshotBg.isEmpty()
                                     ? screenshotBg
                                     : links
                                           .value(
                                               QStringLiteral("backgroundImage"))
                                           .toObject()
                                           .value(QStringLiteral("href"))
                                           .toString()
                                           .trimmed());
    const QString storeHref = links.value(QStringLiteral("store"))
                                  .toObject()
                                  .value(QStringLiteral("href"))
                                  .toString()
                                  .trimmed();
    if (!boxArt.isEmpty())
      item.coverUrl = boxArt;
    if (!bgArt.isEmpty())
      item.bannerUrl = bgArt;
    if (!storeHref.isEmpty())
      item.storeUrl = storeHref;

    // Strip HTML from description for clean display
    QString desc = root.value(QStringLiteral("description")).toString();
    static const QRegularExpression htmlTagRe(QStringLiteral("<[^>]*>"));
    desc.remove(htmlTagRe);
    desc = desc.simplified();
    if (!desc.isEmpty())
      item.description = desc.left(800);

    const QJsonObject prod =
        embedded.value(QStringLiteral("product")).toObject();
    const QString prodTitle =
        prod.value(QStringLiteral("title")).toString().trimmed();
    if (!prodTitle.isEmpty() &&
        item.title.startsWith(QLatin1String("GOG Game ")))
      item.title = prodTitle;

    // Always save coverUrl/bannerUrl/storeUrl via targeted update so we don't
    // clobber sizes
    m_db->saveGogLibraryItem(item);
    m_model->notifyItemChanged(
        gameId,
        {GogLibraryModel::CoverPathRole, GogLibraryModel::HasCoverUrlRole,
         GogLibraryModel::BannerPathRole, GogLibraryModel::StoreUrlRole,
         GogLibraryModel::DescriptionRole, GogLibraryModel::TitleRole});
    if (autoFetchArtworkEnabled()) {
      if (!item.coverUrl.isEmpty() &&
          (item.coverPath.isEmpty() || !QFileInfo::exists(item.coverPath))) {
        requestCoverArtwork(gameId);
      }
      if (!item.bannerUrl.isEmpty() &&
          (item.bannerPath.isEmpty() || !QFileInfo::exists(item.bannerPath))) {
        requestBannerArtwork(gameId);
      }
    }
    pumpCatalogMetaQueue();
  });
}

void GogService::requestCoverArtwork(const QString &gameId) {
  queueArtwork(gameId, false);
}

void GogService::requestBannerArtwork(const QString &gameId) {
  queueArtwork(gameId, true);
}

void GogService::resetCachedArtworkState() {
  m_artworkQueue.clear();
  m_queuedArtworkKeys.clear();
  m_failedArtworkKeys.clear();
  emit libraryUpdated();
}

void GogService::queueArtwork(const QString &gameId, bool isBanner) {
  if (gameId.isEmpty())
    return;
  const QString key =
      (isBanner ? QStringLiteral("b:") : QStringLiteral("c:")) + gameId;
  if (m_failedArtworkKeys.contains(key) || m_activeArtworkKeys.contains(key) ||
      m_queuedArtworkKeys.contains(key)) {
    return;
  }
  m_queuedArtworkKeys.insert(key);
  m_artworkQueue.enqueue(ArtworkTask{gameId, isBanner});
  pumpArtworkQueue();
}

void GogService::pumpArtworkQueue() {
  while (m_activeArtworkKeys.size() < kMaxArtworkWorkers &&
         !m_artworkQueue.isEmpty()) {
    const ArtworkTask task = m_artworkQueue.dequeue();
    const QString gid = task.gameId;
    const bool isBanner = task.isBanner;
    const QString key =
        (isBanner ? QStringLiteral("b:") : QStringLiteral("c:")) + gid;
    m_queuedArtworkKeys.remove(key);

    auto itemOpt = m_db->getGogLibraryItem(gid);
    if (!itemOpt.has_value())
      continue;
    const QString url = isBanner ? itemOpt->bannerUrl : itemOpt->coverUrl;
    if (url.isEmpty())
      continue;

    const QString dir = artworkDirForGame(gid);
    const QString outPath =
        dir + (isBanner ? QStringLiteral("/banner.jpg")
                        : QStringLiteral("/cover.jpg"));
    const int role =
        isBanner ? GogLibraryModel::BannerPathRole : GogLibraryModel::CoverPathRole;
    if (QFileInfo::exists(outPath)) {
      m_db->updateGogLibraryArtwork(gid, isBanner ? QString() : outPath,
                                    isBanner ? outPath : QString());
      m_model->notifyItemChanged(gid, {role});
      continue;
    }

    m_activeArtworkKeys.insert(key);
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, gid, key, isBanner, role, dir, outPath]() {
              reply->deleteLater();
              m_activeArtworkKeys.remove(key);
              if (reply->error() == QNetworkReply::NoError) {
                const QByteArray data = reply->readAll();
                if (!data.isEmpty()) {
                  QDir().mkpath(dir);
                  QFile f(outPath);
                  if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    f.write(data);
                    f.close();
                    m_db->updateGogLibraryArtwork(
                        gid, isBanner ? QString() : outPath,
                        isBanner ? outPath : QString());
                    m_model->notifyItemChanged(gid, {role});
                  }
                }
              } else {
                m_failedArtworkKeys.insert(key);
              }
              pumpArtworkQueue();
            });
  }
}

void GogService::setGameHidden(const QString &gameId, bool hidden) {
  if (m_db->setGogLibraryItemHidden(gameId, hidden)) {
    emit libraryUpdated();
  }
}

void GogService::openStorePage(const QString &gameId) {
  auto opt = m_db->getGogLibraryItem(gameId);
  if (!opt.has_value())
    return;
  const QString url = opt->effectiveStoreUrl();
  if (!url.isEmpty()) {
    QDesktopServices::openUrl(QUrl(url));
  } else {
    emit operationStatus(
        QStringLiteral("No store page URL available for this game yet."), true);
  }
}

QVariantMap GogService::getGameItem(const QString &gameId) const {
  auto opt = m_db->getGogLibraryItem(gameId);
  if (!opt.has_value())
    return QVariantMap();
  auto installed = m_db->getGameByGogId(gameId);
  return opt->toVariantMap(installed.has_value(),
                           installed.has_value() ? installed->id : QString());
}

QVariantMap GogService::getDownloadState(const QString &gameId) const {
  QVariantMap m;
  if (m_activeDownloads.contains(gameId)) {
    const auto &dl = m_activeDownloads[gameId];
    m[QStringLiteral("isDownloading")] = true;
    m[QStringLiteral("progress")] = dl.progress;
    m[QStringLiteral("speedText")] = dl.speedText;
    m[QStringLiteral("eta")] = dl.eta;
    m[QStringLiteral("downloadedSizeStr")] = dl.downloadedSizeStr;
    m[QStringLiteral("totalSizeStr")] = dl.totalSizeStr;
    m[QStringLiteral("isPaused")] = dl.isPaused;
    m[QStringLiteral("isQueued")] = dl.isQueued;
    m[QStringLiteral("platform")] = dl.platform;
  } else {
    m[QStringLiteral("isDownloading")] = false;
    m[QStringLiteral("progress")] = 0.0;
    m[QStringLiteral("speedText")] = QString();
    m[QStringLiteral("eta")] = QString();
    m[QStringLiteral("downloadedSizeStr")] = QString();
    m[QStringLiteral("totalSizeStr")] = QString();
    m[QStringLiteral("isPaused")] = false;
    m[QStringLiteral("isQueued")] = false;
    m[QStringLiteral("platform")] = QString();
  }
  return m;
}

void GogService::installGame(const QString &gameId, const QString &platform,
                             const QString &installDir,
                             const QString &runnerId,
                             const QString &prefixMode,
                             const QString &customPrefixName,
                             const QString &customPrefixLocation,
                             const QString &prefixArch) {
  const QString chosenPlatform = (platform.toLower() == QLatin1String("linux"))
                                     ? QStringLiteral("linux")
                                     : QStringLiteral("windows");

  ensureValidToken([this, gameId, chosenPlatform, installDir, runnerId,
                    prefixMode, customPrefixName, customPrefixLocation,
                    prefixArch](bool ok) {
    if (!ok) {
      emit operationStatus(QStringLiteral("Please sign in to GOG first."),
                           true);
      return;
    }
    const QUrl url(
        QStringLiteral("https://embed.gog.com/account/gameDetails/%1.json")
            .arg(gameId));
    QNetworkRequest req(url);
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    QNetworkReply *reply = m_nam->get(req);
    connect(
        reply, &QNetworkReply::finished, this,
        [this, reply, gameId, chosenPlatform, installDir, runnerId, prefixMode,
         customPrefixName, customPrefixLocation, prefixArch]() {
          reply->deleteLater();
          if (reply->error() != QNetworkReply::NoError) {
            emit operationStatus(
                QStringLiteral("Failed to fetch GOG installer info: %1")
                    .arg(reply->errorString()),
                true);
            return;
          }
          const QJsonObject obj =
              QJsonDocument::fromJson(reply->readAll()).object();
          const QString title = obj.value(QStringLiteral("title"))
                                    .toString(QStringLiteral("GOG Game"));
          QJsonArray selectedBuilds;
          const QJsonArray downloads =
              obj.value(QStringLiteral("downloads")).toArray();
          for (const QJsonValue &langEntry : downloads) {
            const QJsonArray pair = langEntry.toArray();
            if (pair.size() < 2)
              continue;
            const QJsonObject osObj = pair.at(1).toObject();
            const QJsonArray builds = osObj.value(chosenPlatform).toArray();
            if (!builds.isEmpty()) {
              selectedBuilds = builds;
              break;
            }
          }
          if (selectedBuilds.isEmpty()) {
            emit operationStatus(QStringLiteral("No %1 installer found for %2.")
                                     .arg(chosenPlatform, title),
                                 true);
            return;
          }
          const QString defaultBase =
              (m_settings &&
               !m_settings->defaultGogInstallLocation().trimmed().isEmpty())
                  ? m_settings->defaultGogInstallLocation().trimmed()
                  : (QDir::homePath() + QStringLiteral("/Games/GOG"));
          const QString safeFolder = sanitizeDirName(
              title, QStringLiteral("GOG_%1").arg(gameId));
          const QString destDir = !installDir.trimmed().isEmpty()
                                      ? QDir::cleanPath(installDir.trimmed())
                                      : (defaultBase + QLatin1Char('/') +
                                         safeFolder);
          QQueue<PendingPart> queue;
          for (int i = 0; i < selectedBuilds.size(); ++i) {
            const QJsonObject bObj = selectedBuilds.at(i).toObject();
            QString manualUrl =
                bObj.value(QStringLiteral("manualUrl")).toString();
            if (manualUrl.isEmpty())
              continue;
            if (!manualUrl.startsWith(QLatin1String("http"))) {
              manualUrl = QStringLiteral("https://www.gog.com") + manualUrl;
            }
            const QString fallbackFilename =
                (chosenPlatform == QLatin1String("linux"))
                    ? ((i == 0)
                           ? QStringLiteral("gog_%1_linux.sh").arg(gameId)
                           : QStringLiteral("gog_%1_linux-%2.sh")
                                 .arg(gameId, QString::number(i)))
                    : ((i == 0)
                           ? QStringLiteral("gog_%1_setup.exe").arg(gameId)
                           : QStringLiteral("gog_%1_setup-%2.bin")
                                 .arg(gameId, QString::number(i)));
            PendingPart p;
            p.partIndex = i;
            p.title = title;
            p.platform = chosenPlatform;
            p.manualUrl = manualUrl;
            p.fallbackFilename = fallbackFilename;
            p.installDir = destDir;
            p.runnerId = runnerId;
            p.prefixMode = prefixMode;
            p.customPrefixName = customPrefixName;
            p.customPrefixLocation = customPrefixLocation;
            p.prefixArch = prefixArch;
            p.registerWhenDone = (i == selectedBuilds.size() - 1);
            queue.enqueue(p);
          }
          if (!queue.isEmpty()) {
            m_primaryInstallerPath.remove(gameId);
            m_pendingParts.insert(gameId, queue);
            downloadNextPart(gameId);
          }
        });
  });
}

void GogService::downloadNextPart(const QString &gameId) {
  if (!m_pendingParts.contains(gameId) || m_pendingParts[gameId].isEmpty()) {
    m_pendingParts.remove(gameId);
    return;
  }
  const PendingPart part = m_pendingParts[gameId].dequeue();
  resolveCdnUrlAndDownload(gameId, part);
}

void GogService::resolveCdnUrlAndDownload(const QString &gameId,
                                          const PendingPart &part) {
  ensureValidToken([this, gameId, part](bool ok) {
    if (!ok) {
      m_pendingParts.remove(gameId);
      m_primaryInstallerPath.remove(gameId);
      emit operationStatus(
          QStringLiteral("GOG session expired while preparing download."),
          true);
      return;
    }
    QNetworkRequest req{QUrl(part.manualUrl)};
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QLatin1String(kGogUserAgent));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::ManualRedirectPolicy);

    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, gameId, part]() {
              reply->deleteLater();
              const QVariant locAttr = reply->attribute(
                  QNetworkRequest::RedirectionTargetAttribute);
              QString finalUrl = part.manualUrl;
              if (locAttr.isValid()) {
                const QUrl loc = locAttr.toUrl();
                finalUrl = loc.isRelative()
                               ? reply->url().resolved(loc).toString()
                               : loc.toString();
              } else if (reply->error() != QNetworkReply::NoError) {
                m_pendingParts.remove(gameId);
                m_primaryInstallerPath.remove(gameId);
                emit operationStatus(
                    QStringLiteral("Failed to resolve GOG download link: %1")
                        .arg(reply->errorString()),
                    true);
                return;
              }
              downloadInstallerForBuild(gameId, part, finalUrl);
            });
  });
}

void GogService::downloadInstallerForBuild(const QString &gameId,
                                           const PendingPart &part,
                                           const QString &downloadUrl) {
  const QString installerDir = part.installDir + QStringLiteral("/.installers");
  QDir().mkpath(installerDir);
  m_activeInstallDirs.insert(gameId, part.installDir);
  const QString filename =
      extractFilenameFromUrl(QUrl(downloadUrl), part.fallbackFilename);
  const QString destPath = installerDir + QLatin1Char('/') + filename;
  if (part.partIndex == 0 || !m_primaryInstallerPath.contains(gameId)) {
    m_primaryInstallerPath.insert(gameId, destPath);
  }
  if (!m_dlMgr) {
    QDesktopServices::openUrl(QUrl(downloadUrl));
    return;
  }

  const QString dlId = QStringLiteral("gog_%1_%2").arg(gameId, filename);
  const QString dlTitle = QStringLiteral("%1 (%2)").arg(
      part.title, part.platform == QLatin1String("linux")
                      ? QStringLiteral("Linux")
                      : QStringLiteral("Windows"));
  ActiveDownload ad;
  ad.downloadId = dlId;
  ad.platform = part.platform;
  m_activeDownloads.insert(gameId, ad);
  emit downloadStateChanged(gameId);
  if (part.partIndex == 0) {
    emit operationStatus(QStringLiteral("Started downloading %1").arg(dlTitle),
                         false);
  }

  m_dlMgr->enqueueDownload(
      dlId, dlTitle, QUrl(downloadUrl), destPath, QString(),
      [this, gameId, part, destPath](bool success, const QString &err) {
        if (!success) {
          m_activeDownloads.remove(gameId);
          m_pendingParts.remove(gameId);
          m_primaryInstallerPath.remove(gameId);
          m_activeInstallDirs.remove(gameId);
          emit downloadStateChanged(gameId);
          const bool wasCancelled =
              (err == QLatin1String("Download cancelled") ||
               err == QLatin1String("Cancelled"));
          if (wasCancelled) {
            cleanupCancelledInstallDir(part.installDir);
          }
          emit operationStatus(
              wasCancelled
                  ? QStringLiteral("Cancelled download for %1.").arg(part.title)
                  : QStringLiteral("GOG download failed: %1").arg(err),
              !wasCancelled);
          return;
        }
        if (part.platform == QLatin1String("linux")) {
          QFile f(destPath);
          f.setPermissions(f.permissions() | QFileDevice::ExeOwner |
                           QFileDevice::ExeUser);
        }
        if (m_pendingParts.contains(gameId) &&
            !m_pendingParts[gameId].isEmpty()) {
          downloadNextPart(gameId);
          return;
        }
        m_pendingParts.remove(gameId);
        const QString primaryInstaller =
            m_primaryInstallerPath.take(gameId);
        if (part.registerWhenDone) {
          extractAndRegisterGogGame(
              gameId, part,
              primaryInstaller.isEmpty() ? destPath : primaryInstaller);
        } else {
          m_activeDownloads.remove(gameId);
          emit downloadStateChanged(gameId);
          emit libraryUpdated();
        }
      },
      QString(), QStringLiteral("gog_installer"));
}

void GogService::extractAndRegisterGogGame(
    const QString &gameId, const PendingPart &part,
    const QString &primaryInstallerPath) {
  auto setExtractingState = [&]() {
    ActiveDownload ad = m_activeDownloads.value(gameId);
    ad.downloadId.clear();
    ad.platform = part.platform;
    ad.progress = 99.0;
    ad.speedText = QStringLiteral("Extracting…");
    ad.eta = QStringLiteral("Extracting…");
    ad.isPaused = false;
    ad.isQueued = false;
    m_activeDownloads.insert(gameId, ad);
    emit downloadStateChanged(gameId);
    emit operationStatus(QStringLiteral("Extracting %1…").arg(part.title),
                         false);
  };

  if (part.platform == QLatin1String("windows")) {
    const QString innoBin =
        QStandardPaths::findExecutable(QStringLiteral("innoextract"));
    if (innoBin.isEmpty()) {
      finalizeGogRegistration(
          gameId, part, primaryInstallerPath,
          QFileInfo(primaryInstallerPath).absolutePath(),
          QStringLiteral("Downloaded %1 installer — install 'innoextract' for "
                         "automatic extraction, or run it from Library.")
              .arg(part.title));
      return;
    }

    setExtractingState();
    auto *proc = new QProcess(this);
    m_activeExtractions.insert(gameId, proc);
    connect(
        proc, &QProcess::finished, this,
        [this, proc, gameId, part, primaryInstallerPath](
            int exitCode, QProcess::ExitStatus exitStatus) {
          const QString errOut =
              QString::fromUtf8(proc->readAllStandardError()).trimmed();
          m_activeExtractions.remove(gameId);
          proc->deleteLater();

          if (exitStatus == QProcess::NormalExit && exitCode == 0) {
            const ResolvedLaunchTarget target =
                findGogWindowsExecutable(part.installDir, gameId);
            if (!target.executablePath.isEmpty()) {
              QDir(part.installDir + QStringLiteral("/.installers"))
                  .removeRecursively();
              finalizeGogRegistration(
                  gameId, part, target.executablePath, target.workingDirectory,
                  QStringLiteral("Installed %1 (Windows) — added to Library.")
                      .arg(part.title));
              return;
            }
          }
          const QString reason =
              errOut.isEmpty()
                  ? QStringLiteral("Could not auto-extract %1 — registered "
                                   "installer in Library.")
                        .arg(part.title)
                  : QStringLiteral("Auto-extract failed for %1 (%2) — "
                                   "registered installer in Library.")
                        .arg(part.title, errOut.left(120));
          finalizeGogRegistration(
              gameId, part, primaryInstallerPath,
              QFileInfo(primaryInstallerPath).absolutePath(), reason, true);
        });
    proc->start(innoBin,
                {QStringLiteral("--extract"), QStringLiteral("--gog"),
                 QStringLiteral("--silent"), QStringLiteral("-d"),
                 part.installDir, primaryInstallerPath});
    return;
  }

  // Linux GOG MojoSetup .sh installer: extract zip payload cleanly so
  // data/noarch/start.sh is registered instead of re-running the installer.
  const QString unzipBin =
      QStandardPaths::findExecutable(QStringLiteral("unzip"));
  const QString sevenZipBin =
      unzipBin.isEmpty() ? QStandardPaths::findExecutable(QStringLiteral("7z"))
                         : QString();
  if (unzipBin.isEmpty() && sevenZipBin.isEmpty()) {
    finalizeGogRegistration(
        gameId, part, primaryInstallerPath,
        QFileInfo(primaryInstallerPath).absolutePath(),
        QStringLiteral("Downloaded %1 (Linux) — install 'unzip' for automatic "
                       "extraction, or run the installer from Library.")
            .arg(part.title));
    return;
  }

  setExtractingState();
  auto *proc = new QProcess(this);
  m_activeExtractions.insert(gameId, proc);
  const bool usingUnzip = !unzipBin.isEmpty();
  connect(
      proc, &QProcess::finished, this,
      [this, proc, gameId, part, primaryInstallerPath, usingUnzip](
          int exitCode, QProcess::ExitStatus exitStatus) {
        m_activeExtractions.remove(gameId);
        proc->deleteLater();

        // unzip legitimately exits with 1 on Makeself/MojoSetup .sh wrappers
        // due to the leading shell script bytes before the ZIP header.
        const bool okCode =
            exitStatus == QProcess::NormalExit &&
            (exitCode == 0 || (usingUnzip && exitCode == 1));
        if (okCode) {
          const ResolvedLaunchTarget target =
              findGogLinuxExecutable(part.installDir);
          if (!target.executablePath.isEmpty()) {
            QFile startFile(target.executablePath);
            startFile.setPermissions(startFile.permissions() |
                                     QFileDevice::ExeOwner |
                                     QFileDevice::ExeUser);
            QDir(part.installDir + QStringLiteral("/.installers"))
                .removeRecursively();
            finalizeGogRegistration(
                gameId, part, target.executablePath, target.workingDirectory,
                QStringLiteral("Installed %1 (Linux) — added to Library.")
                    .arg(part.title));
            return;
          }
        }
        finalizeGogRegistration(
            gameId, part, primaryInstallerPath,
            QFileInfo(primaryInstallerPath).absolutePath(),
            QStringLiteral("Downloaded %1 (Linux) — registered installer in "
                           "Library.")
                .arg(part.title));
      });
  if (usingUnzip) {
    proc->start(unzipBin,
                {QStringLiteral("-o"), QStringLiteral("-q"),
                 primaryInstallerPath, QStringLiteral("-d"), part.installDir});
  } else {
    proc->start(sevenZipBin,
                {QStringLiteral("x"), QStringLiteral("-y"),
                 QStringLiteral("-o") + part.installDir, primaryInstallerPath});
  }
}

void GogService::finalizeGogRegistration(const QString &gameId,
                                         const PendingPart &part,
                                         const QString &launchPath,
                                         const QString &workingDir,
                                         const QString &statusMessage,
                                         bool isError) {
  m_activeDownloads.remove(gameId);
  m_activeInstallDirs.remove(gameId);
  emit downloadStateChanged(gameId);
  if (m_gameMgr) {
    auto itemOpt = m_db->getGogLibraryItem(gameId);
    m_gameMgr->registerGogGame(
        gameId, part.title, launchPath, part.installDir, part.platform,
        itemOpt ? itemOpt->effectiveStoreUrl() : QString(),
        itemOpt ? itemOpt->coverPath : QString(),
        itemOpt ? itemOpt->bannerPath : QString(), part.runnerId,
        part.prefixMode, part.customPrefixName, part.customPrefixLocation,
        part.prefixArch, workingDir);
  }
  emit libraryUpdated();
  if (!statusMessage.isEmpty()) {
    emit operationStatus(statusMessage, isError);
  }
}

} // namespace Tsuki
