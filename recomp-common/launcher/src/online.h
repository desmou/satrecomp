// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#pragma once
// Online play (launcher::Online): the addresses another player can reach this machine at, for the Host row, and
// the lobby's list of open matches, and the waiting room's players and invitations.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace launcher {

struct LocalAddress {
    std::string address; // "203.0.113.5"
    std::string kind;    // "home network", "Tailscale", "VPN" or "" (a public address)
};

// This machine's IPv4 addresses (not the loopback), those on a home network first
std::vector<LocalAddress> local_addresses();

// Matches on this network, found without the online service (cps2recomp #751): a host's game, while it waits for
// players, says what it is every second by a UDP broadcast to kLanPort (LanBeacon), and says the same to a kLanAsk sent
// straight to its game's port. The Online page listens (LanListener) and lists them, each joined at its address.
constexpr int kLanPort = 7846;
constexpr const char* kLanAsk = "RECOMP-LAN?";
struct LanMatch {
    std::string game;    // (by id)
    std::string title;   // (its name)
    std::string version; // (the host's: joining needs the same)
    int protocol = 0;
    std::string name;    // (the host's, "" for none)
    std::string address; // ("203.0.113.20:7845": the IP the words came from, and the game's port they say)
    int port = 0;
    int wanted = 1;      // (players still wanted)
    uint64_t heard = 0;  // (ms, a steady clock's)
};
// The words a host says (all but `address`: the listener has the IP from the packet), and what heard words say (false:
// not a host's words)
std::string lan_words(const LanMatch& match);
bool lan_read(const char* data, size_t size, const std::string& from, LanMatch& match);

// The host's side: its words broadcast on every network of this machine (255.255.255.255, and each network's own
// broadcast address, as some systems send the first on one network only), at most once a second
class LanBeacon {
public:
    ~LanBeacon();
    void say(const std::string& words);

private:
    intptr_t handle = -1;
    bool failed = false;
    uint64_t said = 0;
    std::vector<uint32_t> broadcasts;
    uint64_t listed = 0;
};

// The launcher's side: the hosts' words heard on kLanPort (several launchers on one machine can listen at once), and a
// host asked at its address (a network whose router keeps broadcasts from the others: a typed address)
class LanListener {
public:
    ~LanListener();
    // Whether it is listening (tried again each call until it is)
    bool open();
    // The matches heard in the last few seconds, this machine's own left out
    const std::vector<LanMatch>& matches();
    // A host asked for its words: its IPv4 address, or a name, and its game's port
    void ask(const std::string& host, int port);
    // Whether a host at `host` (as ask was given it, its IP) was heard since `since`, and its words
    bool heard(const std::string& host, uint64_t since, LanMatch& match);
    void close();

private:
    intptr_t handle = -1;
    intptr_t asker = -1; // (ask's socket)
    uint64_t tried = 0;
    std::vector<LanMatch> found;
    std::vector<std::string> own; // (this machine's addresses)
    uint64_t own_at = 0;
    std::string asked_ip; // (ask's host, as an IP)
};
// A steady clock's ms, as LanMatch::heard has them
uint64_t lan_now();
// Whether a join box's text is a host's address (an IPv4 address, a name with a dot, or either with :PORT) rather than a
// match's code; its host and port (`port` unless said)
bool lan_address(const std::string& text, std::string& host, int& port);

// A match waiting in the lobby (launcher::Online::lobby): its code, its host's name, and how long it has waited
struct OpenMatch {
    std::string game;  // (a collection's lobby: which game's, by id)
    std::string title; // (... and its name, for a game the collection hasn't)
    std::string version; // (the host's version: joining needs the same)
    std::string code;
    std::string name;
    int waiting = 0; // (seconds)
    bool watching = false; // running match: Watch instead of Join
    int ping = -1; // (ms, the service's guess from how far apart the two players are; -1: it couldn't say)
};
// The lobby's list, fetched from `url` with the system's curl (blocks: for another thread); false if there was no
// answer
bool fetch_lobby(const std::string& url, std::vector<OpenMatch>& matches);

