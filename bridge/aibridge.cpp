// The AI bridge, added in the creedfish-fair branch (not upstream). See aibridge.h.
#include "bridge/aibridge.h"

#include <QJsonDocument>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QThread>
#include <set>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <unistd.h>
#include <cstdlib>
#include <cstring>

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

#ifdef CREEDFISH_SEALED
// The sealed front end (creedfish-glue, a static library): one observation in, one strict action out.
// It calls back into the bridge (sealedAsk) for Commander Wars' own action.
extern "C" char* cfg_decide(const char* obs, char* (*ask)(const char*), void (*freeFn)(char*), long long ai, long long behavior);
extern "C" void cfg_free(char* p);

static char* sealedAsk(const char* pos)
{
    QJsonDocument doc = QJsonDocument::fromJson(QByteArray(pos));
    QJsonObject out = s_bridge->decideForGlue(doc.object());
    QByteArray b = QJsonDocument(out).toJson(QJsonDocument::Compact);
    return strdup(b.constData());
}

static void sealedFree(char* p)
{
    free(p);
}
#endif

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

QJsonObject AiBridge::decideForGlue(const QJsonObject & req)
{
    return decide(req);
}

void AiBridge::handle(QByteArray line)
{
    if (line.trimmed().isEmpty())
    {
        return;
    }
#ifdef CREEDFISH_SEALED
    if (qEnvironmentVariableIsSet("CW_BRIDGE_SEALED"))
    {
        const long long ai = qEnvironmentVariableIsSet("CW_AI") ? qEnvironmentVariableIntValue("CW_AI") : -4;   // Creedfish
        const long long behavior = qEnvironmentVariableIsSet("CW_BEHAVIOR") ? qEnvironmentVariableIntValue("CW_BEHAVIOR") : 1;
        char* r = cfg_decide(line.constData(), &sealedAsk, &sealedFree, ai, behavior);
        fputs(r, m_out);
        fputc('\n', m_out);
        fflush(m_out);
        cfg_free(r);
        return;
    }
#endif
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
        if (u.contains("uid"))
        {
            m_byUid[u.value("uid").toInt()] = pUnit->getSharedPtrFromWeak<Unit>();
        }
        for (const auto & cv : u.value("cargo").toArray())
        {
            QJsonObject c = cv.toObject();
            Unit* pCargo = pUnit->spawnUnit(unitId(c.value("name").toString()));
            if (pCargo != nullptr)
            {
                setUnitStats(pCargo, c);
                if (c.contains("uid"))
                {
                    m_byUid[c.value("uid").toInt()] = pCargo->getSharedPtrFromWeak<Unit>();
                }
            }
        }
    }
    return QString();
}

