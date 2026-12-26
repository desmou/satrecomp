// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "online.h"

#include "run_program.h"

#ifdef _WIN32
#include <winsock2.h>
#include <iphlpapi.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <random>
#include <thread>

namespace launcher {

namespace {
// What an address is, by its range: private (a home network), 100.64.0.0/10 (Tailscale gives these; other carrier
// and VPN networks too), link-local and the loopback (left out: "-")
std::string Kind(uint32_t a, const std::string &name) {
    const uint8_t b0 = a >> 24, b1 = (a >> 16) & 0xFF;
    if (b0 == 127 || (b0 == 169 && b1 == 254) || a == 0) {
        return "-";
    }
    if (b0 == 100 && (b1 & 0xC0) == 64) {
        return name.find("tailscale") != std::string::npos || name.rfind("utun", 0) == 0 || name.find("Tailscale") != std::string::npos
                   ? "Tailscale"
                   : "VPN";
    }
    if (b0 == 10 || (b0 == 172 && (b1 & 0xF0) == 16) || (b0 == 192 && b1 == 168)) {
        return "home network";
    }
    return "";
}

// A network of this machine's own making (a virtual machine's or a container's): nobody else is on it
bool Virtual(const std::string &name) {
    for (const char *start : {"bridge", "docker", "br-", "veth", "virbr", "vmnet", "vboxnet", "vEthernet", "VirtualBox", "VMware", "Hyper-V"}) {
        if (name.rfind(start, 0) == 0) {
            return true;
        }
    }
    return false;
}

void Add(std::vector<LocalAddress> &list, uint32_t a, const std::string &name) {
    const std::string kind = Kind(a, name);
    if (kind == "-" || Virtual(name)) {
        return;
    }
    const std::string text = std::to_string(a >> 24) + "." + std::to_string((a >> 16) & 0xFF) + "." + std::to_string((a >> 8) & 0xFF) + "." +
                             std::to_string(a & 0xFF);
    if (std::none_of(list.begin(), list.end(), [&](const LocalAddress &l) { return l.address == text; })) {
        list.push_back({text, kind});
    }
}
}  // namespace

std::vector<LocalAddress> local_addresses() {
    std::vector<LocalAddress> list;
#ifdef _WIN32
    ULONG size = 16384;
    std::vector<uint8_t> buffer(size);
    auto *adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size) ==
        ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data());
        if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size) != NO_ERROR) {
            return list;
        }
    }
    for (auto *adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        std::string name;
        for (const wchar_t *c = adapter->Description; c && *c; c++) {
            name += static_cast<char>(*c < 128 ? *c : '?');
        }
        for (auto *unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            const auto *in = reinterpret_cast<const sockaddr_in *>(unicast->Address.lpSockaddr);
            Add(list, ntohl(in->sin_addr.s_addr), name);
        }
    }
#else
    ifaddrs *all = nullptr;
    if (getifaddrs(&all) != 0) {
        return list;
    }
    for (const ifaddrs *i = all; i; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP)) {
            Add(list, ntohl(reinterpret_cast<const sockaddr_in *>(i->ifa_addr)->sin_addr.s_addr), i->ifa_name ? i->ifa_name : "");
        }
    }
    freeifaddrs(all);
#endif
    std::stable_sort(list.begin(), list.end(), [](const LocalAddress &a, const LocalAddress &b) {
        const auto rank = [](const std::string &kind) { return kind == "home network" ? 0 : kind == "Tailscale" ? 1 : kind == "VPN" ? 2 : 3; };
        return rank(a.kind) < rank(b.kind);
    });
    return list;
}

// Matches on this network (online.h: LanBeacon, LanListener)
namespace {
#ifdef _WIN32
using Socket = SOCKET;
const intptr_t kNone = static_cast<intptr_t>(INVALID_SOCKET);
void CloseSocket(intptr_t s) { closesocket(static_cast<SOCKET>(s)); }
bool Started() {
    static const bool ok = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ok;
}
void NonBlocking(intptr_t s) {
    u_long on = 1;
    ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &on);
}
#else
using Socket = int;
const intptr_t kNone = -1;
void CloseSocket(intptr_t s) { ::close(static_cast<int>(s)); }
bool Started() { return true; }
void NonBlocking(intptr_t s) { fcntl(static_cast<int>(s), F_SETFL, fcntl(static_cast<int>(s), F_GETFL, 0) | O_NONBLOCK); }
#endif

