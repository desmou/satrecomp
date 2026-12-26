// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp; from cps2recomp (by way of naomicomp).
//
// Online play: the socket, the handshake, and rollback over the network (netplay.h)
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "netplay.h"

#include "../recomp-common/launcher/src/online.h"
#include "../recomp-common/launcher/src/run_program.h"
#include "../runtime/game.h"

#include <zlib.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace port {

#ifndef SATRECOMP_VERSION
#define SATRECOMP_VERSION "0"
#endif
const char *const kVersion = SATRECOMP_VERSION;

NetShare NetShared(const std::string &name, const std::string &category) {
    if (name == "run_ahead") {
        return NetShare::Off; // (rollback does run-ahead's work)
    }
    if (name == "online_first_to") {
        return NetShare::Host; // (the set's format: the host's choice)
    }
    // (a training aid, whatever its page: a match is the game's own)
    for (const satrecomp::Feature &feature : satrecomp::TheGame().features) {
        if (name == feature.name && (feature.flags & satrecomp::kFeatureTraining)) {
            return NetShare::Off;
        }
    }
    // Each player's own: only what is shown to that player and how their controls are read, each checked to leave the
    // game's memory as it is (tools/check_online.sh's own-settings runs; a picture or sound the game never reads back).
    // Not widescreen (the game's sources lay fights out wider: its memory changes) nor a free camera (it turns the
    // game's own camera while the view is made, from this machine's stick): those are the host's, or off.
    static const char *const kOwn[] = {"display_scaling", "display_shape", "display_shader", "frame_time_graph", "window_size", "display_borderless", "crt_output",
                                       "crt_display", "touch_controls", "custom_soundtrack", "custom_soundtrack_volume", "mono_sound", "online_ping", "online_delay", "online_hide_names"};
    for (const char *own : kOwn) {
        if (name == own) {
            return NetShare::Own;
        }
    }
    if (name == "widescreen") {
        return NetShare::Host; // (both laid out as the host's: switched from the match's first frame, Port::NetStep)
    }
    if (category == "Game" || category == "Modes" || category == "Cheats") {
        // (what changes the game: the rounds, the modes' choices, unlocks: both alike, the host's)
        return NetShare::Host;
    }
    return NetShare::Off; // (training mode and its pages, the free camera, anything else not named above)
}

bool Netplay::Option(int argc, char **argv, int &i, Settings &s, bool &online) {
    const std::string a = argv[i];
    const auto value = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
    if (a == "--host") {
        s.hosting = online = true;
        if (i + 1 < argc && argv[i + 1][0] != '-') {
            s.port = atoi(value().c_str());
        }
    } else if (a == "--join") {
        s.hosting = false;
        online = true;
        s.address = value();
    } else if (a == "--net-delay") {
        s.delay = std::clamp(atoi(value().c_str()), 0, kMostAhead);
    } else if (a == "--net-port") {
        s.port = atoi(value().c_str());
    } else if (a == "--net-service") {
        s.service = value();
    } else if (a == "--net-relay") {
        // (on: the relay beside the direct ways, the last resort; only: every packet through it, to try it; off: none)
        const std::string how = value();
        s.relay = how == "only" ? 1 : how == "off" ? -1 : 0;
    } else if (a == "--net-forward") {
        s.forward = value() != "off"; // (the router asked to forward a port: on unless off)
    } else if (a == "--net-list") {
        s.listed = true;
    } else if (a == "--net-name") {
        s.name = value();
    } else if (a == "--net-invite") {
        const std::string v = value();
        const size_t colon = v.find(':');
        s.invite = v.substr(0, colon);
        s.from = colon == std::string::npos ? "" : v.substr(colon + 1);
    } else if (a == "--net-invite-name") {
        s.inviteName = value();
    } else if (a == "--net-arcade") {
        // (the launcher's "arcade while waiting": not in satrecomp; the match begins from the Saturn's start)
    } else if (a == "--net-fake") {
        // LAG:JITTER:LOSS (tests: ms, ms, percent)
        sscanf(value().c_str(), "%d:%d:%d", &s.fakeLag, &s.fakeJitter, &s.fakeLoss);
    } else {
        return false;
    }
    return true;
}

namespace {
    uint64_t NowMs() {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    // The packets: "C2NP", what kind, then the kind's fields, little-endian
    constexpr uint8_t kMagic[4] = {'C', '2', 'N', 'P'};
    enum Kind : uint8_t {
        kHello = 1,   // joining -> host: the protocol, the game and its build
        kWelcome = 2, // host -> joining: the delay, the board settings, the features that change play
        kRefuse = 3,  // either: why not (and the match is over)
        kControls = 4, // either: controls, and the rest of what each frame says (Netplay::SendInputs)
        kBye = 5,     // either: this side has left
        kPunch = 6,   // host -> joining, before the hello: nothing, but it opens the host's router to them
        kPiece = 7,   // host -> joining: a piece of the game's state as the match begins (Netplay::state)
        kPieceAck = 8, // joining -> host: how many pieces have come, all before that one
        kChat = 9,    // either: a line of the chat, by its number
        kChatAck = 10, // either: how many lines of the chat have come, all before that one
        kSetDone = 11, // either: the set won here, its format and score, again and again until both agree (the host's
                       // last byte: it has the joining side's, the same)
        kRelay = 18,  // either: the packets between the two go through this side's relay (for the RELAY tag; a copy
                      // without it ignores it, as any kind it doesn't know. 18 as cps2recomp's)
    };

    // A name or a line of the chat as the screen's font has it (ASCII's letters, digits and marks), at most `most` of
    // them, spaces at its ends taken off
    std::string Printable(const std::string &text, size_t most) {
        std::string out;
        for (const char c : text) {
            if (out.size() < most && c >= 32 && c < 127) {
                out += c;
            }
        }
        const size_t start = out.find_first_not_of(' ');
        return start == std::string::npos ? std::string() : out.substr(start, out.find_last_not_of(' ') - start + 1);
    }

    struct Writer {
        std::vector<uint8_t> out;
        explicit Writer(Kind kind) {
            out.assign(kMagic, kMagic + 4);
            out.push_back(kind);
        }
        void U8(uint8_t v) { out.push_back(v); }
        void U16(uint16_t v) { U8(static_cast<uint8_t>(v)); U8(static_cast<uint8_t>(v >> 8)); }
        void U32(uint32_t v) { U16(static_cast<uint16_t>(v)); U16(static_cast<uint16_t>(v >> 16)); }
        void Text(const std::string &s) {
            U16(static_cast<uint16_t>(s.size()));
            out.insert(out.end(), s.begin(), s.end());
        }
        void Bytes(const void *p, size_t n) {
            U16(static_cast<uint16_t>(n));
            out.insert(out.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
        }
    };
    struct Reader {
        const uint8_t *at, *end;
        bool ok = true;
        Reader(const uint8_t *data, size_t size, size_t from = 5) : at(data + from), end(data + size) {} // (after the magic and kind)
        bool Has(size_t n) {
            ok = ok && static_cast<size_t>(end - at) >= n;
            return ok;
        }
        uint8_t U8() { return Has(1) ? *at++ : 0; }
        uint16_t U16() { const uint16_t lo = U8(); return static_cast<uint16_t>(lo | U8() << 8); }
        uint32_t U32() { const uint32_t lo = U16(); return lo | static_cast<uint32_t>(U16()) << 16; }
        std::string Text() {
            const size_t n = U16();
            if (!Has(n)) {
                return "";
            }
            std::string s(reinterpret_cast<const char *>(at), n);
            at += n;
            return s;
        }
    };

    // What a game is made of besides the program (NetGame::BuildParts), as the hello carries it: one line each
    std::string JoinParts(const std::vector<std::string> &parts) {
        std::string text;
        for (const std::string &part : parts) {
            text += part + "\n";
        }
        return text;
    }

    std::vector<std::string> SplitParts(const std::string &text) {
        std::vector<std::string> parts;
        size_t from = 0;
        for (size_t at; (at = text.find('\n', from)) != std::string::npos; from = at + 1) {
            parts.push_back(text.substr(from, at - from));
        }
        return parts;
    }

    // Which part differs, in words for both players ("" when none can be named: an older copy sent no parts, or the
    // parts are the same and the programs differ). Part 0 is the game's disc, the rest second discs it reads from.
    std::string PartsDiffer(const std::vector<std::string> &joining, const std::vector<std::string> &host) {
        if (joining.empty() || joining.size() != host.size()) {
            return {};
        }
        for (size_t i = 0; i < host.size(); i++) {
            if (joining[i] == host[i]) {
                continue;
            }
            if (i == 0) {
                return "The two players have different discs of the game: the host " + host[0] + ", the joining player " + joining[0] +
                       ". Both need the same one.";
            }
            if (joining[i].empty() || host[i].empty()) {
                const std::string &disc = host[i].empty() ? joining[i] : host[i];
                return std::string(host[i].empty() ? "The joining player" : "The host") + " has the second disc, " + disc + ", beside the game's and " +
                       (host[i].empty() ? "the host" : "the joining player") + " doesn't. It adds to the game, so both need it, or neither: " +
                       "put a copy beside " + (host[i].empty() ? "the host's" : "the joining player's") + " disc, or take it away from the other.";
            }
            return "The two players have different second discs: the host " + host[i] + ", the joining player " + joining[i] + ". Both need the same one.";
        }
        return {};
    }

    // A match's code as the service keeps it ("K7QM2X"), from what was typed ("k7q-m2x"), or "" if it is not one
    // (an address has a dot or a colon)
    std::string CodeOf(const std::string &text) {
        static const std::string kAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ"; // (online/src/index.js)
        if (text.find_first_of(".:") != std::string::npos) {
            return "";
        }
        std::string code;
        for (const char c : text) {
            if (c == '-' || c == ' ') {
                continue;
            }
            const char upper = static_cast<char>(toupper(static_cast<unsigned char>(c)));
            if (kAlphabet.find(upper) == std::string::npos) {
                return "";
            }
            code += upper;
        }
        return code.size() == 6 ? code : "";
    }
    // ... as said to the player: "K7Q-M2X"
    std::string Spaced(const std::string &code) {
        return code.size() == 6 ? code.substr(0, 3) + "-" + code.substr(3) : code;
    }

    // A text field of a JSON answer ("" if none), a list of texts, and whether a field is true (the service's
    // answers are small and of known shapes: online/src/index.js)
    std::string JsonText(const std::string &json, const std::string &key) {
        const size_t at = json.find("\"" + key + "\":\"");
        if (at == std::string::npos) {
            return "";
        }
        std::string out;
        for (size_t i = at + key.size() + 4; i < json.size() && json[i] != '"'; i++) {
            if (json[i] == '\\' && i + 1 < json.size()) {
                i++;
            }
            out += json[i];
        }
        return out;
    }
    std::vector<std::string> JsonList(const std::string &json, const std::string &key) {
        std::vector<std::string> out;
        const size_t at = json.find("\"" + key + "\":[");
        if (at == std::string::npos) {
            return out;
        }
        const size_t end = json.find(']', at);
        for (size_t i = json.find('"', at + key.size() + 3); i < end && i != std::string::npos;) {
            const size_t close = json.find('"', i + 1);
            if (close == std::string::npos || close > end) {
                break;
            }
            out.push_back(json.substr(i + 1, close - i - 1));
            i = json.find('"', close + 1);
        }
        return out;
    }
    bool JsonTrue(const std::string &json, const std::string &key) {
        return json.find("\"" + key + "\":true") != std::string::npos;
    }

    // The STUN binding request (RFC 5389): what address and port a server sees this socket's packets come from
    constexpr uint32_t kStunCookie = 0x2112A442;
} // namespace

// The socket

#ifdef _WIN32
using SocketHandle = SOCKET;
#else
using SocketHandle = int;
#define closesocket close
#endif

UdpSocket::~UdpSocket() {
    if (handle != -1) {
        closesocket(static_cast<SocketHandle>(handle));
    }
}

bool UdpSocket::Open(int port, std::string &error) {
#ifdef _WIN32
    static bool started = false;
    if (!started) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            error = "cannot start Windows sockets";
            return false;
        }
        started = true;
    }
#endif
    // (IPv6 with IPv4 too, where the system has it; or IPv4)
    SocketHandle s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    six = true;
    if (s != static_cast<SocketHandle>(-1)) {
        int off = 0;
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&off), sizeof(off));
        sockaddr_in6 any{};
        any.sin6_family = AF_INET6;
        any.sin6_port = htons(static_cast<uint16_t>(port));
        any.sin6_addr = in6addr_any;
        if (bind(s, reinterpret_cast<sockaddr *>(&any), sizeof(any)) != 0) {
            closesocket(s);
            s = static_cast<SocketHandle>(-1);
        }
    }
    if (s == static_cast<SocketHandle>(-1)) {
        six = false;
        s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in any{};
        any.sin_family = AF_INET;
        any.sin_port = htons(static_cast<uint16_t>(port));
        any.sin_addr.s_addr = htonl(INADDR_ANY);
        if (s == static_cast<SocketHandle>(-1) || bind(s, reinterpret_cast<sockaddr *>(&any), sizeof(any)) != 0) {
            error = "cannot use UDP port " + std::to_string(port) + " (is another copy of the game using it?)";
            if (s != static_cast<SocketHandle>(-1)) {
                closesocket(s);
            }
            return false;
        }
    }
