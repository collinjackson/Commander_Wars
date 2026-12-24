// The AI bridge, added in the creedfish-fair branch (not upstream). See aibridge.h.
#include "bridge/aibridge.h"

#include <QJsonDocument>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QThread>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <unistd.h>

#include "ai/coreai.h"
#include "awbwReplayReader/awbwdatatypes.h"
#include "coreengine/settings.h"
#include "game/building.h"
#include "game/co.h"
#include "game/gamerules.h"
#include "game/player.h"
#include "game/terrain.h"
#include "game/unit.h"
#include "gameinput/basegameinputif.h"

static AiBridge* s_bridge = nullptr;

bool AiBridge::enabled()
{
    return qEnvironmentVariableIsSet("CW_BRIDGE");
}

void AiBridge::start()
{
    // The AI must run in this process, not in Commander Wars' own AI subprocess.
    Settings::getInstance()->setSpawnAiProcess(false);
    s_bridge = new AiBridge();
    AiBridge* bridge = s_bridge;
    std::thread([bridge]()
    {
        // Let the game finish starting up (its main menu) first: a position handled at once crashed it.
        std::this_thread::sleep_for(std::chrono::milliseconds(qEnvironmentVariableIntValue("CW_BRIDGE_DELAY_MS") > 0 ? qEnvironmentVariableIntValue("CW_BRIDGE_DELAY_MS") : 3000));
        std::string line;
        while (std::getline(std::cin, line))
        {
            QMetaObject::invokeMethod(bridge, "handle", Qt::QueuedConnection, Q_ARG(QByteArray, QByteArray::fromStdString(line)));
        }
        ::_exit(0);
    }).detach();
    std::cerr << "[cw-bridge] ready" << std::endl;
}

AiBridge::AiBridge()
{
    int fd = qEnvironmentVariableIntValue("CW_BRIDGE_FD");
    m_out = fdopen(fd > 0 ? fd : 3, "w");
    if (m_out == nullptr)
    {
        m_out = stderr;
    }
}

void AiBridge::reply(const QJsonObject & obj)
{
    QByteArray out = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    fwrite(out.constData(), 1, out.size(), m_out);
    fputc('\n', m_out);
    fflush(m_out);
}

void AiBridge::handle(QByteArray line)
{
    if (line.trimmed().isEmpty())
    {
        return;
    }
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    QJsonObject out;
    if (!doc.isObject())
    {
        out["error"] = "bad json: " + err.errorString();
    }
    else
    {
        QElapsedTimer t;
        t.start();
        out = decide(doc.object());
        out["ms"] = static_cast<qint64>(t.elapsed());
        out["seq"] = doc.object().value("seq");
    }
    reply(out);
}

void AiBridge::onAction(spGameAction pAction, bool)
{
    if (m_got == nullptr)
    {
        m_got = pAction;
    }
}

static QString unitId(const QString & awbwName)
{
    auto it = AwbwDataTypes::UNIT_ID_ID_MAP.find(awbwName.toLower());
    return it == AwbwDataTypes::UNIT_ID_ID_MAP.end() ? QString() : it->second;
}

static void setUnitStats(Unit* pUnit, const QJsonObject & u)
{
    pUnit->setHp(u.value("hp").toDouble(10));
    pUnit->setFuel(u.value("fuel").toInt(pUnit->getMaxFuel()));
    pUnit->setAmmo1(u.value("ammo").toInt(pUnit->getMaxAmmo1()));
    pUnit->setHasMoved(u.value("moved").toBool(false));
    pUnit->setHidden(u.value("hidden").toBool(false));
}

