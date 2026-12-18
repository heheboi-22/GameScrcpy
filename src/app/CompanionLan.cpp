#include "CompanionLan.h"

#include "CompanionLanPlatform.h"

#include <gs/base/Log.h>
#include <gs/base/Reaper.h>
#include <gs/platform/Crypto.h>
#include <gs/platform/Thread.h>
#include <gs/protocol/Codec.h>

#include <QHostAddress>
#include <QNetworkInterface>
#include <QString>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <variant>

namespace gs::app {

namespace {

using namespace std::chrono_literals;

constexpr std::string_view kLog = "companion";
constexpr std::chrono::milliseconds kHandshakeTimeout = 5s;
constexpr std::chrono::milliseconds kDownloadTimeout = 30s;
constexpr std::size_t kMostConnections = 8;
constexpr std::string_view kApkName = "gs-companion.apk";

constexpr std::string_view kPageEnglish =
    "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>GameScrcpy Companion</title>"
    "<style>body{font-family:sans-serif;margin:2em;line-height:1.5;color:#1b1c1f}"
    "a{display:inline-block;margin-top:1em;padding:.8em 1.4em;background:#ff6b3d;color:#fff;border-radius:8px;"
    "text-decoration:none}</style></head><body><h1>GameScrcpy Companion</h1>"
    "<p>GameScrcpy on your computer controls this phone. The companion app shows the computer's key hints on "
    "this phone, lets you type with the computer's keyboard, and connects over Wi-Fi without USB debugging.</p>"
    "<p>Download and install it, open GameScrcpy Companion, tap Scan to connect, and scan the code on the computer "
    "again.</p><a href=\"";
constexpr std::string_view kPageEnglishEnd = "\">Download GameScrcpy Companion</a></body></html>\n";
constexpr std::string_view kPageChinese =
    "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>GameScrcpy 伴侣</title>"
    "<style>body{font-family:sans-serif;margin:2em;line-height:1.6;color:#1b1c1f}"
    "a{display:inline-block;margin-top:1em;padding:.8em 1.4em;background:#ff6b3d;color:#fff;border-radius:8px;"
    "text-decoration:none}</style></head><body><h1>GameScrcpy 伴侣</h1>"
    "<p>电脑上的 GameScrcpy 正在控制这台手机。伴侣 App 在手机上显示键位提示、让你用电脑键盘打字，"
    "没有 USB 调试时也能经 Wi-Fi 连接。</p>"
    "<p>下载并安装后，打开 GameScrcpy 伴侣，点“扫码连接”，再扫一次电脑上的二维码。</p><a href=\"";
constexpr std::string_view kPageChineseEnd = "\">下载 GameScrcpy 伴侣</a></body></html>\n";

std::string_view trimmed(std::string_view text) noexcept
{
    const std::size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string_view::npos) {
        return {};
    }
    return text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

bool sameLetters(std::string_view left, std::string_view right) noexcept
{
    return left.size() == right.size() && std::ranges::equal(left, right, [](char a, char b) {
               const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
               return lower(a) == lower(b);
           });
}

std::span<const std::uint8_t> bytesOf(std::string_view text) noexcept
{
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string headOf(std::string_view status, std::string_view type, std::size_t length, std::string_view extra)
{
    return std::format("HTTP/1.1 {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n{}Cache-Control: no-store\r\n"
                       "X-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
                       status, type, length, extra);
}

class LanChannel final : public CompanionChannel
{
public:
    LanChannel(std::shared_ptr<LanSocket> socket, const LanKey& session) noexcept
        : m_socket(std::move(socket)), m_sealer(session, LanDirection::ToCompanion),
          m_opener(session, LanDirection::ToComputer)
    {
    }

    void setTimeouts(std::chrono::milliseconds read, std::chrono::milliseconds write) override
    {
        m_socket->setTimeouts(read, write);
    }

    bool send(std::span<const std::uint8_t> frame) override { return m_socket->writeAll(m_sealer.seal(frame)); }

    CompanionRead receive(std::vector<std::uint8_t>& frame) override
    {
        LanPrefix prefix{};
        if (!m_socket->readExact(prefix)) {
            return ended();
        }
        const auto length = LanOpener::recordLength(prefix);
        if (!length) {
            return CompanionRead::Malformed;
        }
        std::vector<std::uint8_t> body(*length);
        if (!m_socket->readExact(body)) {
            return ended();
        }
        auto opened = m_opener.open(prefix, body);
        if (!opened) {
            return CompanionRead::Malformed;
        }
        const auto header =
            protocol::decodeFrameHeader(protocol::FrameContext::Companion, protocol::Direction::ToClient, *opened);
        if (!header || opened->size() != protocol::kFrameHeaderSize + header->length) {
            return CompanionRead::Malformed;
        }
        frame = std::move(*opened);
        return CompanionRead::Frame;
    }

    void interrupt() override { m_socket->interrupt(); }

private:
    [[nodiscard]] CompanionRead ended() const noexcept
    {
        return m_socket->timedOut() ? CompanionRead::TimedOut : CompanionRead::Closed;
    }

    std::shared_ptr<LanSocket> m_socket;
    LanSealer m_sealer;
    LanOpener m_opener;
};

std::optional<std::string> readHttpHead(LanSocket& socket, std::string text)
{
    std::array<std::uint8_t, 1024> buffer{};
    while (text.find("\r\n\r\n") == std::string::npos) {
        if (text.size() > kHttpHeadLimit) {
            return std::nullopt;
        }
        const std::size_t received = socket.readSome(buffer);
        if (received == 0) {
            return std::nullopt;
        }
        text.append(reinterpret_cast<const char*>(buffer.data()), received);
    }
    return text;
}

struct Greeting {
    std::optional<protocol::CompanionWelcome> welcome;
    std::string problem;
};

Greeting provenWelcome(CompanionChannel& channel)
{
    protocol::CompanionHello hello;
    hello.version = protocol::kCompanionVersion;
    const auto frame = protocol::encodeFrame(hello);
    if (!frame || !channel.send(*frame)) {
        return {.problem = "the greeting could not be sent"};
    }
    std::vector<std::uint8_t> reply;
    if (channel.receive(reply) != CompanionRead::Frame) {
        return {.problem = "the companion did not answer the greeting"};
    }
    const auto message = protocol::decodeToClientFrame(protocol::FrameContext::Companion, reply);
    if (!message) {
        return {.problem = "the companion answered the greeting with a frame that cannot be read"};
    }
    if (const auto* welcome = std::get_if<protocol::CompanionWelcome>(&*message)) {
        if (welcome->version != protocol::kCompanionVersion) {
            return {.problem = std::format("the companion speaks protocol version {} while this GameScrcpy speaks {}",
                                           welcome->version, protocol::kCompanionVersion)};
        }
        return {.welcome = *welcome};
    }
    if (const auto* goodbye = std::get_if<protocol::ServerGoodbye>(&*message);
        goodbye != nullptr && goodbye->reason == protocol::ErrorCode::VersionMismatch) {
        return {.problem = std::format("the companion would not take protocol version {}: {}",
                                       protocol::kCompanionVersion, goodbye->message)};
    }
    return {.problem = "the companion did not welcome this computer"};
}

HttpRoute routeAmong(const HttpRequest& request, const std::vector<std::string>& tokens, const CompanionApk* apk,
                     std::string& token)
{
    for (const std::string& known : tokens) {
        const HttpRoute found = routeOf(request, known);
        if (found == HttpRoute::NotFound) {
            continue;
        }
        if (found == HttpRoute::Apk && (apk == nullptr || apk->bytes.empty())) {
            return HttpRoute::NotFound;
        }
        token = known;
        return found;
    }
    return HttpRoute::NotFound;
}

std::string_view routeName(HttpRoute route) noexcept
{
    switch (route) {
    case HttpRoute::Page:
        return "the download page";
    case HttpRoute::Apk:
        return "the companion app";
    case HttpRoute::NotFound:
        break;
    }
    return "something unknown";
}

}

std::optional<HttpRequest> parseHttpRequest(std::string_view head)
{
    const std::size_t lineEnd = head.find("\r\n");
    if (lineEnd == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view line = head.substr(0, lineEnd);
    const std::size_t methodEnd = line.find(' ');
    const std::size_t targetEnd = methodEnd == std::string_view::npos ? std::string_view::npos : line.find(' ', methodEnd + 1);
    if (methodEnd == std::string_view::npos || targetEnd == std::string_view::npos ||
        !line.substr(targetEnd + 1).starts_with("HTTP/")) {
        return std::nullopt;
    }
    HttpRequest request;
    request.method = line.substr(0, methodEnd);
    request.target = line.substr(methodEnd + 1, targetEnd - methodEnd - 1);
    std::string_view rest = head.substr(lineEnd + 2);
    while (!rest.empty()) {
        const std::size_t end = rest.find("\r\n");
        const std::string_view header = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 2);
        const std::size_t colon = header.find(':');
        if (colon == std::string_view::npos || !sameLetters(trimmed(header.substr(0, colon)), "accept-language")) {
            continue;
        }
        const std::string_view value = trimmed(header.substr(colon + 1));
        const std::string_view preferred = trimmed(value.substr(0, value.find_first_of(",;")));
        request.chinese = preferred.size() >= 2 && sameLetters(preferred.substr(0, 2), "zh");
    }
    return request;
}

HttpRoute routeOf(const HttpRequest& request, std::string_view token)
{
    if ((request.method != "GET" && request.method != "HEAD") || token.empty()) {
        return HttpRoute::NotFound;
    }
    const std::string page = std::format("/c/{}", token);
    const std::string_view target = std::string_view(request.target).substr(0, request.target.find('?'));
    if (target == page || target == page + "/") {
        return HttpRoute::Page;
    }
    if (target == std::format("{}/{}", page, kApkName)) {
        return HttpRoute::Apk;
    }
    return HttpRoute::NotFound;
}

std::string companionPage(std::string_view token, bool chinese)
{
    const std::string link = std::format("/c/{}/{}", token, kApkName);
    std::string page(chinese ? kPageChinese : kPageEnglish);
    page += link;
    page += chinese ? kPageChineseEnd : kPageEnglishEnd;
    return page;
}

std::vector<std::uint8_t> httpResponse(const HttpRequest& request, const std::vector<std::string>& tokens,
                                       const CompanionApk* apk)
{
    std::string token;
    const HttpRoute route = routeAmong(request, tokens, apk, token);
    std::string text;
    std::string head;
    std::span<const std::uint8_t> body;
    switch (route) {
    case HttpRoute::Page:
        text = companionPage(token, request.chinese);
        head = headOf("200 OK", "text/html; charset=utf-8", text.size(), {});
        body = bytesOf(text);
        break;
    case HttpRoute::Apk:
        head = headOf("200 OK", "application/vnd.android.package-archive", apk->bytes.size(),
                      std::format("Content-Disposition: attachment; filename=\"{}\"\r\n", kApkName));
        body = apk->bytes;
        break;
    case HttpRoute::NotFound:
        text = "Not found\n";
        head = headOf("404 Not Found", "text/plain; charset=utf-8", text.size(), {});
        body = bytesOf(text);
        break;
    }
    std::vector<std::uint8_t> out(head.begin(), head.end());
    if (request.method != "HEAD") {
        out.insert(out.end(), body.begin(), body.end());
    }
    return out;
}

std::string mdnsInstanceName(const LanId& pc)
{
    return "gs-" + platform::toHex(pc);
}

std::string lanAddressAmong(const std::vector<LanCandidate>& candidates, quint32 routeIndex)
{
    if (candidates.empty()) {
        return {};
    }
    const auto pick = [&candidates](const std::function<bool(const LanCandidate&)>& fits) {
        for (const LanCandidate& candidate : candidates) {
            if (fits(candidate)) {
                return candidate.address.toStdString();
            }
        }
        return std::string();
    };
    if (routeIndex != 0) {
        if (std::string routed = pick([routeIndex](const LanCandidate& c) { return c.index == routeIndex; });
            !routed.empty()) {
            return routed;
        }
    }
    if (std::string privateOne = pick([](const LanCandidate& c) { return c.privateRange; }); !privateOne.empty()) {
        return privateOne;
    }
    return candidates.front().address.toStdString();
}

namespace {

std::vector<LanCandidate> lanCandidates()
{
    std::vector<LanCandidate> candidates;
    for (const QNetworkInterface& network : QNetworkInterface::allInterfaces()) {
        const QNetworkInterface::InterfaceFlags flags = network.flags();
        if (!flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning) ||
            flags.testFlag(QNetworkInterface::IsLoopBack)) {
            continue;
        }
        for (const QNetworkAddressEntry& entry : network.addressEntries()) {
            const QHostAddress ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback() || ip.isLinkLocal()) {
                continue;
            }
            const quint32 v4 = ip.toIPv4Address();
            const bool privateRange = (v4 >> 24U) == 10U || (v4 >> 20U) == 0xAC1U || (v4 >> 16U) == 0xC0A8U;
            candidates.push_back({.address = ip.toString(),
                                  .index = static_cast<quint32>(network.index()),
                                  .privateRange = privateRange});
        }
    }
    return candidates;
}

}