// CW_BRIDGE_KEEP: bring the live map to the new position without recreating it. Units keep their
// Commander Wars ids (an AI's turn plan refers to them); a unit is matched by its AWBW id, else by
// tile, type and owner (a unit this bridge placed for a batched build), else spawned.
QString AiBridge::sync(const QJsonObject & req)
{
    QJsonArray players = req.value("players").toArray();
    const qint32 n = players.size();
    if (n != m_map->getPlayerCount())
    {
        return "player count changed";
    }
    for (const auto & bv : req.value("buildings").toArray())
    {
        QJsonObject b = bv.toObject();
        Building* pBuilding = m_map->getTerrain(b.value("x").toInt(), b.value("y").toInt())->getBuilding();
        if (pBuilding != nullptr)
        {
            qint32 owner = b.value("owner").toInt(-1);
            Player* pOwner = owner >= 0 && owner < n ? m_map->getPlayer(owner) : nullptr;
            if (pBuilding->getOwner() != pOwner)
            {
                pBuilding->setOwner(pOwner);
            }
        }
    }
    m_map->setCurrentDay(req.value("day").toInt(1));
    m_map->setCurrentPlayer(req.value("current").toInt(0));
    GameRules* pRules = m_map->getGameRules();
    QString weather = req.value("weather").toString("C").toUpper();
    if (pRules->getWeatherCount() > 0)
    {
        pRules->changeWeather(weather == "R" ? "WEATHER_RAIN" : weather == "S" ? "WEATHER_SNOW" : "WEATHER_1SUN", n);
    }
    for (qint32 i = 0; i < n; ++i)
    {
        QJsonObject p = players[i].toObject();
        Player* pPlayer = m_map->getPlayer(i);
        pPlayer->setFunds(p.value("funds").toInt());
        pPlayer->setIsDefeated(p.value("eliminated").toBool(false));
        CO* pCO = pPlayer->getCO(0);
        if (pCO != nullptr)
        {
            double maxPower = p.value("max_power").toDouble(0);
            qint32 stars = pCO->getPowerStars();
            if (stars > 0 && maxPower > 0)
            {
                pCO->setPowerFilled(p.value("power").toDouble(0) / (maxPower / stars));
            }
            QString on = p.value("power_on").toString("N").toUpper();
            pCO->setPowerMode(on == "Y" ? GameEnums::PowerMode_Power : on == "S" ? GameEnums::PowerMode_Superpower : GameEnums::PowerMode_Off);
        }
    }
    // Every unit now on the map or in a transport, held so detaching one doesn't free it.
    std::vector<spUnit> live;
    for (qint32 x = 0; x < m_map->getMapWidth(); ++x)
    {
        for (qint32 y = 0; y < m_map->getMapHeight(); ++y)
        {
            Unit* pUnit = m_map->getTerrain(x, y)->getUnit();
            if (pUnit != nullptr)
            {
                live.push_back(pUnit->getSharedPtrFromWeak<Unit>());
                for (qint32 k = 0; k < pUnit->getLoadedUnitCount(); ++k)
                {
                    live.push_back(pUnit->getLoadedUnit(k)->getSharedPtrFromWeak<Unit>());
                }
            }
        }
    }
    std::map<Unit*, qint32> uidOf;
    for (const auto & [uid, sp] : m_byUid)
    {
        uidOf[sp.get()] = uid;
    }
    std::map<qint32, spUnit> byUid;
    std::set<Unit*> used;
    QJsonArray units = req.value("units").toArray();
    std::vector<spUnit> placed(units.size());
    std::vector<std::vector<spUnit>> cargo(units.size());
    auto match = [&](const QJsonObject & u, qint32 x, qint32 y, bool onMap) -> spUnit
    {
        const QString id = unitId(u.value("name").toString());
        const qint32 owner = u.value("owner").toInt();
        if (u.contains("uid"))
        {
            auto it = m_byUid.find(u.value("uid").toInt());
            if (it != m_byUid.end() && !used.contains(it->second.get()) && it->second->getUnitID() == id)
            {
                return it->second;
            }
        }
        if (onMap)
        {
            for (const auto & sp : live)
            {
                if (!used.contains(sp.get()) && !uidOf.contains(sp.get()) && sp->getTerrain() != nullptr &&
                    sp->Unit::getX() == x && sp->Unit::getY() == y && sp->getUnitID() == id &&
                    sp->getOwner() == m_map->getPlayer(owner))
                {
                    return sp;
                }
            }
        }
        return spUnit();
    };
    for (qint32 i = 0; i < units.size(); ++i)
    {
        QJsonObject u = units[i].toObject();
        spUnit sp = match(u, u.value("x").toInt(), u.value("y").toInt(), true);
        if (sp != nullptr)
        {
            used.insert(sp.get());
            placed[i] = sp;
        }
        QJsonArray cs = u.value("cargo").toArray();
        cargo[i].resize(cs.size());
        for (qint32 k = 0; k < cs.size(); ++k)
        {
            QJsonObject c = cs[k].toObject();
            c["owner"] = u.value("owner");
            spUnit cp = match(c, -1, -1, false);
            if (cp != nullptr)
            {
                used.insert(cp.get());
                cargo[i][k] = cp;
            }
        }
    }
    // Detach every unit whose tile or transport changes, and remove the ones that are gone.
    for (qint32 i = 0; i < units.size(); ++i)
    {
        QJsonObject u = units[i].toObject();
        Unit* pUnit = placed[i].get();
        if (pUnit != nullptr && (pUnit->getTerrain() == nullptr ||
                                 pUnit->Unit::getX() != u.value("x").toInt() || pUnit->Unit::getY() != u.value("y").toInt()))
        {
            if (pUnit->getTerrain() != nullptr)
            {
                pUnit->getTerrain()->setUnit(spUnit());
            }
        }
    }
    for (const auto & sp : live)
    {
        if (!used.contains(sp.get()) && sp->getTerrain() != nullptr)
        {
            sp->getTerrain()->setUnit(spUnit());
        }
    }
    for (const auto & sp : live)
    {
        // Empty transports whose cargo will be loaded again below.
        while (sp->getLoadedUnitCount() > 0)
        {
            sp->unloadUnitAtIndex(0, QPoint(-1, -1));
        }
    }
    for (const auto & sp : live)
    {
        if (!used.contains(sp.get()) && sp->getTerrain() != nullptr)
        {
            sp->getTerrain()->setUnit(spUnit());
        }
    }
    // Place, spawn and set stats.
    for (qint32 i = 0; i < units.size(); ++i)
    {
        QJsonObject u = units[i].toObject();
        const qint32 x = u.value("x").toInt();
        const qint32 y = u.value("y").toInt();
        const qint32 owner = u.value("owner").toInt();
        if (owner < 0 || owner >= n)
        {
            return "bad owner";
        }
        if (placed[i] == nullptr)
        {
            const QString id = unitId(u.value("name").toString());
            Unit* pNew = m_map->spawnUnit(x, y, id, m_map->getPlayer(owner), 0, true);
            if (pNew == nullptr)
            {
                return QString("could not place %1 at %2,%3").arg(id).arg(x).arg(y);
            }
            placed[i] = pNew->getSharedPtrFromWeak<Unit>();
        }
        else if (placed[i]->getTerrain() == nullptr)
        {
            m_map->getTerrain(x, y)->setUnit(placed[i]);
        }
        Unit* pUnit = placed[i].get();
        setUnitStats(pUnit, u);
        pUnit->setCapturePoints(u.value("capture").toInt(0), false);
        if (u.contains("uid"))
        {
            byUid[u.value("uid").toInt()] = placed[i];
        }
        QJsonArray cs = u.value("cargo").toArray();
        for (qint32 k = 0; k < cs.size(); ++k)
        {
            QJsonObject c = cs[k].toObject();
            Unit* pCargo = nullptr;
            if (cargo[i][k] != nullptr)
            {
                pUnit->loadUnit(cargo[i][k].get());
                pCargo = cargo[i][k].get();
            }
            else
            {
                pCargo = pUnit->spawnUnit(unitId(c.value("name").toString()));
            }
            if (pCargo != nullptr)
            {
                setUnitStats(pCargo, c);
                if (c.contains("uid"))
                {
                    byUid[c.value("uid").toInt()] = pCargo->getSharedPtrFromWeak<Unit>();
                }
            }
        }
    }
    m_byUid = std::move(byUid);
    return QString();
}