QString AiBridge::setup(const QJsonObject & req)
{
    QJsonArray tiles = req.value("tiles").toArray();   // rows (y) of AWBW terrain ids (x)
    QVector<QVector<quint32>> ids;
    for (const auto & row : tiles)
    {
        QVector<quint32> r;
        for (const auto & v : row.toArray())
        {
            r.append(static_cast<quint32>(v.toInt()));
        }
        ids.append(r);
    }
    if (ids.isEmpty())
    {
        return "no tiles";
    }
    if (m_map == nullptr)
    {
        m_map = MemoryManagement::create<GameMap>(ids[0].size(), ids.size(), 2);
    }
    m_map->importAWByWebMap(ids, QVector<GameMap::ImporterUnitInfo>(), false);
    QJsonArray players = req.value("players").toArray();
    const qint32 n = players.size();
    // Owners by our player index (the importer gave them by country).
    for (const auto & bv : req.value("buildings").toArray())
    {
        QJsonObject b = bv.toObject();
        Building* pBuilding = m_map->getTerrain(b.value("x").toInt(), b.value("y").toInt())->getBuilding();
        if (pBuilding != nullptr)
        {
            qint32 owner = b.value("owner").toInt(-1);
            pBuilding->setOwner(owner >= 0 && owner < n ? m_map->getPlayer(owner) : nullptr);
        }
    }
    for (qint32 i = m_map->getPlayerCount() - 1; i >= n; --i)
    {
        m_map->removePlayer(i);
    }
    m_map->setCurrentDay(req.value("day").toInt(1));
    m_map->setCurrentPlayer(req.value("current").toInt(0));
    GameRules* pRules = m_map->getGameRules();
    pRules->setFogMode(req.value("fog").toBool() ? GameEnums::Fog_OfWar : GameEnums::Fog_Off);
    pRules->setRandomWeather(false);
    QString weather = req.value("weather").toString("C").toUpper();
    if (pRules->getWeatherCount() > 0)
    {
        pRules->changeWeather(weather == "R" ? "WEATHER_RAIN" : weather == "S" ? "WEATHER_SNOW" : "WEATHER_1SUN", n);
    }
    pRules->setEnableDayToDayCoAbilities(req.value("powers").toBool(true));
    pRules->setNoPower(!req.value("powers").toBool(true));
    pRules->setVictory(false);
    // AWBW's win conditions, so an AI that reads the victory rules (Creedfish's HQ race and
    // proved-loss checks) knows that losing the HQ or every unit loses the game.
    pRules->addVictoryRule("VICTORYRULE_NOHQ");
    pRules->addVictoryRule("VICTORYRULE_NOUNITS");
    pRules->setMoveVision(false);
    pRules->setRankingSystem(false);
    pRules->setParallelCos(false);
    pRules->setDamageFormula(GameEnums::DamageFormula_AdvanceWars1_3);
    pRules->setShipBridges(false);
    pRules->setTransporterRefresh(false);
    pRules->setSpecialDestruction(false);
    pRules->setCoUnits(false);
    // Only actions AWBW has (no CO-unit promotion, tag powers, flares, mines, temporary ports...).
    static const QStringList awbwActions = {"ACTION_WAIT", "ACTION_CAPTURE", "ACTION_LOAD", "ACTION_UNLOAD",
        "ACTION_JOIN", "ACTION_FIRE", "ACTION_MISSILE", "ACTION_SUPPORTSINGLE_REPAIR", "ACTION_SUPPORTALL_RATION",
        "ACTION_STEALTH", "ACTION_UNSTEALTH", "ACTION_BUILD_UNITS", "ACTION_NEXT_PLAYER",
        "ACTION_ACTIVATE_POWER_CO_0", "ACTION_ACTIVATE_SUPERPOWER_CO_0", "ACTION_DELETE_UNIT"};
    QStringList allowed;
    for (const auto & a : pRules->getAllowedActions())
    {
        if (awbwActions.contains(a))
        {
            allowed.append(a);
        }
    }
    pRules->setAllowedActions(allowed);
    pRules->setSingleCo(true);
    pRules->setAiBehaviorMode(static_cast<GameEnums::AiBehavior>(req.value("behavior").toInt(GameEnums::AiBehavior_Counterpoint)));
    // Build list: AWBW's units only, less the banned ones.
    QStringList banned;
    for (const auto & v : req.value("banned").toArray())
    {
        banned.append(v.toString().toLower());
    }
    QStringList buildList;
    for (const auto & kv : AwbwDataTypes::UNIT_ID_ID_MAP)
    {
        if (!banned.contains(kv.first))
        {
            buildList.append(kv.second);
        }
    }
    const double fpb = req.value("funds_per_building").toDouble(1000);
    for (qint32 i = 0; i < n; ++i)
    {
        QJsonObject p = players[i].toObject();
        Player* pPlayer = m_map->getPlayer(i);
        pPlayer->setTeam(p.value("team").toInt(i));
        pPlayer->setFunds(p.value("funds").toInt());
        pPlayer->setFundsModifier(fpb / 1000.0);
        pPlayer->setIsDefeated(p.value("eliminated").toBool(false));
        pPlayer->setBuildList(buildList);
        pPlayer->setBaseGameInput(BaseGameInputIF::createAi(m_map.get(), GameEnums::AiTypes_ProxyAi));
        pPlayer->setCO(p.value("co").toString(), 0);
        CO* pCO = pPlayer->getCO(0);
        if (pCO == nullptr)
        {
            return "unknown CO " + p.value("co").toString();
        }
        double maxPower = p.value("max_power").toDouble(0);
        qint32 stars = pCO->getPowerStars();
        if (stars > 0 && maxPower > 0)
        {
            pCO->setPowerFilled(p.value("power").toDouble(0) / (maxPower / stars));
        }
        QString on = p.value("power_on").toString("N").toUpper();
        pCO->setPowerMode(on == "Y" ? GameEnums::PowerMode_Power : on == "S" ? GameEnums::PowerMode_Superpower : GameEnums::PowerMode_Off);
    }
    for (const auto & uv : req.value("units").toArray())
    {
        QJsonObject u = uv.toObject();
        QString id = unitId(u.value("name").toString());
        qint32 owner = u.value("owner").toInt();
        if (id.isEmpty() || owner < 0 || owner >= n)
        {
            return "unknown unit " + u.value("name").toString();
        }
        qint32 x = u.value("x").toInt();
        qint32 y = u.value("y").toInt();
        Unit* pUnit = m_map->spawnUnit(x, y, id, m_map->getPlayer(owner), 0, true);
        if (pUnit == nullptr)
        {
            return QString("could not place %1 at %2,%3").arg(id).arg(x).arg(y);
        }
        setUnitStats(pUnit, u);
        if (u.contains("capture"))
        {
            pUnit->setCapturePoints(u.value("capture").toInt());
        }
        for (const auto & cv : u.value("cargo").toArray())
        {
            QJsonObject c = cv.toObject();
            Unit* pCargo = pUnit->spawnUnit(unitId(c.value("name").toString()));
            if (pCargo != nullptr)
            {
                setUnitStats(pCargo, c);
            }
        }
    }
    return QString();
}