std::string lanAddress()
{
    return lanAddressAmong(lanCandidates(), defaultRouteInterface());
}

class CompanionLan::Announcer final
{
public:
    Announcer()
        : m_impl(makeLanAnnouncer())
    {
    }

    [[nodiscard]] std::string problem() { return m_impl ? m_impl->problem() : std::string(); }

    void announce(const std::set<std::string>& names, std::uint16_t port)
    {
        if (m_impl) {
            m_impl->announce(names, port);
        }
    }

private:
    std::unique_ptr<LanAnnouncer> m_impl;
};

struct CompanionLan::Slot {
    std::mutex mutex;
    std::shared_ptr<LanSocket> socket;
    std::atomic<bool> done{false};
    std::jthread thread;
};

CompanionLan::CompanionLan(std::shared_ptr<const CompanionApk> apk, Arrived arrived, std::uint16_t port,
                           bool loopbackOnly)
    : m_apk(std::move(apk)), m_arrived(std::move(arrived)), m_loopbackOnly(loopbackOnly)
{
    const LanListenerResult listener = openLanListener(port, m_loopbackOnly, static_cast<int>(kMostConnections));
    if (listener.handle == kInvalidLanSocket) {
        return;
    }
    m_port = listener.port;
    m_listener.store(listener.handle);
    if (!m_loopbackOnly) {
        m_announcer = std::make_unique<Announcer>();
    }
    log::info(kLog, "listening for the companion on port {}{}", m_port, m_loopbackOnly ? " of this computer only" : "");
    m_acceptor = std::jthread([this] { acceptLoop(); });
}

