#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace skylanders::online {

// The session messages. On the wire each one is: type (u16), length of what follows (u16), the
// fields, all little-endian; a string is a length byte and that many UTF-8 bytes, a float its
// IEEE-754 bits as a u32 (finite only), a list a count byte and its entries. A datagram's
// payload holds one or more messages. A reader skips message types it does not know by their
// length, and ignores bytes past the fields it knows inside a message (a later version may add
// fields at the end).
// Version 2 (stage 1B, docs/online-1B.md section 2): the hero pose, attack presses, world
// requests and their decisions, applied steps, level ends, reactions and End session's drain. A
// version 1 game is refused at its Hello (kVersion), so the two never mix in one session.
// Version 3 (stage 3, the pilot; future/online-3.md section 3.2): BackendFrame, the backend's
// frames on the session's lanes, and Welcome's backend mode and table digest. A version 2 game is
// refused at its Hello the same way.
constexpr uint16_t kProtocolVersion = 3;
constexpr size_t kMaxNameBytes = 32;
constexpr size_t kMaxZoneBytes = 128;
constexpr size_t kMaxRefuseTextBytes = 200;
constexpr size_t kMaxPlayerEntries = 8;
constexpr size_t kMessageHeaderSize = 4;
// The steps one AppliedStep carries. 32 steps of at most 25 bytes keep the message under a
// datagram's payload (netplay kMaxPayload, 1200 bytes less the header) with room for its key;
// a chain with more steps than this is cut by the sender (stage 1B's two-player trigger, the
// longest chain the design names, sends a handful).
constexpr size_t kMaxAppliedSteps = 32;
// The bytes one BackendFrame carries: the backend's kMaxFrameBytes (skylanders-portal
// src/backend/limits.h), so a frame and its 4-byte message header fit a datagram's payload
// (netplay kMaxPayload, 1174 bytes). The session library does not include the backend; the game's
// bridge checks the two are equal.
constexpr size_t kMaxBackendFrameBytes = 1152;
// Welcome's backend_mode bits (stage 3 section 3.2, D4): what S's backend runs, fixed for the
// session. 0: no backend (the setting off, the plain 1B path).
constexpr uint8_t kBackendModeRecordsPilot = 0x01;  // online_records_pilot
constexpr uint8_t kBackendModeChurn = 0x02;         // dev_backend_churn (the dev.churn kind)
// Stage 4 (docs/online-4.md D5; cross-stage decision 1): the player records, client puppets and
// roster (online_records_players), and 1B's request kinds on the generic table
// (online_requests_generic).
constexpr uint8_t kBackendModeRecordsPlayers = 0x04;
constexpr uint8_t kBackendModeRequestsGeneric = 0x08;
// Stage 5 (future/online-5.md D16; cross-stage decision 1, bit 4): the enemy records, the client
// simulation boundary and the occurrence scheduler (online_records_enemies).
constexpr uint8_t kBackendModeRecordsEnemies = 0x10;
// Stage 6 (future/online-6.md D25; cross-stage decision 1, bit 5 `records_world`): the world
// records, leases, scenes and the session pause (online_records_world). Bit 4 is stage 5's.
constexpr uint8_t kBackendModeRecordsWorld = 0x20;
// Stage 7 (future/online-7.md section 3 "Settings"; cross-stage decision 1, bit 6): every stage 7
// record, suppression and request path together (online_records_progress), so every client follows
// S. Bits 4 and 5 are stages 5 and 6's (records_enemies, records_world); bit 7 is reserved for 1C's
// save_handback.
constexpr uint8_t kBackendModeRecordsProgress = 0x40;
constexpr uint8_t kBackendModeKnown = kBackendModeRecordsPilot | kBackendModeChurn |
                                      kBackendModeRecordsPlayers | kBackendModeRequestsGeneric |
                                      kBackendModeRecordsEnemies | kBackendModeRecordsWorld |
                                      kBackendModeRecordsProgress;
// Hello's flags (stage 4 item 2): a trailing byte, so a Hello without it reads as 0. A bit outside
// kHelloFlagsKnown makes the message invalid.
constexpr uint8_t kHelloSynthetic = 0x01;  // a synthetic peer (tools/headless_peer); S accepts it
                                           // only under dev_synthetic_peers
constexpr uint8_t kHelloFlagsKnown = kHelloSynthetic;

using BuildDigest = std::array<uint8_t, 32>;
using OwnerToken = std::array<uint8_t, 16>;  // all zero: none
bool IsNone(const OwnerToken& token);

enum class MessageType : uint16_t {
  kHello = 1,
  kWelcome = 2,
  kRefuse = 3,
  kBye = 4,
  kPing = 5,
  kPong = 6,
  kLevelRequest = 7,
  kLevelLoad = 8,
  kLevelLoaded = 9,
  kBarrierGo = 10,
  kPlayerList = 11,
  kPlayerPose = 12,
  kPlayerAction = 13,
  kWorldRequest = 14,
  kWorldDecision = 15,
  kAppliedStep = 16,
  kLevelEnd = 17,
  kReaction = 18,
  kSessionClosing = 19,
  kSessionClosed = 20,
  kSceneBarrier = 21,
  kBackendFrame = 22,
  // Stage 4.
  kPlayerActionShown = 23,
  kPlayerPoseShown = 24,
  // Stage 5.
  kOccurrenceAccept = 25,
  kAttackPress = 26,
  kEnemyPoses = 30,  // stage 5's number block (25, 26, 30 to 34): after the contiguous run
  // Stage 1C's block (50-54, the 24-hour push's number blocks): types outside the contiguous run
  // 1..kLastType (protocol.cpp). TypeOf and the decoder map them explicitly.
  kOwnerFlags = 50,
  // Stage 8's block (55-59): the Hello gate's stateless answers (design 3.4, D10).
  kHelloCookie = 55,
  kJoinWait = 56,
  // Swap Force Online's instant join (2026-11-21): the host's save for a joining game.
  kSaveImage = 57,
};

enum class RefuseReason : uint8_t {
  kVersion = 1,   // another protocol version
  kDigest = 2,    // another build of the game
  kFull = 3,      // every place is taken
  kNotOwner = 4,  // a wrong owner token, or a request only the owner may make
  kOther = 5,     // also what an unknown reason reads as
  // Stage 8 item 4 (the Hello gate, design 3.4): refusals in plain words for a joiner.
  kWrongCode = 6,  // the join code's secret does not match
  kBusy = 7,       // every pending place is taken: try again
  kNotLetIn = 8,   // the owner refused it, or did not let it in within the time ("timed out")
  kCodeSpent = 9,  // too many wrong codes: no new joiner until the owner makes a new code
};
const char* RefuseReasonName(RefuseReason reason);