#ifdef _WIN32
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    handle = static_cast<intptr_t>(s);
    return true;
}

bool UdpSocket::Resolve(const std::string &host, int port, NetAddress &address, std::string &error, bool fourOnly) {
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = fourOnly ? AF_INET : AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || !found) {
        error = "cannot find " + host;
        return false;
    }
    // (an IPv4 address as IPv6 sees it, for the socket that is both)
    const addrinfo *use = found;
    if (use->ai_family == AF_INET) {
        sockaddr_in6 mapped{};
        mapped.sin6_family = AF_INET6;
#ifdef SIN6_LEN
        mapped.sin6_len = sizeof(mapped); // (as received addresses have it, so the two compare equal)
#endif
        mapped.sin6_port = reinterpret_cast<const sockaddr_in *>(use->ai_addr)->sin_port;
        mapped.sin6_addr.s6_addr[10] = 0xFF;
        mapped.sin6_addr.s6_addr[11] = 0xFF;
        memcpy(&mapped.sin6_addr.s6_addr[12], &reinterpret_cast<const sockaddr_in *>(use->ai_addr)->sin_addr, 4);
        memcpy(address.storage.data(), &mapped, sizeof(mapped));
        address.length = sizeof(mapped);
        memcpy(address.four.data(), use->ai_addr, sizeof(sockaddr_in));
        address.hasFour = true;
    } else {
        memcpy(address.storage.data(), use->ai_addr, use->ai_addrlen);
        address.length = static_cast<int>(use->ai_addrlen);
    }
    freeaddrinfo(found);
    return true;
}

void UdpSocket::Split(const std::string &text, std::string &host, int &port) {
    host = text;
    const size_t colon = host.rfind(':');
    if (colon != std::string::npos && host.find(':') == colon) { // (ADDRESS:PORT; an IPv6 address alone has several)
        port = atoi(host.c_str() + colon + 1);
        host = host.substr(0, colon);
    } else if (host.size() > 2 && host[0] == '[') { // ([IPv6]:PORT)
        const size_t close = host.find(']');
        if (close != std::string::npos && close + 1 < host.size() && host[close + 1] == ':') {
            port = atoi(host.c_str() + close + 2);
        }
        host = host.substr(1, close == std::string::npos ? std::string::npos : close - 1);
    }
}

int UdpSocket::LocalPort() const {
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (getsockname(static_cast<SocketHandle>(handle), reinterpret_cast<sockaddr *>(&address), &length) != 0) {
        return 0;
    }
    return ntohs(address.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6 *>(&address)->sin6_port
                                               : reinterpret_cast<sockaddr_in *>(&address)->sin_port);
}

void UdpSocket::Send(const NetAddress &to, const uint8_t *data, size_t size) {
    const bool asFour = !six && to.hasFour;
    const int sent = static_cast<int>(sendto(static_cast<SocketHandle>(handle), reinterpret_cast<const char *>(data), static_cast<int>(size), 0,
                                             reinterpret_cast<const sockaddr *>(asFour ? to.four.data() : to.storage.data()),
                                             static_cast<socklen_t>(asFour ? sizeof(sockaddr_in) : to.length)));
    if (sent < 0 && !sendRefusedSaid) {
        // (once: the system refusing to send is what a firewall or a broken network looks like from here)
        sendRefusedSaid = true;
#ifdef _WIN32
        fprintf(stderr, "online: %s socket could not send (Windows sockets error %d)\n", name, WSAGetLastError());
#else
        fprintf(stderr, "online: %s socket could not send (%s)\n", name, strerror(errno));
#endif
    }
}

int UdpSocket::Receive(uint8_t *data, size_t size, NetAddress &from) {
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    const int got = static_cast<int>(recvfrom(static_cast<SocketHandle>(handle), reinterpret_cast<char *>(data), static_cast<int>(size), 0,
                                              reinterpret_cast<sockaddr *>(&address), &length));
    if (got < 0) {
        return -1;
    }
    from = NetAddress{};
    memcpy(from.storage.data(), &address, std::min<size_t>(length, sizeof(from.storage)));
    from.length = static_cast<int>(length);
    return got;
}

// The relay (RelaySocket, turn_client.h)

namespace {
    // (an address as IPv4, its IP in host order and its port: false for IPv6)
    bool AsFour(const NetAddress &address, uint32_t &ip, int &port) {
        sockaddr_storage stored{};
        memcpy(&stored, address.storage.data(), std::min<size_t>(sizeof(stored), address.storage.size()));
        if (stored.ss_family == AF_INET) {
            const auto *four = reinterpret_cast<const sockaddr_in *>(&stored);
            ip = ntohl(four->sin_addr.s_addr);
            port = ntohs(four->sin_port);
            return true;
        }
        if (stored.ss_family == AF_INET6) {
            const auto *six = reinterpret_cast<const sockaddr_in6 *>(&stored);
            const uint8_t *b = six->sin6_addr.s6_addr;
            static const uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
            if (memcmp(b, kMapped, 12) != 0) {
                return false;
            }
            ip = static_cast<uint32_t>(b[12]) << 24 | b[13] << 16 | b[14] << 8 | b[15];
            port = ntohs(six->sin6_port);
            return true;
        }
        return false;
    }
    std::string FourText(uint32_t ip, int port) {
        return portmap::Ip(ip) + ":" + std::to_string(port);
    }
    // (an IPv4 address, as the socket's received addresses have it: UdpSocket::Resolve)
    NetAddress FromFour(uint32_t ip, int port) {
        NetAddress address;
        std::string ignored;
        UdpSocket::Resolve(portmap::Ip(ip), port, address, ignored, true);
        return address;
    }
    bool Among(const std::vector<NetAddress> &list, const NetAddress &address) {
        return std::find(list.begin(), list.end(), address) != list.end();
    }
    bool NetDebug() {
        return getenv("SATRECOMP_NET_DEBUG") != nullptr;
    }
} // namespace