QJsonObject AiBridge::decide(const QJsonObject & req)
{
    QJsonObject out;
    QString err = setup(req);
    if (!err.isEmpty())
    {
        out["error"] = err;
        return out;
    }
    Player* pPlayer = m_map->getCurrentPlayer();
    auto type = static_cast<GameEnums::AiTypes>(req.value("ai").toInt(GameEnums::AiTypes_Normal));
    spBaseGameInputIF pInput = BaseGameInputIF::createAi(m_map.get(), type);
    CoreAI* pAi = dynamic_cast<CoreAI*>(pInput.get());
    if (pAi == nullptr)
    {
        out["error"] = "ai type is not a CoreAI";
        return out;
    }
    pPlayer->setBaseGameInput(pInput);
    pAi->resetMoveMap();
    pAi->onGameStart();
    m_got.reset();
    connect(pAi, &CoreAI::sigPerformAction, this, &AiBridge::onAction, Qt::DirectConnection);
    // A whole-turn planner (Creedfish) may spend a few process() calls on start-of-day steps first.
    const qint32 tries = qEnvironmentVariableIntValue("CW_BRIDGE_TRIES") > 0 ? qEnvironmentVariableIntValue("CW_BRIDGE_TRIES") : 4;
    for (qint32 i = 0; i < tries && m_got == nullptr; ++i)
    {
        pAi->process();
    }
    if (m_got == nullptr)
    {
        out["error"] = "ai gave no action";
    }
    else
    {
        out["action"] = encode(m_got.get());
        // CW_BRIDGE_BATCH_BUILDS=1: a build has no luck, so play it here (unit placed, done, funds
        // paid) and ask the same AI object for its next action, until a non-build. "actions" then
        // holds the whole run (the first is "action"). A whole-turn planner (Creedfish) keeps its
        // build queue between process() calls; asked afresh, it re-solves production per build.
        if (qEnvironmentVariableIsSet("CW_BRIDGE_BATCH_BUILDS") && m_got->getActionID() == "ACTION_BUILD_UNITS")
        {
            QJsonArray all{out["action"]};
            for (qint32 n = 0; n < 40 && m_got != nullptr && m_got->getActionID() == "ACTION_BUILD_UNITS"; ++n)
            {
                QPoint t = m_got->getTarget();
                m_got->startReading();
                QString unitID = m_got->readDataString();
                qint32 cost = m_got->getCosts();
                Unit* pUnit = m_map->spawnUnit(t.x(), t.y(), unitID, pPlayer, 0, true);
                if (pUnit == nullptr)
                {
                    break;
                }
                pUnit->setHasMoved(true);
                pPlayer->setFunds(pPlayer->getFunds() - cost);
                m_got.reset();
                for (qint32 i = 0; i < tries && m_got == nullptr; ++i)
                {
                    pAi->process();
                }
                if (m_got != nullptr)
                {
                    all.append(encode(m_got.get()));
                }
            }
            out["actions"] = all;
        }
    }
    disconnect(pAi, &CoreAI::sigPerformAction, this, &AiBridge::onAction);
    pPlayer->setBaseGameInput(BaseGameInputIF::createAi(m_map.get(), GameEnums::AiTypes_ProxyAi));
    m_got.reset();
    return out;
}