// Why a Bye was sent (stage 8: a joiner is told why its session ended). A trailing byte: a Bye
// without it (any Bye from before it) reads as kLeave, and so does a value this build does not know.
enum class ByeReason : uint8_t {
  kLeave = 0,     // the sender leaves (a client's own leave)
  kRemoved = 1,   // the server removed this client (RemoveClient: the owner's kick, a backend overflow)
  kEnded = 2,     // the session ended: End session's drain is done for this client, or the server stopped
  kReplaced = 3,  // the owner connected again from another address
};
const char* ByeReasonName(ByeReason reason);

// Client to server, first: who is joining.
struct Hello {
  uint16_t protocol_version = kProtocolVersion;
  BuildDigest build_digest{};
  uint16_t figure_id = 0;
  uint16_t figure_variant = 0;
  std::string name;        // UTF-8, at most kMaxNameBytes
  OwnerToken owner_token{};
  uint8_t flags = 0;       // kHello* bits (stage 4); trailing on the wire
  // Stage 8 item 4 (design 3.4, D10), trailing after flags, all three or none (a Hello without
  // them reads as 0): the joiner's nonce (fresh per Connect, from the OS random source), the join
  // code's secret (0: none; the owner presents its token instead) and the cookie from S's
  // HelloCookie (0: none yet). S checks them only with its Hello gate on (ServerSettings::gate).
  uint64_t client_nonce = 0;
  uint32_t join_secret = 0;
  uint64_t cookie = 0;
  bool operator==(const Hello&) const = default;
};

// Server to client: accepted. tick_hz is the rate of the server's tick (the client's tick
// estimate needs it). level_generation 0: no level yet. Version 3 adds two fields at the end
// (stage 3 section 3.2, D4): backend_mode (kBackendMode* bits; a bit outside kBackendModeKnown
// makes the message invalid) and backend_table_digest (the digest of S's kind table for that
// mode; 0 with mode 0). A client builds its kind table from the mode before its first level load
// and leaves the session if its own digest for that mode differs.
struct Welcome {
  uint16_t peer_id = 0;
  uint32_t session_id = 0;
  uint16_t tick_hz = 0;
  uint64_t server_tick = 0;
  uint32_t level_generation = 0;
  std::string level_zone;  // at most kMaxZoneBytes
  uint8_t backend_mode = 0;
  uint64_t backend_table_digest = 0;
  bool operator==(const Welcome&) const = default;
};

// Server to client: not accepted (before a Welcome), or a request turned down (after it).
struct Refuse {
  RefuseReason reason = RefuseReason::kOther;
  std::string text;  // at most kMaxRefuseTextBytes
  bool operator==(const Refuse&) const = default;
};

// Either side: leaving. The server says why (stage 8); a client's own Bye is kLeave.
struct Bye {
  ByeReason reason = ByeReason::kLeave;
  bool operator==(const Bye&) const = default;
};

// Client to server, every second: clock sync and liveness.
struct Ping {
  uint64_t client_time_us = 0;
  bool operator==(const Ping&) const = default;
};

struct Pong {
  uint64_t client_time_us = 0;  // the Ping's, echoed
  uint64_t server_tick = 0;
  bool operator==(const Pong&) const = default;
};

// The owner to the server: change the level.
struct LevelRequest {
  std::string zone;
  bool operator==(const LevelRequest&) const = default;
};

// Server to clients: load this level; it is generation `generation`.
struct LevelLoad {
  uint32_t generation = 0;
  std::string zone;
  bool operator==(const LevelLoad&) const = default;
};

// Client to server: the level of this generation is up.
struct LevelLoaded {
  uint32_t generation = 0;
  bool operator==(const LevelLoaded&) const = default;
};

// Server to clients: everyone has the level; it starts at this server tick.
struct BarrierGo {
  uint32_t generation = 0;
  uint64_t start_tick = 0;
  bool operator==(const BarrierGo&) const = default;
};

struct PlayerEntry {
  uint16_t peer_id = 0;
  std::string name;
  bool operator==(const PlayerEntry&) const = default;
};

// Server to clients: who is in the session (sent when it changes).
struct PlayerList {
  std::vector<PlayerEntry> players;  // at most kMaxPlayerEntries
  bool operator==(const PlayerList&) const = default;
};

// ---------------------------------------------------------------------------------------------
// Version 2: the playable route (docs/online-1B.md section 2, "Protocol v2", "Requests: keys,
// retries and pose order", "Entity identity", "The echo boundary").

// FNV-1a, 32 bits, over the bytes of a name: the name and class hashes of an EntityRef. Every peer
// computes it the same way from the same string, so a hash is comparable across peers.
uint32_t NameHash(std::string_view name);

// Which entity a ref names. kSelf is the sender's own hero (the entering entity of its trigger
// event, the activator of its telegram): the receiver maps it to the sender's puppet. kWorld is an
// entity of the level, named by its world mID and validated by its name and class hashes.
enum class RefKind : uint8_t {
  kNone = 0,
  kSelf = 1,
  kWorld = 2,
};

// An entity across peers (design: "Entity identity"). It resolves only in its own generation. The
// world mID is the key; the hashes validate it and do not tell repeated unnamed entities apart. A
// ref that resolves to nothing or to more than one entity is refused `unresolved`, never guessed.
// For kNone and kSelf only `generation` means anything; the other fields must be 0 (a ref with
// any of them set is neither encoded nor decoded).
struct EntityRef {
  RefKind kind = RefKind::kNone;
  uint32_t generation = 0;
  uint32_t mid = 0;
  uint32_t name_hash = 0;
  uint32_t class_hash = 0;
  auto operator<=>(const EntityRef&) const = default;
};
EntityRef SelfRef(uint32_t generation);
EntityRef WorldRef(uint32_t generation, uint32_t mid, uint32_t name_hash, uint32_t class_hash);

// "Telegram N of messenger M" (design: the telegram key; X7 named it in prep as
// "<messenger>#<N>", N its index in its telegram list, with the list's owner
// "<component class>+<offset>" logged beside it). `list_owner_hash` is NameHash of that owner
// text: it validates the key the way the cross-side check compared owners, it is not a second key.
struct TelegramKey {
  EntityRef messenger;
  uint32_t list_owner_hash = 0;
  uint16_t index = 0;
  auto operator<=>(const TelegramKey&) const = default;
};

// A scene occurrence (design: Scenes): the request key's generation, the scene's sequence number on
// S in that generation, and the scene message's recipient. `name_hash` is the check field
// (docs/online-1B.md, amendment g): NameHash of the cutscene's name (the instance's +44), or of
// "conversation" for a conversation. It is part of the key, so a skip that names another scene than
// S's occurrence with that sequence and recipient is another key, and S finds no open occurrence
// for it (`scene ended`).
struct SceneKey {
  uint32_t scene_sequence = 0;
  EntityRef recipient;
  uint32_t name_hash = 0;
  auto operator<=>(const SceneKey&) const = default;
};

