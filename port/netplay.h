// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp; from cps2recomp (by way of naomicomp).
//
// Online play: two copies of the game, one on each player's machine, each running the whole game with both players'
// controls. Each side sends the other its own player's controls, frame by frame, over UDP. A frame does not wait for
// the other side's: until they come they are guessed (as they last were), and when they come and a guess was wrong,
// the game is put back to that frame and the frames since are run again with the real ones (rollback: rollback.h,
// which the game's --rollback-test checks). Neither side is ahead of the other's controls by more than kMostAhead
// frames: past that, it waits.
//
// --host [PORT] waits for the other player; --join ADDRESS[:PORT] or --join CODE goes to them. The host is player 1.
// Before the first frame the two make sure they are the same game, and the joining side takes the host's board
// memories (the BIOS's and the game's settings: the EEPROMs and the backup RAM, for this match only) and the
// features that change play (the Arcade ones, and widescreen); training, its dummy and its readouts stay off. Both
// then start the board from its reset, alike. Every so often each sends the other a hash of the game as it was at a
// frame both have the real controls for; if the two differ, the games have come apart (a desync), and the match
// stops, saying so.
//
// The introduction service (the game repository's online/, deployed as <game>-online: game.cfg's online_service) gives a
// host a code to hand out and lists the matches hosts put in the lobby; its lobby and waiting room are kept apart by
// kLobbyProtocol (satrecomp's own range: 6000 and up).
//
// Connecting, as cps2recomp's: each side asks two STUN servers where the internet sees its socket (and says when the
// two saw different ports: a strict router), asks the home router to forward a port to it (UPnP or NAT-PMP,
// portmap.h), and asks the service for a relay (a TURN server's address of its own, turn_client.h); all of these and
// its home network's addresses are told to the other side, which sends to every one. Whatever answers first is used:
// directly (the internet's address, the router's forward, the home network's) wherever that works, and the relay only
// for a side that is heard through nothing else (RELAY by the ping then). The log says which way each side was reached.
//
// Sets, as cps2recomp's (first_to.h): in a game that says who won a match (Game::matchResult, Game::versus), the host's
// online_first_to is the match's: Casual, or first to 3, 5 or 10 games. Each frame's result is kept with the frame, run
// again in a rollback, and counted only once both sides have its real controls; once a side has the set, both say
// their score (kSetDone) until they agree, the winner is shown a moment, and the match is over.
#pragma once

#include "first_to.h"
#include "portmap.h"
#include "turn_client.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <future>
#include <map>
#include <string>
#include <vector>

