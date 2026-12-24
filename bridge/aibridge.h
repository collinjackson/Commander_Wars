#pragma once
// The AI bridge, added in the creedfish-fair branch (not upstream; see CREEDFISH-FAIR.md).
// With CW_BRIDGE=1 the game, once loaded, reads one JSON position per line on stdin, sets it up
// on a GameMap, asks one of Commander Wars' own AIs for its next action and writes that action as
// one JSON line on the file descriptor CW_BRIDGE_FD (default 3). Nothing is performed: the caller
// plays the action in its own referee and sends the next position.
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
public slots:
    void handle(QByteArray line);
    void onAction(spGameAction pAction, bool fromAiPipe);
private:
    QJsonObject decide(const QJsonObject & req);
    QString setup(const QJsonObject & req);
    QJsonObject encode(GameAction* pAction);
    void reply(const QJsonObject & obj);
private:
    spGameMap m_map;
    spGameAction m_got;
    FILE* m_out{nullptr};
};