CompanionLan::~CompanionLan()
{
    stop();
    if (m_acceptor.joinable()) {
        const base::Reaper::Step step("waiting for the companion listener to end");
        m_acceptor.join();
    }
    std::vector<std::shared_ptr<Slot>> taken;
    {
        const std::lock_guard lock(m_mutex);
        taken.swap(m_slots);
    }
    for (const std::shared_ptr<Slot>& slot : taken) {
        if (slot->thread.joinable()) {
            const base::Reaper::Step step("waiting for a companion connection to end");
            slot->thread.join();
        }
    }
    m_announcer.reset();
    if (m_port != 0) {
        log::info(kLog, "stopped listening for the companion");
    }
}

void CompanionLan::stop()
{
    if (!m_closing.exchange(true)) {
        log::info(kLog, "stopping the companion listener");
    }
    if (m_listener.load() != kNoSocket) {
        closeLanListener(m_listener.exchange(kNoSocket));
    }
    std::vector<std::shared_ptr<Slot>> open;
    {
        const std::lock_guard lock(m_mutex);
        open = m_slots;
    }
    for (const std::shared_ptr<Slot>& slot : open) {
        const std::lock_guard lock(slot->mutex);
        if (slot->socket != nullptr) {
            slot->socket->interrupt();
        }
    }
}

