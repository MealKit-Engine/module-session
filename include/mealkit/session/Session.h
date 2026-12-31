#pragma once

#include "mealkit/core/Types.h"

#include <string>
#include <vector>

// The match session as the game sees it (docs/ENGINE_MODULES.md "Multiplayer as a module").
// Game code (GameContext::session, GameInstance::lobby, headless bot hooks, game::Simulation) uses only session::Session and the
// types here, so it doesn't depend on the net module. net::LockstepSession implements it (lockstep over UDP or an online transport,
// and the offline/replay path). Setting up a session (host, join, transports, network conditions) stays on the implementation,
// which game::MatchService owns.
//
// Per tick: canExecute(t) → inputs(t) → run the tick → tickExecuted(t, hash) → submitLocalInput(t + inputDelay, input).
// Confirmed commands (submitCommand) ride with a confirmed tick's inputs; read them with forEachCommand (games use sim/Commands.h).
namespace mealkit::session {

inline constexpr u32 kMaxPlayers = 8;
inline constexpr u32 kMaxLocalPlayers = 4; // players on one PC (shared screen, split screen)
inline constexpr u8 kNoPlayer = 0xFF;     // localPlayerAt: that local player has no place in the room (yet)
inline constexpr u32 kInputBytes = 8;   // player input size defined by the game (per tick)
inline constexpr u32 kTickWindow = 256; // range of ticks that can be handled at once (about 8.5 seconds at 30Hz)
inline constexpr u32 kMaxCommandBytes = 200;     // max size of one command
inline constexpr u32 kCommandBytesPerTick = 256; // commands carried per tick (including a 2-byte header per command)
inline constexpr u32 kMaxLoadoutBytes = 128;     // match start data per player (so 8 players fit in one start packet)
inline constexpr u32 kMaxNameBytes = 24;         // player name shown in the lobby (UTF-8, cut by character if longer)
inline constexpr u32 kMaxChatBytes = 120;        // one chat line (UTF-8)
inline constexpr u32 kChatLogSize = 50;          // number of lines chatLog() keeps
inline constexpr f64 kChatInterval = 0.5;        // minimum interval between my chat lines (seconds)
// Engine confirmed command name (command type = fnv1a of the name): player connect/disconnect. Contents [connected u8][loadout bytes], sending player = that slot
inline constexpr const char* kPresenceCommand = "mealkit.net.Presence";

struct PlayerInput {
    u8 bytes[kInputBytes] = {};
};

struct TickInputs {
    PlayerInput players[kMaxPlayers];
    u16 commandBytes = 0;                   // bytes used in commands
    u8 commands[kCommandBytesPerTick] = {}; // repeated [player u8][size u8][contents] (read with forEachCommand)
};

// This tick's confirmed commands: f(player, contents, size)
template <class F>
void forEachCommand(const TickInputs& in, F&& f) {
    u32 i = 0;
    while (i + 2 <= in.commandBytes) {
        const u8 player = in.commands[i];
        const u32 size = in.commands[i + 1];
        if (i + 2 + size > in.commandBytes) break;
        if (player < kMaxPlayers) f(player, in.commands + i + 2, size); // games index by the player: a damaged packet has any byte
        i += 2 + size;
    }
}

enum class SessionState : u8 {
    Idle,       // before start
    Connecting, // client: connecting to the host
    Lobby,      // waiting for match start
    Running,    // simulation in progress
    Ended,      // ended (see endReason)
};

struct SessionStats {
    f32 rttMs = 0.0f; // client: round-trip time to the host
    u32 sentBytesPerSec = 0;
    u32 recvBytesPerSec = 0;
};

// Device a player plays with (shown in the lobby; crossplay matches mix platforms). Information only: the simulation sees quantized input
enum class InputKind : u8 { KeyboardMouse, Gamepad, Touch };
const char* inputKindName(InputKind kind); // "keyboard/mouse", "gamepad", "touch" (English, logs)

// One person in the lobby (collected by the host and distributed via lobby signals)
struct LobbyMember {
    u8 player = 0; // player index (the host's is 0 unless the host changed or moved). Renumbered without gaps when the match starts
    std::string name;
    bool ready = false;
    bool host = false;
    InputKind input = InputKind::KeyboardMouse;
    u32 pingMs = 0;          // round-trip time to the host (measured by the host, 0 for the host itself)
    std::vector<u8> loadout; // match start data that person picked (read with game::readLobbyLoadout)
    bool guest = false;      // plays on the same PC as `owner` (setLocalPlayers): ready, leaves and is removed together with them
    u8 owner = 0;            // that PC's first player (the player itself when it isn't a guest)
    // Who it is, the same number in every room and after a restart (game::Moderation: blocking, reports): the platform's user id in an online lobby, else
    // made from their game's install id, which can't be worked out from it. The same for everyone on one PC. 0 = not known
    u64 person = 0;
};

struct ChatMessage {
    u32 serial = 0; // order received in this session (from 1): lets the screen recognize new lines
    u8 player = 0;
    std::string name; // name at send time
    std::string text;
    u64 person = 0; // who, as in LobbyMember: another player may have that index later
};

// Content hash components (compared separately to report rejection reasons): order of game::MatchData::contentParts
enum class ContentPart : u8 { Scene, Models, Tuning, Project, Tables, Dialogue, Count };

// Connection rejection reason (client, rejectInfo())
// Input: the host only takes players with its own input kind. Crossplay: another OS and one side turned crossplay off
// Kicked: the host removed this player from the room (Session::kickPlayer)
enum class RejectReason : u8 { None, Version, Platform, Content, Full, InProgress, Input, Crossplay, Kicked };
// A pack mounted on this peer (platform/Pack.h manifest: id and version). The host sends its list with every rejection, so a client
// that is missing a DLC or mod can say which one (docs/DECISIONS.md 2026-12-16)
struct PackInfo {
    std::string id;
    std::string version;
};
inline constexpr u32 kMaxPacks = 16; // listed packs per peer (more are left out of the rejection text)

struct RejectInfo {
    RejectReason reason = RejectReason::None;
    u32 contentMask = 0;      // Content: differing components (bit = ContentPart)
    std::string hostVersion;  // Version: the host's game version
    std::string hostGroup;    // Platform: the host's determinism group
    std::string hostPlatform; // Crossplay: the host's OS
    InputKind hostInput = InputKind::KeyboardMouse; // Input: the host's input kind
    std::vector<PackInfo> hostPacks; // the host's packs (every rejection; empty from a host without the list)
};

// Cuts a UTF-8 string to at most maxBytes on character boundaries (names, chat)
std::string clampUtf8(const std::string& text, u32 maxBytes);
// Lobby name of another player on the same PC: their own, or "<name> (2)" for local index 1 (empty when neither has a name)
std::string guestName(const std::string& own, const std::string& name, u32 localIndex);

// Automatic input delay adjustment (host): set at match start from round-trip times measured in the lobby, and changed 1 tick at a time mid-match from the same tick for everyone via an engine confirmed command
struct AutoDelay {
    bool enabled = false;
    f32 tickMs = 1000.0f / 30.0f; // length of one tick (project tick rate)
    u32 minTicks = 2;             // never shorter than this, even on the same router
    u32 maxTicks = 8;             // peers farther than this stutter (the lobby warns)
};

// Input delay (ticks) for this round-trip time (ms): time for the farthest peer's input to reach everyone via the host + jitter margin + one tick
u32 delayForRtt(f32 rttMs, const AutoDelay& autoDelay);

// Value that differs per executable (used instead when the simulation version is unknown)
u32 buildId();
// Determinism group: compiler and CPU ("msvc-x64", "clang-x64", "clang-arm64" ...). Until cross-platform determinism is verified (stage 5)
// peers in a different group are rejected
const char* determinismGroup();
// Operating system ("windows", "linux", "macos", ...): players who turn crossplay off only meet peers of the same one
const char* platformName();

class Session {
public:
    virtual ~Session() = default;