// An IPv4 UDP socket (none: kNone)
intptr_t Udp() {
    if (!Started()) {
        return kNone;
    }
    const auto s = static_cast<intptr_t>(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (s != kNone) {
        NonBlocking(s);
    }
    return s;
}

std::string Dotted(uint32_t a) {
    return std::to_string(a >> 24) + "." + std::to_string((a >> 16) & 0xFF) + "." + std::to_string((a >> 8) & 0xFF) + "." + std::to_string(a & 0xFF);
}

// Each network's broadcast address (its address with the host's bits all set), the networks of local_addresses
std::vector<uint32_t> Broadcasts() {
    std::vector<uint32_t> list;
    const auto add = [&](uint32_t address, uint32_t mask, const std::string& name) {
        if (mask == 0 || mask == 0xFFFFFFFF || Kind(address, name) == "-" || Virtual(name)) {
            return;
        }
        const uint32_t broadcast = address | ~mask;
        if (std::find(list.begin(), list.end(), broadcast) == list.end()) {
            list.push_back(broadcast);
        }
    };
#ifdef _WIN32
    ULONG size = 16384;
    std::vector<uint8_t> buffer(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG got = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size);
    if (got == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        got = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, adapters, &size);
    }
    if (got != NO_ERROR) {
        return list;
    }
    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        std::string name;
        for (const wchar_t* c = adapter->Description; c && *c; c++) {
            name += static_cast<char>(*c < 128 ? *c : '?');
        }
        for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
            const auto* in = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
            const unsigned bits = unicast->OnLinkPrefixLength;
            add(ntohl(in->sin_addr.s_addr), bits == 0 || bits > 32 ? 0 : static_cast<uint32_t>(0xFFFFFFFFull << (32 - bits)), name);
        }
    }
#else
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) {
        return list;
    }
    for (const ifaddrs* i = all; i; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_netmask && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && (i->ifa_flags & IFF_BROADCAST)) {
            add(ntohl(reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr),
                ntohl(reinterpret_cast<const sockaddr_in*>(i->ifa_netmask)->sin_addr.s_addr), i->ifa_name ? i->ifa_name : "");
        }
    }
    freeifaddrs(all);
#endif
    return list;
}

void SendTo(intptr_t s, uint32_t address, int port, const std::string& words) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(static_cast<uint16_t>(port));
    to.sin_addr.s_addr = htonl(address);
#ifdef _WIN32
    sendto(static_cast<SOCKET>(s), words.data(), static_cast<int>(words.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#else
    sendto(static_cast<int>(s), words.data(), words.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
#endif
}

// A line's value ("key=value"), control characters left out
std::string Clean(const std::string& text, size_t most) {
    std::string out;
    for (const char c : text) {
        if (static_cast<unsigned char>(c) >= 0x20 && out.size() < most) {
            out += c;
        }
    }
    return out;
}

constexpr const char* kLanWords = "RECOMP-LAN 1\n";
constexpr uint64_t kLanHeardFor = 4000; // (ms a match stays listed after its host was last heard)
}  // namespace

uint64_t lan_now() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string lan_words(const LanMatch& match) {
    return std::string(kLanWords) + "game=" + Clean(match.game, 64) + "\ntitle=" + Clean(match.title, 96) + "\nversion=" + Clean(match.version, 48) +
           "\nprotocol=" + std::to_string(match.protocol) + "\nport=" + std::to_string(match.port) + "\nname=" + Clean(match.name, 64) +
           "\nwanted=" + std::to_string(match.wanted) + "\n";
}

bool lan_read(const char* data, size_t size, const std::string& from, LanMatch& match) {
    const std::string text(data, size);
    if (text.rfind(kLanWords, 0) != 0) {
        return false;
    }
    match = LanMatch{};
    size_t at = std::strlen(kLanWords);
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t equals = line.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, equals), value = Clean(line.substr(equals + 1), 96);
        if (key == "game") match.game = value;
        else if (key == "title") match.title = value;
        else if (key == "version") match.version = value;
        else if (key == "protocol") match.protocol = std::atoi(value.c_str());
        else if (key == "port") match.port = std::atoi(value.c_str());
        else if (key == "name") match.name = value;
        else if (key == "wanted") match.wanted = std::atoi(value.c_str());
    }
    if (match.game.empty() || match.port <= 0 || match.port > 65535) {
        return false;
    }
    match.address = from + ":" + std::to_string(match.port);
    match.heard = lan_now();
    return true;
}