namespace port {

// What online play runs (the game program's game, or the headless runner's for checks)
class NetGame {
public:
    virtual ~NetGame() = default;
    virtual uint64_t Frame() const = 0;                          // the frame about to run
    virtual void Keep(std::vector<uint8_t> &data) = 0;           // the game as it is (rollback.h)
    virtual void PutBack(const std::vector<uint8_t> &data) = 0;  // ... and back to it
    // One frame with both players' controls (the pad bits, port.h). `drawing` false: a frame run again in a rollback,
    // not shown and not heard; `picture` true of the last of those, whose drawing the frame shown next starts from (a
    // Saturn shows the sprites drawn the frame before)
    virtual void Step(const uint16_t players[2], bool drawing, bool picture) = 0;
    virtual uint32_t StateHash() = 0;                            // rollback::Hash
    virtual size_t SoundHeld() const = 0;                        // the sound made and not yet played (samples)
    virtual void SoundCut(size_t samples) = 0;                   // ... back to this much (a rollback's frames unheard)
    // The board's memories the match is played with: the host's, sent; the joining side's taken in their place
    virtual std::vector<uint8_t> BoardMemories() = 0;
    virtual bool TakeBoardMemories(const std::vector<uint8_t> &memories) = 0;
    virtual std::string GameId() const = 0;   // "mvsc2"
    virtual std::string GameName() const = 0; // "Marvel vs. Capcom 2"
    virtual std::string SetName() const = 0;  // the ROM set's name
    virtual uint32_t BuildHash() const = 0;   // the game's data and translation: two copies must have the same
    // The features: each one's value now, and set for this run only (not written to settings.ini)
    // What the game is made of besides the program, in words, one line each (the discs: "Fighting Vipers (USA),
    // GS-9101 V1.000"; an empty line for a second disc not there): when two copies' BuildHash differ, the refusal says
    // which of these differs instead of only that the builds do
    virtual std::vector<std::string> BuildParts() const { return {}; }
    // Why this side can't play the match as the host's settings have it ("": it can), told on the host's welcome: a
    // setting the host has on that changes the game and that this side can't follow (the Saturn's widescreen without
    // the GPU video)
    virtual std::string CannotFollow(const std::map<std::string, int> &host) const {
        (void)host;
        return {};
    }
    virtual int Feature(const std::string &name) const = 0;
    virtual void SetFeatureForNow(const std::string &name, int value) = 0;
    FILE *hashFile = nullptr; // (--hash-log: each frame's hash once both players' controls for it are known)
    // Match replays (match_replay.h): whether the game before each frame to come is wanted (kept for every frame, not
    // only those run on guessed controls); and each frame once both players' controls for it are known, in order: the
    // controls, its hash after it (`hashed`: every kHashEvery frames), and the game before it (nullptr: not kept)
    virtual bool WantStates() {
        return false;
    }
    virtual void Confirmed(uint64_t at, const uint16_t players[2], bool hashed, uint32_t hash, const std::vector<uint8_t> *before) {
    }
    // Online sets (first_to.h): whether the game says who won a match (Game::matchResult), its result as a frame ends,
    // and whether both sides are people's as a frame begins (Game::versus)
    virtual bool CountsSets() const {
        return false;
    }
    virtual int MatchResult() {
        return -1;
    }
    virtual bool Versus() {
        return false;
    }
};

// The program's version (VERSION), which two copies must have the same of to play
extern const char *const kVersion;

// A UDP socket, IPv6 and IPv4 both; the other side's address
struct NetAddress {
    std::array<uint8_t, 128> storage{}; // (a sockaddr_storage)
    int length = 0;
    // (an IPv4 address: as IPv4 too, for a socket that has no IPv6)
    std::array<uint8_t, 16> four{};
    bool hasFour = false;
    bool operator==(const NetAddress &other) const {
        return length == other.length && storage == other.storage;
    }
};
class UdpSocket {
public:
    ~UdpSocket();
    bool Open(int port, std::string &error); // (0: any port)
    int LocalPort() const;
    static bool Resolve(const std::string &host, int port, NetAddress &address, std::string &error, bool fourOnly = false);
    // "ADDRESS", "ADDRESS:PORT", an IPv6 address, or "[IPv6]:PORT": the address and the port (`port` unless said)
    static void Split(const std::string &text, std::string &host, int &port);
    void Send(const NetAddress &to, const uint8_t *data, size_t size);
    // A packet that has come (its size), or -1 for none yet
    int Receive(uint8_t *data, size_t size, NetAddress &from);
    bool Six() const {
        return six;
    }
    // (a name for the log: the first send the system refused is said, with why)
    const char *name = "the game's";

private:
    intptr_t handle = -1;
    bool six = false; // (IPv6, and IPv4 through it)
    bool sendRefusedSaid = false;
};

// The match's socket: a UdpSocket, and the relay when there is one (turn_client.h). Packets to the other side go to it
// directly, unless it was only ever heard through the relay (its packets came to the relayed address), or `only`
// (--net-relay only): then they go wrapped to the relay server. The server's own answers are kept here; a packet of the
// other side's that came through it is given out as from that side.
class RelaySocket {
public:
    bool Open(int port, std::string &error) {
        return raw.Open(port, error);
    }
    int LocalPort() const {
        return raw.LocalPort();
    }
    bool Six() const {
        return raw.Six();
    }
    void Send(const NetAddress &to, const uint8_t *data, size_t size);
    // ... through the relay, though the other side was not heard through it (nothing, when it can't be reached that way)
    void SendRelayed(const NetAddress &to, const uint8_t *data, size_t size);
    int Receive(uint8_t *data, size_t size, NetAddress &from);
    // (the servers, as UdpSocket::Resolve gave them: the next tried when one says nothing for a moment (its port
    // blocked, say); the username and password; every packet through it, or not)
    void StartRelay(const std::vector<NetAddress> &servers, const std::string &user, const std::string &password, bool only);
    bool RelayStarted() const {
        return client.Started();
    }
    bool RelayReady() const {
        return client.Ready();
    }
    bool RelayFailed() const {
        return client.Failed();
    }
    const std::string &RelayWhy() const {
        return client.Why();
    }
    std::string RelayAddress() const;                 // ("IP:PORT", "" until it has one)
    void Permit(const NetAddress &peer);              // (an address: its IP let through the relay)
    bool Through(const NetAddress &peer) const;       // (whether a packet to it goes through the relay)
    bool HeardThrough(const NetAddress &peer) const;  // (whether its packets came through the relay)
    bool HeardDirectly(const NetAddress &peer) const; // (... or straight to the game's socket)

private:
    UdpSocket raw;
    UdpSocket toServer; // (the relay's own socket, a new port each time: the host's is the same port each match, and a
                        // TURN server refuses a new allocation from the port of one still alive, 437)
    turn::Client client;
    NetAddress server;
    std::vector<NetAddress> servers; // (all of them; `server` the one asked now, servers[next - 1])
    size_t next = 0;
    std::string user, password;
    bool only = false, saidFailed = false;
    int wrapsSaid = 0, dataSaid = 0, directSaid = 0; // (SATRECOMP_NET_DEBUG: the first packets through the relay, said)
    std::vector<NetAddress> direct, relayed; // (addresses heard directly, and through the relay)
    void Tick();
};

class Netplay {
public:
    static constexpr int kDefaultPort = 7846;
    // The packets' layout: two copies must have the same to play, and the lobby shows only matches of this one
    static constexpr uint16_t kResetControl = 0x0002; // (port::kResetBit: left out of a guess of the other side's controls)
    static constexpr int kProtocol = 3; // (2: first-to sets, their end agreed; 3: bit 0x0002 of a player's controls, Reset game: the board started again at that frame, port/bindings.h)
    // The number said to the introduction service for kProtocol: satrecomp's own (6000 and up; cps2recomp says its
    // kProtocol as it is, other toolkits their own ranges), so that its lobby and waiting room are its games' alone
    static constexpr int kLobbyProtocol = 6000 + kProtocol;
    static constexpr int kMostAhead = 8;   // frames run on guessed controls at most
    static constexpr int kKept = 16;       // states kept (more than the most a rollback goes back)
    static constexpr int kInputs = 128;    // controls kept, each side's
    static constexpr int kHashEvery = 60;  // frames between the hashes compared
    static constexpr int kDefaultDelay = 2; // frames a player's own controls are held back (fewer rollbacks)
    static constexpr double kFramesPerSecond = 59.94;
    // The introduction service (online/): a host gets a code from it, and a player joining by the code is told where
    // the host is, and the host where they are; the two then reach each other directly
    // (each game's own worker, game.cfg's online_service: CMakeLists.txt; a game without one has no online play)
#ifdef SATRECOMP_ONLINE_SERVICE
    static constexpr const char *kService = "https://" SATRECOMP_ONLINE_SERVICE ".tmcleroy.workers.dev";
    static constexpr bool kOffered = true;
#else
    static constexpr const char *kService = "";
    static constexpr bool kOffered = false;
#endif
    static const char *Service() { // (SATRECOMP_NET_SERVICE: another, for the checks: online/dev-service.mjs)
        const char *value = std::getenv("SATRECOMP_NET_SERVICE");
        return value && *value ? value : kService;
    }