enum class RequestKind : uint8_t {
  kTrigger = 1,    // the hero's trigger event at sub_82AE9330
  kTelegram = 2,   // a hero-activated telegram that does not start inside a trigger enter
  kSceneSkip = 3,  // a skip of a scene occurrence
};

// The r6 bit of sub_82AE9330 (X8 confirms the values; touch only if X8 keeps it in requests).
enum class TriggerEvent : uint8_t {
  kNone = 0,
  kEnter = 1,
  kExit = 2,
  kTouch = 4,
};

// The request key (design: "Requests: keys, retries and pose order"). Only the fields of its kind
// are on the wire; the others stay 0 (the builders below fill a key that way, and the decoder
// leaves them so), so keys compare equal exactly when the design's tuples do.
//   trigger:   (peer, trigger, event kind, the client's enter sequence, generation); an exit and a
//              touch carry the enter sequence of the enter they belong to
//   telegram:  (peer, the peer's request sequence in the generation, telegram key, generation)
//   skip:      (peer, scene occurrence (generation, scene sequence, recipient, name hash), the
//              peer's skip sequence in the generation)
// The server overwrites `peer` with the sender's peer id, so a client cannot speak for another.
struct RequestKey {
  uint16_t peer = 0;
  uint32_t generation = 0;
  RequestKind kind = RequestKind::kTrigger;
  EntityRef trigger;                          // kTrigger
  TriggerEvent event = TriggerEvent::kNone;   // kTrigger
  uint32_t enter_sequence = 0;                // kTrigger
  uint32_t request_sequence = 0;              // kTelegram
  TelegramKey telegram;                       // kTelegram
  SceneKey scene;                             // kSceneSkip
  uint32_t skip_sequence = 0;                 // kSceneSkip
  auto operator<=>(const RequestKey&) const = default;
};
RequestKey TriggerRequestKey(uint16_t peer, uint32_t generation, const EntityRef& trigger,
                             TriggerEvent event, uint32_t enter_sequence);
RequestKey TelegramRequestKey(uint16_t peer, uint32_t generation, uint32_t request_sequence,
                              const TelegramKey& telegram);
RequestKey SkipRequestKey(uint16_t peer, uint32_t generation, const SceneKey& scene,
                          uint32_t skip_sequence);

// The elements a hero plays, as CurrentFigure::elements carries them (stage 1B item 11, the
// element-gate scaffold): bit e (1 to 8) set when the game's own element test answered true for
// element e on the client's hero (either half of a swapper), and kElementsKnown (bit 0) set when the
// client read them at all. 0: not read (a client before item 11, or no hero to read); the server
// then falls back to the figure at join. Nothing above bit 8 is used.
constexpr uint16_t kElementsKnown = 0x0001;
constexpr uint16_t kElementsUsed = 0x01FF;
// A value the wire takes: no bit above 8, and element bits only with kElementsKnown.
bool ValidElements(uint16_t elements);
// Element e (1 to 8) is in `elements`.
constexpr bool HasElement(uint16_t elements, int e) {
  return (elements & kElementsKnown) && e >= 1 && e <= 8 && ((elements >> e) & 1u) != 0;
}

// What a client stands on: the character and, for a swapper, both halves (0 when not a swapper),
// and the elements its hero plays now. Where a client reads the figure ids is still open (X7's;
// design section 6, the element gate); item 11's scaffold reads `elements`, which the client asks
// the game's own element test for, so it follows a swap of halves without a figure-id reader. On
// the wire `elements` is a trailing u16 after the six ids (stage 1B item 11): a pose that ends
// before it reads as 0 (not read); a value ValidElements refuses makes the message invalid.
struct CurrentFigure {
  uint16_t figure_id = 0;
  uint16_t figure_variant = 0;
  uint16_t top_id = 0;
  uint16_t top_variant = 0;
  uint16_t bottom_id = 0;
  uint16_t bottom_variant = 0;
  uint16_t elements = 0;
  bool operator==(const CurrentFigure&) const = default;
};

// Stage 4 (docs/online-4.md section 4.3, plan 2.1): the pose's teleport counter, a trailing u16
// after `elements` (a pose without it reads as 0). The owning client moves it at a teleport, a
// bounce pad or a fall reset, so S's rate check lets that pose through.

// Stage 4, the other player's moves (the game's online_remote_moves): the hero's own command as its ActorInput held
// it at the pose, so another game's body of that hero runs the same jumps, specials and blocks itself. A block
// after `teleports`: a version byte (kPlayerCommandVersion), the sender's peer epoch (u32: its `player` row's key, so a
// receiver never feeds an old player's command to the body of a new one behind the same peer id: S reuses ids), the
// held word (u32: the game's 27 logical buttons, bit
// n = button n, the three attack slots left out: they go as PlayerAction), one wrapping press counter (u8) per
// button in kPlayerCommandPressButtons (a press between two poses is never lost with a pose that is), the move
// magnitude and the move vector (f32, finite): version 2, 28 bytes (kPlayerCommandVersion, kPlayerCommandBytes).
// Version 1 was the first layout, the same without the peer epoch (24 bytes): its own version number, so neither
// reader takes the other's fields as its own; a version 1 block of exactly 24 bytes is read as no command (it
// cannot be bound to a player), the pose kept. A pose without a block has has_command false; a block of a version
// this reader does not know is skipped (has_command false, the pose kept). A block of a known version cut short or
// longer than its exact size, or one with a float not finite, makes the message invalid. A reader that does not
// know blocks at all stops after `teleports` and ignores the bytes past it (the rule above); the protocol version
// stays 3.
constexpr uint8_t kPlayerCommandVersion = 2;
constexpr size_t kPlayerCommandBytes = 28;    // the version 2 block, its version byte included
constexpr uint8_t kPlayerCommandVersion1 = 1;
constexpr size_t kPlayerCommandV1Bytes = 24;  // the version 1 block (no peer epoch), its version byte included
constexpr size_t kPlayerCommandPresses = 3;  // JUMP (logical button 4), POWER (7), BLOCK (11)
inline constexpr std::array<uint8_t, kPlayerCommandPresses> kPlayerCommandPressButtons = {4, 7, 11};
struct PlayerCommand {
  uint32_t peer_epoch = 0;
  uint32_t held = 0;
  std::array<uint8_t, kPlayerCommandPresses> presses{};
  float magnitude = 0;
  std::array<float, 3> move{};
  bool operator==(const PlayerCommand&) const = default;
};