// Which game a match's code is for (Collection::code_lookup): the HTTP status (0: no answer), and from a 200 the
// game's id and name, or from another the service's error
struct CodeLookup {
    int status = 0;
    std::string game, title, version, error;
};
CodeLookup lookup_code(const std::string& url);

// The waiting room (Collection::room): the other players whose Online page is open, each to invite to a match, and
// the invitations waiting for this player. A check-in says who this player is (their secret, from which the service
// makes their id), their name, the games they have, and whether others may invite them.
struct RoomPlayer {
    std::string id;   // (12 hex digits)
    std::string name;
    std::vector<std::string> games; // (by id: those they have a game file for)
    std::string country;            // (the two letters of the country they chose to show, or "": flags.h)
    std::string version;            // (theirs; "" from a service that doesn't say it: then it is this player's)
    int ping = -1;                  // (ms, the service's guess from how far apart the two players are; -1: it couldn't say)
    bool asks = false;              // (their launcher takes challenges: Invite asks first, and starts no game until they accept)
    bool away = false;              // (no input in their launcher for a while: not to be challenged)
    bool busy = false;              // (just accepted a challenge, theirs or another's: their match is starting)
};
struct Invitation {
    std::string code; // (the match's: joining it is accepting)
    std::string from; // (the host's id: for a block)
    std::string name; // (the host's)
    std::string game, title, version;
    // (the match's set, as the host's game says it: "Casual", or "FT3", "FT5"... a first-to set; "" from a game or a
    // service that doesn't say it)
    std::string set;
    // (a challenge: no match yet. Accepting is room_accept; the asker's game then starts and invites this player,
    // which the launcher joins. `code` is "ask:" and the asker's id, for room_decline)
    bool ask = false;
};
// The invitations in a check-in's answer
std::vector<Invitation> Invitations(const std::string& json);
struct RoomCheckIn {
    std::string secret, name;
    std::string country; // (shown with the name to the others, if the player chose one: two letters, ISO 3166-1)
    std::vector<std::string> games;
    int protocol = 0;
    std::string version;
    bool invitable = true;
    std::vector<std::string> blocked; // (ids)
    bool lobby = false;               // (every game's open matches in the answer too: Room::matches)
    bool away = false;                // (no input for a while: the others see the player away, and can't challenge them)
    // The player's challenge, waiting for an answer (`ask_to` empty: none): the player asked, and the game
    std::string ask_to, ask_game, ask_title;
};
// What became of the player's challenge (Room::ask), as the service says it: "waiting", "accepted" (start the game and
// host), "crossed" (they had challenged this player to the same game: join theirs), "declined", "unanswered", "busy",
// "away"; "" from a service without challenges
struct AskState {
    std::string to, game, state;
};
struct Room {
    bool ok = false; // (an answer came)
    std::string id;  // this player's
    std::vector<RoomPlayer> players;
    std::vector<RoomPlayer> others; // (those on another version: shown with it, not to be invited)
    std::vector<Invitation> invitations;
    bool listed = false; // (the lobby's list came with it: asked for (RoomCheckIn::lobby), and from a service that says it)
    std::vector<OpenMatch> matches;
    AskState ask;
};
// A check-in at `url` (blocks: for another thread)
Room room_check_in(const std::string& url, const RoomCheckIn& me);
// Leaving the room (`url` + "/leave"), or declining an invitation (`url` + "/decline"), sent and not waited for
void room_leave(const std::string& url, const std::string& secret);
void room_decline(const std::string& url, const std::string& secret, const std::string& code);
// Accepting a challenge from the player `from` (blocks: for another thread): whether it still stood
bool room_accept(const std::string& url, const std::string& secret, const std::string& from);
// A new secret for the waiting room (32 hex digits), kept in launcher.ini
std::string new_room_secret();

}  // namespace launcher