void RelaySocket::StartRelay(const std::vector<NetAddress> &list, const std::string &name, const std::string &secret, bool onlyRelay) {
    if (list.empty()) {
        return;
    }
    servers = list;
    user = name, password = secret;
    only = onlyRelay;
    std::string error;
    toServer.name = "the relay's";
    if (!toServer.Open(0, error)) {
        fprintf(stderr, "online: no relay: %s\n", error.c_str());
        return;
    }
    server = servers[0];
    next = 1;
    client.Start(user, password, NowMs(), static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    Tick();
}

std::string RelaySocket::RelayAddress() const {
    return client.Ready() ? FourText(client.RelayIp(), client.RelayPort()) : std::string();
}

void RelaySocket::Permit(const NetAddress &peer) {
    uint32_t ip = 0;
    int port = 0;
    if (client.Started() && AsFour(peer, ip, port)) {
        client.Permit(ip);
    }
}

bool RelaySocket::HeardThrough(const NetAddress &peer) const {
    return client.Ready() && Among(relayed, peer);
}

bool RelaySocket::HeardDirectly(const NetAddress &peer) const {
    return Among(direct, peer);
}

bool RelaySocket::Through(const NetAddress &peer) const {
    uint32_t ip = 0;
    int port = 0;
    if (!client.Ready() || peer == server || !AsFour(peer, ip, port) || !client.Reaches(ip)) {
        return false;
    }
    return only || (Among(relayed, peer) && !Among(direct, peer));
}

void RelaySocket::Tick() {
    if (!client.Started()) {
        return;
    }
    // (a server that hasn't answered the allocation in 1.2 seconds, or that failed before giving an address: the next,
    // which may be on a port this network lets through)
    const bool silent = client.Asking() && NowMs() - client.StartedAt() > 1200;
    if ((silent || (client.Failed() && client.RelayPort() == 0)) && next < servers.size()) {
        fprintf(stderr, "online: the relay server %zu of %zu: %s; trying the next\n", next, servers.size(),
                client.Failed() ? client.Why().c_str() : "no answer");
        server = servers[next++];
        client.Start(user, password, NowMs(), static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    }
    for (const auto &message : client.Tick(NowMs())) {
        toServer.Send(server, message.data(), message.size());
    }
    if (client.Failed() && !saidFailed) {
        saidFailed = true;
        fprintf(stderr, "online: the relay stopped: %s\n", client.Why().c_str());
    }
}

void RelaySocket::Send(const NetAddress &to, const uint8_t *data, size_t size) {
    uint32_t ip = 0;
    int port = 0;
    if (Through(to) && AsFour(to, ip, port)) {
        client.Permit(ip); // (its IP let through, for its answers: in `only`, the first packet to it says so)
        const std::vector<uint8_t> wrapped = client.Wrap(ip, port, data, size);
        toServer.Send(server, wrapped.data(), wrapped.size());
        if (NetDebug() && ++wrapsSaid <= 40) {
            fprintf(stderr, "relay: to %s through the relay (%zu bytes)\n", FourText(ip, port).c_str(), size);
        }
        return;
    }
    if (only && client.Ready()) {
        return; // (--net-relay only: nothing directly once the relay is there, as on a network that lets nothing else through)
    }
    if (NetDebug() && client.Started() && ++directSaid <= 40) {
        uint32_t i = 0;
        int p = 0;
        AsFour(to, i, p);
        fprintf(stderr, "relay: to %s directly (ready %d, failed %d)\n", FourText(i, p).c_str(), client.Ready(), client.Failed());
    }
    raw.Send(to, data, size);
}

void RelaySocket::SendRelayed(const NetAddress &to, const uint8_t *data, size_t size) {
    uint32_t ip = 0;
    int port = 0;
    if (!client.Ready() || to == server || !AsFour(to, ip, port) || !client.Reaches(ip)) {
        return;
    }
    client.Permit(ip);
    const std::vector<uint8_t> wrapped = client.Wrap(ip, port, data, size);
    toServer.Send(server, wrapped.data(), wrapped.size());
}

int RelaySocket::Receive(uint8_t *data, size_t size, NetAddress &from) {
    Tick();
    // (the relay's socket first: the TURN server's answers, and the other side's packets it passes on)
    while (client.Started()) {
        const int got = toServer.Receive(data, size, from);
        if (got < 0) {
            break;
        }
        if (!(from == server)) {
            continue; // (only the TURN server sends to it)
        }
        std::vector<uint8_t> payload;
        uint32_t ip = 0;
        int port = 0;
        const turn::Client::Took took = client.Take(data, static_cast<size_t>(got), payload, ip, port, NowMs());
        if (took != turn::Client::Took::Data || payload.size() > size) {
            Tick(); // (a request again, signed, at once)
            continue;
        }
        memcpy(data, payload.data(), payload.size());
        from = FromFour(ip, port);
        if (NetDebug() && ++dataSaid <= 40) {
            fprintf(stderr, "relay: from %s through the relay (%zu bytes)\n", FourText(ip, port).c_str(), payload.size());
        }
        if (!Among(relayed, from) && relayed.size() < 64) {
            relayed.push_back(from);
        }
        return static_cast<int>(payload.size());
    }
    for (;;) {
        const int got = raw.Receive(data, size, from);
        if (got < 0) {
            return got;
        }
        turn::Parsed stun;
        if (only && client.Ready() && !turn::Parse(data, static_cast<size_t>(got), stun)) {
            continue; // (--net-relay only: a packet of the other side's that came directly is not taken)
        }
        if (!Among(direct, from) && direct.size() < 64) {
            direct.push_back(from);
        }
        return got;
    }
}

// The session

void Netplay::Send(const std::vector<uint8_t> &packet) {
    SendTo(peer, packet);
}

void Netplay::SendTo(const NetAddress &to, const std::vector<uint8_t> &packet) {
    if (settings.fakeLoss && static_cast<int>((random = random * 6364136223846793005ull + 1442695040888963407ull) >> 33) % 100 < settings.fakeLoss) {
        return;
    }
    if (settings.fakeLag || settings.fakeJitter) {
        random = random * 6364136223846793005ull + 1442695040888963407ull;
        const int jitter = settings.fakeJitter ? static_cast<int>((random >> 33) % (2 * settings.fakeJitter + 1)) - settings.fakeJitter : 0;
        // (in the order they are due: Pump sends from the front until one is not)
        const uint64_t due = NowMs() + static_cast<uint64_t>(std::max(0, settings.fakeLag + jitter));
        late.insert(std::upper_bound(late.begin(), late.end(), due, [](uint64_t time, const Late &item) { return time < item.due; }),
                    {due, to, packet});
        return;
    }
    socket.Send(to, packet.data(), packet.size());
}

namespace {
    // The features as the match has them: the joining side takes the host's (NetShare::Host); both turn off the rest
    void Settle(NetGame &game, bool hosting, const std::map<std::string, int> &host) {
        for (const recomp::FeatureInfo &feature : satrecomp::FeatureList()) {
            switch (NetShared(feature.name, feature.category)) {
            case NetShare::Host:
                if (!hosting) {
                    const auto it = host.find(feature.name);
                    game.SetFeatureForNow(feature.name, it == host.end() ? 0 : it->second);
                }
                break;
            case NetShare::Off: game.SetFeatureForNow(feature.name, 0); break;
            default: break;
            }
        }
    }
} // namespace

void Netplay::StartAt(int frames) {
    delay = std::clamp(frames, 0, kMostAhead); // (the first `delay` frames: nobody's controls)
    localUpTo = remoteUpTo = static_cast<uint64_t>(delay);
}

// The welcome for the one who has come: the delay, the features that change play, and the board's memories (the
// host's settings), which the joining side takes for the match; both then start the board from its reset
void Netplay::Welcome(NetGame &game) {
    Writer welcome(kWelcome);
    welcome.U16(kProtocol);
    welcome.U8(static_cast<uint8_t>(delay));
    std::string features;
    for (const recomp::FeatureInfo &feature : satrecomp::FeatureList()) {
        if (NetShared(feature.name, feature.category) == NetShare::Host && game.Feature(feature.name)) {
            features += feature.name + "=" + std::to_string(game.Feature(feature.name)) + ",";
        }
    }
    welcome.Text(features);
    const std::vector<uint8_t> raw = game.BoardMemories();
    uLongf packed = compressBound(static_cast<uLong>(raw.size()));
    state.resize(packed);
    compress2(state.data(), &packed, raw.data(), static_cast<uLong>(raw.size()), 6);
    state.resize(packed);
    stateSize = raw.size();
    chunks = static_cast<uint32_t>((state.size() + kChunk - 1) / kChunk);
    welcome.U32(static_cast<uint32_t>(stateSize));
    welcome.U32(static_cast<uint32_t>(state.size()));
    welcome.Text(game.SetName());
    welcome.Text(settings.name);
    greeting = welcome.out;
}

bool Netplay::Begin(NetGame &game, std::string &error) {
    if (!socket.Open(settings.hosting ? settings.port : 0, error)) {
        return false;
    }
    local = settings.hosting ? 0 : 1;
    remote = 1 - local;
    build = game.BuildHash();
    gameId = game.GameId();
    gameName = game.GameName();
    fprintf(stderr, "online: %s %s, protocol %d, game signature %08x\n", gameId.c_str(), kVersion, kProtocol, build);
    fprintf(stderr, "online: the game's UDP socket: port %d, %s\n", socket.LocalPort(), socket.Six() ? "IPv6 with IPv4" : "IPv4");
    began = NowMs();
    if (settings.hosting) {
        StartAt(settings.delay);
        Settle(game, true, {});
        waiting = "Waiting for the other player (UDP port " + std::to_string(settings.port) + ")";
    } else {
        Writer hello(kHello);
        hello.U16(kProtocol);
        hello.Text(gameId);
        hello.U32(build);
        hello.Text(kVersion);
        hello.Text(settings.name);
        hello.Text(JoinParts(game.BuildParts())); // (after the name: a copy that sends none is still read)
        greeting = hello.out;
        // A match's code (K7Q-M2X: six letters and digits), or the host's address
        joinCode = CodeOf(settings.address);
        if (!joinCode.empty()) {
            if (settings.service == "off" || settings.service.empty()) {
                error = "Joining by a code needs the online service, which --net-service off turned off.";
                return false;
            }
            intro = Intro::Stun;
            waiting = "Joining match " + Spaced(joinCode);
        } else {
            std::string host;
            int hostPort = settings.port;
            UdpSocket::Split(settings.address, host, hostPort);
            if (!UdpSocket::Resolve(host, hostPort, peer, error)) {
                return false;
            }
            candidates = {peer};
            joinPort = hostPort;
            // (an address typed: no introduction, so no relay or router's forward here: the host's address is tried)
            waiting = "Joining " + host + " (UDP port " + std::to_string(hostPort) + ")";
        }
    }
    if (settings.hosting && settings.service != "off" && !settings.service.empty()) {
        intro = Intro::Stun;
    }
    if (intro == Intro::Stun) {
        // (the STUN servers' addresses looked up on another thread: a name can take a while, or fail, offline)
        stunLookup = std::async(std::launch::async, [] {
            std::vector<NetAddress> found;
            for (const auto &[host, port] : {std::pair<const char *, int>{"stun.cloudflare.com", 3478}, {"stun.l.google.com", 19302}}) {
                NetAddress address;
                std::string ignored;
                // (IPv4: the address a router changes, which the other side must be told)
                if (UdpSocket::Resolve(host, port, address, ignored, true)) {
                    found.push_back(address);
                }
            }
            return found;
        });
        stunBegan = NowMs();
        if (settings.forward && settings.relay != 1) {
            // (the router asked to forward a port to the game's, on another thread: up to 2.8 seconds)
            forwardLookup = std::async(std::launch::async, [port = socket.LocalPort()] { return portmap::Open(port, 2800); });
        } else if (!settings.forward) {
            fprintf(stderr, "online: no forward from the router: --net-forward off\n");
        }
    }
    fprintf(stderr, "online: %s\n", waiting.c_str());
    return true;
}

namespace {
    // The service asked (method, its URL, a JSON body or none) with the system's curl, started with no window of its
    // own (recomp-common's run_program): the status (0: no answer) and the body
    std::pair<int, std::string> Http(const std::string &method, const std::string &url, const std::string &body) {
        std::vector<std::string> args = {"-sS", "--max-time", "10", "-X", method, "-H", "content-type: application/json", "-w", "\n%{http_code}"};
        if (!body.empty()) {
            args.push_back("--data-binary");
            args.push_back(body);
        }
        args.push_back(url);
        std::string text;
        const int exitCode = launcher::run_program(launcher::curl_program(), args, &text);
        if (getenv("SATRECOMP_NET_DEBUG")) {
            fprintf(stderr, "online: %s %s: curl %d: %s\n", method.c_str(), url.c_str(), exitCode, text.c_str());
        }
        const size_t line = text.rfind('\n');
        if (exitCode != 0 || line == std::string::npos) {
            return {0, ""};
        }
        return {atoi(text.c_str() + line + 1), text.substr(0, line)};
    }
} // namespace

namespace {
    // The addresses the other side said, by kind, for the log (not the addresses: a log is shared): "3 of the host's
    // addresses (1 on the internet, 2 on a home network)"
    std::string Kinds(const std::vector<NetAddress> &list, const char *whose) {
        size_t open = 0, home = 0;
        for (const NetAddress &address : list) {
            uint32_t ip = 0;
            int port = 0;
            const bool four = AsFour(address, ip, port);
            (four && portmap::Private(ip) ? home : open)++;
        }
        return std::to_string(list.size()) + " of " + whose + " address" + (list.size() == 1 ? "" : "es") + " (" + std::to_string(open) +
               " on the internet, " + std::to_string(home) + " on a home network)";
    }
} // namespace

std::string Netplay::Addresses() const {
    // (where the internet saw this socket, and its address on each of this machine's networks)
    std::vector<std::string> list;
    const std::string relayed = socket.RelayAddress();
    if (settings.relay == 1 && !relayed.empty()) {
        return "[\"" + relayed + "\"]"; // (--net-relay only: the relay's alone)
    }
    if (!seenAs.empty()) {
        list.push_back(seenAs);
    }
    if (forward.ok && forward.external != seenAs) {
        list.push_back(forward.external); // (the router's forward: reached directly, whatever the router lets in)
    }
    if (!relayed.empty()) {
        list.push_back(relayed); // (the relay's: the other side's packets to it come here through the relay)
    }
    for (const launcher::LocalAddress &here : launcher::local_addresses()) {
        list.push_back(here.address + ":" + std::to_string(socket.LocalPort()));
    }
    std::string json = "[";
    for (size_t i = 0; i < list.size() && i < 8; i++) {
        json += (i ? ",\"" : "\"") + list[i] + "\"";
    }
    return json + "]";
}

bool Netplay::TakeStun(const uint8_t *data, int size, const NetAddress &from) {
    // A binding success (0x0101) for our request: its XOR-MAPPED-ADDRESS (0x0020), IPv4
    if (size < 20 || data[0] != 0x01 || data[1] != 0x01 || memcmp(data + 8, stunId.data(), 12) != 0) {
        return false;
    }
    for (int at = 20; at + 4 <= size;) {
        const int type = data[at] << 8 | data[at + 1], length = data[at + 2] << 8 | data[at + 3];
        if (type == 0x0020 && length >= 8 && at + 12 <= size && data[at + 5] == 0x01) {
            const int port = (data[at + 6] << 8 | data[at + 7]) ^ (kStunCookie >> 16);
            const uint32_t ip = (static_cast<uint32_t>(data[at + 8]) << 24 | data[at + 9] << 16 | data[at + 10] << 8 | data[at + 11]) ^ kStunCookie;
            const std::string seen = std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." + std::to_string((ip >> 8) & 0xFF) + "." +
                     std::to_string(ip & 0xFF) + ":" + std::to_string(port);
            if (seenAs.empty()) {
                seenAs = seen;
                seenBy = from;
                stunFirst = NowMs();
                moved = keeping; // (no server answered before the code was asked for: told now)
            } else if (keeping && from == seenBy && seen != seenAs) {
                fprintf(stderr, "online: the internet sees this machine at %s now (it was %s)\n", seen.c_str(), seenAs.c_str());
                seenAs = seen;
                moved = strict != 1; // (a strict router's is no use to the other side, whichever it is)
            }
            // (which server said it: with two answers, whether they saw the same address)
            stunSeen.resize(stunServers.size());
            for (size_t n = 0; n < stunServers.size(); ++n) {
                if (stunServers[n] == from) {
                    stunSeen[n] = seen;
                }
            }
            if (strict < 0 && stunSeen.size() >= 2 && !stunSeen[0].empty() && !stunSeen[1].empty()) {
                strict = stunSeen[0] != stunSeen[1];
                fprintf(stderr, "online: the network %s (STUN: %s, %s)\n",
                        strict ? "looks strict: each server saw another port, so direct connections may fail (the router's forward "
                                 "or the relay will be needed)"
                               : "keeps one address",
                        stunSeen[0].c_str(), stunSeen[1].c_str());
            }
            return true;
        }
        at += 4 + ((length + 3) & ~3);
    }
    return true;
}

void Netplay::AskStun(uint64_t now) {
    // (a binding request: a type, no length, the cookie and a transaction id of our own)
    for (uint8_t &b : stunId) {
        b = static_cast<uint8_t>((random = random * 6364136223846793005ull + 1442695040888963407ull) >> 56);
    }
    std::vector<uint8_t> request = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    request.insert(request.end(), stunId.begin(), stunId.end());
    for (const NetAddress &server : stunServers) {
        socket.Send(server, request.data(), request.size());
    }
    stunSent = now;
}

void Netplay::KeepOpen(uint64_t now) {
    if (!stunServers.empty() && now - stunSent > 15000) {
        keeping = true;
        AskStun(now);
    }
}

void Netplay::Renew() {
    moved = false;
    settings.renewCode = code.substr(0, 3) + code.substr(4);
    settings.renewSecret = secret;
    intro = Intro::Stun;
}

void Netplay::Punched(const NetAddress &from) {
    if (joinCode.empty() || welcomed || learned >= 8 || std::find(candidates.begin(), candidates.end(), from) != candidates.end()) {
        return;
    }
    learned++;
    candidates.push_back(from);
    socket.Permit(from);
    SendTo(from, greeting);
    fprintf(stderr, "online: the host was heard from another address than it told: trying that too\n");
}

// A step of the introduction (see Intro); false and `error` when joining by a code cannot go on
bool Netplay::Introduce(uint64_t now, std::string &error) {
    const std::string service = settings.service;
    const auto ask = [&](const std::string &method, const std::string &path, const std::string &body) {
        askedAt = now;
        asking = std::async(std::launch::async, [method, url = service + path, body] {
            const auto [status, text] = Http(method, url, body);
            return HttpAnswer{status, text};
        });
    };
    const auto answered = [&] { return asking.valid() && asking.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    const std::string about = "\"game\":\"" + gameId + "\",\"title\":\"" + gameName + "\",\"version\":\"" + kVersion + "\",\"protocol\":" +
                              std::to_string(Netplay::kLobbyProtocol) +
                              ",\"build\":\"" + std::to_string(build) + "\"";
    if (getenv("SATRECOMP_NET_DEBUG")) {
        static int last = -1;
        if (last != static_cast<int>(intro)) {
            fprintf(stderr, "online: intro %d, stun servers %zu, seen as '%s'\n", static_cast<int>(intro), stunServers.size(), seenAs.c_str());
            last = static_cast<int>(intro);
        }
    }
    switch (intro) {
    case Intro::Off: return true;
    case Intro::Done:
        if (settings.hosting && !found && !code.empty()) {
            KeepOpen(now);
            if (now - joinedAt > 30000) {
                // (they joined by the code but never came, or went: the service has room for someone again)
                fprintf(stderr, "online: the player who joined did not come: the code is open again\n");
                Renew();
            }
        }
        return true;
    case Intro::Stun:
        if (!relayAsked && settings.relay >= 0) {
            // (the relay's server and credentials, on another thread: from the service, or SATRECOMP_NET_RELAY's)
            relayAsked = true;
            relayAskedAt = now;
            relayLookup = std::async(std::launch::async, [url = service + "/v1/relay?game=" + gameId] {
                RelayGrant grant;
                const char *fixed = getenv("SATRECOMP_NET_RELAY");
                if (fixed && *fixed) {
                    // ("HOST:PORT USER PASSWORD", or "HOST:PORT,HOST:PORT USER PASSWORD")
                    std::string words[3];
                    size_t at = 0;
                    const std::string text = fixed;
                    for (std::string &word : words) {
                        const size_t start = text.find_first_not_of(' ', at);
                        if (start == std::string::npos) {
                            break;
                        }
                        at = std::min(text.find(' ', start), text.size());
                        word = text.substr(start, at - start);
                    }
                    grant.where = words[0], grant.user = words[1], grant.password = words[2];
                } else {
                    const auto [status, body] = Http("GET", url, "");
                    if (status != 200) {
                        grant.why = status ? "the online service has no relay (" + std::to_string(status) + ")"
                                           : "the online service did not answer about the relay";
                        return grant;
                    }
                    // (every server: "servers", the UDP ports to try in turn; "server" alone from an older service)
                    for (const std::string &one : JsonList(body, "servers")) {
                        grant.where += (grant.where.empty() ? "" : ",") + one;
                    }
                    if (grant.where.empty()) {
                        grant.where = JsonText(body, "server");
                    }
                    grant.user = JsonText(body, "username");
                    grant.password = JsonText(body, "credential");
                }
                for (size_t at = 0; at <= grant.where.size() && grant.servers.size() < 4;) {
                    const size_t end = std::min(grant.where.find(',', at), grant.where.size());
                    std::string host, error;
                    int port = 3478;
                    UdpSocket::Split(grant.where.substr(at, end - at), host, port);
                    NetAddress server;
                    if (!host.empty() && UdpSocket::Resolve(host, port, server, error, true)) {
                        grant.servers.push_back(server);
                    }
                    at = end + 1;
                }
                grant.ok = !grant.servers.empty() && !grant.user.empty();
                if (!grant.ok) {
                    grant.why = "the relay's server was not found (" + grant.where + ")";
                }
                return grant;
            });
        } else if (!relayAsked) {
            relayAsked = true;
            fprintf(stderr, "online: no relay: --net-relay off\n");
        }
        if (stunServers.empty() && stunLookup.valid() && stunLookup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            stunServers = stunLookup.get();
        }
        // (until the first answer, and a moment more for the other server's, to know whether the network is strict)
        if ((seenAs.empty() || (strict < 0 && now - stunFirst < 500)) && now - stunBegan < 3000) {
            if (!stunServers.empty() && now - stunSent > 400) {
                AskStun(now);
            }
            return true;
        }
        if (!stunSaid) {
            // (the check over without its verdict: said too, so a log shows why there is none)
            stunSaid = true;
            size_t heard = 0;
            for (const std::string &seen : stunSeen) {
                heard += !seen.empty();
            }
            if (stunServers.empty()) {
                fprintf(stderr, "online: network check: the STUN servers' names were not found (no DNS?)\n");
            } else if (strict < 0) {
                fprintf(stderr, "online: network check: %zu of %zu STUN servers answered in 3 seconds%s%s%s\n", heard, stunServers.size(),
                        seenAs.empty() ? "" : " (seen as ", seenAs.c_str(), seenAs.empty() ? "" : ")");
                if (!heard) {
                    fprintf(stderr, "online: network check: no UDP answer came back: a firewall (Windows: \"Allow an app through "
                                    "firewall\") or the network may be stopping this game's UDP\n");
                }
            }
        }
        // (the router's forward: as long as it takes, up to 3 seconds from the start (portmap::Open's own time))
        if (forwardLookup.valid() && !forwardTold) {
            if (forwardLookup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                forwardTold = true;
                forward = forwardLookup.get();
                if (!forward.ok && forward.made && forward.external.empty() && !seenAs.empty()) {
                    // (a router that made the forward but doesn't say its own address: the one the STUN servers saw,
                    // which is the router's, as long as it is the internet's)
                    const std::string ip = seenAs.substr(0, seenAs.rfind(':'));
                    if (!portmap::Private(portmap::ParseIp(ip))) {
                        forward.external = ip + ":" + std::to_string(forward.externalPort);
                        forward.ok = true;
                        forward.how += " (its address outside as the STUN servers saw it)";
                    }
                }
                if (forward.ok) {
                    fprintf(stderr, "online: the router forwards a port: %s at %s, %s to this machine's UDP port %d\n", forward.how.c_str(),
                            forward.router.c_str(), forward.external.c_str(), forward.localPort);
                } else {
                    fprintf(stderr, "online: no forward from the router: %s\n", forward.why.c_str());
                }
            } else if (now - stunBegan < 3000) {
                return true;
            } else {
                forwardTold = true; // (taken when it comes, by ~Netplay, to take the forward away)
                fprintf(stderr, "online: no forward from the router: no answer in time\n");
            }
        }
        // (the relay: its server, then an address there, for a moment (3 seconds from the start for the server, 4 more
        // for the address: 1.2 at each of its servers that doesn't answer), or the match goes on without)
        if (relayLookup.valid() && !relayTold) {
            if (relayLookup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                relayTold = true;
                const RelayGrant grant = relayLookup.get();
                if (grant.ok) {
                    socket.StartRelay(grant.servers, grant.user, grant.password, settings.relay == 1);
                    relayStartedAt = now;
                } else {
                    fprintf(stderr, "online: no relay: %s\n", grant.why.c_str());
                }
            } else if (now - relayAskedAt < 3000) {
                return true;
            } else {
                relayTold = true; // (the answer, when it comes, is not waited for)
                fprintf(stderr, "online: no relay: the online service did not answer about it in time\n");
            }
        }
        if (socket.RelayStarted() && !socket.RelayReady() && !socket.RelayFailed() && now - relayStartedAt < 4000) {
            return true; // (its server's answers are read with the rest: Waiting)
        }
        if (socket.RelayStarted() && relayStartedAt) {
            relayStartedAt = 0; // (said once)
            if (socket.RelayReady()) {
                fprintf(stderr, "online: relay address %s%s\n", socket.RelayAddress().c_str(),
                        settings.relay == 1 ? " (every packet through it)" : " (the last resort, if no direct way works)");
            } else {
                fprintf(stderr, "online: no relay: %s\n", socket.RelayFailed() ? socket.RelayWhy().c_str() : "no address in time");
            }
        }
        // (with where the internet sees us, or without: then only the addresses of this machine's networks)
        if (settings.hosting) {
            const std::string again = settings.renewCode.empty() ? ""
                                      : "\"code\":\"" + settings.renewCode + "\",\"secret\":\"" + settings.renewSecret + "\",";
            std::string listed;
            if (settings.listed || !settings.invite.empty()) {
                // (the name, as JSON text: quotes and backslashes escaped, control characters left out)
                std::string name;
                for (const char c : settings.name) {
                    if (c == '"' || c == '\\') {
                        name += '\\';
                    }
                    if (static_cast<unsigned char>(c) >= 0x20) {
                        name += c;
                    }
                }
                listed = std::string(settings.listed ? ",\"listed\":true" : "") + ",\"name\":\"" + name + "\"";
            }
            // (a player invited from the waiting room: ids, hex digits)
            if (!settings.invite.empty()) {
                listed += ",\"invite\":\"" + settings.invite + "\",\"from\":\"" + settings.from + "\"";
            }
            ask("POST", "/v1/host", "{" + again + about + listed + ",\"addresses\":" + Addresses() + "}");
        } else {
            ask("POST", "/v1/join/" + joinCode, "{" + about + ",\"addresses\":" + Addresses() + "}");
        }
        intro = Intro::Asking;
        return true;
    case Intro::Asking: {
        if (!answered()) {
            return true;
        }
        const HttpAnswer answer = asking.get();
        if (settings.hosting) {
            if (answer.status == 200 && !JsonText(answer.body, "code").empty()) {
                code = Spaced(JsonText(answer.body, "code"));
                secret = JsonText(answer.body, "secret");
                waiting = "Waiting for the other player"; // (the code said under it, and the lobby: Port::Tick)
                fprintf(stderr, "online: the match's code is %s%s\n", code.c_str(), seenAs.empty() ? "" : (" (seen at " + seenAs + ")").c_str());
                codeAt = now;
                intro = Intro::Polling;
            } else if (!code.empty()) {
                // (the code asked for again, the network down for a moment, say: tried again after the next question)
                fprintf(stderr, "online: the code not renewed yet: the online service did not answer (%d)\n", answer.status);
                moved = true;
                intro = Intro::Polling;
            } else {
                fprintf(stderr, "online: no code: the online service did not answer (%d)\n", answer.status);
                intro = Intro::Off; // (the host's address still works)
            }
            return true;
        }
        if (answer.status == 200) {
            for (const std::string &text : JsonList(answer.body, "addresses")) {
                std::string host;
                int port = 0;
                NetAddress address;
                std::string ignored;
                UdpSocket::Split(text, host, port);
                if (port && UdpSocket::Resolve(host, port, address, ignored)) {
                    candidates.push_back(address);
                    socket.Permit(address); // (its IP let through the relay, when there is one)
                }
            }
            if (candidates.empty()) {
                error = "The host of that match can't be reached.";
                return false;
            }
            fprintf(stderr, "online: match %s: trying %s\n", Spaced(joinCode).c_str(), Kinds(candidates, "the host's").c_str());
            began = now; // (30 seconds from here to hear from the host)
            intro = Intro::Done;
            return true;
        }
        error = answer.status == 404   ? "There's no match with the code " + Spaced(joinCode) + " (codes last 30 minutes)."
                : answer.status == 409 ? JsonText(answer.body, "error")
                                       : "Couldn't reach the online service (is this machine on the internet?).";
        return false;
    }
    case Intro::Polling: {
        KeepOpen(now);
        // (hosting: asked until someone has joined, every 2 seconds, then 5 after two minutes and 10 after ten, the
        // most the joiner's 30 seconds of waiting allow; then their addresses are sent to)
        if (asking.valid()) {
            if (!answered()) {
                return true;
            }
            const HttpAnswer answer = asking.get();
            if (answer.status == 200 && JsonTrue(answer.body, "joined")) {
                candidates.clear(); // (an earlier one's, who never came)
                joinedAt = now;
                for (const std::string &text : JsonList(answer.body, "addresses")) {
                    std::string host;
                    int port = 0;
                    NetAddress address;
                    std::string ignored;
                    UdpSocket::Split(text, host, port);
                    if (port && UdpSocket::Resolve(host, port, address, ignored)) {
                        candidates.push_back(address);
                        socket.Permit(address); // (its IP let through the relay, when there is one)
                    }
                }
                candidatesAt = now;
                fprintf(stderr, "online: someone joined by the code: trying %s\n", Kinds(candidates, "their").c_str());
                intro = Intro::Done;
                return true;
            }
            if (answer.status == 200 && invitation.empty()) {
                invitation = JsonText(answer.body, "invite");
            }
            if (answer.status == 404) {
                // (the code has run out (30 minutes): the same one had again, for whoever was given it, and asked on)
                fprintf(stderr, "online: the code ran out: asking for it again\n");
                Renew();
                return true;
            }
            if (answer.status == 200 && moved && !found) {
                Renew(); // (this machine's address changed, and nobody has joined: the service told, with the same code)
                return true;
            }
        }
        const uint64_t waited = now - codeAt;
        if (now - askedAt > (waited < 120000 || moved ? 2000u : waited < 600000 ? 5000u : 10000u)) {
            ask("GET", "/v1/host/" + code.substr(0, 3) + code.substr(4) + "?secret=" + secret, "");
        }
        return true;
    }
    }
    return true;
}

int Netplay::Waiting(NetGame &game, std::string &error) {
    Pump();
    uint8_t packet[2048];
    NetAddress from;
    const uint64_t now = NowMs();
    if (!Introduce(now, error)) {
        return -1;
    }
    if (settings.hosting) {
        int got;
        while ((got = socket.Receive(packet, sizeof(packet), from)) >= 0) {
            if (TakeStun(packet, got, from) || got < 5 || memcmp(packet, kMagic, 4)) {
                continue;
            }
            Reader in(packet, static_cast<size_t>(got));
            if (packet[4] == kHello && (!found || from == peer)) {
                const uint16_t protocol = in.U16();
                const std::string theirGame = in.Text();
                const uint32_t theirs = in.U32();
                const std::string version = in.Text();
                const std::string name = in.Text();
                const std::string parts = in.Text();
                std::string why;
                if (protocol == kProtocol && version != kVersion) {
                    why = "The other player has version " + version + " and this one " + kVersion + ": both need the same version.";
                } else if (protocol != kProtocol) {
                    why = "The two copies of the game are different versions: update both.";
                } else if (theirGame != gameId) {
                    why = "The other player started " + theirGame + ", this side " + gameId + ".";
                } else if (theirs != build) {
                    why = PartsDiffer(SplitParts(parts), game.BuildParts());
                    if (why.empty()) {
                        why = "The two copies of the game are different builds: use the same release on both.";
                    }
                }
                if (!why.empty()) {
                    Writer refuse(kRefuse);
                    refuse.Text(why);
                    socket.Send(from, refuse.out.data(), refuse.out.size());
                    fprintf(stderr, "online: turned away a player: %s\n", why.c_str());
                    continue;
                }
                if (!found) {
                    peer = from;
                    found = true;
                    theirName = name;
                    chunksHad = 0;
                    Welcome(game);
                    fprintf(stderr, "online: the other player is here (heard %s)\n",
                            socket.HeardThrough(from) ? "through this side's relay" : "directly");
                }
                lastHeard = now;
                Send(greeting);
                sent = now;
            } else if (found && from == peer && packet[4] == kControls) {
                Take(packet, static_cast<size_t>(got)); // (they have the welcome: the match is on)
                break;
            } else if (found && from == peer && packet[4] == kPieceAck) {
                chunksHad = std::max(chunksHad, in.U32());
                lastHeard = now;
            } else if (found && from == peer && packet[4] == kBye) {
                found = false; // (they left before it began)
                chunksHad = 0;
            } else if (found && from == peer && packet[4] == kRefuse) {
                // (their game can't play the match as this one is set: said on the waiting screen, and still hosting)
                found = false;
                chunksHad = 0;
                const std::string why = in.Text();
                fprintf(stderr, "online: a player could not join: %s\n", why.c_str());
                waiting = "A player could not join. " + why;
            }
        }
        if (got >= 0) {
            lastHeard = now;
            BeginSet(game);
            fprintf(stderr, "online: the match is on: you are player 1 (%d frame%s of delay)\n", delay, delay == 1 ? "" : "s");
            SayReached();
            return 1;
        }
        if (found && now - lastHeard > 5000) {
            // (they went quiet before it began: waited for again, and the game, if it is played meanwhile, goes on)
            fprintf(stderr, "online: the other player went quiet before the match began\n");
            found = false;
            chunksHad = 0;
        }
        if (found && now - sent > 250 && chunksHad == 0) {
            Send(greeting);
            sent = now;
        }
        // (the state, in pieces: those the other side hasn't said it has, a window at a time, again until it has them)
        if (found && chunksHad < chunks && now - chunkSent > 40) {
            for (uint32_t n = chunksHad; n < chunks && n < chunksHad + 32; n++) {
                Writer piece(kPiece);
                piece.U32(n);
                const size_t at = static_cast<size_t>(n) * kChunk;
                piece.Bytes(state.data() + at, std::min(kChunk, state.size() - at));
                Send(piece.out);
            }
            chunkSent = now;
        }
        // (someone joined by the code: packets their way, which open this side's router to their hello)
        if (!found && !candidates.empty() && now - punchedAt > 250) {
            Writer punch(kPunch);
            for (const NetAddress &to : candidates) {
                SendTo(to, punch.out);
                // (nobody yet after a while: from the relay's address too, for two networks that let only the relay's
                // packets through. The joining side hears it through its own relay, and answers that way)
                if (now - candidatesAt > kRelayAfter) {
                    socket.SendRelayed(to, punch.out.data(), punch.out.size());
                }
            }
            punchedAt = now;
        }
        return 0;
    }
    // Joining: the hello every quarter second to each of the host's addresses until the welcome comes (for 30 seconds)
    if (intro != Intro::Off && intro != Intro::Done) {
        int got;
        while ((got = socket.Receive(packet, sizeof(packet), from)) >= 0) {
            TakeStun(packet, got, from);
        }
        return 0;
    }
    if (!welcomed && now - began > 30000) {
        fprintf(stderr, "online: nothing came from %s in 30 seconds%s\n", Kinds(candidates, "the host's").c_str(),
                socket.RelayReady() ? ", nor through this side's relay" : "");
        error = joinCode.empty()
                    ? "The host did not answer. Is it waiting, and can this machine reach it on UDP port " + std::to_string(joinPort) + "?"
                    : "The host of match " + Spaced(joinCode) + " did not answer over UDP. Check that the host is still waiting." +
                          (strict == 1 ? std::string("\n\nThis network looks strict: its router gives each place it sends to a port of its own (a "
                                                     "symmetric or carrier-grade NAT), so most direct connections can't be made from it. Try "
                                                     "another network, such as a phone's hotspot.")
                           : strict == 0 ? std::string("\n\nThis network looks fine for online play, so the host's network may be the one blocking it.")
                                         : std::string());
        return -1;
    }
    if (welcomed && now - lastHeard > 10000) {
        error = "Lost the connection to the host.";
        return -1;
    }
    if (now - sent > (welcomed ? 100 : 250)) {
        if (welcomed) {
            Writer ack(kPieceAck);
            ack.U32(chunksHad);
            Send(ack.out);
        } else {
            for (const NetAddress &to : candidates) {
                SendTo(to, greeting);
            }
        }
        sent = now;
    }
    int got;
    while ((got = socket.Receive(packet, sizeof(packet), from)) >= 0) {
        if (TakeStun(packet, got, from) || got < 5 || memcmp(packet, kMagic, 4)) {
            continue;
        }
        if (packet[4] == kPunch) {
            Punched(from);
            continue;
        }
        Reader in(packet, static_cast<size_t>(got));
        if (packet[4] == kRefuse) {
            error = in.Text();
            return -1;
        }
        if (packet[4] == kPiece && welcomed && from == peer) {
            lastHeard = now;
            const uint32_t n = in.U32();
            const size_t size = in.U16();
            const size_t at = static_cast<size_t>(n) * kChunk;
            if (n < chunks && in.Has(size) && at + size <= state.size()) {
                memcpy(state.data() + at, in.at, size);
                had[n] = true;
                while (chunksHad < chunks && had[chunksHad]) {
                    chunksHad++;
                }
            }
            if (chunksHad == chunks) {
                // (all here: the host's game, as this side's)
                std::vector<uint8_t> raw(stateSize);
                uLongf size = static_cast<uLongf>(stateSize);
                if (uncompress(raw.data(), &size, state.data(), static_cast<uLong>(state.size())) != Z_OK || size != stateSize) {
                    error = "The host's game did not come whole.";
                    return -1;
                }
                if (!game.TakeBoardMemories(raw)) {
                    error = "The host's board settings did not fit this game.";
                    return -1;
                }
                lastHeard = now;
                BeginSet(game);
                fprintf(stderr, "online: the match is on: you are player 2 (%d frame%s of delay)\n", delay, delay == 1 ? "" : "s");
                SayReached();
                return 1;
            }
            continue;
        }
        if (packet[4] != kWelcome || welcomed) {
            continue;
        }
        peer = from;
        lastHeard = now;
        fprintf(stderr, "online: the host's welcome came %s\n", socket.HeardThrough(from) ? "through this side's relay" : "directly");
        if (in.U16() != kProtocol) {
            error = "The two copies of the game are different versions: update both.";
            return -1;
        }
        StartAt(in.U8());
        std::map<std::string, int> host;
        const std::string features = in.Text();
        for (size_t at = 0; at < features.size();) {
            const size_t comma = std::min(features.find(',', at), features.size());
            const std::string item = features.substr(at, comma - at);
            const size_t eq = item.find('=');
            if (eq != std::string::npos) {
                host[item.substr(0, eq)] = atoi(item.c_str() + eq + 1);
            }
            at = comma + 1;
        }
        Settle(game, false, host);
        if (const std::string cannot = game.CannotFollow(host); !cannot.empty()) {
            // (the host told why too: its match ends with these words)
            Writer refuse(kRefuse);
            refuse.Text("The other player's game can't play the match as yours is set: " + cannot);
            for (int n = 0; n < 3; n++) {
                socket.Send(peer, refuse.out.data(), refuse.out.size());
            }
            error = cannot;
            return -1;
        }
        stateSize = in.U32();
        state.assign(in.U32(), 0);
        if (!in.ok || stateSize == 0 || state.empty() || state.size() > (16u << 20)) {
            error = "The host's welcome did not make sense.";
            return -1;
        }
        // (the host's set: where this side's is another region's, the match is played as the host's)
        const std::string hostSet = in.Text();
        theirName = in.Text();
        if (!in.ok) {
            error = "The host's welcome did not make sense.";
            return -1;
        }
        if (hostSet != game.SetName()) {
            fprintf(stderr, "online: playing the host's set, %s\n", hostSet.c_str());
        }
        chunks = static_cast<uint32_t>((state.size() + kChunk - 1) / kChunk);
        had.assign(chunks, false);
        welcomed = true;
        sent = 0; // (the first ack at once)
    }
    return 0;
}

std::string Netplay::Name(int player) const {
    return Printable(player == local ? settings.name : theirName, kNameMost);
}

void Netplay::Say(const std::string &text) {
    const std::string line = Printable(text, kChatMost);
    if (!line.empty()) {
        unheard.push_back({said++, line});
        SendChat(0);
    }
}

std::vector<std::string> Netplay::TakeHeard() {
    std::vector<std::string> taken;
    taken.swap(heard);
    return taken;
}

// The lines the other side hasn't said it has, in order, now and then until it has (a line is a packet: what the
// chat sends is small beside the controls, sent every frame)
void Netplay::SendChat(uint64_t now) {
    if (unheard.empty() || now - saidAt < 250) {
        return;
    }
    for (const auto &[n, text] : unheard) {
        Writer line(kChat);
        line.U32(n);
        line.Text(text);
        Send(line.out);
    }
    saidAt = NowMs();
}

int Netplay::Ping() const {
    return std::max(0, static_cast<int>(std::lround(ping - 1000.0 / kFramesPerSecond)));
}

bool Netplay::Relayed() const {
    return socket.Through(peer) || socket.HeardThrough(peer) || (relayHeard && NowMs() - relayHeard < 5000);
}

void Netplay::SayReached() {
    // (the way this side's packets go, and the way the other side's come)
    uint32_t ip = 0;
    int port = 0;
    const bool four = AsFour(peer, ip, port);
    std::string how;
    if (socket.Through(peer)) {
        how = "through this side's relay";
    } else if (relayHeard && NowMs() - relayHeard < 5000) {
        how = "directly to the other side's relay address (its side found no direct way)";
    } else if (!settings.hosting && joinCode.empty()) {
        how = "directly, at the address typed";
    } else {
        how = std::string("directly, at ") + (four && portmap::Private(ip) ? "a home network's address" : "an internet address") +
              (Among(candidates, peer) ? " the service gave"
               : candidates.empty()    ? ""
                                       : " the service didn't give (its strict router's own port for this side)");
    }
    how += socket.HeardDirectly(peer) ? "; its packets come directly"
           : socket.HeardThrough(peer) ? "; its packets come through this side's relay (no direct way answered)"
                                       : "";
    if (how != reachedSaid) {
        reachedSaid = how;
        fprintf(stderr, "online: the other side is reached %s. This side's ways: internet address %s, router's forward %s, relay %s\n",
                how.c_str(), seenAs.empty() ? "unknown" : "known", forward.ok ? "made" : "none", socket.RelayReady() ? "ready" : "none");
    }
}

// (what tests hold back goes before the match does; the router's forward taken away: the match is over. One still
// being made is waited for, to be taken away too)
Netplay::~Netplay() {
    while (!late.empty()) {
        socket.Send(late.front().to, late.front().data.data(), late.front().data.size());
        late.pop_front();
    }
    if (forwardLookup.valid()) {
        forward = forwardLookup.get();
    }
    portmap::Close(forward);
}


void Netplay::SendInputs() {
    Writer out(kControls);
    out.U32(static_cast<uint32_t>(current));
    out.U32(static_cast<uint32_t>(remoteUpTo));
    const uint64_t first = std::max<uint64_t>(remoteAck, localUpTo > 64 ? localUpTo - 64 : 0);
    out.U32(static_cast<uint32_t>(first));
    out.U8(static_cast<uint8_t>(localUpTo - first));
    for (uint64_t at = first; at < localUpTo; at++) {
        out.U16(localInput[at % kInputs]);
    }
    out.U16(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(ahead, -100.0, 100.0) * 100))));
    out.U32(static_cast<uint32_t>(lastHashFrame));
    out.U32(lastHash);
    const uint64_t now = NowMs();
    out.U32(static_cast<uint32_t>(now));
    out.U32(echo);
    out.U32(static_cast<uint32_t>(echoAt ? now - echoAt : 0));
    Send(out.out);
}