// 2026-11-22 (the owner's spectating, the game's decision 37): the sender's rendered view, so another player can
// watch it. A block after the command block (or after `teleports` when the pose has none): the tag byte
// kPlayerViewTag, then the eye position (3 f32), three angles in radians (3 f32) and the field of view in radians
// (f32), all finite: kPlayerViewBytes in all. Only a block of exactly that size reads; a cut or longer one, or any
// byte after a command block that does not begin a view block, makes the message invalid. A pose without it has
// has_view false. The protocol version stays 3.
constexpr uint8_t kPlayerViewTag = 0x56;
constexpr size_t kPlayerViewBytes = 29;  // the tag included

// 2026-11-23 (the game's crystal entry shrinks its heroes; another player saw them full size): the sender's hero scale,
// sent only while it is not 1. A block after the view block (or after the command block, or after `teleports`): the tag
// byte kPlayerScaleTag and the scale (f32, finite, above 0 and at most kPlayerScaleMax): kPlayerScaleBytes in all.
// The trailing blocks read in one ordered walk: command, view, scale, each at most once and in that order, each exactly
// its size; an unknown leading byte as the first block is another version's (skipped with what follows), anywhere
// later it makes the message invalid. A pose without it has has_scale false. The protocol version stays 3.
constexpr uint8_t kPlayerScaleTag = 0x53;
constexpr size_t kPlayerScaleBytes = 5;  // the tag included
constexpr float kPlayerScaleMax = 16.0f;

// 2026-12-04 (a paused player's last pose sent again, so a watcher keeps the picture): the repeat mark. A block of one
// byte, kPlayerRepeatTag, after the scale block (or after any block before it, or after `teleports`): this pose is the
// sender's last pose sent again while its game is paused, not a new one. It comes last in the same ordered walk:
// command, view, scale, repeat, each at most once and in that order. A pose without it has repeat false. The protocol
// version stays 3: that relies on the Hello's build digest, not on the version. ServerSession::HandleHello
// (session.cpp) refuses a Hello whose build_digest differs from ServerSettings::build_digest (RefuseReason::kDigest,
// "the server runs another build of the game"); the game fills both with the SHA-256 of its own executable
// (SwapForceOnline src/online/session/build_digest.h ExeDigest), so only one build's decoder is ever in a session.
// (Welcome's backend_table_digest is the kind table's and does not cover this message.) An older decoder (before the
// mark) would read a pose whose mark is its first trailing block as another version's block, skip it and take the
// pose as a new one; a mark after a command, view or scale block makes the whole pose invalid there (dropped).
constexpr uint8_t kPlayerRepeatTag = 0x52;
constexpr size_t kPlayerRepeatBytes = 1;  // the tag alone

// 2026-12-10 (the owner's session of 00:45: ww2's raft did not steer and lagged; the other player's flight from a
// launch pad was not drawn): what the sender's hero rides. A block after the scale block and before the repeat mark
// (the ordered walk: command, view, scale, ride, repeat, each at most once and in that order): the tag byte
// kPlayerRideTag, the kind (u8, PlayerRideKind), the ride's world ref (17 bytes, a kWorld ref: the piece the hero stands
// on, or the launch pad whose path carries it) and the hero's place relative to the piece in the piece's own frame
// (3 f32, finite; zero for a launch path): kPlayerRideBytes in all. Another kind, a ref that is not kWorld, a cut block
// or a float not finite makes the message invalid. A pose without it has has_ride false. The protocol version stays 3
// (one build's decoder in a session: the Hello's build digest, as for the repeat mark).
constexpr uint8_t kPlayerRideTag = 0x50;
constexpr size_t kPlayerRideBytes = 31;  // the tag included
enum class PlayerRideKind : uint8_t {
  kPiece = 1,       // standing on a shared ride piece (a raft, a ride vehicle): `local` is its place on it
  kLaunchPath = 2,  // carried along a launch pad's path (the pad's LaunchPathComponent); `local` is zero
};
struct PlayerRide {
  PlayerRideKind kind = PlayerRideKind::kPiece;
  EntityRef piece;                // a kWorld ref
  std::array<float, 3> local{};  // kPiece: the hero's place in the piece's frame (its yaw undone)
  bool operator==(const PlayerRide&) const = default;
};

// 2026-12-10 (the owner's decision 72, fg1's caravan sled: "Show the other's reticle"): where the sender aims in its own
// turret game. Each window runs a one-player turret game for its own player; another window draws this player's
// reticle in its own game's second reticle slot. A block after the ride block and before the repeat mark (the ordered
// walk: command, view, scale, ride, turret aim, repeat, each at most once and in that order): the tag byte
// kPlayerTurretAimTag, the reticle's state (u8, PlayerTurretState: the game's ETurretState, idle or locked), the turret's
// world ref (17 bytes, a kWorld ref: the entity with the turret game) and two places in the turret's own frame (its yaw
// undone), 3 f32 each, finite: where the reticle aims and where its target reticle sits (a locked target's centre, or
// the aim again): kPlayerTurretAimBytes in all. Another state, a ref that is not kWorld, a cut block or a float not
// finite makes the message invalid. A pose without it has has_turret_aim false (the sender's reticle is not shown). The
// protocol version stays 3 (one build's decoder in a session: the Hello's build digest, as for the repeat mark).
constexpr uint8_t kPlayerTurretAimTag = 0x54;
constexpr size_t kPlayerTurretAimBytes = 43;  // the tag included
enum class PlayerTurretState : uint8_t {
  kIdle = 1,  // eTS_Idle: aiming, no target under the reticle
  kLock = 2,  // eTS_Lock: a target locked
};
struct PlayerTurretAim {
  PlayerTurretState state = PlayerTurretState::kIdle;
  EntityRef turret;               // a kWorld ref
  std::array<float, 3> aim{};     // the aim point in the turret's frame
  std::array<float, 3> target{};  // the target reticle's point in the turret's frame
  bool operator==(const PlayerTurretAim&) const = default;
};

// 2026-12-10 (fg1's caravan sled, the owner's KNOWN BROKEN of build 98d1d64d8cc1: "the other player's turret barrel and
// shots are not drawn"): the shots the sender's own turret game fired. A block right after the turret aim block (and
// only with it: the turret is the aim block's) and before the microgame block and the repeat mark (the ordered walk:
// command, view, scale, ride, turret aim, turret fire, microgame, repeat, each at most once and in that order): the tag
// byte kPlayerTurretFireTag, the count of shots its game fired at that turret (u8, counted on, 255 then 0: a receiver
// takes the difference from the count it saw last, so a lost pose loses no shot and a pose sent again adds none) and
// the place the newest shot aimed at in the turret's own frame (3 f32, finite): kPlayerTurretFireBytes in all. A cut
// block, a float not finite, or the block without the turret aim block before it makes the message invalid. A pose
// without it has has_turret_fire false. The protocol version stays 3 (one build's decoder in a session: the Hello's
// build digest, as for the repeat mark).
constexpr uint8_t kPlayerTurretFireTag = 0x46;
constexpr size_t kPlayerTurretFireBytes = 14;  // the tag included
struct PlayerTurretFire {
  uint8_t shots = 0;                 // shots fired at the aim block's turret, counted on (wraps at 256)
  std::array<float, 3> aimed{};      // the newest shot's aimed place in the turret's frame
  bool operator==(const PlayerTurretFire&) const = default;
};