    // ---- State
    virtual SessionState state() const = 0;
    virtual const char* endReason() const = 0;
    virtual const RejectInfo& rejectInfo() const = 0; // client: why the host rejected the connection (after Ended)
    virtual bool isHost() const = 0;
    virtual bool isOffline() const = 0;
    virtual bool isReplay() const = 0;
    virtual u32 replayTicks() const = 0; // number of recorded ticks (0 if not a replay)
    virtual u8 localPlayer() const = 0;
    virtual u32 playerCount() const = 0;      // match player count (confirmed after Running)
    virtual u32 lobbyPlayerCount() const = 0; // lobby player count
    virtual u32 maxPlayers() const = 0;
    virtual u64 seed() const = 0;
    virtual u32 matchData() const = 0;
    virtual u32 matchIndex() const = 0; // number of matches started (the first match is 1)
    virtual u32 inputDelay() const = 0;
    virtual u64 contentHash() const = 0;
    virtual bool crossplay() const = 0;
    virtual u32 hostMigrations() const = 0;
    virtual const SessionStats& stats() const = 0;
    virtual u32 pingMs(u32 player) const = 0; // round-trip time to the host (0 for the host)
    // The match is stalled waiting for these players' inputs (bit = player index, only when stalled over 0.15 s)
    virtual u32 waitingFor() const = 0;
    virtual bool desynced() const = 0;
    virtual u32 desyncTick() const = 0;