void Netplay::Take(const uint8_t *data, size_t size) {
    Reader in(data, size);
    if (data[4] == kSetDone) {
        const int target = in.U8(), first = in.U8(), second = in.U8();
        const bool ready = in.U8() != 0;
        if (in.ok && target == set.Target() && ((first == target && second < target) || (second == target && first < target))) {
            // (a packet late from before the host had the same: its ready is kept for the same score, as UDP may bring
            // the two the other way round)
            peerReady = !settings.hosting && (ready || (peerReady && peerTarget == target && peerScore == std::array<int, 2>{first, second}));
            peerTarget = target;
            peerScore = {first, second};
            lastHeard = NowMs();
        }
        return;
    }
    if (data[4] == kBye && ended.empty() && SetAgrees()) {
        FinishSet(); // (the other side has shown the winner and gone: so does this one)
        return;
    }
    if (data[4] == kBye || data[4] == kRefuse) {
        if (ended.empty()) { // (the first reason is the one: a desync is followed by a goodbye)
            ended = data[4] == kBye ? "The other player left." : in.Text();
            failed = data[4] == kRefuse;
            left = data[4] == kBye;
        }
        return;
    }
    if (data[4] == kChat) {
        // (the next line, or one again that is already here: either way, how many have come is said back)
        const uint32_t n = in.U32();
        const std::string text = Printable(in.Text(), kChatMost);
        if (in.ok && n == heardUpTo) {
            heardUpTo++;
            if (!text.empty()) {
                heard.push_back(text);
            }
        }
        Writer ack(kChatAck);
        ack.U32(heardUpTo);
        Send(ack.out);
        return;
    }
    if (data[4] == kRelay) {
        const bool first = !relayHeard;
        relayHeard = NowMs(); // (the other side reaches this one through its relay)
        if (first) {
            SayReached();
        }
        return;
    }
    if (data[4] == kChatAck) {
        const uint32_t upTo = in.U32();
        while (in.ok && !unheard.empty() && unheard.front().first < upTo) {
            unheard.pop_front();
        }
        return;
    }
    if (data[4] != kControls) {
        return;
    }
    const uint64_t frame = in.U32(), ack = in.U32(), first = in.U32();
    const unsigned count = in.U8();
    uint16_t inputs[256];
    for (unsigned n = 0; n < count; n++) {
        inputs[n] = in.U16();
    }
    const double theirs = static_cast<int16_t>(in.U16()) / 100.0;
    const uint64_t hashFrame = in.U32();
    const uint32_t hash = in.U32();
    const uint32_t sentAt = in.U32(), echoed = in.U32(), held = in.U32();
    if (!in.ok) {
        return;
    }
    lastHeard = NowMs();
    remoteFrame = std::max(remoteFrame, frame);
    remoteAck = std::max(remoteAck, ack);
    theirAhead = theirs;
    for (uint64_t at = remoteUpTo; at < first + count; at++) {
        if (at >= first && at < confirmed + kInputs) {
            remoteInput[at % kInputs] = inputs[at - first];
            remoteUpTo = at + 1;
        }
    }
    if (hashFrame) {
        theirHashes[hashFrame] = hash;
    }
    echo = sentAt;
    echoAt = NowMs();
    if (echoed) {
        const double rtt = static_cast<double>(static_cast<uint32_t>(static_cast<uint32_t>(NowMs()) - echoed - held));
        if (rtt < 10000) {
            ping = ping ? ping * 0.9 + rtt * 0.1 : rtt;
        }
    }
}