void CompanionLan::detachHandler()
{
    std::unique_lock lock(m_mutex);
    m_arrived = {};
    m_handlerDone.wait(lock, [this] { return m_handling == 0; });
}

QString CompanionLan::announceProblem() const
{
    if (m_announcer == nullptr) {
        return {};
    }
    return QString::fromStdString(m_announcer->problem());
}

void CompanionLan::expect(std::vector<LanExpectation> expectations)
{
    std::set<std::string> names;
    for (const LanExpectation& expectation : expectations) {
        if (expectation.announce && expectation.paired) {
            names.insert(mdnsInstanceName(expectation.paired->pc));
        }
    }
    {
        const std::lock_guard lock(m_mutex);
        m_expected = std::move(expectations);
    }
    if (m_announcer != nullptr) {
        m_announcer->announce(names, m_port);
    }
}

void CompanionLan::acceptLoop()
{
    platform::setCurrentThreadName("gs-companion-lan");
    const std::uintptr_t listener = m_listener.load();
    for (;;) {
        const LanAcceptResult accepted = acceptLanClient(listener, m_closing.load());
        if (accepted.client == kInvalidLanSocket) {
            if (accepted.fatal) {
                return;
            }
            continue;
        }
        auto slot = std::make_shared<Slot>();
        slot->socket = std::make_shared<LanSocket>(accepted.client);
        {
            const std::lock_guard lock(m_mutex);
            std::erase_if(m_slots, [](const std::shared_ptr<Slot>& open) { return open->done.load(); });
            if (m_slots.size() >= kMostConnections) {
                continue;
            }
            m_slots.push_back(slot);
        }
        Slot* const serving = slot.get();
        slot->thread = std::jthread([this, serving] {
            serve(*serving);
            serving->done = true;
        });
    }
}

