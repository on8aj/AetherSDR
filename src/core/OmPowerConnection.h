#pragma once

#include "OmPowerProtocol.h"
#include <QObject>
#include <QTcpSocket>
#include <QTimer>
#include <QElapsedTimer>
#include <optional>

namespace AetherSDR {

// Passive TCP telemetry; no radio keying or automatic command replay.
class OmPowerConnection : public QObject {
    Q_OBJECT
public:
    enum class RadioState { Unknown, Receive, Transmit, Tune };
    enum class Command { PowerOn, PowerOff, Standby, Operate, ResetFault };
    explicit OmPowerConnection(QObject* parent = nullptr);
    bool isConnected() const;
    void connectNetwork(const QString& host, quint16 port = OmPower::kDefaultPort);
    void disconnectNetwork();
    void setAutoReconnect(bool enabled);
    // Caller must refresh authoritative radio state periodically, including RX.
    void setRadioState(RadioState state);
    std::optional<int> rawPower() const;
    std::optional<OmPower::EventKind> lastMode() const { return m_mode; }
    bool modeFresh() const;
    bool faultLatched() const { return m_faultLatched; }
    bool commandAvailable(Command command) const;
    bool sendCommand(Command command);
signals:
    void connected();
    void disconnected();
    void connectionFailed(const QString& error);
    void statusUpdated();
private:
    void startAttempt();
    void scheduleRetry();
    void resetSession();
    void acceptEvent(const OmPower::Event& event);
    static bool fresh(const QElapsedTimer& age, qint64 limit);
    QTcpSocket m_socket;
    QTimer m_retry, m_deadline, m_watchdog;
    QString m_host;
    quint16 m_port = OmPower::kDefaultPort;
    bool m_wanted = false, m_autoReconnect = false;
    RadioState m_radio = RadioState::Unknown;
    QElapsedTimer m_radioAge, m_powerAge, m_modeAge, m_faultAge;
    std::optional<int> m_power;
    std::optional<OmPower::EventKind> m_mode;
    std::optional<int> m_fault;
    bool m_faultLatched = false, m_resetAcknowledged = false;
    bool m_commandPending = false;
};

} // namespace AetherSDR