void Netplay::Pump() {
    const uint64_t now = NowMs();
    while (!late.empty() && late.front().due <= now) {
        socket.Send(late.front().to, late.front().data.data(), late.front().data.size());
        late.pop_front();
    }
}

bool Netplay::Ready(uint64_t frame) {
    SendHeld();
    Pump();
    uint8_t packet[2048];
    NetAddress from;
    int got;
    while ((got = socket.Receive(packet, sizeof(packet), from)) >= 0) {
        if (got >= 5 && !memcmp(packet, kMagic, 4) && from == peer) {
            if (packet[4] == kWelcome && local == 1) {
                continue; // (the host had not heard yet: our controls tell it)
            }
            Take(packet, static_cast<size_t>(got));
        }
    }
    Compare();
    SendChat(NowMs());
    // (the other side reached through this side's relay: told so every 2 seconds, so its RELAY tag shows too)
    if (socket.Through(peer) || socket.HeardThrough(peer)) {
        if (NowMs() - relayNoted >= 2000) {
            Send(Writer(kRelay).out);
            relayNoted = NowMs();
        }
    }
    if (!relaySaid && Relayed()) {
        relaySaid = true;
        fprintf(stderr, "online: the match goes through a relay\n");
        SayReached();
    }
    if (ended.empty() && set.Winner() >= 0) {
        // The set is won here: said to the other side until both have the same score; then the winner is shown a
        // moment, the game stood still (the controls still sent, for the other side's last frames)
        const uint64_t now = NowMs();
        if (!setSent || now - setSent >= 100) {
            Writer done(kSetDone);
            done.U8(static_cast<uint8_t>(set.Target()));
            done.U8(static_cast<uint8_t>(set.Score(0)));
            done.U8(static_cast<uint8_t>(set.Score(1)));
            done.U8(settings.hosting && SetAgrees());
            Send(done.out);
            setSent = now;
        }
        if (peerTarget == set.Target() && (peerScore[0] != set.Score(0) || peerScore[1] != set.Score(1))) {
            ended = "The two games disagree on the set's score.";
            failed = true;
        } else if (SetAgrees()) {
            if (!setAgreed) {
                setAgreed = now;
            }
            SendInputs();
            if (now - setAgreed >= 2000) {
                FinishSet();
            }
            return false;
        }
    }
    if (ended.empty() && NowMs() - lastHeard > 5000) {
        ended = "Lost the connection to the other player.";
        failed = true;
        lost = set.Winner() < 0; // (a set already won here is not played again)
    }
    if (!ended.empty()) {
        return false;
    }
    current = frame;
    // Too far ahead of the other side's controls: wait for them
    if (frame >= remoteUpTo + kMostAhead) {
        waits++;
        SendInputs();
        return false;
    }
    // Ahead of the other side in time (each side's own idea of how far ahead it is, compared): a tick waited now
    // and then, until even
    if (frame % 60 == 0 && frame != waitedAt && waitTicks == 0) {
        const double by = (ahead - theirAhead) / 2;
        waitTicks = by >= 1 ? std::min(static_cast<int>(by), 8) : 0;
    }
    if (waitTicks > 0 && frame != waitedAt) {
        waitedAt = frame;
        waitTicks--;
        waits++;
        SendInputs();
        return false;
    }
    return true;
}

