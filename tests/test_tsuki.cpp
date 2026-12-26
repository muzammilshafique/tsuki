#include "../src/core/AppSettings.h"
#include "../src/core/DatabaseManager.h"
#include "../src/core/SecretStore.h"
#include "../src/services/ControllerManager.h"
#include "../src/services/DiagnosticsManager.h"
#include "../src/services/DownloadManager.h"
#include "../src/services/EpicCloudSaveService.h"
#include "../src/services/EpicManifestParser.h"
#include "../src/services/EpicService.h"
#include "../src/services/GogService.h"
#include "../src/services/GameManager.h"
#include "../src/services/LaunchPipeline.h"
#include "../src/services/PrefixManager.h"
#include "../src/services/RunnerManager.h"
#include "../src/services/SteamGridDbService.h"
#include "../src/services/UmuIdResolver.h"
#include "../src/services/WinetricksManager.h"
#include "../src/ui/UiController.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>
#include <QWheelEvent>
#include <QtEndian>
#include <QtTest>
#include <SDL2/SDL.h>
#include <cerrno>
#include <csignal>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <zlib.h>

using namespace Tsuki;

namespace {

/// Resolve a QML file from the source tree even under -ffile-prefix-map builds.
QUrl resolveQmlUrl(const QString &relativePath) {
  QStringList candidates;
#ifdef TSUKI_SOURCE_DIR
  candidates << QStringLiteral(TSUKI_SOURCE_DIR) + QLatin1Char('/') +
                    relativePath;
#endif
  candidates << QDir::currentPath() + QLatin1Char('/') + relativePath
             << QCoreApplication::applicationDirPath() +
                    QStringLiteral("/../") + relativePath
             << QFileInfo(QString::fromUtf8(__FILE__)).absolutePath() +
                    QStringLiteral("/../") + relativePath;
  for (const QString &path : candidates) {
    if (QFileInfo::exists(path)) {
      return QUrl::fromLocalFile(QFileInfo(path).canonicalFilePath());
    }
  }
  return QUrl::fromLocalFile(candidates.constFirst());
}

class MockUinputBackend : public IUinputBackend {
public:
  bool failOpen = false;
  bool failIoctl = false;
  unsigned long failIoctlReq = 0;
  bool failWrite = false;

  int openCount = 0;
  int closeCount = 0;
  int ioctlCount = 0;
  int writeCount = 0;

  QList<struct input_event> recordedEvents;
  QString probedStatusString = QStringLiteral("Ready (/dev/uinput writable)");

  int openDevice(const char *path, int flags) override {
    Q_UNUSED(path);
    Q_UNUSED(flags);
    openCount++;
    if (failOpen) {
      errno = EACCES;
      return -1;
    }
    return 42; // fake fd
  }

  int ioctlCall(int fd, unsigned long request, void *arg) override {
    Q_UNUSED(fd);
    Q_UNUSED(arg);
    ioctlCount++;
    if (failIoctl && (failIoctlReq == 0 || failIoctlReq == request)) {
      errno = EINVAL;
      return -1;
    }
    return 0;
  }

  ssize_t writeBytes(int fd, const void *buf, size_t count) override {
    Q_UNUSED(fd);
    writeCount++;
    if (failWrite) {
      errno = EIO;
      return -1;
    }
    const auto *evs = reinterpret_cast<const struct input_event *>(buf);
    size_t n = count / sizeof(struct input_event);
    for (size_t i = 0; i < n; ++i) {
      recordedEvents.append(evs[i]);
    }
    return count;
  }

  int closeDevice(int fd) override {
    Q_UNUSED(fd);
    closeCount++;
    return 0;
  }

  QString probeStatus() override { return probedStatusString; }
};

} // namespace

class TestTsuki : public QObject {
  Q_OBJECT

private:
  QTemporaryDir m_settingsDir;

private slots:
  void initTestCase() {
    AppSettings::registerApplicationFonts();
    QVERIFY(m_settingsDir.isValid());
    const QString isoDir = m_settingsDir.path();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, isoDir);
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, isoDir);
  }

  void testDatabaseCrudAndPlaytime() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test.db"));
    QVERIFY(db.initialize());
    QVERIFY(db.isOpen());

    // Verify key codes: in Linux evdev, BTN_NORTH is BTN_X (0x133) and BTN_WEST
    // is BTN_Y (0x134)
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_NORTH"),
             static_cast<quint16>(0x133));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_X"),
             static_cast<quint16>(0x133));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_WEST"),
             static_cast<quint16>(0x134));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_Y"),
             static_cast<quint16>(0x134));

    // Test bulk setting per-game emulation states
    GameRecord gClr;
    gClr.id = "g-clr-test";
    gClr.title = "Sync Test";
    gClr.executablePath = "/bin/true";
    gClr.xboxEmulationState = 1;
    QVERIFY(db.saveGame(gClr));
    QCOMPARE(db.getGame("g-clr-test")->xboxEmulationState, 1);
    QVERIFY(db.setAllGamesXboxEmulationState(false));
    QCOMPARE(db.getGame("g-clr-test")->xboxEmulationState, 0);
    QVERIFY(db.setAllGamesXboxEmulationState(true));
    QCOMPARE(db.getGame("g-clr-test")->xboxEmulationState, 1);

    // Save and retrieve a prefix with custom name independent of game title
    PrefixRecord pfx;
    pfx.id = "pfx-gtasa";
    pfx.name = "GTASA";
    pfx.path = tmpDir.filePath("prefixes/GTASA");
    pfx.arch = "win64";
    pfx.windowsVersion = "win10";
    pfx.dllOverrides["dinput8"] = "n,b";
    pfx.installedWinetricks = {"vcrun2022", "d3dx9"};
    QVERIFY(db.savePrefix(pfx));

    auto loadedPfx = db.getPrefixByName("gtasa");
    QVERIFY(loadedPfx.has_value());
    QCOMPARE(loadedPfx->name, QString("GTASA"));
    QCOMPARE(loadedPfx->dllOverrides.value("dinput8").toString(),
             QString("n,b"));
    QVERIFY(loadedPfx->installedWinetricks.contains("vcrun2022"));

    // Save and retrieve a game with custom launch config
    GameRecord game;
    game.id = "game-1";
    game.title = "Grand Theft Auto: San Andreas";
    game.executablePath = tmpDir.filePath("gta_sa.exe");
    game.workingDirectory = tmpDir.path();
    game.launchArguments = "-windowed";
    game.prefixId = pfx.id;
    game.dxvkState = 1;
    game.esyncState = 1;
    game.fsyncState = 1;
    game.dxvkHud = "fps";
    game.virtualDesktop = true;
    game.virtualDesktopResolution = "1920x1080";
    game.cpuAffinity = "0-3";
    game.processPriority = -5;
    game.environmentVariables["DXVK_ASYNC"] = "1";
    QVERIFY(db.saveGame(game));

    auto loadedGame = db.getGame("game-1");
    QVERIFY(loadedGame.has_value());
    QCOMPARE(loadedGame->title, QString("Grand Theft Auto: San Andreas"));
    QCOMPARE(loadedGame->dxvkState, 1);
    QCOMPARE(loadedGame->dxvkHud, QString("fps"));
    QCOMPARE(loadedGame->virtualDesktop, true);
    QCOMPARE(loadedGame->cpuAffinity, QString("0-3"));
    QCOMPARE(loadedGame->processPriority, -5);
    QCOMPARE(loadedGame->environmentVariables.value("DXVK_ASYNC").toString(),
             QString("1"));

    // Update playtime
    QVERIFY(db.updatePlaytime("game-1", 3600, 1700000000));
    auto afterPlay = db.getGame("game-1");
    QVERIFY(afterPlay.has_value());
    QCOMPARE(afterPlay->playtimeSeconds, 3600);
    QCOMPARE(GameRecord::formatPlaytime(afterPlay->playtimeSeconds),
             QString("1.0h"));
  }

  void testPrefixManagerAndShortNames() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test2.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);

    // Verify short prefix name generation ("Grand Theft Auto San Andreas" ->
    // "GTASA")
    QCOMPARE(prefixMgr.suggestShortPrefixName("Grand Theft Auto San Andreas"),
             QString("GTASA"));

    // Create prefix without blocking on wineboot
    const QString pfxId = prefixMgr.createPrefix(
        "GTASA", tmpDir.filePath("prefixes"), "win64", "win10", "", false);
    QVERIFY(!pfxId.isEmpty());

    auto pfx = prefixMgr.getPrefix(pfxId);
    QVERIFY(pfx.has_value());
    QVERIFY(QDir(pfx->path + "/drive_c/windows/system32").exists());
    QVERIFY(QFileInfo(pfx->path + "/pfx").isSymLink());

    // Set DLL override and verify user.reg written on disk
    QVERIFY(prefixMgr.setDllOverride(pfxId, "d3d9.dll", "n,b"));
    QFile regFile(pfx->path + "/user.reg");
    QVERIFY(regFile.exists());
    QVERIFY(regFile.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString regContent = QString::fromUtf8(regFile.readAll());
    QVERIFY(regContent.contains("\"d3d9\"=\"n,b\""));

    // Install DXVK & VKD3D overrides
    QVERIFY(prefixMgr.installDxvk(pfxId, true));
    QVERIFY(prefixMgr.installVkd3d(pfxId, true));
    auto updatedPfx = prefixMgr.getPrefix(pfxId);
    QVERIFY(updatedPfx->dxvkInstalled);
    QVERIFY(updatedPfx->vkd3dInstalled);
  }

  void testLaunchPipelineEnvironmentAndProtonStandalone() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test3.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    GameRecord game;
    game.id = "game-elden";
    game.title = "Elden Ring";
    game.executablePath = "/games/EldenRing/eldenring.exe";
    game.workingDirectory = "/games/EldenRing";
    game.launchArguments = "-eac-nop-loaded -windowed";
    game.dxvkState = 1;
    game.vkd3dState = 1;
    game.esyncState = 1;
    game.fsyncState = 1;
    game.dxvkHud = "fps";
    game.virtualDesktop = true;
    game.virtualDesktopResolution = "2560x1440";
    game.environmentVariables["CUSTOM_VAR"] = "TSUKI_VAL";
    game.dllOverrides["dinput8"] = "n,b";

    RunnerRecord protonRunner;
    protonRunner.id = "runner-ge-proton";
    protonRunner.name = "GE-Proton-latest";
    protonRunner.type = "proton-ge";
    protonRunner.path = "/opt/proton-ge";
    protonRunner.binaryPath = "/opt/proton-ge/proton";

    PrefixRecord prefix;
    prefix.id = "pfx-er";
    prefix.name = "ER";
    prefix.path = tmpDir.filePath("prefixes/ER");
    prefix.arch = "win64";

    const bool prevUmuDefault = settings.umuDefault();
    const bool prevXboxDefault = settings.xboxEmulationDefault();
    auto restoreStandalone = qScopeGuard([&]() {
      settings.setUmuDefault(prevUmuDefault);
      settings.setXboxEmulationDefault(prevXboxDefault);
    });
    settings.setUmuDefault(false);

    const LaunchPlan plan =
        pipeline.buildLaunchPlan(game, protonRunner, prefix);
    QVERIFY(plan.arguments.contains("waitforexitandrun"));
    QVERIFY(plan.arguments.contains("explorer"));
    QVERIFY(plan.arguments.contains("/desktop=Tsuki,2560x1440"));
    QVERIFY(plan.arguments.contains("/games/EldenRing/eldenring.exe"));
    QVERIFY(plan.arguments.contains("-eac-nop-loaded"));
    QCOMPARE(plan.environment.value("WINEPREFIX"), prefix.path);
    QCOMPARE(plan.environment.value("STEAM_COMPAT_DATA_PATH"), prefix.path);
    QCOMPARE(plan.environment.value("DXVK_HUD"), QString("fps"));
    QCOMPARE(plan.environment.value("WINEESYNC"), QString("1"));
    QCOMPARE(plan.environment.value("WINEFSYNC"), QString("1"));
    QCOMPARE(plan.environment.value("CUSTOM_VAR"), QString("TSUKI_VAL"));
    QVERIFY(plan.environment.value("WINEDLLOVERRIDES").contains("dinput8=n,b"));
    QVERIFY(plan.environment.value("WINEDLLOVERRIDES").contains("d3d11=n,b"));
    QVERIFY(plan.environment.value("WINEDLLOVERRIDES").contains("d3d12=n,b"));

    // Test Xbox controller emulation resolution:
    // 1. Settings default is false, game has xboxEmulationState = 1 -> enabled
    // (per-game override works)
    settings.setXboxEmulationDefault(false);
    game.xboxEmulationState = 1;
    const LaunchPlan planXboxOnGlobalOff =
        pipeline.buildLaunchPlan(game, protonRunner, prefix);
    QVERIFY(planXboxOnGlobalOff.useXboxEmulation);

    // 2. Settings default is true, but game has xboxEmulationState = 0 ->
    // disabled (per-game override works)
    settings.setXboxEmulationDefault(true);
    game.xboxEmulationState = 0;
    const LaunchPlan planXboxOff =
        pipeline.buildLaunchPlan(game, protonRunner, prefix);
    QVERIFY(!planXboxOff.useXboxEmulation);

    // 3. Settings default is true, and game has xboxEmulationState = 1 ->
    // enabled
    settings.setXboxEmulationDefault(true);
    game.xboxEmulationState = 1;
    const LaunchPlan planXboxOn =
        pipeline.buildLaunchPlan(game, protonRunner, prefix);
    QVERIFY(planXboxOn.useXboxEmulation);

    // 4. Settings default is false, and game has xboxEmulationState = 0 ->
    // disabled
    settings.setXboxEmulationDefault(false);
    game.xboxEmulationState = 0;
    const LaunchPlan planXboxAllOff =
        pipeline.buildLaunchPlan(game, protonRunner, prefix);
    QVERIFY(!planXboxAllOff.useXboxEmulation);
  }

  void testWinetricksAndDiagnosticsErrorAnalysis() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test4.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);

    // Verify Winetricks catalog filtering
    const QVariantList vcppList = wtMgr.filterCatalog("vcpp", "2022", "");
    QCOMPARE(vcppList.size(), 1);
    QCOMPARE(vcppList.first().toMap().value("verb").toString(),
             QString("vcrun2022"));

    // Verify Wine error log analyzer detects missing DLL (c0000135)
    diagMgr.startNewGameLog("game-err", "=== Test Log ===");
    diagMgr.appendGameLog("game-err",
                          "0024:err:module:import_dll Library MSVCP140.dll not "
                          "found (status c0000135)");
    const QVariantMap analysis =
        diagMgr.analyzeGameLogForErrors("game-err", 53);
    QVERIFY(analysis.value("summary").toString().contains("0xC0000135"));
    QVERIFY(analysis.value("recommendation").toString().contains("vcrun2022"));
  }

  void testGameManagerAndArtwork() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test5.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    // Test title guessing from parent directories for short/generic executables
    QCOMPARE(
        gm.guessTitleFromExecutable("/home/user/Games/Silent Hill 2/sh2pc.exe"),
        QString("Silent Hill 2"));
    QCOMPARE(gm.guessTitleFromExecutable(
                 "/home/user/Games/Grand Theft Auto San Andreas/gta_sa.exe"),
             QString("Grand Theft Auto San Andreas"));
    QCOMPARE(gm.guessTitleFromExecutable(
                 "/games/Cyberpunk 2077/bin/x64/Cyberpunk2077.exe"),
             QString("Cyberpunk 2077"));

    // Test minimal fallback SVG generation
    QString posterPath = SteamGridDbService::generateFallbackPoster(
        "test-game-1", "Silent Hill 2");
    QVERIFY(QFile::exists(posterPath));
    QFile posterFile(posterPath);
    QVERIFY(posterFile.open(QIODevice::ReadOnly));
    QString posterContent = QString::fromUtf8(posterFile.readAll());
    // Verify dark minimal theme and no purple gradients
    QVERIFY(posterContent.contains("#101014"));
    QVERIFY(!posterContent.contains("#1e1b4b"));
    QVERIFY(!posterContent.contains("#2e1065"));
    QVERIFY(posterContent.contains("Silent Hill 2"));

    // Test adding game and removing with dedicated prefix deletion
    QString gameId = gm.addGame(
        "Custom Title", "/home/user/Games/Test/game.exe", "", "", "",
        "dedicated", "CustomPfx", tmpDir.filePath("prefixes"), "win64");
    QVERIFY(!gameId.isEmpty());
    auto opt = db.getGame(gameId);
    QVERIFY(opt.has_value());
    QCOMPARE(opt->title, QString("Custom Title"));
    QString pfxId = opt->prefixId;
    QVERIFY(!pfxId.isEmpty());
    QVERIFY(prefixMgr.getPrefix(pfxId).has_value());

    // Test per-game Xbox emulation setting independence and global
    // synchronization
    const bool prevXbox = settings.xboxEmulationDefault();
    auto restoreXbox =
        qScopeGuard([&]() { settings.setXboxEmulationDefault(prevXbox); });
    settings.setXboxEmulationDefault(false);
    QString g1 = gm.addGame("Game 1", "/games/g1.exe");
    QString g2 = gm.addGame("Game 2", "/games/g2.exe");
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Global ON -> All games ON
    settings.setXboxEmulationDefault(true);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 1);

    // Modifying Game 1 setting must only affect Game 1
    gm.updateGameDetails(g1, QVariantMap{{"xboxEmulationState", 0}});
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 1);

    // Global OFF -> ALL games OFF
    settings.setXboxEmulationDefault(false);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Manually enable Game 1 while global is OFF -> Game 1 ON, Game 2 OFF
    gm.updateGameDetails(g1, QVariantMap{{"xboxEmulationState", 1}});
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Global ON again -> ALL games ON
    settings.setXboxEmulationDefault(true);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 1);
  }

  void testNativeGameSupport() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test_native.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    // 1. Platform Detection
    // Create mock files
    const QString pePath = tmpDir.filePath("test.exe");
    QFile peFile(pePath);
    QVERIFY(peFile.open(QIODevice::WriteOnly));
    peFile.write("MZ\x90\x00");
    peFile.close();
    QCOMPARE(gm.detectPlatform(pePath), QString("windows"));

    const QString elfPath = tmpDir.filePath("test.x86_64");
    QFile elfFile(elfPath);
    QVERIFY(elfFile.open(QIODevice::WriteOnly));
    elfFile.write("\x7f\x45\x4c\x46");
    elfFile.close();
    QCOMPARE(gm.detectPlatform(elfPath), QString("linux"));

    const QString shPath = tmpDir.filePath("run.sh");
    QFile shFile(shPath);
    QVERIFY(shFile.open(QIODevice::WriteOnly));
    shFile.write("#!/bin/bash\nexit 0\n");
    shFile.close();
    QCOMPARE(gm.detectPlatform(shPath), QString("linux"));

    // Extension fallback when file does not exist
    QCOMPARE(gm.detectPlatform("/opt/games/celeste.AppImage"),
             QString("linux"));
    QCOMPARE(gm.detectPlatform("C:/Games/game.bat"), QString("windows"));

    // 2. Add Native Game
    const QString nativeId =
        gm.addNativeGame("Celeste", elfPath, tmpDir.path(), "--fullscreen");
    QVERIFY(!nativeId.isEmpty());

    auto opt = db.getGame(nativeId);
    QVERIFY(opt.has_value());
    QCOMPARE(opt->title, QString("Celeste"));
    QCOMPARE(opt->platform, QString("linux"));
    QVERIFY(opt->isNative());
    QVERIFY(opt->runnerId.isEmpty());
    QVERIFY(opt->prefixId.isEmpty());

    // Verify variant map produces LINUX tag and type 3
    const QVariantMap vmap = gm.getGameMap(nativeId);
    QCOMPARE(vmap.value("platform").toString(), QString("linux"));
    QCOMPARE(vmap.value("isNative").toBool(), true);
    QCOMPARE(vmap.value("runnerTag").toString(), QString("LINUX"));
    QCOMPARE(vmap.value("type").toInt(), 3);

    // 3. GameListModel integration
    GameListModel *model = gm.model();
    QVERIFY(model != nullptr);
    QVERIFY(model->rowCount() >= 1);

    // Model role verification
    QModelIndex idx = model->index(0, 0);
    QCOMPARE(model->data(idx, GameListModel::TypeRole).toInt(), 3);
    QCOMPARE(model->data(idx, GameListModel::RunnerTagRole).toString(),
             QString("LINUX"));
    QCOMPARE(model->data(idx, GameListModel::PlatformRole).toString(),
             QString("linux"));
    QCOMPARE(model->data(idx, GameListModel::IsNativeRole).toBool(), true);

    // Filters: Proton (0) and Wine (1) filters must exclude native games
    model->setFilterType(0);
    QCOMPARE(model->rowCount(), 0);
    model->setFilterType(1);
    QCOMPARE(model->rowCount(), 0);
    model->setFilterType(-1);
    QVERIFY(model->rowCount() >= 1);

    // 4. Update Game Details: cannot alter platform or set runner/prefix for
    // native game
    QVariantMap updates;
    updates["title"] = "Celeste (Updated)";
    updates["platform"] = "windows";
    updates["runnerId"] = "some-wine-runner";
    updates["prefixId"] = "some-pfx";
    updates["environmentVariables"] =
        QVariantMap{{"SDL_VIDEODRIVER", "wayland"}};
    QVERIFY(gm.updateGameDetails(nativeId, updates));

    auto updated = db.getGame(nativeId);
    QVERIFY(updated.has_value());
    QCOMPARE(updated->title, QString("Celeste (Updated)"));
    QCOMPARE(updated->platform, QString("linux"));
    QVERIFY(updated->runnerId.isEmpty());
    QVERIFY(updated->prefixId.isEmpty());
    QCOMPARE(updated->environmentVariables.value("SDL_VIDEODRIVER").toString(),
             QString("wayland"));

    // 5. Build Native Launch Plan
    const LaunchPlan plan = pipeline.buildNativeLaunchPlan(*updated);
    QCOMPARE(plan.runnerName, QString("Native Linux"));
    QVERIFY(plan.prefixPath.isEmpty());
    QCOMPARE(plan.program, elfPath);
    QVERIFY(plan.arguments.contains("--fullscreen"));
    QCOMPARE(plan.environment.value("SDL_VIDEODRIVER"), QString("wayland"));
    QVERIFY(plan.environment.value("WINEPREFIX").isEmpty());
    QVERIFY(plan.environment.value("STEAM_COMPAT_DATA_PATH").isEmpty());
    QVERIFY(plan.environment.value("WINEDLLOVERRIDES").isEmpty());

    // 6. Settings: tagColorLinux
    {
      QSettings rawSettings(QStringLiteral("Tsuki"),
                            QStringLiteral("TsukiLauncher"));
      const bool hadKey =
          rawSettings.contains(QStringLiteral("appearance/tagColorLinux"));
      const QVariant oldVal =
          rawSettings.value(QStringLiteral("appearance/tagColorLinux"));

      // Remove key to verify the clean default
      rawSettings.remove(QStringLiteral("appearance/tagColorLinux"));
      AppSettings freshSettings;
      QCOMPARE(freshSettings.tagColorLinux().name().toLower(),
               QString("#f59e0b"));

      freshSettings.setTagColorLinux(QColor("#10b981"));
      QCOMPARE(freshSettings.tagColorLinux().name().toLower(),
               QString("#10b981"));

      // Restore previous environment state
      if (hadKey) {
        rawSettings.setValue(QStringLiteral("appearance/tagColorLinux"),
                             oldVal);
      } else {
        rawSettings.remove(QStringLiteral("appearance/tagColorLinux"));
      }
    }

    // 7. Remove game does not delete any prefix
    QVERIFY(gm.removeGame(nativeId, true));
    QVERIFY(!db.getGame(nativeId).has_value());

    // 8. Test legacy database migration (schema without 'platform' column)
    const QString legacyDbPath = tmpDir.filePath("legacy.db");
    {
      QSqlDatabase rawDb = QSqlDatabase::addDatabase("QSQLITE", "legacy_conn");
      rawDb.setDatabaseName(legacyDbPath);
      QVERIFY(rawDb.open());
      QSqlQuery q(rawDb);
      q.exec(
          "CREATE TABLE games ("
          "id TEXT PRIMARY KEY, title TEXT NOT NULL, executable_path TEXT NOT "
          "NULL, "
          "working_directory TEXT, launch_arguments TEXT, runner_id TEXT, "
          "prefix_id TEXT, "
          "cover_path TEXT, banner_path TEXT, logo_path TEXT, icon_path TEXT, "
          "steamgrid_app_id TEXT, is_favorite INTEGER DEFAULT 0, is_pinned "
          "INTEGER DEFAULT 0, "
          "playtime_seconds INTEGER DEFAULT 0, last_played_timestamp INTEGER "
          "DEFAULT 0, "
          "added_timestamp INTEGER DEFAULT 0, launch_config_json TEXT);");
      q.exec("INSERT INTO games (id, title, executable_path) VALUES "
             "('legacy-1', 'Legacy Game', '/bin/sh');");
      rawDb.close();
    }
    QSqlDatabase::removeDatabase("legacy_conn");

    // Initialize DatabaseManager on legacy db -> should migrate smoothly
    DatabaseManager migDb(legacyDbPath);
    QVERIFY(migDb.initialize());
    auto legGame = migDb.getGame("legacy-1");
    QVERIFY(legGame.has_value());
    QCOMPARE(legGame->platform, QString("windows"));
    QVERIFY(!legGame->isNative());
  }

  void testUnknownMappingValidation() {
    QVERIFY(ControllerManager::isValidButtonName("BTN_SOUTH"));
    QVERIFY(ControllerManager::isValidButtonName("BTN_A"));
    QVERIFY(ControllerManager::isValidButtonName("BTN_NORTH"));
    QVERIFY(ControllerManager::isValidButtonName("BTN_WEST"));
    QVERIFY(!ControllerManager::isValidButtonName("BTN_INVALID"));
    QVERIFY(!ControllerManager::isValidButtonName(""));

    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_INVALID"),
             static_cast<quint16>(0));
    QCOMPARE(ControllerManager::linuxKeyCodeForName(""),
             static_cast<quint16>(0));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_SOUTH"),
             static_cast<quint16>(0x130));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_NORTH"),
             static_cast<quint16>(0x133));
    QCOMPARE(ControllerManager::linuxKeyCodeForName("BTN_WEST"),
             static_cast<quint16>(0x134));

    const auto defMap = ControllerManager::defaultXboxMappings();
    QCOMPARE(defMap.value("a").toString(), QString("BTN_SOUTH"));
    QCOMPARE(defMap.value("x").toString(), QString("BTN_NORTH"));
    QCOMPARE(defMap.value("y").toString(), QString("BTN_WEST"));
    QCOMPARE(defMap.value("b").toString(), QString("BTN_EAST"));
  }

  void testDuplicateMappingPressReleaseBehavior() {
    auto mockBackend = std::make_unique<MockUinputBackend>();
    MockUinputBackend *rawMock = mockBackend.get();
    UinputXboxDevice dev(std::move(mockBackend));

    QVERIFY(dev.start("Test Virtual Device"));
    rawMock->recordedEvents.clear();

    // Map physical A and B both to BTN_SOUTH
    QVariantMap dupMap;
    dupMap["a"] = "BTN_SOUTH";
    dupMap["b"] = "BTN_SOUTH";

    XboxPadState state;
    // Step 1: Press A only -> BTN_SOUTH = 1
    state.a = true;
    state.b = false;
    dev.syncState(state, dupMap);

    bool foundSouthPress = false;
    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 1)
        foundSouthPress = true;
    }
    QVERIFY(foundSouthPress);

    // Step 2: Press B as well while A is held -> still held, no unneeded event
    rawMock->recordedEvents.clear();
    state.b = true;
    dev.syncState(state, dupMap);
    QVERIFY(rawMock->recordedEvents.isEmpty());

    // Step 3: Release A while B is STILL held -> BTN_SOUTH must NOT be
    // released!
    rawMock->recordedEvents.clear();
    state.a = false;
    state.b = true;
    dev.syncState(state, dupMap);
    bool foundSouthRelease = false;
    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 0)
        foundSouthRelease = true;
    }
    QVERIFY(!foundSouthRelease);

    // Step 4: Release B as well -> now both released, BTN_SOUTH = 0
    rawMock->recordedEvents.clear();
    state.b = false;
    dev.syncState(state, dupMap);
    foundSouthRelease = false;
    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 0)
        foundSouthRelease = true;
    }
    QVERIFY(foundSouthRelease);
  }

  void testDeadzoneValidationAndNormalization() {
    // Deadzone threshold filtering: within 4000 deadzone is suppressed to 0
    QCOMPARE(ControllerManager::applyDeadzone(3000, 4000),
             static_cast<qint16>(0));
    QCOMPARE(ControllerManager::applyDeadzone(-3000, 4000),
             static_cast<qint16>(0));
    QCOMPARE(ControllerManager::applyDeadzone(5000, 4000),
             static_cast<qint16>(5000));
    QCOMPARE(ControllerManager::applyDeadzone(-5000, 4000),
             static_cast<qint16>(-5000));

    // Default deadzone overload
    QCOMPARE(ControllerManager::applyDeadzone(2500), static_cast<qint16>(0));
    QCOMPARE(ControllerManager::applyDeadzone(4500), static_cast<qint16>(4500));

    // Trigger axis scaling in UinputXboxDevice
    auto mockBackend = std::make_unique<MockUinputBackend>();
    MockUinputBackend *rawMock = mockBackend.get();
    UinputXboxDevice dev(std::move(mockBackend));
    dev.start("DZ Test");
    rawMock->recordedEvents.clear();

    XboxPadState st;
    st.lt = 16384; // 16384 / 128 = 128
    st.rt = 32767; // 32767 / 128 = 255
    dev.syncState(st);

    bool foundZ = false;
    bool foundRZ = false;
    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_ABS && ev.code == ABS_Z && ev.value == 128)
        foundZ = true;
      if (ev.type == EV_ABS && ev.code == ABS_RZ && ev.value == 255)
        foundRZ = true;
    }
    QVERIFY(foundZ);
    QVERIFY(foundRZ);
  }

  void testGlobalDefaultVersusPerGameOverrideResolution() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test_res.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    GameRecord g;
    g.id = "g-res";
    g.title = "Resolution Test";
    g.executablePath = "/bin/true";
    g.platform = "linux";

    // 1. Global = false, Game = 0 -> false
    settings.setXboxEmulationDefault(false);
    g.xboxEmulationState = 0;
    QCOMPARE(pipeline.buildNativeLaunchPlan(g).useXboxEmulation, false);

    // 2. Global = false, Game = 1 -> true (Per-game override ON works even when
    // global default is OFF)
    settings.setXboxEmulationDefault(false);
    g.xboxEmulationState = 1;
    QCOMPARE(pipeline.buildNativeLaunchPlan(g).useXboxEmulation, true);

    // 3. Global = true, Game = 0 -> false (Per-game override OFF works even
    // when global default is ON)
    settings.setXboxEmulationDefault(true);
    g.xboxEmulationState = 0;
    QCOMPARE(pipeline.buildNativeLaunchPlan(g).useXboxEmulation, false);

    // 4. Global = true, Game = 1 -> true
    settings.setXboxEmulationDefault(true);
    g.xboxEmulationState = 1;
    QCOMPARE(pipeline.buildNativeLaunchPlan(g).useXboxEmulation, true);
  }

  void testGlobalSynchronizationAndIndependentOverrides() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test_sync_override.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings,
                              std::make_unique<MockUinputBackend>());
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    QString scriptPath = tmpDir.filePath("sleeper_rt.sh");
    QFile f(scriptPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nsleep 10\n");
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                     QFileDevice::ExeOwner);

    // Add Game A and Game B
    QString gA = gm.addNativeGame("Game A", scriptPath);
    QString gB = gm.addNativeGame("Game B", scriptPath);

    // 1. Global ON -> All games ON in DB
    settings.setXboxEmulationDefault(true);
    QCOMPARE(db.getGame(gA)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(gB)->xboxEmulationState, 1);

    // 2. Manually disable Game A -> Game A OFF, Game B remains ON
    gm.updateGameDetails(gA, QVariantMap{{"xboxEmulationState", 0}});
    QCOMPARE(db.getGame(gA)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(gB)->xboxEmulationState, 1);

    // 3. Global OFF -> ALL games OFF in DB
    settings.setXboxEmulationDefault(false);
    QCOMPARE(db.getGame(gA)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(gB)->xboxEmulationState, 0);

    // 4. Manually enable Game A while global is OFF -> Game A ON, Game B
    // remains OFF
    gm.updateGameDetails(gA, QVariantMap{{"xboxEmulationState", 1}});
    QCOMPARE(db.getGame(gA)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(gB)->xboxEmulationState, 0);

    // 5. Launch Game A while global is OFF: MUST start virtual controller
    // emulation!
    QVERIFY(pipeline.launchGame(gA));
    QVERIFY(pipeline.isGameRunning(gA));
    QVERIFY(ctrlMgr.isEmulationActive());

    pipeline.stopGame(gA);
    QTRY_VERIFY_WITH_TIMEOUT(!pipeline.isGameRunning(gA), 2000);
    QVERIFY(!ctrlMgr.isEmulationActive());
  }

  void testSubsequentGlobalSynchronizationOverwritesIndividualOverrides() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test_subsequent_sync.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    QString g1 = gm.addGame("Sync 1", "/bin/true");
    QString g2 = gm.addGame("Sync 2", "/bin/true");

    // Global OFF initial
    settings.setXboxEmulationDefault(false);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Manually enable Game 1
    gm.updateGameDetails(g1, QVariantMap{{"xboxEmulationState", 1}});
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Subsequent Global ON -> ALL games overwritten to ON
    settings.setXboxEmulationDefault(true);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 1);

    // Manually disable Game 2
    gm.updateGameDetails(g2, QVariantMap{{"xboxEmulationState", 0}});
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 1);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);

    // Subsequent Global OFF -> ALL games overwritten to OFF
    settings.setXboxEmulationDefault(false);
    QCOMPARE(db.getGame(g1)->xboxEmulationState, 0);
    QCOMPARE(db.getGame(g2)->xboxEmulationState, 0);
  }

  void testFailedProcessLaunchCleanup() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test_fail.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings,
                              std::make_unique<MockUinputBackend>());
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    // Create a non-executable file as executablePath
    QString notExec = tmpDir.filePath("not_executable.bin");
    QFile f(notExec);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("test");
    f.close();
    f.setPermissions(QFileDevice::ReadOwner |
                     QFileDevice::WriteOwner); // NO execute perm

    GameRecord game;
    game.id = "game-fail";
    game.title = "Failed Game";
    game.executablePath = notExec;
    game.platform = "linux";
    game.xboxEmulationState = 1;
    db.saveGame(game);

    settings.setXboxEmulationDefault(true);
    QSignalSpy failedSpy(&pipeline, &LaunchPipeline::gameLaunchFailed);

    pipeline.launchGame("game-fail");

    // Wait for FailedToStart to be emitted and handled
    QTRY_COMPARE_WITH_TIMEOUT(failedSpy.count(), 1, 1000);

    // Verify session was cleanly removed and state is not stuck running
    QVERIFY(!pipeline.isGameRunning("game-fail"));
    QVERIFY(pipeline.runningGameIds().isEmpty());
    QCOMPARE(pipeline.runningCount(), 0);

    // Controller emulation must not remain running
    QVERIFY(!ctrlMgr.isEmulationActive());
  }

  void testMultipleRunningGamesEmulationLifecycle() {
    QTemporaryDir tmpDir;
    DatabaseManager db(tmpDir.filePath("test_multi.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings,
                              std::make_unique<MockUinputBackend>());
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    QString scriptPath = tmpDir.filePath("sleeper.sh");
    QFile f(scriptPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nsleep 10\n");
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                     QFileDevice::ExeOwner);

    GameRecord g1;
    g1.id = "g-emu-on";
    g1.title = "Game With Emulation";
    g1.executablePath = scriptPath;
    g1.platform = "linux";
    g1.xboxEmulationState = 1;
    db.saveGame(g1);

    GameRecord g2;
    g2.id = "g-emu-off";
    g2.title = "Game Without Emulation";
    g2.executablePath = scriptPath;
    g2.platform = "linux";
    g2.xboxEmulationState = 0;
    db.saveGame(g2);

    settings.setXboxEmulationDefault(true);

    // Launch Game 1 (needs emulation)
    QVERIFY(pipeline.launchGame("g-emu-on"));
    QVERIFY(pipeline.isGameRunning("g-emu-on"));
    QVERIFY(ctrlMgr.isEmulationActive());

    // Launch Game 2 (no emulation)
    QVERIFY(pipeline.launchGame("g-emu-off"));
    QVERIFY(pipeline.isGameRunning("g-emu-off"));
    QVERIFY(ctrlMgr.isEmulationActive()); // Kept active for Game 1

    // Stop Game 1 (which needed emulation)
    pipeline.stopGame("g-emu-on");
    QTRY_VERIFY_WITH_TIMEOUT(!pipeline.isGameRunning("g-emu-on"), 2000);

    // Game 2 is still running, but does NOT require emulation -> emulation must
    // stop!
    QVERIFY(pipeline.isGameRunning("g-emu-off"));
    QVERIFY(!ctrlMgr.isEmulationActive());

    // Stop Game 2
    pipeline.stopGame("g-emu-off");
    QTRY_VERIFY_WITH_TIMEOUT(!pipeline.isGameRunning("g-emu-off"), 2000);
    QVERIFY(!ctrlMgr.isEmulationActive());
  }

  void testStopGameKillsDetachedSessionAndSdlNoSignalHandlers() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test_detached.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings,
                              std::make_unique<MockUinputBackend>());
    QCOMPARE(QByteArray(SDL_GetHint(SDL_HINT_NO_SIGNAL_HANDLERS)),
             QByteArray("1"));

    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    const QString pidFile = tmpDir.filePath("detached.pid");
    const QString scriptPath = tmpDir.filePath("spawn_detached.sh");
    QFile f(scriptPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    const QByteArray script = QByteArray("#!/bin/sh\n"
                                         "setsid sleep 30 >/dev/null 2>&1 &\n"
                                         "CPID=$!\n"
                                         "echo \"$CPID\" > \"") +
                              pidFile.toUtf8() +
                              QByteArray(".tmp\"\n"
                                         "mv \"") +
                              pidFile.toUtf8() + QByteArray(".tmp\" \"") +
                              pidFile.toUtf8() +
                              QByteArray("\"\n"
                                         "wait \"$CPID\"\n");
    f.write(script);
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                     QFileDevice::ExeOwner);

    GameRecord g;
    g.id = "detached-game";
    g.title = "Detached Child Game";
    g.executablePath = scriptPath;
    g.platform = "linux";
    g.gamescopeState = 0;
    db.saveGame(g);

    QVERIFY(pipeline.launchGame("detached-game"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(pidFile), 2000);

    QFile pf(pidFile);
    QVERIFY(pf.open(QIODevice::ReadOnly));
    bool ok = false;
    const qint64 childPid = pf.readAll().trimmed().toLongLong(&ok);
    QVERIFY(ok && childPid > 1);
    auto cleanupChild = qScopeGuard([&]() {
      if (childPid > 1) {
        ::kill(static_cast<pid_t>(childPid), SIGKILL);
      }
    });
    auto isProcessAliveNonZombie = [](qint64 pid) -> bool {
      if (pid <= 1)
        return false;
      if (::kill(static_cast<pid_t>(pid), 0) != 0)
        return false;
      QFile statFile(QStringLiteral("/proc/%1/stat").arg(pid));
      if (!statFile.open(QIODevice::ReadOnly))
        return false;
      const QByteArray data = statFile.readAll();
      const int rparen = data.lastIndexOf(')');
      if (rparen < 0)
        return false;
      const QList<QByteArray> fields =
          data.mid(rparen + 1).trimmed().split(' ');
      if (fields.isEmpty())
        return false;
      const QByteArray state = fields.at(0);
      return state != "Z" && state != "X";
    };
    QVERIFY(isProcessAliveNonZombie(childPid));

    QElapsedTimer stopTimer;
    stopTimer.start();
    pipeline.stopGame("detached-game");
    QVERIFY(stopTimer.elapsed() < 500);

    QTRY_VERIFY_WITH_TIMEOUT(!pipeline.isGameRunning("detached-game"), 2000);
    QTRY_VERIFY_WITH_TIMEOUT(!isProcessAliveNonZombie(childPid), 2000);
  }

  void testControllerDisconnectNeutralization() {
    auto mockBackend = std::make_unique<MockUinputBackend>();
    MockUinputBackend *rawMock = mockBackend.get();
    UinputXboxDevice dev(std::move(mockBackend));

    QVERIFY(dev.start("Neutral Test"));
    rawMock->recordedEvents.clear();

    // Simulate held buttons and moved stick
    XboxPadState held;
    held.a = true;
    held.lb = true;
    held.lx = 20000;
    held.lt = 10000;
    dev.syncState(held, {});

    bool sawPress = false;
    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 1)
        sawPress = true;
    }
    QVERIFY(sawPress);

    // Reset to neutral
    rawMock->recordedEvents.clear();
    dev.resetToNeutral();

    bool sawReleaseA = false;
    bool sawReleaseLB = false;
    bool sawCenterLX = false;
    bool sawZeroLT = false;
    bool sawSyn = false;

    for (const auto &ev : rawMock->recordedEvents) {
      if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 0)
        sawReleaseA = true;
      if (ev.type == EV_KEY && ev.code == BTN_TL && ev.value == 0)
        sawReleaseLB = true;
      if (ev.type == EV_ABS && ev.code == ABS_X && ev.value == 0)
        sawCenterLX = true;
      if (ev.type == EV_ABS && ev.code == ABS_Z && ev.value == 0)
        sawZeroLT = true;
      if (ev.type == EV_SYN && ev.code == SYN_REPORT)
        sawSyn = true;
    }

    QVERIFY(sawReleaseA);
    QVERIFY(sawReleaseLB);
    QVERIFY(sawCenterLX);
    QVERIFY(sawZeroLT);
    QVERIFY(sawSyn);
  }

  void testRepeatedStartStopLifecycleBehavior() {
    auto mockBackend = std::make_unique<MockUinputBackend>();
    MockUinputBackend *rawMock = mockBackend.get();
    UinputXboxDevice dev(std::move(mockBackend));

    QVERIFY(dev.start("Session 1"));
    QVERIFY(dev.isActive());
    QCOMPARE(rawMock->openCount, 1);

    // Repeated start is safe and idempotent
    QVERIFY(dev.start("Session 2"));
    QVERIFY(dev.isActive());
    QCOMPARE(rawMock->openCount, 2);
    QCOMPARE(rawMock->closeCount, 1);

    // Stop
    dev.stop();
    QVERIFY(!dev.isActive());
    QCOMPARE(rawMock->closeCount, 2);

    // Repeated stop is a safe no-op
    dev.stop();
    QVERIFY(!dev.isActive());
    QCOMPARE(rawMock->closeCount, 2);
  }

  void testFailedVirtualDeviceInitializationAndCleanup() {
    // Case 1: Open fails (e.g. permission denied)
    {
      auto mockBackend = std::make_unique<MockUinputBackend>();
      mockBackend->failOpen = true;
      UinputXboxDevice dev(std::move(mockBackend));
      QVERIFY(!dev.start("FailOpen"));
      QVERIFY(!dev.isActive());
      QVERIFY(dev.status().contains("Failed to open /dev/uinput"));
    }

    // Case 2: ioctl UI_DEV_CREATE fails
    {
      auto mockBackend = std::make_unique<MockUinputBackend>();
      MockUinputBackend *rawMock = mockBackend.get();
      mockBackend->failIoctl = true;
      mockBackend->failIoctlReq = UI_DEV_CREATE;
      UinputXboxDevice dev(std::move(mockBackend));
      QVERIFY(!dev.start("FailCreate"));
      QVERIFY(!dev.isActive());
      QVERIFY(dev.status().contains("UI_DEV_CREATE"));
      // File descriptor was closed cleanly
      QCOMPARE(rawMock->closeCount, 1);
    }

    // Case 3: write failure does not advance delta tracking; retries when error
    // clears
    {
      auto mockBackend = std::make_unique<MockUinputBackend>();
      MockUinputBackend *rawMock = mockBackend.get();
      UinputXboxDevice dev(std::move(mockBackend));
      QVERIFY(dev.start("WriteRetryTest"));
      rawMock->recordedEvents.clear();

      // Simulate write failure
      rawMock->failWrite = true;
      XboxPadState st;
      st.a = true;
      dev.syncState(st, {});
      QVERIFY(rawMock->writeCount > 0);
      QVERIFY(rawMock->recordedEvents.isEmpty());

      // Clear write error: on next syncState, it must re-attempt to send the
      // pending state change
      rawMock->failWrite = false;
      dev.syncState(st, {});
      bool sawA = false;
      for (const auto &ev : rawMock->recordedEvents) {
        if (ev.type == EV_KEY && ev.code == BTN_SOUTH && ev.value == 1)
          sawA = true;
      }
      QVERIFY(sawA);
    }
  }

  void testRunnerManagerSteamDetectionAndProtonCachyOS() {
    // 1. Verify RunnerRecord::isProton() with proton-cachyos
    RunnerRecord cachyRec;
    cachyRec.id = QStringLiteral("cachy-test");
    cachyRec.name = QStringLiteral("Proton CachyOS");
    cachyRec.type = QStringLiteral("proton-cachyos");
    cachyRec.binaryPath = QStringLiteral("/tmp/fake/proton");
    QVERIFY(cachyRec.isProton());

    // 2. Test fallback releases for proton-cachyos
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test_runners.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager rm(&db, &settings, &dl);

    rm.fetchAvailableReleases(QStringLiteral("proton-cachyos"));
    const QVariantList rels = rm.availableReleases();
    QVERIFY(!rels.isEmpty());
    const QVariantMap firstRel = rels.first().toMap();
    QCOMPARE(firstRel.value(QStringLiteral("category")).toString(),
             QStringLiteral("proton-cachyos"));
    QVERIFY(firstRel.value(QStringLiteral("downloadUrl"))
                .toString()
                .contains(QStringLiteral("proton-cachyos")));
    QVERIFY(firstRel.value(QStringLiteral("fileName"))
                .toString()
                .endsWith(QStringLiteral(".tar.xz")));

    // 3. Test tag generation
    RunnerRecord rGe;
    rGe.id = QStringLiteral("r-ge");
    rGe.name = QStringLiteral("GE-Proton");
    rGe.type = QStringLiteral("proton-ge");
    rGe.path = QStringLiteral("/bin");
    rGe.binaryPath = QStringLiteral("/bin/true");
    QVERIFY(db.saveRunner(rGe));
    QCOMPARE(rm.runnerTagForId(rGe.id), QStringLiteral("PROTON-GE"));

    RunnerRecord rCachy;
    rCachy.id = QStringLiteral("r-cachy");
    rCachy.name = QStringLiteral("Proton-CachyOS");
    rCachy.type = QStringLiteral("proton-cachyos");
    rCachy.path = QStringLiteral("/bin");
    rCachy.binaryPath = QStringLiteral("/bin/true");
    QVERIFY(db.saveRunner(rCachy));
    QCOMPARE(rm.runnerTagForId(rCachy.id), QStringLiteral("CACHYOS"));

    // 4. Test custom runner resolution
    RunnerRecord rCustom;
    rCustom.id = QStringLiteral("custom-1");
    rCustom.name = QStringLiteral("Test Custom Runner");
    rCustom.type = QStringLiteral("custom");
    rCustom.path = QStringLiteral("/tmp");
    rCustom.binaryPath = QStringLiteral("/bin/true");
    QVERIFY(db.saveRunner(rCustom));
    QCOMPARE(rm.runnerTagForId(rCustom.id), QStringLiteral("CUSTOM"));
  }

  void testRunnerManagerSecurityAndUninstall() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test_security.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager rm(&db, &settings, &dl);

    // Security: system runners must NEVER delete files
    const QString fakeSystemPath = tmpDir.filePath("system_proton");
    QDir().mkpath(fakeSystemPath);
    QFile sysFile(fakeSystemPath + QStringLiteral("/proton"));
    QVERIFY(sysFile.open(QIODevice::WriteOnly));
    sysFile.close();

    RunnerRecord sysRec;
    sysRec.id = QStringLiteral("sys-proton");
    sysRec.name = QStringLiteral("System Proton");
    sysRec.type = QStringLiteral("proton");
    sysRec.path = fakeSystemPath;
    sysRec.binaryPath = sysFile.fileName();
    sysRec.isSystem = true;
    db.saveRunner(sysRec);

    // Call uninstallRunner: should remove from DB, but KEEP files on disk
    QVERIFY(rm.uninstallRunner(sysRec.id));
    QVERIFY(!db.getRunner(sysRec.id).has_value());
    QVERIFY(QFileInfo::exists(fakeSystemPath + QStringLiteral("/proton")));

    // Security: user runner inside defaultRunnerLocation CAN delete files
    const QString runnerBase = settings.defaultRunnerLocation();
    const QString customInstall =
        runnerBase + QStringLiteral("/test_installed_proton");
    QDir().mkpath(customInstall);
    QFile userFile(customInstall + QStringLiteral("/proton"));
    QVERIFY(userFile.open(QIODevice::WriteOnly));
    userFile.close();

    RunnerRecord userRec;
    userRec.id = QStringLiteral("user-proton");
    userRec.name = QStringLiteral("User Proton");
    userRec.type = QStringLiteral("proton-ge");
    userRec.path = customInstall;
    userRec.binaryPath = userFile.fileName();
    userRec.isSystem = false;
    db.saveRunner(userRec);

    QVERIFY(rm.uninstallRunner(userRec.id));
    QVERIFY(!db.getRunner(userRec.id).has_value());
    QVERIFY(!QDir(customInstall).exists());
  }

  void testDownloadManagerListModelAndCancellation() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DownloadManager dl;

    QCOMPARE(dl.rowCount(), 0);
    QCOMPARE(dl.activeDownloadCount(), 0);

    const QString dest = tmpDir.filePath("test_dl.tar.gz");
    const QString taskId = dl.enqueueDownload(
        QStringLiteral("test-task-1"), QStringLiteral("Test Runner DL"),
        QUrl(QStringLiteral("https://127.0.0.1:9999/nonexistent.tar.gz")),
        dest);
    QCOMPARE(taskId, QStringLiteral("test-task-1"));
    QCOMPARE(dl.rowCount(), 1);
    QCOMPARE(dl.activeDownloadCount(), 1);
    QVERIFY(dl.isMediaDownloading(taskId));

    // Test QAbstractListModel data roles
    QModelIndex idx = dl.index(0, 0);
    QVERIFY(idx.isValid());
    QCOMPARE(dl.data(idx, DownloadManager::IdRole).toString(),
             QStringLiteral("test-task-1"));
    QCOMPARE(dl.data(idx, DownloadManager::TitleRole).toString(),
             QStringLiteral("Test Runner DL"));
    QCOMPARE(dl.data(idx, DownloadManager::IsPausedRole).toBool(), false);

    // Test cancel: should not crash, removes row, deletes part file
    dl.cancelDownload(taskId);
    QCOMPARE(dl.rowCount(), 0);
    QCOMPARE(dl.activeDownloadCount(), 0);
    QVERIFY(!dl.isMediaDownloading(taskId));
    QVERIFY(!QFile::exists(dest + QStringLiteral(".part")));
  }

  void testThemeColorsAndAmoledCustomization() {
    AppSettings settings;
    settings.resetBgColor();
    settings.resetSidebarColor();
    settings.setAccentColor(QColor(QStringLiteral("#d71920")));

    // 1. Test AMOLED Theme Mode (mode 3)
    settings.setThemeMode(3);
    QCOMPARE(settings.themeMode(), 3);
    QVERIFY(settings.isEffectiveDark());
    QCOMPARE(settings.bgColor(), QColor("#000000"));
    QCOMPARE(settings.sidebarColor(), QColor("#000000"));
    QCOMPARE(settings.surfaceContainerLowest(), QColor("#000000"));
    QCOMPARE(settings.surfaceColor(), settings.surfaceContainerLow());
    QCOMPARE(settings.surfaceAltColor(), settings.surfaceContainer());
    QCOMPARE(settings.inputColor(), settings.surfaceContainerHigh());
    QVERIFY(settings.surfaceContainerLow().lightness() >
            settings.surfaceContainerLowest().lightness());
    QVERIFY(settings.surfaceContainer().lightness() >
            settings.surfaceContainerLow().lightness());
    QVERIFY(settings.surfaceContainerHigh().lightness() >
            settings.surfaceContainer().lightness());
    QVERIFY(settings.surfaceContainerHighest().lightness() >
            settings.surfaceContainerHigh().lightness());

    // 2. Test Custom Background Color & Container Harmonization
    settings.setThemeMode(0); // Dark mode
    settings.setCustomBgColor("#123456");
    QCOMPARE(settings.customBgColor(), QString("#123456"));
    QCOMPARE(settings.bgColor(), QColor("#123456"));
    QCOMPARE(settings.surfaceContainerLowest(), QColor("#123456"));
    // Container colors harmonize with selected background color
    QCOMPARE(settings.surfaceColor().hue(), QColor("#123456").hue());
    QVERIFY(settings.surfaceColor().lightness() >
            QColor("#123456").lightness());
    QVERIFY(settings.surfaceAltColor().lightness() >
            settings.surfaceColor().lightness());

    // Reset Background Color & verify M3 Dark 5-tier tonal ramp
    settings.resetBgColor();
    QVERIFY(settings.customBgColor().isEmpty());
    QCOMPARE(settings.bgColor(), QColor("#0d0d11"));
    QCOMPARE(settings.surfaceContainerLowest(), QColor("#0e0c0c"));
    QCOMPARE(settings.surfaceContainerLow(), QColor("#181414"));
    QCOMPARE(settings.surfaceContainer(), QColor("#201a1a"));
    QCOMPARE(settings.surfaceContainerHigh(), QColor("#2b2323"));
    QCOMPARE(settings.surfaceContainerHighest(), QColor("#362c2c"));
    QCOMPARE(settings.surfaceColor(), settings.surfaceContainerLow());
    QCOMPARE(settings.surfaceAltColor(), settings.surfaceContainer());
    QCOMPARE(settings.inputColor(), settings.surfaceContainerHigh());

    // Verify M3 Light 5-tier tonal ramp
    settings.setThemeMode(1); // Light mode
    QVERIFY(!settings.isEffectiveDark());
    QCOMPARE(settings.surfaceContainerLowest(), QColor("#ffffff"));
    QCOMPARE(settings.surfaceContainerLow(), QColor("#f7f2f2"));
    QCOMPARE(settings.surfaceContainer(), QColor("#f1ecec"));
    QCOMPARE(settings.surfaceContainerHigh(), QColor("#ebe5e5"));
    QCOMPARE(settings.surfaceContainerHighest(), QColor("#e4dede"));
    QCOMPARE(settings.surfaceColor(), settings.surfaceContainerLow());
    QCOMPARE(settings.surfaceAltColor(), settings.surfaceContainer());
    QCOMPARE(settings.inputColor(), settings.surfaceContainerHigh());
    settings.setThemeMode(0);

    // 3. Test Sidebar Sync
    settings.setCustomBgColor("#000000");
    settings.setSyncSidebarColor(true);
    QVERIFY(settings.syncSidebarColor());
    QCOMPARE(settings.sidebarColor(), settings.bgColor());

    // 4. Test Independent Custom Sidebar Color
    settings.setSyncSidebarColor(false);
    settings.setCustomSidebarColor("#1e232d");
    // Explicitly setting custom sidebar color automatically sets sync to false
    QVERIFY(!settings.syncSidebarColor());
    QCOMPARE(settings.customSidebarColor(), QString("#1e232d"));
    QCOMPARE(settings.sidebarColor(), QColor("#1e232d"));

    // Reset Sidebar Color
    settings.resetSidebarColor();
    QVERIFY(settings.customSidebarColor().isEmpty());
    QCOMPARE(settings.sidebarColor(), QColor("#111116"));

    // 5. Test Accent Color invokable & onPrimary / secondaryContainer
    settings.setAccentColor(QColor("#d71920"));
    QCOMPARE(settings.onPrimary(), QColor("#ffffff"));
    QVERIFY(settings.secondaryContainer().isValid());
    QVERIFY(settings.onSecondaryContainer().lightnessF() >
            settings.secondaryContainer().lightnessF());

    settings.setAccentColor(QColor("#38bdf8"));
    QCOMPARE(settings.accentColor(), QColor("#38bdf8"));
    QVERIFY(settings.onPrimary().lightnessF() < 0.25f);

    settings.setAccentColor(QColor("#ec4899"));
    QCOMPARE(settings.accentColor(), QColor("#ec4899"));

    // Clean up
    settings.resetBgColor();
    settings.resetSidebarColor();
    settings.setSyncSidebarColor(false);
    settings.setAccentColor(QColor(QStringLiteral("#d71920")));
    settings.setThemeMode(0);
  }

  void testShowGameNameSetting() {
    AppSettings settings;
    settings.setShowGameName(false);
    QCOMPARE(settings.showGameName(), false);

    bool signalFired = false;
    QObject::connect(&settings, &AppSettings::cardStyleChanged,
                     [&]() { signalFired = true; });

    settings.setShowGameName(true);
    QCOMPARE(settings.showGameName(), true);
    QVERIFY(signalFired);

    settings.setShowGameName(false);
    QCOMPARE(settings.showGameName(), false);
  }

  void testGamepadAutoDetectionIconsAndInputNavigation() {
    // 1. Controller type auto-detection (PlayStation vs Xbox vs vendor IDs &
    // names)
    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("Unknown Pad"), 0, SDL_CONTROLLER_TYPE_PS4),
             QStringLiteral("playstation"));
    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("Unknown Pad"), 0, SDL_CONTROLLER_TYPE_PS5),
             QStringLiteral("playstation"));
    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("Sony Controller"), 0x054c,
                 SDL_CONTROLLER_TYPE_UNKNOWN),
             QStringLiteral("playstation"));
    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("DualSense Wireless Controller"), 0,
                 SDL_CONTROLLER_TYPE_UNKNOWN),
             QStringLiteral("playstation"));
    QCOMPARE(
        ControllerManager::detectControllerTypeFromInfo(
            QStringLiteral("PS4 Controller"), 0, SDL_CONTROLLER_TYPE_UNKNOWN),
        QStringLiteral("playstation"));

    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("Xbox Pad"), 0, SDL_CONTROLLER_TYPE_XBOXONE),
             QStringLiteral("xbox"));
    QCOMPARE(
        ControllerManager::detectControllerTypeFromInfo(
            QStringLiteral("Controller"), 0x045e, SDL_CONTROLLER_TYPE_UNKNOWN),
        QStringLiteral("xbox"));
    QCOMPARE(ControllerManager::detectControllerTypeFromInfo(
                 QStringLiteral("Xbox Wireless Controller"), 0,
                 SDL_CONTROLLER_TYPE_UNKNOWN),
             QStringLiteral("xbox"));
    QCOMPARE(
        ControllerManager::detectControllerTypeFromInfo(
            QStringLiteral("Generic Gamepad"), 0, SDL_CONTROLLER_TYPE_UNKNOWN),
        QStringLiteral("xbox"));

    // 2. Dynamic icons & controllerType override
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    DatabaseManager db(dir.filePath("gamepad_nav_test.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dlMgr;
    RunnerManager runnerMgr(&db, &settings, &dlMgr);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dlMgr);
    ControllerManager ctrlMgr(&db, &settings,
                              std::make_unique<MockUinputBackend>());
    SteamGridDbService sgdb(&settings, &dlMgr);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gameMgr(&db, &settings, &runnerMgr, &prefixMgr, &sgdb,
                        &pipeline);
    UiController uiCtrl(&db, &settings, &dlMgr, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gameMgr);

    ctrlMgr.setControllerTypeOverride(QStringLiteral("playstation"));
    QCOMPARE(ctrlMgr.controllerType(), QStringLiteral("playstation"));
    QVERIFY(ctrlMgr.isPlayStation());
    QVERIFY(!ctrlMgr.isXbox());
    QCOMPARE(ctrlMgr.settingsIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/ps/options.svg"));
    QCOMPARE(ctrlMgr.tabLeftIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/ps/l1.svg"));
    QCOMPARE(ctrlMgr.tabLeftTriggerIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/ps/l2.svg"));
    QCOMPARE(ctrlMgr.tabRightIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/ps/r1.svg"));
    QCOMPARE(ctrlMgr.tabRightTriggerIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/ps/r2.svg"));

    ctrlMgr.setControllerTypeOverride(QStringLiteral("xbox"));
    QCOMPARE(ctrlMgr.controllerType(), QStringLiteral("xbox"));
    QVERIFY(!ctrlMgr.isPlayStation());
    QVERIFY(ctrlMgr.isXbox());
    QCOMPARE(ctrlMgr.settingsIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/xbox/xbox-menu.svg"));
    QCOMPARE(ctrlMgr.tabLeftIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/xbox/lb.svg"));
    QCOMPARE(ctrlMgr.tabLeftTriggerIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/xbox/lt.svg"));
    QCOMPARE(ctrlMgr.tabRightIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/xbox/rb.svg"));
    QCOMPARE(ctrlMgr.tabRightTriggerIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/xbox/rt.svg"));

    QCOMPARE(ctrlMgr.confirmIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-down.svg"));
    QCOMPARE(ctrlMgr.cancelIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-right.svg"));
    QCOMPARE(ctrlMgr.optionsIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-left.svg"));
    QCOMPARE(ctrlMgr.searchIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-up.svg"));
    QCOMPARE(ctrlMgr.dpadUpIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/dpad-up.svg"));
    QCOMPARE(ctrlMgr.leftAnalogIconSource(),
             QStringLiteral("qrc:/tsuki_app/icons/gamepad/left-analog.svg"));

    // 3. SDL button signals & trigger hysteresis + UiController activeInputType
    // switching
    QSignalSpy optionsSpy(&ctrlMgr, &ControllerManager::optionsActionRequested);
    QSignalSpy searchSpy(&ctrlMgr, &ControllerManager::searchActionRequested);
    QSignalSpy settingsSpy(&ctrlMgr,
                           &ControllerManager::settingsActionRequested);
    QSignalSpy tabLeftSpy(&ctrlMgr, &ControllerManager::tabLeftRequested);
    QSignalSpy tabRightSpy(&ctrlMgr, &ControllerManager::tabRightRequested);
    QSignalSpy inputSpy(&ctrlMgr, &ControllerManager::gamepadInputReceived);

    // Start in keyboard mode
    uiCtrl.setActiveInputType(QStringLiteral("keyboard"));
    QCOMPARE(uiCtrl.activeInputType(), QStringLiteral("keyboard"));
    QVERIFY(!uiCtrl.isGamepadActive());

    // Simulate PlayStation gamepad press -> UiController switches
    // activeInputType to playstation
    ctrlMgr.setControllerTypeOverride(QStringLiteral("playstation"));
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_X);
    QCOMPARE(optionsSpy.count(), 1);
    QCOMPARE(inputSpy.count(), 1);
    QCOMPARE(uiCtrl.activeInputType(), QStringLiteral("playstation"));
    QVERIFY(uiCtrl.isGamepadActive());
    QVERIFY(uiCtrl.isKeyboardNavActive());

    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_Y);
    QCOMPARE(searchSpy.count(), 1);

    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_START);
    QCOMPARE(settingsSpy.count(), 1);

    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    QCOMPARE(tabLeftSpy.count(), 1);
    QCOMPARE(tabRightSpy.count(), 1);

    // Trigger hysteresis: L2/R2 fire once above 16000, stay latched at 18000,
    // reset below 8000
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 20000);
    QCOMPARE(tabLeftSpy.count(), 2);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 18000);
    QCOMPARE(tabLeftSpy.count(), 2);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 4000);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 20000);
    QCOMPARE(tabLeftSpy.count(), 3);

    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 20000);
    QCOMPARE(tabRightSpy.count(), 2);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 18000);
    QCOMPARE(tabRightSpy.count(), 2);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 4000);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 20000);
    QCOMPARE(tabRightSpy.count(), 3);

    // Switch controller override to Xbox and trigger button -> activeInputType
    // tracks xbox
    ctrlMgr.setControllerTypeOverride(QStringLiteral("xbox"));
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_A);
    QCOMPARE(uiCtrl.activeInputType(), QStringLiteral("xbox"));
    QVERIFY(uiCtrl.isGamepadActive());

    // Switching back to keyboard disables gamepad prompts
    uiCtrl.setActiveInputType(QStringLiteral("keyboard"));
    QCOMPARE(uiCtrl.activeInputType(), QStringLiteral("keyboard"));
    QVERIFY(!uiCtrl.isGamepadActive());

    // While a game is running, controller input must not trigger Tsuki UI
    // navigation
    ctrlMgr.setGameRunning(true);
    QVERIFY(ctrlMgr.isGameRunning());
    const int settingsBefore = settingsSpy.count();
    const int tabLeftBefore = tabLeftSpy.count();
    const int tabRightBefore = tabRightSpy.count();
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_START);
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_A);
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 20000);
    ctrlMgr.handleAxisMotion(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 20000);
    QCOMPARE(settingsSpy.count(), settingsBefore);
    QCOMPARE(tabLeftSpy.count(), tabLeftBefore);
    QCOMPARE(tabRightSpy.count(), tabRightBefore);

    // Stopping the game re-enables UI controller navigation
    ctrlMgr.setGameRunning(false);
    QVERIFY(!ctrlMgr.isGameRunning());
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_START);
    QCOMPARE(settingsSpy.count(), settingsBefore + 1);
  }

  void testUiControllerInputSwitchingAndQmlNavigation() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("test_ui_nav.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    const QString gameId = gm.addGame("Test Game", "/games/test.exe");
    QVERIFY(!gameId.isEmpty());

    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm);

    QQuickWindow win;
    win.resize(1280, 820);

    // 1. KeyPress (Down, Space, Tab) activates keyboard nav and hides cursor
    QKeyEvent keyDown(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QCoreApplication::sendEvent(&win, &keyDown);
    QVERIFY(uiCtrl.isKeyboardNavActive());
    QCOMPARE(uiCtrl.activeInputType(), QStringLiteral("keyboard"));
    QVERIFY(QGuiApplication::overrideCursor() != nullptr);
    QCOMPARE(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor);

    // 2. MouseMove with >= 2px delta immediately deactivates keyboard nav and
    // restores cursor
    QMouseEvent move1(QEvent::MouseMove, QPointF(100, 100), QPointF(100, 100),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&win, &move1);
    QVERIFY(!uiCtrl.isKeyboardNavActive());
    QVERIFY(QGuiApplication::overrideCursor() == nullptr);

    // 3. Space key re-activates keyboard nav
    QKeyEvent keySpace(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier,
                       QStringLiteral(" "));
    QCoreApplication::sendEvent(&win, &keySpace);
    QVERIFY(uiCtrl.isKeyboardNavActive());

    // 4. Wheel event immediately deactivates keyboard nav
    QWheelEvent wheel(QPointF(100, 100), QPointF(100, 100), QPoint(0, 0),
                      QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                      Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&win, &wheel);
    QVERIFY(!uiCtrl.isKeyboardNavActive());

    // 5. Tab key activates keyboard nav
    QKeyEvent keyTab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    QCoreApplication::sendEvent(&win, &keyTab);
    QVERIFY(uiCtrl.isKeyboardNavActive());

    // 6. Small MouseMove delta >= 2px after initial position deactivates again
    QMouseEvent move2(QEvent::MouseMove, QPointF(105, 105), QPointF(105, 105),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&win, &move2);
    QVERIFY(!uiCtrl.isKeyboardNavActive());

    // 7. Load GameDetailPage.qml & SettingsPage.qml and verify zero QML errors
    // + M3TextField nav
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QQmlComponent settingsComp(&engine, resolveQmlUrl(QStringLiteral(
                                            "src/qml/pages/SettingsPage.qml")));
    QVERIFY2(settingsComp.errors().isEmpty(),
             qPrintable(settingsComp.errorString()));
    QScopedPointer<QObject> settingsObj(settingsComp.create());
    QVERIFY(settingsObj != nullptr);
    auto *settingsItem = qobject_cast<QQuickItem *>(settingsObj.get());
    QVERIFY(settingsItem != nullptr);
    settingsItem->setParentItem(win.contentItem());
    settingsItem->setSize(QSizeF(1280, 820));

    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.errors().isEmpty(),
             qPrintable(detailComp.errorString()));
    QScopedPointer<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), gameId}}));
    QVERIFY(detailObj != nullptr);
    auto *detailItem = qobject_cast<QQuickItem *>(detailObj.get());
    QVERIFY(detailItem != nullptr);
    detailItem->setParentItem(win.contentItem());
    detailItem->setSize(QSizeF(1280, 820));

    win.show();
    QCoreApplication::processEvents();

    // Navigate down from primaryActionBtn -> tabsBar -> titleField ->
    // exePathField Verifies titleField (M3TextField wrapper) does NOT freeze
    // isTextInputActive()
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();

    QVariant isEditingVar;
    QVERIFY(QMetaObject::invokeMethod(detailObj.get(), "isTextInputActive",
                                      Q_RETURN_ARG(QVariant, isEditingVar)));
    QVERIFY(!isEditingVar.toBool());

    // Must still be able to press Down past titleField onto exePathField!
    QObject *focusOnTitle = win.activeFocusItem();
    QVERIFY(focusOnTitle != nullptr);
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QObject *focusAfterDown = win.activeFocusItem();
    QVERIFY(focusAfterDown != nullptr);
    QVERIFY(focusAfterDown != focusOnTitle);

    // Move mouse >= 2px while detail page is open -> immediately hides keyboard
    // nav
    QMouseEvent moveHide(QEvent::MouseMove, QPointF(250, 250),
                         QPointF(250, 250), Qt::NoButton, Qt::NoButton,
                         Qt::NoModifier);
    QCoreApplication::sendEvent(&win, &moveHide);
    QVERIFY(!uiCtrl.isKeyboardNavActive());

    // 8. Verify showNavigationHud setting toggles NavigationHudBar showBar and
    // emits signal
    const bool origHud = settings.showNavigationHud();
    QSignalSpy behaviorSpy(&settings, &AppSettings::behaviorChanged);
    QQmlComponent hudComp(&engine,
                          resolveQmlUrl(QStringLiteral(
                              "src/qml/components/NavigationHudBar.qml")));
    QVERIFY2(hudComp.errors().isEmpty(), qPrintable(hudComp.errorString()));
    QScopedPointer<QObject> hudObj(hudComp.create());
    QVERIFY(hudObj != nullptr);

    settings.setShowNavigationHud(true);
    uiCtrl.setKeyboardNavActive(true);
    QCOMPARE(hudObj->property("showBar").toBool(), true);
    settings.setShowNavigationHud(false);
    QCOMPARE(hudObj->property("showBar").toBool(), false);
    QVERIFY(behaviorSpy.count() >= 1);
    settings.setShowNavigationHud(origHud);

    // 9. Verify RunnersView.qml compiles/loads cleanly with active downloads
    // navigation
    QQmlComponent runnersComp(&engine, resolveQmlUrl(QStringLiteral(
                                           "src/qml/pages/RunnersView.qml")));
    QVERIFY2(runnersComp.errors().isEmpty(),
             qPrintable(runnersComp.errorString()));
    QScopedPointer<QObject> runnersObj(runnersComp.create());
    QVERIFY(runnersObj != nullptr);
  }

  void testGamescopeSupportAndPipeline() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Backup global QSettings keys modified by this test
    QSettings rawSettings(QStringLiteral("Tsuki"),
                          QStringLiteral("TsukiLauncher"));
    const bool hadGsDefault =
        rawSettings.contains(QStringLiteral("performance/gamescope"));
    const QVariant oldGsDefault =
        rawSettings.value(QStringLiteral("performance/gamescope"));
    const bool hadGsCfg =
        rawSettings.contains(QStringLiteral("performance/gamescopeConfig"));
    const QVariant oldGsCfg =
        rawSettings.value(QStringLiteral("performance/gamescopeConfig"));
    const QByteArray oldPath = qgetenv("PATH");

    auto restoreEnv = qScopeGuard([&]() {
      if (hadGsDefault)
        rawSettings.setValue(QStringLiteral("performance/gamescope"),
                             oldGsDefault);
      else
        rawSettings.remove(QStringLiteral("performance/gamescope"));
      if (hadGsCfg)
        rawSettings.setValue(QStringLiteral("performance/gamescopeConfig"),
                             oldGsCfg);
      else
        rawSettings.remove(QStringLiteral("performance/gamescopeConfig"));
      qputenv("PATH", oldPath);
    });

    rawSettings.remove(QStringLiteral("performance/gamescope"));
    rawSettings.remove(QStringLiteral("performance/gamescopeConfig"));

    // 1. GamescopeConfig JSON round-trip and normalization bounds
    GameRecord rec;
    rec.id = QStringLiteral("gs-json-test");
    rec.gamescopeState = 1;
    rec.gamescope.inheritGlobal = false;
    rec.gamescope.windowMode = QStringLiteral("borderless");
    rec.gamescope.outputWidth = 2560;
    rec.gamescope.outputHeight = 1440;
    rec.gamescope.internalWidth = 1920;
    rec.gamescope.internalHeight = 1080;
    rec.gamescope.filter = QStringLiteral("fsr");
    rec.gamescope.fsrSharpness = 99; // Should clamp to 20
    rec.gamescope.scaler = QStringLiteral("integer");
    rec.gamescope.fpsLimit = 120;
    rec.gamescope.unfocusedFpsLimit = 30;
    rec.gamescope.adaptiveSync = true;
    rec.gamescope.hdrEnabled = true;
    rec.gamescope.forceGrabCursor = true;
    rec.gamescope.mouseSensitivity = 9.0; // Should clamp to 5.0
    rec.gamescope.mangoapp = false;
    rec.gamescope.backend = QStringLiteral("wayland");
    rec.gamescope.exposeWayland = true;
    rec.gamescope.extraArgs = QStringLiteral(" --rt ");
    rec.gamescope.normalize();

    QCOMPARE(rec.gamescope.fsrSharpness, 20);
    QCOMPARE(rec.gamescope.mouseSensitivity, 5.0);
    QCOMPARE(rec.gamescope.extraArgs, QStringLiteral("--rt"));

    GameRecord restored;
    restored.applyLaunchConfigJson(rec.launchConfigToJson());
    QCOMPARE(restored.gamescopeState, 1);
    QVERIFY(restored.gamescope == rec.gamescope);

    // 2. AppSettings global Gamescope default is false by default & persists
    // cleanly
    AppSettings settings;
    QCOMPARE(settings.gamescopeDefault(), false);
    settings.setGamescopeDefault(true);
    QVariantMap customGlobal = settings.defaultGamescopeConfig();
    customGlobal[QStringLiteral("windowMode")] = QStringLiteral("borderless");
    customGlobal[QStringLiteral("fpsLimit")] = 60;
    settings.setDefaultGamescopeConfig(customGlobal);

    AppSettings reloadedSettings;
    QCOMPARE(reloadedSettings.gamescopeDefault(), true);
    QCOMPARE(reloadedSettings.defaultGamescopeConfig()
                 .value(QStringLiteral("windowMode"))
                 .toString(),
             QStringLiteral("borderless"));
    QCOMPARE(reloadedSettings.defaultGamescopeConfig()
                 .value(QStringLiteral("fpsLimit"))
                 .toInt(),
             60);

    reloadedSettings.resetDefaultGamescopeConfig();
    QCOMPARE(reloadedSettings.defaultGamescopeConfig()
                 .value(QStringLiteral("windowMode"))
                 .toString(),
             QStringLiteral("fullscreen"));
    settings.setGamescopeDefault(false);

    // 3. Create deterministic mock executables in temporary bin dir
    const QString mockBinDir = tmpDir.filePath(QStringLiteral("mock_bin"));
    QVERIFY(QDir().mkpath(mockBinDir));
    auto makeExec = [&](const QString &name) -> QString {
      const QString p = mockBinDir + QLatin1Char('/') + name;
      QFile f(p);
      if (!f.open(QIODevice::WriteOnly))
        return QString();
      f.write("#!/bin/sh\nexit 0\n");
      f.close();
      if (!QFile::setPermissions(p, QFile::ReadOwner | QFile::WriteOwner |
                                        QFile::ExeOwner | QFile::ReadGroup |
                                        QFile::ExeGroup)) {
        return QString();
      }
      return p;
    };
    const QString mockGamescope = makeExec(QStringLiteral("gamescope"));
    const QString mockMangohud = makeExec(QStringLiteral("mangohud"));
    const QString mockGamemode = makeExec(QStringLiteral("gamemoderun"));
    const QString nativeGameBin = makeExec(QStringLiteral("native_game"));
    QVERIFY(!mockGamescope.isEmpty());
    QVERIFY(!mockMangohud.isEmpty());
    QVERIFY(!mockGamemode.isEmpty());
    QVERIFY(!nativeGameBin.isEmpty());

    qputenv("PATH", mockBinDir.toUtf8() + ":" + oldPath);

    DatabaseManager db(tmpDir.filePath(QStringLiteral("gs.db")));
    QVERIFY(db.initialize());
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    // 4. DiagnosticsManager reports gamescope availability
    QVERIFY(diagMgr.gamescopeAvailable());
    bool foundGsCheck = false;
    for (const QVariant &item : diagMgr.systemChecks()) {
      const QVariantMap m = item.toMap();
      if (m.value(QStringLiteral("name"))
              .toString()
              .contains(QStringLiteral("Gamescope"), Qt::CaseInsensitive)) {
        foundGsCheck = true;
        QCOMPARE(m.value(QStringLiteral("ok")).toBool(), true);
        QVERIFY(m.value(QStringLiteral("detail"))
                    .toString()
                    .contains(mockGamescope));
      }
    }
    QVERIFY(foundGsCheck);

    // 5. GameManager::updateGameDetails persists ONLY Gamescope changes
    const QString winGameId = gm.addGame(QStringLiteral("Proton Title"),
                                         QStringLiteral("/games/win.exe"));
    QVERIFY(!winGameId.isEmpty());
    QVariantMap gsMap;
    gsMap[QStringLiteral("inheritGlobal")] = false;
    gsMap[QStringLiteral("windowMode")] = QStringLiteral("fullscreen");
    gsMap[QStringLiteral("outputWidth")] = 1920;
    gsMap[QStringLiteral("outputHeight")] = 1080;
    gsMap[QStringLiteral("internalWidth")] = 1280;
    gsMap[QStringLiteral("internalHeight")] = 720;
    gsMap[QStringLiteral("filter")] = QStringLiteral("fsr");
    gsMap[QStringLiteral("fsrSharpness")] = 3;
    gsMap[QStringLiteral("scaler")] = QStringLiteral("integer");
    gsMap[QStringLiteral("fpsLimit")] = 60;
    gsMap[QStringLiteral("unfocusedFpsLimit")] = 15;
    gsMap[QStringLiteral("adaptiveSync")] = true;
    gsMap[QStringLiteral("hdrEnabled")] = true;
    gsMap[QStringLiteral("forceGrabCursor")] = true;
    gsMap[QStringLiteral("mouseSensitivity")] = 1.4;
    gsMap[QStringLiteral("mangoapp")] = true;
    gsMap[QStringLiteral("backend")] = QStringLiteral("wayland");
    gsMap[QStringLiteral("exposeWayland")] = true;
    gsMap[QStringLiteral("extraArgs")] = QStringLiteral("--rt -O \"DP-1\"");

    QVERIFY(gm.updateGameDetails(
        winGameId, QVariantMap{{QStringLiteral("gamescopeState"), 1},
                               {QStringLiteral("gamescope"), gsMap},
                               {QStringLiteral("mangohudState"), 1},
                               {QStringLiteral("gamemodeState"), 1},
                               {QStringLiteral("virtualDesktop"), true}}));

    auto winGameOpt = db.getGame(winGameId);
    QVERIFY(winGameOpt.has_value());
    QCOMPARE(winGameOpt->gamescopeState, 1);
    QCOMPARE(winGameOpt->gamescope.inheritGlobal, false);
    QCOMPARE(winGameOpt->gamescope.filter, QStringLiteral("fsr"));
    QCOMPARE(winGameOpt->gamescope.fsrSharpness, 3);
    QCOMPARE(winGameOpt->gamescope.hdrEnabled, true);

    // 6. LaunchPipeline Wine/Proton plan with Gamescope + MangoApp + GameMode +
    // HDR
    RunnerRecord protonRunner;
    protonRunner.id = QStringLiteral("proton-ge");
    protonRunner.name = QStringLiteral("GE-Proton");
    protonRunner.type = QStringLiteral("proton-ge");
    protonRunner.binaryPath = QStringLiteral("/opt/proton-ge/proton");
    PrefixRecord prefix;
    prefix.id = QStringLiteral("pfx-1");
    prefix.path = tmpDir.filePath(QStringLiteral("pfx"));
    prefix.arch = QStringLiteral("win64");

    const bool prevGsUmu = settings.umuDefault();
    auto restoreGsUmu =
        qScopeGuard([&]() { settings.setUmuDefault(prevGsUmu); });
    settings.setUmuDefault(false);

    const LaunchPlan gsPlan =
        pipeline.buildLaunchPlan(*winGameOpt, protonRunner, prefix);
    QVERIFY(gsPlan.usesGamescope);
    QCOMPARE(gsPlan.program, mockGamemode);
    QCOMPARE(gsPlan.environment.value(QStringLiteral("DXVK_HDR")),
             QStringLiteral("1"));
    QVERIFY(!gsPlan.environment.contains(
        QStringLiteral("MANGOHUD"))); // --mangoapp replaces MANGOHUD=1

    const int gsIdx = gsPlan.arguments.indexOf(mockGamescope);
    const int sepIdx = gsPlan.arguments.indexOf(QStringLiteral("--"));
    const int protonIdx = gsPlan.arguments.indexOf(protonRunner.binaryPath);
    QVERIFY(gsIdx >= 0);
    QVERIFY(sepIdx > gsIdx);
    QVERIFY(protonIdx == sepIdx + 1);
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--mangoapp")));
    QVERIFY(!gsPlan.arguments.contains(mockMangohud));
    QVERIFY(!gsPlan.arguments.contains(QStringLiteral(
        "explorer"))); // Virtual desktop suppressed under Gamescope
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-f")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-W")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("1920")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-w")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("1280")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-F")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("fsr")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--fsr-sharpness")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-S")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("integer")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-r")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("60")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-o")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("15")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--adaptive-sync")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--hdr-enabled")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--force-grab-cursor")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-s")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("1.4")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--backend")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("wayland")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--expose-wayland")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("--rt")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("-O")));
    QVERIFY(gsPlan.arguments.contains(QStringLiteral("DP-1")));

    // 7. Disabling mangoapp falls back to external mangohud after '--'
    GameRecord extMangoGame = *winGameOpt;
    extMangoGame.gamescope.mangoapp = false;
    const LaunchPlan extPlan =
        pipeline.buildLaunchPlan(extMangoGame, protonRunner, prefix);
    QCOMPARE(extPlan.environment.value(QStringLiteral("MANGOHUD")),
             QStringLiteral("1"));
    QVERIFY(!extPlan.arguments.contains(QStringLiteral("--mangoapp")));
    const int extSep = extPlan.arguments.indexOf(QStringLiteral("--"));
    const int extMango = extPlan.arguments.indexOf(mockMangohud);
    const int extProton = extPlan.arguments.indexOf(protonRunner.binaryPath);
    QVERIFY(extSep >= 0);
    QCOMPARE(extMango, extSep + 1);
    QCOMPARE(extProton, extSep + 2);

    // 7b. Bare '--' in extraArgs is stripped while surrounding flags stay
    // intact
    GameRecord sepStripGame = *winGameOpt;
    sepStripGame.gamescope.extraArgs = QStringLiteral("--rt -- -O \"DP-1\"");
    const LaunchPlan sepStripPlan =
        pipeline.buildLaunchPlan(sepStripGame, protonRunner, prefix);
    QCOMPARE(sepStripPlan.arguments.count(QStringLiteral("--")), 1);
    const int strippedSepIdx =
        sepStripPlan.arguments.indexOf(QStringLiteral("--"));
    QVERIFY(strippedSepIdx >
            sepStripPlan.arguments.indexOf(QStringLiteral("--rt")));
    QVERIFY(strippedSepIdx >
            sepStripPlan.arguments.indexOf(QStringLiteral("-O")));
    QVERIFY(strippedSepIdx >
            sepStripPlan.arguments.indexOf(QStringLiteral("DP-1")));

    // 8. Native Linux game inheriting global Gamescope default (-1 &
    // inheritGlobal=true)
    const QString nativeId =
        gm.addNativeGame(QStringLiteral("Native Game"), nativeGameBin,
                         tmpDir.path(), QStringLiteral("--test-flag"));
    QVERIFY(!nativeId.isEmpty());
    auto nativeOpt = db.getGame(nativeId);
    QVERIFY(nativeOpt.has_value());

    settings.setGamescopeDefault(false);
    const LaunchPlan nativeOff = pipeline.buildNativeLaunchPlan(*nativeOpt);
    QVERIFY(!nativeOff.usesGamescope);
    QCOMPARE(nativeOff.program, nativeGameBin);

    settings.setGamescopeDefault(true);
    QVariantMap borderlessDef = settings.defaultGamescopeConfig();
    borderlessDef[QStringLiteral("windowMode")] = QStringLiteral("borderless");
    settings.setDefaultGamescopeConfig(borderlessDef);
    const LaunchPlan nativeOn = pipeline.buildNativeLaunchPlan(*nativeOpt);
    QVERIFY(nativeOn.usesGamescope);
    QCOMPARE(nativeOn.program, mockGamescope);
    QVERIFY(nativeOn.arguments.contains(QStringLiteral("-b")));
    QVERIFY(nativeOn.arguments.contains(nativeGameBin));
    QVERIFY(nativeOn.arguments.contains(QStringLiteral("--test-flag")));

    // 9. Missing gamescope binary fails clearly via launchGame()
    qputenv("PATH", "");
    diagMgr.runSystemDiagnostics();
    QVERIFY(!diagMgr.gamescopeAvailable());

    QSignalSpy failedSpy(&pipeline, &LaunchPipeline::gameLaunchFailed);
    QVERIFY(!pipeline.launchGame(nativeId));
    QCOMPARE(failedSpy.count(), 1);
    QVERIFY(failedSpy.at(0).at(1).toString().contains(
        QStringLiteral("gamescope"), Qt::CaseInsensitive));
  }

  void testGamescopeQmlUiAndNavigation() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    QSettings rawSettings(QStringLiteral("Tsuki"),
                          QStringLiteral("TsukiLauncher"));
    const bool hadGsDefault =
        rawSettings.contains(QStringLiteral("performance/gamescope"));
    const QVariant oldGsDefault =
        rawSettings.value(QStringLiteral("performance/gamescope"));
    const bool hadGsCfg =
        rawSettings.contains(QStringLiteral("performance/gamescopeConfig"));
    const QVariant oldGsCfg =
        rawSettings.value(QStringLiteral("performance/gamescopeConfig"));
    auto restore = qScopeGuard([&]() {
      if (hadGsDefault)
        rawSettings.setValue(QStringLiteral("performance/gamescope"),
                             oldGsDefault);
      else
        rawSettings.remove(QStringLiteral("performance/gamescope"));
      if (hadGsCfg)
        rawSettings.setValue(QStringLiteral("performance/gamescopeConfig"),
                             oldGsCfg);
      else
        rawSettings.remove(QStringLiteral("performance/gamescopeConfig"));
    });
    rawSettings.remove(QStringLiteral("performance/gamescope"));
    rawSettings.remove(QStringLiteral("performance/gamescopeConfig"));

    DatabaseManager db(tmpDir.filePath(QStringLiteral("gs_qml.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    const QString gameId = gm.addGame(QStringLiteral("Hollow Knight"),
                                      QStringLiteral("/games/hk.exe"));
    QVERIFY(!gameId.isEmpty());

    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm);

    QQuickWindow win;
    win.resize(1280, 820);

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    // Load SettingsPage and confirm Gamescope rows are present and indexed
    // cleanly
    QQmlComponent settingsComp(&engine, resolveQmlUrl(QStringLiteral(
                                            "src/qml/pages/SettingsPage.qml")));
    QVERIFY2(settingsComp.errors().isEmpty(),
             qPrintable(settingsComp.errorString()));
    QScopedPointer<QObject> settingsObj(settingsComp.create());
    QVERIFY(settingsObj != nullptr);
    QVERIFY(settingsObj->findChild<QQuickItem *>(
                QStringLiteral("gamescopeDefaultRow")) != nullptr);
    QVERIFY(settingsObj->findChild<QQuickItem *>(
                QStringLiteral("gamescopeDefaultsConfigRow")) != nullptr);

    // Load GameDetailPage and switch to Tab 2 (Performance & Controller)
    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.errors().isEmpty(),
             qPrintable(detailComp.errorString()));
    QScopedPointer<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), gameId}}));
    QVERIFY(detailObj != nullptr);
    auto *detailItem = qobject_cast<QQuickItem *>(detailObj.get());
    QVERIFY(detailItem != nullptr);
    detailItem->setParentItem(win.contentItem());
    detailItem->setSize(QSizeF(1280, 820));

    win.show();
    QCoreApplication::processEvents();

    detailObj->setProperty("activeTab", 2);
    QCoreApplication::processEvents();

    auto *gsToggle =
        detailItem->findChild<QQuickItem *>(QStringLiteral("gamescopeToggle"));
    auto *gsCustomizeBtn = detailItem->findChild<QQuickItem *>(
        QStringLiteral("gamescopeCustomizeBtn"));
    auto *gsDialog =
        detailObj->findChild<QObject *>(QStringLiteral("gamescopeDialog"));
    QVERIFY(gsToggle != nullptr);
    QVERIFY(gsCustomizeBtn != nullptr);
    QVERIFY(gsDialog != nullptr);

    // Disabled by default -> Customize button stays hidden
    QCOMPARE(gsToggle->property("checked").toBool(), false);
    QCOMPARE(gsCustomizeBtn->isVisible(), false);

    // Activate keyboard nav & toggle Gamescope ON -> Customize button appears &
    // DB persists
    uiCtrl.setKeyboardNavActive(true);
    gsToggle->forceActiveFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();

    QCOMPARE(gsToggle->property("checked").toBool(), true);
    QCOMPARE(gsCustomizeBtn->isVisible(), true);
    QCOMPARE(db.getGame(gameId)->gamescopeState, 1);

    // Left D-Pad/arrow moves cleanly onto Customize button; Return opens
    // GamescopeDialog
    QTest::keyClick(&win, Qt::Key_Left);
    QCoreApplication::processEvents();
    QCOMPARE(win.activeFocusItem(), gsCustomizeBtn);

    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    QTRY_COMPARE(gsDialog->property("visible").toBool(), true);
    QVERIFY(gsDialog->property("enter").value<QObject *>() != nullptr);
    QVERIFY(gsDialog->property("exit").value<QObject *>() != nullptr);
    QTRY_COMPARE(gsDialog->property("opened").toBool(), true);

    QVariant popupOpenVar;
    QVERIFY(QMetaObject::invokeMethod(detailObj.get(), "isAnyPopupOpen",
                                      Q_RETURN_ARG(QVariant, popupOpenVar)));
    QCOMPARE(popupOpenVar.toBool(), true);

    // Verify dialog styling, icons, right-aligned options, and keyboard/gamepad
    // nav inside dialog
    auto *dialogBg = gsDialog->property("background").value<QQuickItem *>();
    QVERIFY(dialogBg != nullptr);
    QCOMPARE(dialogBg->objectName(), QStringLiteral("gamescopeDialogBg"));
    QCOMPARE(dialogBg->property("radius").toDouble(), 12.0);

    auto *presetBtn = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopePresetBorderlessBtn"));
    auto *windowSeg = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopeWindowModeSeg"));
    auto *outCombo = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopeOutputResCombo"));
    auto *outWField = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopeOutputWField"));
    auto *sharpSlider = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopeSharpnessSlider"));
    auto *adaptiveToggle = gsDialog->findChild<QQuickItem *>(
        QStringLiteral("gamescopeAdaptiveSyncToggle"));
    auto *cancelBtn =
        gsDialog->findChild<QQuickItem *>(QStringLiteral("gamescopeCancelBtn"));
    auto *saveBtn =
        gsDialog->findChild<QQuickItem *>(QStringLiteral("gamescopeSaveBtn"));
    QVERIFY(presetBtn != nullptr);
    QVERIFY(windowSeg != nullptr);
    QVERIFY(outCombo != nullptr);
    QVERIFY(outWField != nullptr);
    QVERIFY(sharpSlider != nullptr);
    QVERIFY(adaptiveToggle != nullptr);
    QVERIFY(cancelBtn != nullptr);
    QVERIFY(saveBtn != nullptr);

    const bool initiallyConnected = ctrlMgr.isConnected();
    QVERIFY(!uiCtrl.isGamepadActive());
    QCOMPARE(cancelBtn->property("iconSource").toString(), QString());
    QCOMPARE(saveBtn->property("iconSource").toString(),
             QStringLiteral("qrc:/tsuki_app/icons/actions/check.svg"));

    const int virtualJoyIdx =
        SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 2, 11, 1);
    bool virtualAttached = (virtualJoyIdx >= 0);
    auto detachVirtual = qScopeGuard([&]() {
      if (virtualAttached) {
        SDL_JoystickDetachVirtual(virtualJoyIdx);
        ctrlMgr.refreshControllers();
        QCoreApplication::processEvents();
      }
    });
    if (virtualAttached) {
      ctrlMgr.refreshControllers();
      QCoreApplication::processEvents();
      QVERIFY(ctrlMgr.isConnected());

      // Keyboard navigation with controller plugged in must still hide gamepad
      // button icons
      QVERIFY(uiCtrl.isKeyboardNavActive());
      QVERIFY(!uiCtrl.isGamepadActive());
      QCOMPARE(cancelBtn->property("iconSource").toString(), QString());
      QCOMPARE(saveBtn->property("iconSource").toString(),
               QStringLiteral("qrc:/tsuki_app/icons/actions/check.svg"));

      // Switching to gamepad navigation shows gamepad icons on Cancel and Save
      uiCtrl.setActiveInputType(QStringLiteral("xbox"));
      uiCtrl.setKeyboardNavActive(true);
      QCoreApplication::processEvents();
      QVERIFY(uiCtrl.isGamepadActive());
      QCOMPARE(
          cancelBtn->property("iconSource").toString(),
          QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-right.svg"));
      QCOMPARE(saveBtn->property("iconSource").toString(),
               QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-up.svg"));

      // Mouse navigation hides gamepad icons even while controller stays
      // connected
      QMouseEvent mouseMove(QEvent::MouseMove, QPointF(240, 240),
                            QPointF(240, 240), Qt::NoButton, Qt::NoButton,
                            Qt::NoModifier);
      QCoreApplication::sendEvent(&win, &mouseMove);
      QCoreApplication::processEvents();
      QVERIFY(!uiCtrl.isKeyboardNavActive());
      QVERIFY(!uiCtrl.isGamepadActive());
      QCOMPARE(cancelBtn->property("iconSource").toString(), QString());
      QCOMPARE(saveBtn->property("iconSource").toString(),
               QStringLiteral("qrc:/tsuki_app/icons/actions/check.svg"));

      // Switching back to gamepad restores icons, then keyboard press hides
      // them again
      uiCtrl.setActiveInputType(QStringLiteral("playstation"));
      uiCtrl.setKeyboardNavActive(true);
      QCoreApplication::processEvents();
      QCOMPARE(
          cancelBtn->property("iconSource").toString(),
          QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-right.svg"));
      QCOMPARE(saveBtn->property("iconSource").toString(),
               QStringLiteral("qrc:/tsuki_app/icons/gamepad/gamepad-up.svg"));

      QTest::keyClick(&win, Qt::Key_Up);
      QCoreApplication::processEvents();
      QVERIFY(uiCtrl.isKeyboardNavActive());
      QVERIFY(!uiCtrl.isGamepadActive());
      QCOMPARE(cancelBtn->property("iconSource").toString(), QString());
      QCOMPARE(saveBtn->property("iconSource").toString(),
               QStringLiteral("qrc:/tsuki_app/icons/actions/check.svg"));

      if (!initiallyConnected) {
        SDL_JoystickDetachVirtual(virtualJoyIdx);
        virtualAttached = false;
        ctrlMgr.refreshControllers();
        QCoreApplication::processEvents();
        QVERIFY(!ctrlMgr.isConnected());
        QCOMPARE(cancelBtn->property("iconSource").toString(), QString());
        QCOMPARE(saveBtn->property("iconSource").toString(),
                 QStringLiteral("qrc:/tsuki_app/icons/actions/check.svg"));
      }
    }

    QCoreApplication::processEvents();
    auto verifyRightAlignedInCol = [](QQuickItem *ctrl, const char *name) {
      auto *row = ctrl ? ctrl->parentItem() : nullptr;
      auto *col = row ? row->parentItem() : nullptr;
      QVERIFY2(row != nullptr && col != nullptr, name);
      QTRY_VERIFY2(col->width() > 300.0, name);
      QTRY_VERIFY2(qAbs(row->width() - col->width()) < 1.0, name);
      QTRY_VERIFY2(qAbs((ctrl->x() + ctrl->width()) - row->width()) < 1.0,
                   name);
    };
    verifyRightAlignedInCol(outCombo, "gamescopeOutputResCombo");
    verifyRightAlignedInCol(adaptiveToggle, "gamescopeAdaptiveSyncToggle");

    QTRY_COMPARE(win.activeFocusItem(), presetBtn);

    // Navigate Down onto M3SegmentedButton (Window Mode): Right moves focus
    // highlight without changing mode until Enter is pressed
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(win.activeFocusItem(), windowSeg);
    QTest::keyClick(&win, Qt::Key_Right);
    QCoreApplication::processEvents();
    QCOMPARE(windowSeg->property("focusedIndex").toInt(), 1);
    QCOMPARE(gsDialog->property("windowMode").toString(),
             QStringLiteral("fullscreen"));
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    QCOMPARE(gsDialog->property("windowMode").toString(),
             QStringLiteral("borderless"));

    // Navigate Down onto Output Resolution combo -> open popup -> Esc closes
    // popup NOT dialog
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(win.activeFocusItem(), outCombo);

    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    auto *outPopup = outCombo->property("popup").value<QObject *>();
    QVERIFY(outPopup != nullptr);
    QTRY_COMPARE(outPopup->property("visible").toBool(), true);
    QTest::keyClick(&win, Qt::Key_Escape);
    QCoreApplication::processEvents();
    QTRY_COMPARE(outPopup->property("visible").toBool(), false);
    QCOMPARE(gsDialog->property("visible").toBool(), true);

    // Switching presets then selecting "Custom…" keeps custom resolution fields
    // synced (no stale text)
    outCombo->setProperty("selectedIndex", 3);
    QMetaObject::invokeMethod(outCombo, "selected", Q_ARG(int, 3));
    const int preset3W = gsDialog->property("outputWidth").toInt();
    QVERIFY(preset3W > 0);
    outCombo->setProperty("selectedIndex", 7);
    QMetaObject::invokeMethod(outCombo, "selected", Q_ARG(int, 7));
    QCoreApplication::processEvents();
    QCOMPARE(outWField->property("text").toString(), QString::number(preset3W));

    outCombo->setProperty("selectedIndex", 1);
    QMetaObject::invokeMethod(outCombo, "selected", Q_ARG(int, 1));
    const int preset1W = gsDialog->property("outputWidth").toInt();
    QVERIFY(preset1W > 0 && preset1W != preset3W);
    outCombo->setProperty("selectedIndex", 7);
    QMetaObject::invokeMethod(outCombo, "selected", Q_ARG(int, 7));
    QCoreApplication::processEvents();
    QCOMPARE(outWField->property("text").toString(), QString::number(preset1W));

    QMetaObject::invokeMethod(outCombo, "forceActiveFocus");
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QTRY_COMPARE(win.activeFocusItem(), outWField);

    // Apply 720p->1080p FSR preset, verify sharpness slider alignment,
    // Left/Right + Down exits slider, then Save immediately writes to database
    QVERIFY(QMetaObject::invokeMethod(
        gsDialog, "applyPreset",
        Q_ARG(QVariant, QVariant(QStringLiteral("fsr720")))));
    QCoreApplication::processEvents();
    verifyRightAlignedInCol(sharpSlider, "gamescopeSharpnessSlider");
    sharpSlider->forceActiveFocus();
    QCoreApplication::processEvents();
    QCOMPARE(gsDialog->property("fsrSharpness").toInt(), 3);
    // Browse mode: Right must NOT change slider value until Enter activates
    // adjust mode
    QTest::keyClick(&win, Qt::Key_Right);
    QCoreApplication::processEvents();
    QCOMPARE(sharpSlider->property("isAdjusting").toBool(), false);
    QCOMPARE(gsDialog->property("fsrSharpness").toInt(), 3);
    // Press Return to enter adjust mode, then Right/Left adjust value
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    QCOMPARE(sharpSlider->property("isAdjusting").toBool(), true);
    QTest::keyClick(&win, Qt::Key_Right);
    QCoreApplication::processEvents();
    QCOMPARE(gsDialog->property("fsrSharpness").toInt(), 4);
    QTest::keyClick(&win, Qt::Key_Left);
    QCoreApplication::processEvents();
    QCOMPARE(gsDialog->property("fsrSharpness").toInt(), 3);
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(sharpSlider->property("isAdjusting").toBool(), false);
    QVERIFY(win.activeFocusItem() != sharpSlider);

    saveBtn->forceActiveFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();

    QTRY_COMPARE(gsDialog->property("visible").toBool(), false);
    auto savedOpt = db.getGame(gameId);
    QVERIFY(savedOpt.has_value());
    QCOMPARE(savedOpt->gamescopeState, 1);
    QCOMPARE(savedOpt->gamescope.inheritGlobal, false);
    QCOMPARE(savedOpt->gamescope.outputWidth, 1920);
    QCOMPARE(savedOpt->gamescope.outputHeight, 1080);
    QCOMPARE(savedOpt->gamescope.internalWidth, 1280);
    QCOMPARE(savedOpt->gamescope.internalHeight, 720);
    QCOMPARE(savedOpt->gamescope.filter, QStringLiteral("fsr"));
    QCOMPARE(savedOpt->gamescope.fsrSharpness, 3);

    // Re-open dialog and verify gamepad Y button saves and closes via
    // searchActionRequested
    gsCustomizeBtn->forceActiveFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    QTRY_COMPARE(gsDialog->property("opened").toBool(), true);
    gsDialog->setProperty("hdrEnabled", true);
    QCoreApplication::processEvents();
    ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_Y);
    QCoreApplication::processEvents();
    QTRY_COMPARE(gsDialog->property("visible").toBool(), false);
    savedOpt = db.getGame(gameId);
    QVERIFY(savedOpt.has_value());
    QCOMPARE(savedOpt->gamescope.hdrEnabled, true);
  }

  void testM3FontsSymbolsAndComponents() {
    for (const char *resPath : {":/tsuki_app/fonts/Rubik-Regular.ttf",
                                ":/tsuki_app/fonts/Rubik-Medium.ttf",
                                ":/tsuki_app/fonts/Rubik-SemiBold.ttf",
                                ":/tsuki_app/fonts/Rubik-Bold.ttf"}) {
      QVERIFY2(QFile::exists(QString::fromLatin1(resPath)), resPath);
    }
    QVERIFY(!QFile::exists(
        QStringLiteral(":/tsuki_app/fonts/MaterialSymbolsRounded.ttf")));
    QVERIFY(!QFile::exists(
        QStringLiteral(":/tsuki_app/fonts/JetBrainsMonoNerdFont-Regular.ttf")));

    AppSettings::registerApplicationFonts();
    QCOMPARE(QGuiApplication::font().family(), QStringLiteral("Rubik"));

    const QStringList families = QFontDatabase::families();
    QVERIFY2(families.contains(QStringLiteral("Rubik")),
             "Bundled Rubik font family must be registered");
    QVERIFY2(
        families.contains(QStringLiteral("JetBrains Mono NF")) ||
            !QFont::substitutes(QStringLiteral("JetBrains Mono NF")).isEmpty(),
        "JetBrains Mono NF family or fallback substitution must be registered");
    if (families.contains(QStringLiteral("JetBrains Mono NF")) ||
        families.contains(QStringLiteral("JetBrainsMono Nerd Font")) ||
        families.contains(QStringLiteral("JetBrainsMono NF"))) {
      QFontInfo jbInfo(QFont(QStringLiteral("JetBrains Mono NF")));
      QVERIFY2(jbInfo.family().contains(QStringLiteral("JetBrains"),
                                        Qt::CaseInsensitive),
               qPrintable(QStringLiteral("Resolved JetBrains font: ") +
                          jbInfo.family()));
    }

    AppSettings settings;
    settings.setAccentColor(QColor(QStringLiteral("#d71920")));
    settings.setThemeMode(0); // Dark mode
    QVERIFY(settings.isEffectiveDark());
    QVERIFY(settings.secondaryContainer().saturation() > 0);
    QVERIFY(settings.onSecondaryContainer().lightness() >
            settings.secondaryContainer().lightness());

    settings.setThemeMode(1); // Light mode
    QVERIFY(!settings.isEffectiveDark());
    QVERIFY(settings.onSecondaryContainer().lightness() <
            settings.secondaryContainer().lightness());
    settings.setThemeMode(0);

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             QVariant());

    const QString componentsDir = QStringLiteral(TSUKI_SOURCE_DIR) +
                                  QStringLiteral("/src/qml/components/");

    // Verify YIcon resolves Material symbol names (+ filled state) to bundled
    // SVGs
    QQmlComponent yiconComp(
        &engine,
        QUrl::fromLocalFile(componentsDir + QStringLiteral("YIcon.qml")));
    QVERIFY2(yiconComp.errorString().isEmpty(),
             qPrintable(yiconComp.errorString()));
    std::unique_ptr<QObject> yicon(yiconComp.create());
    QVERIFY(yicon != nullptr);

    auto findYIconImage = [&yicon]() -> QQuickItem * {
      for (QObject *child : yicon->children()) {
        if (child->inherits("QQuickImage")) {
          return qobject_cast<QQuickItem *>(child);
        }
      }
      return nullptr;
    };
    for (QObject *child : yicon->children()) {
      QVERIFY2(!child->inherits("QQuickText"),
               "YIcon must render SVG images instead of Material Symbols text");
    }

    QQuickItem *rawImg = findYIconImage();
    QVERIFY(rawImg != nullptr);

    yicon->setProperty("symbol", QStringLiteral("play_arrow"));
    yicon->setProperty("filled", false);
    QCoreApplication::processEvents();
    QCOMPARE(rawImg->property("source").toUrl().toString(),
             QStringLiteral("qrc:/tsuki_app/icons/actions/play_arrow.svg"));

    yicon->setProperty("filled", true);
    QCoreApplication::processEvents();
    QCOMPARE(rawImg->property("source").toUrl().toString(),
             QStringLiteral("qrc:/tsuki_app/icons/actions/play.svg"));

    // Verify every symbol used across QML resolves to an existing QRC SVG
    for (const char *sym : {"add",
                            "arrow_back",
                            "article",
                            "auto_awesome",
                            "build",
                            "check",
                            "close",
                            "colorize",
                            "delete",
                            "desktop_windows",
                            "download",
                            "folder_open",
                            "grid_view",
                            "info",
                            "keyboard_arrow_down",
                            "menu",
                            "menu_open",
                            "open_in_new",
                            "palette",
                            "person",
                            "play_arrow",
                            "refresh",
                            "runner",
                            "shortcut",
                            "sort",
                            "speed",
                            "stop",
                            "terminal",
                            "tune"}) {
      for (bool filled : {false, true}) {
        yicon->setProperty("symbol", QString::fromLatin1(sym));
        yicon->setProperty("filled", filled);
        const QString resolved = yicon->property("resolvedSource").toString();
        QVERIFY2(resolved.startsWith(QStringLiteral("qrc:/tsuki_app/icons/")),
                 qPrintable(QString::fromLatin1(sym)));
        const QString qrcPath =
            QStringLiteral(":") + resolved.mid(QStringLiteral("qrc:").length());
        QVERIFY2(QFile::exists(qrcPath), qPrintable(qrcPath));
      }
    }

    // Verify M3Button, Toggle, StyledCombo, and M3TextField compile and apply
    // M3 tokens
    for (const QString &file :
         {QStringLiteral("M3Button.qml"), QStringLiteral("Toggle.qml"),
          QStringLiteral("StyledCombo.qml"),
          QStringLiteral("M3TextField.qml")}) {
      QQmlComponent comp(&engine, QUrl::fromLocalFile(componentsDir + file));
      QVERIFY2(comp.errorString().isEmpty(), qPrintable(comp.errorString()));
      std::unique_ptr<QObject> obj(comp.create());
      QVERIFY(obj != nullptr);
      if (file == QStringLiteral("StyledCombo.qml")) {
        QCOMPARE(obj->property("implicitHeight").toInt(), 40);
      } else if (file == QStringLiteral("Toggle.qml")) {
        QCOMPARE(obj->property("implicitWidth").toInt(), 52);
        QCOMPARE(obj->property("implicitHeight").toInt(), 32);
      } else if (file == QStringLiteral("M3Button.qml")) {
        obj->setProperty("iconSymbol", QStringLiteral("tune"));
        QCOMPARE(obj->property("iconSymbol").toString(),
                 QStringLiteral("tune"));
      }
    }
  }

  void testGameDetailPageDelayedCallbackLifecycleNoErrors() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath(QStringLiteral("detail_lifecycle.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    const QString nativeGameId = gm.addNativeGame(
        QStringLiteral("Celeste"), QStringLiteral("/usr/bin/true"));
    QVERIFY(!nativeGameId.isEmpty());

    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm);

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QStringList qmlErrors;
    QObject::connect(
        &engine, &QQmlEngine::warnings, &engine,
        [&qmlErrors](const QList<QQmlError> &warnings) {
          for (const QQmlError &w : warnings) {
            const QString msg = w.toString();
            if (msg.contains(QStringLiteral("ReferenceError")) ||
                msg.contains(QStringLiteral("TypeError")) ||
                msg.contains(QStringLiteral("syncActiveTabPill")) ||
                msg.contains(QStringLiteral("tabsBar"))) {
              qmlErrors.append(msg);
            }
          }
        });

    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.errors().isEmpty(),
             qPrintable(detailComp.errorString()));

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();

    // 1. Opening GameDetailPage for a native game triggers tabList rebuild
    // immediately after child tab creation
    QScopedPointer<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), nativeGameId}}));
    QVERIFY(detailObj != nullptr);
    auto *detailItem = qobject_cast<QQuickItem *>(detailObj.get());
    QVERIFY(detailItem != nullptr);
    detailItem->setParentItem(win.contentItem());
    detailItem->setSize(QSizeF(1280, 820));

    QCoreApplication::processEvents();
    QTest::qWait(30);
    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));

    bool checkedEnvTitleColor = false;
    for (QQuickItem *item : detailItem->findChildren<QQuickItem *>()) {
      if (item->property("text").toString() ==
          QStringLiteral("Environment Variables")) {
        QCOMPARE(item->property("color").value<QColor>(),
                 settings.accentColor());
        checkedEnvTitleColor = true;
        break;
      }
    }
    QVERIFY(checkedEnvTitleColor);

    // Destroy page while tab switch & immediate teardown occur (simulating fast
    // stack.pop())
    detailObj->setProperty("activeTab", 2);
    detailObj.reset();
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));

    // 2. Create and immediately destroy before event-loop flush
    std::unique_ptr<QObject> ephemeral(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), nativeGameId}}));
    QVERIFY(ephemeral != nullptr);
    ephemeral.reset();
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));
  }

  void testSettingsPageTabsDynamicPillsAndCrossTabSearch() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    QSettings rawSettings(QStringLiteral("Tsuki"),
                          QStringLiteral("TsukiLauncher"));
    const bool hadThemeMode =
        rawSettings.contains(QStringLiteral("appearance/themeMode"));
    const QVariant oldThemeMode =
        rawSettings.value(QStringLiteral("appearance/themeMode"));
    const bool hadCustomSb =
        rawSettings.contains(QStringLiteral("appearance/customSidebarColor"));
    const QVariant oldCustomSb =
        rawSettings.value(QStringLiteral("appearance/customSidebarColor"));
    const bool hadSyncSb =
        rawSettings.contains(QStringLiteral("appearance/syncSidebarColor"));
    const QVariant oldSyncSb =
        rawSettings.value(QStringLiteral("appearance/syncSidebarColor"));
    auto restoreTheme = qScopeGuard([&]() {
      if (hadThemeMode)
        rawSettings.setValue(QStringLiteral("appearance/themeMode"),
                             oldThemeMode);
      else
        rawSettings.remove(QStringLiteral("appearance/themeMode"));
      if (hadCustomSb)
        rawSettings.setValue(QStringLiteral("appearance/customSidebarColor"),
                             oldCustomSb);
      else
        rawSettings.remove(QStringLiteral("appearance/customSidebarColor"));
      if (hadSyncSb)
        rawSettings.setValue(QStringLiteral("appearance/syncSidebarColor"),
                             oldSyncSb);
      else
        rawSettings.remove(QStringLiteral("appearance/syncSidebarColor"));
    });
    rawSettings.remove(QStringLiteral("appearance/themeMode"));

    DatabaseManager db(tmpDir.filePath(QStringLiteral("settings_qml.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    // Default appearance mode must be System (2)
    QCOMPARE(settings.themeMode(), 2);

    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm);

    QVERIFY(!settings.configDirPath().isEmpty());
    QVERIFY(!settings.dataDirPath().isEmpty());
    QVERIFY(!settings.logsDirPath().isEmpty());

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QStringList relevantWarnings;
    QObject::connect(
        &engine, &QQmlEngine::warnings, &win,
        [&](const QList<QQmlError> &warnings) {
          for (const QQmlError &err : warnings) {
            const QString text = err.toString();
            if (text.contains(QStringLiteral("SettingsPage")) ||
                text.contains(QStringLiteral("SettingTile")) ||
                text.contains(QStringLiteral("SettingsSection")) ||
                text.contains(QStringLiteral("M3PillGroup")) ||
                text.contains(QStringLiteral("M3ToolTip")) ||
                text.contains(QStringLiteral("ThemePreviewCards")) ||
                text.contains(QStringLiteral("Binding loop")) ||
                text.contains(QStringLiteral("ReferenceError")) ||
                text.contains(QStringLiteral("TypeError")) ||
                text.contains(QStringLiteral("recursive rearrange")) ||
                text.contains(QStringLiteral("Detected anchors")) ||
                text.contains(QStringLiteral("Invalid property assignment"))) {
              relevantWarnings << text;
            }
          }
        });

    // 1. M3PillGroup component behavior
    QQmlComponent pillComp(&engine, resolveQmlUrl(QStringLiteral(
                                        "src/qml/components/M3PillGroup.qml")));
    QVERIFY2(pillComp.isReady(), qPrintable(pillComp.errorString()));
    QVariantList pillModel{
        QVariantMap{{QStringLiteral("label"), QStringLiteral("Off")},
                    {QStringLiteral("val"), 0}},
        QVariantMap{{QStringLiteral("label"), QStringLiteral("Hover")},
                    {QStringLiteral("val"), 1}},
        QVariantMap{{QStringLiteral("label"), QStringLiteral("Always")},
                    {QStringLiteral("val"), 2}},
    };
    std::unique_ptr<QObject> pillObj(pillComp.createWithInitialProperties(
        {{QStringLiteral("model"), pillModel},
         {QStringLiteral("selectedValue"), 0}}));
    QVERIFY(pillObj != nullptr);
    auto *pillItem = qobject_cast<QQuickItem *>(pillObj.get());
    QVERIFY(pillItem != nullptr);
    pillItem->setParentItem(win.contentItem());
    QCoreApplication::processEvents();
    QCOMPARE(pillObj->property("selectedIndex").toInt(), 0);
    auto verifyPillCornerSymmetry = [](QQuickItem *rootPill) {
      QList<QQuickItem *> stack{rootPill};
      int rectCount = 0;
      while (!stack.isEmpty()) {
        QQuickItem *cur = stack.takeLast();
        for (QQuickItem *ch : cur->childItems()) {
          stack.append(ch);
          if (ch->metaObject()->indexOfProperty("topLeftRadius") < 0)
            continue;
          ++rectCount;
          const qreal tl = ch->property("topLeftRadius").toReal();
          const qreal bl = ch->property("bottomLeftRadius").toReal();
          const qreal tr = ch->property("topRightRadius").toReal();
          const qreal br = ch->property("bottomRightRadius").toReal();
          QVERIFY2(
              qAbs(tl - bl) < 0.05 && qAbs(tr - br) < 0.05,
              qPrintable(QStringLiteral(
                             "Asymmetric pill corners: TL=%1 BL=%2 TR=%3 BR=%4")
                             .arg(tl)
                             .arg(bl)
                             .arg(tr)
                             .arg(br)));
        }
      }
      QVERIFY(rectCount >= 3);
    };
    // Left/Right move focusedIndex without changing selection; activate()
    // (Enter) commits
    QVERIFY(QMetaObject::invokeMethod(pillObj.get(), "adjustRight"));
    QCOMPARE(pillObj->property("focusedIndex").toInt(), 1);
    QCOMPARE(pillObj->property("selectedIndex").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(pillObj.get(), "activate"));
    QTest::qWait(
        40); // Mid-transition: top and bottom corners must animate in lockstep
    verifyPillCornerSymmetry(pillItem);
    QCOMPARE(pillObj->property("selectedIndex").toInt(), 1);
    QCOMPARE(pillObj->property("selectedValue").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(pillObj.get(), "adjustLeft"));
    QCOMPARE(pillObj->property("focusedIndex").toInt(), 0);
    QCOMPARE(pillObj->property("selectedIndex").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(pillObj.get(), "activate"));
    QTest::qWait(40);
    verifyPillCornerSymmetry(pillItem);
    QTest::qWait(200);
    verifyPillCornerSymmetry(pillItem);
    QCOMPARE(pillObj->property("selectedIndex").toInt(), 0);
    pillObj.reset();

    // Verify wrapped M3PillGroup also keeps symmetric corner transitions
    std::unique_ptr<QObject> wrapPillObj(pillComp.createWithInitialProperties(
        {{QStringLiteral("model"), pillModel},
         {QStringLiteral("selectedValue"), 0},
         {QStringLiteral("wrap"), true},
         {QStringLiteral("width"), 220}}));
    QVERIFY(wrapPillObj != nullptr);
    auto *wrapPillItem = qobject_cast<QQuickItem *>(wrapPillObj.get());
    QVERIFY(wrapPillItem != nullptr);
    wrapPillItem->setParentItem(win.contentItem());
    QCoreApplication::processEvents();
    QVERIFY(QMetaObject::invokeMethod(wrapPillObj.get(), "adjustRight"));
    QVERIFY(QMetaObject::invokeMethod(wrapPillObj.get(), "activate"));
    QTest::qWait(40);
    verifyPillCornerSymmetry(wrapPillItem);
    QTest::qWait(200);
    verifyPillCornerSymmetry(wrapPillItem);
    wrapPillObj.reset();

    // 2. ThemePreviewCards component behavior (Enter-to-select)
    QQmlComponent cardsComp(&engine,
                            resolveQmlUrl(QStringLiteral(
                                "src/qml/components/ThemePreviewCards.qml")));
    QVERIFY2(cardsComp.isReady(), qPrintable(cardsComp.errorString()));
    std::unique_ptr<QObject> cardsObj(cardsComp.createWithInitialProperties(
        {{QStringLiteral("selectedMode"), 0}}));
    QVERIFY(cardsObj != nullptr);
    auto *cardsItem = qobject_cast<QQuickItem *>(cardsObj.get());
    QVERIFY(cardsItem != nullptr);
    cardsItem->setParentItem(win.contentItem());
    QCoreApplication::processEvents();
    QVERIFY(QMetaObject::invokeMethod(cardsObj.get(), "adjustRight"));
    QCoreApplication::processEvents();
    QCOMPARE(cardsObj->property("focusedIndex").toInt(), 1);
    QCOMPARE(cardsObj->property("selectedMode").toInt(), 0);
    QVERIFY(QMetaObject::invokeMethod(cardsObj.get(), "activate"));
    QCoreApplication::processEvents();
    QCOMPARE(cardsObj->property("selectedMode").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(cardsObj.get(), "adjustLeft"));
    QCoreApplication::processEvents();
    QCOMPARE(cardsObj->property("focusedIndex").toInt(), 0);
    QCOMPARE(cardsObj->property("selectedMode").toInt(), 1);
    QVERIFY(QMetaObject::invokeMethod(cardsObj.get(), "activate"));
    QCoreApplication::processEvents();
    QCOMPARE(cardsObj->property("selectedMode").toInt(), 0);
    cardsObj.reset();

    // 3. SettingsSection, SettingTile & M3ToolTip standalone instantiation
    QQmlComponent sectionComp(
        &engine, resolveQmlUrl(
                     QStringLiteral("src/qml/components/SettingsSection.qml")));
    QVERIFY2(sectionComp.isReady(), qPrintable(sectionComp.errorString()));
    std::unique_ptr<QObject> sectionObj(sectionComp.createWithInitialProperties(
        {{QStringLiteral("sectionTitle"), QStringLiteral("Sample Section")},
         {QStringLiteral("infoTip"), QStringLiteral("Tooltip info")}}));
    QVERIFY(sectionObj != nullptr);
    qobject_cast<QQuickItem *>(sectionObj.get())
        ->setParentItem(win.contentItem());

    QQmlComponent tileComp(&engine, resolveQmlUrl(QStringLiteral(
                                        "src/qml/components/SettingTile.qml")));
    QVERIFY2(tileComp.isReady(), qPrintable(tileComp.errorString()));
    std::unique_ptr<QObject> tileObj(tileComp.createWithInitialProperties(
        {{QStringLiteral("label"), QStringLiteral("Sample Option")},
         {QStringLiteral("infoTip"), QStringLiteral("Helpful hint")},
         {QStringLiteral("badgeText"), QStringLiteral("NEW")}}));
    QVERIFY(tileObj != nullptr);
    auto *tileItem = qobject_cast<QQuickItem *>(tileObj.get());
    tileItem->setParentItem(win.contentItem());
    tileItem->setWidth(420);

    QQmlComponent tipComp(&engine, resolveQmlUrl(QStringLiteral(
                                       "src/qml/components/M3ToolTip.qml")));
    QVERIFY2(tipComp.isReady(), qPrintable(tipComp.errorString()));
    std::unique_ptr<QObject> tipObj(tipComp.createWithInitialProperties(
        {{QStringLiteral("text"), QStringLiteral("Clean M3 tooltip hint")},
         {QStringLiteral("visible"), true}}));
    QVERIFY(tipObj != nullptr);
    tipObj->setParent(tileItem);
    QCoreApplication::processEvents();
    auto *standaloneTitle = tileObj->findChild<QQuickItem *>(
        QStringLiteral("settingTileTitleLabel"));
    QVERIFY(standaloneTitle != nullptr);
    QTRY_VERIFY(standaloneTitle->width() > 0);
    QTRY_COMPARE(standaloneTitle->property("truncated").toBool(), false);
    tipObj.reset();
    tileObj.reset();
    sectionObj.reset();

    // 4. SettingsPage full 6-tab layout, rail sidebar color sync, no truncated
    // labels, keyboard cycling, and cross-tab search
#if !TSUKI_VERSION_OVERRIDDEN
    QCOMPARE(QStringLiteral(TSUKI_VERSION),
             QStringLiteral(TSUKI_DEFAULT_VERSION));
#endif
    const QString prevAppVersion = QCoreApplication::applicationVersion();
    const auto restoreAppVersion = qScopeGuard(
        [&]() { QCoreApplication::setApplicationVersion(prevAppVersion); });
    QCoreApplication::setApplicationVersion(QStringLiteral(TSUKI_VERSION));

    QQmlComponent settingsComp(&engine, resolveQmlUrl(QStringLiteral(
                                            "src/qml/pages/SettingsPage.qml")));
    QVERIFY2(settingsComp.isReady(), qPrintable(settingsComp.errorString()));
    std::unique_ptr<QObject> settingsObj(settingsComp.create());
    QVERIFY(settingsObj != nullptr);
    auto *settingsItem = qobject_cast<QQuickItem *>(settingsObj.get());
    QVERIFY(settingsItem != nullptr);
    settingsItem->setParentItem(win.contentItem());
    settingsItem->setSize(QSizeF(win.width(), win.height()));
    QCoreApplication::processEvents();
    QTest::qWait(30);

    const QVariantList tabMeta = settingsObj->property("tabMeta").toList();
    QCOMPARE(tabMeta.size(), 9);
    QCOMPARE(settingsObj->property("activeTab").toInt(), 0);
    QCOMPARE(settingsObj->property("railCollapsed").toBool(), false);
    settingsObj->setProperty("railCollapsed", true);
    QCOMPARE(settingsObj->property("railCollapsed").toBool(), true);
    settingsObj->setProperty("railCollapsed", false);

    // Settings sidebar adapts dynamically to AppSettings::sidebarColor
    auto *navRailItem =
        settingsObj->findChild<QQuickItem *>(QStringLiteral("settingsNavRail"));
    QVERIFY(navRailItem != nullptr);
    settings.setSyncSidebarColor(false);
    settings.setCustomSidebarColor(QStringLiteral("#1e232d"));
    QTRY_COMPARE(navRailItem->property("color").value<QColor>(),
                 QColor(QStringLiteral("#1e232d")));
    settings.setSyncSidebarColor(true);
    QTRY_COMPARE(navRailItem->property("color").value<QColor>(),
                 settings.bgColor());
    settings.setSyncSidebarColor(false);
    settings.resetSidebarColor();

    // Visit every tab at desktop (1280x820) and minimum window width (960x540):
    // verify zero layout/anchor loops AND zero truncated setting tile labels
    for (const QSizeF &sz : {QSizeF(1280, 820), QSizeF(960, 540)}) {
      settingsItem->setSize(sz);
      for (int t = 0; t < 9; ++t) {
        QVERIFY(QMetaObject::invokeMethod(settingsObj.get(), "selectTab",
                                          Q_ARG(QVariant, QVariant(t))));
        QCoreApplication::processEvents();
        QCOMPARE(settingsObj->property("activeTab").toInt(), t);
        const auto titleLabels = settingsObj->findChildren<QQuickItem *>(
            QStringLiteral("settingTileTitleLabel"));
        for (QQuickItem *lbl : titleLabels) {
          if (lbl->isVisible()) {
            // Wait for Qt Quick layout polish after tab visibility transitions
            QTRY_VERIFY2(
                lbl->width() > 0 && !lbl->property("truncated").toBool(),
                qPrintable(
                    QStringLiteral("Truncated label on tab %1 (%2x%3): %4")
                        .arg(t)
                        .arg(sz.width())
                        .arg(sz.height())
                        .arg(lbl->property("text").toString())));
          }
        }
      }
    }
    settingsItem->setSize(QSizeF(win.width(), win.height()));
    QVERIFY(QMetaObject::invokeMethod(settingsObj.get(), "selectTab",
                                      Q_ARG(QVariant, QVariant(0))));
    QCoreApplication::processEvents();

    // Verify About tab version, author & GitHub/Repository controls
    auto *aboutVerLbl = settingsObj->findChild<QQuickItem *>(
        QStringLiteral("aboutVersionLabel"));
    QVERIFY(aboutVerLbl != nullptr);
    QCOMPARE(aboutVerLbl->property("text").toString(),
             QStringLiteral("v") + QStringLiteral(TSUKI_VERSION));
    QVERIFY(settingsObj->findChild<QQuickItem *>(
                QStringLiteral("aboutAuthorRow")) != nullptr);
    auto *ghAccBtn = settingsObj->findChild<QQuickItem *>(
        QStringLiteral("githubAccountBtn"));
    auto *ghRepoBtn =
        settingsObj->findChild<QQuickItem *>(QStringLiteral("githubRepoBtn"));
    QVERIFY(ghAccBtn != nullptr);
    QVERIFY(ghRepoBtn != nullptr);
    QCOMPARE(ghAccBtn->property("text").toString(),
             QStringLiteral("@muzammilshafique"));
    QCOMPARE(ghRepoBtn->property("text").toString(),
             QStringLiteral("Repository"));

    // Bracket keys [ / ] cycle tabs smoothly (including wrap-around 0 -> 8)
    settingsItem->forceActiveFocus();
    QCoreApplication::processEvents();
    QTest::keyClick(&win, Qt::Key_BracketRight);
    QCoreApplication::processEvents();
    QCOMPARE(settingsObj->property("activeTab").toInt(), 1);
    QTest::keyClick(&win, Qt::Key_BracketLeft);
    QCoreApplication::processEvents();
    QCOMPARE(settingsObj->property("activeTab").toInt(), 0);
    QTest::keyClick(&win, Qt::Key_BracketLeft);
    QCoreApplication::processEvents();
    QCOMPARE(settingsObj->property("activeTab").toInt(), 8);
    QVERIFY(QMetaObject::invokeMethod(settingsObj.get(), "selectTab",
                                      Q_ARG(QVariant, QVariant(0))));
    QCoreApplication::processEvents();

    // Verify catalog indexing across all 9 tabs and preserved objectNames
    QVERIFY(QMetaObject::invokeMethod(settingsObj.get(), "buildIndex"));
    const QVariantList catalog =
        settingsObj->property("settingsCatalog").toList();
    QVERIFY(catalog.size() >= 20);
    QSet<int> indexedTabs;
    for (const QVariant &entryVar : catalog) {
      indexedTabs.insert(
          entryVar.toMap().value(QStringLiteral("tabIdx")).toInt());
    }
    QCOMPARE(indexedTabs.size(), 9);

    QVERIFY(settingsObj->findChild<QQuickItem *>(
                QStringLiteral("gamescopeDefaultRow")) != nullptr);
    QVERIFY(settingsObj->findChild<QQuickItem *>(
                QStringLiteral("gamescopeDefaultsConfigRow")) != nullptr);

    // Cross-tab search jump from tab 0 (Style) -> tab 2 (Performance)
    QVERIFY(QMetaObject::invokeMethod(
        settingsObj.get(), "updateSearchResults",
        Q_ARG(QVariant, QVariant(QStringLiteral("gamescope")))));
    QCoreApplication::processEvents();
    const QVariantList results =
        settingsObj->property("searchResults").toList();
    QVERIFY(!results.isEmpty());
    QVariantMap gsMatch;
    for (const QVariant &rVar : results) {
      const QVariantMap rMap = rVar.toMap();
      if (rMap.value(QStringLiteral("tabIdx")).toInt() == 2) {
        gsMatch = rMap;
        break;
      }
    }
    QVERIFY(!gsMatch.isEmpty());
    QObject *targetRowObj =
        gsMatch.value(QStringLiteral("item")).value<QObject *>();
    QVERIFY(targetRowObj != nullptr);
    QVERIFY(QMetaObject::invokeMethod(
        settingsObj.get(), "scrollToSetting",
        Q_ARG(QVariant, QVariant::fromValue(targetRowObj)),
        Q_ARG(QVariant, QVariant(2))));
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QCOMPARE(settingsObj->property("activeTab").toInt(), 2);

    // Clean teardown while jump timer/effects have settled
    settingsObj.reset();
    QCoreApplication::processEvents();
    QTest::qWait(30);

    // Ephemeral create + immediate destroy before event-loop flush
    std::unique_ptr<QObject> ephemeralSettings(settingsComp.create());
    QVERIFY(ephemeralSettings != nullptr);
    ephemeralSettings.reset();
    QCoreApplication::processEvents();
    QTest::qWait(30);

    QVERIFY2(relevantWarnings.isEmpty(),
             qPrintable(relevantWarnings.join(QLatin1Char('\n'))));
  }

  void testFabMenuAndCompactAddGameDialog() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    QSettings rawSettings(QStringLiteral("Tsuki"),
                          QStringLiteral("TsukiLauncher"));
    const bool hasThemeMode =
        rawSettings.contains(QStringLiteral("appearance/themeMode"));
    const QVariant oldThemeMode =
        rawSettings.value(QStringLiteral("appearance/themeMode"));
    const auto restoreSettings = qScopeGuard([&]() {
      if (hasThemeMode)
        rawSettings.setValue(QStringLiteral("appearance/themeMode"),
                             oldThemeMode);
      else
        rawSettings.remove(QStringLiteral("appearance/themeMode"));
    });

    DatabaseManager db(tmpDir.filePath(QStringLiteral("fab_add_dialog.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm);

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QStringList relevantWarnings;
    QObject::connect(
        &engine, &QQmlEngine::warnings, &win,
        [&](const QList<QQmlError> &warnings) {
          for (const QQmlError &err : warnings) {
            const QString text = err.toString();
            if (text.contains(QStringLiteral("M3FabMenu")) ||
                text.contains(QStringLiteral("AddGameDialog")) ||
                text.contains(QStringLiteral("TopBar")) ||
                text.contains(QStringLiteral("Binding loop")) ||
                text.contains(QStringLiteral("ReferenceError")) ||
                text.contains(QStringLiteral("TypeError")) ||
                text.contains(QStringLiteral("recursive rearrange")) ||
                text.contains(QStringLiteral("Detected anchors"))) {
              relevantWarnings << text;
            }
          }
        });

    // 1. M3FabMenu open/close and platform selection
    QQmlComponent fabComp(&engine, resolveQmlUrl(QStringLiteral(
                                       "src/qml/components/M3FabMenu.qml")));
    QVERIFY2(fabComp.isReady(), qPrintable(fabComp.errorString()));
    std::unique_ptr<QObject> fabObj(fabComp.create());
    QVERIFY(fabObj != nullptr);
    auto *fabItem = qobject_cast<QQuickItem *>(fabObj.get());
    QVERIFY(fabItem != nullptr);
    fabItem->setParentItem(win.contentItem());
    fabItem->setPosition(QPointF(1100, 24));
    QCoreApplication::processEvents();

    QSignalSpy fabSpy(fabObj.get(), SIGNAL(itemSelected(QString)));
    QCOMPARE(fabObj->property("isMenuOpen").toBool(), false);
    QCOMPARE(fabObj->property("isExpanded").toBool(), false);
    QTRY_VERIFY(qAbs(fabItem->implicitWidth() - 40.0) <= 0.5);
    QVERIFY(fabObj->property("expandedWidth").toReal() > 60.0);

    QVERIFY(QMetaObject::invokeMethod(fabObj.get(), "openMenu"));
    QTRY_COMPARE(fabObj->property("isMenuOpen").toBool(), true);
    QCOMPARE(fabObj->property("isExpanded").toBool(), true);
    QTRY_VERIFY(fabItem->implicitWidth() > 60.0);
    QVERIFY(QMetaObject::invokeMethod(fabObj.get(), "activateItem",
                                      Q_ARG(QVariant, QVariant(0))));
    QTRY_COMPARE(fabSpy.count(), 1);
    QCOMPARE(fabSpy.at(0).at(0).toString(), QStringLiteral("windows"));
    QTRY_COMPARE(fabObj->property("isMenuOpen").toBool(), false);
    QCOMPARE(fabObj->property("isExpanded").toBool(), false);
    QTRY_VERIFY(qAbs(fabItem->implicitWidth() - 40.0) <= 0.5);

    QVERIFY(QMetaObject::invokeMethod(fabObj.get(), "openMenu"));
    QTRY_COMPARE(fabObj->property("isMenuOpen").toBool(), true);
    QVERIFY(QMetaObject::invokeMethod(fabObj.get(), "activateItem",
                                      Q_ARG(QVariant, QVariant(1))));
    QTRY_COMPARE(fabSpy.count(), 2);
    QCOMPARE(fabSpy.at(1).at(0).toString(), QStringLiteral("linux"));
    QTRY_COMPARE(fabObj->property("isMenuOpen").toBool(), false);
    QTRY_VERIFY(qAbs(fabItem->implicitWidth() - 40.0) <= 0.5);
    fabObj.reset();

    // Background focus sentinel to verify AddGameDialog never leaks directional
    // keys
    QQmlComponent bgSentinelComp(&engine);
    bgSentinelComp.setData("import QtQuick\n"
                           "FocusScope {\n"
                           "    width: 200; height: 200\n"
                           "    property int leakedKeys: 0\n"
                           "    Keys.onPressed: (event) => { leakedKeys++; "
                           "event.accepted = true }\n"
                           "}\n",
                           QUrl());
    QVERIFY2(bgSentinelComp.isReady(),
             qPrintable(bgSentinelComp.errorString()));
    std::unique_ptr<QObject> bgSentinelObj(bgSentinelComp.create());
    QVERIFY(bgSentinelObj != nullptr);
    auto *bgSentinel = qobject_cast<QQuickItem *>(bgSentinelObj.get());
    QVERIFY(bgSentinel != nullptr);
    bgSentinel->setParentItem(win.contentItem());
    bgSentinel->forceActiveFocus();
    QCoreApplication::processEvents();
    QCOMPARE(bgSentinel->hasActiveFocus(), true);

    // 2. AddGameDialog compact Settings aesthetic, no internal platform
    // switcher, adaptive height
    QQmlComponent dialogComp(
        &engine,
        resolveQmlUrl(QStringLiteral("src/qml/components/AddGameDialog.qml")));
    QVERIFY2(dialogComp.isReady(), qPrintable(dialogComp.errorString()));
    std::unique_ptr<QObject> dialogObj(dialogComp.create());
    QVERIFY(dialogObj != nullptr);
    dialogObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QCoreApplication::processEvents();

    QVERIFY(QMetaObject::invokeMethod(
        dialogObj.get(), "resetAndOpen",
        Q_ARG(QVariant, QVariant(QStringLiteral("windows")))));
    auto *contentItem =
        dialogObj->property("contentItem").value<QQuickItem *>();
    QVERIFY(contentItem != nullptr);
    auto *winExeField =
        contentItem->findChild<QQuickItem *>(QStringLiteral("addGameExeField"));
    auto *winBrowseBtn = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameBrowseExeBtn"));
    auto *winTitleField = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameTitleField"));
    auto *winWorkDirField = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameWorkDirField"));
    auto *winCancelBtn = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameCancelBtn"));
    QVERIFY(winExeField && winBrowseBtn && winTitleField && winWorkDirField &&
            winCancelBtn);

    // Focus must enter AddGameDialog immediately and stay inside after the
    // enter transition finishes
    QTRY_COMPARE(winExeField->hasActiveFocus(), true);
    QTest::qWait(220);
    QCOMPARE(dialogObj->property("opened").toBool(), true);
    QCOMPARE(winExeField->hasActiveFocus(), true);
    QCOMPARE(dialogObj->property("platform").toString(),
             QStringLiteral("windows"));

    // Keyboard/gamepad navigation inside Windows dialog without leaking keys to
    // background
    QTest::keyClick(&win, Qt::Key_Up);
    QCoreApplication::processEvents();
    QCOMPARE(winExeField->hasActiveFocus(), true);

    QTest::keyClick(&win, Qt::Key_Right);
    QCoreApplication::processEvents();
    QCOMPARE(winBrowseBtn->hasActiveFocus(), true);

    QTest::keyClick(&win, Qt::Key_Left);
    QCoreApplication::processEvents();
    QCOMPARE(winExeField->hasActiveFocus(), true);

    // Enter edit mode via Return on M3TextField, then Down exits edit mode and
    // moves to Title
    QTest::keyClick(&win, Qt::Key_Return);
    QCoreApplication::processEvents();
    QCOMPARE(winExeField->property("isEditing").toBool(), true);
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(winTitleField->hasActiveFocus(), true);

    for (int i = 0; i < 5; ++i) {
      QTest::keyClick(&win, Qt::Key_Down);
      QCoreApplication::processEvents();
    }
    QCOMPARE(winWorkDirField->hasActiveFocus(), true);
    QTest::keyClick(&win, Qt::Key_Down);
    QCoreApplication::processEvents();
    QCOMPARE(winCancelBtn->hasActiveFocus(), true);
    QCOMPARE(bgSentinel->property("leakedKeys").toInt(), 0);

    // Platform selector must not exist inside the dialog (chosen exclusively
    // from FAB menu)
    QVERIFY(contentItem->findChild<QQuickItem *>(
                QStringLiteral("platformSeg")) == nullptr);

    auto *headerLbl = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameHeaderTitle"));
    auto *winCard = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameWindowsCard"));
    QVERIFY(headerLbl != nullptr);
    QVERIFY(winCard != nullptr);
    QCOMPARE(headerLbl->property("text").toString(),
             QStringLiteral("Add Windows Game"));
    QCOMPARE(winCard->isVisible(), true);
    const qreal windowsDialogHeight = dialogObj->property("height").toReal();

    QTest::keyClick(&win, Qt::Key_Escape);
    QTRY_COMPARE(dialogObj->property("visible").toBool(), false);

    QVERIFY(QMetaObject::invokeMethod(
        dialogObj.get(), "resetAndOpen",
        Q_ARG(QVariant, QVariant(QStringLiteral("linux")))));
    QTRY_COMPARE(dialogObj->property("opened").toBool(), true);
    QCOMPARE(dialogObj->property("platform").toString(),
             QStringLiteral("linux"));
    QCOMPARE(headerLbl->property("text").toString(),
             QStringLiteral("Add Linux Game"));
    QCOMPARE(winCard->isVisible(), false);
    const qreal linuxDialogHeight = dialogObj->property("height").toReal();
    QVERIFY2(linuxDialogHeight < windowsDialogHeight,
             qPrintable(
                 QStringLiteral(
                     "Expected Linux dialog height (%1) < Windows height (%2)")
                     .arg(linuxDialogHeight)
                     .arg(windowsDialogHeight)));

    // Submitting Linux native game creates native game entry and closes popup
    auto *exeField =
        contentItem->findChild<QQuickItem *>(QStringLiteral("addGameExeField"));
    auto *titleField = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameTitleField"));
    auto *submitBtn = contentItem->findChild<QQuickItem *>(
        QStringLiteral("addGameSubmitBtn"));
    QVERIFY(exeField != nullptr && titleField != nullptr &&
            submitBtn != nullptr);
    exeField->setProperty(
        "text", QStringLiteral("/opt/games/hollow_knight/hollow.x86_64"));
    titleField->setProperty("text", QStringLiteral("Hollow Knight Native"));
    QCoreApplication::processEvents();
    QCOMPARE(submitBtn->isEnabled(), true);
    QVERIFY(QMetaObject::invokeMethod(submitBtn, "clicked"));
    QTRY_COMPARE(dialogObj->property("visible").toBool(), false);
    const auto addedGames = db.getAllGames();
    QCOMPARE(addedGames.size(), 1);
    QCOMPARE(addedGames.first().platform, QStringLiteral("linux"));
    QCOMPARE(addedGames.first().title, QStringLiteral("Hollow Knight Native"));
    dialogObj.reset();
    bgSentinelObj.reset();

    // 3. TopBar top-right FAB integration
    QQmlComponent topBarComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/TopBar.qml")));
    QVERIFY2(topBarComp.isReady(), qPrintable(topBarComp.errorString()));
    std::unique_ptr<QObject> topBarObj(topBarComp.create());
    QVERIFY(topBarObj != nullptr);
    auto *topBarItem = qobject_cast<QQuickItem *>(topBarObj.get());
    QVERIFY(topBarItem != nullptr);
    topBarItem->setParentItem(win.contentItem());
    topBarItem->setSize(QSizeF(1060, 84));
    QCoreApplication::processEvents();

    auto *topFab =
        topBarObj->findChild<QQuickItem *>(QStringLiteral("topBarAddFabMenu"));
    QVERIFY(topFab != nullptr);
    QSignalSpy topAddSpy(topBarObj.get(), SIGNAL(addGameRequested(QString)));
    QVERIFY(QMetaObject::invokeMethod(topBarObj.get(), "openAddMenu"));
    QTRY_COMPARE(topBarObj->property("isAddMenuOpen").toBool(), true);
    QVERIFY(QMetaObject::invokeMethod(topFab, "activateItem",
                                      Q_ARG(QVariant, QVariant(1))));
    QTRY_COMPARE(topAddSpy.count(), 1);
    QCOMPARE(topAddSpy.at(0).at(0).toString(), QStringLiteral("linux"));
    QTRY_COMPARE(topBarObj->property("isAddMenuOpen").toBool(), false);

    topBarObj.reset();
    QCoreApplication::processEvents();
    QTest::qWait(30);

    QVERIFY2(relevantWarnings.isEmpty(),
             qPrintable(relevantWarnings.join(QLatin1Char('\n'))));
  }

  void testEpicManifestParserBinaryAndChunkDecompression() {
    auto writeU32 = [](QByteArray &buf, quint32 v) {
      char b[4];
      qToLittleEndian<quint32>(v, reinterpret_cast<uchar *>(b));
      buf.append(b, 4);
    };
    auto writeI32 = [](QByteArray &buf, qint32 v) {
      char b[4];
      qToLittleEndian<qint32>(v, reinterpret_cast<uchar *>(b));
      buf.append(b, 4);
    };
    auto writeU64 = [](QByteArray &buf, quint64 v) {
      char b[8];
      qToLittleEndian<quint64>(v, reinterpret_cast<uchar *>(b));
      buf.append(b, 8);
    };
    auto writeI64 = [](QByteArray &buf, qint64 v) {
      char b[8];
      qToLittleEndian<qint64>(v, reinterpret_cast<uchar *>(b));
      buf.append(b, 8);
    };
    auto writeFString = [&](QByteArray &buf, const QString &s) {
      if (s.isEmpty()) {
        writeI32(buf, 0);
        return;
      }
      QByteArray u8 = s.toUtf8();
      u8.append('\0');
      writeI32(buf, static_cast<qint32>(u8.size()));
      buf.append(u8);
    };

    const QByteArray chunkPayload("HELLO_TSUKI_EPIC");
    const QByteArray chunkSha1 =
        QCryptographicHash::hash(chunkPayload, QCryptographicHash::Sha1);

    QByteArray fguidBytes(16, '\0');
    qToLittleEndian<quint32>(0x11223344u,
                             reinterpret_cast<uchar *>(fguidBytes.data()));
    qToLittleEndian<quint32>(0x55667788u,
                             reinterpret_cast<uchar *>(fguidBytes.data() + 4));
    qToLittleEndian<quint32>(0x99AABBCBu,
                             reinterpret_cast<uchar *>(fguidBytes.data() + 8));
    qToLittleEndian<quint32>(0xDDEEFF00u,
                             reinterpret_cast<uchar *>(fguidBytes.data() + 12));

    // Build uncompressed manifest body
    QByteArray body;

    // 1. FManifestMeta
    QByteArray metaFields;
    writeI32(metaFields, 18);                // featureLevel -> ChunksV4
    metaFields.append(char(0));              // isFileData
    writeU32(metaFields, 99u);               // appId
    writeFString(metaFields, "Celeste");     // appName
    writeFString(metaFields, "1.4.0.0");     // buildVersion
    writeFString(metaFields, "Celeste.exe"); // launchExe
    writeFString(metaFields, "-windowed");   // launchCommand
    writeU32(metaFields, 0u);                // prereqIds count
    writeFString(metaFields, "");            // prereqName
    writeFString(metaFields, "");            // prereqPath
    writeFString(metaFields, "");            // prereqArgs

    QByteArray metaSection;
    writeU32(metaSection, static_cast<quint32>(5 + metaFields.size()));
    metaSection.append(char(0)); // dataVersion
    metaSection.append(metaFields);
    body.append(metaSection);

    // 2. FChunkDataList (1 chunk)
    QByteArray chunkFields;
    writeI32(chunkFields, 1); // count
    chunkFields.append(fguidBytes);
    writeU64(chunkFields, 0x0102030405060708ULL); // rolling hash
    chunkFields.append(chunkSha1);                // 20-byte SHA1
    chunkFields.append(char(3));                  // groupNum = 03
    writeU32(chunkFields, 16u);                   // windowSize
    writeI64(chunkFields, 64);                    // fileSize

    QByteArray chunkSection;
    writeU32(chunkSection, static_cast<quint32>(5 + chunkFields.size()));
    chunkSection.append(char(0)); // dataVersion
    chunkSection.append(chunkFields);
    body.append(chunkSection);

    // 3. FFileManifestList (1 executable file)
    QByteArray fileFields;
    writeI32(fileFields, 1);                 // fileCount
    writeFString(fileFields, "Celeste.exe"); // filename
    writeFString(fileFields, "");            // symlinkTarget
    fileFields.append(chunkSha1);            // file sha1
    fileFields.append(char(0x04));           // metaFlags (executable)
    writeU32(fileFields, 0u);                // installTags count
    writeU32(fileFields, 1u);                // chunkParts count
    writeU32(fileFields, 28u);               // partSize
    fileFields.append(fguidBytes);           // chunkGuid
    writeU32(fileFields, 0u);                // offset
    writeU32(fileFields, static_cast<quint32>(chunkPayload.size())); // size

    QByteArray fileSection;
    writeU32(fileSection, static_cast<quint32>(5 + fileFields.size()));
    fileSection.append(char(0)); // dataVersion
    fileSection.append(fileFields);
    body.append(fileSection);

    // Compress body with zlib
    uLongf compBound = compressBound(static_cast<uLong>(body.size()));
    QByteArray compBody(static_cast<int>(compBound), '\0');
    QCOMPARE(compress2(reinterpret_cast<Bytef *>(compBody.data()), &compBound,
                       reinterpret_cast<const Bytef *>(body.constData()),
                       static_cast<uLong>(body.size()), Z_DEFAULT_COMPRESSION),
             Z_OK);
    compBody.resize(static_cast<int>(compBound));

    const QByteArray bodySha1 =
        QCryptographicHash::hash(body, QCryptographicHash::Sha1);

    // Header (41 bytes)
    QByteArray rawManifest;
    writeU32(rawManifest, 0x44BEC00Cu);
    writeU32(rawManifest, 41u);
    writeU32(rawManifest, static_cast<quint32>(body.size()));
    writeU32(rawManifest, static_cast<quint32>(compBody.size()));
    rawManifest.append(bodySha1);
    rawManifest.append(char(0x01)); // zlib compressed
    writeU32(rawManifest, 18u);
    rawManifest.append(compBody);

    EpicManifest parsed;
    QString parseErr;
    QVERIFY2(EpicManifestParser::parse(rawManifest, parsed, &parseErr),
             qPrintable(parseErr));
    QVERIFY(parsed.isValid);
    QCOMPARE(parsed.appName, QStringLiteral("Celeste"));
    QCOMPARE(parsed.buildVersion, QStringLiteral("1.4.0.0"));
    QCOMPARE(parsed.launchExe, QStringLiteral("Celeste.exe"));
    QCOMPARE(parsed.launchCommand, QStringLiteral("-windowed"));
    QCOMPARE(parsed.chunksSubdir(), QStringLiteral("ChunksV4"));
    QCOMPARE(parsed.chunks.size(), 1);
    QCOMPARE(parsed.files.size(), 1);
    QVERIFY(parsed.files.first().isExecutable());
    QCOMPARE(parsed.totalInstallSize, static_cast<qint64>(chunkPayload.size()));
    QCOMPARE(parsed.totalDownloadSize, static_cast<qint64>(64));
    QCOMPARE(parsed.chunks.first().relativeChunkPath(parsed.chunksSubdir()),
             QStringLiteral(
                 "ChunksV4/03/"
                 "0102030405060708_112233445566778899AABBCBDDEEFF00.chunk"));

    // Build synthetic 0xB1FE3AA2 chunk and decompress + verify SHA-1
    uLongf cChunkBound = compressBound(static_cast<uLong>(chunkPayload.size()));
    QByteArray compChunk(static_cast<int>(cChunkBound), '\0');
    QCOMPARE(
        compress2(reinterpret_cast<Bytef *>(compChunk.data()), &cChunkBound,
                  reinterpret_cast<const Bytef *>(chunkPayload.constData()),
                  static_cast<uLong>(chunkPayload.size()),
                  Z_DEFAULT_COMPRESSION),
        Z_OK);
    compChunk.resize(static_cast<int>(cChunkBound));

    QByteArray rawChunk;
    writeU32(rawChunk, 0xB1FE3AA2u);
    writeU32(rawChunk, 2u);  // header version 2
    writeU32(rawChunk, 61u); // header size (41 + 20)
    writeU32(rawChunk, static_cast<quint32>(compChunk.size()));
    rawChunk.append(fguidBytes);
    writeU64(rawChunk, 0x0102030405060708ULL);
    rawChunk.append(char(0x01)); // zlib compressed
    rawChunk.append(chunkSha1);
    rawChunk.append(compChunk);

    QByteArray outChunk;
    QString chunkErr;
    QVERIFY2(EpicManifestParser::decompressChunk(rawChunk, chunkSha1, outChunk,
                                                 &chunkErr),
             qPrintable(chunkErr));
    QCOMPARE(outChunk, chunkPayload);

    // Tampered SHA-1 must fail verification
    QByteArray badSha = chunkSha1;
    badSha[0] = static_cast<char>(badSha[0] ^ 0xFF);
    QVERIFY(!EpicManifestParser::decompressChunk(rawChunk, badSha, outChunk,
                                                 &chunkErr));

    // Also test JSON fallback manifest parsing
    const QByteArray jsonManifest =
        "{\"ManifestFileVersion\":\"18\","
        "\"AppNameString\":\"AlanWake\","
        "\"BuildVersionString\":\"1.0.1\","
        "\"LaunchExeString\":\"AlanWake.exe\","
        "\"LaunchCommand\":\"-nointro\","
        "\"FileManifestList\":[{\"Filename\":\"AlanWake.exe\","
        "\"bIsUnixExecutable\":true,"
        "\"FileChunkParts\":[{\"Guid\":\"AABBCCDD\",\"Offset\":\"0\",\"Size\":"
        "\"1024\"}]}],"
        "\"ChunkHashList\":{\"AABBCCDD\":\"00000000000000FF\"},"
        "\"DataGroupList\":{\"AABBCCDD\":\"02\"},"
        "\"ChunkFilesizeList\":{\"AABBCCDD\":\"512\"}}";
    EpicManifest jsonParsed;
    QVERIFY2(EpicManifestParser::parse(jsonManifest, jsonParsed, &parseErr),
             qPrintable(parseErr));
    QCOMPARE(jsonParsed.appName, QStringLiteral("AlanWake"));
    QCOMPARE(jsonParsed.launchExe, QStringLiteral("AlanWake.exe"));
    QCOMPARE(jsonParsed.totalInstallSize, static_cast<qint64>(1024));
    QCOMPARE(jsonParsed.totalDownloadSize, static_cast<qint64>(512));
  }

  void testEpicAuthCodeDatabaseAndGameLifecycle() {
    // 1. Auth code extraction variants
    QCOMPARE(EpicService::extractAuthCode(QStringLiteral("abc123def456")),
             QStringLiteral("abc123def456"));
    QCOMPARE(EpicService::extractAuthCode(
                 QStringLiteral("{\"redirectUrl\":\"https://localhost/"
                                "cb?code=fromurl\",\"authorizationCode\":"
                                "\"jsoncode789\",\"sid\":null}")),
             QStringLiteral("jsoncode789"));
    QCOMPARE(EpicService::extractAuthCode(QStringLiteral(
                 "https://www.epicgames.com/id/api/redirect?code=urlcode456")),
             QStringLiteral("urlcode456"));
    QCOMPARE(EpicService::extractAuthCode(QStringLiteral("  \"quoted99\"  ")),
             QStringLiteral("quoted99"));

    // 2. Database + GameManager + EpicService + LaunchPipeline integration
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath(QStringLiteral("epic_test.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    pipeline.setEpicService(&epicSvc);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    epicSvc.setGameManager(&gm);

    // Seed Epic library cache
    EpicLibraryItem item;
    item.appName = QStringLiteral("CelesteApp");
    item.namespaceId = QStringLiteral("ns1");
    item.catalogItemId = QStringLiteral("cat1");
    item.title = QStringLiteral("Celeste");
    item.developer = QStringLiteral("Maddy Makes Games");
    item.description = QStringLiteral("Climb Celeste Mountain.");
    item.downloadSize = 1024 * 1024 * 500;
    item.installSize = 1024 * 1024 * 1200;
    item.lastSynced = 1700000000;
    QVERIFY(db.saveEpicLibraryItems({item}));
    epicSvc.libraryModel()->reload();

    QCOMPARE(epicSvc.libraryModel()->rowCount(), 1);
    QCOMPARE(epicSvc.libraryModel()
                 ->get(0)
                 .value(QStringLiteral("isInstalled"))
                 .toBool(),
             false);

    // Regression: constructing EpicService against a DB with >= 2 cached Epic
    // items triggers std::sort -> getDownloadState() in constructor; must not
    // access uninitialized m_downloads.
    EpicLibraryItem item2;
    item2.appName = QStringLiteral("LimboApp");
    item2.namespaceId = QStringLiteral("ns2");
    item2.catalogItemId = QStringLiteral("cat2");
    item2.title = QStringLiteral("LIMBO");
    item2.lastSynced = 1700000001;
    QVERIFY(db.saveEpicLibraryItems({item, item2}));
    {
      EpicService restartedSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
      QCOMPARE(restartedSvc.libraryModel()->rowCount(), 2);
    }
    QVERIFY(db.saveEpicLibraryItems({item}));
    QVERIFY(db.clearEpicLibrary());
    QVERIFY(db.saveEpicLibraryItems({item}));
    epicSvc.libraryModel()->reload();

    // Create dummy installed game directory & executable on disk
    const QString installDir = tmpDir.filePath(QStringLiteral("Games/Celeste"));
    QVERIFY(QDir().mkpath(installDir));
    const QString exePath = installDir + QStringLiteral("/Celeste.exe");
    QFile exeFile(exePath);
    QVERIFY(exeFile.open(QIODevice::WriteOnly));
    exeFile.write("MZ\x90\x00");
    exeFile.close();

    // Register Epic game with Default prefix & Default runner ("")
    const QString gameId = gm.registerEpicGame(
        item.appName, item.namespaceId, item.catalogItemId, item.title, exePath,
        installDir, QStringLiteral("-windowed"), QStringLiteral("1.4.0.0"),
        QString(), QStringLiteral("default-prefix"));
    QVERIFY(!gameId.isEmpty());
    QCOMPARE(gm.model()->rowCount(), 1);
    QCOMPARE(gm.model()->get(0).value(QStringLiteral("isEpic")).toBool(), true);
    QCOMPARE(gm.model()->get(0).value(QStringLiteral("prefixId")).toString(),
             QStringLiteral("default-prefix"));
    QCOMPARE(gm.model()->get(0).value(QStringLiteral("runnerId")).toString(),
             QString());
    QCOMPARE(epicSvc.libraryModel()
                 ->get(0)
                 .value(QStringLiteral("isInstalled"))
                 .toBool(),
             true);
    QCOMPARE(epicSvc.libraryModel()
                 ->get(0)
                 .value(QStringLiteral("installedGameId"))
                 .toString(),
             gameId);

    // Verify Epic launch args generation
    auto loadedGame = db.getGame(gameId);
    QVERIFY(loadedGame.has_value());
    QVERIFY(loadedGame->isEpic());
    const QStringList epicArgs = LaunchPipeline::buildEpicLaunchArgs(
        *loadedGame, QStringLiteral("excode123"), QStringLiteral("acc42"),
        QStringLiteral("PlayerOne"));
    QVERIFY(epicArgs.contains(QStringLiteral("-AUTH_PASSWORD=excode123")));
    QVERIFY(epicArgs.contains(QStringLiteral("-AUTH_TYPE=exchangecode")));
    QVERIFY(epicArgs.contains(QStringLiteral("-epicapp=CelesteApp")));
    QVERIFY(epicArgs.contains(QStringLiteral("-EpicPortal")));
    QVERIFY(epicArgs.contains(QStringLiteral("-epicusername=PlayerOne")));

    RunnerRecord protonRunner;
    protonRunner.id = QStringLiteral("runner-proton");
    protonRunner.name = QStringLiteral("Proton-GE");
    protonRunner.type = QStringLiteral("proton-ge");
    protonRunner.path = QStringLiteral("/opt/proton-ge");
    protonRunner.binaryPath = QStringLiteral("/opt/proton-ge/proton");
    auto defPfx = db.getPrefix(QStringLiteral("default-prefix"));
    QVERIFY(defPfx.has_value());
    const LaunchPlan plan =
        pipeline.buildLaunchPlan(*loadedGame, protonRunner, *defPfx, epicArgs);
    QVERIFY(
        plan.arguments.contains(QStringLiteral("-AUTH_PASSWORD=excode123")));
    QVERIFY(plan.arguments.contains(QStringLiteral("-windowed")));

    // Remove Epic game WITH deleteGameFiles = true -> deletes folder on disk,
    // keeps in Epic account cache
    QVERIFY(gm.removeGame(gameId, false, true));
    QVERIFY(!QDir(installDir).exists());
    QCOMPARE(gm.model()->rowCount(), 0);
    QCOMPARE(epicSvc.libraryModel()->rowCount(), 1);
    QCOMPARE(epicSvc.libraryModel()
                 ->get(0)
                 .value(QStringLiteral("isInstalled"))
                 .toBool(),
             false);
  }

  void testEpicQmlUiAndNavigation() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    QSettings rawSettings(QStringLiteral("Tsuki"),
                          QStringLiteral("TsukiLauncher"));
    const bool hadEpicBadge =
        rawSettings.contains(QStringLiteral("appearance/showEpicBadge"));
    const QVariant oldEpicBadge =
        rawSettings.value(QStringLiteral("appearance/showEpicBadge"));
    const auto restoreEpicSettings = qScopeGuard([&]() {
      if (hadEpicBadge)
        rawSettings.setValue(QStringLiteral("appearance/showEpicBadge"),
                             oldEpicBadge);
      else
        rawSettings.remove(QStringLiteral("appearance/showEpicBadge"));
    });

    DatabaseManager db(tmpDir.filePath(QStringLiteral("epic_qml.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    settings.setShowEpicBadge(true);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    pipeline.setEpicService(&epicSvc);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    epicSvc.setGameManager(&gm);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);

    EpicLibraryItem item;
    item.appName = QStringLiteral("HadesApp");
    item.namespaceId = QStringLiteral("ns2");
    item.catalogItemId = QStringLiteral("cat2");
    item.title = QStringLiteral("Hades");
    item.developer = QStringLiteral("Supergiant Games");
    item.downloadSize = 1024LL * 1024 * 1024 * 5;
    item.installSize = 1024LL * 1024 * 1024 * 15;
    QVERIFY(db.saveEpicLibraryItems({item}));
    epicSvc.libraryModel()->reload();

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QStringList qmlErrors;
    QObject::connect(
        &engine, &QQmlEngine::warnings, &win,
        [&](const QList<QQmlError> &warnings) {
          for (const QQmlError &err : warnings) {
            const QString txt = err.toString();
            if (txt.contains(QStringLiteral("ReferenceError")) ||
                txt.contains(QStringLiteral("TypeError")) ||
                txt.contains(QStringLiteral("Binding loop")) ||
                txt.contains(QStringLiteral("Required property"))) {
              qmlErrors << txt;
            }
          }
        });

    // 1. Sidebar 3rd tab is "Epic Games" (replacing "Recent")
    QQmlComponent sidebarComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/Sidebar.qml")));
    QVERIFY2(sidebarComp.isReady(), qPrintable(sidebarComp.errorString()));
    std::unique_ptr<QObject> sidebarObj(sidebarComp.create());
    QVERIFY(sidebarObj != nullptr);
    const QVariantList navModel = sidebarObj->property("navModel").toList();
    QVERIFY(navModel.size() >= 3);
    QCOMPARE(navModel.at(2).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("Stores"));
    QCOMPARE(navModel.at(2).toMap().value(QStringLiteral("section")).toString(),
             QStringLiteral("epic"));
    for (const QVariant &v : navModel) {
      QVERIFY(v.toMap().value(QStringLiteral("name")).toString() !=
              QStringLiteral("Recent"));
    }
    sidebarObj.reset();

    // 2. HomePage cycles to "epic" on 3rd tab
    QQmlComponent homeComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/HomePage.qml")));
    QVERIFY2(homeComp.isReady(), qPrintable(homeComp.errorString()));
    std::unique_ptr<QObject> homeObj(homeComp.create());
    QVERIFY(homeObj != nullptr);
    qobject_cast<QQuickItem *>(homeObj.get())->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(homeObj.get())->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();
    QCOMPARE(homeObj->property("activeSection").toString(),
             QStringLiteral("library"));
    QVERIFY(QMetaObject::invokeMethod(homeObj.get(), "cycleTab",
                                      Q_ARG(QVariant, QVariant(1))));
    QVERIFY(QMetaObject::invokeMethod(homeObj.get(), "cycleTab",
                                      Q_ARG(QVariant, QVariant(1))));
    QCOMPARE(homeObj->property("activeSection").toString(),
             QStringLiteral("epic"));
    homeObj.reset();

    // 3. EpicLibraryView loads cleanly
    QQmlComponent epicViewComp(
        &engine,
        resolveQmlUrl(QStringLiteral("src/qml/pages/EpicLibraryView.qml")));
    QVERIFY2(epicViewComp.isReady(), qPrintable(epicViewComp.errorString()));
    std::unique_ptr<QObject> epicViewObj(epicViewComp.create());
    QVERIFY(epicViewObj != nullptr);
    qobject_cast<QQuickItem *>(epicViewObj.get())
        ->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(epicViewObj.get())->setSize(QSizeF(1060, 820));
    QCoreApplication::processEvents();
    QVERIFY(epicViewObj->findChild<QQuickItem *>(
                QStringLiteral("epicOpenBrowserBtn")) != nullptr);
    QVERIFY(epicViewObj->findChild<QQuickItem *>(
                QStringLiteral("epicTokenField")) != nullptr);
    QVERIFY(epicViewObj->findChild<QQuickItem *>(
                QStringLiteral("epicSignInBtn")) != nullptr);
    epicViewObj.reset();

    // 4. EpicDownloadDialog defaults to Default prefix and Default runner
    QQmlComponent dlDlgComp(&engine,
                            resolveQmlUrl(QStringLiteral(
                                "src/qml/components/EpicDownloadDialog.qml")));
    QVERIFY2(dlDlgComp.isReady(), qPrintable(dlDlgComp.errorString()));
    std::unique_ptr<QObject> dlDlgObj(dlDlgComp.create());
    QVERIFY(dlDlgObj != nullptr);
    dlDlgObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QVERIFY(QMetaObject::invokeMethod(
        dlDlgObj.get(), "openForApp",
        Q_ARG(QVariant, QVariant(QStringLiteral("HadesApp")))));
    QCoreApplication::processEvents();
    QCOMPARE(dlDlgObj->property("useDedicatedPrefix").toBool(), false);
    QCOMPARE(dlDlgObj->property("runnerIndex").toInt(), 0);
    const auto pfxList = prefixMgr.prefixesVariant();
    const int selPfxIdx = dlDlgObj->property("existingPrefixIndex").toInt();
    QVERIFY(selPfxIdx >= 0 && selPfxIdx < pfxList.size());
    QCOMPARE(
        pfxList.at(selPfxIdx).toMap().value(QStringLiteral("id")).toString(),
        QStringLiteral("default-prefix"));
    dlDlgObj.reset();

    // 5. GameDetailPage uninstalled Epic mode -> Download button & Overview
    // card
    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
    std::unique_ptr<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), QString()},
         {QStringLiteral("epicAppName"), QStringLiteral("HadesApp")}}));
    QVERIFY(detailObj != nullptr);
    qobject_cast<QQuickItem *>(detailObj.get())
        ->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(detailObj.get())->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();
    QCOMPARE(detailObj->property("isUninstalledEpic").toBool(), true);
    auto *primaryBtn = detailObj->findChild<QQuickItem *>(
        QStringLiteral("detailPrimaryActionBtn"));
    QVERIFY(primaryBtn != nullptr);
    QCOMPARE(primaryBtn->property("text").toString(),
             QStringLiteral("Download"));
    auto *overviewCard =
        detailObj->findChild<QQuickItem *>(QStringLiteral("epicOverviewCard"));
    QVERIFY(overviewCard != nullptr);
    QCOMPARE(overviewCard->isVisible(), true);
    detailObj.reset();

    // 6. MediaGrid Epic badge visibility obeys appSettings.showEpicBadge
    const QString hadesDir = tmpDir.filePath(QStringLiteral("Games/Hades"));
    QVERIFY(QDir().mkpath(hadesDir));
    const QString hadesExe = hadesDir + QStringLiteral("/Hades.exe");
    QFile f(hadesExe);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("MZ\x90\x00");
    f.close();
    const QString hadesGameId =
        gm.registerEpicGame(item.appName, item.namespaceId, item.catalogItemId,
                            item.title, hadesExe, hadesDir);
    QVERIFY(!hadesGameId.isEmpty());

    QQmlComponent gridComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/MediaGrid.qml")));
    QVERIFY2(gridComp.isReady(), qPrintable(gridComp.errorString()));
    std::unique_ptr<QObject> gridObj(gridComp.createWithInitialProperties(
        {{QStringLiteral("model"), QVariant::fromValue(gm.model())}}));
    QVERIFY(gridObj != nullptr);
    qobject_cast<QQuickItem *>(gridObj.get())->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(gridObj.get())->setSize(QSizeF(1000, 720));
    QCoreApplication::processEvents();
    auto findVisualChild = [](QQuickItem *rootItem,
                              const QString &objName) -> QQuickItem * {
      if (!rootItem)
        return nullptr;
      QList<QQuickItem *> stack{rootItem};
      while (!stack.isEmpty()) {
        QQuickItem *cur = stack.takeLast();
        if (cur->objectName() == objName)
          return cur;
        for (QQuickItem *ch : cur->childItems()) {
          stack.append(ch);
        }
      }
      return nullptr;
    };
    gm.model()->setFilterType(-1);
    QCOMPARE(gm.model()->rowCount(), 1);
    QQuickItem *gridItem = qobject_cast<QQuickItem *>(gridObj.get());
    QQuickItem *epicBadge = nullptr;
    QTRY_VERIFY((epicBadge = findVisualChild(
                     gridItem, QStringLiteral("epicCardBadge"))) != nullptr);
    QTRY_COMPARE(epicBadge->isVisible(), true);
    settings.setShowEpicBadge(false);
    QTRY_COMPARE(epicBadge->isVisible(), false);
    gridObj.reset();

    // 7. RemoveGameDialog removes installed Epic game files from disk
    QQmlComponent remComp(&engine,
                          resolveQmlUrl(QStringLiteral(
                              "src/qml/components/RemoveGameDialog.qml")));
    QVERIFY2(remComp.isReady(), qPrintable(remComp.errorString()));
    std::unique_ptr<QObject> remObj(remComp.create());
    QVERIFY(remObj != nullptr);
    remObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QVERIFY(QMetaObject::invokeMethod(
        remObj.get(), "openDialog", Q_ARG(QVariant, QVariant(hadesGameId)),
        Q_ARG(QVariant, QVariant(QStringLiteral("Hades"))),
        Q_ARG(QVariant, QVariant(QStringLiteral("default-prefix")))));
    QCoreApplication::processEvents();
    QCOMPARE(remObj->property("isEpicGame").toBool(), true);
    auto *remContent = remObj->property("contentItem").value<QQuickItem *>();
    QVERIFY(remContent != nullptr);
    auto *remConfirmBtn =
        remContent->findChild<QQuickItem *>(QStringLiteral("removeConfirmBtn"));
    QVERIFY(remConfirmBtn != nullptr);
    QVERIFY(QMetaObject::invokeMethod(remConfirmBtn, "clicked"));
    QCoreApplication::processEvents();
    QVERIFY(!QDir(hadesDir).exists());
    remObj.reset();

    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));
  }

  void testEpicImportCopyMoveInPlaceAndRemoveToggle() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    DatabaseManager db(tmpDir.filePath(QStringLiteral("epic_import.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    pipeline.setEpicService(&epicSvc);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    epicSvc.setGameManager(&gm);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);

    EpicLibraryItem gw;
    gw.appName = QStringLiteral("GhostwireApp");
    gw.namespaceId = QStringLiteral("ns_gw");
    gw.catalogItemId = QStringLiteral("cat_gw");
    gw.title = QStringLiteral("Ghostwire Tokyo");
    QVERIFY(db.saveEpicLibraryItems({gw}));
    epicSvc.libraryModel()->reload();

    // Create Heroic-style pre-downloaded game tree
    const QString heroicDir =
        tmpDir.filePath(QStringLiteral("Heroic/GhostwireTokyo"));
    const QString subBin =
        heroicDir + QStringLiteral("/Snowfall/Binaries/Win64");
    QVERIFY(QDir().mkpath(subBin));
    const QString shippingExe =
        subBin + QStringLiteral("/GhostwireTokyo-Win64-Shipping.exe");
    {
      QFile ef(shippingExe);
      QVERIFY(ef.open(QIODevice::WriteOnly));
      ef.write(QByteArray(4096, 'G'));
      ef.close();
    }
    const QString pakFile = heroicDir + QStringLiteral("/Snowfall/data.pak");
    {
      QFile pf(pakFile);
      QVERIFY(pf.open(QIODevice::WriteOnly));
      pf.write(QByteArray(8192, 'P'));
      pf.close();
    }

    const QString targetBase = tmpDir.filePath(QStringLiteral("TsukiEpic"));
    QVERIFY(QDir().mkpath(targetBase));

    const QVariantMap info =
        epicSvc.inspectImportSource(gw.appName, heroicDir, targetBase);
    QCOMPARE(info.value(QStringLiteral("valid")).toBool(), true);
    QCOMPARE(info.value(QStringLiteral("fileCount")).toInt(), 2);
    QVERIFY(info.value(QStringLiteral("suggestedExe"))
                .toString()
                .endsWith(QStringLiteral("GhostwireTokyo-Win64-Shipping.exe")));

    // 1. Copy mode keeps source untouched and registers in targetBase/Ghostwire
    // Tokyo
    QSignalSpy finSpy(&epicSvc, &EpicService::downloadFinished);
    epicSvc.importGame(gw.appName, heroicDir, QStringLiteral("copy"),
                       targetBase, QString(), QStringLiteral("default-prefix"));
    QTRY_COMPARE_WITH_TIMEOUT(finSpy.count(), 1, 5000);
    const QString copiedGameId = finSpy.takeFirst().at(1).toString();
    QVERIFY(!copiedGameId.isEmpty());
    QVERIFY(QDir(heroicDir).exists());
    const QString expectedCopyDir =
        targetBase + QStringLiteral("/Ghostwire Tokyo");
    QVERIFY(QFileInfo::exists(
        expectedCopyDir +
        QStringLiteral(
            "/Snowfall/Binaries/Win64/GhostwireTokyo-Win64-Shipping.exe")));
    QCOMPARE(db.getGame(copiedGameId)->epicInPlaceImported, false);

    // Verify RemoveGameDialog defaults deleteEpicFilesToggle=true on copied
    // game, and unchecking preserves disk files
    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QQmlComponent remComp(&engine,
                          resolveQmlUrl(QStringLiteral(
                              "src/qml/components/RemoveGameDialog.qml")));
    QVERIFY2(remComp.isReady(), qPrintable(remComp.errorString()));
    std::unique_ptr<QObject> remObj(remComp.create());
    remObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QVERIFY(QMetaObject::invokeMethod(
        remObj.get(), "openDialog", Q_ARG(QVariant, QVariant(copiedGameId)),
        Q_ARG(QVariant, QVariant(QStringLiteral("Ghostwire Tokyo"))),
        Q_ARG(QVariant, QVariant(QStringLiteral("default-prefix")))));
    QCoreApplication::processEvents();
    auto *remContent = remObj->property("contentItem").value<QQuickItem *>();
    QVERIFY(remContent != nullptr);
    auto *delToggle = remContent->findChild<QQuickItem *>(
        QStringLiteral("deleteEpicFilesToggle"));
    QVERIFY(delToggle != nullptr);
    QCOMPARE(delToggle->property("checked").toBool(), true);
    delToggle->setProperty("checked", false);
    auto *remBtn =
        remContent->findChild<QQuickItem *>(QStringLiteral("removeConfirmBtn"));
    QVERIFY(QMetaObject::invokeMethod(remBtn, "clicked"));
    QCoreApplication::processEvents();
    QVERIFY(QDir(expectedCopyDir).exists());
    QVERIFY(QDir(expectedCopyDir).removeRecursively());

    // 2. Move mode relocates source -> destination and deletes original folder
    epicSvc.importGame(gw.appName, heroicDir, QStringLiteral("move"),
                       targetBase, QString(), QStringLiteral("default-prefix"));
    QTRY_COMPARE_WITH_TIMEOUT(finSpy.count(), 1, 5000);
    const QString movedId = finSpy.takeFirst().at(1).toString();
    QVERIFY(!movedId.isEmpty());
    QVERIFY(!QDir(heroicDir).exists());
    QVERIFY(QDir(expectedCopyDir).exists());
    QCOMPARE(db.getGame(movedId)->epicInPlaceImported, false);
    QVERIFY(gm.removeGame(movedId, false, false));

    // 3. Keep-in-place mode registers folder directly, and RemoveGameDialog
    // defaults toggle OFF
    epicSvc.importGame(gw.appName, expectedCopyDir, QStringLiteral("in_place"));
    QTRY_COMPARE_WITH_TIMEOUT(finSpy.count(), 1, 5000);
    const QString inPlaceId = finSpy.takeFirst().at(1).toString();
    QVERIFY(!inPlaceId.isEmpty());
    QCOMPARE(db.getGame(inPlaceId)->epicInPlaceImported, true);
    QCOMPARE(db.getGame(inPlaceId)->epicInstallDir, expectedCopyDir);

    QVERIFY(QMetaObject::invokeMethod(
        remObj.get(), "openDialog", Q_ARG(QVariant, QVariant(inPlaceId)),
        Q_ARG(QVariant, QVariant(QStringLiteral("Ghostwire Tokyo"))),
        Q_ARG(QVariant, QVariant(QStringLiteral("default-prefix")))));
    QCoreApplication::processEvents();
    QCOMPARE(delToggle->property("checked").toBool(), false);
    QVERIFY(QMetaObject::invokeMethod(remBtn, "clicked"));
    QCoreApplication::processEvents();
    QVERIFY(QDir(expectedCopyDir).exists());
    remObj.reset();

    // 4. QML UI: GameDetailPage shows dropdown next to Download &
    // EpicImportDialog defaults to Copy
    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
    std::unique_ptr<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), QString()},
         {QStringLiteral("epicAppName"), QStringLiteral("GhostwireApp")}}));
    QVERIFY(detailObj != nullptr);
    qobject_cast<QQuickItem *>(detailObj.get())
        ->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(detailObj.get())->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();
    auto *dropBtn = detailObj->findChild<QQuickItem *>(
        QStringLiteral("detailActionsDropdownBtn"));
    QVERIFY(dropBtn != nullptr);
    QCOMPARE(dropBtn->isVisible(), true);
    detailObj.reset();

    QQmlComponent impComp(&engine,
                          resolveQmlUrl(QStringLiteral(
                              "src/qml/components/EpicImportDialog.qml")));
    QVERIFY2(impComp.isReady(), qPrintable(impComp.errorString()));
    std::unique_ptr<QObject> impObj(impComp.create());
    QVERIFY(impObj != nullptr);
    impObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QVERIFY(QMetaObject::invokeMethod(
        impObj.get(), "openForApp",
        Q_ARG(QVariant, QVariant(QStringLiteral("GhostwireApp")))));
    QCoreApplication::processEvents();
    QCOMPARE(impObj->property("transferMode").toString(),
             QStringLiteral("copy"));
    QCOMPARE(impObj->property("runnerIndex").toInt(), 0);
    QCOMPARE(impObj->property("useDedicatedPrefix").toBool(), false);
    impObj.reset();
  }

  void testMultiplayerRuntimesEosOverlayAndPrefixRegistry() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QByteArray oldXdgDataHome = qgetenv("XDG_DATA_HOME");
    const bool hadXdgDataHome = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", tmpDir.path().toUtf8());
    const auto restoreXdg = qScopeGuard([&]() {
      if (hadXdgDataHome)
        qputenv("XDG_DATA_HOME", oldXdgDataHome);
      else
        qunsetenv("XDG_DATA_HOME");
    });

    // 1. GameRecord launch config round-trip for online/multiplayer flags
    GameRecord rec;
    rec.id = QStringLiteral("epic-gw");
    rec.epicInPlaceImported = true;
    rec.enableEosOverlay = true;
    rec.enableEacRuntime = true;
    rec.enableBattlEyeRuntime = true;
    const QString cfgJson = rec.launchConfigToJson();
    GameRecord restored;
    restored.applyLaunchConfigJson(cfgJson);
    QCOMPARE(restored.epicInPlaceImported, true);
    QCOMPARE(restored.enableEosOverlay, true);
    QCOMPARE(restored.enableEacRuntime, true);
    QCOMPARE(restored.enableBattlEyeRuntime, true);

    // 2. PrefixManager::configureEosOverlayRegistry updates user.reg safely
    const QString fakePrefix = tmpDir.filePath(QStringLiteral("FakePrefix"));
    QVERIFY(QDir().mkpath(fakePrefix));
    {
      QFile regFile(fakePrefix + QStringLiteral("/user.reg"));
      QVERIFY(regFile.open(QIODevice::WriteOnly | QIODevice::Text));
      regFile.write(
          "WINE REGISTRY Version "
          "2\n\n[Software\\\\Wine\\\\AppDefaults]\n\"Version\"=\"win10\"\n");
      regFile.close();
    }
    const QString overlayDir =
        AppSettings::toolsDir() + QStringLiteral("/eos_overlay");
    QVERIFY(QDir().mkpath(overlayDir));
    {
      QFile marker(overlayDir +
                   QStringLiteral("/EOSOverlayRenderer-Win64-Shipping.exe"));
      QVERIFY(marker.open(QIODevice::WriteOnly));
      marker.write("MZ");
      marker.close();
    }
    {
      QFile vf(overlayDir + QStringLiteral("/.tsuki_eos_version"));
      QVERIFY(vf.open(QIODevice::WriteOnly | QIODevice::Text));
      vf.write("1.16.0");
      vf.close();
    }

    QVERIFY(PrefixManager::configureEosOverlayRegistry(fakePrefix, overlayDir,
                                                       true));
    {
      QFile regFile(fakePrefix + QStringLiteral("/user.reg"));
      QVERIFY(regFile.open(QIODevice::ReadOnly | QIODevice::Text));
      const QString content = QString::fromUtf8(regFile.readAll());
      QVERIFY(content.contains(
          QStringLiteral("[Software\\\\Wine\\\\AppDefaults]")));
      QVERIFY(
          content.contains(QStringLiteral("[Software\\\\Epic Games\\\\EOS]")));
      QVERIFY(content.contains(QStringLiteral("\"OverlayPath\"=\"Z:") +
                               overlayDir + QLatin1Char('"')));
    }
    QVERIFY(PrefixManager::configureEosOverlayRegistry(fakePrefix, QString(),
                                                       false));
    {
      QFile regFile(fakePrefix + QStringLiteral("/user.reg"));
      QVERIFY(regFile.open(QIODevice::ReadOnly | QIODevice::Text));
      const QString content = QString::fromUtf8(regFile.readAll());
      QVERIFY(content.contains(
          QStringLiteral("[Software\\\\Wine\\\\AppDefaults]")));
      QVERIFY(!content.contains(QStringLiteral("OverlayPath")));
    }

    // 3. Space-safe symlink + EAC/BattlEye runtime resolution + LaunchPipeline
    // injection
    const QString spacedDir =
        tmpDir.filePath(QStringLiteral("Steam/Proton EasyAntiCheat Runtime"));
    QVERIFY(QDir().mkpath(spacedDir));
    const QString safeLink = RunnerManager::ensureSpaceSafeRuntimePath(
        spacedDir, QStringLiteral("test_eac_link"));
    QVERIFY(!safeLink.contains(QLatin1Char(' ')));
    QVERIFY(QFileInfo(safeLink).isSymLink());

    const QString eacDir =
        AppSettings::toolsDir() + QStringLiteral("/runtimes/eac_runtime");
    const QString beDir =
        AppSettings::toolsDir() + QStringLiteral("/runtimes/battleye_runtime");
    QVERIFY(QDir().mkpath(eacDir + QStringLiteral("/v2/lib64")));
    QVERIFY(QDir().mkpath(beDir + QStringLiteral("/v2/lib64")));
    QCOMPARE(RunnerManager::resolveEacRuntimePath(), QDir::cleanPath(eacDir));
    QCOMPARE(RunnerManager::resolveBattlEyeRuntimePath(),
             QDir::cleanPath(beDir));

    DatabaseManager db(tmpDir.filePath(QStringLiteral("mp_test.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    pipeline.setEpicService(&epicSvc);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    epicSvc.setGameManager(&gm);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);

    QCOMPARE(epicSvc.isEosOverlayInstalled(), true);
    QCOMPARE(epicSvc.eosOverlayVersion(), QStringLiteral("1.16.0"));
    QCOMPARE(runnerMgr.eacRuntimeAvailable(), true);
    QCOMPARE(runnerMgr.battleyeRuntimeAvailable(), true);

    const QString gameDir = tmpDir.filePath(QStringLiteral("Games/GW"));
    QVERIFY(QDir().mkpath(gameDir));
    const QString exePath = gameDir + QStringLiteral("/Game.exe");
    {
      QFile ef(exePath);
      QVERIFY(ef.open(QIODevice::WriteOnly));
      ef.write("MZ");
      ef.close();
    }
    const QString gameId = gm.registerEpicGame(
        QStringLiteral("GWApp"), QStringLiteral("ns"), QStringLiteral("cat"),
        QStringLiteral("Ghostwire"), exePath, gameDir);
    QVERIFY(!gameId.isEmpty());
    QVERIFY(gm.updateGameDetails(
        gameId, {{QStringLiteral("enableEosOverlay"), true},
                 {QStringLiteral("enableEacRuntime"), true},
                 {QStringLiteral("enableBattlEyeRuntime"), true}}));

    const auto loadedOpt = db.getGame(gameId);
    QVERIFY(loadedOpt.has_value());
    RunnerRecord protonRunner;
    protonRunner.id = QStringLiteral("p-test");
    protonRunner.name = QStringLiteral("GE-Proton Test");
    protonRunner.type = QStringLiteral("proton");
    protonRunner.binaryPath = QStringLiteral("/usr/bin/true");
    PrefixRecord pfx;
    pfx.id = QStringLiteral("default-prefix");
    pfx.name = QStringLiteral("Default");
    pfx.path = fakePrefix;
    const LaunchPlan plan =
        pipeline.buildLaunchPlan(*loadedOpt, protonRunner, pfx);
    QCOMPARE(plan.environment.value(QStringLiteral("PROTON_EAC_RUNTIME")),
             QDir::cleanPath(eacDir));
    QCOMPARE(plan.environment.value(QStringLiteral("PROTON_BATTLEYE_RUNTIME")),
             QDir::cleanPath(beDir));

    // 4. QML toggles on GameDetailPage load and persist multiplayer options
    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QQmlComponent detailComp(&engine, resolveQmlUrl(QStringLiteral(
                                          "src/qml/pages/GameDetailPage.qml")));
    QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
    std::unique_ptr<QObject> detailObj(detailComp.createWithInitialProperties(
        {{QStringLiteral("gameId"), gameId},
         {QStringLiteral("epicAppName"), QStringLiteral("GWApp")}}));
    QVERIFY(detailObj != nullptr);
    qobject_cast<QQuickItem *>(detailObj.get())
        ->setParentItem(win.contentItem());
    qobject_cast<QQuickItem *>(detailObj.get())->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();

    auto *eosTgl =
        detailObj->findChild<QQuickItem *>(QStringLiteral("eosOverlayToggle"));
    auto *eacTgl =
        detailObj->findChild<QQuickItem *>(QStringLiteral("eacRuntimeToggle"));
    auto *beTgl = detailObj->findChild<QQuickItem *>(
        QStringLiteral("battleyeRuntimeToggle"));
    QVERIFY(eosTgl != nullptr);
    QVERIFY(eacTgl != nullptr);
    QVERIFY(beTgl != nullptr);
    QCOMPARE(eosTgl->property("checked").toBool(), true);
    QCOMPARE(eacTgl->property("checked").toBool(), true);
    QCOMPARE(beTgl->property("checked").toBool(), true);
    detailObj.reset();
  }

  void testLazyQmlTabsModalsAndZeroFboCards() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    DatabaseManager db(tmpDir.filePath(QStringLiteral("lazy_ram.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    SteamGridDbService sgdb(&settings, &dl);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    pipeline.setEpicService(&epicSvc);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    epicSvc.setGameManager(&gm);
    UiController uiCtrl(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);

    // Seed one local game so MediaGrid instantiates a RoundedCover card
    // delegate
    const QString exePath = tmpDir.filePath(QStringLiteral("demo.sh"));
    QFile exeFile(exePath);
    QVERIFY(exeFile.open(QIODevice::WriteOnly));
    exeFile.write("#!/bin/sh\nexit 0\n");
    exeFile.close();
    const QString gameId =
        gm.addNativeGame(QStringLiteral("Demo Game"), exePath, tmpDir.path());
    QVERIFY(!gameId.isEmpty());

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QStringList qmlErrors;
    QObject::connect(
        &engine, &QQmlEngine::warnings, &engine,
        [&](const QList<QQmlError> &warnings) {
          for (const QQmlError &err : warnings) {
            const QString txt = err.toString();
            if (txt.contains(QStringLiteral("ReferenceError")) ||
                txt.contains(QStringLiteral("TypeError")) ||
                txt.contains(QStringLiteral("Binding loop")) ||
                txt.contains(QStringLiteral("Required property"))) {
              qmlErrors << txt;
            }
          }
        });

    // 1. Load Main.qml and verify secondary tabs & modals start unloaded
    QQmlComponent mainComp(&engine,
                           QUrl(QStringLiteral("qrc:/tsuki_app/qml/Main.qml")));
    QVERIFY2(mainComp.isReady(), qPrintable(mainComp.errorString()));
    std::unique_ptr<QObject> mainObj(mainComp.create());
    QVERIFY(mainObj != nullptr);
    QCoreApplication::processEvents();

    QCOMPARE(mainObj->property("isWinetricksOpen").toBool(), false);
    // Secondary views must not be instantiated at startup
    QVERIFY(mainObj->findChild<QQuickItem *>(
                QStringLiteral("epicLibraryView")) == nullptr);

    // 2. Opening Winetricks lazy-loads the single global modal and sets
    // HomePage externalModalOpen
    QVERIFY(QMetaObject::invokeMethod(
        mainObj.get(), "openWinetricks",
        Q_ARG(QVariant, QVariant(QStringLiteral("default-prefix"))),
        Q_ARG(QVariant, QVariant(QStringLiteral("Default")))));
    QTRY_COMPARE(mainObj->property("isWinetricksOpen").toBool(), true);

    // 3. URL-based StackView push for SettingsPage and GameDetailPage works
    // cleanly
    QVERIFY(QMetaObject::invokeMethod(mainObj.get(), "openSettingsPage"));
    QCoreApplication::processEvents();
    QVERIFY(mainObj->findChild<QQuickItem *>(QStringLiteral("settingsPage")) !=
            nullptr);

    QVERIFY(QMetaObject::invokeMethod(mainObj.get(), "openGameDetailPage",
                                      Q_ARG(QVariant, QVariant(gameId)),
                                      Q_ARG(QVariant, QVariant(QString()))));
    QCoreApplication::processEvents();
    QVERIFY(mainObj->findChild<QQuickItem *>(
                QStringLiteral("gameDetailPage")) != nullptr);

    if (auto *win = qobject_cast<QQuickWindow *>(mainObj.get())) {
      win->close();
    }
    mainObj.reset();
    QCoreApplication::processEvents();

    // 4. Standalone HomePage tab cycling & lazy AddGameDialog open/close
    QQuickWindow testWin;
    testWin.resize(1280, 820);
    testWin.show();
    QVERIFY(QTest::qWaitForWindowExposed(&testWin));

    QQmlComponent homeComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/HomePage.qml")));
    QVERIFY2(homeComp.isReady(), qPrintable(homeComp.errorString()));
    std::unique_ptr<QObject> homeObj(homeComp.create());
    QVERIFY(homeObj != nullptr);
    auto *homeItem = qobject_cast<QQuickItem *>(homeObj.get());
    QVERIFY(homeItem != nullptr);
    homeItem->setParentItem(testWin.contentItem());
    homeItem->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();

    // Cycle through all 7 tab positions (library, favs, epic, downloads,
    // prefixes, runners, diagnostics, back to library)
    for (int step = 0; step < 7; ++step) {
      QVERIFY(QMetaObject::invokeMethod(homeObj.get(), "cycleTab",
                                        Q_ARG(QVariant, QVariant(1))));
      QCoreApplication::processEvents();
    }
    QCOMPARE(homeObj->property("activeSection").toString(),
             QStringLiteral("library"));
    QTRY_VERIFY(homeObj->findChild<QQuickItem *>(
                    QStringLiteral("epicLibraryView")) == nullptr);

    // externalModalOpen blocks HomePage.isAnyModalOpen()
    homeObj->setProperty("externalModalOpen", true);
    QVariant modalOpenVar;
    QVERIFY(QMetaObject::invokeMethod(homeObj.get(), "isAnyModalOpen",
                                      Q_RETURN_ARG(QVariant, modalOpenVar)));
    QCOMPARE(modalOpenVar.toBool(), true);
    homeObj->setProperty("externalModalOpen", false);

    // Lazy AddGameDialog opens on demand and unloads cleanly after Escape
    QCOMPARE(homeObj->property("isAddGameOpen").toBool(), false);
    QVERIFY(QMetaObject::invokeMethod(
        homeObj.get(), "openAddGameDialog",
        Q_ARG(QVariant, QVariant(QStringLiteral("windows")))));
    QTRY_COMPARE(homeObj->property("isAddGameOpen").toBool(), true);
    QTest::keyClick(&testWin, Qt::Key_Escape);
    QTRY_COMPARE(homeObj->property("isAddGameOpen").toBool(), false);

    homeObj.reset();
    QCoreApplication::processEvents();

    // 5. RoundedCover compiles & loads cleanly inside MediaGrid with lazy
    // actionOverlay
    QQmlComponent gridComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/MediaGrid.qml")));
    QVERIFY2(gridComp.isReady(), qPrintable(gridComp.errorString()));
    std::unique_ptr<QObject> gridObj(gridComp.createWithInitialProperties(
        {{QStringLiteral("model"), QVariant::fromValue(gm.model())}}));
    QVERIFY(gridObj != nullptr);
    auto *gridItem = qobject_cast<QQuickItem *>(gridObj.get());
    QVERIFY(gridItem != nullptr);
    gridItem->setParentItem(testWin.contentItem());
    gridItem->setSize(QSizeF(1000, 720));
    QCoreApplication::processEvents();

    auto *gv = gridObj->property("gridView").value<QQuickItem *>();
    QVERIFY(gv != nullptr);
    auto *currDelegate = gv->property("currentItem").value<QQuickItem *>();
    QVERIFY(currDelegate != nullptr);
    QVERIFY(
        QMetaObject::invokeMethod(currDelegate, "openContextMenuFromKeyboard"));
    QCoreApplication::processEvents();
    QCOMPARE(currDelegate->property("isMenuOpen").toBool(), true);
    currDelegate->setProperty("isMenuOpen", false);
    QCoreApplication::processEvents();
    gridObj.reset();
    QCoreApplication::processEvents();

    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));
  }

  void testAppImageShortcutAndDllOverrideOptIn() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("quickwins.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    // 1. AppImage desktop shortcut uses APPIMAGE env var and quotes spaces
    const QString fakeHome = tmpDir.filePath("fakehome");
    QDir().mkpath(fakeHome + "/.local/share/applications");
    const QByteArray oldHome = qgetenv("HOME");
    const QByteArray oldXdgData = qgetenv("XDG_DATA_HOME");
    const QByteArray oldAppImage = qgetenv("APPIMAGE");
    const QString fakeAppImagePath =
        tmpDir.filePath("My Apps/Tsuki-x86_64.AppImage");
    QDir().mkpath(QFileInfo(fakeAppImagePath).absolutePath());
    {
      QFile f(fakeAppImagePath);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\n");
    }
    qputenv("HOME", fakeHome.toUtf8());
    qputenv("XDG_DATA_HOME", (fakeHome + "/.local/share").toUtf8());
    qputenv("APPIMAGE", fakeAppImagePath.toUtf8());
    auto restoreEnv = qScopeGuard([&]() {
      qputenv("HOME", oldHome);
      if (oldXdgData.isEmpty())
        qunsetenv("XDG_DATA_HOME");
      else
        qputenv("XDG_DATA_HOME", oldXdgData);
      if (oldAppImage.isEmpty())
        qunsetenv("APPIMAGE");
      else
        qputenv("APPIMAGE", oldAppImage);
    });

    const QString gid = gm.addNativeGame("Shortcut Test", "/bin/true");
    QVERIFY(!gid.isEmpty());
    QVERIFY(gm.createDesktopShortcut(gid, false));
    const QString desktopPath =
        fakeHome + "/.local/share/applications/tsuki-shortcut_test.desktop";
    QFile df(desktopPath);
    QVERIFY(df.open(QIODevice::ReadOnly));
    const QString desktopContent = QString::fromUtf8(df.readAll());
    QVERIFY2(desktopContent.contains(
                 QStringLiteral("Exec=\"") + fakeAppImagePath +
                 QStringLiteral("\" --launch \"") + gid + QStringLiteral("\"")),
             qPrintable(desktopContent));

    // 2. mscoree,mshtml= is NOT forced by default, opt-in when
    // disableMonoGecko=true
    const bool prevUmu = settings.umuDefault();
    auto restoreUmu = qScopeGuard([&]() { settings.setUmuDefault(prevUmu); });
    settings.setUmuDefault(false);

    GameRecord game;
    game.id = "g-mono";
    game.title = "Unity Game";
    game.executablePath = "/games/unity/game.exe";
    game.dxvkState = 0;
    game.vkd3dState = 0;

    RunnerRecord wineRunner;
    wineRunner.id = "r-wine";
    wineRunner.name = "System Wine";
    wineRunner.type = "wine";
    wineRunner.binaryPath = "/usr/bin/wine";

    PrefixRecord pfx;
    pfx.id = "p-mono";
    pfx.path = tmpDir.filePath("pfx-mono");
    pfx.arch = "win64";

    LaunchPlan defaultPlan = pipeline.buildLaunchPlan(game, wineRunner, pfx);
    QVERIFY(!defaultPlan.environment.value("WINEDLLOVERRIDES")
                 .contains("mscoree="));
    QVERIFY(
        !defaultPlan.environment.value("WINEDLLOVERRIDES").contains("mshtml="));

    game.disableMonoGecko = true;
    LaunchPlan disabledPlan = pipeline.buildLaunchPlan(game, wineRunner, pfx);
    QVERIFY(disabledPlan.environment.value("WINEDLLOVERRIDES")
                .contains("mscoree="));
    QVERIFY(
        disabledPlan.environment.value("WINEDLLOVERRIDES").contains("mshtml="));

    // Explicit user override of mscoree must not be clobbered
    game.dllOverrides["mscoree"] = "n";
    LaunchPlan explicitPlan = pipeline.buildLaunchPlan(game, wineRunner, pfx);
    QVERIFY(explicitPlan.environment.value("WINEDLLOVERRIDES")
                .contains("mscoree=n"));
    QVERIFY(!explicitPlan.environment.value("WINEDLLOVERRIDES")
                 .contains("mscoree=;"));
    QVERIFY(
        explicitPlan.environment.value("WINEDLLOVERRIDES").contains("mshtml="));
  }

  void testCpuV3RunnerCategoriesAndSha512Verification() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Expanded runner categories are recognized as Proton
    RunnerRecord sarek;
    sarek.type = QStringLiteral("proton-sarek");
    QVERIFY(sarek.isProton());
    RunnerRecord em;
    em.type = QStringLiteral("proton-em");
    QVERIFY(em.isProton());

    // CPU x86-64-v3 detection runs cleanly
    const bool v3 = RunnerManager::supportsX86_64V3();
    Q_UNUSED(v3);

    // SHA-512 checksum verification
    const QString payloadPath = tmpDir.filePath("runner.tar.xz");
    const QByteArray payload("tsuki-sha512-verification-payload-bytes");
    {
      QFile f(payloadPath);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(payload);
    }
    const QString expectedHex = QString::fromLatin1(
        QCryptographicHash::hash(payload, QCryptographicHash::Sha512).toHex());
    QVERIFY(DownloadManager::verifyFileSha512(payloadPath, expectedHex));
    QVERIFY(
        DownloadManager::verifyFileSha512(payloadPath, expectedHex.toUpper()));
    QVERIFY(!DownloadManager::verifyFileSha512(payloadPath,
                                               QString(128, QLatin1Char('0'))));
  }

  void testCollectionsExtendedFiltersAndHiddenGames() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("collections.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    QVERIFY(gm.createCollection("RPG"));
    QVERIFY(gm.createCollection("Co-op"));
    QVERIFY(gm.categories().contains("RPG"));
    QVERIFY(gm.categories().contains("Co-op"));

    const QString gLocal = gm.addGame("Local RPG", "/games/local.exe");
    const QString gNative = gm.addNativeGame("Native Shooter", "/bin/true");
    const QString gEpic =
        gm.registerEpicGame("EpicApp1", "ns", "cat", "Epic Adventure",
                            "/games/epic/game.exe", "/games/epic");
    QVERIFY(!gLocal.isEmpty() && !gNative.isEmpty() && !gEpic.isEmpty());

    QVERIFY(gm.addGameToCollection(gLocal, "RPG"));
    QVERIFY(gm.addGameToCollection(gEpic, "RPG"));
    QVERIFY(gm.addGameToCollection(gNative, "Co-op"));

    // Rename collection propagates to assigned games
    QVERIFY(gm.renameCollection("RPG", "Role Playing"));
    QVERIFY(gm.categories().contains("Role Playing"));
    QVERIFY(!gm.categories().contains("RPG"));
    QVERIFY(db.getGame(gLocal)->categories.contains("Role Playing"));

    // Model filters: -1 All, 4 Native, 5 Epic, 6 Local, categoryFilter
    gm.model()->setFilterType(-1);
    QCOMPARE(gm.model()->rowCount(), 3);

    gm.model()->setFilterType(4); // Native Linux
    QCOMPARE(gm.model()->rowCount(), 1);
    QCOMPARE(gm.model()->get(0).value("id").toString(), gNative);

    gm.model()->setFilterType(5); // Epic Games
    QCOMPARE(gm.model()->rowCount(), 1);
    QCOMPARE(gm.model()->get(0).value("id").toString(), gEpic);

    gm.model()->setFilterType(6); // Local Games
    QCOMPARE(gm.model()->rowCount(), 2);

    gm.model()->setFilterType(-1);
    gm.model()->setCategoryFilter("Role Playing");
    QCOMPARE(gm.model()->rowCount(), 2);
    gm.model()->setCategoryFilter(QString());

    // Hidden games excluded from default All (-1) and shown only in Hidden (7)
    gm.toggleHidden(gLocal);
    QVERIFY(db.getGame(gLocal)->isHidden);
    gm.model()->setFilterType(-1);
    QCOMPARE(gm.model()->rowCount(), 2);
    gm.model()->setFilterType(7);
    QCOMPARE(gm.model()->rowCount(), 1);
    QCOMPARE(gm.model()->get(0).value("id").toString(), gLocal);

    // Delete collection removes it from games cleanly
    QVERIFY(gm.deleteCollection("Role Playing"));
    QVERIFY(!db.getGame(gLocal)->categories.contains("Role Playing"));
  }

  void testSecretStoreFileFallbackRoundtrip() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QByteArray oldForce = qgetenv("TSUKI_FORCE_FILE_SECRETS");
    qputenv("TSUKI_FORCE_FILE_SECRETS", "1");
    auto restore = qScopeGuard([&]() {
      if (oldForce.isEmpty())
        qunsetenv("TSUKI_FORCE_FILE_SECRETS");
      else
        qputenv("TSUKI_FORCE_FILE_SECRETS", oldForce);
    });

    const QString fallbackPath = tmpDir.filePath("secret_token.json");
    const QString secret("{\"access_token\":\"secret-abc-123\"}");
    QVERIFY(SecretStore::saveSecret("test_key", secret, fallbackPath));
    QVERIFY(QFileInfo::exists(fallbackPath));
    const QFile::Permissions perms = QFileInfo(fallbackPath).permissions();
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
    QVERIFY(!perms.testFlag(QFileDevice::WriteOther));

    QCOMPARE(SecretStore::loadSecret("test_key", fallbackPath), secret);
    QVERIFY(SecretStore::deleteSecret("test_key", fallbackPath));
    QVERIFY(SecretStore::loadSecret("test_key", fallbackPath).isEmpty());
  }

  void testUmuLaunchModeModernGamingTogglesAndGpuSelection() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("umu_modern.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);

    const QString fakeUmu = tmpDir.filePath("umu-run");
    {
      QFile f(fakeUmu);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\nexit 0\n");
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                       QFileDevice::ExeOwner);
    }
    pipeline.setUmuBinaryOverrideForTesting(fakeUmu);

    GameRecord game;
    game.id = "g-umu";
    game.title = "Cyberpunk 2077";
    game.source = QStringLiteral("epic");
    game.epicAppName = QStringLiteral("Ginger");
    game.executablePath = "/games/cp2077/Cyberpunk2077.exe";
    game.workingDirectory = "/games/cp2077";
    game.umuState = 1;
    game.umuGameId = QStringLiteral("umu-1091500");
    game.disableProtonfixes = true;
    game.ntsyncState = 1;
    game.waylandDriverState = 1;
    game.hdrState = 1;
    game.nvapiState = 1;
    game.fsrState = 1;
    game.fsrStrength = 3;
    game.gamescopeState = 0;
    game.gpuSelection = QStringLiteral("nvidia");

    RunnerRecord proton;
    proton.id = "r-proton-ge";
    proton.name = "GE-Proton9-25";
    proton.type = "proton-ge";
    proton.path = "/opt/GE-Proton9-25";
    proton.binaryPath = "/opt/GE-Proton9-25/proton";

    PrefixRecord pfx;
    pfx.id = "pfx-cp";
    pfx.path = tmpDir.filePath("pfx-cp");
    pfx.arch = "win64";

    const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
    const QByteArray oldDisplay = qgetenv("DISPLAY");
    qputenv("WAYLAND_DISPLAY", "wayland-0");
    qputenv("DISPLAY", ":0");
    auto restoreDisp = qScopeGuard([&]() {
      if (oldWayland.isEmpty())
        qunsetenv("WAYLAND_DISPLAY");
      else
        qputenv("WAYLAND_DISPLAY", oldWayland);
      if (oldDisplay.isEmpty())
        qunsetenv("DISPLAY");
      else
        qputenv("DISPLAY", oldDisplay);
    });

    const LaunchPlan plan = pipeline.buildLaunchPlan(game, proton, pfx);
    QVERIFY(plan.usesUmu);
    QCOMPARE(plan.program, fakeUmu);
    QCOMPARE(plan.umuGameId, QStringLiteral("umu-1091500"));
    QCOMPARE(plan.environment.value("PROTONPATH"), proton.path);
    QCOMPARE(plan.environment.value("GAMEID"), QStringLiteral("umu-1091500"));
    QCOMPARE(plan.environment.value("STORE"), QStringLiteral("egs"));
    QCOMPARE(plan.environment.value("PROTON_VERB"),
             QStringLiteral("waitforexitandrun"));
    QCOMPARE(plan.environment.value("PROTONFIXES_DISABLE"),
             QStringLiteral("1"));
    QCOMPARE(plan.environment.value("PROTON_ENABLE_WAYLAND"),
             QStringLiteral("1"));
    QVERIFY(!plan.environment.contains("DISPLAY"));
    QCOMPARE(plan.environment.value("PROTON_ENABLE_HDR"), QStringLiteral("1"));
    QCOMPARE(plan.environment.value("DXVK_HDR"), QStringLiteral("1"));
    QCOMPARE(plan.environment.value("PROTON_ENABLE_NVAPI"),
             QStringLiteral("1"));
    QCOMPARE(plan.environment.value("DXVK_ENABLE_NVAPI"), QStringLiteral("1"));
    QCOMPARE(plan.environment.value("WINE_FULLSCREEN_FSR"),
             QStringLiteral("1"));
    QCOMPARE(plan.environment.value("WINE_FULLSCREEN_FSR_STRENGTH"),
             QStringLiteral("3"));
    QCOMPARE(plan.environment.value("__NV_PRIME_RENDER_OFFLOAD"),
             QStringLiteral("1"));
    QCOMPARE(plan.environment.value("__GLX_VENDOR_LIBRARY_NAME"),
             QStringLiteral("nvidia"));

    // Explicitly disabling UMU falls back cleanly to standalone Proton
    game.umuState = 0;
    const LaunchPlan standalone = pipeline.buildLaunchPlan(game, proton, pfx);
    QVERIFY(!standalone.usesUmu);
    QCOMPARE(standalone.program, proton.binaryPath);
    QVERIFY(standalone.arguments.contains("waitforexitandrun"));

    // DRI_PRIME integer selection must not fuzzy-match digits in PCI hex IDs
    // (e.g. 0x1414)
    game.gpuSelection = QStringLiteral("1");
    const LaunchPlan driPlan = pipeline.buildLaunchPlan(game, proton, pfx);
    QCOMPARE(driPlan.environment.value("DRI_PRIME"), QStringLiteral("1"));
    const auto matchedGpu1 = diagMgr.findGpu(QStringLiteral("1"));
    if (matchedGpu1.has_value()) {
      QCOMPARE(matchedGpu1->driPrimeIndex, 1);
    }

    game.gpuSelection = QStringLiteral("0");
    const LaunchPlan driPlan0 = pipeline.buildLaunchPlan(game, proton, pfx);
    QCOMPARE(driPlan0.environment.value("DRI_PRIME"), QStringLiteral("0"));
  }

  void testPrefixCacheCleanupAndGameRelocation() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("storage.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);

    // 1. Prefix cache cleanup deletes shader caches & Windows temp while
    // preserving saves
    const QString pfxId = prefixMgr.createPrefix(
        "CacheTest", tmpDir.filePath("prefixes"), "win64", "win10", "", false);
    QVERIFY(!pfxId.isEmpty());
    const auto pfx = prefixMgr.getPrefix(pfxId);
    QVERIFY(pfx.has_value());

    const QString dxvkCache = pfx->path + "/game.dxvk-cache";
    const QString winTemp = pfx->path + "/drive_c/windows/temp/junk.tmp";
    const QString userSave =
        pfx->path + "/drive_c/users/steamuser/Documents/save.dat";
    QDir().mkpath(QFileInfo(winTemp).absolutePath());
    QDir().mkpath(QFileInfo(userSave).absolutePath());
    for (const QString &p : {dxvkCache, winTemp, userSave}) {
      QFile f(p);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(QByteArray(4096, 'X'));
    }

    const qint64 freed = prefixMgr.cleanPrefixCaches(pfxId);
    QVERIFY(freed >= 8192);
    QVERIFY(!QFileInfo::exists(dxvkCache));
    QVERIFY(!QFileInfo::exists(winTemp));
    QVERIFY(QFileInfo::exists(userSave));

    // 2. Game folder relocation moves directory and updates DB paths
    const QString srcGameDir = tmpDir.filePath("driveA/MyCoolGame");
    const QString dstParentDir = tmpDir.filePath("driveB");
    QDir().mkpath(srcGameDir + "/bin");
    QDir().mkpath(dstParentDir);
    const QString srcExe = srcGameDir + "/bin/game.exe";
    {
      QFile f(srcExe);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("MZ_BINARY");
    }
    const QString gid = gm.addGame("MyCoolGame", srcExe, srcGameDir);
    QVERIFY(!gid.isEmpty());

    QSignalSpy relocSpy(&gm, &GameManager::gameRelocationFinished);
    gm.relocateGame(gid, dstParentDir);
    QVERIFY(relocSpy.wait(5000));
    QCOMPARE(relocSpy.at(0).at(1).toBool(), true);
    const QString expectedNewDir = dstParentDir + "/MyCoolGame";
    QVERIFY(QFileInfo::exists(expectedNewDir + "/bin/game.exe"));
    QVERIFY(!QFileInfo::exists(srcGameDir));
    const auto relocated = db.getGame(gid);
    QVERIFY(relocated.has_value());
    QCOMPARE(relocated->executablePath, expectedNewDir + "/bin/game.exe");
    QCOMPARE(relocated->workingDirectory, expectedNewDir);
  }

  void testEpicManifestDiffInstallTagsAndPrereqTracking() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("epic_diff.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);

    // Build two synthetic manifests via buildChunk + buildJsonManifest
    const QByteArray unchangedBytes("UNCHANGED_FILE_DATA_123456");
    const QByteArray oldBytes("OLD_VERSION_CONTENT");
    const QByteArray newBytes("NEW_VERSION_CONTENT_UPDATED");
    const QByteArray removedBytes("OBSOLETE_FILE_DATA");
    const QByteArray addedBytes("BRAND_NEW_DLC_FILE");

    const QByteArray cUnchanged = EpicManifestParser::buildChunk(
        "11111111111111111111111111111111", unchangedBytes);
    QVERIFY(!cUnchanged.isEmpty());

    QList<EpicFileManifest> v1Files;
    {
      EpicFileManifest f1;
      f1.filename = "core.pak";
      f1.shaHash =
          QCryptographicHash::hash(unchangedBytes, QCryptographicHash::Sha1);
      f1.fileSize = unchangedBytes.size();
      v1Files.append(f1);

      EpicFileManifest f2;
      f2.filename = "game.exe";
      f2.shaHash = QCryptographicHash::hash(oldBytes, QCryptographicHash::Sha1);
      f2.fileSize = oldBytes.size();
      v1Files.append(f2);

      EpicFileManifest f3;
      f3.filename = "obsolete.dll";
      f3.shaHash =
          QCryptographicHash::hash(removedBytes, QCryptographicHash::Sha1);
      f3.fileSize = removedBytes.size();
      v1Files.append(f3);

      EpicFileManifest f4;
      f4.filename = "hd_textures.pak";
      f4.shaHash =
          QCryptographicHash::hash(addedBytes, QCryptographicHash::Sha1);
      f4.fileSize = addedBytes.size();
      f4.installTags = {QStringLiteral("HD_Textures")};
      v1Files.append(f4);
    }

    QList<EpicFileManifest> v2Files;
    {
      EpicFileManifest f1 = v1Files[0];
      v2Files.append(f1);

      EpicFileManifest f2;
      f2.filename = "game.exe";
      f2.shaHash = QCryptographicHash::hash(newBytes, QCryptographicHash::Sha1);
      f2.fileSize = newBytes.size();
      v2Files.append(f2);

      EpicFileManifest f5;
      f5.filename = "patch2.pak";
      f5.shaHash =
          QCryptographicHash::hash(addedBytes, QCryptographicHash::Sha1);
      f5.fileSize = addedBytes.size();
      v2Files.append(f5);
    }

    const QByteArray v1Json =
        EpicManifestParser::buildJsonManifest("AppDiff", "1.0", v1Files, {});
    const QByteArray v2Json =
        EpicManifestParser::buildJsonManifest("AppDiff", "2.0", v2Files, {});

    EpicManifest m1, m2;
    QString err;
    QVERIFY2(EpicManifestParser::parse(v1Json, m1, &err), qPrintable(err));
    QVERIFY2(EpicManifestParser::parse(v2Json, m2, &err), qPrintable(err));

    // Install tags inspection & filtering
    const auto tags = m1.computeInstallTags();
    QCOMPARE(tags.size(), 1);
    QCOMPARE(tags.first().tag, QStringLiteral("HD_Textures"));
    QVERIFY(EpicManifest::fileMatchesTags(m1.files[0],
                                          {QStringLiteral("OtherTag")}));
    QVERIFY(!EpicManifest::fileMatchesTags(m1.files[3],
                                           {QStringLiteral("OtherTag")}));
    QVERIFY(EpicManifest::fileMatchesTags(m1.files[3],
                                          {QStringLiteral("HD_Textures")}));

    // Manifest diffing: 1 unchanged (core.pak), 2 modified/added (game.exe +
    // patch2.pak), 2 removed
    const EpicManifestDiff diff = EpicManifestParser::diffManifests(m1, m2);
    QCOMPARE(diff.unchangedFiles.size(), 1);
    QCOMPARE(diff.modifiedOrNewFiles.size(), 2);
    QCOMPARE(diff.removedFiles.size(), 2);
    QVERIFY(diff.removedFiles.contains("obsolete.dll"));

    // Prerequisite tracking per prefix
    const QString pfxId = prefixMgr.createPrefix(
        "PrereqPfx", tmpDir.filePath("prefixes"), "win64", "win10", "", false);
    QVERIFY(!prefixMgr.arePrereqsInstalled(pfxId, {"vcredist-2022"}));
    QVERIFY(
        prefixMgr.markPrereqsInstalled(pfxId, {"vcredist-2022", "directx"}));
    QVERIFY(prefixMgr.arePrereqsInstalled(pfxId, {"vcredist-2022"}));
  }

  void testEpicCloudSavePathResolutionConflictsAndSnapshots() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("cloud.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    SteamGridDbService sgdb(&settings, &dl);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    EpicCloudSaveService cloudSvc(&db, &settings, &prefixMgr, &epicSvc);

    // 1. Placeholder path expansion inside Wine/Proton prefix
    const QString pfxPath = tmpDir.filePath("pfx");
    QDir().mkpath(pfxPath + "/pfx/drive_c/users/steamuser/AppData/Local");
    const QString installDir = tmpDir.filePath("install");

    const QString resolvedLocal = EpicCloudSaveService::resolveSaveFolderPath(
        "{LocalAppData}/MyGame/{EpicID}/Saves", pfxPath, installDir, "acc123");
    QVERIFY2(
        resolvedLocal.endsWith(
            "/pfx/drive_c/users/steamuser/AppData/Local/MyGame/acc123/Saves"),
        qPrintable(resolvedLocal));

    const QString resolvedInstall = EpicCloudSaveService::resolveSaveFolderPath(
        "{InstallDir}/Saved", pfxPath, installDir, "acc123");
    QCOMPARE(resolvedInstall, installDir + "/Saved");

    // 2. All 4 SyncDecision outcomes
    EpicCloudSaveService::LocalFileEntry lf;
    lf.relativePath = "slot1.sav";
    lf.sha1 = QCryptographicHash::hash("v1", QCryptographicHash::Sha1);
    lf.size = 2;
    lf.mtimeEpoch = 1000;
    const QList<EpicCloudSaveService::LocalFileEntry> localList = {lf};

    DatabaseManager::CloudSaveState prev;
    prev.gameId = "g-cloud";
    prev.lastSyncEpoch = 1000;
    prev.lastManifestHash = "hash-1";
    QVariantMap tracked;
    tracked["slot1.sav"] =
        QVariantMap{{"sha1", QString::fromLatin1(lf.sha1.toHex())},
                    {"mtime", 1000},
                    {"size", 2}};
    prev.trackedFiles = tracked;

    // Neither side changed -> UpToDate
    QCOMPARE(EpicCloudSaveService::evaluateSyncState(localList, 1000, true,
                                                     1000, "hash-1", prev),
             EpicCloudSaveService::SyncDecision::UpToDate);
    // Only remote changed -> DownloadRecommended
    QCOMPARE(EpicCloudSaveService::evaluateSyncState(localList, 1000, true,
                                                     2000, "hash-2", prev),
             EpicCloudSaveService::SyncDecision::DownloadRecommended);
    // Only local changed -> UploadRecommended
    auto lfChanged = lf;
    lfChanged.sha1 = QCryptographicHash::hash("v2", QCryptographicHash::Sha1);
    QCOMPARE(EpicCloudSaveService::evaluateSyncState({lfChanged}, 2000, true,
                                                     1000, "hash-1", prev),
             EpicCloudSaveService::SyncDecision::UploadRecommended);
    // Both sides changed -> Conflict
    QCOMPARE(EpicCloudSaveService::evaluateSyncState({lfChanged}, 2000, true,
                                                     2500, "hash-2", prev),
             EpicCloudSaveService::SyncDecision::Conflict);

    // 3. Safety snapshot creation, pruning & restoration
    const QString saveDir = tmpDir.filePath("saves");
    const QString backupsBase = tmpDir.filePath("backups");
    QDir().mkpath(saveDir);
    {
      QFile f(saveDir + "/hero.sav");
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("HERO_LEVEL_99");
    }
    const QString snap1 = EpicCloudSaveService::createLocalSafetySnapshot(
        "g-cloud", saveDir, backupsBase, 2);
    QVERIFY(!snap1.isEmpty());
    QVERIFY(QFileInfo::exists(snap1));

    // Register game to test restoreLocalSnapshot
    GameRecord g;
    g.id = "g-cloud";
    g.title = "Cloud Test Game";
    g.source = "epic";
    g.epicAppName = "CloudApp";
    g.executablePath = installDir + "/game.exe";
    g.epicCloudSaveFolder = saveDir;
    QVERIFY(db.saveGame(g));

    QVERIFY(QFile::remove(saveDir + "/hero.sav"));
    QVERIFY(!QFileInfo::exists(saveDir + "/hero.sav"));
    QVERIFY(cloudSvc.restoreLocalSnapshot("g-cloud", snap1));
    QVERIFY(QFileInfo::exists(saveDir + "/hero.sav"));
  }

  void testDownloadQueueSchedulingThrottlingAndGameplayAutoPause() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    AppSettings settings;
    const int prevMaxGames = settings.maxConcurrentGameDownloads();
    const int prevLimit = settings.downloadSpeedLimitKBps();
    const bool prevAutoPause = settings.pauseDownloadsOnGameLaunch();
    auto restore = qScopeGuard([&]() {
      settings.setMaxConcurrentGameDownloads(prevMaxGames);
      settings.setDownloadSpeedLimitKBps(prevLimit);
      settings.setPauseDownloadsOnGameLaunch(prevAutoPause);
    });

    settings.setMaxConcurrentGameDownloads(1);
    settings.setPauseDownloadsOnGameLaunch(true);
    settings.setDownloadSpeedLimitKBps(100); // 100 KB/s

    DownloadManager dl;
    dl.setAppSettings(&settings);

    int started1 = 0, paused1 = 0, resumed1 = 0;
    int started2 = 0, paused2 = 0, resumed2 = 0;

    DownloadManager::ExternalAdapter a1;
    a1.startFn = [&]() { ++started1; };
    a1.pauseFn = [&]() { ++paused1; };
    a1.resumeFn = [&]() { ++resumed1; };
    a1.cancelFn = [](bool) {};

    DownloadManager::ExternalAdapter a2;
    a2.startFn = [&]() { ++started2; };
    a2.pauseFn = [&]() { ++paused2; };
    a2.resumeFn = [&]() { ++resumed2; };
    a2.cancelFn = [](bool) {};

    QCOMPARE(dl.registerExternalTask("epic:g1", "Game One", "epic_game", "g1",
                                     "", true, a1, true),
             true);
    // Task 2 exceeds maxConcurrentGameDownloads=1 so it is registered as queued
    // (returns false = not started immediately)
    QCOMPARE(dl.registerExternalTask("epic:g2", "Game Two", "epic_game", "g2",
                                     "", true, a2, true),
             false);

    // Sequential game downloads: Game One started immediately, Game Two is
    // queued
    QCOMPARE(started1, 1);
    QCOMPARE(started2, 0);
    QCOMPARE(dl.activeDownloadCount(), 1);
    QCOMPARE(dl.queuedDownloadCount(), 1);
    QCOMPARE(dl.totalPendingCount(), 2);

    // Gameplay auto-pause pauses Game One and resumes it on exit
    dl.pauseForGameplay();
    QVERIFY(dl.isPausedForGameplay());
    QCOMPARE(paused1, 1);
    dl.resumeAfterGameplay();
    QVERIFY(!dl.isPausedForGameplay());
    QCOMPARE(resumed1, 1);

    // Prioritize Game Two swaps queue order and starts Game Two
    dl.prioritizeDownload("epic:g2");
    QCOMPARE(started2, 1);

    // Finishing Game Two appends to completedDownloads history
    dl.finishExternalTask("epic:g2", true, "Installed", "gid-2", "/games/g2");
    QCOMPARE(dl.completedDownloads().size(), 1);
    dl.clearCompletedHistory();
    QCOMPARE(dl.completedDownloads().size(), 0);

    // Bandwidth limiter calculations
    QVERIFY(dl.recommendedReadBufferSize(1) >= 8192);
    QVERIFY(dl.tryConsumeBandwidthBytes(1024));
    // Requesting far more than burst returns > 0 ms wait
    QVERIFY(!dl.tryConsumeBandwidthBytes(10 * 1024 * 1024));
    QVERIFY(dl.msUntilBandwidthAvailable(10 * 1024 * 1024) > 0);
  }

  void testNewQmlViewsAndDialogsLoadCleanly() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("qml_new.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    DownloadManager dl;
    dl.setAppSettings(&settings);
    dl.setDatabaseManager(&db);
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    EpicCloudSaveService cloudSvc(&db, &settings, &prefixMgr, &epicSvc);
    UmuIdResolver umuResolver(&db);
    UiController ui(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                    &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc,
                    &cloudSvc, &umuResolver);

    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appSettings", &settings);
    engine.rootContext()->setContextProperty("uiController", &ui);

    QStringList qmlErrors;
    QObject::connect(&engine, &QQmlEngine::warnings,
                     [&](const QList<QQmlError> &warnings) {
                       for (const auto &w : warnings) {
                         qmlErrors << w.toString();
                       }
                     });

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    // Load DownloadsView.qml
    {
      QQmlComponent comp(&engine, resolveQmlUrl(QStringLiteral(
                                      "src/qml/pages/DownloadsView.qml")));
      QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
      std::unique_ptr<QObject> obj(comp.create());
      QVERIFY(obj != nullptr);
      auto *item = qobject_cast<QQuickItem *>(obj.get());
      QVERIFY(item != nullptr);
      item->setParentItem(win.contentItem());
      item->setSize(QSizeF(1000, 720));
      QCoreApplication::processEvents();
    }

    // Load CloudSaveConflictDialog.qml & invoke openConflict
    {
      QQmlComponent comp(
          &engine, resolveQmlUrl(QStringLiteral(
                       "src/qml/components/CloudSaveConflictDialog.qml")));
      QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
      std::unique_ptr<QObject> obj(comp.create());
      QVERIFY(obj != nullptr);
      obj->setProperty("parent", QVariant::fromValue(win.contentItem()));
      QVariantMap details;
      details["gameTitle"] = "Conflict Game";
      details["localFileCount"] = 3;
      details["localLatestEpoch"] = 1700000000;
      details["remoteLatestEpoch"] = 1700003600;
      QVERIFY(QMetaObject::invokeMethod(obj.get(), "openConflict",
                                        Q_ARG(QVariant, QVariant("g-conflict")),
                                        Q_ARG(QVariant, QVariant(details))));
      QCoreApplication::processEvents();
      QCOMPARE(obj->property("visible").toBool(), true);
      QVERIFY(QMetaObject::invokeMethod(obj.get(), "resolve",
                                        Q_ARG(QVariant, QVariant("cancel"))));
      QTRY_COMPARE(obj->property("visible").toBool(), false);
    }

    // Load RunnersView, PrefixesView, EpicDownloadDialog, SettingsPage,
    // EpicLibraryView, GameDetailPage, TopBar, MediaGrid
    for (const QString &rel :
         {QStringLiteral("src/qml/pages/RunnersView.qml"),
          QStringLiteral("src/qml/pages/PrefixesView.qml"),
          QStringLiteral("src/qml/pages/SettingsPage.qml"),
          QStringLiteral("src/qml/pages/EpicLibraryView.qml"),
          QStringLiteral("src/qml/pages/GameDetailPage.qml"),
          QStringLiteral("src/qml/home/TopBar.qml"),
          QStringLiteral("src/qml/home/MediaGrid.qml"),
          QStringLiteral("src/qml/components/EpicDownloadDialog.qml")}) {
      QQmlComponent comp(&engine, resolveQmlUrl(rel));
      QVERIFY2(comp.isReady(),
               qPrintable(rel + QStringLiteral(": ") + comp.errorString()));
      std::unique_ptr<QObject> obj(comp.create());
      QVERIFY2(obj != nullptr, qPrintable(rel));
      QCoreApplication::processEvents();
    }

    QVERIFY2(qmlErrors.isEmpty(),
             qPrintable(qmlErrors.join(QLatin1Char('\n'))));
  }

  void testPostFeedbackFixesAndRefinements() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath("feedback_fixes.db"));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    DownloadManager dl;
    dl.setAppSettings(&settings);
    dl.setDatabaseManager(&db);
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    LaunchPipeline pipeline(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &pipeline);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    epicSvc.setDownloadManager(&dl);
    epicSvc.setGameManager(&gm);

    // 1. Hardcoded non-game Epic blocklist (Discord, Spotify, Unreal Engine,
    // etc.) + Epic hide/unhide
    QVERIFY(EpicService::isBlockedNonGameEpicApp("Discord", "discord", "ns"));
    QVERIFY(EpicService::isBlockedNonGameEpicApp("Discord Canary",
                                                 "discord-canary", "ns"));
    QVERIFY(
        EpicService::isBlockedNonGameEpicApp("Spotify", "spotify-app", "ns"));
    QVERIFY(
        EpicService::isBlockedNonGameEpicApp("Unreal Engine", "UE_5.4", "ue"));
    QVERIFY(!EpicService::isBlockedNonGameEpicApp("Red Dead Redemption 2",
                                                  "heather", "ns"));
    QVERIFY(!EpicService::isBlockedNonGameEpicApp("Hades", "hades-app", "ns"));

    EpicLibraryItem discordItem;
    discordItem.appName = "discord-app";
    discordItem.namespaceId = "ns-discord";
    discordItem.catalogItemId = "cat-discord";
    discordItem.title = "Discord";

    EpicLibraryItem hadesItem;
    hadesItem.appName = "hades-app";
    hadesItem.namespaceId = "ns-hades";
    hadesItem.catalogItemId = "cat-hades";
    hadesItem.title = "Hades";

    EpicLibraryItem alanItem;
    alanItem.appName = "alan-app";
    alanItem.namespaceId = "ns-alan";
    alanItem.catalogItemId = "cat-alan";
    alanItem.title = "Alan Wake 2";

    QVERIFY(db.saveEpicLibraryItems({discordItem, hadesItem, alanItem}));
    auto *epicModel = epicSvc.libraryModel();
    epicModel->reload();
    // Discord must NEVER appear even though it was inserted into epic_library!
    QCOMPARE(epicModel->rowCount(), 2);
    QCOMPARE(epicModel->hiddenCount(), 0);
    // showHidden=true includes hidden games alongside visible games (Discord
    // still never appears)
    epicModel->setShowHidden(true);
    QCOMPARE(epicModel->rowCount(), 2);
    epicModel->setShowHidden(false);

    // User hiding an Epic game removes it from default view and includes it
    // alongside normal games when showHidden=true
    epicSvc.toggleHideEpicGame("hades-app");
    QCOMPARE(epicModel->rowCount(), 1);
    QCOMPARE(epicModel->hiddenCount(), 1);
    epicModel->setShowHidden(true);
    QCOMPARE(epicModel->rowCount(), 2);
    bool foundHiddenHades = false;
    bool foundVisibleAlan = false;
    for (int i = 0; i < epicModel->rowCount(); ++i) {
      const QVariantMap row = epicModel->get(i);
      if (row.value("appName").toString() == QStringLiteral("hades-app") &&
          row.value("isHidden").toBool()) {
        foundHiddenHades = true;
      }
      if (row.value("appName").toString() == QStringLiteral("alan-app") &&
          !row.value("isHidden").toBool()) {
        foundVisibleAlan = true;
      }
    }
    QVERIFY(foundHiddenHades && foundVisibleAlan);
    epicSvc.toggleHideEpicGame("hades-app");
    QCOMPARE(epicModel->hiddenCount(), 0);
    epicModel->setShowHidden(false);
    QCOMPARE(epicModel->rowCount(), 2);

    // 2. Persistent Epic download restoration across app restarts + Runners tab
    // isolation
    const QString partialInstallDir = tmpDir.filePath("EpicGames/Hades");
    QDir().mkpath(partialInstallDir);
    QueuedDownloadRecord qRec;
    qRec.id = "epic-dl-hades-app";
    qRec.kind = "epic_install";
    qRec.appName = "hades-app";
    qRec.title = "Hades";
    qRec.status = "paused";
    qRec.sortOrder = 0;
    QJsonObject payload;
    payload["appName"] = "hades-app";
    payload["namespaceId"] = "ns-hades";
    payload["catalogItemId"] = "cat-hades";
    payload["title"] = "Hades";
    payload["installDir"] = partialInstallDir;
    payload["prefixMode"] = "default-prefix";
    payload["prefixArch"] = "win64";
    payload["progress"] = 42.5;
    payload["downloadedBytes"] = 425000000;
    payload["totalDownloadBytes"] = 1000000000;
    qRec.payloadJson = QString::fromUtf8(
        QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QVERIFY(db.saveQueuedDownload(qRec));

    epicSvc.restorePendingDownloads();
    // Restored download must appear in DownloadManager in Paused state with
    // preserved progress
    QCOMPARE(dl.rowCount(), 1);
    const QVariantMap restoredDl = dl.activeDownloads().first().toMap();
    QCOMPARE(restoredDl.value("id").toString(),
             QStringLiteral("epic-dl-hades-app"));
    QCOMPARE(restoredDl.value("isPaused").toBool(), true);
    QCOMPARE(restoredDl.value("progress").toDouble(), 42.5);
    // EpicService must also know it's an active paused download (so no
    // EpicDownloadDialog re-prompt!)
    const QVariantMap epicDlState = epicSvc.getDownloadState("hades-app");
    QCOMPARE(epicDlState.value("isDownloading").toBool(), true);
    QCOMPARE(epicDlState.value("isPaused").toBool(), true);
    // Runners tab must NOT show game downloads!
    QCOMPARE(dl.runnerDownloadCount(), 0);
    QVERIFY(dl.runnerDownloads().isEmpty());

    // 3. Multi-select Library filters (Linux Only, Windows Only, Epic Only,
    // Favourite, Local)
    auto addSampleGame = [&](const QString &id, const QString &title,
                             bool isNative, const QString &source, bool fav) {
      GameRecord g;
      g.id = id;
      g.title = title;
      g.platform =
          isNative ? QStringLiteral("linux") : QStringLiteral("windows");
      g.source = source;
      if (source == QLatin1String("epic")) {
        g.epicAppName = id + QStringLiteral("-app");
      }
      g.isFavorite = fav;
      g.executablePath = tmpDir.filePath(id + (isNative ? ".sh" : ".exe"));
      QVERIFY(db.saveGame(g));
    };
    addSampleGame("g-lin", "Linux Game", true, "local", false);
    addSampleGame("g-win-loc-fav", "Win Local Fav", false, "local", true);
    addSampleGame("g-win-epic", "Win Epic", false, "epic", false);
    addSampleGame("g-win-epic-fav", "Win Epic Fav", false, "epic", true);

    GameListModel listModel(&db, &runnerMgr, &pipeline);
    QCOMPARE(listModel.rowCount(), 4);
    listModel.toggleFilter("windows");
    QCOMPARE(listModel.rowCount(), 3);
    listModel.toggleFilter("epic");
    QCOMPARE(listModel.rowCount(), 2);
    listModel.toggleFilter("favourite");
    QCOMPARE(listModel.rowCount(), 1);
    QCOMPARE(listModel.get(0).value("id").toString(),
             QStringLiteral("g-win-epic-fav"));
    listModel.clearFilters();
    QCOMPARE(listModel.rowCount(), 4);
    // OR within platform group (linux + windows)
    listModel.toggleFilter("linux");
    QCOMPARE(listModel.rowCount(), 1);
    listModel.toggleFilter("windows");
    QCOMPARE(listModel.rowCount(), 4);
    listModel.clearFilters();

    // 4. UMU launch plan sets STEAM_COMPAT_INSTALL_PATH and skips blocking
    // steamrt update when runtime exists
    const QString fakeProtonDir = tmpDir.filePath("GE-Proton10-Test");
    QDir().mkpath(fakeProtonDir);
    const QString fakeProtonBin = fakeProtonDir + "/proton";
    {
      QFile f(fakeProtonBin);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\nexit 0\n");
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                       QFileDevice::ExeOwner);
    }
    RunnerRecord testRunner;
    testRunner.id = "ge-test";
    testRunner.name = "GE-Proton10-Test";
    testRunner.type = "proton-ge";
    testRunner.path = fakeProtonDir;
    testRunner.binaryPath = fakeProtonBin;
    QVERIFY(db.saveRunner(testRunner));

    PrefixRecord testPrefix;
    testPrefix.id = "default-prefix";
    testPrefix.name = "Default";
    testPrefix.path = tmpDir.filePath("prefixes/default");
    QDir().mkpath(testPrefix.path);
    QVERIFY(db.savePrefix(testPrefix));

    const QString fakeGameDir = tmpDir.filePath("Games/RDR");
    QDir().mkpath(fakeGameDir);
    const QString fakeGameExe = fakeGameDir + "/RDR.exe";
    {
      QFile f(fakeGameExe);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("MZ");
    }
    GameRecord umuGame;
    umuGame.id = "g-umu-rdr";
    umuGame.title = "Red Dead Redemption";
    umuGame.executablePath = fakeGameExe;
    umuGame.workingDirectory = fakeGameDir;
    umuGame.runnerId = "ge-test";
    umuGame.prefixId = "default-prefix";
    umuGame.umuState = 1;
    QVERIFY(db.saveGame(umuGame));

    const QString fakeUmuBin = tmpDir.filePath("umu-run");
    {
      QFile f(fakeUmuBin);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\nexit 0\n");
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                       QFileDevice::ExeOwner);
    }
    pipeline.setUmuBinaryOverrideForTesting(fakeUmuBin);

    const LaunchPlan plan =
        pipeline.buildLaunchPlan(umuGame, testRunner, testPrefix);
    QCOMPARE(
        plan.environment.value(QStringLiteral("STEAM_COMPAT_INSTALL_PATH")),
        fakeGameDir);
    QVERIFY(plan.usesUmu);
    QCOMPARE(plan.environment.value(QStringLiteral("PROTONPATH")),
             fakeProtonDir);
    if (!RunnerManager::resolveSteamLinuxRuntimePath().isEmpty()) {
      QCOMPARE(plan.environment.value(QStringLiteral("UMU_RUNTIME_UPDATE")),
               QStringLiteral("0"));
    }
    pipeline.setUmuBinaryOverrideForTesting(QString());

    // 5. Verify EpicLibraryView Sign Out button fits inside Account pill &
    // GameDetailPage has Epic & Online tab
    UiController ui(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                    &ctrlMgr, &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("appSettings", &settings);
    engine.rootContext()->setContextProperty("uiController", &ui);

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    {
      QQmlComponent detailComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/GameDetailPage.qml")));
      QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
      std::unique_ptr<QObject> dObj(detailComp.create());
      QVERIFY(dObj != nullptr);
      dObj->setProperty("gameId", QStringLiteral("g-win-epic"));
      QVERIFY(QMetaObject::invokeMethod(dObj.get(), "reloadGame"));
      QCoreApplication::processEvents();
      const QVariantList tabs = dObj->property("tabList").toList();
      bool foundEpicOnline = false;
      for (const QVariant &t : tabs) {
        const QVariantMap tm = t.toMap();
        if (tm.value("stackIndex").toInt() == 5 &&
            tm.value("label").toString() == QStringLiteral("Epic & Online")) {
          foundEpicOnline = true;
        }
      }
      QVERIFY2(
          foundEpicOnline,
          "GameDetailPage missing dedicated Epic & Online tab (stackIndex 5)");
    }
  }

  void testNineIssuesFixesAndRefinements() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QByteArray oldHome = qgetenv("HOME");
    const QByteArray oldXdgData = qgetenv("XDG_DATA_HOME");
    const QByteArray oldXdgCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray oldXdgConfig = qgetenv("XDG_CONFIG_HOME");
    const bool hadXdgData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    const bool hadXdgCache = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
    const bool hadXdgConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");

    const QString origGenericConfig =
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString fakeHome = tmpDir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(fakeHome));
    qputenv("HOME", fakeHome.toUtf8());
    qputenv("XDG_DATA_HOME",
            (fakeHome + QStringLiteral("/.local/share")).toUtf8());
    qputenv("XDG_CACHE_HOME", (fakeHome + QStringLiteral("/.cache")).toUtf8());
    qputenv("XDG_CONFIG_HOME",
            (fakeHome + QStringLiteral("/.config")).toUtf8());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       fakeHome + QStringLiteral("/.config"));
    auto restoreEnv = qScopeGuard([&]() {
      QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                         origGenericConfig);
      qputenv("HOME", oldHome);
      if (hadXdgData)
        qputenv("XDG_DATA_HOME", oldXdgData);
      else
        qunsetenv("XDG_DATA_HOME");
      if (hadXdgCache)
        qputenv("XDG_CACHE_HOME", oldXdgCache);
      else
        qunsetenv("XDG_CACHE_HOME");
      if (hadXdgConfig)
        qputenv("XDG_CONFIG_HOME", oldXdgConfig);
      else
        qunsetenv("XDG_CONFIG_HOME");
    });

    DatabaseManager db(tmpDir.filePath(QStringLiteral("issues.db")));
    QVERIFY(db.initialize());
    AppSettings settings;
    settings.setDatabaseManager(&db);
    // Defaults: allowDeleteSteamRunners OFF, autoFetchEpicArtwork ON
    QCOMPARE(settings.allowDeleteSteamRunners(), false);
    QCOMPARE(settings.autoFetchEpicArtwork(), true);

    DownloadManager dl;
    dl.setAppSettings(&settings);
    dl.setDatabaseManager(&db);

    // 1. Runner deletion: non-Steam Heroic tool is deletable; Steam &
    // compatibilitytools.d gated by setting
    const QString heroicWineDir =
        fakeHome + QStringLiteral("/.config/heroic/tools/wine/HeroicWine-9.0");
    const QString compatToolDir =
        fakeHome +
        QStringLiteral(
            "/.local/share/Steam/compatibilitytools.d/GE-Proton9-99");
    const QString steamProtonDir =
        fakeHome +
        QStringLiteral(
            "/.local/share/Steam/steamapps/common/Proton - Experimental");
    for (const QString &d : {heroicWineDir, compatToolDir, steamProtonDir}) {
      QVERIFY(QDir().mkpath(d));
    }
    {
      QFile f1(heroicWineDir + QStringLiteral("/bin/wine"));
      QVERIFY(QDir().mkpath(QFileInfo(f1.fileName()).absolutePath()));
      QVERIFY(f1.open(QIODevice::WriteOnly));
      f1.close();
      QFile f2(compatToolDir + QStringLiteral("/proton"));
      QVERIFY(f2.open(QIODevice::WriteOnly));
      f2.close();
      QFile f3(steamProtonDir + QStringLiteral("/proton"));
      QVERIFY(f3.open(QIODevice::WriteOnly));
      f3.close();
    }

    RunnerManager rm(&db, &settings, &dl);
    const QList<RunnerRecord> detected = rm.installedRunners();
    QString heroicId, compatId, steamId;
    for (const RunnerRecord &r : detected) {
      if (r.path == heroicWineDir)
        heroicId = r.id;
      else if (r.path == compatToolDir)
        compatId = r.id;
      else if (r.path == steamProtonDir)
        steamId = r.id;
    }
    QVERIFY(!heroicId.isEmpty());
    QVERIFY(!compatId.isEmpty());
    QVERIFY(!steamId.isEmpty());
    QCOMPARE(rm.canDeleteRunner(heroicId), true);
    QCOMPARE(rm.canDeleteRunner(compatId), false);
    QCOMPARE(rm.canDeleteRunner(steamId), false);

    // Heroic runner deletes cleanly from DB & disk
    QVERIFY(rm.uninstallRunner(heroicId));
    QVERIFY(!QDir(heroicWineDir).exists());
    // Steam & compatibilitytools.d runners blocked when allowDeleteSteamRunners
    // is OFF
    QVERIFY(!rm.uninstallRunner(compatId));
    QVERIFY(!rm.uninstallRunner(steamId));
    QVERIFY(QDir(compatToolDir).exists());
    QVERIFY(QDir(steamProtonDir).exists());
    // Enable allowDeleteSteamRunners -> both become deletable
    settings.setAllowDeleteSteamRunners(true);
    QCOMPARE(rm.canDeleteRunner(compatId), true);
    QCOMPARE(rm.canDeleteRunner(steamId), true);
    QVERIFY(rm.uninstallRunner(compatId));
    QVERIFY(rm.uninstallRunner(steamId));
    QVERIFY(!QDir(compatToolDir).exists());
    QVERIFY(!QDir(steamProtonDir).exists());

    // 2. Storage cleaning: cache, inactive logs, old artwork, and Epic
    // thumbnail cache
    PrefixManager prefixMgr(&db, &settings, &rm);
    WinetricksManager wtMgr(&db, &settings, &rm, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &rm, &prefixMgr);
    LaunchPipeline pipeline(&db, &settings, &rm, &prefixMgr, &ctrlMgr,
                            &diagMgr);
    SteamGridDbService sgdb(&settings, &dl);
    GameManager gm(&db, &settings, &rm, &prefixMgr, &sgdb, &pipeline);
    EpicService epicSvc(&db, &settings, &rm, &prefixMgr, &sgdb);
    epicSvc.setGameManager(&gm);
    UiController ui(&db, &settings, &dl, &rm, &prefixMgr, &wtMgr, &ctrlMgr,
                    &sgdb, &pipeline, &diagMgr, &gm, &epicSvc);

    // Populate active game + active artwork + superseded old artwork + orphan
    // folder + cache + logs + epic cache
    const QString activeArtDir =
        AppSettings::artworkDir() + QStringLiteral("/active-g1");
    const QString orphanArtDir =
        AppSettings::artworkDir() + QStringLiteral("/deleted-old-game");
    const QString epicThumbDir =
        AppSettings::artworkDir() + QStringLiteral("/epic_HadesApp");
    QVERIFY(QDir().mkpath(activeArtDir));
    QVERIFY(QDir().mkpath(orphanArtDir));
    QVERIFY(QDir().mkpath(epicThumbDir));
    auto writeDummyFile = [](const QString &p, const QByteArray &data) {
      QDir().mkpath(QFileInfo(p).absolutePath());
      QFile f(p);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(data);
      f.close();
    };
    const QString activeCover = activeArtDir + QStringLiteral("/cover.jpg");
    const QString supersededArt = activeArtDir + QStringLiteral("/poster.svg");
    const QString orphanArt = orphanArtDir + QStringLiteral("/cover.jpg");
    const QString epicThumb = epicThumbDir + QStringLiteral("/cover.jpg");
    const QString cacheFile =
        AppSettings::cacheDir() + QStringLiteral("/old_runner.tar.gz");
    const QString logFile =
        AppSettings::logsDir() + QStringLiteral("/old-game.log");
    writeDummyFile(activeCover, QByteArray(1024, 'A'));
    writeDummyFile(supersededArt, QByteArray(512, 'B'));
    writeDummyFile(orphanArt, QByteArray(2048, 'C'));
    writeDummyFile(epicThumb, QByteArray(1536, 'D'));
    writeDummyFile(cacheFile, QByteArray(4096, 'E'));
    writeDummyFile(logFile, QByteArray(768, 'F'));

    GameRecord activeGame;
    activeGame.id = QStringLiteral("active-g1");
    activeGame.title = QStringLiteral("Active Non-Epic Game");
    activeGame.platform = QStringLiteral("windows");
    activeGame.source = QStringLiteral("local");
    activeGame.executablePath = tmpDir.filePath(QStringLiteral("active.exe"));
    activeGame.coverPath = activeCover;
    activeGame.enableEacRuntime = true;
    activeGame.enableBattlEyeRuntime = true;
    QVERIFY(db.saveGame(activeGame));

    EpicLibraryItem epicItem;
    epicItem.appName = QStringLiteral("HadesApp");
    epicItem.namespaceId = QStringLiteral("ns-hades");
    epicItem.catalogItemId = QStringLiteral("cat-hades");
    epicItem.title = QStringLiteral("Hades");
    epicItem.coverPath = epicThumb;
    QVERIFY(db.saveEpicLibraryItem(epicItem));

    const QVariantMap statsBefore = ui.getStorageCleaningStats();
    QVERIFY2(
        statsBefore.value(QStringLiteral("cacheBytes")).toLongLong() >= 4096,
        qPrintable(
            QStringLiteral(
                "cacheDir=%1 exists=%2 size=%3 runnerDl=%4 entries=%5 stats=%6")
                .arg(AppSettings::cacheDir())
                .arg(QFileInfo::exists(cacheFile))
                .arg(QFileInfo(cacheFile).size())
                .arg(dl.runnerDownloadCount())
                .arg(QDir(AppSettings::cacheDir())
                         .entryList(QDir::AllEntries | QDir::NoDotAndDotDot)
                         .join(","))
                .arg(QString::fromUtf8(QJsonDocument::fromVariant(statsBefore)
                                           .toJson(QJsonDocument::Compact)))));
    QVERIFY(statsBefore.value(QStringLiteral("logsBytes")).toLongLong() >= 768);
    QVERIFY(statsBefore.value(QStringLiteral("oldArtworkBytes")).toLongLong() >=
            (512 + 2048));
    QVERIFY(
        statsBefore.value(QStringLiteral("epicArtworkBytes")).toLongLong() >=
        1536);

    ui.clearAllCleanableStorage();
    QVERIFY(!QFileInfo::exists(cacheFile));
    QVERIFY(!QFileInfo::exists(logFile));
    QVERIFY(!QFileInfo::exists(supersededArt));
    QVERIFY(!QFileInfo::exists(orphanArt));
    QVERIFY(QFileInfo::exists(activeCover));
    QVERIFY(QFileInfo::exists(epicThumb));

    ui.clearEpicArtworkCache();
    QVERIFY(!QFileInfo::exists(epicThumb));
    QVERIFY(QFileInfo::exists(activeCover));
    const auto refreshedEpicItem =
        db.getEpicLibraryItem(QStringLiteral("HadesApp"));
    QVERIFY(refreshedEpicItem.has_value());
    QVERIFY(refreshedEpicItem->coverPath.isEmpty());

    // Verify GOG artwork cache stats and clearing
    const QString gogThumbDir =
        AppSettings::artworkDir() + QStringLiteral("/gog_123456");
    const QString gogCover = gogThumbDir + QStringLiteral("/cover.jpg");
    const QString gogBanner = gogThumbDir + QStringLiteral("/banner.jpg");
    writeDummyFile(gogCover, QByteArray(1024, 'g'));
    writeDummyFile(gogBanner, QByteArray(2048, 'b'));
    GogLibraryItem gogItem;
    gogItem.gameId = QStringLiteral("123456");
    gogItem.title = QStringLiteral("Test GOG Game");
    gogItem.coverUrl = QStringLiteral("https://images.gog-statics.com/test.jpg");
    gogItem.coverPath = gogCover;
    gogItem.bannerPath = gogBanner;
    QVERIFY(db.saveGogLibraryItem(gogItem));

    const QVariantMap gogStatsBefore = ui.getStorageCleaningStats();
    QVERIFY(gogStatsBefore.value(QStringLiteral("gogArtworkBytes")).toLongLong() >= 3072);
    QVERIFY(gogStatsBefore.value(QStringLiteral("gogArtworkFiles")).toInt() >= 2);

    ui.clearGogArtworkCache();
    QVERIFY(!QFileInfo::exists(gogCover));
    QVERIFY(!QFileInfo::exists(gogBanner));
    QVERIFY(QFileInfo::exists(activeCover));
    const auto refreshedGogItem = db.getGogLibraryItem(QStringLiteral("123456"));
    QVERIFY(refreshedGogItem.has_value());
    QVERIFY(refreshedGogItem->coverPath.isEmpty());
    QVERIFY(refreshedGogItem->bannerPath.isEmpty());

    // 3. Non-Epic game must NOT get anti-cheat env vars or Online/Anti-Cheat
    // tab in GameDetailPage
    const QString fakeEacDir =
        AppSettings::toolsDir() + QStringLiteral("/runtimes/eac_runtime");
    QVERIFY(QDir().mkpath(fakeEacDir));
    writeDummyFile(fakeEacDir + QStringLiteral("/easyanticheat_x64.so"),
                   QByteArray("ELF"));
    RunnerRecord pRunner;
    pRunner.id = QStringLiteral("p-runner");
    pRunner.name = QStringLiteral("GE-Proton");
    pRunner.type = QStringLiteral("proton-ge");
    pRunner.binaryPath = QStringLiteral("/usr/bin/true");
    PrefixRecord pfx;
    pfx.id = QStringLiteral("default-prefix");
    pfx.name = QStringLiteral("Default");
    pfx.path = tmpDir.filePath(QStringLiteral("pfx"));
    const LaunchPlan nonEpicPlan =
        pipeline.buildLaunchPlan(activeGame, pRunner, pfx);
    QVERIFY(!nonEpicPlan.environment.contains(
        QStringLiteral("PROTON_EAC_RUNTIME")));
    QVERIFY(!nonEpicPlan.environment.contains(
        QStringLiteral("PROTON_BATTLEYE_RUNTIME")));

    // 4. QML verification: Runners tab icon, dialog radii == 12, AddGameDialog
    // smooth prefix stack,
    //    GameDetailPage non-Epic hides tab 5 & anti-cheat, EpicLibraryView no
    //    "DL " & sign-out confirm dialog
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &ui);

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    // SettingsPage Runners icon == "runner" -> nav/runner.svg &
    // nav/runner-filled.svg
    {
      QQmlComponent settingsComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/SettingsPage.qml")));
      QVERIFY2(settingsComp.isReady(), qPrintable(settingsComp.errorString()));
      std::unique_ptr<QObject> sObj(settingsComp.create());
      QVERIFY(sObj != nullptr);
      const QVariantList tabMeta = sObj->property("tabMeta").toList();
      QCOMPARE(tabMeta.at(4).toMap().value(QStringLiteral("symbol")).toString(),
               QStringLiteral("runner"));
      QVERIFY(sObj->findChild<QObject *>(
                  QStringLiteral("allowDeleteSteamRunnersToggle")) != nullptr);
      QVERIFY(sObj->findChild<QObject *>(
                  QStringLiteral("autoFetchEpicArtworkToggle")) != nullptr);
      QVERIFY(sObj->findChild<QObject *>(
                  QStringLiteral("clearCacheStorageBtn")) != nullptr);
      QVERIFY(sObj->findChild<QObject *>(
                  QStringLiteral("clearEpicArtworkBtn")) != nullptr);
    }

    // All dialogs use less-rounded radius == 12.0
    for (const auto &pair : QList<QPair<QString, QString>>{
             {QStringLiteral("src/qml/components/AddGameDialog.qml"),
              QStringLiteral("addGameDialogBg")},
             {QStringLiteral("src/qml/components/EpicDownloadDialog.qml"),
              QStringLiteral("epicDownloadDialogBg")},
             {QStringLiteral("src/qml/components/EpicImportDialog.qml"),
              QStringLiteral("epicImportDialogBg")},
             {QStringLiteral("src/qml/components/RemoveGameDialog.qml"),
              QString()},
             {QStringLiteral("src/qml/components/ArtworkUrlDialog.qml"),
              QString()},
             {QStringLiteral("src/qml/components/CloudSaveConflictDialog.qml"),
              QString()},
             {QStringLiteral("src/qml/components/WinetricksModal.qml"),
              QString()}}) {
      QQmlComponent c(&engine, resolveQmlUrl(pair.first));
      QVERIFY2(c.isReady(), qPrintable(c.errorString()));
      std::unique_ptr<QObject> dlg(c.create());
      QVERIFY(dlg != nullptr);
      auto *bg = dlg->property("background").value<QQuickItem *>();
      QVERIFY(bg != nullptr);
      if (!pair.second.isEmpty()) {
        QCOMPARE(bg->objectName(), pair.second);
      }
      QCOMPARE(bg->property("radius").toDouble(), 12.0);
    }

    // AddGameDialog smoothly transitions between Dedicated and Existing prefix
    // modes
    {
      QQmlComponent addComp(
          &engine, resolveQmlUrl(
                       QStringLiteral("src/qml/components/AddGameDialog.qml")));
      QVERIFY2(addComp.isReady(), qPrintable(addComp.errorString()));
      std::unique_ptr<QObject> addDlg(addComp.create());
      QVERIFY(addDlg != nullptr);
      addDlg->setProperty("parent", QVariant::fromValue(win.contentItem()));
      QVERIFY(QMetaObject::invokeMethod(
          addDlg.get(), "resetAndOpen",
          Q_ARG(QVariant, QVariant(QStringLiteral("windows")))));
      QCoreApplication::processEvents();
      QTest::qWait(40);
      QCOMPARE(addDlg->property("useDedicatedPrefix").toBool(), true);
      addDlg->setProperty("useDedicatedPrefix", false);
      QCoreApplication::processEvents();
      QTest::qWait(240);
      QCOMPARE(addDlg->property("useDedicatedPrefix").toBool(), false);
      QVERIFY(QMetaObject::invokeMethod(addDlg.get(), "close"));
      QCoreApplication::processEvents();
    }

    // GameDetailPage for non-Epic and Epic games: StackLayout tabs never
    // overlap, anti-cheat hidden/disabled for non-Epic
    GameRecord epicGame;
    epicGame.id = QStringLiteral("epic-g1");
    epicGame.title = QStringLiteral("Hades");
    epicGame.platform = QStringLiteral("windows");
    epicGame.source = QStringLiteral("epic");
    epicGame.epicAppName = QStringLiteral("HadesApp");
    epicGame.executablePath = tmpDir.filePath(QStringLiteral("hades.exe"));
    epicGame.enableEacRuntime = true;
    epicGame.enableBattlEyeRuntime = false;
    QVERIFY(db.saveGame(epicGame));

    {
      auto verifyStackExclusive = [](QObject *dObj, int expectedStackIndex) {
        auto *tabStack =
            dObj->findChild<QQuickItem *>(QStringLiteral("detailTabStack"));
        QVERIFY(tabStack != nullptr);
        const QList<QQuickItem *> stackChildren = tabStack->childItems();
        QCOMPARE(stackChildren.size(), 6);
        for (int i = 0; i < stackChildren.size(); ++i) {
          QVERIFY2(stackChildren[i]->property("visible").toBool() ==
                       (i == expectedStackIndex),
                   qPrintable(
                       QStringLiteral("StackLayout child %1 visible=%2 "
                                      "expected=%3 (activeTab=%4)")
                           .arg(i)
                           .arg(stackChildren[i]->property("visible").toBool())
                           .arg(i == expectedStackIndex)
                           .arg(expectedStackIndex)));
        }
      };

      // Non-Epic Windows game opened by gameId
      QQmlComponent detailComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/GameDetailPage.qml")));
      QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
      std::unique_ptr<QObject> dObj(detailComp.create());
      QVERIFY(dObj != nullptr);
      dObj->setProperty("gameId", QStringLiteral("active-g1"));
      QVERIFY(QMetaObject::invokeMethod(dObj.get(), "reloadGame"));
      QCoreApplication::processEvents();
      const QVariantList nonEpicTabs = dObj->property("tabList").toList();
      QCOMPARE(nonEpicTabs.size(), 5);
      for (const QVariant &t : nonEpicTabs) {
        const int idx = t.toMap().value(QStringLiteral("stackIndex")).toInt();
        QVERIFY2(idx != 5,
                 "Non-Epic game should not show Online & Anti-Cheat tab");
        dObj->setProperty("activeTab", idx);
        QCoreApplication::processEvents();
        verifyStackExclusive(dObj.get(), idx);
      }
      auto *onlineTab =
          dObj->findChild<QQuickItem *>(QStringLiteral("detailOnlineTab"));
      QVERIFY(onlineTab != nullptr);
      QCOMPARE(onlineTab->property("visible").toBool(), false);
      auto *eacToggle =
          dObj->findChild<QQuickItem *>(QStringLiteral("eacRuntimeToggle"));
      auto *battleyeToggle = dObj->findChild<QQuickItem *>(
          QStringLiteral("battleyeRuntimeToggle"));
      QVERIFY(eacToggle != nullptr && battleyeToggle != nullptr);
      QCOMPARE(eacToggle->property("enabled").toBool(), false);
      QCOMPARE(eacToggle->property("checked").toBool(), false);
      QCOMPARE(battleyeToggle->property("enabled").toBool(), false);
      QCOMPARE(battleyeToggle->property("checked").toBool(), false);

      // Epic Windows game opened via gameId only (isEpicEntry flips false->true
      // inside reloadGame)
      std::unique_ptr<QObject> epicDetailObj(detailComp.create());
      QVERIFY(epicDetailObj != nullptr);
      epicDetailObj->setProperty("gameId", QStringLiteral("epic-g1"));
      QVERIFY(QMetaObject::invokeMethod(epicDetailObj.get(), "reloadGame"));
      QCoreApplication::processEvents();
      QCOMPARE(epicDetailObj->property("activeTab").toInt(), 0);
      verifyStackExclusive(epicDetailObj.get(), 0);

      const QVariantList epicTabs = epicDetailObj->property("tabList").toList();
      QCOMPARE(epicTabs.size(), 6);
      QCOMPARE(epicTabs[2].toMap().value(QStringLiteral("label")).toString(),
               QStringLiteral("Epic & Online"));
      QCOMPARE(epicTabs[2].toMap().value(QStringLiteral("stackIndex")).toInt(),
               5);
      for (const QVariant &t : epicTabs) {
        const int idx = t.toMap().value(QStringLiteral("stackIndex")).toInt();
        epicDetailObj->setProperty("activeTab", idx);
        QCoreApplication::processEvents();
        verifyStackExclusive(epicDetailObj.get(), idx);
      }
      auto *epicEacToggle = epicDetailObj->findChild<QQuickItem *>(
          QStringLiteral("eacRuntimeToggle"));
      auto *epicBeToggle = epicDetailObj->findChild<QQuickItem *>(
          QStringLiteral("battleyeRuntimeToggle"));
      QVERIFY(epicEacToggle != nullptr && epicBeToggle != nullptr);
      QCOMPARE(epicEacToggle->property("enabled").toBool(), true);
      QCOMPARE(epicEacToggle->property("checked").toBool(), true);
      QCOMPARE(epicBeToggle->property("enabled").toBool(), true);
      QCOMPARE(epicBeToggle->property("checked").toBool(), false);
    }

    // EpicLibraryView has epicSignOutDialog and does not show "DL " prefix in
    // QML source
    {
      QQmlComponent epicComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/EpicLibraryView.qml")));
      QVERIFY2(epicComp.isReady(), qPrintable(epicComp.errorString()));
      std::unique_ptr<QObject> eObj(epicComp.create());
      QVERIFY(eObj != nullptr);
      auto *signOutDlg =
          eObj->findChild<QObject *>(QStringLiteral("epicSignOutDialog"));
      QVERIFY(signOutDlg != nullptr);
      auto *signOutBg =
          signOutDlg->property("background").value<QQuickItem *>();
      QVERIFY(signOutBg != nullptr);
      QCOMPARE(signOutBg->property("radius").toDouble(), 12.0);
    }
  }

  void testEpicArtworkStoragePersistenceAndLazyLoading() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QByteArray oldHome = qgetenv("HOME");
    const QByteArray oldData = qgetenv("XDG_DATA_HOME");
    const QByteArray oldCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray oldCfg = qgetenv("XDG_CONFIG_HOME");
    const QByteArray oldForceFileSecrets = qgetenv("TSUKI_FORCE_FILE_SECRETS");
    const QString origGenericConfig =
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);

    qputenv("HOME", tmpDir.path().toUtf8());
    qputenv("XDG_DATA_HOME",
            (tmpDir.path() + QStringLiteral("/data")).toUtf8());
    qputenv("XDG_CACHE_HOME",
            (tmpDir.path() + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_CONFIG_HOME",
            (tmpDir.path() + QStringLiteral("/cfg")).toUtf8());
    qputenv("TSUKI_FORCE_FILE_SECRETS", "1");
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       tmpDir.path() + QStringLiteral("/cfg"));

    const auto restoreEnv = qScopeGuard([&]() {
      QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                         origGenericConfig);
      auto restoreVar = [](const char *name, const QByteArray &val) {
        if (val.isNull())
          qunsetenv(name);
        else
          qputenv(name, val);
      };
      restoreVar("HOME", oldHome);
      restoreVar("XDG_DATA_HOME", oldData);
      restoreVar("XDG_CACHE_HOME", oldCache);
      restoreVar("XDG_CONFIG_HOME", oldCfg);
      restoreVar("TSUKI_FORCE_FILE_SECRETS", oldForceFileSecrets);
    });

    // Write valid PNG image payload into memory for mock CDN responses
    QByteArray pngBytes;
    {
      QImage img(64, 96, QImage::Format_RGBA8888);
      img.fill(QColor(QStringLiteral("#38bdf8")));
      QBuffer buf(&pngBytes);
      QVERIFY(buf.open(QIODevice::WriteOnly));
      QVERIFY(img.save(&buf, "PNG"));
      QVERIFY(pngBytes.size() > 256);
    }
    const QByteArray invalidHtmlBytes(512, 'H');

    QTcpServer server;
    QHash<QString, int> hitsByPath;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
      while (QTcpSocket *sock = server.nextPendingConnection()) {
        QObject::connect(
            sock, &QTcpSocket::readyRead, sock,
            [sock, &hitsByPath, pngBytes, invalidHtmlBytes]() {
              const QByteArray req = sock->readAll();
              const QByteArray firstLine = req.split('\n').value(0).trimmed();
              const QByteArray path = firstLine.split(' ').value(1);
              hitsByPath[QString::fromUtf8(path)] += 1;

              const QByteArray body =
                  path.contains("corrupt") ? invalidHtmlBytes : pngBytes;
              const QByteArray contentType =
                  path.contains("corrupt") ? "text/html" : "image/png";
              const QByteArray resp =
                  QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: ") +
                  contentType + QByteArrayLiteral("\r\nContent-Length: ") +
                  QByteArray::number(body.size()) +
                  QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body;
              sock->write(resp);
              sock->disconnectFromHost();
            });
        QObject::connect(sock, &QTcpSocket::disconnected, sock,
                         &QObject::deleteLater);
      }
    });
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const QString baseUrl =
        QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());

    AppSettings settings;
    DatabaseManager db(tmpDir.filePath(QStringLiteral("test.db")));
    QVERIFY(db.initialize());
    DownloadManager dl;
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    SteamGridDbService sgdb(&settings, &dl);
    ControllerManager ctrl(&db, &settings);
    DiagnosticsManager diag(&db, &settings, &runnerMgr, &prefixMgr);
    LaunchPipeline lp(&db, &settings, &runnerMgr, &prefixMgr, &ctrl, &diag);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &lp);

    // Save signed-in OAuth session so EpicLibraryView renders epicGrid
    {
      QJsonObject authObj;
      authObj[QStringLiteral("accessToken")] = QStringLiteral("tok-1");
      authObj[QStringLiteral("refreshToken")] = QStringLiteral("ref-1");
      authObj[QStringLiteral("accountId")] = QStringLiteral("acc-1");
      authObj[QStringLiteral("displayName")] = QStringLiteral("TsukiTester");
      authObj[QStringLiteral("expiresAtEpoch")] =
          QDateTime::currentSecsSinceEpoch() + 7200;
      authObj[QStringLiteral("refreshExpiresAtEpoch")] =
          QDateTime::currentSecsSinceEpoch() + 86400;
      SecretStore::saveSecret(
          QStringLiteral("epic_oauth_session"),
          QString::fromUtf8(
              QJsonDocument(authObj).toJson(QJsonDocument::Compact)),
          AppSettings::configDir() + QStringLiteral("/epic_auth.json"));
    }

    // Seed 30 Epic games so grid scrolls past viewport, plus a corrupt-response
    // item
    QList<EpicLibraryItem> seedItems;
    for (int i = 0; i < 30; ++i) {
      EpicLibraryItem item;
      item.appName =
          QStringLiteral("EpicApp%1").arg(i, 2, 10, QLatin1Char('0'));
      item.namespaceId = QStringLiteral("ns-%1").arg(i);
      item.catalogItemId = QStringLiteral("cat-%1").arg(i);
      item.title =
          QStringLiteral("Epic Game %1").arg(i, 2, 10, QLatin1Char('0'));
      item.coverUrl =
          QStringLiteral("%1/cover_%2.png").arg(baseUrl, item.appName);
      item.bannerUrl =
          QStringLiteral("%1/banner_%2.png").arg(baseUrl, item.appName);
      seedItems.append(item);
    }
    {
      EpicLibraryItem badItem;
      badItem.appName = QStringLiteral("EpicBadImg");
      badItem.namespaceId = QStringLiteral("ns-bad");
      badItem.catalogItemId = QStringLiteral("cat-bad");
      badItem.title = QStringLiteral("ZZZZ Bad Image");
      badItem.coverUrl = QStringLiteral("%1/corrupt.html").arg(baseUrl);
      seedItems.append(badItem);
    }
    QVERIFY(db.saveEpicLibraryItems(seedItems));

    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    auto *model = epicSvc.libraryModel();
    QVERIFY(model != nullptr);
    QCOMPARE(model->rowCount(), 31);

    // 1. Before lazy fetch: uncached items must NOT expose raw http:// URLs in
    // CoverPathRole
    const QModelIndex firstIdx = model->index(0, 0);
    QCOMPARE(model->data(firstIdx, EpicLibraryModel::CoverPathRole).toUrl(),
             QUrl());
    QCOMPARE(model->data(firstIdx, EpicLibraryModel::HasCoverUrlRole).toBool(),
             true);

    // 2. Request cover lazily -> downloads once, validates image, persists file
    // & DB path
    epicSvc.requestCoverArtwork(QStringLiteral("EpicApp00"));
    QTRY_COMPARE_WITH_TIMEOUT(
        hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")), 1, 5000);
    const QString expectedDiskCover =
        AppSettings::artworkDir() + QStringLiteral("/epic_EpicApp00/cover.jpg");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(expectedDiskCover), 5000);
    QCOMPARE(model->data(firstIdx, EpicLibraryModel::CoverPathRole).toUrl(),
             QUrl::fromLocalFile(expectedDiskCover));
    const auto savedRow = db.getEpicLibraryItem(QStringLiteral("EpicApp00"));
    QVERIFY(savedRow.has_value());
    QCOMPARE(savedRow->coverPath, expectedDiskCover);

    // 3. Invalid non-image HTML payload must be rejected (never stored on disk)
    epicSvc.requestCoverArtwork(QStringLiteral("EpicBadImg"));
    QTRY_COMPARE_WITH_TIMEOUT(hitsByPath.value(QStringLiteral("/corrupt.html")),
                              1, 5000);
    QTest::qWait(80);
    QVERIFY(!QFileInfo::exists(AppSettings::artworkDir() +
                               QStringLiteral("/epic_EpicBadImg/cover.jpg")));

    // 4. Simulate app restart + re-sync metadata with empty coverPath:
    //    must load directly from local storage with ZERO additional HTTP
    //    requests!
    {
      EpicService restartedSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
      auto *rm = restartedSvc.libraryModel();
      QCOMPARE(
          rm->data(rm->index(0, 0), EpicLibraryModel::CoverPathRole).toUrl(),
          QUrl::fromLocalFile(expectedDiskCover));
      restartedSvc.requestCoverArtwork(QStringLiteral("EpicApp00"));
      QCoreApplication::processEvents();
      QTest::qWait(80);
      QCOMPARE(hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")), 1);

      // Even if DB column was cleared while cover.jpg exists on disk, reload()
      // adopts disk file!
      QVERIFY(db.clearEpicLibraryArtworkFields(QStringLiteral("EpicApp00"),
                                               true, false, false));
      rm->reload();
      QCOMPARE(
          rm->data(rm->index(0, 0), EpicLibraryModel::CoverPathRole).toUrl(),
          QUrl::fromLocalFile(expectedDiskCover));
      QCOMPARE(hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")), 1);

      // Deleting disk file heals stale DB path cleanly
      QVERIFY(QFile::remove(expectedDiskCover));
      rm->reload();
      QCOMPARE(
          rm->data(rm->index(0, 0), EpicLibraryModel::CoverPathRole).toUrl(),
          QUrl());
      QCOMPARE(db.getEpicLibraryItem(QStringLiteral("EpicApp00"))->coverPath,
               QString());
    }

    // 5. QML EpicLibraryView GridView lazy loading in bounded viewport
    // (960x600):
    //    fetches only visible/nearby covers, NOT offscreen rows below viewport!
    hitsByPath.clear();
    epicSvc.libraryModel()->reload();
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    UiController ui(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr, &ctrl,
                    &sgdb, &lp, &diag, &gm, &epicSvc, nullptr, nullptr);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("downloadManager"),
                                             &dl);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &ui);

    QQmlComponent epicComp(&engine, resolveQmlUrl(QStringLiteral(
                                        "src/qml/pages/EpicLibraryView.qml")));
    QVERIFY2(epicComp.isReady(), qPrintable(epicComp.errorString()));
    QQuickWindow win;
    win.resize(960, 600);
    std::unique_ptr<QQuickItem> epicView(
        qobject_cast<QQuickItem *>(epicComp.create()));
    QVERIFY(epicView != nullptr);
    epicView->setParentItem(win.contentItem());
    epicView->setWidth(960);
    epicView->setHeight(600);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));
    QCoreApplication::processEvents();
    QTest::qWait(150);

    auto *grid = epicView->findChild<QQuickItem *>(QStringLiteral("epicGrid"));
    QVERIFY(grid != nullptr);
    QVERIFY(grid->property("cacheBuffer").toInt() > 0);
    QVERIFY2(grid->property("contentHeight").toDouble() > grid->height(),
             "Test setup should have scrollable Epic grid");

    auto *contentItem = grid->property("contentItem").value<QQuickItem *>();
    QVERIFY(contentItem != nullptr);
    QList<QQuickItem *> cells;
    for (QQuickItem *ci : contentItem->childItems()) {
      if (ci && ci->objectName() == QLatin1String("epicGridCell")) {
        cells.append(ci);
      }
    }
    QVERIFY(!cells.isEmpty());
    QVERIFY2(cells.size() < 31,
             qPrintable(QStringLiteral("GridView should virtualize & lazy-load "
                                       "delegates (%1 instantiated out of 31)")
                            .arg(cells.size())));
    QCOMPARE(hitsByPath.value(QStringLiteral("/cover_EpicApp29.png")), 0);
    QTRY_COMPARE_WITH_TIMEOUT(
        hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")), 1, 5000);
    QVERIFY2(hitsByPath.size() < 25,
             qPrintable(QStringLiteral("Lazy loading fetched %1 items instead "
                                       "of only visible/nearby viewport items")
                            .arg(hitsByPath.size())));

    auto *coverItem =
        cells.first()->findChild<QQuickItem *>(QStringLiteral("epicGridCover"));
    QVERIFY(coverItem != nullptr);
    QVERIFY(coverItem->property("fadeDuration").toInt() > 0);

    // Scroll to bottom row -> offscreen item 29 now lazily fetches & stores to
    // disk once
    QMetaObject::invokeMethod(grid, "positionViewAtIndex", Q_ARG(int, 29),
                              Q_ARG(int, 2)); // GridView.End
    QTRY_COMPARE_WITH_TIMEOUT(
        hitsByPath.value(QStringLiteral("/cover_EpicApp29.png")), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(AppSettings::artworkDir() +
                          QStringLiteral("/epic_EpicApp29/cover.jpg")),
        5000);

    // 6. Resizing EpicLibraryView & MediaGrid (simulating sidebar
    // collapse/expand across column boundaries)
    //    must keep coverSourceWidth/Height & cacheBuffer invariant (zero image
    //    reloads!)
    QMetaObject::invokeMethod(grid, "positionViewAtBeginning");
    QCoreApplication::processEvents();
    const int epicSrcWBefore = epicView->property("coverSourceWidth").toInt();
    const int epicSrcHBefore = epicView->property("coverSourceHeight").toInt();
    const int epicBufBefore = grid->property("cacheBuffer").toInt();
    const int epicColsBefore = epicView->property("columns").toInt();
    const int app00HitsBefore =
        hitsByPath.value(QStringLiteral("/cover_EpicApp00.png"));

    // Shrink by 152px (sidebar open 68 -> 220) and expand back
    epicView->setWidth(960 - 152);
    QCoreApplication::processEvents();
    QCOMPARE(epicView->property("coverSourceWidth").toInt(), epicSrcWBefore);
    QCOMPARE(epicView->property("coverSourceHeight").toInt(), epicSrcHBefore);
    QCOMPARE(grid->property("cacheBuffer").toInt(), epicBufBefore);
    QVERIFY(epicView->property("columns").toInt() != epicColsBefore);
    QCOMPARE(hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")),
             app00HitsBefore);

    epicView->setWidth(960);
    QCoreApplication::processEvents();
    QCOMPARE(epicView->property("coverSourceWidth").toInt(), epicSrcWBefore);
    QCOMPARE(epicView->property("coverSourceHeight").toInt(), epicSrcHBefore);
    QCOMPARE(hitsByPath.value(QStringLiteral("/cover_EpicApp00.png")),
             app00HitsBefore);

    // Verify MediaGrid also keeps coverSourceWidth invariant across sidebar
    // resize
    QQmlComponent mediaComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/MediaGrid.qml")));
    QVERIFY2(mediaComp.isReady(), qPrintable(mediaComp.errorString()));
    std::unique_ptr<QQuickItem> mediaView(
        qobject_cast<QQuickItem *>(mediaComp.create()));
    QVERIFY(mediaView != nullptr);
    mediaView->setParentItem(win.contentItem());
    mediaView->setWidth(1000);
    mediaView->setHeight(600);
    QCoreApplication::processEvents();
    const int mediaSrcWBefore = mediaView->property("coverSourceWidth").toInt();
    const int mediaColsBefore = mediaView->property("columns").toInt();
    mediaView->setWidth(1000 - 152);
    QCoreApplication::processEvents();
    QCOMPARE(mediaView->property("coverSourceWidth").toInt(), mediaSrcWBefore);
    QVERIFY(mediaView->property("columns").toInt() != mediaColsBefore);
    mediaView.reset();
    epicView.reset();

    // 7. Inside HomePage.qml, toggling sidebar keeps column count stable so
    // cards smoothly
    //    expand/compress like a box synced with the sidebar, while window
    //    resize still adapts columns.
    QQmlComponent homeComp(
        &engine, resolveQmlUrl(QStringLiteral("src/qml/home/HomePage.qml")));
    QVERIFY2(homeComp.isReady(), qPrintable(homeComp.errorString()));
    settings.setSidebarCollapsed(true);
    win.resize(1366, 768);
    std::unique_ptr<QQuickItem> homeItem(
        qobject_cast<QQuickItem *>(homeComp.create()));
    QVERIFY(homeItem != nullptr);
    homeItem->setParentItem(win.contentItem());
    homeItem->setSize(QSizeF(1366, 768));
    QCoreApplication::processEvents();
    QTest::qWait(80);

    QQuickItem *homeMediaGrid = nullptr;
    for (QQuickItem *ch : homeItem->findChildren<QQuickItem *>()) {
      if (ch && ch->property("gridView").isValid() &&
          ch->property("columnReferenceWidth").isValid()) {
        homeMediaGrid = ch;
        break;
      }
    }
    QVERIFY(homeMediaGrid != nullptr);
    auto *homeGv = homeMediaGrid->property("gridView").value<QQuickItem *>();
    QVERIFY(homeGv != nullptr);
    const int libColsCollapsed = homeMediaGrid->property("columns").toInt();
    const double libCellCollapsed = homeGv->property("cellWidth").toDouble();
    settings.setSidebarCollapsed(false);
    QTest::qWait(320);
    QCOMPARE(homeMediaGrid->property("columns").toInt(), libColsCollapsed);
    QVERIFY(homeGv->property("cellWidth").toDouble() < libCellCollapsed - 15.0);

    // Resizing window itself still adapts column count
    homeItem->setSize(QSizeF(960, 540));
    QCoreApplication::processEvents();
    QVERIFY(homeMediaGrid->property("columns").toInt() < libColsCollapsed);
  }

  void testEpicUpdatesDlcManagementAndCloudSaveFixes() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const QByteArray oldHome = qgetenv("HOME");
    const QByteArray oldXdgData = qgetenv("XDG_DATA_HOME");
    const QByteArray oldXdgCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray oldXdgConfig = qgetenv("XDG_CONFIG_HOME");
    const bool hadXdgData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    const bool hadXdgCache = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
    const bool hadXdgConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const QString origGenericConfig =
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);

    const QString fakeHome = tmpDir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(fakeHome));
    qputenv("HOME", fakeHome.toUtf8());
    qputenv("XDG_DATA_HOME",
            (fakeHome + QStringLiteral("/.local/share")).toUtf8());
    qputenv("XDG_CACHE_HOME", (fakeHome + QStringLiteral("/.cache")).toUtf8());
    qputenv("XDG_CONFIG_HOME",
            (fakeHome + QStringLiteral("/.config")).toUtf8());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       fakeHome + QStringLiteral("/.config"));
    auto restoreEnv = qScopeGuard([&]() {
      QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                         origGenericConfig);
      qputenv("HOME", oldHome);
      if (hadXdgData)
        qputenv("XDG_DATA_HOME", oldXdgData);
      else
        qunsetenv("XDG_DATA_HOME");
      if (hadXdgCache)
        qputenv("XDG_CACHE_HOME", oldXdgCache);
      else
        qunsetenv("XDG_CACHE_HOME");
      if (hadXdgConfig)
        qputenv("XDG_CONFIG_HOME", oldXdgConfig);
      else
        qunsetenv("XDG_CONFIG_HOME");
    });

    AppSettings settings;
    QCOMPARE(settings.autoUpdateEpicGames(), true);
    settings.setAutoUpdateEpicGames(false);
    QCOMPARE(settings.autoUpdateEpicGames(), false);
    {
      AppSettings reloaded;
      QCOMPARE(reloaded.autoUpdateEpicGames(), false);
    }

    DatabaseManager db(tmpDir.filePath(QStringLiteral("test_024.db")));
    QVERIFY(db.initialize());
    DownloadManager dl;
    dl.setAppSettings(&settings);
    dl.setDatabaseManager(&db);
    RunnerManager runnerMgr(&db, &settings, &dl);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    SteamGridDbService sgdb(&settings, &dl);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dl);
    LaunchPipeline lp(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                      &diagMgr);
    GameManager gm(&db, &settings, &runnerMgr, &prefixMgr, &sgdb, &lp);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    epicSvc.setDownloadManager(&dl);
    epicSvc.setGameManager(&gm);
    EpicCloudSaveService cloudSvc(&db, &settings, &prefixMgr, &epicSvc);
    lp.setEpicService(&epicSvc);
    lp.setCloudSaveService(&cloudSvc);

    // 1. Seed installed Epic game + owned DLCs + cached manifests
    const QString installDir = tmpDir.filePath(QStringLiteral("Games/Control"));
    QVERIFY(QDir().mkpath(installDir + QStringLiteral("/dlc_pack")));
    QVERIFY(QDir().mkpath(installDir + QStringLiteral("/shared")));
    auto writeFile = [](const QString &p, const QByteArray &data) {
      QFile f(p);
      if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
      return f.write(data) == data.size();
    };
    QVERIFY(writeFile(installDir + QStringLiteral("/Control.exe"), "MZ"));
    QVERIFY(
        writeFile(installDir + QStringLiteral("/shared/common.pak"), "BASE"));
    QVERIFY(writeFile(installDir + QStringLiteral("/dlc_pack/expansion.pak"),
                      "DLC1"));

    GameRecord g;
    g.id = QStringLiteral("g-control");
    g.title = QStringLiteral("Control");
    g.source = QStringLiteral("epic");
    g.epicAppName = QStringLiteral("ControlApp");
    g.epicNamespace = QStringLiteral("ns-control");
    g.epicCatalogItemId = QStringLiteral("cat-control");
    g.epicBuildVersion = QStringLiteral("1.0.0");
    g.epicInstallDir = installDir;
    g.executablePath = installDir + QStringLiteral("/Control.exe");
    g.workingDirectory = installDir;
    g.epicSelectedDlcs = {QStringLiteral("ControlDlc1")};
    const QString saveDir = tmpDir.filePath(QStringLiteral("Saves/Control"));
    QVERIFY(QDir().mkpath(saveDir));
    QVERIFY(writeFile(saveDir + QStringLiteral("/slot1.sav"), "SAVE_DATA_1"));
    QVERIFY(writeFile(saveDir + QStringLiteral("/slot2.sav"), "SAVE_DATA_2"));
    g.epicCloudSaveFolder = saveDir;
    QVERIFY(db.saveGame(g));

    EpicDlcItem dlc1;
    dlc1.appName = QStringLiteral("ControlDlc1");
    dlc1.parentAppName = QStringLiteral("ControlApp");
    dlc1.namespaceId = QStringLiteral("ns-control");
    dlc1.catalogItemId = QStringLiteral("cat-dlc1");
    dlc1.title = QStringLiteral("The Foundation");
    dlc1.isInstalled = true;
    QVERIFY(db.saveEpicDlcs({dlc1}));

    // Verify EpicDlcItem map exposes both appName and dlcAppName
    const QVariantList dlcMaps =
        epicSvc.getDlcsForGame(QStringLiteral("ControlApp"));
    QCOMPARE(dlcMaps.size(), 1);
    QCOMPARE(
        dlcMaps.first().toMap().value(QStringLiteral("appName")).toString(),
        QStringLiteral("ControlDlc1"));
    QCOMPARE(
        dlcMaps.first().toMap().value(QStringLiteral("dlcAppName")).toString(),
        QStringLiteral("ControlDlc1"));

    // Write cached base & DLC manifests so uninstallDlc deletes only unique DLC
    // files
    const QString mfDir =
        AppSettings::dataDir() + QStringLiteral("/epic_manifests");
    QVERIFY(QDir().mkpath(mfDir));
    EpicFileManifest baseExe;
    baseExe.filename = QStringLiteral("Control.exe");
    EpicFileManifest sharedFile;
    sharedFile.filename = QStringLiteral("shared/common.pak");
    EpicFileManifest dlcUniqueFile;
    dlcUniqueFile.filename = QStringLiteral("dlc_pack/expansion.pak");
    const QByteArray baseMf = EpicManifestParser::buildJsonManifest(
        QStringLiteral("ControlApp"), QStringLiteral("1.0.0"),
        {baseExe, sharedFile}, {});
    const QByteArray dlcMf = EpicManifestParser::buildJsonManifest(
        QStringLiteral("ControlDlc1"), QStringLiteral("1.0.0"),
        {sharedFile, dlcUniqueFile}, {});
    QVERIFY(writeFile(mfDir + QStringLiteral("/ControlApp.manifest"), baseMf));
    QVERIFY(writeFile(mfDir + QStringLiteral("/ControlDlc1.manifest"), dlcMf));

    QSignalSpy dlcSpy(&epicSvc, &EpicService::dlcsChanged);
    QVERIFY(epicSvc.uninstallDlc(g.id, QStringLiteral("ControlDlc1")));
    QCOMPARE(dlcSpy.count(), 1);
    QCOMPARE(dlcSpy.takeFirst().at(0).toString(), QStringLiteral("ControlApp"));
    QVERIFY(!QFileInfo::exists(installDir +
                               QStringLiteral("/dlc_pack/expansion.pak")));
    QVERIFY(!QDir(installDir + QStringLiteral("/dlc_pack")).exists());
    // Base game & shared files must be untouched
    QVERIFY(QFileInfo::exists(installDir + QStringLiteral("/Control.exe")));
    QVERIFY(
        QFileInfo::exists(installDir + QStringLiteral("/shared/common.pak")));
    QCOMPARE(epicSvc.getDlcsForGame(QStringLiteral("ControlApp"))
                 .first()
                 .toMap()
                 .value(QStringLiteral("isInstalled"))
                 .toBool(),
             false);
    QVERIFY(!db.getGame(g.id)->epicSelectedDlcs.contains(
        QStringLiteral("ControlDlc1")));

    // 2. Automatic update detection + autoUpdateEpicGames toggle behavior
    auto hasQueuedEpicUpdate = [&]() {
      for (const QVariant &v : dl.activeDownloads()) {
        if (v.toMap().value(QStringLiteral("id")).toString() ==
            QStringLiteral("epic-upd-ControlApp")) {
          return true;
        }
      }
      return false;
    };
    QSignalSpy updSpy(&epicSvc, &EpicService::updatesChanged);
    settings.setAutoUpdateEpicGames(false);
    epicSvc.processUpdateCheckResult(g.id, g.epicAppName,
                                     QStringLiteral("1.0.0"),
                                     QStringLiteral("1.1.0"), true);
    QCOMPARE(updSpy.count(), 1);
    QVERIFY(epicSvc.hasUpdate(g.epicAppName));
    QVERIFY(!hasQueuedEpicUpdate()); // auto-update OFF -> badge only, not
                                     // auto-queued
    QVERIFY(!epicSvc.getDownloadState(g.epicAppName)
                 .value(QStringLiteral("isDownloading"))
                 .toBool());

    // Occupy the single game-download slot so an auto-queued update stays
    // queued offline without initiating any live network request to Epic
    // servers.
    settings.setMaxConcurrentGameDownloads(1);
    dl.registerExternalTask(
        QStringLiteral("test-slot-blocker"), QStringLiteral("Slot Blocker"),
        QStringLiteral("epic_install"), QStringLiteral("blocker"), QString(),
        true, DownloadManager::ExternalAdapter{}, true);

    settings.setAutoUpdateEpicGames(true);
    epicSvc.processUpdateCheckResult(g.id, g.epicAppName,
                                     QStringLiteral("1.0.0"),
                                     QStringLiteral("1.1.0"), true);
    QVERIFY(hasQueuedEpicUpdate());
    QVERIFY(epicSvc.getDownloadState(g.epicAppName)
                .value(QStringLiteral("isDownloading"))
                .toBool());
    epicSvc.cancelDownload(g.epicAppName, false);
    dl.finishExternalTask(QStringLiteral("test-slot-blocker"), true,
                          QStringLiteral("Done"));

    // 3. Cloud Save status localFileCount & CloudSaveConflictDialog dual-key +
    // manual mode
    const QVariantMap csStatus = cloudSvc.getCloudSaveStatus(g.id);
    QCOMPARE(csStatus.value(QStringLiteral("configured")).toBool(), true);
    QCOMPARE(csStatus.value(QStringLiteral("localFileCount")).toInt(), 2);

    UiController ui(&db, &settings, &dl, &runnerMgr, &prefixMgr, &wtMgr,
                    &ctrlMgr, &sgdb, &lp, &diagMgr, &gm, &epicSvc, &cloudSvc);
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &ui);

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    // Verify CloudSaveConflictDialog handles both localTimestamp/cloudTimestamp
    // and manual mode
    QQmlComponent conflictComp(
        &engine, resolveQmlUrl(QStringLiteral(
                     "src/qml/components/CloudSaveConflictDialog.qml")));
    QVERIFY2(conflictComp.isReady(), qPrintable(conflictComp.errorString()));
    std::unique_ptr<QObject> conflictObj(conflictComp.create());
    QVERIFY(conflictObj != nullptr);
    conflictObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
    QVariantMap conflictDetails;
    conflictDetails[QStringLiteral("gameTitle")] = QStringLiteral("Control");
    conflictDetails[QStringLiteral("localFileCount")] = 2;
    conflictDetails[QStringLiteral("localTimestamp")] = 1700000100;
    conflictDetails[QStringLiteral("cloudTimestamp")] = 1700000200;
    conflictDetails[QStringLiteral("triggeredByLaunch")] = false;
    QVERIFY(QMetaObject::invokeMethod(
        conflictObj.get(), "openConflict", Q_ARG(QVariant, QVariant(g.id)),
        Q_ARG(QVariant, QVariant(conflictDetails))));
    QCoreApplication::processEvents();
    QCOMPARE(conflictObj->property("launchOnResolve").toBool(), false);
    auto *dlBtn = conflictObj->findChild<QQuickItem *>(
        QStringLiteral("conflictDownloadCloudBtn"));
    auto *skipBtn = conflictObj->findChild<QQuickItem *>(
        QStringLiteral("conflictSkipSyncBtn"));
    QVERIFY(dlBtn != nullptr);
    QVERIFY(skipBtn != nullptr);
    QCOMPARE(dlBtn->property("text").toString(),
             QStringLiteral("Download Cloud Saves"));
    QCOMPARE(skipBtn->property("text").toString(), QStringLiteral("Skip Sync"));
    // Ensure timestamp labels formatted (not "No timestamp")
    bool sawNoTimestamp = false;
    for (QObject *child : conflictObj->findChildren<QObject *>()) {
      if (child->property("text").toString() ==
          QStringLiteral("No timestamp")) {
        sawNoTimestamp = true;
      }
    }
    QVERIFY(!sawNoTimestamp);
    QVERIFY(QMetaObject::invokeMethod(conflictObj.get(), "close"));

    // Verify SettingsPage has autoUpdateEpicGamesToggle bound to
    // appSettings.autoUpdateEpicGames
    QQmlComponent settingsComp(&engine, resolveQmlUrl(QStringLiteral(
                                            "src/qml/pages/SettingsPage.qml")));
    QVERIFY2(settingsComp.isReady(), qPrintable(settingsComp.errorString()));
    std::unique_ptr<QQuickItem> settingsItem(
        qobject_cast<QQuickItem *>(settingsComp.create()));
    QVERIFY(settingsItem != nullptr);
    settingsItem->setParentItem(win.contentItem());
    settingsItem->setSize(QSizeF(1280, 820));
    QCoreApplication::processEvents();
    auto *autoUpdToggle = settingsItem->findChild<QQuickItem *>(
        QStringLiteral("autoUpdateEpicGamesToggle"));
    QVERIFY(autoUpdToggle != nullptr);
    QCOMPARE(autoUpdToggle->property("checked").toBool(), true);
  }

  void testKeyboardAndGamepadNavigationOverhaul() {
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    const QByteArray oldHome = qgetenv("HOME");
    const QByteArray oldXdgData = qgetenv("XDG_DATA_HOME");
    const QByteArray oldXdgCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray oldXdgConfig = qgetenv("XDG_CONFIG_HOME");
    const bool hadXdgData = qEnvironmentVariableIsSet("XDG_DATA_HOME");
    const bool hadXdgCache = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
    const bool hadXdgConfig = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const QString origGenericConfig =
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);

    const QString fakeHome = tmpDir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(fakeHome));
    qputenv("HOME", fakeHome.toUtf8());
    qputenv("XDG_DATA_HOME",
            (fakeHome + QStringLiteral("/.local/share")).toUtf8());
    qputenv("XDG_CACHE_HOME", (fakeHome + QStringLiteral("/.cache")).toUtf8());
    qputenv("XDG_CONFIG_HOME",
            (fakeHome + QStringLiteral("/.config")).toUtf8());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                       fakeHome + QStringLiteral("/.config"));
    auto restoreEnv = qScopeGuard([&]() {
      QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                         origGenericConfig);
      qputenv("HOME", oldHome);
      if (hadXdgData)
        qputenv("XDG_DATA_HOME", oldXdgData);
      else
        qunsetenv("XDG_DATA_HOME");
      if (hadXdgCache)
        qputenv("XDG_CACHE_HOME", oldXdgCache);
      else
        qunsetenv("XDG_CACHE_HOME");
      if (hadXdgConfig)
        qputenv("XDG_CONFIG_HOME", oldXdgConfig);
      else
        qunsetenv("XDG_CONFIG_HOME");
    });

    AppSettings settings;
    DatabaseManager db(tmpDir.filePath(QStringLiteral("nav_test.db")));
    QVERIFY(db.initialize());
    DownloadManager dlMgr;
    dlMgr.setAppSettings(&settings);
    dlMgr.setDatabaseManager(&db);
    RunnerManager runnerMgr(&db, &settings, &dlMgr);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    SteamGridDbService sgdb(&settings, &dlMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    // Pre-seed a dummy winetricks binary inside tmpDir so WinetricksManager
    // does not enqueue a background GitHub download during offline/CI test
    // runs.
    QVERIFY(QDir().mkpath(AppSettings::toolsDir()));
    {
      QFile dummyWt(AppSettings::toolsDir() + QStringLiteral("/winetricks"));
      QVERIFY(dummyWt.open(QIODevice::WriteOnly | QIODevice::Truncate));
      dummyWt.write("#!/bin/sh\n");
    }
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dlMgr);
    LaunchPipeline launchPipe(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                              &diagMgr);
    GameManager gameMgr(&db, &settings, &runnerMgr, &prefixMgr, &sgdb,
                        &launchPipe);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    epicSvc.setDownloadManager(&dlMgr);
    epicSvc.setGameManager(&gameMgr);
    EpicCloudSaveService cloudSvc(&db, &settings, &prefixMgr, &epicSvc);
    launchPipe.setEpicService(&epicSvc);
    launchPipe.setCloudSaveService(&cloudSvc);
    UiController uiCtrl(&db, &settings, &dlMgr, &runnerMgr, &prefixMgr, &wtMgr,
                        &ctrlMgr, &sgdb, &launchPipe, &diagMgr, &gameMgr,
                        &epicSvc, &cloudSvc);
    uiCtrl.setKeyboardNavActive(true);

    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &uiCtrl);

    QQuickWindow win;
    win.resize(1280, 820);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    // 1. M3SegmentedButton: Left/Right move focusedIndex only; Enter commits;
    // edges emit edgeLeft/edgeRight
    {
      QQmlComponent segComp(&engine,
                            resolveQmlUrl(QStringLiteral(
                                "src/qml/components/M3SegmentedButton.qml")));
      QVERIFY2(segComp.isReady(), qPrintable(segComp.errorString()));
      QVariantList segModel;
      segModel << QVariantMap{{QStringLiteral("label"), QStringLiteral("One")},
                              {QStringLiteral("val"), 0}}
               << QVariantMap{{QStringLiteral("label"), QStringLiteral("Two")},
                              {QStringLiteral("val"), 1}}
               << QVariantMap{
                      {QStringLiteral("label"), QStringLiteral("Three")},
                      {QStringLiteral("val"), 2}};
      std::unique_ptr<QObject> segObj(segComp.createWithInitialProperties(
          {{QStringLiteral("model"), segModel},
           {QStringLiteral("selectedValue"), 0}}));
      QVERIFY(segObj != nullptr);
      auto *segItem = qobject_cast<QQuickItem *>(segObj.get());
      segItem->setParentItem(win.contentItem());
      segItem->forceActiveFocus();
      QCoreApplication::processEvents();

      QSignalSpy edgeLeftSpy(segObj.get(), SIGNAL(edgeLeft()));
      QSignalSpy edgeRightSpy(segObj.get(), SIGNAL(edgeRight()));
      QTest::keyClick(&win, Qt::Key_Left);
      QCOMPARE(edgeLeftSpy.count(), 1);
      QTest::keyClick(&win, Qt::Key_Right);
      QCOMPARE(segObj->property("focusedIndex").toInt(), 1);
      QCOMPARE(segObj->property("selectedValue").toInt(),
               0); // Not yet committed
      QTest::keyClick(&win, Qt::Key_Return);
      QCOMPARE(segObj->property("selectedValue").toInt(),
               1); // Committed on Enter
      QTest::keyClick(&win, Qt::Key_Right);
      QTest::keyClick(&win, Qt::Key_Right);
      QCOMPARE(edgeRightSpy.count(), 1);
    }

    // 2. StyledCombo: closed Up/Down must not mutate selectedIndex; open popup
    // Enter selects & closes
    {
      QQmlComponent comboComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/components/StyledCombo.qml")));
      QVERIFY2(comboComp.isReady(), qPrintable(comboComp.errorString()));
      QVariantList items{QStringLiteral("Alpha"), QStringLiteral("Beta"),
                         QStringLiteral("Gamma")};
      std::unique_ptr<QObject> comboObj(comboComp.createWithInitialProperties(
          {{QStringLiteral("comboModel"), items},
           {QStringLiteral("selectedIndex"), 0}}));
      QVERIFY(comboObj != nullptr);
      auto *comboItem = qobject_cast<QQuickItem *>(comboObj.get());
      comboItem->setParentItem(win.contentItem());
      comboItem->forceActiveFocus();
      QCoreApplication::processEvents();

      QTest::keyClick(&win, Qt::Key_Down);
      QCOMPARE(comboObj->property("selectedIndex").toInt(),
               0);                           // Closed Down does not mutate
      QTest::keyClick(&win, Qt::Key_Return); // Opens popup
      QCoreApplication::processEvents();
      auto *popupObj = comboObj->property("popup").value<QObject *>();
      QVERIFY(popupObj != nullptr);
      QTRY_COMPARE(popupObj->property("visible").toBool(), true);
      QTest::keyClick(&win, Qt::Key_Down); // Highlight "Beta"
      QCOMPARE(comboObj->property("focusedPopupIndex").toInt(), 1);
      QVERIFY(QMetaObject::invokeMethod(comboObj.get(),
                                        "activate")); // Select & close
      QCoreApplication::processEvents();
      QCOMPARE(comboObj->property("selectedIndex").toInt(), 1);
      QTRY_COMPARE(popupObj->property("visible").toBool(), false);
    }

    // 3. M3ColorPicker: Left/Right move focusedIndex only; Enter commits; no
    // wrap past 0
    {
      QQmlComponent cpComp(
          &engine, resolveQmlUrl(
                       QStringLiteral("src/qml/components/M3ColorPicker.qml")));
      QVERIFY2(cpComp.isReady(), qPrintable(cpComp.errorString()));
      QVariantList presets;
      presets
          << QVariantMap{{QStringLiteral("name"), QStringLiteral("Sky")},
                         {QStringLiteral("color"), QStringLiteral("#38bdf8")}}
          << QVariantMap{{QStringLiteral("name"), QStringLiteral("Pink")},
                         {QStringLiteral("color"), QStringLiteral("#ec4899")}};
      std::unique_ptr<QObject> cpObj(cpComp.createWithInitialProperties(
          {{QStringLiteral("presets"), presets},
           {QStringLiteral("currentColor"), QStringLiteral("#38bdf8")}}));
      QVERIFY(cpObj != nullptr);
      auto *cpItem = qobject_cast<QQuickItem *>(cpObj.get());
      cpItem->setParentItem(win.contentItem());
      cpItem->forceActiveFocus();
      QCoreApplication::processEvents();

      QSignalSpy colorSpy(cpObj.get(), SIGNAL(colorSelected(QString)));
      QTest::keyClick(&win, Qt::Key_Right);
      QCOMPARE(cpObj->property("focusedIndex").toInt(), 1);
      QCOMPARE(colorSpy.count(), 0); // Not committed until Enter
      QTest::keyClick(&win, Qt::Key_Return);
      QCOMPARE(colorSpy.count(), 1);
      QCOMPARE(colorSpy.at(0).at(0).toString(), QStringLiteral("#ec4899"));
    }

    // 4. HomePage + Sidebar: cycleTab / shoulder buttons keep
    // sidebar.currentSection in sync
    //    even after clicking/activating a sidebar item imperatively
    {
      QQmlComponent homeComp(
          &engine, resolveQmlUrl(QStringLiteral("src/qml/home/HomePage.qml")));
      QVERIFY2(homeComp.isReady(), qPrintable(homeComp.errorString()));
      std::unique_ptr<QQuickItem> homeItem(
          qobject_cast<QQuickItem *>(homeComp.create()));
      QVERIFY(homeItem != nullptr);
      homeItem->setParentItem(win.contentItem());
      homeItem->setSize(QSizeF(1280, 820));
      QCoreApplication::processEvents();

      QObject *sidebarObj = nullptr;
      for (QObject *ch : homeItem->findChildren<QObject *>()) {
        if (ch->property("navModel").isValid() &&
            ch->property("currentSection").isValid()) {
          sidebarObj = ch;
          break;
        }
      }
      QVERIFY(sidebarObj != nullptr);
      // Imperatively activate sidebar item 2 ("Epic Games") via
      // activateFocusedItem
      sidebarObj->setProperty("focusedNavIndex", 2);
      QVERIFY(QMetaObject::invokeMethod(sidebarObj, "activateFocusedItem",
                                        Q_ARG(QVariant, QVariant())));
      QCoreApplication::processEvents();
      QCOMPARE(homeItem->property("activeSection").toString(),
               QStringLiteral("epic"));
      QCOMPARE(sidebarObj->property("currentSection").toString(),
               QStringLiteral("epic"));

      // Now cycleTab(1) (same path as RB / ]): sidebar.currentSection MUST
      // still track activeSection!
      QVERIFY(QMetaObject::invokeMethod(homeItem.get(), "cycleTab",
                                        Q_ARG(QVariant, 1)));
      QCoreApplication::processEvents();
      QCOMPARE(homeItem->property("activeSection").toString(),
               QStringLiteral("downloads"));
      QCOMPARE(sidebarObj->property("currentSection").toString(),
               QStringLiteral("downloads"));
    }

    // 5. GameDetailPage: Esc / Back closes uninstalled Epic game AND installed
    // game;
    //    actionsDropdownBtn Down navigates down; Tab 0 Collections & Tab 5
    //    Epic/Cloud/DLC in focus grid
    {
      // Seed an installed Epic game with collections, DLC, and cloud save
      // status
      GameRecord g;
      g.id = QStringLiteral("epic-nav-game-1");
      g.title = QStringLiteral("Nav Epic Game");
      g.source = QStringLiteral("epic");
      g.epicAppName = QStringLiteral("NavApp");
      g.executablePath = tmpDir.filePath("game.exe");
      g.epicInstallDir = tmpDir.path();
      g.workingDirectory = tmpDir.path();
      g.epicCloudSavesEnabled = true;
      g.epicAutoSyncCloudSaves = true;
      g.categories = {QStringLiteral("RPG")};
      QVERIFY(db.saveGame(g));
      gameMgr.model()->reload();
      gameMgr.addGameToCollection(g.id, QStringLiteral("RPG"));

      // 5a. Uninstalled Epic game detail page closes on Escape AND Back
      QQmlComponent detailComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/GameDetailPage.qml")));
      QVERIFY2(detailComp.isReady(), qPrintable(detailComp.errorString()));
      {
        std::unique_ptr<QQuickItem> uninstDetail(
            qobject_cast<QQuickItem *>(detailComp.createWithInitialProperties(
                {{QStringLiteral("gameId"), QStringLiteral("")},
                 {QStringLiteral("epicAppName"),
                  QStringLiteral("UninstEpicApp")}})));
        QVERIFY(uninstDetail != nullptr);
        uninstDetail->setParentItem(win.contentItem());
        uninstDetail->setSize(QSizeF(1280, 820));
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QSignalSpy backSpy(uninstDetail.get(), SIGNAL(backRequested()));
        QTest::keyClick(&win, Qt::Key_Escape);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 1);
      }

      // 5b. Installed Epic game detail page
      {
        std::unique_ptr<QQuickItem> instDetail(
            qobject_cast<QQuickItem *>(detailComp.createWithInitialProperties(
                {{QStringLiteral("gameId"), g.id},
                 {QStringLiteral("epicAppName"), g.epicAppName}})));
        QVERIFY(instDetail != nullptr);
        instDetail->setParentItem(win.contentItem());
        instDetail->setSize(QSizeF(1280, 820));
        QCoreApplication::processEvents();
        QTest::qWait(30);

        // Focus actionsDropdownBtn, press Down -> must move focus off
        // actionsDropdownBtn
        auto *dropBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("actionsDropdownBtn"));
        // Also find via focus grid row 1 col 1
        QVariant gridVar;
        QVERIFY(QMetaObject::invokeMethod(instDetail.get(), "getFocusGrid",
                                          Q_RETURN_ARG(QVariant, gridVar)));
        QVariantList rows = gridVar.toList();
        QVERIFY(rows.size() >= 4);
        QVariantList heroRow = rows[1].toList();
        QCOMPARE(heroRow.size(), 2);
        auto *actionsDropItem =
            qobject_cast<QQuickItem *>(heroRow[1].value<QObject *>());
        QVERIFY(actionsDropItem != nullptr);
        Q_UNUSED(dropBtn);
        actionsDropItem->forceActiveFocus();
        QCoreApplication::processEvents();
        QCOMPARE(win.activeFocusItem(), actionsDropItem);
        QTest::keyClick(&win, Qt::Key_Down);
        QCoreApplication::processEvents();
        QVERIFY2(win.activeFocusItem() != actionsDropItem,
                 "Down from Play actions dropdown must move focus down");

        // Tab 0 focus grid must contain detailNewColField & detailAddColBtn
        auto *newColField = instDetail->findChild<QQuickItem *>(
            QStringLiteral("detailNewColField"));
        auto *addColBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("detailAddColBtn"));
        QVERIFY(newColField != nullptr);
        QVERIFY(addColBtn != nullptr);
        auto gridContains = [](const QVariantList &gRows, QObject *target) {
          for (const QVariant &rv : gRows) {
            for (const QVariant &cv : rv.toList()) {
              if (cv.value<QObject *>() == target)
                return true;
            }
          }
          return false;
        };
        QVERIFY(gridContains(rows, newColField));
        QVERIFY(gridContains(rows, addColBtn));

        // Tab 5 (Epic & Online): must include install buttons, cloud save
        // buttons, and DLC buttons
        QVariantList mockDlcs;
        mockDlcs << QVariantMap{
            {QStringLiteral("appName"), QStringLiteral("NavAppDlc1")},
            {QStringLiteral("title"), QStringLiteral("Expansion 1")},
            {QStringLiteral("isInstalled"), false}};
        instDetail->setProperty("gameDlcs", mockDlcs);
        instDetail->setProperty("activeTab", 5);
        QCoreApplication::processEvents();
        QTest::qWait(20);

        QVariant tab5GridVar;
        QVERIFY(QMetaObject::invokeMethod(instDetail.get(), "getFocusGrid",
                                          Q_RETURN_ARG(QVariant, tab5GridVar)));
        QVariantList tab5Rows = tab5GridVar.toList();
        auto *eosBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("eosInstallBtn"));
        auto *syncBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("cloudSyncNowBtn"));
        auto *forceDlBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("cloudForceDownloadBtn"));
        auto *forceUpBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("cloudForceUploadBtn"));
        auto *browseSaveBtn = instDetail->findChild<QQuickItem *>(
            QStringLiteral("cloudFolderBrowseBtn"));
        QVERIFY(eosBtn != nullptr);
        QVERIFY(syncBtn != nullptr);
        QVERIFY(forceDlBtn != nullptr);
        QVERIFY(forceUpBtn != nullptr);
        QVERIFY(browseSaveBtn != nullptr);
        if (eosBtn->isVisible() && eosBtn->isEnabled()) {
          QVERIFY(gridContains(tab5Rows, eosBtn));
        }
        QVERIFY(gridContains(tab5Rows, syncBtn));
        QVERIFY(gridContains(tab5Rows, forceDlBtn));
        QVERIFY(gridContains(tab5Rows, forceUpBtn));
        QVERIFY(gridContains(tab5Rows, browseSaveBtn));

        // Pressing Esc while focused on a Tab 5 button closes GameDetailPage
        // cleanly
        syncBtn->forceActiveFocus();
        QCoreApplication::processEvents();
        QSignalSpy backSpy(instDetail.get(), SIGNAL(backRequested()));
        QTest::keyClick(&win, Qt::Key_Escape);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 1);
      }
    }

    // 6. DownloadsView: forceFocus lands on enabled speedLimitCombo when queue
    // empty;
    //    Right moves to gameplayPauseToggle; Left does NOT toggle it
    {
      QQmlComponent dlComp(&engine, resolveQmlUrl(QStringLiteral(
                                        "src/qml/pages/DownloadsView.qml")));
      QVERIFY2(dlComp.isReady(), qPrintable(dlComp.errorString()));
      std::unique_ptr<QQuickItem> dlItem(
          qobject_cast<QQuickItem *>(dlComp.create()));
      QVERIFY(dlItem != nullptr);
      dlItem->setParentItem(win.contentItem());
      dlItem->setSize(QSizeF(1280, 820));
      QCoreApplication::processEvents();

      QVERIFY(QMetaObject::invokeMethod(dlItem.get(), "forceFocus"));
      QCoreApplication::processEvents();
      auto *speedCombo = dlItem->findChild<QQuickItem *>(
          QStringLiteral("downloadsSpeedLimitCombo"));
      auto *gpToggle = dlItem->findChild<QQuickItem *>(
          QStringLiteral("downloadsGameplayPauseToggle"));
      QVERIFY(speedCombo != nullptr);
      QVERIFY(gpToggle != nullptr);
      QCOMPARE(win.activeFocusItem(), speedCombo);

      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(win.activeFocusItem(), gpToggle);
      const bool initialPause = gpToggle->property("checked").toBool();
      // Left must navigate back to speedCombo WITHOUT toggling
      // gameplayPauseToggle
      QTest::keyClick(&win, Qt::Key_Left);
      QCoreApplication::processEvents();
      QCOMPARE(gpToggle->property("checked").toBool(), initialPause);
      QCOMPARE(win.activeFocusItem(), speedCombo);
      // Enter toggles gameplayPauseToggle when focused on it
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QTest::keyClick(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(gpToggle->property("checked").toBool(), !initialPause);
    }

    // 7. PrefixesView: archSegBtn moves focus on Right without mutating arch
    // until Enter,
    //    and crosses edges cleanly to adjacent fields
    {
      QQmlComponent pfxComp(&engine, resolveQmlUrl(QStringLiteral(
                                         "src/qml/pages/PrefixesView.qml")));
      QVERIFY2(pfxComp.isReady(), qPrintable(pfxComp.errorString()));
      std::unique_ptr<QQuickItem> pfxItem(
          qobject_cast<QQuickItem *>(pfxComp.create()));
      QVERIFY(pfxItem != nullptr);
      pfxItem->setParentItem(win.contentItem());
      pfxItem->setSize(QSizeF(1280, 820));
      QCoreApplication::processEvents();

      auto *archSeg = pfxItem->findChild<QQuickItem *>(
          QStringLiteral("prefixesArchSegBtn"));
      auto *nameField =
          pfxItem->findChild<QQuickItem *>(QStringLiteral("prefixesNameField"));
      auto *pathField =
          pfxItem->findChild<QQuickItem *>(QStringLiteral("prefixesPathField"));
      QVERIFY(archSeg != nullptr);
      QVERIFY(nameField != nullptr);
      QVERIFY(pathField != nullptr);

      archSeg->forceActiveFocus();
      QCoreApplication::processEvents();
      QCOMPARE(archSeg->property("selectedValue").toInt(), 0);
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(archSeg->property("focusedIndex").toInt(), 1);
      QCOMPARE(archSeg->property("selectedValue").toInt(), 0);
      QTest::keyClick(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(archSeg->property("selectedValue").toInt(), 1);
      // Right again at edge crosses to pathField
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(win.activeFocusItem(), pathField);
    }

    // 8. RunnersView: releaseCatSeg Enter-to-select & CachyOS v3 toggle
    // reachable via Down
    {
      QQmlComponent runComp(&engine, resolveQmlUrl(QStringLiteral(
                                         "src/qml/pages/RunnersView.qml")));
      QVERIFY2(runComp.isReady(), qPrintable(runComp.errorString()));
      std::unique_ptr<QQuickItem> runItem(
          qobject_cast<QQuickItem *>(runComp.create()));
      QVERIFY(runItem != nullptr);
      runItem->setParentItem(win.contentItem());
      runItem->setSize(QSizeF(1280, 820));
      QCoreApplication::processEvents();

      auto *catSeg = runItem->findChild<QQuickItem *>(
          QStringLiteral("runnersReleaseCatSeg"));
      auto *v3Toggle = runItem->findChild<QQuickItem *>(
          QStringLiteral("runnersCachyV3Toggle"));
      QVERIFY(catSeg != nullptr);
      QVERIFY(v3Toggle != nullptr);

      catSeg->forceActiveFocus();
      QCoreApplication::processEvents();
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(runItem->property("selectedReleaseCat").toString(),
               QStringLiteral("proton-ge")); // Not switched until Enter
      QTest::keyClick(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(runItem->property("selectedReleaseCat").toString(),
               QStringLiteral("proton-cachyos"));
      // Pressing Down from releaseCatSeg when CachyOS is active focuses
      // cachyV3Toggle!
      QTest::keyClick(&win, Qt::Key_Down);
      QCoreApplication::processEvents();
      QCOMPARE(win.activeFocusItem(), v3Toggle);
    }

    // 9. SettingsPage: 2D Left/Right grid nav in Library -> Behavior &
    // Performance,
    //    toggles ignore Left/Right, sliders need Enter to adjust, and gamepad
    //    LB/RB switch tabs
    {
      QQmlComponent setComp(&engine, resolveQmlUrl(QStringLiteral(
                                         "src/qml/pages/SettingsPage.qml")));
      QVERIFY2(setComp.isReady(), qPrintable(setComp.errorString()));
      std::unique_ptr<QQuickItem> setItem(
          qobject_cast<QQuickItem *>(setComp.create()));
      QVERIFY(setItem != nullptr);
      setItem->setParentItem(win.contentItem());
      setItem->setSize(QSizeF(1280, 820));
      QCoreApplication::processEvents();
      QTest::qWait(30);

      // 9a. Tab 1 (Library): 2-column Behavior GridLayout navigates
      // horizontally without toggling
      setItem->setProperty("activeTab", 1);
      QCoreApplication::processEvents();
      QVariant libGridVar;
      QVERIFY(QMetaObject::invokeMethod(setItem.get(), "getVisibleRowGrid",
                                        Q_RETURN_ARG(QVariant, libGridVar)));
      QVariantList libGrid = libGridVar.toList();
      // Find first 2-column toggle row (Behavior section)
      QQuickItem *leftBehaviorTile = nullptr;
      QQuickItem *rightBehaviorTile = nullptr;
      for (const QVariant &rv : libGrid) {
        QVariantList row = rv.toList();
        if (row.size() == 2) {
          auto *t0 = qobject_cast<QQuickItem *>(row[0].value<QObject *>());
          auto *t1 = qobject_cast<QQuickItem *>(row[1].value<QObject *>());
          if (t0 && t1) {
            auto *c0 = t0->property("controlItem").value<QObject *>();
            if (c0 && c0->property("checked").isValid()) {
              leftBehaviorTile = t0;
              rightBehaviorTile = t1;
              break;
            }
          }
        }
      }
      QVERIFY(leftBehaviorTile != nullptr && rightBehaviorTile != nullptr);
      auto *leftToggleCtrl =
          leftBehaviorTile->property("controlItem").value<QObject *>();
      QVERIFY(leftToggleCtrl != nullptr);
      const bool beforeToggle = leftToggleCtrl->property("checked").toBool();

      leftBehaviorTile->forceActiveFocus();
      QCoreApplication::processEvents();
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(leftToggleCtrl->property("checked").toBool(),
               beforeToggle); // Right did NOT flip toggle
      QCOMPARE(win.activeFocusItem(),
               rightBehaviorTile); // Moved to right column tile!
      QTest::keyClick(&win, Qt::Key_Left);
      QCoreApplication::processEvents();
      QCOMPARE(win.activeFocusItem(),
               leftBehaviorTile); // Left moved back to column 0 tile!
      QTest::keyClick(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(leftToggleCtrl->property("checked").toBool(),
               !beforeToggle); // Enter flips toggle!

      // 9b. Slider inside SettingsPage requires Enter to adjust
      QQuickItem *sliderTile = nullptr;
      for (const QVariant &rv : libGrid) {
        for (const QVariant &cv : rv.toList()) {
          auto *t = qobject_cast<QQuickItem *>(cv.value<QObject *>());
          if (t && t->property("controlItem").value<QObject *>() &&
              t->property("controlItem")
                  .value<QObject *>()
                  ->property("isAdjusting")
                  .isValid()) {
            sliderTile = t;
            break;
          }
        }
        if (sliderTile)
          break;
      }
      QVERIFY(sliderTile != nullptr);
      QObject *sliderCtrl =
          sliderTile->property("controlItem").value<QObject *>();
      const double initialSliderVal = sliderCtrl->property("value").toDouble();
      sliderTile->forceActiveFocus();
      QCoreApplication::processEvents();
      // Right before Enter must NOT adjust slider value (moves to adjacent
      // slider tile instead)
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QCOMPARE(sliderCtrl->property("value").toDouble(), initialSliderVal);
      // Refocus sliderTile, press Return -> enters adjust mode -> Right changes
      // value -> Escape exits adjust mode WITHOUT closing Settings
      sliderTile->forceActiveFocus();
      QCoreApplication::processEvents();
      QSignalSpy setBackSpy(setItem.get(), SIGNAL(backRequested()));
      QTest::keyClick(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(sliderCtrl->property("isAdjusting").toBool(), true);
      QTest::keyClick(&win, Qt::Key_Right);
      QCoreApplication::processEvents();
      QVERIFY(sliderCtrl->property("value").toDouble() != initialSliderVal);
      QTest::keyClick(&win, Qt::Key_Escape);
      QCoreApplication::processEvents();
      QCOMPARE(sliderCtrl->property("isAdjusting").toBool(), false);
      QCOMPARE(setBackSpy.count(),
               0); // Escape exited slider adjust mode, did NOT leave Settings!

      // 9c. Tab 2 (Performance): 2-column grid Left/Right navigation
      setItem->setProperty("activeTab", 2);
      QCoreApplication::processEvents();
      QVariant perfGridVar;
      QVERIFY(QMetaObject::invokeMethod(setItem.get(), "getVisibleRowGrid",
                                        Q_RETURN_ARG(QVariant, perfGridVar)));
      bool foundPerf2Col = false;
      for (const QVariant &rv : perfGridVar.toList()) {
        if (rv.toList().size() == 2) {
          foundPerf2Col = true;
          break;
        }
      }
      QVERIFY2(foundPerf2Col,
               "Performance tab should expose 2-column spatial rows");
    }

    // 10. EpicDownloadDialog (Card 3 tags & DLCs in focus grid) &
    // RemoveGameDialog (Epic Up nav)
    {
      QQmlComponent dlDlgComp(
          &engine, resolveQmlUrl(QStringLiteral(
                       "src/qml/components/EpicDownloadDialog.qml")));
      QVERIFY2(dlDlgComp.isReady(), qPrintable(dlDlgComp.errorString()));
      std::unique_ptr<QObject> dlDlgObj(dlDlgComp.create());
      QVERIFY(dlDlgObj != nullptr);
      dlDlgObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
      QVariantList tags;
      tags << QVariantMap{
          {QStringLiteral("tag"), QStringLiteral("hd-textures")},
          {QStringLiteral("installSizeFormatted"), QStringLiteral("4.0 GB")}};
      QVariantList dlcs;
      dlcs << QVariantMap{
          {QStringLiteral("appName"), QStringLiteral("Dlc1")},
          {QStringLiteral("title"), QStringLiteral("Bonus Pack")}};
      dlDlgObj->setProperty("availableInstallTags", tags);
      dlDlgObj->setProperty("availableDlcs", dlcs);
      QVERIFY(QMetaObject::invokeMethod(dlDlgObj.get(), "open"));
      QCoreApplication::processEvents();
      QVariant dlgGridVar;
      QVERIFY(QMetaObject::invokeMethod(dlDlgObj.get(), "getFocusGrid",
                                        Q_RETURN_ARG(QVariant, dlgGridVar)));
      // Base rows (installDir, runner, pfxMode, prefix, footer) = 5; with 1 tag
      // + 1 dlc >= 7 rows
      QVERIFY(dlgGridVar.toList().size() >= 7);
      QVERIFY(QMetaObject::invokeMethod(dlDlgObj.get(), "close"));

      QQmlComponent remComp(&engine,
                            resolveQmlUrl(QStringLiteral(
                                "src/qml/components/RemoveGameDialog.qml")));
      QVERIFY2(remComp.isReady(), qPrintable(remComp.errorString()));
      std::unique_ptr<QObject> remObj(remComp.create());
      QVERIFY(remObj != nullptr);
      remObj->setProperty("parent", QVariant::fromValue(win.contentItem()));
      remObj->setProperty("isEpicGame", true);
      remObj->setProperty("hasDedicatedPrefix", false);
      QVERIFY(QMetaObject::invokeMethod(remObj.get(), "open"));
      QCoreApplication::processEvents();
      auto *remConfirmBtn =
          remObj->findChild<QQuickItem *>(QStringLiteral("removeConfirmBtn"));
      auto *epicFilesToggle = remObj->findChild<QQuickItem *>(
          QStringLiteral("deleteEpicFilesToggle"));
      QVERIFY(remConfirmBtn != nullptr);
      QVERIFY(epicFilesToggle != nullptr);
      remConfirmBtn->forceActiveFocus();
      QCoreApplication::processEvents();
      QTest::keyClick(&win, Qt::Key_Up);
      QCoreApplication::processEvents();
      QCOMPARE(win.activeFocusItem(), epicFilesToggle);
      QVERIFY(QMetaObject::invokeMethod(remObj.get(), "close"));
    }

    // 11. Focus rings on Toggle & M3Button have exact uniform 3px gap on all 4
    // sides (no focus scale distortion)
    {
      QQmlComponent togComp(&engine, resolveQmlUrl(QStringLiteral(
                                         "src/qml/components/Toggle.qml")));
      QVERIFY2(togComp.isReady(), qPrintable(togComp.errorString()));
      std::unique_ptr<QObject> togObj(togComp.createWithInitialProperties(
          {{QStringLiteral("checked"), true}}));
      QVERIFY(togObj != nullptr);
      auto *togItem = qobject_cast<QQuickItem *>(togObj.get());
      togItem->setParentItem(win.contentItem());
      togItem->forceActiveFocus();
      QCoreApplication::processEvents();
      auto *togRing =
          togItem->findChild<QQuickItem *>(QStringLiteral("toggleFocusRing"));
      auto *togTrack =
          togItem->findChild<QQuickItem *>(QStringLiteral("toggleTrack"));
      QVERIFY(togRing != nullptr && togTrack != nullptr);
      QCOMPARE(togRing->isVisible(), true);
      QCOMPARE(togTrack->scale(), 1.0);
      QCOMPARE(togRing->width() - togTrack->width(), 10.0);
      QCOMPARE(togRing->height() - togTrack->height(), 10.0);

      QQmlComponent btnComp(&engine, resolveQmlUrl(QStringLiteral(
                                         "src/qml/components/M3Button.qml")));
      QVERIFY2(btnComp.isReady(), qPrintable(btnComp.errorString()));
      std::unique_ptr<QObject> btnObj(btnComp.createWithInitialProperties(
          {{QStringLiteral("text"), QStringLiteral("Wide Action Button")},
           {QStringLiteral("buttonType"), QStringLiteral("filled")}}));
      QVERIFY(btnObj != nullptr);
      auto *btnItem = qobject_cast<QQuickItem *>(btnObj.get());
      btnItem->setParentItem(win.contentItem());
      btnItem->forceActiveFocus();
      QCoreApplication::processEvents();
      auto *btnRing =
          btnItem->findChild<QQuickItem *>(QStringLiteral("m3ButtonFocusRing"));
      auto *btnBg =
          btnItem->findChild<QQuickItem *>(QStringLiteral("m3ButtonBg"));
      QVERIFY(btnRing != nullptr && btnBg != nullptr);
      QCOMPARE(btnRing->isVisible(), true);
      QCOMPARE(btnBg->scale(), 1.0);
      QCOMPARE(btnRing->width() - btnBg->width(), 10.0);
      QCOMPARE(btnRing->height() - btnBg->height(), 10.0);
    }

    // 12. EpicLibraryView grid: Hold Enter and Hold Gamepad A/Cross open
    // options menu;
    //     quick tap opens game details
    {
      EpicLibraryItem eItem;
      eItem.appName = QStringLiteral("HoldMenuApp");
      eItem.namespaceId = QStringLiteral("ns-hold");
      eItem.catalogItemId = QStringLiteral("cat-hold");
      eItem.title = QStringLiteral("Hold Menu Game");
      QVERIFY(db.saveEpicLibraryItems({eItem}));
      epicSvc.libraryModel()->reload();

      QQmlComponent epicComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/EpicLibraryView.qml")));
      QVERIFY2(epicComp.isReady(), qPrintable(epicComp.errorString()));
      std::unique_ptr<QQuickItem> epicView(
          qobject_cast<QQuickItem *>(epicComp.create()));
      QVERIFY(epicView != nullptr);
      epicView->setParentItem(win.contentItem());
      epicView->setSize(QSizeF(1060, 820));
      QCoreApplication::processEvents();

      auto *epicGrid =
          epicView->findChild<QQuickItem *>(QStringLiteral("epicGrid"));
      QVERIFY(epicGrid != nullptr);
      epicGrid->setProperty("currentIndex", 0);
      epicGrid->forceActiveFocus();
      QCoreApplication::processEvents();
      auto *curCell = epicGrid->property("currentItem").value<QQuickItem *>();
      QVERIFY(curCell != nullptr);
      QCOMPARE(curCell->property("isMenuOpen").toBool(), false);

      QSignalSpy detailsSpy(epicView.get(),
                            SIGNAL(gameDetailsRequested(QString, QString)));

      // 12a. Hold Enter for 520ms -> opens options menu; releasing Enter keeps
      // menu open
      QTest::keyPress(&win, Qt::Key_Return);
      QTest::qWait(520);
      QCOMPARE(curCell->property("isMenuOpen").toBool(), true);
      QTest::keyRelease(&win, Qt::Key_Return);
      QCoreApplication::processEvents();
      QCOMPARE(curCell->property("isMenuOpen").toBool(), true);
      QCOMPARE(detailsSpy.count(), 0);

      // Escape closes options menu
      QTest::keyClick(&win, Qt::Key_Escape);
      QCoreApplication::processEvents();
      QCOMPARE(curCell->property("isMenuOpen").toBool(), false);

      // 12b. Hold Gamepad A / Cross -> opens options menu; releasing A keeps
      // menu open
      win.requestActivate();
      QCoreApplication::processEvents();
      ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_A);
      QTest::qWait(520);
      QCOMPARE(curCell->property("isMenuOpen").toBool(), true);
      ctrlMgr.handleButtonRelease(SDL_CONTROLLER_BUTTON_A);
      QCoreApplication::processEvents();
      QCOMPARE(curCell->property("isMenuOpen").toBool(), true);
      QCOMPARE(detailsSpy.count(), 0);

      // Close menu, then quick tap Gamepad A / Cross -> opens game details
      QTest::keyClick(&win, Qt::Key_Escape);
      QCoreApplication::processEvents();
      QCOMPARE(curCell->property("isMenuOpen").toBool(), false);
      ctrlMgr.handleButtonPress(SDL_CONTROLLER_BUTTON_A);
      QCoreApplication::processEvents();
      ctrlMgr.handleButtonRelease(SDL_CONTROLLER_BUTTON_A);
      QCoreApplication::processEvents();
      QCOMPARE(curCell->property("isMenuOpen").toBool(), false);
      QCOMPARE(detailsSpy.count(), 1);
    }
  }

  void testGogHelpersAndExecutableDetection() {
    // 1. Directory name sanitization
    QCOMPARE(GogService::sanitizeDirName(QStringLiteral("Cyberpunk: 2077 / Phantom*")),
             QStringLiteral("Cyberpunk_ 2077 _ Phantom_"));
    QCOMPARE(GogService::sanitizeDirName(QStringLiteral(".."),
                                         QStringLiteral("GOG_99")),
             QStringLiteral("GOG_99"));
    QCOMPARE(GogService::sanitizeDirName(QStringLiteral("  ...Game Name...  ")),
             QStringLiteral("Game Name"));

    // 2. CDN filename extraction (preserves multi-part .exe/.bin names)
    QCOMPARE(GogService::extractFilenameFromUrl(
                 QUrl(QStringLiteral(
                     "https://gog-cdn-fastly.gog.com/token/setup_witcher_3-1.bin?exp=123")),
                 QStringLiteral("fallback.bin")),
             QStringLiteral("setup_witcher_3-1.bin"));
    QCOMPARE(GogService::extractFilenameFromUrl(
                 QUrl(QStringLiteral("https://example.com/download/")),
                 QStringLiteral("gog_42_setup.exe")),
             QStringLiteral("gog_42_setup.exe"));

    // 3. Auth code & image URL helpers
    QCOMPARE(GogService::extractAuthCode(QStringLiteral(
                 "https://embed.gog.com/on_login_success?origin=client&code=abc123xyz")),
             QStringLiteral("abc123xyz"));
    QCOMPARE(GogService::normalizeImageUrl(
                 QStringLiteral("//images.gog-statics.com/sample")),
             QStringLiteral(
                 "https://images.gog-statics.com/sample_product_card_v2_mobile_slider_639.jpg"));

    // 4. Windows executable detection via goggame-<id>.info primary FileTask
    QTemporaryDir winDir;
    QVERIFY(winDir.isValid());
    const QString appDir = winDir.filePath(QStringLiteral("app"));
    const QString binDir = appDir + QStringLiteral("/bin/x64");
    QVERIFY(QDir().mkpath(binDir));
    const QString realExe = binDir + QStringLiteral("/witcher3.exe");
    {
      QFile f(realExe);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("MZ");
    }
    {
      QFile info(appDir + QStringLiteral("/goggame-1207664643.info"));
      QVERIFY(info.open(QIODevice::WriteOnly));
      info.write(
          "{\"gameId\":\"1207664643\",\"playTasks\":["
          "{\"type\":\"URLTask\",\"link\":\"https://gog.com\"},"
          "{\"type\":\"FileTask\",\"isPrimary\":true,"
          "\"path\":\"bin\\\\x64\\\\witcher3.exe\",\"workingDir\":\"bin\\\\x64\"}"
          "]}");
    }
    const auto winTarget = GogService::findGogWindowsExecutable(
        winDir.path(), QStringLiteral("1207664643"));
    QCOMPARE(winTarget.executablePath, QDir::cleanPath(realExe));
    QCOMPARE(winTarget.workingDirectory, QDir::cleanPath(binDir));

    // 5. Fallback Windows exe scan skips .installers, unins*, vcredist*
    QTemporaryDir fbDir;
    QVERIFY(fbDir.isValid());
    QVERIFY(QDir().mkpath(fbDir.filePath(QStringLiteral(".installers"))));
    QVERIFY(QDir().mkpath(fbDir.filePath(QStringLiteral("_CommonRedist"))));
    auto touchFile = [](const QString &path, int bytes) {
      QFile f(path);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write(QByteArray(bytes, 'x'));
    };
    touchFile(fbDir.filePath(QStringLiteral(".installers/setup_game.exe")), 9000);
    touchFile(fbDir.filePath(QStringLiteral("_CommonRedist/vcredist_x64.exe")), 8000);
    touchFile(fbDir.filePath(QStringLiteral("unins000.exe")), 7000);
    const QString mainExe = fbDir.filePath(QStringLiteral("MyGame.exe"));
    touchFile(mainExe, 2048);
    const auto fbTarget = GogService::findGogWindowsExecutable(fbDir.path());
    QCOMPARE(fbTarget.executablePath, QDir::cleanPath(mainExe));

    // 6. Linux MojoSetup extracted start.sh detection
    QTemporaryDir linDir;
    QVERIFY(linDir.isValid());
    const QString noarchDir = linDir.filePath(QStringLiteral("data/noarch"));
    QVERIFY(QDir().mkpath(noarchDir));
    const QString startSh = noarchDir + QStringLiteral("/start.sh");
    touchFile(startSh, 64);
    const auto linTarget = GogService::findGogLinuxExecutable(linDir.path());
    QCOMPARE(linTarget.executablePath, QDir::cleanPath(startSh));
    QCOMPARE(linTarget.workingDirectory, QDir::cleanPath(noarchDir));
  }

  void testSystemAccentPropagation() {
    QTemporaryDir fakeHome;
    QVERIFY(fakeHome.isValid());
    const QString kdeDir = fakeHome.filePath(QStringLiteral(".config"));
    QVERIFY(QDir().mkpath(kdeDir));
    {
      QFile f(kdeDir + QStringLiteral("/kdeglobals"));
      QVERIFY(f.open(QIODevice::WriteOnly));
      // Bright yellow system accent -> onPrimary must be dark, not white!
      f.write("[Colors:Selection]\nBackgroundNormal=255,240,80\n");
    }

    const QByteArray prevHome = qgetenv("HOME");
    qputenv("HOME", fakeHome.path().toUtf8());
    auto restoreHome = qScopeGuard([&prevHome]() {
      if (prevHome.isNull())
        qunsetenv("HOME");
      else
        qputenv("HOME", prevHome);
    });

    AppSettings settings;
    settings.setThemeMode(0); // Dark
    settings.setAccentColor(QColor(QStringLiteral("#d71920"))); // Red custom
    QCOMPARE(settings.useSystemAccent(), false);
    QCOMPARE(settings.onPrimary(), QColor(QStringLiteral("#ffffff")));
    const QColor redSec = settings.secondaryContainer();

    // Switching to system accent must update accentColor, onPrimary, and secondaryContainer
    settings.setUseSystemAccent(true);
    QCOMPARE(settings.useSystemAccent(), true);
    QCOMPARE(settings.accentColor(), QColor(255, 240, 80));
    QVERIFY2(settings.onPrimary().lightnessF() < 0.3,
             "onPrimary must use dark ink on bright yellow system accent");
    QVERIFY2(settings.secondaryContainer() != redSec,
             "secondaryContainer must derive from system accent, not stale m_accentColor");
  }

  void testEpicJsonManifestBlobDecoding() {
    // ManifestFileVersion "018000000000" -> LE [18, 0, 0, 0] = 18
    // AppID "001002000000" -> LE [1, 2, 0, 0] = 513
    // ChunkFilesize "000004000000000000000000" -> LE [0, 4, 0, ...] = 1024
    // Offset "000000000000" -> 0, Size "000004000000" -> 1024
    const QByteArray json =
        "{"
        "\"ManifestFileVersion\":\"018000000000\","
        "\"bIsFileData\":false,"
        "\"AppID\":\"001002000000\","
        "\"AppNameString\":\"TestBlobApp\","
        "\"BuildVersionString\":\"1.0.0\","
        "\"LaunchExeString\":\"game.exe\","
        "\"ChunkHashList\":{\"00000000000000000000000000000001\":\"001000000000000000000000\"},"
        "\"DataGroupList\":{\"00000000000000000000000000000001\":\"0\"},"
        "\"ChunkFilesizeList\":{\"00000000000000000000000000000001\":\"000004000000000000000000\"},"
        "\"FileManifestList\":[{"
        "\"Filename\":\"game.exe\","
        "\"FileChunkParts\":[{"
        "\"Guid\":\"00000000000000000000000000000001\","
        "\"Offset\":\"000000000000\","
        "\"Size\":\"000004000000\""
        "}]"
        "}]"
        "}";
    EpicManifest m;
    QString err;
    QVERIFY2(EpicManifestParser::parse(json, m, &err), qPrintable(err));
    QCOMPARE(m.featureLevel, 18);
    QCOMPARE(m.appId, static_cast<quint32>(513));
    QCOMPARE(m.chunks.size(), 1);
    QCOMPARE(m.chunks.at(0).hash, static_cast<quint64>(1));
    QCOMPARE(m.chunks.at(0).fileSize, static_cast<qint64>(1024));
    QCOMPARE(m.totalDownloadSize, static_cast<qint64>(1024));
    QCOMPARE(m.totalInstallSize, static_cast<qint64>(1024));
    QCOMPARE(m.files.size(), 1);
    QCOMPARE(m.files.at(0).chunkParts.at(0).offset, static_cast<quint32>(0));
    QCOMPARE(m.files.at(0).chunkParts.at(0).size, static_cast<quint32>(1024));
  }

  void testGogHighFixesAndAccentSettings() {
    // 1. Verify fresh AppSettings defaults: System theme (2) & System Accent (true)
    {
      QTemporaryDir freshSettingsDir;
      QVERIFY(freshSettingsDir.isValid());
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         freshSettingsDir.path());
      QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                         freshSettingsDir.path());
      auto restoreSettingsPath = qScopeGuard([this]() {
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           m_settingsDir.path());
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                           m_settingsDir.path());
      });
      AppSettings freshSettings;
      QCOMPARE(freshSettings.themeMode(), 2);
      QCOMPARE(freshSettings.useSystemAccent(), true);
    }

    // 2. Verify DB allows flipping has_windows 1->0 and is_hidden 1->0
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());
    DatabaseManager db(tmpDir.filePath(QStringLiteral("high_fixes.db")));
    QVERIFY(db.initialize());

    GogLibraryItem item;
    item.gameId = QStringLiteral("777001");
    item.title = QStringLiteral("Linux Native GOG Title");
    item.hasWindowsBuild = true;
    item.hasLinuxBuild = false;
    item.isHidden = true;
    QVERIFY(db.saveGogLibraryItem(item));

    item.hasWindowsBuild = false;
    item.hasLinuxBuild = true;
    item.isHidden = false;
    QVERIFY(db.saveGogLibraryItem(item));

    const auto loaded = db.getGogLibraryItem(QStringLiteral("777001"));
    QVERIFY(loaded.has_value());
    QCOMPARE(loaded->hasWindowsBuild, false);
    QCOMPARE(loaded->hasLinuxBuild, true);
    QCOMPARE(loaded->isHidden, false);

    // 3. Verify GameManager::removeGame deletes gogInstallDir when deleteGameFiles=true
    //    and GameListModel::applyVisibleGamesDiff detects gogStoreUrl updates
    const QByteArray prevDataHome = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", tmpDir.path().toUtf8());
    auto restoreDataHome = qScopeGuard([&prevDataHome]() {
      if (prevDataHome.isNull())
        qunsetenv("XDG_DATA_HOME");
      else
        qputenv("XDG_DATA_HOME", prevDataHome);
    });

    AppSettings settings;
    DownloadManager dlMgr;
    dlMgr.setAppSettings(&settings);
    dlMgr.setDatabaseManager(&db);
    RunnerManager runnerMgr(&db, &settings, &dlMgr);
    PrefixManager prefixMgr(&db, &settings, &runnerMgr);
    SteamGridDbService sgdb(&settings, &dlMgr);
    ControllerManager ctrlMgr(&db, &settings);
    DiagnosticsManager diagMgr(&db, &settings, &runnerMgr, &prefixMgr);
    QVERIFY(QDir().mkpath(AppSettings::toolsDir()));
    {
      QFile dummyWt(AppSettings::toolsDir() + QStringLiteral("/winetricks"));
      QVERIFY(dummyWt.open(QIODevice::WriteOnly | QIODevice::Truncate));
      dummyWt.write("#!/bin/sh\n");
    }
    WinetricksManager wtMgr(&db, &settings, &runnerMgr, &dlMgr);
    LaunchPipeline launchPipe(&db, &settings, &runnerMgr, &prefixMgr, &ctrlMgr,
                              &diagMgr);
    GameManager gameMgr(&db, &settings, &runnerMgr, &prefixMgr, &sgdb,
                        &launchPipe);

    const QString gogDir = tmpDir.filePath(QStringLiteral("GOG_Game_To_Remove"));
    QVERIFY(QDir().mkpath(gogDir));
    const QString gogExe = gogDir + QStringLiteral("/start.sh");
    {
      QFile f(gogExe);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("#!/bin/sh\n");
    }

    const QString gameId = gameMgr.registerGogGame(
        QStringLiteral("777001"), QStringLiteral("Linux Native GOG Title"),
        gogExe, gogDir, QStringLiteral("linux"),
        QStringLiteral("https://www.gog.com/en/game/old_slug"));
    QVERIFY(!gameId.isEmpty());
    QVERIFY(QDir(gogDir).exists());

    // Updating gogStoreUrl via registerGogGame must trigger dataChanged in model diff
    QSignalSpy dataChangedSpy(gameMgr.model(), &QAbstractItemModel::dataChanged);
    gameMgr.registerGogGame(
        QStringLiteral("777001"), QStringLiteral("Linux Native GOG Title"),
        gogExe, gogDir, QStringLiteral("linux"),
        QStringLiteral("https://www.gog.com/en/game/new_slug"));
    QVERIFY(dataChangedSpy.count() >= 1);
    QCOMPARE(gameMgr.model()->data(gameMgr.model()->index(0, 0),
                                   GameListModel::StoreUrlRole)
                 .toString(),
             QStringLiteral("https://www.gog.com/en/game/new_slug"));

    // Uninstall with deleteGameFiles=true must delete gogInstallDir from disk
    QVERIFY(gameMgr.removeGame(gameId, false, true));
    QVERIFY(!QDir(gogDir).exists());

    // 4. Verify GogLibraryView.qml & RemoveGameDialog.qml compile cleanly
    QQmlEngine engine;
    GogService gogSvc(&db, &settings);
    gogSvc.setDownloadManager(&dlMgr);
    gogSvc.setGameManager(&gameMgr);
    EpicService epicSvc(&db, &settings, &runnerMgr, &prefixMgr, &sgdb);
    epicSvc.setDownloadManager(&dlMgr);
    epicSvc.setGameManager(&gameMgr);
    EpicCloudSaveService cloudSvc(&db, &settings, &prefixMgr, &epicSvc);
    UmuIdResolver umu(&db, &settings);
    UiController ui(&db, &settings, &dlMgr, &runnerMgr, &prefixMgr, &wtMgr,
                    &ctrlMgr, &sgdb, &launchPipe, &diagMgr, &gameMgr, &epicSvc,
                    &cloudSvc, &umu);
    ui.setGogService(&gogSvc);
    engine.rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                             &settings);
    engine.rootContext()->setContextProperty(QStringLiteral("uiController"),
                                             &ui);

    QQmlComponent gogViewComp(
        &engine,
        resolveQmlUrl(QStringLiteral("src/qml/pages/GogLibraryView.qml")));
    QVERIFY2(gogViewComp.isReady(), qPrintable(gogViewComp.errorString()));

    QQmlComponent removeDlgComp(
        &engine,
        resolveQmlUrl(QStringLiteral("src/qml/components/RemoveGameDialog.qml")));
    QVERIFY2(removeDlgComp.isReady(), qPrintable(removeDlgComp.errorString()));

    // 5. Verify SettingsPage hides accent pills & shows live swatch dot when useSystemAccent is ON
    QQmlComponent settingsComp(
        &engine,
        resolveQmlUrl(QStringLiteral("src/qml/pages/SettingsPage.qml")));
    QVERIFY2(settingsComp.isReady(), qPrintable(settingsComp.errorString()));
    std::unique_ptr<QObject> settingsObj(settingsComp.create());
    QVERIFY(settingsObj != nullptr);

    auto *accentPillsTile =
        settingsObj->findChild<QQuickItem *>(QStringLiteral("accentPillsTile"));
    auto *swatchDot = settingsObj->findChild<QQuickItem *>(
        QStringLiteral("systemAccentSwatchDot"));
    QVERIFY(accentPillsTile != nullptr);
    QVERIFY(swatchDot != nullptr);

    settings.setUseSystemAccent(true);
    QCoreApplication::processEvents();
    QCOMPARE(accentPillsTile->isVisible(), false);
    QCOMPARE(swatchDot->isVisible(), true);

    settings.setUseSystemAccent(false);
    QCoreApplication::processEvents();
    QCOMPARE(accentPillsTile->isVisible(), true);
    QCOMPARE(swatchDot->isVisible(), false);

    // 6. Verify cleanupCancelledInstallDir removes empty install dir + .installers
    //    but preserves non-empty directories containing user files
    {
      const QString emptyGameDir = tmpDir.filePath(QStringLiteral("Cancelled_Stasis"));
      const QString emptyInstDir = emptyGameDir + QStringLiteral("/.installers");
      QVERIFY(QDir().mkpath(emptyInstDir));
      {
        QFile f(emptyInstDir + QStringLiteral("/setup_stasis-1.bin"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("partial");
      }
      GogService::cleanupCancelledInstallDir(emptyGameDir);
      QVERIFY(!QDir(emptyInstDir).exists());
      QVERIFY(!QDir(emptyGameDir).exists());

      const QString sharedDir = tmpDir.filePath(QStringLiteral("Shared_Folder"));
      const QString sharedInstDir = sharedDir + QStringLiteral("/.installers");
      QVERIFY(QDir().mkpath(sharedInstDir));
      {
        QFile f1(sharedInstDir + QStringLiteral("/setup.exe"));
        QVERIFY(f1.open(QIODevice::WriteOnly));
        f1.write("partial");
        QFile f2(sharedDir + QStringLiteral("/user_file.txt"));
        QVERIFY(f2.open(QIODevice::WriteOnly));
        f2.write("keep");
      }
      GogService::cleanupCancelledInstallDir(sharedDir);
      QVERIFY(!QDir(sharedInstDir).exists());
      QVERIFY(QDir(sharedDir).exists());
      QVERIFY(QFileInfo::exists(sharedDir + QStringLiteral("/user_file.txt")));
    }

    // 7. Verify StoresView.qml (Hold-to-Sign-Out + isAnyModalOpen), StoreGamePage.qml,
    //    and GamePosterCard.qml compile & instantiate cleanly
    {
      QQmlComponent storesComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/StoresView.qml")));
      QVERIFY2(storesComp.isReady(), qPrintable(storesComp.errorString()));
      std::unique_ptr<QObject> storesObj(storesComp.create());
      QVERIFY(storesObj != nullptr);
      QVERIFY(storesObj->findChild<QQuickItem *>(
                  QStringLiteral("storesAccountPill")) != nullptr);
      QVERIFY(storesObj->findChild<QQuickItem *>(
                  QStringLiteral("signOutHoldButton")) != nullptr);

      QVariant modalBefore;
      QVERIFY(QMetaObject::invokeMethod(storesObj.get(), "isAnyModalOpen",
                                        Q_RETURN_ARG(QVariant, modalBefore)));
      QCOMPARE(modalBefore.toBool(), false);

      QQmlComponent storePageComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/pages/StoreGamePage.qml")));
      QVERIFY2(storePageComp.isReady(), qPrintable(storePageComp.errorString()));

      QQmlComponent posterCardComp(
          &engine,
          resolveQmlUrl(QStringLiteral("src/qml/components/GamePosterCard.qml")));
      QVERIFY2(posterCardComp.isReady(),
               qPrintable(posterCardComp.errorString()));
    }
  }
};

QTEST_MAIN(TestTsuki)
#include "test_tsuki.moc"