// 2026-12-10 (the owner's KNOWN BROKEN of build 98d1d64d8cc1: a giant chest showed no jiggle or rise on the other
// window while its opener mashed, and did not turn; gift boxes vanished there with no open effect): the button-mash
// microgame (Scripts.MicrogameComponent) the sender's player plays on an entity. A block after the turret fire block
// (or any block before it) and before the repeat mark: the tag byte kPlayerMicrogameTag, the microgame's state (u8, the
// game's MicrogameComponent.State: Intro 0, Active 1, Failed 2, FailedWaiting 3, Success 4, SuccessWaiting 5, Resetting
// 6), its progress in that state (u16, 0 to 65535 for the game's StateProgress 0 to 1), the entity's world ref (17
// bytes, a kWorld ref) and the entity's three angles (3 f32, finite; radians, as the entity holds them):
// kPlayerMicrogameBytes in all. Another state, a ref that is not kWorld, a cut block or a float not finite makes the
// message invalid. A pose without it has has_microgame false (the sender plays none). The protocol version stays 3.
constexpr uint8_t kPlayerMicrogameTag = 0x4D;
constexpr size_t kPlayerMicrogameBytes = 33;  // the tag included
constexpr uint8_t kPlayerMicrogameStateLast = 6;  // Resetting
struct PlayerMicrogame {
  uint8_t state = 0;              // MicrogameComponent.State, 0 to kPlayerMicrogameStateLast
  uint16_t progress = 0;          // StateProgress * 65535
  EntityRef entity;               // a kWorld ref
  std::array<float, 3> angles{};  // the entity's angles (+52, +56, +60)
  bool operator==(const PlayerMicrogame&) const = default;
};
struct PlayerView {
  std::array<float, 3> position{};
  std::array<float, 3> angles{};
  float fov = 0;
  bool operator==(const PlayerView&) const = default;
};

// Client to server, fast lane, about 20 Hz (tests/thresholds.toml players_hz): the hero's pose.
// `pose_sequence` counts the peer's poses from 1 (0 is never sent: only a scene skip's request
// carries pose sequence 0, for "needs no pose"). The server drops a pose not newer than the last one it has from that peer in
// that generation. Position is the hero's +40 vector; rotation is a quaternion (x, y, z, w) whose
// source X3 settles at item 6. Every float must be finite.
struct PlayerPose {
  uint32_t pose_sequence = 0;
  uint32_t generation = 0;
  std::array<float, 3> position{};
  std::array<float, 4> rotation{0, 0, 0, 1};
  CurrentFigure figure;
  uint16_t teleports = 0;  // stage 4: the teleport counter (above)
  bool has_command = false;  // the moves' command block (above); false: none on the wire
  PlayerCommand command;     // read only when has_command
  bool has_view = false;     // the view block (above); false: none on the wire
  PlayerView view;           // read only when has_view
  bool has_scale = false;    // the scale block (above); false: none on the wire (the hero's scale is 1)
  float scale = 1.0f;        // read only when has_scale
  bool has_ride = false;     // the ride block (above); false: none on the wire (the hero rides nothing shared)
  PlayerRide ride;           // read only when has_ride
  bool has_turret_aim = false;  // the turret aim block (above); false: none on the wire (no turret game shown)
  PlayerTurretAim turret_aim;   // read only when has_turret_aim
  bool has_turret_fire = false;  // the turret fire block (above); false: none on the wire (needs has_turret_aim)
  PlayerTurretFire turret_fire;  // read only when has_turret_fire
  bool has_microgame = false;    // the microgame block (above); false: none on the wire (no microgame played)
  PlayerMicrogame microgame;     // read only when has_microgame
  bool repeat = false;      // the repeat mark (above); false: none on the wire (a new pose)
  bool operator==(const PlayerPose&) const = default;
};

// Client to server, gameplay lane: an attack press (the owner's decision 1, attack replay).
// `press_sequence` is the `press <peer>:<seq>` of the press-to-reaction lines.
struct PlayerAction {
  uint32_t press_sequence = 0;
  uint32_t generation = 0;
  uint32_t attack_id = 0;
  uint32_t pose_sequence = 0;  // the pose it was pressed at
  bool operator==(const PlayerAction&) const = default;
};

// The client's own verdict on a trigger event (docs/online-1B-amendment-l.md 3.3): the trigger's
// checks it ran read-only with its own hero, in the game's order per kind (enter: the +784
// cooldown, the accept, the act check; exit: the accept, the act check; touch: flag 23, the
// accept), only when the event's r6 has 0x20. kPassed: all passed; one of the four: the check that
// refused (the key is made anyway because the volume's r7 has a list or delegate set for the
// event); kNotRun: r6 has no 0x20, so no check runs natively. S answers each check under its
// replay token as the client did. On the wire a trailing byte (stage 1B item 9): a request that
// ends before it reads as kPassed; a value above kNotRun makes the message invalid.
enum class TriggerChecks : uint8_t {
  kPassed = 0,
  kCooldown = 1,
  kAccept = 2,
  kAct = 3,
  kTouchFlag = 4,
  kNotRun = 5,
};
// "passed", "cooldown", "accept", "act", "touch flag", "not run".
const char* TriggerChecksName(TriggerChecks checks);

// Client to server, gameplay lane (reliable, ordered): one request per chain. `subject` is the
// entity that acts (the entering entity or the activator; kSelf for the client's own hero).
// `event_bits` is the whole r6 of the trigger event (the event kind is the key's), 0 otherwise.
// `checks` is the client's verdict for a trigger request (kPassed for the other kinds).
struct WorldRequest {
  RequestKey key;
  EntityRef subject;
  uint32_t event_bits = 0;
  uint32_t pose_sequence = 0;  // the pose the request was made at; 0 (needs none): a skip only,
                               // a trigger or telegram request with 0 is refused `unsupported`
  TriggerChecks checks = TriggerChecks::kPassed;
  // A telegram request whose messenger is not bound on the client (its ref is the client's own number: S's copy may
  // sleep, so S never had it live): the messenger's authored place, the level's own identity of a placed entity
  // (zone hash, walk << 16 | list index, as the backend's placed key). Both 0: none (S resolves the ref alone). A
  // trailing pair, written only when set, so a request without it reads as none.
  uint32_t messenger_zone = 0;
  uint32_t messenger_place = 0;
  bool operator==(const WorldRequest&) const = default;
};