LanBeacon::~LanBeacon() {
    if (handle != kNone) {
        CloseSocket(handle);
    }
}

void LanBeacon::say(const std::string& words) {
    const uint64_t now = lan_now();
    if (failed || (said && now - said < 1000)) {
        return;
    }
    said = now;
    if (handle == kNone) {
        handle = Udp();
        if (handle == kNone) {
            failed = true;
            return;
        }
        int on = 1;
        setsockopt(static_cast<Socket>(handle), SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    }
    // (the networks looked at again every 10 seconds: a laptop's Wi-Fi comes and goes)
    if (!listed || now - listed > 10000) {
        listed = now;
        broadcasts = Broadcasts();
    }
    SendTo(handle, 0xFFFFFFFF, kLanPort, words);
    for (const uint32_t to : broadcasts) {
        SendTo(handle, to, kLanPort, words);
    }
}

LanListener::~LanListener() {
    close();
}

void LanListener::close() {
    if (handle != kNone) {
        CloseSocket(handle);
        handle = kNone;
    }
    if (asker != kNone) {
        CloseSocket(asker);
        asker = kNone;
    }
    found.clear();
}

bool LanListener::open() {
    if (handle != kNone) {
        return true;
    }
    const uint64_t now = lan_now();
    if (tried && now - tried < 5000) {
        return false;
    }
    tried = now;
    handle = Udp();
    if (handle == kNone) {
        return false;
    }
    // (several listeners on one port: two launchers, or a launcher and a test; each hears every broadcast)
    int on = 1;
    setsockopt(static_cast<Socket>(handle), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
#ifdef SO_REUSEPORT
    setsockopt(static_cast<Socket>(handle), SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&on), sizeof(on));
#endif
    setsockopt(static_cast<Socket>(handle), SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(static_cast<uint16_t>(kLanPort));
    at.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(static_cast<Socket>(handle), reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0) {
        CloseSocket(handle);
        handle = kNone;
        return false;
    }
    return true;
}

const std::vector<LanMatch>& LanListener::matches() {
    if (!open()) {
        return found;
    }
    const uint64_t now = lan_now();
    if (!own_at || now - own_at > 10000) {
        own_at = now;
        own.clear();
        for (const LocalAddress& here : local_addresses()) {
            own.push_back(here.address);
        }
        own.push_back("127.0.0.1");
    }
    const auto read = [&](intptr_t from_socket) {
    char packet[1500];
    int errors = 0;
    for (;;) {
        sockaddr_in from{};
#ifdef _WIN32
        int length = sizeof(from);
        const int got = recvfrom(static_cast<SOCKET>(from_socket), packet, sizeof(packet), 0, reinterpret_cast<sockaddr*>(&from), &length);
#else
        socklen_t length = sizeof(from);
        const auto got = recvfrom(static_cast<int>(from_socket), packet, sizeof(packet), 0, reinterpret_cast<sockaddr*>(&from), &length);
#endif
        if (got < 0) {
            // (nothing more; or an ICMP refusal of a kLanAsk said as an error, which reading again gets past)
#ifdef _WIN32
            const bool none = WSAGetLastError() == WSAEWOULDBLOCK;
#else
            const bool none = errno == EAGAIN || errno == EWOULDBLOCK;
#endif
            if (none || ++errors > 8) {
                break;
            }
            continue;
        }
        const std::string ip = Dotted(ntohl(from.sin_addr.s_addr));
        LanMatch match;
        // (this machine's own match left out, unless asked for by its address: then it is what was typed)
        if (!lan_read(packet, static_cast<size_t>(got), ip, match) ||
            (ip != asked_ip && std::find(own.begin(), own.end(), ip) != own.end())) {
            continue;
        }
        auto same = std::find_if(found.begin(), found.end(), [&](const LanMatch& m) { return m.address == match.address; });
        if (same != found.end()) {
            *same = match;
        } else {
            found.push_back(match);
        }
    }
    };
    read(handle);
    if (asker != kNone) {
        read(asker);
    }
    const uint64_t after = lan_now();
    found.erase(std::remove_if(found.begin(), found.end(), [&](const LanMatch& m) { return after - m.heard > kLanHeardFor || m.wanted <= 0; }),
                found.end());
    return found;
}

void LanListener::ask(const std::string& host, int port) {
    if (!open()) {
        return;
    }
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &list) != 0 || !list) {
        return;
    }
    const uint32_t address = ntohl(reinterpret_cast<const sockaddr_in*>(list->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(list);
    asked_ip = Dotted(address);
    // (from a socket of its own: on macOS an ask from the listening socket that nothing answered left it deaf to the
    // broadcasts)
    if (asker == kNone) {
        asker = Udp();
    }
    if (asker != kNone) {
        SendTo(asker, address, port, kLanAsk);
    }
}

bool LanListener::heard(const std::string& host, uint64_t since, LanMatch& match) {
    matches();
    for (const LanMatch& m : found) {
        if (m.heard >= since && (m.address.rfind(host + ":", 0) == 0 || m.address.rfind(asked_ip + ":", 0) == 0)) {
            match = m;
            return true;
        }
    }
    return false;
}

bool lan_address(const std::string& text, std::string& host, int& port) {
    std::string t = text;
    t.erase(0, t.find_first_not_of(" \t"));
    t.erase(t.find_last_not_of(" \t") + 1);
    // (a code is letters and digits, with a dash: an address has a dot, a name too, or is "[IPv6]" or has two colons)
    if (t.find('.') == std::string::npos && t.find('[') == std::string::npos && std::count(t.begin(), t.end(), ':') < 2) {
        return false;
    }
    host = t;
    if (!t.empty() && t[0] == '[') {
        const size_t close = t.find(']');
        host = t.substr(1, close == std::string::npos ? std::string::npos : close - 1);
        if (close != std::string::npos && close + 1 < t.size() && t[close + 1] == ':') {
            port = std::atoi(t.c_str() + close + 2);
        }
    } else if (std::count(t.begin(), t.end(), ':') == 1) {
        const size_t colon = t.find(':');
        host = t.substr(0, colon);
        port = std::atoi(t.c_str() + colon + 1);
    }
    return !host.empty() && port > 0 && port <= 65535;
}

CodeLookup lookup_code(const std::string& url) {
    CodeLookup out;
    std::string body;
    if (run_program(curl_program(), {"-sS", "--max-time", "8", "-w", "\n%{http_code}", url}, &body) != 0) {
        return out;
    }
    const size_t line = body.rfind('\n');
    if (line == std::string::npos) {
        return out;
    }
    out.status = std::atoi(body.c_str() + line + 1);
    body.resize(line);
    const auto text = [&](const char* key) {
        std::string value;
        const size_t at = body.find(std::string("\"") + key + "\":\"");
        if (at == std::string::npos) {
            return value;
        }
        for (size_t i = at + std::strlen(key) + 4; i < body.size() && body[i] != '"'; i++) {
            if (body[i] == '\\' && i + 1 < body.size()) {
                i++;
            }
            value += body[i];
        }
        return value;
    };
    out.game = text("game");
    out.title = text("title");
    out.version = text("version");
    out.error = text("error");
    return out;
}

namespace {
// JSON text: quotes and backslashes escaped, control characters left out
std::string Quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        if (static_cast<unsigned char>(c) >= 0x20) {
            out += c;
        }
    }
    return out + "\"";
}

std::string QuotedList(const std::vector<std::string>& list) {
    std::string out = "[";
    for (const std::string& item : list) {
        out += (out.size() > 1 ? "," : "") + Quoted(item);
    }
    return out + "]";
}

// A string's value in json[from, end) (its first "key":"..."), unescaped as far as quotes and backslashes go
std::string Text(const std::string& json, size_t from, size_t end, const char* key) {
    std::string out;
    const size_t at = json.find(std::string("\"") + key + "\":\"", from);
    if (at == std::string::npos || at >= end) {
        return out;
    }
    for (size_t i = at + std::strlen(key) + 4; i < end && json[i] != '"'; i++) {
        if (json[i] == '\\' && i + 1 < end) {
            i++;
        }
        out += json[i];
    }
    return out;
}

// The objects of the list "key":[{...}, ...] (none with objects or lists of objects inside), each as its [begin, end)
std::vector<std::pair<size_t, size_t>> Objects(const std::string& json, const char* key) {
    std::vector<std::pair<size_t, size_t>> out;
    size_t at = json.find(std::string("\"") + key + "\":[");
    if (at == std::string::npos) {
        return out;
    }
    at += std::strlen(key) + 4;
    while (at < json.size() && json[at] != ']') {
        if (json[at] == '{') {
            bool quoted = false;
            size_t end = at + 1;
            for (; end < json.size() && (quoted || json[end] != '}'); end++) {
                if (json[end] == '\\') {
                    end++;
                } else if (json[end] == '"') {
                    quoted = !quoted;
                }
            }
            out.push_back({at, end});
            at = end + 1;
        } else {
            at++;
        }
    }
    return out;
}

// The strings of "key":["...", ...] in json[from, end)
std::vector<std::string> Strings(const std::string& json, size_t from, size_t end, const char* key) {
    std::vector<std::string> out;
    size_t at = json.find(std::string("\"") + key + "\":[", from);
    if (at == std::string::npos || at >= end) {
        return out;
    }
    for (at += std::strlen(key) + 4; at < end && json[at] != ']'; at++) {
        if (json[at] == '"') {
            std::string item;
            for (at++; at < end && json[at] != '"'; at++) {
                if (json[at] == '\\' && at + 1 < end) {
                    at++;
                }
                item += json[at];
            }
            out.push_back(item);
        }
    }
    return out;
}

int Post(const std::string& url, const std::string& body, std::string* answer) {
    return run_program(curl_program(), {"-sS", "--max-time", "8", "-X", "POST", "-H", "content-type: application/json", "--data-binary", body, url}, answer);
}

// "key":true in json[from, end)
bool Flag(const std::string& json, size_t from, size_t end, const char* key) {
    const size_t at = json.find(std::string("\"") + key + "\":true", from);
    return at != std::string::npos && at < end;
}

// The players of a waiting room check-in's answer: "players", or "others" (on another version)
std::vector<RoomPlayer> Players(const std::string& json, const char* key) {
    std::vector<RoomPlayer> players;
    for (const auto& [at, end] : Objects(json, key)) {
        RoomPlayer player{Text(json, at, end, "id"), Text(json, at, end, "name"), Strings(json, at, end, "games"),
                          Text(json, at, end, "country"), Text(json, at, end, "version")};
        const size_t ping = json.find("\"ping\":", at);
        player.ping = ping != std::string::npos && ping < end ? std::atoi(json.c_str() + ping + 7) : -1;
        player.asks = Flag(json, at, end, "asks");
        player.away = Flag(json, at, end, "away");
        player.busy = Flag(json, at, end, "busy");
        if (!player.id.empty()) {
            players.push_back(player);
        }
    }
    return players;
}

// {"matches":[{"game","title","version","code","name","waiting","ping"}, ...]}: the lobby's list in the service's answer (cps2recomp's
// online/), alone or in a waiting room check-in's
std::vector<OpenMatch> Matches(const std::string& json) {
    std::vector<OpenMatch> matches;
    for (const auto& [at, end] : Objects(json, "matches")) {
        OpenMatch match{Text(json, at, end, "game"), Text(json, at, end, "title"), Text(json, at, end, "version"),
                        Text(json, at, end, "code"), Text(json, at, end, "name")};
        const size_t waiting = json.find("\"waiting\":", at);
        match.waiting = waiting != std::string::npos && waiting < end ? std::atoi(json.c_str() + waiting + 10) : 0;
        const size_t watching = json.find("\"watching\":true", at);
        match.watching = watching != std::string::npos && watching < end;
        const size_t ping = json.find("\"ping\":", at);
        match.ping = ping != std::string::npos && ping < end ? std::atoi(json.c_str() + ping + 7) : -1;
        if (!match.code.empty()) {
            matches.push_back(match);
        }
    }
    return matches;
}

// (sent on a thread of its own: the launcher doesn't wait for the answer)
void PostAway(const std::string& url, const std::string& body) {
    std::thread([url, body] { std::string ignored; Post(url, body, &ignored); }).detach();
}
}  // namespace

