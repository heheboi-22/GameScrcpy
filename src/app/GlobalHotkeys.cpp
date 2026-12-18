#include "GlobalHotkeys.h"

#include "AppSettings.h"
#include "Commands.h"

#include <QCoreApplication>
#include <QJSEngine>
#include <QKeySequence>
#include <QStringList>

#include "GlobalHotkeysPlatform.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

namespace gs::app {

namespace {

constexpr int kFirstId = 0x4753;

QString registerProblem()
{
    return QCoreApplication::translate("GlobalHotkeys", "Another program is already using these keys");
}

QString invalidProblem()
{
    return QCoreApplication::translate("GlobalHotkeys", "These keys cannot be a global shortcut");
}

QString mouseProblem()
{
    return QCoreApplication::translate("GlobalHotkeys", "Mouse buttons cannot be global shortcuts");
}

HotkeyRegistrar& systemRegistrar()
{
    return systemHotkeyRegistrar();
}

}

std::optional<std::uint32_t> hotkeyVirtualKey(Qt::Key key, Qt::KeyboardModifiers modifiers)
{
    if (key == Qt::Key_unknown || key == Qt::Key(0) || hotkeyMouseButton(key)) {
        return std::nullopt;
    }
    const int value = static_cast<int>(key);
    if (!modifiers.testFlag(Qt::KeypadModifier) && ((value >= '0' && value <= '9') || (value >= 'A' && value <= 'Z'))) {
        return static_cast<std::uint32_t>(value);
    }
    return platformHotkeyVirtualKey(key, modifiers);
}

bool hotkeyMouseButton(Qt::Key key) noexcept
{
    return Commands::isMouseKey(key);
}

GlobalHotkeys::GlobalHotkeys(QObject* parent)
    : QObject(parent)
{
    if (s_instance == nullptr) {
        s_instance = this;
        if (QCoreApplication* application = QCoreApplication::instance()) {
            application->installNativeEventFilter(this);
        }
    }
}

GlobalHotkeys::~GlobalHotkeys()
{
    unregisterAll();
    if (m_shortcutsChanged) {
        QObject::disconnect(m_shortcutsChanged);
    }
    if (s_instance == this) {
        s_instance = nullptr;
        if (QCoreApplication* application = QCoreApplication::instance()) {
            application->removeNativeEventFilter(this);
        }
    }
}

GlobalHotkeys* GlobalHotkeys::create(QQmlEngine*, QJSEngine*)
{
    Q_ASSERT(s_instance != nullptr);
    QJSEngine::setObjectOwnership(s_instance, QJSEngine::CppOwnership);
    return s_instance;
}

bool GlobalHotkeys::mayBeGlobal(const QString& command)
{
    return std::ranges::any_of(kCommands, [&command](std::string_view id) {
        return command == QLatin1StringView(id.data(), static_cast<qsizetype>(id.size()));
    });
}

void GlobalHotkeys::setCommands(Commands* commands)
{
    if (commands == m_commands) {
        return;
    }
    if (m_shortcutsChanged) {
        QObject::disconnect(m_shortcutsChanged);
    }
    m_commands = commands;
    if (m_commands != nullptr) {
        m_shortcutsChanged = QObject::connect(m_commands, &Commands::shortcutsChanged, this, [this] { reload(); });
    }
    reload();
}

bool GlobalHotkeys::isGlobal(const QString& command) const
{
    const AppSettings* settings = AppSettings::instance();
    if (settings == nullptr) {
        return false;
    }
    const std::vector<std::string>& global = settings->globalShortcuts();
    return std::ranges::find(global, command.toStdString()) != global.end();
}

QString GlobalHotkeys::problemOf(const QString& command) const
{
    return m_problems.value(command);
}

QVariantList GlobalHotkeys::globals() const
{
    QVariantList list;
    for (const std::string_view command : kCommands) {
        const QString name = QString::fromUtf8(command.data(), static_cast<qsizetype>(command.size()));
        if (isGlobal(name)) {
            list.append(name);
        }
    }
    return list;
}

QVariantList GlobalHotkeys::eligible() const
{
    QVariantList list;
    for (const std::string_view command : kCommands) {
        list.append(QString::fromUtf8(command.data(), static_cast<qsizetype>(command.size())));
    }
    return list;
}

QVariantMap GlobalHotkeys::problems() const
{
    QVariantMap map;
    for (auto it = m_problems.constBegin(); it != m_problems.constEnd(); ++it) {
        map.insert(it.key(), it.value());
    }
    return map;
}

void GlobalHotkeys::setGlobal(const QString& command, bool global)
{
    if (!mayBeGlobal(command)) {
        return;
    }
    AppSettings* settings = AppSettings::instance();
    if (settings == nullptr) {
        return;
    }
    std::vector<std::string> stored = settings->globalShortcuts();
    const std::string id = command.toStdString();
    const auto found = std::ranges::find(stored, id);
    if (global && found == stored.end()) {
        stored.push_back(id);
    } else if (!global && found != stored.end()) {
        stored.erase(found);
    } else {
        return;
    }
    settings->setGlobalShortcuts(stored);
    reload();
}

void GlobalHotkeys::reload()
{
    unregisterAll();
    m_problems.clear();
    const AppSettings* settings = AppSettings::instance();
    int id = kFirstId;
    if (settings != nullptr && m_commands != nullptr) {
        for (const std::string& command : settings->globalShortcuts()) {
            const QString name = QString::fromStdString(command);
            if (!mayBeGlobal(name)) {
                continue;
            }
            const QKeyCombination keys = m_commands->shortcut(name);
            if (keys.key() == Qt::Key_unknown || keys.key() == Qt::Key(0)) {
                continue;
            }
            if (hotkeyMouseButton(keys.key())) {
                noteProblem(name, mouseProblem());
                continue;
            }
            const std::optional<std::uint32_t> key = hotkeyVirtualKey(keys.key(), keys.keyboardModifiers());
            if (!key) {
                noteProblem(name, invalidProblem());
                continue;
            }
            static_cast<void>(registerOne(id, name, *key));
            ++id;
        }
    }
    emit changed();
}

void GlobalHotkeys::unregisterAll()
{
    HotkeyRegistrar* owner = registrar();
    for (const auto& entry : m_registered) {
        owner->unregisterHotkey(entry.first);
    }
    m_registered.clear();
}

bool GlobalHotkeys::registerOne(int id, const QString& command, std::uint32_t key)
{
    const QKeyCombination keys = m_commands != nullptr ? m_commands->shortcut(command) : QKeyCombination();
    switch (registrar()->registerHotkey(id, keys.keyboardModifiers(), key)) {
    case HotkeyRegistrar::Result::Taken:
        noteProblem(command, registerProblem());
        return false;
    case HotkeyRegistrar::Result::Refused:
        noteProblem(command, invalidProblem());
        return false;
    case HotkeyRegistrar::Result::Registered:
        break;
    }
    m_registered.insert_or_assign(id, Registered{.command = command, .key = key});
    return true;
}

HotkeyRegistrar* GlobalHotkeys::registrar()
{
    return m_registrar != nullptr ? m_registrar : &systemRegistrar();
}

void GlobalHotkeys::setRegistrar(HotkeyRegistrar* registrar)
{
    if (registrar == m_registrar) {
        return;
    }
    unregisterAll();
    m_registrar = registrar;
    reload();
}

void GlobalHotkeys::noteProblem(const QString& command, const QString& problem)
{
    m_problems.insert(command, problem);
    qWarning("global shortcut for %s is not registered: %s", qUtf8Printable(command), qUtf8Printable(problem));
}

std::optional<std::uint32_t> GlobalHotkeys::registeredKeyOf(const QString& command) const
{
    for (const auto& entry : m_registered) {
        if (entry.second.command == command) {
            return entry.second.key;
        }
    }
    return std::nullopt;
}

std::optional<int> GlobalHotkeys::registeredIdOf(const QString& command) const
{
    for (const auto& entry : m_registered) {
        if (entry.second.command == command) {
            return entry.first;
        }
    }
    return std::nullopt;
}

bool GlobalHotkeys::handleMessage(const void* message)
{
    const std::optional<int> id = extractNativeHotkeyId(message);
    if (!id) {
        return false;
    }
    const auto found = m_registered.find(*id);
    if (found == m_registered.end()) {
        return false;
    }
    if (m_commands != nullptr) {
        const QString command = found->second.command;
        if (!m_commands->isEnabled(command) || !m_commands->trigger(command)) {
            qInfo("the global shortcut for %s did nothing now", qUtf8Printable(command));
        }
    }
    return true;
}

bool GlobalHotkeys::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
    if (!isHotkeyNativeEventType(eventType)) {
        return false;
    }
    const bool handled = handleMessage(message);
    if (handled && result != nullptr) {
        *result = 0;
    }
    return handled;
}

}