enum class DecisionOutcome : uint8_t {
  kApplied = 1,
  kPending = 2,
  kRefused = 3,
};

// Why a request was refused (design section 5, the request lifecycle lines). Retryable for an
// enter or a touch: too_far, rate, not released, not in play; for an exit: exit before enter.
// Every other reason, and every refusal of a telegram or a skip, is terminal (requests.h
// IsRetryable). An unknown value reads as kOther, which is terminal. kAlreadyFired and
// kNotActivated are amendment l's (docs/online-1B-amendment-l.md 3.4, 3.5, 3.9; stage 1B item 9):
// a single-fire trigger another enter sequence (or a native contact) consumed in the generation,
// and a replay that ran neither the trigger's dispatch nor an r7 call. A version 2 game from before
// item 9 reads them as kOther, also terminal.
enum class RefusalReason : uint8_t {
  kNone = 0,
  kTooFar = 1,
  kRate = 2,
  kNotReleased = 3,
  kNotInPlay = 4,
  kExitBeforeEnter = 5,
  kStale = 6,
  kAlreadySent = 7,
  kUnresolved = 8,
  kUnsupported = 9,
  kEnterRefused = 10,
  kSceneEnded = 11,
  kGenerationEnded = 12,
  kSessionEnded = 13,
  kOther = 14,
  kAlreadyFired = 15,
  kNotActivated = 16,
};
// The reason as the `Online:` lines write it ("too_far", "not released", ...).
const char* RefusalReasonName(RefusalReason reason);

// Server to the requester, gameplay lane: what became of a request key. `final` (only S sets it):
// the key's one final decision (applied, a terminal refusal, or S's own final). `server_final`: S
// closed the key itself, not a check (a retried key's last reason when its exit came, a generation
// change, End session): the requester logs `final <key> refused (<reason>)` only for these.
// `cached`: a repeat of the key's last decision, answered from its state; never a second decision.
// applied: final, no reason; pending: not final, no reason; refused: a reason.
struct WorldDecision {
  RequestKey key;
  DecisionOutcome outcome = DecisionOutcome::kPending;
  RefusalReason reason = RefusalReason::kNone;
  bool cached = false;
  bool final = false;
  bool server_final = false;
  uint32_t applied_sequence = 0;  // S's apply counter for an applied key, else 0
  bool operator==(const WorldDecision&) const = default;
};

// The target classes of a step (design: the echo boundary), read by S from the deliveries
// sub_82A34728 makes while it applies the step: 0x2 the activator and 0x8 both hero slots (the
// telegram's +28 bits of the same value), 0x80 any other target. A mixed step has several.
constexpr uint8_t kTargetActivator = 0x02;
constexpr uint8_t kTargetHeroes = 0x08;
constexpr uint8_t kTargetOther = 0x80;
constexpr uint8_t kTargetMask = kTargetActivator | kTargetHeroes | kTargetOther;

enum class StepKind : uint8_t {
  kTriggerEnter = 1,  // the originating trigger enter, with its bits
  kTelegram = 2,      // a telegram, by its telegram key
};

struct AppliedStepEntry {
  StepKind kind = StepKind::kTelegram;
  uint8_t targets = 0;
  EntityRef trigger;       // kTriggerEnter
  uint32_t event_bits = 0; // kTriggerEnter
  TelegramKey telegram;    // kTelegram
  bool operator==(const AppliedStepEntry&) const = default;
};

// Server to every client, gameplay lane: the steps S applied for one request, in order (the
// originating step, then the follow-on steps of the same apply). The requester is the key's peer.
// `late_step` (stage 1B amendment w): not the request's own apply but one telegram S's messengers
// sent for it on a later frame (a late step), sent to every client but the requester (which plays
// its own late steps locally); `applied_sequence` is then the apply's it follows. On the wire a
// trailing flags byte (bit 0x01): a message that ends before it reads as false; other bits are a
// later version's and are ignored.
struct AppliedStep {
  RequestKey key;
  uint32_t applied_sequence = 0;
  std::vector<AppliedStepEntry> steps;  // at most kMaxAppliedSteps
  bool late_step = false;
  bool operator==(const AppliedStep&) const = default;
};

// Server to the clients the echo boundary names, gameplay lane: a level end S applied, deduplicated
// per (class, recipient, generation).
struct LevelEnd {
  uint32_t generation = 0;
  uint32_t class_hash = 0;  // NameHash of the level-end message class
  EntityRef recipient;
  bool operator==(const LevelEnd&) const = default;
};

enum class ReactionOutcome : uint8_t {
  kLanded = 1,
  kRefused = 2,
  kMissed = 3,
};

// Server to the requester, gameplay lane: what an attack press did (press to reaction, interim).
struct Reaction {
  uint32_t press_sequence = 0;
  uint32_t generation = 0;
  EntityRef victim;
  ReactionOutcome outcome = ReactionOutcome::kMissed;
  bool operator==(const Reaction&) const = default;
};

// Server to every client, gameplay lane: End session's drain starts. The client stops making
// requests and answers SessionClosed after its last request.
struct SessionClosing {
  bool operator==(const SessionClosing&) const = default;
};

// Client to server, gameplay lane: the watermark of what the client sent; nothing follows it.
struct SessionClosed {
  bool operator==(const SessionClosed&) const = default;
};

// The scene barrier (stage 1B item 12; docs/online-1B.md section 1 point 6, section 2 Scenes, and
// amendments f and g): the level barrier's pattern for one scene occurrence, without SceneRecord
// (stage 6). S opens the occurrence when its own scene starts (kOpen to every client), acknowledges
// it as ready itself at once and releases it (kRelease to every client); it never waits for the
// clients and never holds its scene (the pause stack, the only native hold, freezes the scene
// itself). Each client that plays a matching occurrence of its own (the same kind, name hash and
// recipient in that generation) answers kAck. S's scene end goes to every client as kEnd.
// Directions: kOpen, kRelease and kEnd server to client; kAck client to server. Gameplay lane.
// The shared skip and hold (the game repository's online/6-scene-skip-shared; its docs/online-6.md):
// kSkip, kHold and kUnhold server to client, each naming one play of an occurrence by its generation,
// kind, name hash and recipient, the scene sequence carrying the play (the game's scene_share_rules.h:
// the play in its low 16 bits, a conversation skip's turn in its high 16). kSkip: every client that plays
// that play skips its own copy through the game's own skip (one decision of S's per play). kHold: a
// client still plays it, so every client holds its player (repeated while held); kUnhold: no client plays
// it any more (or a peer left, a silent copy left, the level changed), the hold is released. kShare
// server to client: the session's switches for the shared skip and the hold (the scene sequence's bit 0
// and bit 1; no recipient), sent at each join so every client follows S's one value. kStart server to
// client: S's world sent a cutscene's Play telegram natively (not a request's step), named by its
// telegram key (recipient: the messenger's world ref; name_hash: the list owner's hash; the scene
// sequence: the list index << 16 | S's count of that telegram in the generation); every client sends
// the same telegram from its own copy unless its own game sent it (the game's scene_share_rules.h
// ScenePairing). Like kOpen and kRelease they carry no end reason and no skips.
enum class ScenePhase : uint8_t {
  kOpen = 1,
  kAck = 2,
  kRelease = 3,
  kEnd = 4,
  kSkip = 5,
  kHold = 6,
  kUnhold = 7,
  kShare = 8,
  kStart = 9,
};
enum class SceneKind : uint8_t {
  kCutscene = 1,      // a CCutsceneManager play
  kConversation = 2,  // a CConversationSystem conversation
};
// How S's occurrence ended (kEnd only; kNone in the other phases). An unknown value reads as kOther.
enum class SceneEndReason : uint8_t {
  kNone = 0,
  kNatural = 1,      // its timeline or its last line
  kStop = 2,         // a stop: the script's, stop all, the stage, a restart
  kLevelChange = 3,  // its generation ended while it was open
  kOther = 4,
};
const char* SceneEndReasonName(SceneEndReason reason);