QJsonObject AiBridge::decide(const QJsonObject & req)
{
    QJsonObject out;
    const bool keep = qEnvironmentVariableIsSet("CW_BRIDGE_KEEP") && req.contains("game");
    const QString game = req.value("game").toVariant().toString();
    QString err;
    bool synced = false;
    if (keep && m_map != nullptr && game == m_game &&
        req.value("tiles").toArray().size() == m_map->getMapHeight())
    {
        err = sync(req);
        synced = err.isEmpty();
        if (!synced)
        {
            std::cerr << "[cw-bridge] sync failed (" << err.toStdString() << "): setting the position up again" << std::endl;
        }
    }
    if (!synced)
    {
        m_ais.clear();
        m_byUid.clear();
        if (keep)
        {
            m_map.reset();   // a fresh map: units from an earlier game must not linger
        }
        m_game = game;
        err = setup(req);
    }
    if (!err.isEmpty() && !synced)
    {
        out["error"] = err;
        return out;
    }
    out["synced"] = synced;
    Player* pPlayer = m_map->getCurrentPlayer();
    auto type = static_cast<GameEnums::AiTypes>(req.value("ai").toInt(GameEnums::AiTypes_Normal));
    const qint32 me = req.value("current").toInt(0);
    spBaseGameInputIF pInput;
    if (keep && m_ais.contains(me))
    {
        pInput = m_ais[me];
    }
    else
    {
        pInput = BaseGameInputIF::createAi(m_map.get(), type);
    }
    CoreAI* pAi = dynamic_cast<CoreAI*>(pInput.get());
    if (pAi == nullptr)
    {
        out["error"] = "ai type is not a CoreAI";
        return out;
    }
    pPlayer->setBaseGameInput(pInput);
    if (!keep || !m_ais.contains(me))
    {
        pAi->resetMoveMap();
        pAi->onGameStart();
        if (keep)
        {
            m_ais[me] = pInput;
        }
    }
    else
    {
        pAi->resetMoveMap();
    }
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
    if (!keep)
    {
        pPlayer->setBaseGameInput(BaseGameInputIF::createAi(m_map.get(), GameEnums::AiTypes_ProxyAi));
    }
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