    // What --host, --join and the --net-* options asked for
    struct Settings {
        bool hosting = false;
        std::string address; // (joining: the host's, or a match's code)
        int port = kDefaultPort;
        int delay = kDefaultDelay;
        std::string service = Service(); // (--net-service URL; "off": none, the host's address only)
        // (--net-relay on|only|off: 0 the relay the service offers, beside the direct addresses; 1 only the relay, every
        // packet through it (to try it); -1 none. SATRECOMP_NET_RELAY="HOST:PORT[,HOST:PORT] USER PASSWORD": that
        // server, not the service's)
        int relay = 0;
        // (--net-forward on|off: the home router asked to forward a port to the game, by UPnP or NAT-PMP (portmap.h),
        // the address outside it made told with the rest)
        bool forward = true;
        std::string renewCode, renewSecret;
        bool listed = false;  // (--net-list) the match in the lobby
        std::string name;     // (--net-name) ... under this name, and shown to the other player
        // (--net-invite TO:FROM, --net-invite-name NAME) hosting: a player in the launcher's waiting room invited to
        // the match, by their id, from this player's; the invited player's name
        std::string invite, from, inviteName;
        // (tests: each packet sent late by this many ms, give or take `jitter`, and this many in a hundred lost)
        int fakeLag = 0, fakeJitter = 0, fakeLoss = 0;
    };
    // The --host, --join and --net-* options: true if argv[i] was one (and i moved past its value)
    static bool Option(int argc, char **argv, int &i, Settings &settings, bool &online);