bool fetch_lobby(const std::string& url, std::vector<OpenMatch>& matches) {
    std::string json;
    if (run_program(curl_program(), {"-sS", "--max-time", "8", url}, &json) != 0 || json.find("\"matches\"") == std::string::npos) {
        return false;
    }
    matches = Matches(json);
    return true;
}

std::vector<Invitation> Invitations(const std::string& json) {
    std::vector<Invitation> invitations;
    for (const auto& [at, end] : Objects(json, "invitations")) {
        Invitation invitation{Text(json, at, end, "code"),  Text(json, at, end, "from"),  Text(json, at, end, "name"),
                              Text(json, at, end, "game"),  Text(json, at, end, "title"), Text(json, at, end, "version"),
                              Text(json, at, end, "set")};
        invitation.ask = Flag(json, at, end, "ask");
        if (!invitation.code.empty()) {
            invitations.push_back(invitation);
        }
    }
    return invitations;
}

Room room_check_in(const std::string& url, const RoomCheckIn& me) {
    Room room;
    const std::string body = "{\"secret\":" + Quoted(me.secret) + ",\"name\":" + Quoted(me.name) + (me.country.empty() ? "" : ",\"country\":" + Quoted(me.country)) + ",\"games\":" + QuotedList(me.games) +
                             ",\"protocol\":" + std::to_string(me.protocol) + ",\"version\":" + Quoted(me.version) +
                             ",\"invitable\":" + (me.invitable ? "true" : "false") + ",\"blocked\":" + QuotedList(me.blocked) +
                             ",\"asks\":true" + (me.away ? ",\"away\":true" : "") +
                             (me.ask_to.empty() ? "" : ",\"ask\":{\"to\":" + Quoted(me.ask_to) + ",\"game\":" + Quoted(me.ask_game) +
                                                           ",\"title\":" + Quoted(me.ask_title) + "}") +
                             (me.lobby ? ",\"lobby\":true}" : "}");
    std::string json;
    if (Post(url, body, &json) != 0 || json.find("\"players\"") == std::string::npos) {
        return room;
    }
    // {"id":"...","players":[{"id","name","games":[...],"country","version","ping"}],"invitations":[{"code","from","name","game","title","version","set"}],"others":[as players]}:
    // the service's answer (cps2recomp's online/)
    room.ok = true;
    // (the lobby's list too, asked for: from a service that says it)
    room.listed = json.find("\"matches\":[") != std::string::npos;
    room.matches = Matches(json);
    const size_t players = json.find("\"players\":[");
    room.id = Text(json, 0, players, "id");
    room.players = Players(json, "players");
    room.others = Players(json, "others");
    room.invitations = Invitations(json);
    // (the player's own challenge: "ask":{"to","game","state"}, outside the lists)
    const size_t ask = json.find("\"ask\":{");
    if (ask != std::string::npos) {
        const size_t end = json.find('}', ask);
        room.ask = {Text(json, ask, end, "to"), Text(json, ask, end, "game"), Text(json, ask, end, "state")};
    }
    return room;
}

void room_leave(const std::string& url, const std::string& secret) {
    PostAway(url + "/leave", "{\"secret\":" + Quoted(secret) + "}");
}

void room_decline(const std::string& url, const std::string& secret, const std::string& code) {
    PostAway(url + "/decline", "{\"secret\":" + Quoted(secret) + ",\"code\":" + Quoted(code) + "}");
}

bool room_accept(const std::string& url, const std::string& secret, const std::string& from) {
    std::string json;
    return Post(url + "/accept", "{\"secret\":" + Quoted(secret) + ",\"from\":" + Quoted(from) + "}", &json) == 0 &&
           json.find("\"accepted\":true") != std::string::npos;
}

std::string new_room_secret() {
    std::random_device device;
    std::mt19937_64 random((static_cast<uint64_t>(device()) << 32) ^ device() ^
                           static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    static const char kHex[] = "0123456789abcdef";
    std::string secret;
    for (int i = 0; i < 32; i++) {
        secret += kHex[random() & 15];
    }
    return secret;
}

}  // namespace launcher