void CompanionLan::serve(Slot& slot)
{
    std::shared_ptr<LanSocket> socket;
    {
        const std::lock_guard lock(slot.mutex);
        socket = slot.socket;
    }
    if (socket == nullptr) {
        return;
    }
    socket->setTimeouts(kHandshakeTimeout, kHandshakeTimeout);
    std::array<std::uint8_t, kLanHelloHead> top{};
    if (!socket->readExact(std::span(top).first<4>())) {
        return;
    }
    if (!std::equal(kLanMagic.begin(), kLanMagic.end(), top.begin())) {
        const auto head = readHttpHead(*socket, std::string(top.begin(), top.begin() + 4));
        const std::optional<HttpRequest> request = head ? parseHttpRequest(*head) : std::nullopt;
        if (!request) {
            return;
        }
        std::vector<std::string> tokens;
        {
            const std::lock_guard lock(m_mutex);
            for (const LanExpectation& expectation : m_expected) {
                if (!expectation.token.empty()) {
                    tokens.push_back(expectation.token);
                }
            }
        }
        std::string token;
        const HttpRoute route = routeAmong(*request, tokens, m_apk.get(), token);
        const std::vector<std::uint8_t> response = httpResponse(*request, tokens, m_apk.get());
        socket->setTimeouts(kHandshakeTimeout, kDownloadTimeout);
        const bool sent = socket->writeAll(response);
        socket->finish();
        log::info(kLog, "a phone on the local network asked for {} ({} bytes{})", routeName(route), response.size(),
                  sent ? "" : ", not all sent");
        return;
    }
    if (!socket->readExact(std::span(top).subspan<4>())) {
        return;
    }
    const auto size = lanHelloSize(top);
    if (!size) {
        if (size.error() == LanError::VersionMismatch) {
            static_cast<void>(socket->writeAll(encodeLanReply({.status = LanStatus::VersionMismatch})));
            socket->finish();
        }
        log::info(kLog, "refused a companion on the local network: {}", lanErrorName(size.error()));
        return;
    }
    std::vector<std::uint8_t> hello(*size);
    std::ranges::copy(top, hello.begin());
    if (!socket->readExact(std::span(hello).subspan(kLanHelloHead))) {
        return;
    }
    const auto decoded = decodeLanHello(hello);
    if (!decoded) {
        return;
    }
    std::optional<LanArrival> arrival;
    LanKey key{};
    LanId pc{};
    {
        const std::lock_guard lock(m_mutex);
        for (const LanExpectation& expectation : m_expected) {
            if (!decoded->token.empty() && expectation.token == decoded->token) {
                key = expectation.qrKey;
                pc = newLanId();
                arrival = LanArrival{.serial = expectation.serial,
                                     .paired = LanPairing{.phone = decoded->phone, .key = key, .pc = pc}};
                break;
            }
            if (decoded->token.empty() && expectation.paired && expectation.paired->phone == decoded->phone) {
                key = expectation.paired->key;
                pc = expectation.paired->pc;
                arrival = LanArrival{.serial = expectation.serial};
                break;
            }
        }
    }
    if (!arrival) {
        static_cast<void>(socket->writeAll(encodeLanReply({.status = LanStatus::Unknown})));
        socket->finish();
        log::info(kLog, "refused a companion on the local network: {}",
                  decoded->token.empty() ? "this phone is not paired" : "the code is not the one shown");
        return;
    }
    LanNonce nonce{};
    platform::randomBytes(nonce);
    const std::vector<std::uint8_t> reply = encodeLanReply({.status = LanStatus::Accepted, .pc = pc, .nonce = nonce});
    if (!socket->writeAll(reply)) {
        return;
    }
    auto channel = std::make_unique<LanChannel>(socket, lanSessionKey(key, hello, reply));
    const Greeting greeting = provenWelcome(*channel);
    const std::optional<protocol::CompanionWelcome>& welcome = greeting.welcome;
    if (!welcome) {
        socket->interrupt();
        log::warning(kLog, "[{}] turned away a companion on the local network: {}", arrival->serial, greeting.problem);
        return;
    }
    {
        const std::lock_guard lock(slot.mutex);
        slot.socket.reset();
    }
    arrival->channel = std::move(channel);
    arrival->welcome = *welcome;
    log::info(kLog, "[{}] a companion {} over the local network", arrival->serial,
              arrival->paired ? "paired" : "came back");
    Arrived arrived;
    {
        const std::lock_guard lock(m_mutex);
        if (m_arrived && !m_closing) {
            arrived = m_arrived;
            ++m_handling;
        }
    }
    if (arrived) {
        arrived(std::move(*arrival));
        const std::lock_guard lock(m_mutex);
        if (--m_handling == 0) {
            m_handlerDone.notify_all();
        }
    }
}

}