void Netplay::Run(NetGame &game, uint64_t at, bool drawing, bool picture) {
    Kept &k = kept[at % kKept];
    uint16_t players[2] = {};
    players[local] = localInput[at % kInputs];
    // (the other side's, or guessed as the last that came, without its Reset game: a one-frame press, never guessed again)
    k.used = at < remoteUpTo ? remoteInput[at % kInputs]
             : remoteUpTo   ? static_cast<uint16_t>(remoteInput[(remoteUpTo - 1) % kInputs] & ~kResetControl)
                            : 0;
    players[remote] = k.used;
    // (whether both sides are people's: read before the frame, which can end a side's part as it ends the match)
    const bool versus = set.Counting() && game.Versus();
    game.Step(players, drawing, drawing || picture);
    if (set.Counting()) {
        k.result = {game.MatchResult(), 1, versus};
    }
    if ((at + 1) % kHashEvery == 0 || game.hashFile) {
        k.hash = game.StateHash();
    }
}

// (nothing of the frame has been sent, and none is confirmed before the next runs: it is this machine's alone still)
void Netplay::Amend(NetGame &game, uint16_t controls) {
    if (!holding) {
        return;
    }
    localInput[(current + delay) % kInputs] = controls;
    if (delay == 0 && kept[current % kKept].stateAt == current) {
        game.PutBack(kept[current % kKept].state);
        Run(game, current, true, true);
    }
}

