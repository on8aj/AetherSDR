#include "core/OmPowerConnection.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QThread>
#include <cstdio>

using AetherSDR::OmPowerConnection;
using Radio = OmPowerConnection::RadioState;
using Cmd = OmPowerConnection::Command;
using Kind = AetherSDR::OmPower::EventKind;

namespace {
int failures = 0;
void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) ++failures;
}
template<class Predicate> bool until(Predicate predicate, int ms = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < ms) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return predicate();
}
void pump(int ms)
{
    until([] { return false; }, ms);
}
bool allBlocked(OmPowerConnection& connection)
{
    for (auto cmd : {Cmd::PowerOn, Cmd::PowerOff, Cmd::Standby, Cmd::Operate, Cmd::ResetFault}) {
        if (connection.commandAvailable(cmd) || connection.sendCommand(cmd)) return false;
    }
    return true;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 1;
    OmPowerConnection connection;
    connection.setAutoReconnect(true);
    connection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
    if (!until([&] { return connection.isConnected() && server.hasPendingConnections(); })) return 1;
    auto* peer = server.nextPendingConnection();
    peer->write(QByteArray::fromHex("805330")); // zero power, standby-ready, zero fault
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Decode telemetry");
    check(allBlocked(connection), "Unknown radio state blocks all commands");
    connection.setRadioState(Radio::Transmit);
    check(allBlocked(connection), "TX blocks all commands");
    connection.setRadioState(Radio::Tune);
    check(allBlocked(connection), "Tune blocks all commands");
    pump(50);
    check(peer->bytesAvailable() == 0, "No blocked command reached wire");
    connection.setRadioState(Radio::Receive);
    check(connection.commandAvailable(Cmd::Operate), "Fresh RX and standby allow operate");
    check(!connection.commandAvailable(Cmd::PowerOn), "Power-on cannot be inferred from silence");
    peer->write(QByteArray::fromHex("3130"));
    check(until([&] { return connection.faultLatched(); }), "Nonzero fault latched");
    check(!connection.commandAvailable(Cmd::Operate), "Zero sample does not clear latched fault");
    check(connection.sendCommand(Cmd::ResetFault), "Explicit reset permitted in RX");
    check(until([&] { return peer->bytesAvailable() == 1; }) && peer->readAll() == "R", "Exactly one reset byte");
    check(allBlocked(connection), "Pending command prevents further writes");
    connection.setRadioState(Radio::Transmit);
    peer->abort();
    check(until([&] { return !connection.isConnected(); }), "Disconnect detected");
    check(!connection.rawPower() && !connection.lastMode() && allBlocked(connection), "Disconnect invalidates state");
    check(until([&] { return server.hasPendingConnections() && connection.isConnected(); }, 5000), "Automatic reconnect");
    auto* second = server.nextPendingConnection();
    pump(100);
    check(second->bytesAvailable() == 0 && allBlocked(connection), "Reconnect does not replay commands");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Fresh telemetry after reconnect");
    connection.setRadioState(Radio::Receive);
    check(connection.commandAvailable(Cmd::Standby), "Explicit fresh RX permits standby");
    pump(2100);
    check(!connection.rawPower() && allBlocked(connection), "Expired telemetry and radio state block commands");
    connection.disconnectNetwork();
    return failures == 0 ? 0 : 1;
}