struct SceneBarrier {
  ScenePhase phase = ScenePhase::kOpen;
  uint32_t generation = 0;
  SceneKey scene;
  SceneKind kind = SceneKind::kCutscene;
  SceneEndReason end = SceneEndReason::kNone;
  // kEnd: skips S applied to it (saturates at 255). kStart: what the start carries, the game's mark (its
  // scene_share_rules.h: 0 a scene Play, else a scripted step, a join baseline or a level look state);
  // the session never reads it. Every other phase: 0.
  uint8_t skips = 0;
  // kStart only, optional: S's occurrence of the talk the start belongs to (the game's own sequence
  // number for that talk, which the session never reads), so a window holds the start's shot until
  // that talk plays there and drops it when the talk is given up. On the wire a trailing block, the
  // tag kSceneOccurrenceTag and a u32; a message without it (the 33 bytes before) reads as none, and a
  // trailing block with another tag is a later version's and is skipped. Every other phase: none.
  std::optional<uint32_t> occurrence;
  bool operator==(const SceneBarrier&) const = default;
};
inline constexpr uint8_t kSceneOccurrenceTag = 1;

// Version 3 (stage 3 section 3.2; stage 2 section 3.7): one backend frame, either direction, on the
// lane the backend chose for it (state or gameplay; the fast lane carries none in stage 3). The
// bytes are the rest of the message: a run of the backend's own messages (type, length, fields),
// which the session never reads. Empty or longer than kMaxBackendFrameBytes: invalid.
struct BackendFrame {
  std::vector<uint8_t> bytes;
  bool operator==(const BackendFrame&) const = default;
};

// Stage 4 (docs/online-4.md section 4.4): server to the other clients, gameplay lane (reliable, in
// order): one attack press or release S took from `peer` (the attack replay's accept), for the
// puppets' presentation. A release carries its press's sequence and the slot with the release bit
// (attack_id), so a receiver never orders releases against presses by sequence.
struct PlayerActionShown {
  uint16_t peer = 0;
  uint32_t peer_epoch = 0;
  uint32_t generation = 0;
  uint32_t press_sequence = 0;
  uint32_t attack_id = 0;
  uint32_t pose_sequence = 0;
  bool operator==(const PlayerActionShown&) const = default;
};

// Stage 4 (docs/online-4.md section 4.3, D6): server to the other clients, fast lane: another
// player's pose as S accepted it (newest only, no distance filter). Moves final F5: `peer_epoch`, the peer's
// `player` row epoch S knows when it relays (0: none known), after the peer id, so a receiver binds EVERY relayed
// pose (with or without a command block) to the player it came from: S reuses peer ids, and a delayed pose must
// not move the next player's body. Wire: peer u16, peer epoch u32, then the pose. The layout changed in place:
// within one session every game runs the same build (S refuses another build's Hello: session.cpp, kDigest), so
// no reader of the old layout meets it.
struct PlayerPoseShown {
  uint16_t peer = 0;
  uint32_t peer_epoch = 0;
  PlayerPose pose;
  bool operator==(const PlayerPoseShown&) const = default;
};

// Stage 1C (the save spike, item 4; D5, D21): the owner's own HasTakenDamage, HasSwapped and
// PlayerDied (player keys 1, 2, 5 of CGameState for the owner's player index) and the map game keys
// 14 (SkylanderDamageTaken) and 15 (SkylandersDefeated), as the owner's game holds them. The owner
// to the server, gameplay lane (reliable, ordered: the lane its world requests use, so a snapshot
// sent before a request arrives before it). A full snapshot every time, never a delta: `revision`
// is 1 at each new generation and one more per send, so the server keeps the newest per
// generation. Sent only with online_save_handback on; a server refuses it from any peer but the
// owner (kNotOwner). Wire: generation u32, revision u32 (neither 0), flags u8 (0x01 damage, 0x02
// swapped; other bits are a later version's and ignored), died, damage taken and defeated as
// signed 32-bit values: 21 bytes. A message that ends early is invalid; bytes past it are ignored.
struct OwnerFlags {
  uint32_t generation = 0;
  uint32_t revision = 0;
  bool has_taken_damage = false;  // ePSK_Map_HasTakenDamage (player key 1)
  bool has_swapped = false;       // ePSK_Map_HasSwapped (player key 2)
  int32_t player_died = 0;        // ePSK_Map_PlayerDied (player key 5)
  int32_t damage_taken = 0;       // eGSK_Map_SkylanderDamageTaken (game key 14)
  int32_t defeated = 0;           // eGSK_Map_SkylandersDefeated (game key 15)
  bool operator==(const OwnerFlags&) const = default;
};

// Stage 5 (future/online-5.md section 3.4, D28): client to S, gameplay lane (reliable, ordered,
// never dropped by the inbound ring): the retained occurrence rows (`attack`, `telegraph`, a
// `projectile`'s terminal revision) whose owner on this client (the occurrence scheduler, the
// retired-shot ledger) has taken the full payload and committed to one outcome since the last
// message. Each key is the backend's RecordKey wire form (kind u16, EntityId 21 bytes, slot u16:
// the record key of the row), which the session library carries without reading; the game decodes
// it. One message per pump; keys of another generation are ignored by S. Empty, or more than
// kMaxOccurrenceKeys: invalid.
constexpr size_t kOccurrenceKeyBytes = 25;
constexpr size_t kMaxOccurrenceKeys = 40;
using OccurrenceKeyBytes = std::array<uint8_t, kOccurrenceKeyBytes>;
struct OccurrenceAccept {
  uint32_t generation = 0;
  std::vector<OccurrenceKeyBytes> keys;  // 1 to kMaxOccurrenceKeys
  bool operator==(const OccurrenceAccept&) const = default;
};