void Netplay::SendHeld() {
    if (holding) {
        holding = false;
        localUpTo++;
        SendInputs();
    }
}

void Netplay::Frame(NetGame &game, uint16_t controls, bool hold) {
    const auto began = std::chrono::steady_clock::now();
    const uint64_t frame = game.Frame();
    current = frame;
    localInput[(frame + delay) % kInputs] = controls;
    holding = hold;
    localUpTo = frame + delay + (hold ? 0 : 1);
    // How far ahead of the other side this side is: the frame it is on, over what the other side said last
    ahead = ahead * 0.95 + (static_cast<double>(frame) - static_cast<double>(remoteFrame)) * 0.05;
    SendInputs();
    // A wrong guess since the last frame that had the real controls: back to it, and on to here again, unseen and
    // unheard (the sound of those frames has been heard)
    const uint64_t upTo = std::min(remoteUpTo, frame);
    uint64_t wrong = upTo;
    for (uint64_t at = confirmed; at < upTo; at++) {
        if (kept[at % kKept].used != remoteInput[at % kInputs]) {
            wrong = at;
            break;
        }
    }
    const bool want = game.WantStates(); // (match replays: the game before every frame)
    if (wrong < upTo) {
        const size_t sound = game.SoundHeld();
        game.PutBack(kept[wrong % kKept].state);
        for (uint64_t at = wrong; at < frame; at++) {
            // (kept again only where the other side's controls are still guessed: a rollback never goes back past
            // the frames that have the real ones, and keeping the game is most of what a frame run again costs)
            if (at != wrong && (at >= upTo || want)) {
                game.Keep(kept[at % kKept].state);
                kept[at % kKept].stateAt = at;
            } else if (at != wrong) {
                kept[at % kKept].stateAt = UINT64_MAX; // (of the frames as they were)
            }
            Run(game, at, false, at + 1 == frame);
        }
        game.SoundCut(sound);
        rollbacks++;
        rerun += frame - wrong;
        mostRerun = std::max(mostRerun, static_cast<int>(frame - wrong));
    }
    // The frames that now have the real controls: their hashes, to compare (and to the hash log)
    for (uint64_t at = confirmed; at < upTo; at++) {
        const Kept &k = kept[at % kKept];
        // (SATRECOMP_SET_LOG=1, checks: each confirmed frame's match result and versus, when either changes, as the
        // headless runner says them offline)
        if (static const bool setLog = getenv("SATRECOMP_SET_LOG") != nullptr; setLog && set.Counting()) {
            static int lastResult = -2, lastVersus = -1;
            if (k.result.result != lastResult || int(k.result.versus) != lastVersus) {
                fprintf(stderr, "set %llu: result %d, versus %d\n", static_cast<unsigned long long>(at), k.result.result, int(k.result.versus));
                lastResult = k.result.result, lastVersus = k.result.versus;
            }
        }
        if (set.Confirm(at, k.result) >= 0) {
            fprintf(stderr, "online: set %s frame %llu score %d-%d%s\n", set.Format().c_str(), static_cast<unsigned long long>(at + 1),
                    set.Score(0), set.Score(1), set.Winner() >= 0 ? " complete" : "");
        }
        if (game.hashFile) {
            // (SATRECOMP_INPUT_LOG=1, checks: the two players' controls the frame was run with, player 1's first)
            static const bool inputLog = getenv("SATRECOMP_INPUT_LOG") != nullptr;
            if (inputLog) {
                const uint16_t mine = localInput[at % kInputs], theirs = remoteInput[at % kInputs];
                fprintf(game.hashFile, "%llu %08x %04x %04x\n", static_cast<unsigned long long>(at + 1), k.hash, local == 0 ? mine : theirs,
                        local == 0 ? theirs : mine);
            } else {
                fprintf(game.hashFile, "%llu %08x\n", static_cast<unsigned long long>(at + 1), k.hash);
            }
        }
        if ((at + 1) % kHashEvery == 0) {
            ourHashes[at + 1] = k.hash;
            lastHashFrame = at + 1;
            lastHash = k.hash;
        }
        uint16_t players[2] = {};
        players[local] = localInput[at % kInputs];
        players[remote] = remoteInput[at % kInputs];
        game.Confirmed(at, players, (at + 1) % kHashEvery == 0, k.hash, k.stateAt == at ? &k.state : nullptr);
    }
    confirmed = upTo;
    Compare();
    // The frame itself (kept first if it runs on a guess)
    if (frame >= remoteUpTo || want || hold) {
        game.Keep(kept[frame % kKept].state);
        kept[frame % kKept].stateAt = frame;
    } else {
        kept[frame % kKept].stateAt = UINT64_MAX;
    }
    Run(game, frame, true, true);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    worst = std::max(worst, took);
    over += took > 1 / kFramesPerSecond;
    Report();
}