    explicit Netplay(const Settings &settings) : settings(settings) {}
    ~Netplay(); // (the router's forward taken away)
    // ... a step at a time, for a window that shows the wait: Begin, then Waiting each tick until it is not 0 (1:
    // the match is on; -1: it did not go, as `error` says)
    bool Begin(NetGame &game, std::string &error);
    int Waiting(NetGame &game, std::string &error);
    std::string waiting; // what is being waited for ("Waiting for the other player...")
    std::string code;    // (hosting) the match's code, once the service has given one, as said ("K7Q-M2X")
    bool Hosting() const {
        return settings.hosting;
    }
    // (hosting, --net-invite) the invited player's name, and what came of it: "", "declined" or "away"
    const std::string &Invited() const {
        return settings.inviteName;
    }
    const std::string &Invitation() const {
        return invitation;
    }
    int Ping() const; // the time a packet takes there and back (ms)
    // Whether the other side is reached through a relay (this side's or theirs): RELAY by the ping
    bool Relayed() const;
    // Whether this machine's router gives each place it sends to a port of its own (a "symmetric" or carrier-grade
    // NAT: two STUN servers saw two ports): then only the router's forward or the relay can reach it. -1: not known
    int StrictNetwork() const {
        return strict;
    }
    int Delay() const {
        return delay;
    }
    int Local() const { // this side's player (0: player 1)
        return local;
    }
    // Each tick: what has come in, sent again what has not been taken; false if the next frame must wait
    bool Ready(uint64_t frame);
    // The frame, with this side's player's controls: rollback first if a guess was wrong, then the frame itself
    void Frame(NetGame &game, uint16_t controls, bool hold = false);
    // (Early frame's, port/early_frame.h: with `hold`, the frame's controls are not sent until SendHeld, and Amend may change
    // them until then: the frame run again with them, where there is no input delay)
    void Amend(NetGame &game, uint16_t controls);
    void SendHeld();
    // The set (first_to.h): its format (the host's online_first_to) and score, counted from the frames both sides have
    // the real controls for; and whether the match ended with it won (then both have agreed on the score)
    const FirstTo &Set() const {
        return set;
    }
    bool SetFinished() const {
        return setFinished;
    }
    // Why the match is over ("" while it goes on); and whether that is a failure (a desync, the other side lost)
    std::string ended;
    bool failed = false;
    bool left = false, lost = false; // (... because the other side left, or went silent)
    void Leave(); // the match is over on this side: the other side is told
    void Report(bool last = false); // a line on how it is going (ping, rollbacks), every few seconds, to stderr
    // The two players' names (--net-name; the other's from the hello or the welcome): at most kNameMost letters
    static constexpr size_t kNameMost = 16;
    std::string Name(int player) const;
    // The chat: a line said to the other player, straight to them, sent again until they have it; and the lines that
    // have come from them since this was last asked, in order
    static constexpr size_t kChatMost = 60;
    void Say(const std::string &text);
    std::vector<std::string> TakeHeard();
    // For the report and the checks
    uint64_t Rollbacks() const {
        return rollbacks;
    }
    uint64_t Rerun() const {
        return rerun;
    }

private:
    friend struct NetplayTest; // (tests/netplay_test.cpp)
    Settings settings;
    // (the set: begun as the match is on, both sides with the host's format; its end said to the other side until both
    // have the same score, the host saying when it has the joining side's: then the winner is shown a moment, and the
    // match is over)
    FirstTo set;
    int peerTarget = 0;
    std::array<int, 2> peerScore{};
    bool peerReady = false, setFinished = false;
    uint64_t setSent = 0, setAgreed = 0;
    void BeginSet(NetGame &game);
    bool SetAgrees() const;
    void FinishSet();
    RelaySocket socket;
    std::vector<uint8_t> greeting; // (the hello or the welcome, sent again until answered)
    uint32_t build = 0;
    uint64_t began = 0, sent = 0;
    bool found = false; // (hosting: the other player has said hello)
    void Welcome(NetGame &game);
    int joinPort = 0;
    void StartAt(int frames);
    // The host's board memories, sent to the joining side in pieces (compressed)
    static constexpr size_t kChunk = 1024;
    std::vector<uint8_t> state;
    size_t stateSize = 0;
    uint32_t chunks = 0, chunksHad = 0;
    uint64_t chunkSent = 0;
    bool welcomed = false;
    std::vector<bool> had;
    // The introduction (online/)
    struct HttpAnswer {
        int status = 0;
        std::string body;
    };
    enum class Intro { Off, Stun, Asking, Polling, Done } intro = Intro::Off;
    std::string joinCode;
    std::future<std::vector<NetAddress>> stunLookup;
    std::vector<NetAddress> stunServers;
    std::array<uint8_t, 12> stunId{};
    uint64_t stunBegan = 0, stunSent = 0;
    std::string seenAs;
    // (each STUN server's answer, by stunServers' order: where it saw this socket's packets come from, "" until it
    // answers; and when the first came. Two that differ: a strict router, StrictNetwork)
    std::vector<std::string> stunSeen;
    uint64_t stunFirst = 0;
    int strict = -1;
    bool stunSaid = false; // (the network check's end said in the log)
    // (the relay: its server and credentials, asked of the service (GET /v1/relay) as STUN is; then the allocation,
    // waited for a moment before the addresses are said. Settings::relay)
    struct RelayGrant {
        bool ok = false;
        std::vector<NetAddress> servers;
        std::string where, user, password, why;
    };
    std::future<RelayGrant> relayLookup;
    bool relayAsked = false, relayTold = false, relaySaid = false;
    uint64_t relayAskedAt = 0, relayStartedAt = 0;
    uint64_t relayNoted = 0, relayHeard = 0; // (the last "through a relay" said to the other side, and heard from it: kRelay)
    // (the router's forward (portmap.h): asked for on another thread as the STUN servers are, waited for as long as
    // they are, and taken away as the match is over)
    std::future<portmap::Mapping> forwardLookup;
    portmap::Mapping forward;
    bool forwardTold = false;
    static constexpr uint64_t kRelayAfter = 3000; // (ms the direct ways are given before the relay's is tried too)
    uint64_t candidatesAt = 0; // (hosting: when the joining side's addresses were told)
    // (the match is on: the way the other side is reached, to the log; and once more if that changes, or the other
    // side says it reaches this one through its relay)
    std::string reachedSaid;
    void SayReached();
    std::future<HttpAnswer> asking;
    uint64_t askedAt = 0, codeAt = 0;
    std::string secret, invitation, gameId, gameName;
    std::vector<NetAddress> candidates;
    uint64_t punchedAt = 0;
    bool Introduce(uint64_t now, std::string &error);
    bool TakeStun(const uint8_t *data, int size, const NetAddress &from);
    // (hosting, waiting: a STUN server asked every 15 seconds, or the router forgets the port the other player is told;
    // when the answer is another address, `moved`: the service is told it, with the same code)
    NetAddress seenBy; // (the server seenAs is from)
    bool keeping = false, moved = false;
    uint64_t joinedAt = 0; // (hosting: when the service said someone joined)
    void AskStun(uint64_t now);
    void KeepOpen(uint64_t now);
    void Renew(); // (the same code asked for again)
    // (joining by a code) the host's packet came from an address the service didn't say: a strict router gives each
    // place it sends to a port of its own, so this is the port that reaches the host from here. The hello goes there too
    size_t learned = 0;
    void Punched(const NetAddress &from);
    std::string Addresses() const;
    NetAddress peer;
    int local = 0, remote = 1;
    int delay = kDefaultDelay;
    std::array<uint16_t, kInputs> localInput{}, remoteInput{};
    uint64_t localUpTo = 0, remoteUpTo = 0, remoteAck = 0, remoteFrame = 0;
    bool holding = false; // (Frame's `hold`: localUpTo a frame short of the controls there are)
    struct Kept {
        std::vector<uint8_t> state; // the game before the frame
        uint16_t used = 0;          // the other side's controls it was run with
        uint32_t hash = 0;          // the game after it (when hashed)
        uint64_t stateAt = UINT64_MAX; // (the frame `state` is the game before, in the frames as they now are)
        FirstTo::Frame result;         // (the match's result after it: run again in a rollback, counted once confirmed)
    };
    std::array<Kept, kKept> kept;
    uint64_t confirmed = 0, current = 0;
    std::map<uint64_t, uint32_t> ourHashes, theirHashes;
    uint64_t lastHashFrame = 0;
    uint32_t lastHash = 0;
    double ahead = 0, theirAhead = 0;
    int waitTicks = 0;
    uint64_t waitedAt = UINT64_MAX;
    uint32_t echo = 0;
    uint64_t echoAt = 0;
    double ping = 0;
    uint64_t lastHeard = 0;
    uint64_t rollbacks = 0, rerun = 0, waits = 0, lastReport = 0, reportedRollbacks = 0;
    int mostRerun = 0;
    double worst = 0;
    uint64_t over = 0;
    struct Late {
        uint64_t due;
        NetAddress to;
        std::vector<uint8_t> data;
    };
    std::deque<Late> late;
    uint64_t random = 0x2545F4914F6CDD1Dull;
    std::string theirName;
    std::deque<std::pair<uint32_t, std::string>> unheard;
    uint32_t said = 0, heardUpTo = 0;
    uint64_t saidAt = 0;
    std::vector<std::string> heard;
    void SendChat(uint64_t now);
    void Send(const std::vector<uint8_t> &packet);
    void SendTo(const NetAddress &to, const std::vector<uint8_t> &packet);
    void SendInputs();
    void Pump();
    void Take(const uint8_t *data, size_t size);
    void Run(NetGame &game, uint64_t at, bool drawing, bool picture);
    void Compare();
};

// The features online play leaves as they are for each player (how the picture is drawn), takes from the host
// (what changes play), or turns off (training and its readouts)
enum class NetShare { Own, Host, Off };
NetShare NetShared(const std::string &name, const std::string &category);

} // namespace port