// Stage 5 (future/online-5.md section 3.6, D9): client to S, gameplay lane: an attack press or
// release announced outside attack replay (S never writes it into a puppet's input). S's press
// registry takes it on receipt, before the same pump hands later backend frames (a hit's
// `enemy.hit`) to the backend, so a hit sent after its press finds it. `release`: the slot's
// release of the press `press_sequence` (its hold ends at `press_tick`). `slot` is 0 to 3.
struct AttackPress {
  uint32_t press_sequence = 0;
  uint32_t generation = 0;
  uint8_t slot = 0;
  bool release = false;
  uint32_t pose_sequence = 0;
  uint64_t press_tick = 0;  // the shared tick of the press (or of the release)
  bool operator==(const AttackPress&) const = default;
};
constexpr uint8_t kMaxAttackSlot = 3;

// Stage 5 (future/online-5.md section 3.4, D10): S to one client, fast lane (unreliable: a lost
// frame is never resent, the next one replaces it), at 10 Hz: the poses of the enemies within that
// client's interest radius (only poses are interest-filtered; rows and shots are not). Each pose is
// 13 bytes: the `enemy` row's 16-bit pose handle, the position as centimetres from the frame's
// anchor (16 bits per axis, so +-327.67 m), the yaw (65536 per turn) and the velocity in 0.1 m/s (8
// bits per axis). The session library carries the quantized fields; the game quantizes them. One to
// kMaxEnemyPoses poses, handles non-zero and strictly ascending (one pose per enemy, one byte form);
// the anchor finite. `tick` is S's tick at the sample.
struct EnemyPose {
  uint16_t handle = 0;
  std::array<int16_t, 3> offset_cm{};
  uint16_t yaw = 0;
  std::array<int8_t, 3> velocity_dm{};  // 0.1 m/s
  bool operator==(const EnemyPose&) const = default;
};
constexpr size_t kEnemyPoseBytes = 13;
constexpr size_t kMaxEnemyPoses = 80;  // 4 + 25 + 80 * 13 = 1069 bytes: inside one datagram
struct EnemyPoses {
  uint64_t tick = 0;
  uint32_t generation = 0;
  std::array<float, 3> anchor{};
  std::vector<EnemyPose> poses;
  bool operator==(const EnemyPoses&) const = default;
};

// Stage 8 item 4 (design 3.4, the cookie): S's stateless answer to a Hello without a valid
// cookie, sent before S holds anything for the sender (a datagram outside any connection,
// netplay kFlagStateless). The joiner sends its Hello again with this cookie and the same nonce.
// Wire: cookie u64, never 0.
struct HelloCookie {
  uint64_t cookie = 0;
  bool operator==(const HelloCookie&) const = default;
};

// Stage 8 item 4 (let in): S's stateless answer to a cookie-valid Hello with the right secret that
// waits for the owner's let in (a pending entry, never a player slot). The joiner keeps sending
// its Hello until a Welcome or a Refuse comes. Wire: pending id u32.
struct JoinWait {
  uint32_t pending_id = 0;
  bool operator==(const JoinWait&) const = default;
};

// Swap Force Online, 2026-11-21 (the owner: "make players join the hosts save when they select it instantly and
// automatically"): server to a client, state lane (reliable, in order): one piece of the save the host picked, for a
// joining game to start from (the game decides what to do with it; the session never reads it). `kind` 0: a continue,
// the slot's bytes in pieces of at most kMaxSaveImageChunk (`total` the whole's length and `sha256` its hash, the same
// in every piece; `offset` this piece's place); 1: a new game, no bytes (`difficulty`, 0xFF: none). Wire: slot u8,
// kind u8, difficulty u8, total u32, offset u32, sha256 32 bytes, then the piece (the rest of the message).
constexpr size_t kMaxSaveImageChunk = 1024;
constexpr uint32_t kMaxSaveImageBytes = 256 * 1024;
struct SaveImage {
  uint8_t slot = 0;
  uint8_t kind = 0;
  uint8_t difficulty = 0xFF;
  uint32_t total = 0;
  uint32_t offset = 0;
  std::array<uint8_t, 32> sha256{};
  std::vector<uint8_t> bytes;
  bool operator==(const SaveImage&) const = default;
};
// A piece's fields agree with each other (both ends check it).
inline bool ValidSaveImage(const SaveImage& m) {
  if (m.kind > 1 || m.total > kMaxSaveImageBytes || m.bytes.size() > kMaxSaveImageChunk) return false;
  if (m.kind == 1) return m.total == 0 && m.offset == 0 && m.bytes.empty();
  return m.total != 0 && !m.bytes.empty() && uint64_t(m.offset) + m.bytes.size() <= m.total;
}

// The variant's order is the type numbering for the contiguous run (Hello = 1 ... AttackPress =
// 26); the block types after it (OwnerFlags = 50, EnemyPoses = 30, HelloCookie = 55, JoinWait =
// 56, SaveImage = 57) are mapped by TypeOf.
using Message = std::variant<Hello, Welcome, Refuse, Bye, Ping, Pong, LevelRequest, LevelLoad,
                             LevelLoaded, BarrierGo, PlayerList, PlayerPose, PlayerAction,
                             WorldRequest, WorldDecision, AppliedStep, LevelEnd, Reaction,
                             SessionClosing, SessionClosed, SceneBarrier, BackendFrame,
                             PlayerActionShown, PlayerPoseShown, OccurrenceAccept, AttackPress,
                             OwnerFlags, EnemyPoses, HelloCookie, JoinWait, SaveImage>;
MessageType TypeOf(const Message& message);

// Appends one message to `out`. false (nothing appended) if a string is over its limit or not
// UTF-8, or a list is too long.
bool EncodeMessage(const Message& message, std::vector<uint8_t>& out);
// The message alone; empty if it cannot be encoded.
std::vector<uint8_t> EncodeMessage(const Message& message);

// Every message in `bytes`, in order. nullopt if anything is cut short (a header, or a message
// whose length runs past the end), or a known message's fields are too short or invalid. Unknown
// types are skipped and counted in `skipped`.
std::optional<std::vector<Message>> DecodeMessages(std::span<const uint8_t> bytes,
                                                   size_t* skipped = nullptr);

// Well-formed UTF-8 without NUL bytes.
bool IsValidUtf8(std::string_view text);
// The longest prefix of `text` of at most `max_bytes` that does not cut a character in two.
std::string TruncateUtf8(std::string_view text, size_t max_bytes);

}  // namespace skylanders::online
