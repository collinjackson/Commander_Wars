#include <QObject>
#include <QProcess>
#include <QDir>
#ifdef GRAPHICSUPPORT
#include <QApplication>
#else
#include <QCoreApplication>
#endif
#include <QFile>

#include "coreengine/mainapp.h"
#include "coreengine/userdata.h"
#include "coreengine/gameconsole.h"

#include "coreengine/metatyperegister.h"
#include "coreengine/globalutils.h"
#include "coreengine/gameversion.h"

#ifdef UPDATESUPPORT
#include "updater/gameupdater.h"
#endif

#include <cstring>
#include <unistd.h>

int main(qint32 argc, char* argv[])
{
    // creedfish-fair: `commander_wars stdio` is the Arena's sealed `bot stdio` contract (see
    // CREEDFISH-FAIR.md): headless, the AI bridge in sealed mode, and the real stdout kept for the
    // one reply line per observation (everything else the game prints goes to stderr).
    static char* sealedArgv[] = {nullptr, const_cast<char*>("--noUi"), const_cast<char*>("--noAudio"),
                                 const_cast<char*>("--mods"), const_cast<char*>("mods/awds_unit"), nullptr};
    if (argc >= 2 && std::strcmp(argv[1], "stdio") == 0)
    {
        const int replyFd = dup(1);
        dup2(2, 1);
        qputenv("CW_BRIDGE", "1");
        qputenv("CW_BRIDGE_SEALED", "1");
        qputenv("CW_BRIDGE_FD", QByteArray::number(replyFd));
        qputenv("CW_BRIDGE_KEEP", "1");
        qputenv("CW_BRIDGE_BATCH_BUILDS", "1");
        if (!qEnvironmentVariableIsSet("CW_BRIDGE_TRIES"))
            qputenv("CW_BRIDGE_TRIES", "64");
        if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
            qputenv("QT_QPA_PLATFORM", "offscreen");
        // The settings measured for the sealed pilot machine (2 vCPU, 120 s a decision): see CREEDFISH-FAIR.md.
        const char* const sealedDefaults[][2] = {{"CREEDFISH_WORK_SCALE", "0.1"}, {"CREEDFISH_PROD_HORIZON", "8"},
                                                 {"CREEDFISH_BUILD_DEADLINE_MS", "90000"},
                                                 {"COW_UNIFIED_THREADS", "2"}};
        for (const auto & kv : sealedDefaults)
        {
            if (!qEnvironmentVariableIsSet(kv[0]))
                qputenv(kv[0], kv[1]);
        }
        sealedArgv[0] = argv[0];
        argv = sealedArgv;
        argc = 5;
    }
    if (!qputenv("QV4_JIT_CALL_THRESHOLD", "1") ||
        !qputenv("QV4_GC_TIMELIMIT", "20"))
    {
        qWarning("Failed to set QV4_JIT_CALL_THRESHOLD or QV4_GC_TIMELIMIT environment variable");
    }


#ifdef GRAPHICSUPPORT
    QApplication app(argc, argv);
#else
    QCoreApplication app(argc, argv);
#endif
    GlobalUtils::setup();
    app.setApplicationName("Commander Wars");
    app.setApplicationVersion(GameVersion().toString());
    // PulseAudio/PipeWire otherwise default to the executable name (e.g. "commander_wars") in the volume mixer
    const QByteArray appName = QCoreApplication::applicationName().toUtf8();
    qputenv("PULSE_PROP_application.name", appName);
    qputenv("PULSE_PROP_application.icon_name", QByteArrayLiteral("commander_wars"));
    QThread::currentThread()->setPriority(QThread::Priority::NormalPriority);
    Mainapp window;
    window.setTitle("Commander Wars");
    {
        Settings* pSettings = Settings::getInstance();
        auto & parser = window.getParser();
        parser.parseArgsPhaseOne(app);
        GameConsole::getInstance();
        pSettings->setup();
        Settings::getInstance()->loadSettings();
        parser.parseArgsPhaseTwo();
    }
    window.createBaseDirs();

    // start crash report handler
    MetaTypeRegister::registerInterfaceData();
    /*************************************************************************************************/
    // show window according to window mode
    window.setPosition(Settings::getInstance()->getX(), Settings::getInstance()->getY());
    if (Settings::getInstance()->getSmallScreenDevice())
    {
        // force a resolution reset
        window.changeScreenMode(Settings::ScreenModes::FullScreen);
    }
    else
    {
        // show as normal borderless
        window.changeScreenMode(window.getScreenMode());
    }
    window.setBrightness(Settings::getInstance()->getBrightness());
    window.setGamma(Settings::getInstance()->getGamma());
    if (window.getScreenMode() != Settings::ScreenModes::Window)
    {
        window.setPosition(Settings::getInstance()->getX(), Settings::getInstance()->getY());
    }
#ifdef GRAPHICSUPPORT
    if (window.getNoUi())
    {
        window.launchGame();
    }
#else
    window.launchGame();
#endif
    qint32 returncode = app.exec();
    /*************************************************************************************************/
    // shutting down
    bool slave = window.getSlave();
    Settings::getInstance()->setX(window.x());
    Settings::getInstance()->setY(window.y());
    window.setShuttingDown(true);
    Userdata::getInstance()->release();
    CONSOLE_PRINT("Saving settings", GameConsole::eDEBUG);
    Settings::getInstance()->saveSettings();
    // give os time to save the settings
    for (qint32 i = 0; i < 150; ++i)
    {
        QCoreApplication::processEvents(QEventLoop::ProcessEventsFlag::AllEvents, 5);
        QThread::currentThread()->msleep(1);
    }
    CONSOLE_PRINT("Shutting down main window", GameConsole::eDEBUG);
    window.shutdown();
    Settings::getInstance()->clearTemp();
    // give os time to save the settings
    for (qint32 i = 0; i < 150; ++i)
    {
        QCoreApplication::processEvents(QEventLoop::ProcessEventsFlag::AllEvents, 5);
        QThread::currentThread()->msleep(1);
    }
    CONSOLE_PRINT("Remaing allocated objects: " + QString::number(MemoryManagement::getObjectCounter()), GameConsole::eDEBUG);
    if (!slave)
    {
        if (returncode == 1)
        {
#ifdef Q_OS_ANDROID
            CONSOLE_PRINT("No automatic restart on android", GameConsole::eDEBUG);
#else
            CONSOLE_PRINT("Restarting application", GameConsole::eDEBUG);
            QProcess::startDetached(QCoreApplication::applicationFilePath(), Mainapp::getRestartArgv());
#endif
        }
#ifdef UPDATESUPPORT
        else if (returncode == 2)
        {
#ifdef Q_OS_ANDROID
            CONSOLE_PRINT("No update support on android", GameConsole::eDEBUG);
#else
            GameUpdater::launchPatcher();
#endif
        }
        else if (returncode == 3)
        {
#ifdef Q_OS_ANDROID
            CONSOLE_PRINT("No update support on android", GameConsole::eDEBUG);
#else
            GameUpdater::launchApplication();
#endif
        }
#endif
    }
    return returncode;
}
/**
 * @mainpage Commander Wars
 * The project is separated in three parts.
 * - The core engine written in C++ using oxygine as a render and input engine 
 * and qt as an interpreter, language support etc. framework
 * - The resources folder containing the javascript default data 
 * and images and sounds or music
 * - The mods folder containing mods for the core engine
 * 
 * Consult the <a href="https://github.com/Robosturm/Commander_Wars">Github page</a>  for bug reports, feedback and 
 * feature requests.
 * 
 * The releases page of the game can be found <a href="https://github.com/Robosturm/Commander_Wars/releases"> here </a>
 * 
 * Refer to the <a href ="https://github.com/Robosturm/Commander_Wars/wiki"> wiki page </a> for more information about the game and it's features
 * 
 * Consult the <a href="https://www.commanderwars.com/wiki/Main_Page"> Website</a> where you can read scripting tutorials and browse content created by the community
 * 
 * Join the <a href="https://discord.gg/WKXFcXPmxz">Discord Server </a> to discuss the game, and get more scripting help.
 * 
 */