void Netplay::BeginSet(NetGame &game) {
    // (both sides have the host's online_first_to now: the joining side took it with the welcome)
    set.Begin(game.CountsSets() ? game.Feature("online_first_to") : 0, game.CountsSets());
    fprintf(stderr, "online: set format %s\n", set.Format().c_str());
}

bool Netplay::SetAgrees() const {
    return set.Target() && set.Winner() >= 0 && peerTarget == set.Target() && peerScore[0] == set.Score(0) &&
           peerScore[1] == set.Score(1) && (settings.hosting || peerReady);
}

void Netplay::FinishSet() {
    setFinished = true;
    left = lost = false;
    ended = "Player " + std::to_string(set.Winner() + 1) + " wins the FT" + std::to_string(set.Target()) + " set (" +
            std::to_string(set.Score(0)) + "-" + std::to_string(set.Score(1)) + ").";
}

void Netplay::Compare() {
    for (auto it = ourHashes.begin(); it != ourHashes.end();) {
        const auto theirs = theirHashes.find(it->first);
        if (theirs != theirHashes.end()) {
            if (theirs->second != it->second && ended.empty()) {
                ended = "The two games came apart (a desync at frame " + std::to_string(it->first) + "): the match is stopped.";
                failed = true;
                Writer refuse(kRefuse);
                refuse.Text(ended);
                Send(refuse.out);
                Pump();
            }
            it = ourHashes.erase(it);
        } else if (it->first + kHashEvery * 20 < confirmed) {
            it = ourHashes.erase(it); // (theirs never came: lost)
        } else {
            ++it;
        }
    }
    while (!theirHashes.empty() && theirHashes.begin()->first + kHashEvery * 20 < confirmed) {
        theirHashes.erase(theirHashes.begin());
    }
}

void Netplay::Leave() {
    Writer bye(kBye);
    for (int n = 0; n < 3; n++) {
        socket.Send(peer, bye.out.data(), bye.out.size());
    }
}

void Netplay::Report(bool last) {
    const uint64_t now = NowMs();
    if (!last && now - lastReport < 10000) {
        return;
    }
    if (!lastReport && !last) {
        lastReport = now;
        return;
    }
    lastReport = now;
    fprintf(stderr, "online: frame %llu, ping %.0f ms, %llu rollbacks (%llu since the last report), %llu frames run again, at most %d at once; "
                    "%llu ticks waited; a frame at most %.1f ms, %llu over a frame's time\n",
            static_cast<unsigned long long>(current), ping, static_cast<unsigned long long>(rollbacks),
            static_cast<unsigned long long>(rollbacks - reportedRollbacks), static_cast<unsigned long long>(rerun), mostRerun,
            static_cast<unsigned long long>(waits), worst * 1000, static_cast<unsigned long long>(over));
    reportedRollbacks = rollbacks;
}

} // namespace port