    // ---- Lobby (names, ready, input kind, loadouts, chat)
    virtual void setLocalName(const std::string& name) = 0; // up to kMaxNameBytes
    virtual const std::string& localName() const = 0;
    virtual void setLocalReady(bool ready) = 0;
    virtual bool localReady() const = 0;
    virtual void setLocalInputKind(InputKind kind) = 0;
    virtual InputKind localInputKind() const = 0;
    virtual const std::vector<LobbyMember>& lobbyMembers() const = 0; // player index order, including the host
    // Match start data (game/Loadout.h): up to kMaxLoadoutBytes, false if over. Confirmed values per player after Running
    virtual bool setLocalLoadout(const void* data, u32 size) = 0;
    virtual const std::vector<u8>& loadout(u32 player) const = 0;
    // One line, cut to kMaxChatBytes; false for empty lines or faster than kChatInterval. Not in input recordings
    virtual bool sendChat(const std::string& text) = 0;
    virtual const std::vector<ChatMessage>& chatLog() const = 0; // received order, the last kChatLogSize lines
    // Room management, host only (false: not the host, no such player, or not possible in this state)
    // Removes a player and everyone on the same PC, in the lobby or mid-match. Their session ends with RejectReason::Kicked, and that game can't come back while this
    // host keeps the room, not after a restart either (net::LockstepSession::setInstallId, which the game's start sets)
    virtual bool kickPlayer(u32 player) = 0;
    // Lobby: the player becomes the host and I stay in the room as a player, in my place. Everyone else follows by themselves
    virtual bool passHost(u32 player) = 0;
    // Lobby: the player takes the place (index below maxPlayers) `to`; whoever is there takes theirs. The match keeps this order, without gaps.
    // Until the first move the host is player 0 in a match
    virtual bool movePlayer(u32 player, u32 to) = 0;
    // ---- Several players on one PC (shared screen or split screen). Each has a player index, input, loadout and commands of its own;
    // local index 0 is the player above (localPlayer, setLocalName, ...), 1.. are the others. Sessions without support keep the defaults
    virtual u32 localPlayerCount() const { return 1; }
    // Player index of a local player; kNoPlayer when there is none, or the host hasn't given it a place yet
    virtual u8 localPlayerAt(u32 index) const { return index == 0 ? localPlayer() : kNoPlayer; }
    // How many play on this PC (1..kMaxLocalPlayers): before a session or in the lobby, false in a match or when the room has no space.
    // Stays for the next sessions of this object
    virtual bool setLocalPlayers(u32 count) { return count == 1; }
    // Empty name: made from mine ("Mina (2)"). A loadout nobody set is a copy of mine
    virtual void setLocalNameAt(u32 index, const std::string& name) {
        if (index == 0) setLocalName(name);
    }
    virtual bool setLocalLoadoutAt(u32 index, const void* data, u32 size) { return index == 0 && setLocalLoadout(data, size); }
    // Bits of the players on this PC
    u32 localPlayerMask() const {
        u32 mask = 0;
        for (u32 i = 0; i < localPlayerCount(); ++i)
            if (const u8 player = localPlayerAt(i); player < kMaxPlayers) mask |= 1u << player;
        return mask;
    }
    bool isLocalPlayer(u32 player) const { return player < kMaxPlayers && (localPlayerMask() & (1u << player)) != 0; }

    virtual void startMatch(u64 seed, u32 matchData) = 0; // host only: lobby → running
    virtual void returnToLobby() = 0;                     // host only: running → lobby

    // ---- Ticks
    virtual bool canExecute(u32 tick) const = 0;
    virtual const TickInputs& inputs(u32 tick) const = 0;
    virtual void tickExecuted(u32 tick, u64 stateHash) = 0; // right after running the tick
    virtual void submitLocalInput(u32 tick, const PlayerInput& input) = 0; // one player on this PC (further ones stand still)
    // The input of every player on this PC for this tick, in local index order. Call it once per tick instead of submitLocalInput
    virtual void submitLocalInputs(u32 tick, const PlayerInput* inputs, u32 count) {
        if (count > 0) submitLocalInput(tick, inputs[0]);
    }
    // Confirmed command (only Running, size 1..kMaxCommandBytes): goes into the next confirmed tick. false if the queue is full
    virtual bool submitCommand(const void* data, u32 size) = 0;
    virtual bool submitCommandAt(u32 index, const void* data, u32 size) { return index == 0 && submitCommand(data, size); } // sent by that local player
    virtual u32 connectedMask() const = 0; // players connected during the match (bit = player index, as of executed ticks)

    // ---- Late join (host provides a snapshot, the joiner fast-forwards)
    virtual bool snapshotWanted() const = 0;
    virtual void provideSnapshot(u32 tick, const std::vector<u8>& bytes) = 0;
    virtual u32 joinTick() const = 0;
    virtual bool takeJoinSnapshot(std::vector<u8>& out) = 0;
    virtual bool catchingUp() const = 0;
};

} // namespace mealkit::session
