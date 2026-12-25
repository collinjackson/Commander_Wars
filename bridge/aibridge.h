#pragma once
// The AI bridge, added in the creedfish-fair branch (not upstream; see CREEDFISH-FAIR.md).
// With CW_BRIDGE=1 the game, once loaded, reads one JSON position per line on stdin, sets it up
// on a GameMap, asks one of Commander Wars' own AIs for its next action and writes that action as
// one JSON line on the file descriptor CW_BRIDGE_FD (default 3). Nothing is performed: the caller
// plays the action in its own referee and sends the next position.
// With CW_BRIDGE_KEEP=1 the map and one AI per player live for the whole game (positions carry a
// "game" key and AWBW unit ids, "uid"): each new position is synced into the live map, so the AI keeps
// its turn plan and its memory between turns, as in a real Commander Wars game.
#include <map>
#include "gameinput/basegameinputif.h"
#include <QObject>
#include <QJsonObject>
#include <QByteArray>
#include <cstdio>

#include "game/gamemap.h"
#include "game/gameaction.h"

class AiBridge final : public QObject
{
    Q_OBJECT
public:
    static bool enabled();
    static void start();
    explicit AiBridge();
    QJsonObject decideForGlue(const QJsonObject & req);
public slots:
    void handle(QByteArray line);
    void onAction(spGameAction pAction, bool fromAiPipe);
private:
    QJsonObject decide(const QJsonObject & req);
    QString setup(const QJsonObject & req);
    QString sync(const QJsonObject & req);
    QString setGlobals(const QJsonObject & req);
    void setPlayers(const QJsonObject & req);
    QJsonObject encode(GameAction* pAction);
    void reply(const QJsonObject & obj);
private:
    spGameMap m_map;
    // CW_BRIDGE_KEEP: the live game, its AIs (by player index) and the CW unit of each AWBW unit id.
    QString m_game;
    std::map<qint32, spBaseGameInputIF> m_ais;
    std::map<qint32, spUnit> m_byUid;
    spGameAction m_got;
    FILE* m_out{nullptr};
};