QJsonObject AiBridge::encode(GameAction* pAction)
{
    QJsonObject o;
    const QString id = pAction->getActionID();
    o["id"] = id;
    QPoint t = pAction->getTarget();
    o["target"] = QJsonArray{t.x(), t.y()};
    QJsonArray path;
    for (const auto & p : pAction->getMovePath())
    {
        path.append(QJsonArray{p.x(), p.y()});
    }
    o["path"] = path;
    o["costs"] = pAction->getCosts();
    pAction->startReading();
    if (id == "ACTION_FIRE" || id == "ACTION_MISSILE" || id == "ACTION_SUPPORTSINGLE_REPAIR" ||
        id == "ACTION_SUPPORTSINGLE_SUPPLY" || id == "ACTION_SUPPORTSINGLE_FREEREPAIR")
    {
        qint32 x = pAction->readDataInt32();
        qint32 y = pAction->readDataInt32();
        o["at"] = QJsonArray{x, y};
    }
    else if (id == "ACTION_BUILD_UNITS")
    {
        o["unit"] = pAction->readDataString();
    }
    else if (id == "ACTION_UNLOAD")
    {
        QJsonArray drops;
        for (qint32 i = 0; i < 4; ++i)
        {
            QString s = pAction->readDataString();
            if (s.isEmpty() || s == "ACTION_WAIT")
            {
                break;
            }
            qint32 x = pAction->readDataInt32();
            qint32 y = pAction->readDataInt32();
            drops.append(QJsonObject{{"index", s.toInt()}, {"to", QJsonArray{x, y}}});
        }
        o["drops"] = drops;
    }
    return o;
}
