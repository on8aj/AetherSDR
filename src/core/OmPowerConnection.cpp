#include "OmPowerConnection.h"

namespace AetherSDR {
using Kind = OmPower::EventKind;

OmPowerConnection::OmPowerConnection(QObject* parent) : QObject(parent)
{
    m_socket.setReadBufferSize(65536);
    m_retry.setSingleShot(true);
    m_deadline.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &OmPowerConnection::startAttempt);
    connect(&m_deadline, &QTimer::timeout, this, [this] {
        if (isConnected() || !m_wanted) return;
        m_socket.abort();
        emit connectionFailed(QStringLiteral("Connection timeout"));
        scheduleRetry();
    });
    connect(&m_socket, &QTcpSocket::connected, this, [this] {
        m_deadline.stop();
        m_retry.stop();
        resetSession();
        emit connected();
    });
    connect(&m_socket, &QTcpSocket::disconnected, this, [this] {
        m_deadline.stop();
        resetSession();
        emit disconnected();
        scheduleRetry();
    });
    connect(&m_socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        m_deadline.stop();
        if (!m_wanted) return;
        resetSession();
        emit connectionFailed(m_socket.errorString());
        scheduleRetry();
    });
    connect(&m_socket, &QTcpSocket::readyRead, this, [this] {
        const auto bytes = m_socket.readAll();
        for (const unsigned char byte : bytes) {
            if (const auto event = OmPower::decodeByte(byte)) acceptEvent(*event);
        }
        emit statusUpdated();
    });
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        if (isConnected()) emit statusUpdated();
    });
    m_watchdog.start(200);
}

bool OmPowerConnection::fresh(const QElapsedTimer& age, qint64 limit)
{
    return age.isValid() && age.elapsed() <= limit;
}

bool OmPowerConnection::isConnected() const
{
    return m_socket.state() == QAbstractSocket::ConnectedState;
}

void OmPowerConnection::connectNetwork(const QString& host, quint16 port)
{
    disconnectNetwork();
    m_host = host.trimmed();
    m_port = port;
    if (m_host.isEmpty() || !port) {
        emit connectionFailed(QStringLiteral("Invalid endpoint"));
        return;
    }
    m_wanted = true;
    startAttempt();
}

void OmPowerConnection::startAttempt()
{
    if (!m_wanted || m_socket.state() != QAbstractSocket::UnconnectedState) return;
    m_deadline.start(5000);
    m_socket.connectToHost(m_host, m_port);
}

void OmPowerConnection::disconnectNetwork()
{
    m_wanted = false;
    m_retry.stop();
    m_deadline.stop();
    m_socket.abort();
    resetSession();
}

void OmPowerConnection::setAutoReconnect(bool enabled)
{
    m_autoReconnect = enabled;
    if (!enabled) m_retry.stop();
    else scheduleRetry();
}

void OmPowerConnection::scheduleRetry()
{
    if (m_wanted && m_autoReconnect && !m_retry.isActive()) m_retry.start(3000);
}

void OmPowerConnection::resetSession()
{
    m_radio = RadioState::Unknown;
    m_radioAge.invalidate();
    m_power.reset(); m_powerAge.invalidate();
    m_mode.reset(); m_modeAge.invalidate();
    m_fault.reset(); m_faultAge.invalidate();
    // Preserve a known fault across reconnection; silence is not clearance.
    m_resetAcknowledged = false;
    m_commandPending = false;
    emit statusUpdated();
}

void OmPowerConnection::setRadioState(RadioState state)
{
    m_radio = state;
    m_radioAge.start();
    emit statusUpdated();
}

std::optional<int> OmPowerConnection::rawPower() const
{
    return isConnected() && fresh(m_powerAge, 2000) ? m_power : std::nullopt;
}

bool OmPowerConnection::modeFresh() const
{
    return isConnected() && m_mode.has_value() && fresh(m_modeAge, 10000);
}

void OmPowerConnection::acceptEvent(const OmPower::Event& event)
{
    switch (event.kind) {
    case Kind::PowerSample:
        m_power = event.value;
        m_powerAge.start();
        break;
    case Kind::WarmingUp: case Kind::StandbyUnavailable: case Kind::StandbyReady:
    case Kind::Operate: case Kind::FatalFault:
        m_mode = event.kind;
        m_modeAge.start();
        if (event.kind == Kind::FatalFault) {
            m_faultLatched = true;
            m_resetAcknowledged = false;
        }
        break;
    case Kind::FaultCode:
        m_fault = event.value;
        m_faultAge.start();
        if (event.value != 0) {
            m_faultLatched = true;
            m_resetAcknowledged = false;
        } else if (m_resetAcknowledged && m_mode != Kind::FatalFault) {
            m_faultLatched = false;
            m_resetAcknowledged = false;
        }
        break;
    case Kind::ResetAcknowledged:
        m_resetAcknowledged = true;
        break;
    case Kind::PowerOnAcknowledged: case Kind::PowerOffAcknowledged:
        // Acknowledgments are not proof of a stable amplifier mode.
        m_mode.reset(); m_modeAge.invalidate();
        m_power.reset(); m_powerAge.invalidate();
        m_fault.reset(); m_faultAge.invalidate();
        break;
    }
}

bool OmPowerConnection::commandAvailable(Command command) const
{
    if (!isConnected() || m_radio != RadioState::Receive || !fresh(m_radioAge, 2000)
        || m_commandPending || m_socket.bytesToWrite() != 0) return false;
    // This first draft is deliberately conservative: no power-on from silence.
    // Power control and completion correlation need hardware evidence.
    if (command == Command::PowerOn || command == Command::PowerOff) return false;
    if (!modeFresh() || !fresh(m_powerAge, 1000) || m_power != 0) return false;
    switch (command) {
    case Command::Standby:
        return m_mode == Kind::Operate;
    case Command::Operate:
        return m_mode == Kind::StandbyReady && !m_faultLatched
            && fresh(m_faultAge, 1000) && m_fault == 0;
    case Command::ResetFault:
        return m_faultLatched;
    default:
        return false;
    }
}

bool OmPowerConnection::sendCommand(Command command)
{
    if (!commandAvailable(command)) return false;
    char byte = 0;
    switch (command) {
    case Command::Standby: byte = 'S'; break;
    case Command::Operate: byte = 'O'; break;
    case Command::ResetFault: byte = 'R'; break;
    default: return false;
    }
    // No queue/replay. Lock further commands for this session until completion
    // semantics have been verified; operator must reconnect deliberately.
    m_commandPending = true;
    const bool accepted = m_socket.write(&byte, 1) == 1;
    emit statusUpdated();
    return accepted;
}

} // namespace AetherSDR
