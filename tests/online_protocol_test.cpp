#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "netplay/datagram.h"
#include "online/protocol.h"
#include "test_util.h"

// REQUIRE_OR_RETURN for a function that returns nothing: a failure is counted, then it returns.
#define REQUIRE_OR_RETURN_VOID(cond)                                       \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                        \
      return;                                                              \
    }                                                                      \
  } while (0)

using namespace skylanders::online;

namespace {

bool RoundTrip(const Message& m) {
  const std::vector<uint8_t> bytes = EncodeMessage(m);
  if (bytes.size() < kMessageHeaderSize) return false;
  auto back = DecodeMessages(bytes);
  return back && back->size() == 1 && (*back)[0] == m;
}

Hello SampleHello() {
  Hello h;
  for (size_t i = 0; i < h.build_digest.size(); ++i) h.build_digest[i] = uint8_t(i * 7 + 1);
  h.figure_id = 0x1234;
  h.figure_variant = 0x3805;
  h.name = "Spyro \xE2\x98\x85";  // with a UTF-8 star
  for (size_t i = 0; i < h.owner_token.size(); ++i) h.owner_token[i] = uint8_t(0xF0 + i);
  return h;
}

EntityRef Trigger() { return WorldRef(3, 2394, NameHash("JumpHint_Trigger"), NameHash("CTriggerVolume")); }

TelegramKey Telegram() {
  TelegramKey t;
  t.messenger = WorldRef(3, 3846, NameHash("Birdee_A_Flyoff"), NameHash("CEntity"));
  t.list_owner_hash = NameHash("CMessengerComponent+24");
  t.index = 2;
  return t;
}

SceneKey Scene() {
  return SceneKey{1, WorldRef(3, 77, NameHash("Cutscene_01"), NameHash("CEntity")), NameHash("Tutorial_B_Intro")};
}

std::vector<WorldRequest> SampleRequests() {
  std::vector<WorldRequest> out;
  for (TriggerEvent ev : {TriggerEvent::kEnter, TriggerEvent::kExit, TriggerEvent::kTouch}) {
    WorldRequest r;
    r.key = TriggerRequestKey(2, 3, Trigger(), ev, 17);
    r.subject = SelfRef(3);
    r.event_bits = uint32_t(ev) | 0x20;
    r.pose_sequence = 41;
    out.push_back(r);
  }
  WorldRequest t;
  t.key = TelegramRequestKey(4, 3, 9, Telegram());
  t.subject = SelfRef(3);
  t.pose_sequence = 0xFFFFFFFF;
  out.push_back(t);
  WorldRequest k;
  k.key = SkipRequestKey(1, 3, Scene(), 2);
  out.push_back(k);
  return out;
}

void Version2RoundTrips() {
  PlayerPose pose;
  pose.pose_sequence = 1234;
  pose.generation = 3;
  pose.position = {1.5f, -20.25f, 1e6f};
  pose.rotation = {0.0f, 0.70710677f, 0.0f, 0.70710677f};
  pose.figure = CurrentFigure{0x0BB8, 0x1801, 0x0BB9, 0x1802, 0x0BBA, 0x1803};
  CHECK(RoundTrip(pose));
  CHECK(RoundTrip(PlayerPose{}));
  CHECK(RoundTrip(PlayerAction{7, 3, 0xA77AC, 41}));
  for (const WorldRequest& r : SampleRequests()) CHECK(RoundTrip(r));

  // Every legal outcome and flag combination of a decision.
  WorldDecision applied;
  applied.key = SampleRequests()[0].key;
  applied.outcome = DecisionOutcome::kApplied;
  applied.final = true;
  applied.applied_sequence = 99;
  CHECK(RoundTrip(applied));
  applied.cached = true;
  CHECK(RoundTrip(applied));
  WorldDecision pending;
  pending.key = SampleRequests()[3].key;
  CHECK(RoundTrip(pending));
  WorldDecision retry;
  retry.key = SampleRequests()[0].key;
  retry.outcome = DecisionOutcome::kRefused;
  retry.reason = RefusalReason::kTooFar;
  CHECK(RoundTrip(retry));
  WorldDecision server_final = retry;
  server_final.final = true;
  server_final.server_final = true;
  CHECK(RoundTrip(server_final));
  for (uint8_t r = 1; r <= uint8_t(RefusalReason::kOther); ++r) {
    WorldDecision d;
    d.key = SampleRequests()[4].key;
    d.outcome = DecisionOutcome::kRefused;
    d.reason = RefusalReason(r);
    d.final = true;
    CHECK(RoundTrip(d));
  }

  AppliedStep step;
  step.key = SampleRequests()[0].key;
  step.applied_sequence = 5;
  AppliedStepEntry enter;
  enter.kind = StepKind::kTriggerEnter;
  enter.targets = kTargetActivator;
  enter.trigger = Trigger();
  enter.event_bits = 0x21;
  step.steps.push_back(enter);
  AppliedStepEntry tele;
  tele.kind = StepKind::kTelegram;
  tele.targets = kTargetHeroes | kTargetOther;  // a mixed telegram
  tele.telegram = Telegram();
  step.steps.push_back(tele);
  CHECK(RoundTrip(step));
  CHECK(RoundTrip(AppliedStep{SampleRequests()[3].key, 1, {}}));
  CHECK(EncodeMessage(AppliedStep{}).empty());  // a default key has no event kind
  AppliedStep full = step;
  full.steps.assign(kMaxAppliedSteps, tele);
  CHECK(RoundTrip(full));
  // The longest AppliedStep (the longest key, a skip's, and 32 telegram steps) fits one datagram.
  AppliedStep longest = full;
  longest.key = SampleRequests()[4].key;
  CHECK(RoundTrip(longest));
  CHECK(EncodeMessage(longest).size() <= skylanders::netplay::kMaxPayload);

  CHECK(RoundTrip(LevelEnd{3, NameHash("CLevelEndMessage"), WorldRef(3, 5, 6, 7)}));
  CHECK(RoundTrip(Reaction{7, 3, WorldRef(3, 400, 1, 2), ReactionOutcome::kLanded}));
  CHECK(RoundTrip(Reaction{8, 3, EntityRef{}, ReactionOutcome::kMissed}));
  CHECK(RoundTrip(SessionClosing{}));
  CHECK(RoundTrip(SessionClosed{}));
  CHECK((TypeOf(Message{SessionClosed{}}) == MessageType::kSessionClosed));
  CHECK((TypeOf(Message{PlayerPose{}}) == MessageType::kPlayerPose));
  CHECK((TypeOf(Message{WorldDecision{}}) == MessageType::kWorldDecision));

  // The wire layout of the empty ones.
  CHECK((EncodeMessage(SessionClosing{}) == std::vector<uint8_t>{19, 0, 0, 0}));
  CHECK((EncodeMessage(SessionClosed{}) == std::vector<uint8_t>{20, 0, 0, 0}));
  // A trigger key: peer, generation, kind, ref (kind, generation, mid, name, class), event, sequence.
  {
    WorldRequest r;
    r.key = TriggerRequestKey(0x0102, 3, WorldRef(3, 0x0A0B0C0D, 0, 0), TriggerEvent::kExit, 0x11);
    const auto b = EncodeMessage(r);
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 2 + 4 + 1 + 17 + 1 + 4 + 17 + 4 + 4 + 1);
    CHECK(b[0] == 14 && b[4] == 0x02 && b[5] == 0x01 && b[10] == 1 && b[11] == 2);
    CHECK(b[16] == 0x0D && b[19] == 0x0A);       // the mid, little-endian
    CHECK(b[28] == 2 && b[29] == 0x11);          // the event kind, then the enter sequence
    CHECK(b.back() == 0);                        // item 9: the client's verdict, kPassed
  }

  // The key builders fill only their kind's fields.
  const RequestKey t = TelegramRequestKey(2, 3, 9, Telegram());
  CHECK(t.trigger == EntityRef{} && t.event == TriggerEvent::kNone && t.skip_sequence == 0);
  CHECK(TriggerRequestKey(2, 3, Trigger(), TriggerEvent::kEnter, 1) !=
        TriggerRequestKey(2, 3, Trigger(), TriggerEvent::kExit, 1));
  CHECK(NameHash("") == 2166136261u);
  CHECK(NameHash("a") == 0xE40C292Cu);  // FNV-1a test vector
  CHECK(std::string(RefusalReasonName(RefusalReason::kTooFar)) == "too_far");
  CHECK(std::string(RefusalReasonName(RefusalReason::kExitBeforeEnter)) == "exit before enter");
}

// A telegram request's messenger place (its authored identity when the client has it unbound): trailing, both words
// or none; a request without it reads as none, and one with half of it is neither encoded nor decoded.
void MessengerPlace() {
  WorldRequest r = SampleRequests()[3];  // the telegram request
  const size_t plain = EncodeMessage(r).size();
  r.messenger_zone = NameHash("ww1_viewfinder");
  r.messenger_place = (3u << 16) | 41;
  CHECK(RoundTrip(r));
  CHECK(EncodeMessage(r).size() == plain + 8);
  WorldRequest half = r;
  half.messenger_place = 0;
  CHECK(EncodeMessage(half).empty());
  // Its words cut off (a request from before it): reads as none.
  std::vector<uint8_t> b = EncodeMessage(r);
  REQUIRE_OR_RETURN_VOID(b.size() == plain + 8);
  b.resize(plain);
  b[2] = uint8_t(b.size() - kMessageHeaderSize);  // the length (under 256 here)
  b[3] = 0;
  auto back = DecodeMessages(b);
  REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
  const auto* got = std::get_if<WorldRequest>(&(*back)[0]);
  REQUIRE_OR_RETURN_VOID(got != nullptr);
  CHECK(got->messenger_zone == 0 && got->messenger_place == 0 && got->key == r.key);
  // A 4-byte tail after the verdict (a later field, not the place): ignored, the request as without it.
  b.insert(b.end(), {0x5A, 0x5A, 0x5A, 0x5A});
  b[2] = uint8_t(b.size() - kMessageHeaderSize);
  back = DecodeMessages(b);
  REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
  got = std::get_if<WorldRequest>(&(*back)[0]);
  REQUIRE_OR_RETURN_VOID(got != nullptr);
  CHECK(got->messenger_zone == 0 && got->messenger_place == 0 && got->key == r.key);
}

// Stage 1B item 9: the client's verdict on a trigger request (amendment l 3.3), and the two refusals
// amendment l adds.
void Version2Item9() {
  for (TriggerChecks c : {TriggerChecks::kPassed, TriggerChecks::kCooldown, TriggerChecks::kAccept,
                          TriggerChecks::kAct, TriggerChecks::kTouchFlag, TriggerChecks::kNotRun}) {
    WorldRequest r = SampleRequests()[0];
    r.checks = c;
    CHECK(RoundTrip(r));
  }
  CHECK(std::string(TriggerChecksName(TriggerChecks::kTouchFlag)) == "touch flag");
  CHECK(std::string(TriggerChecksName(TriggerChecks::kNotRun)) == "not run");
  // A request written before item 9 (no trailing byte) reads as kPassed.
  {
    WorldRequest r = SampleRequests()[1];
    r.checks = TriggerChecks::kPassed;
    std::vector<uint8_t> b = EncodeMessage(r);
    REQUIRE_OR_RETURN_VOID(b.size() > kMessageHeaderSize);
    b.pop_back();
    b[2] = uint8_t(b.size() - kMessageHeaderSize);  // the length (under 256 here)
    b[3] = 0;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<WorldRequest>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(*got == r);
  }
  // A verdict past kNotRun is neither encoded nor decoded.
  {
    WorldRequest r = SampleRequests()[0];
    r.checks = TriggerChecks(6);
    CHECK(EncodeMessage(r).empty());
    r.checks = TriggerChecks::kNotRun;
    std::vector<uint8_t> b = EncodeMessage(r);
    REQUIRE_OR_RETURN_VOID(!b.empty());
    b.back() = 6;
    CHECK(!DecodeMessages(b));
  }
  // A later field after the verdict is ignored, as for any message.
  {
    WorldRequest r = SampleRequests()[2];
    r.checks = TriggerChecks::kAct;
    std::vector<uint8_t> b = EncodeMessage(r);
    b.push_back(0x5A);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((*back)[0] == Message{r});
  }
  CHECK(std::string(RefusalReasonName(RefusalReason::kAlreadyFired)) == "already fired");
  CHECK(std::string(RefusalReasonName(RefusalReason::kNotActivated)) == "not activated");
  for (RefusalReason reason : {RefusalReason::kAlreadyFired, RefusalReason::kNotActivated}) {
    WorldDecision d;
    d.key = SampleRequests()[0].key;
    d.outcome = DecisionOutcome::kRefused;
    d.reason = reason;
    d.final = true;
    CHECK(RoundTrip(d));
  }
  // A reason past the ones this version knows still reads as "other".
  {
    WorldDecision d;
    d.key = SampleRequests()[0].key;
    d.outcome = DecisionOutcome::kRefused;
    d.reason = RefusalReason::kNotActivated;
    d.final = true;
    std::vector<uint8_t> b = EncodeMessage(d);
    REQUIRE_OR_RETURN_VOID(b.size() > 8);
    // outcome, reason, flags, then the applied sequence (u32) end the message.
    b[b.size() - 6] = 17;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<WorldDecision>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(got->reason == RefusalReason::kOther);
  }
}

// Stage 1B item 11: the elements a client's hero plays, a trailing field of the pose's figure.
void Version2Item11() {
  // Bit e (1 to 8) with kElementsKnown; 0 is "not read".
  CHECK(ValidElements(0));
  CHECK(ValidElements(kElementsKnown));
  CHECK(ValidElements(kElementsKnown | (1u << 1) | (1u << 8)));
  CHECK(!ValidElements(1u << 3));            // an element without kElementsKnown
  CHECK(!ValidElements(kElementsKnown | (1u << 9)));  // nothing above bit 8
  CHECK(HasElement(kElementsKnown | (1u << 4), 4));
  CHECK(!HasElement(kElementsKnown | (1u << 4), 5));
  CHECK(!HasElement(1u << 4, 4));
  CHECK(!HasElement(0x01FF, 0) && !HasElement(0x01FF, 9));
  PlayerPose pose;
  pose.pose_sequence = 9;
  pose.generation = 2;
  pose.position = {1, 2, 3};
  pose.figure = CurrentFigure{0x03E8, 0, 0x07D0, 0x0001, 0x03E8, 0x0001, uint16_t(kElementsKnown | (1u << 2) | (1u << 7))};
  CHECK(RoundTrip(pose));
  for (int e = 1; e <= 8; ++e) {
    PlayerPose p = pose;
    p.figure.elements = uint16_t(kElementsKnown | (1u << e));
    CHECK(RoundTrip(p));
  }
  // The wire: the six ids, then the elements, last (header, sequence, generation, 3 + 4 floats).
  {
    const auto b = EncodeMessage(pose);
    // Stage 4 appends the teleport counter (2 bytes) after the elements.
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 4 + 4 + 28 + 12 + 2 + 2);
    CHECK(b[b.size() - 4] == uint8_t(pose.figure.elements) && b[b.size() - 3] == uint8_t(pose.figure.elements >> 8));
  }
  // A pose written before item 11 (no trailing fields: neither elements nor stage 4's teleport
  // counter) reads as 0, not read.
  {
    std::vector<uint8_t> b = EncodeMessage(pose);
    REQUIRE_OR_RETURN_VOID(b.size() > kMessageHeaderSize + 4);
    b.resize(b.size() - 4);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    b[3] = 0;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    PlayerPose want = pose;
    want.figure.elements = 0;
    CHECK(*got == want);
  }
  // Half a trailing field is a cut message: half the teleport counter, or the elements' low byte
  // with no counter after it.
  for (size_t cut : {size_t(1), size_t(3)}) {
    std::vector<uint8_t> b = EncodeMessage(pose);
    REQUIRE_OR_RETURN_VOID(b.size() > kMessageHeaderSize + cut);
    b.resize(b.size() - cut);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(b));
  }
  // A value ValidElements refuses is neither encoded nor decoded.
  {
    PlayerPose p = pose;
    p.figure.elements = uint16_t(1u << 3);
    CHECK(EncodeMessage(p).empty());
    p.figure.elements = uint16_t(kElementsKnown | (1u << 9));
    CHECK(EncodeMessage(p).empty());
    std::vector<uint8_t> b = EncodeMessage(pose);
    REQUIRE_OR_RETURN_VOID(b.size() > kMessageHeaderSize + 4);
    // The elements (u16, little-endian) sit before stage 4's 2-byte teleport counter.
    const size_t lo = b.size() - 4, hi = b.size() - 3;
    REQUIRE_OR_RETURN_VOID(b[lo] == uint8_t(pose.figure.elements) && b[hi] == uint8_t(pose.figure.elements >> 8));
    b[hi] = 0x02;  // bit 9
    CHECK(!DecodeMessages(b));
    b[hi] = 0;
    b[lo] = 0x08;  // bit 3 without kElementsKnown
    CHECK(!DecodeMessages(b));
  }
  // A later field after the teleport counter is ignored, as for any message.
  {
    std::vector<uint8_t> b = EncodeMessage(pose);
    b.push_back(0x5A);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((*back)[0] == Message{pose});
  }
}

// Stage 1B amendment w: a request's late step, sent to the other clients, is an AppliedStep with a
// trailing flags byte.
void Version2LateStep() {
  AppliedStep st;
  st.key = SampleRequests()[0].key;
  st.applied_sequence = 12;
  AppliedStepEntry tele;
  tele.kind = StepKind::kTelegram;
  tele.targets = kTargetOther;
  tele.telegram = Telegram();
  st.steps.push_back(tele);
  st.late_step = true;
  CHECK(RoundTrip(st));
  AppliedStep own = st;
  own.late_step = false;
  CHECK(RoundTrip(own));
  // The wire: the flags byte comes last, 0x01 for a late step, 0 for the request's own apply.
  {
    const auto late = EncodeMessage(st);
    const auto plain = EncodeMessage(own);
    REQUIRE_OR_RETURN_VOID(!late.empty() && late.size() == plain.size());
    CHECK(late.back() == 0x01 && plain.back() == 0x00);
  }
  // A step written before amendment w (no trailing byte) reads as the request's own apply.
  {
    std::vector<uint8_t> b = EncodeMessage(st);
    REQUIRE_OR_RETURN_VOID(b.size() > kMessageHeaderSize);
    b.pop_back();
    b[2] = uint8_t(b.size() - kMessageHeaderSize);  // the length (under 256 here)
    b[3] = 0;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<AppliedStep>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(*got == own);
  }
  // Other flag bits are a later version's: ignored.
  {
    std::vector<uint8_t> b = EncodeMessage(own);
    REQUIRE_OR_RETURN_VOID(!b.empty());
    b.back() = 0xFE;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((*back)[0] == Message{own});
    b.back() = 0x81;
    back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((*back)[0] == Message{st});
  }
  // A later field after the flags is ignored, as for any message.
  {
    std::vector<uint8_t> b = EncodeMessage(st);
    b.push_back(0x5A);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((*back)[0] == Message{st});
  }
  // The longest late step (the longest key and 32 telegram steps) still fits one datagram.
  AppliedStep longest = st;
  longest.key = SampleRequests()[4].key;
  longest.steps.assign(kMaxAppliedSteps, tele);
  CHECK(RoundTrip(longest));
  CHECK(EncodeMessage(longest).size() <= skylanders::netplay::kMaxPayload);
}

void Version2Limits() {
  // Not encoded: a non-finite float, an unknown ref kind, a trigger key with no event kind, an
  // inconsistent decision, too many steps, an unknown step target, an unknown reaction outcome.
  PlayerPose nan_pose;
  nan_pose.position[1] = std::numeric_limits<float>::quiet_NaN();
  CHECK(EncodeMessage(nan_pose).empty());
  PlayerPose inf_pose;
  inf_pose.rotation[3] = std::numeric_limits<float>::infinity();
  CHECK(EncodeMessage(inf_pose).empty());
  WorldRequest bad_ref = SampleRequests()[0];
  bad_ref.subject.kind = RefKind(7);
  CHECK(EncodeMessage(bad_ref).empty());
  WorldRequest no_event = SampleRequests()[0];
  no_event.key.event = TriggerEvent::kNone;
  CHECK(EncodeMessage(no_event).empty());
  WorldRequest bad_kind = SampleRequests()[0];
  bad_kind.key.kind = RequestKind(9);
  CHECK(EncodeMessage(bad_kind).empty());
  WorldDecision d;
  d.key = SampleRequests()[0].key;
  d.outcome = DecisionOutcome::kApplied;  // applied but not final
  CHECK(EncodeMessage(d).empty());
  d.final = true;
  d.reason = RefusalReason::kRate;  // applied with a reason
  CHECK(EncodeMessage(d).empty());
  d.outcome = DecisionOutcome::kPending;  // pending and final
  d.reason = RefusalReason::kNone;
  CHECK(EncodeMessage(d).empty());
  d.outcome = DecisionOutcome::kRefused;  // refused without a reason
  CHECK(EncodeMessage(d).empty());
  d.reason = RefusalReason::kTooFar;
  d.final = false;
  d.server_final = true;  // S's final that is not final
  CHECK(EncodeMessage(d).empty());
  AppliedStep many;
  many.key = SampleRequests()[0].key;
  many.steps.resize(kMaxAppliedSteps + 1);
  CHECK(EncodeMessage(many).empty());
  AppliedStep odd_target;
  odd_target.key = SampleRequests()[0].key;
  odd_target.steps.resize(1);
  odd_target.steps[0].targets = 0x01;
  CHECK(EncodeMessage(odd_target).empty());
  CHECK(EncodeMessage(Reaction{1, 1, EntityRef{}, ReactionOutcome(0)}).empty());
  // A kSelf or kNone ref with a world field set (only a kWorld ref has them): two such refs would
  // be one design key but two table keys.
  WorldRequest self_mid = SampleRequests()[0];
  self_mid.subject.mid = 5;
  CHECK(EncodeMessage(self_mid).empty());
  WorldRequest none_hash = SampleRequests()[4];
  none_hash.key.scene.recipient = EntityRef{};
  none_hash.key.scene.recipient.class_hash = 1;
  CHECK(EncodeMessage(none_hash).empty());
  {
    auto b = EncodeMessage(SampleRequests()[0]);
    const size_t subject = kMessageHeaderSize + 2 + 4 + 1 + 17 + 1 + 4;  // the subject ref
    REQUIRE_OR_RETURN_VOID(b.size() > subject + 17);
    CHECK(b[subject] == uint8_t(RefKind::kSelf));
    CHECK(DecodeMessages(b).has_value());
    b[subject + 1 + 4] = 1;  // its mid
    CHECK(!DecodeMessages(b).has_value());
    b[subject + 1 + 4] = 0;
    b[subject + 1 + 4 + 4] = 1;  // its name hash
    CHECK(!DecodeMessages(b).has_value());
  }

  // Decoded with the same checks: patch valid bytes into invalid ones.
  {
    auto b = EncodeMessage(SampleRequests()[0]);
    const size_t ref_kind = kMessageHeaderSize + 2 + 4 + 1;  // the trigger ref's kind byte
    CHECK(b[ref_kind] == uint8_t(RefKind::kWorld));
    b[ref_kind] = 3;
    CHECK(!DecodeMessages(b).has_value());
    b[ref_kind] = uint8_t(RefKind::kWorld);
    const size_t event = ref_kind + 17;
    b[event] = 3;  // not one bit of enter, exit or touch
    CHECK(!DecodeMessages(b).has_value());
    b[event] = 1;
    b[kMessageHeaderSize + 6] = 4;  // request kind 4
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    WorldDecision ok;
    ok.key = SampleRequests()[3].key;  // a telegram key: 2 + 4 + 1 + 4 + 23 bytes
    auto b = EncodeMessage(ok);
    const size_t outcome = kMessageHeaderSize + 2 + 4 + 1 + 4 + 23;
    CHECK(b[outcome] == uint8_t(DecisionOutcome::kPending));
    b[outcome] = 0;
    CHECK(!DecodeMessages(b).has_value());
    b[outcome] = uint8_t(DecisionOutcome::kApplied);  // applied without the final flag
    CHECK(!DecodeMessages(b).has_value());
    b[outcome] = uint8_t(DecisionOutcome::kRefused);
    b[outcome + 1] = 200;  // an unknown reason reads as other
    auto r = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(r && r->size() == 1);
    CHECK(std::get<WorldDecision>((*r)[0]).reason == RefusalReason::kOther);
    b[outcome + 2] = 0x80 | 0x02;  // an unknown flag bit is a later version's: ignored
    r = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(r && r->size() == 1);
    CHECK(std::get<WorldDecision>((*r)[0]).final);
  }
  {
    PlayerPose p;
    p.pose_sequence = 1;
    auto b = EncodeMessage(p);
    const size_t x = kMessageHeaderSize + 8;
    b[x] = 0x00; b[x + 1] = 0x00; b[x + 2] = 0x80; b[x + 3] = 0x7F;  // +infinity
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    AppliedStep st;
    st.key = SampleRequests()[3].key;
    st.steps.resize(1);
    st.steps[0].targets = kTargetOther;
    st.steps[0].telegram = Telegram();
    auto b = EncodeMessage(st);
    const size_t count = kMessageHeaderSize + 2 + 4 + 1 + 4 + 23 + 4;
    CHECK(b[count] == 1);
    b[count] = uint8_t(kMaxAppliedSteps + 1);
    CHECK(!DecodeMessages(b).has_value());
    b[count] = 1;
    b[count + 1] = 3;  // step kind 3
    CHECK(!DecodeMessages(b).has_value());
    b[count + 1] = uint8_t(StepKind::kTelegram);
    b[count + 2] = 0x04;  // a target bit that is none of 0x2, 0x8, 0x80
    CHECK(!DecodeMessages(b).has_value());
  }

  // Every version 2 message is rejected at every cut short of the whole, and a buffer of all of
  // them comes back whole and in order.
  {
    std::vector<uint8_t> b;
    std::vector<Message> all;
    PlayerPose pose;
    pose.pose_sequence = 3;
    pose.position = {1, 2, 3};
    all.push_back(pose);
    all.push_back(PlayerAction{1, 2, 3, 4});
    for (const WorldRequest& r : SampleRequests()) all.push_back(r);
    WorldDecision dec;
    dec.key = SampleRequests()[4].key;
    dec.outcome = DecisionOutcome::kRefused;
    dec.reason = RefusalReason::kSceneEnded;
    dec.final = true;
    all.push_back(dec);
    AppliedStep st;
    st.key = SampleRequests()[1].key;
    st.steps.resize(2);
    st.steps[0].kind = StepKind::kTriggerEnter;
    st.steps[0].trigger = Trigger();
    st.steps[1].telegram = Telegram();
    all.push_back(st);
    all.push_back(LevelEnd{1, 2, WorldRef(1, 2, 3, 4)});
    all.push_back(Reaction{1, 2, SelfRef(2), ReactionOutcome::kRefused});
    all.push_back(SessionClosing{});
    all.push_back(SessionClosed{});
    all.push_back(SceneBarrier{ScenePhase::kOpen, 2, Scene(), SceneKind::kConversation});
    all.push_back(SceneBarrier{ScenePhase::kEnd, 2, Scene(), SceneKind::kCutscene, SceneEndReason::kNatural, 3});
    std::vector<size_t> ends;
    for (const Message& m : all) {
      CHECK(EncodeMessage(m, b));
      ends.push_back(b.size());
    }
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == all.size());
    for (size_t i = 0; i < all.size(); ++i) CHECK(((*back)[i] == all[i]));
    for (size_t n = 1; n < b.size(); ++n) {
      const bool at_end = std::find(ends.begin(), ends.end(), n) != ends.end();
      CHECK(DecodeMessages(std::span<const uint8_t>(b.data(), n)).has_value() == at_end);
    }
  }
}

// The scene barrier (item 12) and the skip key's check field (amendment g).
// Stage 1C item 4: OwnerFlags, type 50 (outside the contiguous run), 21 bytes of fields.
void OwnerFlagsMessage() {
  OwnerFlags f;
  f.generation = 3;
  f.revision = 7;
  f.has_taken_damage = true;
  f.has_swapped = false;
  f.player_died = 2;
  f.damage_taken = -5;  // signed values survive
  f.defeated = 0x7FFFFFFF;
  CHECK(RoundTrip(f));
  f.has_swapped = true;
  f.has_taken_damage = false;
  CHECK(RoundTrip(f));
  CHECK((TypeOf(Message{f}) == MessageType::kOwnerFlags));
  CHECK((TypeOf(Message{SceneBarrier{}}) == MessageType::kSceneBarrier));  // the run is unchanged

  // The wire: type 50, length 21, generation, revision, flags, then the three values.
  {
    OwnerFlags w;
    w.generation = 0x01020304;
    w.revision = 1;
    w.has_taken_damage = true;
    w.has_swapped = true;
    w.player_died = 1;
    w.damage_taken = 0;
    w.defeated = -1;
    const std::vector<uint8_t> b = EncodeMessage(w);
    const std::vector<uint8_t> want = {50, 0, 21, 0, 4, 3, 2, 1, 1, 0, 0, 0, 0x03, 1, 0, 0, 0,
                                       0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(b == want);
  }

  // Not encoded: generation or revision 0.
  {
    OwnerFlags z = f;
    z.generation = 0;
    CHECK(EncodeMessage(z).empty());
    z = f;
    z.revision = 0;
    CHECK(EncodeMessage(z).empty());
  }

  std::vector<uint8_t> b = EncodeMessage(f);
  REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 21);

  // A later version's trailing field and unknown flag bits are ignored.
  {
    std::vector<uint8_t> longer = b;
    longer.push_back(0xEE);
    longer.push_back(0xEE);
    longer[2] = 23;  // the length covers the extra bytes
    auto back = DecodeMessages(longer);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((std::get<OwnerFlags>((*back)[0]) == f));
    std::vector<uint8_t> bits = b;
    bits[kMessageHeaderSize + 8] |= 0xF0;
    back = DecodeMessages(bits);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    CHECK((std::get<OwnerFlags>((*back)[0]) == f));
  }

  // Invalid: cut short, generation 0, revision 0 on the wire.
  {
    std::vector<uint8_t> cut = b;
    cut.pop_back();
    cut[2] = 20;
    CHECK(!DecodeMessages(cut).has_value());
    std::vector<uint8_t> zero = b;
    for (size_t i = 0; i < 4; ++i) zero[kMessageHeaderSize + i] = 0;
    CHECK(!DecodeMessages(zero).has_value());
    zero = b;
    for (size_t i = 4; i < 8; ++i) zero[kMessageHeaderSize + i] = 0;
    CHECK(!DecodeMessages(zero).has_value());
  }

  // In one datagram with a world request, the order is kept; types 51-54 (the rest of the block)
  // are still unknown and skipped by their length.
  {
    std::vector<uint8_t> both;
    REQUIRE_OR_RETURN_VOID(EncodeMessage(f, both));
    const std::vector<uint8_t> unknown51 = {51, 0, 2, 0, 0xAA, 0xBB};
    both.insert(both.end(), unknown51.begin(), unknown51.end());
    REQUIRE_OR_RETURN_VOID(EncodeMessage(LevelLoaded{9}, both));
    size_t skipped = 0;
    auto back = DecodeMessages(both, &skipped);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 2);
    CHECK(skipped == 1);
    CHECK(std::holds_alternative<OwnerFlags>((*back)[0]));
    CHECK(std::holds_alternative<LevelLoaded>((*back)[1]));
  }
}

void Version2Scenes() {
  // Every phase and kind survives a round trip; a level-load scene has no recipient (kNone).
  const SceneKey loaded{1, EntityRef{RefKind::kNone, 2}, NameHash("Tutorial_B_Intro")};
  for (ScenePhase p : {ScenePhase::kOpen, ScenePhase::kAck, ScenePhase::kRelease, ScenePhase::kSkip,
                       ScenePhase::kHold, ScenePhase::kUnhold, ScenePhase::kShare, ScenePhase::kStart}) {
    CHECK(RoundTrip(SceneBarrier{p, 2, loaded, SceneKind::kCutscene}));
    CHECK(RoundTrip(SceneBarrier{p, 2, Scene(), SceneKind::kConversation}));
  }
  // kStart's mark rides in the skips byte (the game's scene_share_rules.h); no other phase but kEnd has one.
  for (uint8_t mark : {uint8_t(1), uint8_t(2), uint8_t(3), uint8_t(255)}) {
    SceneBarrier m{ScenePhase::kStart, 2, Scene(), SceneKind::kCutscene};
    m.skips = mark;
    CHECK(RoundTrip(m));
    CHECK(EncodeMessage(m).back() == mark);
  }
  {
    SceneBarrier m{ScenePhase::kHold, 2, loaded, SceneKind::kCutscene};
    m.skips = 1;
    CHECK(EncodeMessage(m).empty());
  }
  // kStart's occurrence (the talk the start belongs to): a trailing block, the tag and a u32.
  {
    SceneBarrier m{ScenePhase::kStart, 2, Scene(), SceneKind::kConversation};
    m.skips = 3;
    const std::vector<uint8_t> plain = EncodeMessage(m);
    for (uint32_t occ : {0u, 7u, 0xFFFFFFFFu}) {
      m.occurrence = occ;
      CHECK(RoundTrip(m));
      const std::vector<uint8_t> tagged = EncodeMessage(m);
      CHECK(tagged.size() == plain.size() + 5);
      CHECK(tagged[plain.size()] == kSceneOccurrenceTag);
    }
    // The version before: the 33 bytes without the block read as no occurrence.
    auto old = DecodeMessages(plain);
    CHECK(old && old->size() == 1);
    if (old && old->size() == 1) {
      const auto* back = std::get_if<SceneBarrier>(&(*old)[0]);
      CHECK(back && !back->occurrence && back->skips == 3 && back->phase == ScenePhase::kStart);
    }
    // Only kStart carries it: any other phase with one does not encode.
    for (ScenePhase p : {ScenePhase::kOpen, ScenePhase::kAck, ScenePhase::kRelease, ScenePhase::kShare}) {
      SceneBarrier o{p, 2, Scene(), SceneKind::kConversation};
      o.occurrence = 5;
      CHECK(EncodeMessage(o).empty());
    }
    {
      SceneBarrier e{ScenePhase::kEnd, 2, Scene(), SceneKind::kConversation};
      e.end = SceneEndReason::kNatural;
      e.occurrence = 5;
      CHECK(EncodeMessage(e).empty());
    }
  }
  // The shared skip's and the hold's phases: their numbers on the wire, and no end reason or skips.
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kSkip, 2, loaded, SceneKind::kCutscene})[4] == 5);
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kHold, 2, loaded, SceneKind::kCutscene})[4] == 6);
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kUnhold, 2, loaded, SceneKind::kCutscene})[4] == 7);
  // kShare: the session's switches in the scene sequence, no recipient.
  {
    const SceneKey share{3, EntityRef{RefKind::kNone, 0}, 0};
    const auto b = EncodeMessage(SceneBarrier{ScenePhase::kShare, 0, share, SceneKind::kCutscene});
    REQUIRE_OR_RETURN_VOID(!b.empty());
    CHECK(b[4] == 8 && b[9] == 3);
    CHECK(RoundTrip(SceneBarrier{ScenePhase::kShare, 0, share, SceneKind::kCutscene}));
    CHECK(EncodeMessage(SceneBarrier{ScenePhase::kShare, 0, share, SceneKind::kCutscene, SceneEndReason::kNone, 1}).empty());
  }
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kSkip, 2, loaded, SceneKind::kCutscene, SceneEndReason::kStop}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kHold, 2, loaded, SceneKind::kCutscene, SceneEndReason::kNone, 1}).empty());
  for (SceneEndReason e : {SceneEndReason::kNatural, SceneEndReason::kStop, SceneEndReason::kLevelChange,
                           SceneEndReason::kOther}) {
    CHECK(RoundTrip(SceneBarrier{ScenePhase::kEnd, 2, loaded, SceneKind::kCutscene, e, 0}));
  }
  CHECK(RoundTrip(SceneBarrier{ScenePhase::kEnd, 2, Scene(), SceneKind::kConversation, SceneEndReason::kNatural, 255}));
  CHECK((TypeOf(Message{SceneBarrier{}}) == MessageType::kSceneBarrier));
  CHECK(std::string(SceneEndReasonName(SceneEndReason::kLevelChange)) == "level change");

  // The wire layout: type 21, phase, generation, sequence, the ref (17), name hash, kind, end, skips.
  {
    const auto b = EncodeMessage(SceneBarrier{ScenePhase::kRelease, 0x0A0B0C0D, loaded, SceneKind::kConversation});
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 1 + 4 + 4 + 17 + 4 + 1 + 1 + 1);
    CHECK(b[0] == 21 && b[1] == 0 && b[2] == 33 && b[3] == 0);
    CHECK(b[4] == uint8_t(ScenePhase::kRelease));
    CHECK(b[5] == 0x0D && b[8] == 0x0A);              // the generation, little-endian
    CHECK(b[9] == 1);                                  // the scene sequence
    CHECK(b[13] == uint8_t(RefKind::kNone));           // the recipient's kind
    const uint32_t hash = NameHash("Tutorial_B_Intro");
    CHECK(b[30] == uint8_t(hash) && b[33] == uint8_t(hash >> 24));
    CHECK(b[34] == uint8_t(SceneKind::kConversation) && b[35] == 0 && b[36] == 0);
  }

  // Not encoded: an unknown phase or kind, an end reason outside kEnd (or none in it), skips
  // outside kEnd, a recipient ref with stray fields.
  CHECK(EncodeMessage(SceneBarrier{ScenePhase(0), 2, loaded, SceneKind::kCutscene}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase(10), 2, loaded, SceneKind::kCutscene}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kStart, 2, Scene(), SceneKind::kCutscene})[4] == 9);
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kOpen, 2, loaded, SceneKind(3)}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kOpen, 2, loaded, SceneKind::kCutscene, SceneEndReason::kStop}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kEnd, 2, loaded, SceneKind::kCutscene, SceneEndReason::kNone}).empty());
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kAck, 2, loaded, SceneKind::kCutscene, SceneEndReason::kNone, 1}).empty());
  SceneKey stray = loaded;
  stray.recipient.mid = 9;
  CHECK(EncodeMessage(SceneBarrier{ScenePhase::kOpen, 2, stray, SceneKind::kCutscene}).empty());

  // Decoded with the same checks: patch valid bytes into invalid ones.
  {
    auto b = EncodeMessage(SceneBarrier{ScenePhase::kEnd, 2, loaded, SceneKind::kCutscene, SceneEndReason::kStop, 1});
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 33);
    const size_t phase = kMessageHeaderSize, kind = kMessageHeaderSize + 30, end = kind + 1;
    CHECK(DecodeMessages(b).has_value());
    b[phase] = 10;  // past kStart
    CHECK(!DecodeMessages(b).has_value());
    b[phase] = uint8_t(ScenePhase::kHold);  // a hold with an end reason
    CHECK(!DecodeMessages(b).has_value());
    b[phase] = uint8_t(ScenePhase::kEnd);
    b[kind] = 0;
    CHECK(!DecodeMessages(b).has_value());
    b[kind] = uint8_t(SceneKind::kCutscene);
    b[end] = 200;  // an unknown end reason reads as other
    auto r = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(r && r->size() == 1);
    CHECK(std::get<SceneBarrier>((*r)[0]).end == SceneEndReason::kOther);
    b[phase] = uint8_t(ScenePhase::kOpen);  // an open with an end reason
    CHECK(!DecodeMessages(b).has_value());
  }

  // The name hash is part of a skip's key: the same occurrence with another name is another key,
  // and it survives the round trip in requests, decisions and applied steps.
  SceneKey other = Scene();
  other.name_hash = NameHash("conversation");
  CHECK(SkipRequestKey(1, 3, Scene(), 2) != SkipRequestKey(1, 3, other, 2));
  WorldRequest skip;
  skip.key = SkipRequestKey(1, 3, other, 2);
  CHECK(RoundTrip(skip));
  {
    auto b = EncodeMessage(skip);
    // peer, generation, kind, then sequence, the ref, the name hash, the skip sequence; then the
    // subject, the event bits, the pose and (item 9) the client's verdict byte.
    const size_t hash = kMessageHeaderSize + 2 + 4 + 1 + 4 + 17;
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 2 + 4 + 1 + 4 + 17 + 4 + 4 + 17 + 4 + 4 + 1);
    CHECK(b[hash] == uint8_t(other.name_hash) && b[hash + 3] == uint8_t(other.name_hash >> 24));
    b[hash] ^= 1;
    auto r = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(r && r->size() == 1);
    CHECK(std::get<WorldRequest>((*r)[0]).key != skip.key);
  }
}

// Version 3 (stage 3 section 3.2): BackendFrame and Welcome's backend fields.
void Version3() {
  // A frame is the rest of the message: round trip at one byte and at the limit; the type number.
  {
    CHECK(RoundTrip(BackendFrame{{0x03, 0x00, 0x01, 0x00, 0xAA}}));
    BackendFrame big;
    big.bytes.assign(kMaxBackendFrameBytes, 0x5A);
    CHECK(RoundTrip(big));
    const std::vector<uint8_t> b = EncodeMessage(big);
    CHECK(b.size() == kMessageHeaderSize + kMaxBackendFrameBytes);
    // A frame and its header fit one datagram's payload.
    CHECK(b.size() <= skylanders::netplay::kMaxPayload);
    CHECK((TypeOf(Message{BackendFrame{}}) == MessageType::kBackendFrame));
    const std::vector<uint8_t> one = EncodeMessage(BackendFrame{{7}});
    const std::vector<uint8_t> want = {22, 0, 1, 0, 7};
    CHECK(one == want);
  }
  // Empty and oversize frames are neither encoded nor decoded.
  {
    CHECK(EncodeMessage(BackendFrame{}).empty());
    BackendFrame over;
    over.bytes.assign(kMaxBackendFrameBytes + 1, 1);
    CHECK(EncodeMessage(over).empty());
    std::vector<uint8_t> empty = {22, 0, 0, 0};
    CHECK(!DecodeMessages(empty).has_value());
    std::vector<uint8_t> raw = {22, 0};
    const uint16_t n = uint16_t(kMaxBackendFrameBytes + 1);
    raw.push_back(uint8_t(n & 0xFF));
    raw.push_back(uint8_t(n >> 8));
    raw.insert(raw.end(), n, 0);
    CHECK(!DecodeMessages(raw).has_value());
  }
  // Two frames and a session message in one payload keep their order.
  {
    std::vector<uint8_t> b;
    EncodeMessage(BackendFrame{{1, 2}}, b);
    EncodeMessage(Ping{9}, b);
    EncodeMessage(BackendFrame{{3}}, b);
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 3);
    CHECK(((*back)[0] == Message{BackendFrame{{1, 2}}}));
    CHECK(((*back)[2] == Message{BackendFrame{{3}}}));
  }
  // Welcome's backend mode and digest round-trip; a bit outside kBackendModeKnown is invalid both
  // ways; a Welcome cut before the two fields (a version 2 Welcome) is cut short.
  {
    Welcome w{3, 0xDEADBEEF, 60, 0x0102030405060708ull, 7, "levels/zone_hub"};
    w.backend_mode = kBackendModeRecordsPilot | kBackendModeChurn;
    w.backend_table_digest = 0x1122334455667788ull;
    CHECK(RoundTrip(w));
    const std::vector<uint8_t> good = EncodeMessage(w);
    REQUIRE_OR_RETURN_VOID(good.size() > 9);
    w.backend_mode = 0x80;  // bits 2-3 stage 4's, 4-6 stages 5-7's; bit 7 is not known (1C's reserve)
    CHECK(EncodeMessage(w).empty());
    std::vector<uint8_t> bad = good;
    bad[bad.size() - 9] = 0x80;  // the mode byte
    CHECK(!DecodeMessages(bad).has_value());
    std::vector<uint8_t> v2 = good;
    v2.resize(v2.size() - 9);
    const uint16_t len = uint16_t(v2.size() - kMessageHeaderSize);
    v2[2] = uint8_t(len & 0xFF);
    v2[3] = uint8_t(len >> 8);
    CHECK(!DecodeMessages(v2).has_value());
  }
  CHECK(kProtocolVersion == 3);
}

// Stage 6 (future/online-6.md D25): bit 5 `records_world` is known and round-trips with the others,
// stage 5's bit 4 among them.
void Stage6() {
  Welcome w{3, 1, 60, 2, 7, "levels/zone_hub"};
  w.backend_mode = kBackendModeRecordsPilot | kBackendModeRecordsPlayers | kBackendModeRecordsWorld;
  CHECK(RoundTrip(w));
  w.backend_mode = kBackendModeRecordsEnemies | kBackendModeRecordsWorld;
  CHECK(RoundTrip(w));
  CHECK(kBackendModeRecordsWorld == 0x20);
  CHECK((kBackendModeKnown & kBackendModeRecordsWorld) != 0);
}

// Stage 4 (docs/online-4.md D5, sections 4.2 to 4.4): the two mode bits, Hello's trailing flags,
// the pose's teleport counter, PlayerActionShown and PlayerPoseShown.
void Stage4() {
  {
    Welcome w{3, 1, 60, 2, 7, "levels/zone_hub"};
    w.backend_mode = kBackendModeRecordsPilot | kBackendModeRecordsPlayers | kBackendModeRequestsGeneric;
    CHECK(RoundTrip(w));
    CHECK(kBackendModeRecordsPlayers == 0x04 && kBackendModeRequestsGeneric == 0x08);
  }
  // Stage 7's records_progress is bit 6 (cross-stage decision 1): it round-trips alone and with the
  // others; bit 7 (reserved for 1C) stays invalid both ways.
  {
    Welcome w{3, 1, 60, 2, 7, "levels/zone_hub"};
    w.backend_mode = kBackendModeRecordsProgress;
    CHECK(RoundTrip(w));
    w.backend_mode = kBackendModeRecordsPilot | kBackendModeRecordsPlayers | kBackendModeRecordsProgress;
    CHECK(RoundTrip(w));
    w.backend_mode = kBackendModeRecordsEnemies | kBackendModeRecordsWorld | kBackendModeRecordsProgress;
    CHECK(RoundTrip(w));
    CHECK(kBackendModeRecordsProgress == 0x40);
    w.backend_mode = 0x80;
    CHECK(EncodeMessage(w).empty());
  }
  // Hello's flags: round-trip; an unknown bit is invalid both ways; a Hello without the byte (an
  // earlier build's) reads as 0.
  {
    Hello h;
    h.name = "synthetic 3";
    h.flags = kHelloSynthetic;
    CHECK(RoundTrip(h));
    std::vector<uint8_t> b = EncodeMessage(h);
    REQUIRE_OR_RETURN_VOID(b.size() > 21);
    // Stage 8's nonce, secret and cookie (20 bytes) follow the flags byte.
    std::vector<uint8_t> bad = b;
    bad[bad.size() - 21] = 0x02;
    CHECK(!DecodeMessages(bad).has_value());
    h.flags = 0x80;
    CHECK(EncodeMessage(h).empty());
    b.resize(b.size() - 21);
    const uint16_t len = uint16_t(b.size() - kMessageHeaderSize);
    b[2] = uint8_t(len & 0xFF);
    b[3] = uint8_t(len >> 8);
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<Hello>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(got->flags == 0 && got->name == "synthetic 3");
  }
  // The teleport counter; a pose with elements but no counter reads the counter as 0.
  {
    PlayerPose p;
    p.pose_sequence = 9;
    p.generation = 2;
    p.figure.elements = uint16_t(kElementsKnown | (1u << 2));
    p.teleports = 513;
    CHECK(RoundTrip(p));
    std::vector<uint8_t> b = EncodeMessage(p);
    b.resize(b.size() - 2);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    b[3] = 0;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(got->teleports == 0 && got->figure.elements == p.figure.elements);
  }
  // The two relays round-trip; the shown pose keeps its trailing fields; a cut one is invalid.
  {
    CHECK(RoundTrip(PlayerActionShown{3, 2, 7, 41, 0x80000002u, 900}));
    PlayerPoseShown s;
    s.peer = 4;
    s.peer_epoch = 0x0A0B0C0Du;  // moves final F5: every relayed pose names its player's epoch
    s.pose.pose_sequence = 12;
    s.pose.generation = 7;
    s.pose.position = {1.5f, -2.0f, 3.0f};
    s.pose.figure.elements = uint16_t(kElementsKnown | (1u << 5));
    s.pose.teleports = 3;
    CHECK(RoundTrip(s));
    std::vector<uint8_t> b = EncodeMessage(PlayerActionShown{3, 2, 7, 41, 1, 900});
    b.pop_back();
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(b).has_value());
  }
}

// Stage 4, the other player's moves: the pose's command block. The bytes of a pose with a block begin with the
// bytes of the same pose without one (an older reader reads exactly its fields there and ignores the rest), a pose
// without one reads has_command false, another version's block is skipped, a cut or non-finite one is invalid,
// and the shown pose carries it.
void Moves() {
  PlayerPose p;
  p.pose_sequence = 31;
  p.generation = 4;
  p.position = {10.f, -20.f, 30.f};
  p.figure.elements = uint16_t(kElementsKnown | (1u << 3));
  p.teleports = 2;
  const std::vector<uint8_t> plain = EncodeMessage(p);
  CHECK(RoundTrip(p));
  PlayerPose c = p;
  c.has_command = true;
  c.command.peer_epoch = 0x01020304u;
  c.command.held = 0x00000810u;  // JUMP and BLOCK held
  c.command.presses = {7, 0, 255};
  c.command.magnitude = 0.75f;
  c.command.move = {0.6f, -0.8f, 0.f};
  CHECK(RoundTrip(c));
  const std::vector<uint8_t> with = EncodeMessage(c);
  REQUIRE_OR_RETURN_VOID(with.size() == plain.size() + kPlayerCommandBytes);
  // Past the header (whose length differs) the plain pose's fields are the first bytes of the new one.
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), with.begin() + kMessageHeaderSize));
  {
    auto back = DecodeMessages(plain);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_command && got->teleports == 2);
  }
  // Another version's block: skipped, the pose itself read.
  {
    std::vector<uint8_t> b = with;
    b[plain.size()] = uint8_t(kPlayerCommandVersion + 1);  // version 3: unknown
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_command && got->pose_sequence == 31 && got->teleports == 2);
  }
  // A version 1 block cut short: invalid.
  {
    std::vector<uint8_t> b = with;
    b.resize(b.size() - 3);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    b[3] = 0;
    CHECK(!DecodeMessages(b).has_value());
  }
  // Version 1, the first layout (24 bytes, no epoch): read as no command, the pose kept; one byte more or less:
  // invalid. Version 2 is not read as version 1 nor the other way round.
  {
    std::vector<uint8_t> b = plain;
    b.push_back(kPlayerCommandVersion1);
    for (size_t i = 1; i < kPlayerCommandV1Bytes; ++i) b.push_back(0);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    b[3] = 0;
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_command && got->pose_sequence == 31);
    std::vector<uint8_t> longer = b;
    longer.push_back(0);
    longer[2] = uint8_t(longer.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(longer).has_value());
    std::vector<uint8_t> shorter = b;
    shorter.pop_back();
    shorter[2] = uint8_t(shorter.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(shorter).has_value());
    std::vector<uint8_t> v2_as_v1 = with;  // a version 2 block's bytes under version 1: 28 bytes, not 24
    v2_as_v1[plain.size()] = kPlayerCommandVersion1;
    CHECK(!DecodeMessages(v2_as_v1).has_value());
  }
  // A version 2 block one byte longer than its size: invalid (never read as a version 2 block).
  {
    std::vector<uint8_t> b = with;
    b.push_back(0);
    b[2] = uint8_t(b.size() - kMessageHeaderSize);
    b[3] = 0;
    CHECK(!DecodeMessages(b).has_value());
  }
  // A float not finite: not written, and not read.
  {
    PlayerPose bad = c;
    bad.command.move[1] = std::numeric_limits<float>::quiet_NaN();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = with;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // The shown pose carries the block (it ends the message).
  {
    PlayerPoseShown s;
    s.peer = 5;
    s.pose = c;
    CHECK(RoundTrip(s));
  }
}

// 2026-11-23 (the crystal entry's shrink): the hero's scale block after the view block, in one ordered walk with the
// command and view blocks; each exactly its size; the scale finite in (0, 16].
void Scale() {
  PlayerPose p;
  p.pose_sequence = 9;
  p.generation = 4;
  p.figure.elements = kElementsKnown;
  p.teleports = 2;
  PlayerPose s = p;
  s.has_scale = true;
  s.scale = 0.25f;
  CHECK(RoundTrip(s));
  PlayerPose cs = s;
  cs.has_command = true;
  cs.command.peer_epoch = 3;
  cs.command.magnitude = 1.f;
  cs.command.move = {0.f, 1.f, 0.f};
  CHECK(RoundTrip(cs));
  PlayerPose vs = s;
  vs.has_view = true;
  vs.view.fov = 1.f;
  CHECK(RoundTrip(vs));
  PlayerPose all = cs;
  all.has_view = true;
  all.view.fov = 1.f;
  CHECK(RoundTrip(all));
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(s);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerScaleBytes);
  CHECK(alone[plain.size()] == kPlayerScaleTag);
  const auto resized = [](std::vector<uint8_t> b, size_t n) {
    b.resize(n);
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  CHECK(!DecodeMessages(resized(alone, alone.size() - 1)).has_value());  // cut
  CHECK(!DecodeMessages(resized(alone, alone.size() + 1)).has_value());  // a byte more: no block begins with 0
  // Not written and not read: 0, negative, not finite, past 16.
  for (const float bad : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), 17.0f}) {
    PlayerPose b = s;
    b.scale = bad;
    CHECK(EncodeMessage(b).empty());
    std::vector<uint8_t> bytes = alone;
    uint32_t bits = 0;
    std::memcpy(&bits, &bad, 4);
    for (int i = 0; i < 4; ++i) bytes[bytes.size() - 4 + i] = uint8_t(bits >> (8 * i));
    CHECK(!DecodeMessages(bytes).has_value());
  }
  // Two scale blocks, or a scale block before a view block: invalid.
  {
    std::vector<uint8_t> two = alone;
    two.insert(two.end(), alone.end() - kPlayerScaleBytes, alone.end());
    two[2] = uint8_t((two.size() - kMessageHeaderSize) & 0xFF);
    two[3] = uint8_t((two.size() - kMessageHeaderSize) >> 8);
    CHECK(!DecodeMessages(two).has_value());
    const std::vector<uint8_t> view_scale = EncodeMessage(vs);
    PlayerPose v_only = vs;
    v_only.has_scale = false;
    const std::vector<uint8_t> view_alone = EncodeMessage(v_only);
    std::vector<uint8_t> swapped(view_alone.begin(), view_alone.begin() + long(plain.size()));
    swapped.insert(swapped.end(), alone.end() - kPlayerScaleBytes, alone.end());
    swapped.insert(swapped.end(), view_alone.begin() + long(plain.size()), view_alone.end());
    swapped[2] = uint8_t((swapped.size() - kMessageHeaderSize) & 0xFF);
    swapped[3] = uint8_t((swapped.size() - kMessageHeaderSize) >> 8);
    CHECK(swapped.size() == view_scale.size());
    CHECK(!DecodeMessages(swapped).has_value());
  }
  // A pose without it reads has_scale false and scale 1.
  {
    auto back = DecodeMessages(plain);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_scale && got->scale == 1.0f);
  }
}

// 2026-12-10 (ww2's raft, the launch pads' flight): the ride block after the scale block and before the repeat mark;
// exactly its size; its kind 1 or 2; its ref a world ref; its floats finite; a pose without it reads has_ride false.
void Ride() {
  PlayerPose p;
  p.pose_sequence = 12;
  p.generation = 6;
  p.figure.elements = kElementsKnown;
  PlayerPose r = p;
  r.has_ride = true;
  r.ride.kind = PlayerRideKind::kPiece;
  r.ride.piece = WorldRef(6, 3396, 0x11223344u, 0x55667788u);
  r.ride.local = {12.5f, -40.0f, 3.0f};
  CHECK(RoundTrip(r));
  PlayerPose l = r;
  l.ride.kind = PlayerRideKind::kLaunchPath;
  l.ride.local = {0.f, 0.f, 0.f};
  CHECK(RoundTrip(l));
  // With every other block, and the repeat mark after it.
  PlayerPose all = r;
  all.has_command = true;
  all.command.peer_epoch = 4;
  all.command.magnitude = 1.f;
  all.command.move = {0.f, 0.f, 1.f};
  all.has_view = true;
  all.view.fov = 1.f;
  all.has_scale = true;
  all.scale = 0.5f;
  all.repeat = true;
  CHECK(RoundTrip(all));
  {
    PlayerPoseShown s;
    s.peer = 3;
    s.pose = all;
    CHECK(RoundTrip(s));
  }
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(r);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerRideBytes);
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), alone.begin() + kMessageHeaderSize));
  CHECK(alone[plain.size()] == kPlayerRideTag);
  const auto sized = [](std::vector<uint8_t> b) {
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  // Cut, or a byte more: invalid.
  {
    std::vector<uint8_t> cut = alone;
    cut.pop_back();
    CHECK(!DecodeMessages(sized(cut)).has_value());
    std::vector<uint8_t> more = alone;
    more.push_back(0);
    CHECK(!DecodeMessages(sized(more)).has_value());
  }
  // An unknown kind, a ref that is not a world ref, a float not finite: not written, and not read.
  {
    PlayerPose bad = r;
    bad.ride.kind = PlayerRideKind(3);
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 1] = 3;
    CHECK(!DecodeMessages(b).has_value());
    b[plain.size() + 1] = 0;
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = r;
    bad.ride.piece = SelfRef(6);
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 2] = uint8_t(RefKind::kSelf);  // the ref's kind; its mid and hashes set: invalid anyway
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = r;
    bad.ride.local[1] = std::numeric_limits<float>::infinity();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // Two ride blocks, or a ride block after the repeat mark: invalid.
  {
    std::vector<uint8_t> two = alone;
    two.insert(two.end(), alone.end() - long(kPlayerRideBytes), alone.end());
    CHECK(!DecodeMessages(sized(two)).has_value());
    PlayerPose rp = p;
    rp.repeat = true;
    std::vector<uint8_t> late = EncodeMessage(rp);  // ... repeat
    late.insert(late.end(), alone.end() - long(kPlayerRideBytes), alone.end());
    CHECK(!DecodeMessages(sized(late)).has_value());
  }
  // A ride block before the scale block: out of order, invalid.
  {
    PlayerPose s = p;
    s.has_scale = true;
    s.scale = 0.5f;
    const std::vector<uint8_t> scale_only = EncodeMessage(s);
    std::vector<uint8_t> early(scale_only.begin(), scale_only.end() - long(kPlayerScaleBytes));
    early.insert(early.end(), alone.end() - long(kPlayerRideBytes), alone.end());
    early.insert(early.end(), scale_only.end() - long(kPlayerScaleBytes), scale_only.end());
    CHECK(!DecodeMessages(sized(early)).has_value());
  }
  // A pose without it reads has_ride false.
  {
    auto back = DecodeMessages(plain);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_ride);
  }
}

// 2026-12-10 (decision 72, a turret game's other reticles): the turret aim block after the ride block and before the
// repeat mark; exactly its size; its state 1 or 2; its ref a world ref; its floats finite; a pose without it reads
// has_turret_aim false.
void TurretAim() {
  PlayerPose p;
  p.pose_sequence = 13;
  p.generation = 7;
  p.figure.elements = kElementsKnown;
  PlayerPose a = p;
  a.has_turret_aim = true;
  a.turret_aim.state = PlayerTurretState::kIdle;
  a.turret_aim.turret = WorldRef(7, 3216, 0x0BADF00Du, 0x12345678u);
  a.turret_aim.aim = {1250.0f, -80.5f, 300.0f};
  a.turret_aim.target = {1250.0f, -80.5f, 300.0f};
  CHECK(RoundTrip(a));
  PlayerPose locked = a;
  locked.turret_aim.state = PlayerTurretState::kLock;
  locked.turret_aim.target = {900.0f, 10.0f, 120.0f};
  CHECK(RoundTrip(locked));
  // With every other block (the ride block before it) and the repeat mark after it.
  PlayerPose all = locked;
  all.has_command = true;
  all.command.peer_epoch = 4;
  all.command.magnitude = 1.f;
  all.command.move = {0.f, 0.f, 1.f};
  all.has_view = true;
  all.view.fov = 1.f;
  all.has_scale = true;
  all.scale = 0.5f;
  all.has_ride = true;
  all.ride.kind = PlayerRideKind::kPiece;
  all.ride.piece = WorldRef(7, 3300, 0x1u, 0x2u);
  all.ride.local = {1.f, 2.f, 3.f};
  all.repeat = true;
  CHECK(RoundTrip(all));
  {
    PlayerPoseShown s;
    s.peer = 2;
    s.pose = all;
    CHECK(RoundTrip(s));
  }
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(a);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerTurretAimBytes);
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), alone.begin() + kMessageHeaderSize));
  CHECK(alone[plain.size()] == kPlayerTurretAimTag);
  const auto sized = [](std::vector<uint8_t> b) {
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  // Cut, or a byte more: invalid.
  {
    std::vector<uint8_t> cut = alone;
    cut.pop_back();
    CHECK(!DecodeMessages(sized(cut)).has_value());
    std::vector<uint8_t> more = alone;
    more.push_back(0);
    CHECK(!DecodeMessages(sized(more)).has_value());
  }
  // An unknown state (0 is the game's hidden, never sent), a ref that is not a world ref, a float not finite: not
  // written, and not read.
  {
    PlayerPose bad = a;
    bad.turret_aim.state = PlayerTurretState(0);
    CHECK(EncodeMessage(bad).empty());
    bad.turret_aim.state = PlayerTurretState(3);
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 1] = 3;
    CHECK(!DecodeMessages(b).has_value());
    b[plain.size() + 1] = 0;
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = a;
    bad.turret_aim.turret = SelfRef(7);
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 2] = uint8_t(RefKind::kSelf);
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = a;
    bad.turret_aim.aim[2] = std::numeric_limits<float>::infinity();
    CHECK(EncodeMessage(bad).empty());
    bad = a;
    bad.turret_aim.target[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // Two aim blocks, an aim block after the repeat mark, or before the ride block: invalid.
  {
    std::vector<uint8_t> two = alone;
    two.insert(two.end(), alone.end() - long(kPlayerTurretAimBytes), alone.end());
    CHECK(!DecodeMessages(sized(two)).has_value());
    PlayerPose rp = p;
    rp.repeat = true;
    std::vector<uint8_t> late = EncodeMessage(rp);
    late.insert(late.end(), alone.end() - long(kPlayerTurretAimBytes), alone.end());
    CHECK(!DecodeMessages(sized(late)).has_value());
    PlayerPose ride = p;
    ride.has_ride = true;
    ride.ride.kind = PlayerRideKind::kPiece;
    ride.ride.piece = WorldRef(7, 3300, 0x1u, 0x2u);
    const std::vector<uint8_t> ride_only = EncodeMessage(ride);
    std::vector<uint8_t> early(ride_only.begin(), ride_only.end() - long(kPlayerRideBytes));
    early.insert(early.end(), alone.end() - long(kPlayerTurretAimBytes), alone.end());
    early.insert(early.end(), ride_only.end() - long(kPlayerRideBytes), ride_only.end());
    CHECK(!DecodeMessages(sized(early)).has_value());
  }
  // A pose without it reads has_turret_aim false.
  {
    auto back = DecodeMessages(plain);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_turret_aim);
  }
}

// 2026-12-10 (the other player's turret shots): the turret fire block right after the turret aim block and only with
// it; exactly its size; its floats finite; a pose without it reads has_turret_fire false.
void TurretFire() {
  PlayerPose p;
  p.pose_sequence = 14;
  p.generation = 7;
  p.figure.elements = kElementsKnown;
  PlayerPose a = p;
  a.has_turret_aim = true;
  a.turret_aim.state = PlayerTurretState::kIdle;
  a.turret_aim.turret = WorldRef(7, 3216, 0x0BADF00Du, 0x12345678u);
  a.turret_aim.aim = {1250.0f, -80.5f, 300.0f};
  a.turret_aim.target = {1250.0f, -80.5f, 300.0f};
  PlayerPose f = a;
  f.has_turret_fire = true;
  f.turret_fire.shots = 255;
  f.turret_fire.aimed = {900.0f, 10.0f, 120.0f};
  CHECK(RoundTrip(f));
  f.turret_fire.shots = 0;
  CHECK(RoundTrip(f));
  // With the microgame block and the repeat mark after it.
  PlayerPose all = f;
  all.has_microgame = true;
  all.microgame.state = 1;
  all.microgame.progress = 40000;
  all.microgame.entity = WorldRef(7, 3400, 0x3u, 0x4u);
  all.repeat = true;
  CHECK(RoundTrip(all));
  {
    PlayerPoseShown s;
    s.peer = 3;
    s.pose = all;
    CHECK(RoundTrip(s));
  }
  // Without the aim block: not written.
  {
    PlayerPose bad = p;
    bad.has_turret_fire = true;
    CHECK(EncodeMessage(bad).empty());
  }
  const std::vector<uint8_t> aimed = EncodeMessage(a);
  const std::vector<uint8_t> fired = EncodeMessage(f);
  REQUIRE_OR_RETURN_VOID(fired.size() == aimed.size() + kPlayerTurretFireBytes);
  CHECK(std::equal(aimed.begin() + kMessageHeaderSize, aimed.end(), fired.begin() + kMessageHeaderSize));
  CHECK(fired[aimed.size()] == kPlayerTurretFireTag);
  const auto sized = [](std::vector<uint8_t> b) {
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  // Cut, or a byte more: invalid.
  {
    std::vector<uint8_t> cut = fired;
    cut.pop_back();
    CHECK(!DecodeMessages(sized(cut)).has_value());
    std::vector<uint8_t> more = fired;
    more.push_back(0);
    CHECK(!DecodeMessages(sized(more)).has_value());
  }
  // A float not finite: not written, and not read.
  {
    PlayerPose bad = f;
    bad.turret_fire.aimed[1] = std::numeric_limits<float>::infinity();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = fired;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // The fire block as the first trailing block reads as another version's block (skipped, no fire); after a block
  // other than the aim block, twice, or after the repeat mark: invalid.
  {
    const std::vector<uint8_t> plain = EncodeMessage(p);
    std::vector<uint8_t> alone = plain;
    alone.insert(alone.end(), fired.end() - long(kPlayerTurretFireBytes), fired.end());
    auto skipped = DecodeMessages(sized(alone));
    REQUIRE_OR_RETURN_VOID(skipped && skipped->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*skipped)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_turret_fire);
    PlayerPose scaled = p;
    scaled.has_scale = true;
    scaled.scale = 0.5f;
    std::vector<uint8_t> after_scale = EncodeMessage(scaled);
    after_scale.insert(after_scale.end(), fired.end() - long(kPlayerTurretFireBytes), fired.end());
    CHECK(!DecodeMessages(sized(after_scale)).has_value());
    std::vector<uint8_t> two = fired;
    two.insert(two.end(), fired.end() - long(kPlayerTurretFireBytes), fired.end());
    CHECK(!DecodeMessages(sized(two)).has_value());
    PlayerPose rp = a;
    rp.repeat = true;
    std::vector<uint8_t> late = EncodeMessage(rp);
    late.insert(late.end(), fired.end() - long(kPlayerTurretFireBytes), fired.end());
    CHECK(!DecodeMessages(sized(late)).has_value());
  }
  // A pose with the aim block alone reads has_turret_fire false.
  {
    auto back = DecodeMessages(aimed);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(got->has_turret_aim);
    CHECK(!got->has_turret_fire);
  }
}

// 2026-12-10 (a giant chest's mash and a gift box's open on the other window): the microgame block after every block
// but the repeat mark; exactly its size; its state 0 to 6; its ref a world ref; its floats finite; a pose without it
// reads has_microgame false.
void Microgame() {
  PlayerPose p;
  p.pose_sequence = 15;
  p.generation = 7;
  p.figure.elements = kElementsKnown;
  PlayerPose m = p;
  m.has_microgame = true;
  m.microgame.state = 0;
  m.microgame.progress = 0;
  m.microgame.entity = WorldRef(7, 3400, 0x3u, 0x4u);
  m.microgame.angles = {0.0f, 0.0f, 1.5707964f};
  CHECK(RoundTrip(m));
  for (uint8_t s = 0; s <= kPlayerMicrogameStateLast; ++s) {
    PlayerPose each = m;
    each.microgame.state = s;
    each.microgame.progress = uint16_t(s * 9000u + 1u);
    CHECK(RoundTrip(each));
  }
  m.microgame.progress = 65535;
  CHECK(RoundTrip(m));
  // With the ride block before it and the repeat mark after it.
  PlayerPose all = m;
  all.has_ride = true;
  all.ride.kind = PlayerRideKind::kPiece;
  all.ride.piece = WorldRef(7, 3300, 0x1u, 0x2u);
  all.repeat = true;
  CHECK(RoundTrip(all));
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(m);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerMicrogameBytes);
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), alone.begin() + kMessageHeaderSize));
  CHECK(alone[plain.size()] == kPlayerMicrogameTag);
  const auto sized = [](std::vector<uint8_t> b) {
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  {
    std::vector<uint8_t> cut = alone;
    cut.pop_back();
    CHECK(!DecodeMessages(sized(cut)).has_value());
    std::vector<uint8_t> more = alone;
    more.push_back(0);
    CHECK(!DecodeMessages(sized(more)).has_value());
  }
  // A state past Resetting, a ref that is not a world ref, a float not finite: not written, and not read.
  {
    PlayerPose bad = m;
    bad.microgame.state = kPlayerMicrogameStateLast + 1;
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 1] = kPlayerMicrogameStateLast + 1;
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = m;
    bad.microgame.entity = SelfRef(7);
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    b[plain.size() + 4] = uint8_t(RefKind::kSelf);
    CHECK(!DecodeMessages(b).has_value());
  }
  {
    PlayerPose bad = m;
    bad.microgame.angles[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    const uint32_t inf = 0x7F800000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(inf >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // Twice, after the repeat mark, or before the turret aim block: invalid.
  {
    std::vector<uint8_t> two = alone;
    two.insert(two.end(), alone.end() - long(kPlayerMicrogameBytes), alone.end());
    CHECK(!DecodeMessages(sized(two)).has_value());
    PlayerPose rp = p;
    rp.repeat = true;
    std::vector<uint8_t> late = EncodeMessage(rp);
    late.insert(late.end(), alone.end() - long(kPlayerMicrogameBytes), alone.end());
    CHECK(!DecodeMessages(sized(late)).has_value());
    PlayerPose aim = p;
    aim.has_turret_aim = true;
    aim.turret_aim.state = PlayerTurretState::kIdle;
    aim.turret_aim.turret = WorldRef(7, 3216, 0x0BADF00Du, 0x12345678u);
    const std::vector<uint8_t> aim_only = EncodeMessage(aim);
    std::vector<uint8_t> early(aim_only.begin(), aim_only.end() - long(kPlayerTurretAimBytes));
    early.insert(early.end(), alone.end() - long(kPlayerMicrogameBytes), alone.end());
    early.insert(early.end(), aim_only.end() - long(kPlayerTurretAimBytes), aim_only.end());
    CHECK(!DecodeMessages(sized(early)).has_value());
  }
  {
    auto back = DecodeMessages(plain);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_microgame);
  }
}

// 2026-12-04 (a paused player's last pose sent again): the repeat mark, one tag byte after every other block, at most
// once; the bytes before it are the pose without it; a pose without it reads repeat false.
void Repeat() {
  PlayerPose p;
  p.pose_sequence = 11;
  p.generation = 5;
  p.figure.elements = kElementsKnown;
  p.teleports = 3;
  PlayerPose r = p;
  r.repeat = true;
  CHECK(RoundTrip(r));
  PlayerPose all = r;
  all.has_command = true;
  all.command.peer_epoch = 4;
  all.command.magnitude = 1.f;
  all.command.move = {0.f, 0.f, 1.f};
  all.has_view = true;
  all.view.fov = 1.f;
  all.has_scale = true;
  all.scale = 0.25f;
  CHECK(RoundTrip(all));
  {
    PlayerPoseShown s;
    s.peer = 2;
    s.pose = all;
    CHECK(RoundTrip(s));
  }
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(r);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerRepeatBytes);
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), alone.begin() + kMessageHeaderSize));
  CHECK(alone.back() == kPlayerRepeatTag);
  PlayerPose all_new = all;
  all_new.repeat = false;
  const std::vector<uint8_t> with_all = EncodeMessage(all);
  const std::vector<uint8_t> without = EncodeMessage(all_new);
  REQUIRE_OR_RETURN_VOID(with_all.size() == without.size() + kPlayerRepeatBytes);
  CHECK(std::equal(without.begin() + kMessageHeaderSize, without.end(), with_all.begin() + kMessageHeaderSize));
  CHECK(with_all.back() == kPlayerRepeatTag);
  const auto sized = [](std::vector<uint8_t> b) {
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  // Two marks: invalid.
  {
    std::vector<uint8_t> two = with_all;
    two.push_back(kPlayerRepeatTag);
    CHECK(!DecodeMessages(sized(two)).has_value());
  }
  // A mark before the scale block (or before the view block): out of order, invalid.
  {
    PlayerPose vs = all_new;
    vs.has_command = false;
    const std::vector<uint8_t> view_scale = EncodeMessage(vs);  // ... view, scale
    std::vector<uint8_t> early(view_scale.begin(), view_scale.end() - long(kPlayerScaleBytes));
    early.push_back(kPlayerRepeatTag);
    early.insert(early.end(), view_scale.end() - long(kPlayerScaleBytes), view_scale.end());
    CHECK(!DecodeMessages(sized(early)).has_value());
    PlayerPose v_only = vs;
    v_only.has_scale = false;
    const std::vector<uint8_t> view_alone = EncodeMessage(v_only);
    std::vector<uint8_t> before_view(view_alone.begin(), view_alone.begin() + long(plain.size()));
    before_view.push_back(kPlayerRepeatTag);
    before_view.insert(before_view.end(), view_alone.begin() + long(plain.size()), view_alone.end());
    CHECK(!DecodeMessages(sized(before_view)).has_value());
  }
  // A byte after the mark: invalid.
  {
    std::vector<uint8_t> after = alone;
    after.push_back(0);
    CHECK(!DecodeMessages(sized(after)).has_value());
  }
  // A pose without it reads repeat false.
  {
    auto back = DecodeMessages(without);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->repeat);
  }
}

// 2026-11-22 (the owner's spectating): the pose's view block. It follows the command block or stands alone after
// `teleports`; the bytes before it are the pose without it; exactly its size reads, a cut or longer one is invalid, a
// byte after a command block that is not its tag is invalid, a float not finite is neither written nor read, and the
// shown pose carries it.
void View() {
  PlayerPose p;
  p.pose_sequence = 7;
  p.generation = 3;
  p.position = {1.f, 2.f, 3.f};
  p.figure.elements = kElementsKnown;
  p.teleports = 1;
  PlayerPose v = p;
  v.has_view = true;
  v.view.position = {-41142.f, -15205.f, 2455.f};
  v.view.angles = {0.1f, -0.35f, 3.1f};
  v.view.fov = 1.0471976f;
  CHECK(RoundTrip(v));
  const std::vector<uint8_t> plain = EncodeMessage(p);
  const std::vector<uint8_t> alone = EncodeMessage(v);
  REQUIRE_OR_RETURN_VOID(alone.size() == plain.size() + kPlayerViewBytes);
  CHECK(std::equal(plain.begin() + kMessageHeaderSize, plain.end(), alone.begin() + kMessageHeaderSize));
  CHECK(alone[plain.size()] == kPlayerViewTag);
  PlayerPose both = v;
  both.has_command = true;
  both.command.peer_epoch = 9;
  both.command.held = 0x10;
  both.command.magnitude = 1.f;
  both.command.move = {1.f, 0.f, 0.f};
  CHECK(RoundTrip(both));
  PlayerPose command_only = both;
  command_only.has_view = false;
  const std::vector<uint8_t> with_command = EncodeMessage(command_only);
  const std::vector<uint8_t> with_both = EncodeMessage(both);
  REQUIRE_OR_RETURN_VOID(with_both.size() == with_command.size() + kPlayerViewBytes);
  CHECK(std::equal(with_command.begin() + kMessageHeaderSize, with_command.end(), with_both.begin() + kMessageHeaderSize));
  const auto resized = [](std::vector<uint8_t> b, size_t n) {
    b.resize(n);
    b[2] = uint8_t((b.size() - kMessageHeaderSize) & 0xFF);
    b[3] = uint8_t((b.size() - kMessageHeaderSize) >> 8);
    return b;
  };
  // Cut by one, or one byte longer: invalid, with or without a command block before it.
  CHECK(!DecodeMessages(resized(alone, alone.size() - 1)).has_value());
  CHECK(!DecodeMessages(resized(with_both, with_both.size() - 1)).has_value());
  {
    std::vector<uint8_t> longer = resized(alone, alone.size() + 1);
    CHECK(!DecodeMessages(longer).has_value());
  }
  // A command block followed by a byte that is not the view's tag: invalid.
  {
    std::vector<uint8_t> b = with_both;
    b[with_command.size()] = uint8_t(kPlayerViewTag + 1);
    CHECK(!DecodeMessages(b).has_value());
  }
  // A float not finite: not written, and not read.
  {
    PlayerPose bad = v;
    bad.view.fov = std::numeric_limits<float>::infinity();
    CHECK(EncodeMessage(bad).empty());
    std::vector<uint8_t> b = alone;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) b[b.size() - 4 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(b).has_value());
  }
  // A pose without the block reads has_view false.
  {
    auto back = DecodeMessages(with_command);
    REQUIRE_OR_RETURN_VOID(back && back->size() == 1);
    const auto* got = std::get_if<PlayerPose>(&(*back)[0]);
    REQUIRE_OR_RETURN_VOID(got != nullptr);
    CHECK(!got->has_view && got->has_command);
  }
  // The shown pose carries it (the pose ends the message).
  {
    PlayerPoseShown s;
    s.peer = 2;
    s.peer_epoch = 11;
    s.pose = both;
    CHECK(RoundTrip(s));
  }
}

// Stage 5 (future/online-5.md sections 3.4, 3.6, D16, D28): the records_enemies bit, the accepted
// occurrence keys and the attack press outside replay.
void Stage5() {
  {
    Welcome w{3, 1, 60, 2, 7, "levels/zone_hub"};
    w.backend_mode = kBackendModeRecordsPilot | kBackendModeRecordsEnemies;
    CHECK(RoundTrip(w));
    CHECK(kBackendModeRecordsEnemies == 0x10);
    CHECK((kBackendModeKnown & kBackendModeRecordsEnemies) != 0);
    // A bit above stages 5 to 7's is still unknown, so the Welcome is not encoded.
    w.backend_mode = 0x80;
    CHECK(EncodeMessage(w).empty());
  }
  // OccurrenceAccept: one key and the most keys round-trip; empty and over the limit are not
  // encoded; a count byte of 0 or above the limit, and a cut key, are invalid.
  {
    OccurrenceAccept a;
    a.generation = 9;
    OccurrenceKeyBytes k{};
    for (size_t i = 0; i < k.size(); ++i) k[i] = uint8_t(i * 5 + 1);
    a.keys.push_back(k);
    CHECK(RoundTrip(a));
    const std::vector<uint8_t> one = EncodeMessage(a);
    CHECK(one.size() == kMessageHeaderSize + 4 + 1 + kOccurrenceKeyBytes);
    while (a.keys.size() < kMaxOccurrenceKeys) {
      k[0] = uint8_t(a.keys.size());
      a.keys.push_back(k);
    }
    CHECK(RoundTrip(a));
    CHECK(EncodeMessage(a).size() <= 1174);  // one datagram's payload
    a.keys.push_back(k);
    CHECK(EncodeMessage(a).empty());
    CHECK(EncodeMessage(OccurrenceAccept{9, {}}).empty());
    std::vector<uint8_t> bad = one;
    bad[kMessageHeaderSize + 4] = 0;  // count 0
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad[kMessageHeaderSize + 4] = 2;  // count 2, one key's bytes
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad.pop_back();
    bad[2] = uint8_t(bad.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(bad).has_value());
  }
  // AttackPress: press and release round-trip; slot 4 and a release byte of 2 are invalid.
  {
    CHECK(RoundTrip(AttackPress{41, 3, 2, false, 900, 0x0102030405ull}));
    CHECK(RoundTrip(AttackPress{41, 3, 2, true, 950, 0x0102030505ull}));
    CHECK(EncodeMessage(AttackPress{1, 1, 4, false, 1, 1}).empty());
    std::vector<uint8_t> b = EncodeMessage(AttackPress{1, 1, 3, false, 1, 1});
    REQUIRE_OR_RETURN_VOID(b.size() == kMessageHeaderSize + 4 + 4 + 1 + 1 + 4 + 8);
    std::vector<uint8_t> bad = b;
    bad[kMessageHeaderSize + 8] = 4;
    CHECK(!DecodeMessages(bad).has_value());
    bad = b;
    bad[kMessageHeaderSize + 9] = 2;
    CHECK(!DecodeMessages(bad).has_value());
    CHECK((TypeOf(Message{AttackPress{}}) == MessageType::kAttackPress));
    CHECK((TypeOf(Message{OccurrenceAccept{}}) == MessageType::kOccurrenceAccept));
  }
  // EnemyPoses (type 30, after the contiguous run): one pose and the most poses round-trip, 13
  // bytes each; empty, over the limit, a zero or repeated handle, handles out of order and a
  // non-finite anchor are not encoded; a count of 0, above the limit or disagreeing with the length,
  // a cut pose, a forged handle order and a NaN anchor are invalid.
  {
    EnemyPoses p;
    p.tick = 0x0102030405060708ull;
    p.generation = 4;
    p.anchor = {12.5f, -3.0f, 1000.0f};
    p.poses.push_back(EnemyPose{7, {-32768, 0, 32767}, 0xFFFF, {-128, 0, 127}});
    CHECK(RoundTrip(p));
    CHECK((TypeOf(Message{p}) == MessageType::kEnemyPoses));
    CHECK(uint16_t(MessageType::kEnemyPoses) == 30);
    const std::vector<uint8_t> one = EncodeMessage(p);
    CHECK(one.size() == kMessageHeaderSize + 8 + 4 + 12 + 1 + kEnemyPoseBytes);
    CHECK(one.size() >= 2 && one[0] == 30 && one[1] == 0);
    while (p.poses.size() < kMaxEnemyPoses) {
      EnemyPose e;
      e.handle = uint16_t(p.poses.back().handle + 3);
      e.offset_cm = {int16_t(p.poses.size()), int16_t(-int(p.poses.size())), 5};
      e.yaw = uint16_t(p.poses.size() * 700);
      e.velocity_dm = {1, -1, int8_t(p.poses.size())};
      p.poses.push_back(e);
    }
    CHECK(RoundTrip(p));
    CHECK(EncodeMessage(p).size() <= 1174);  // one datagram's payload
    EnemyPoses over = p;
    over.poses.push_back(EnemyPose{60000, {}, 0, {}});
    CHECK(EncodeMessage(over).empty());
    CHECK(EncodeMessage(EnemyPoses{1, 1, {}, {}}).empty());
    EnemyPoses bad_handle = p;
    bad_handle.poses[0].handle = 0;
    CHECK(EncodeMessage(bad_handle).empty());
    bad_handle = p;
    bad_handle.poses[2].handle = bad_handle.poses[1].handle;
    CHECK(EncodeMessage(bad_handle).empty());
    bad_handle = p;
    std::swap(bad_handle.poses[3], bad_handle.poses[4]);
    CHECK(EncodeMessage(bad_handle).empty());
    EnemyPoses bad_anchor = p;
    bad_anchor.anchor[1] = std::numeric_limits<float>::infinity();
    CHECK(EncodeMessage(bad_anchor).empty());
    const size_t count_at = kMessageHeaderSize + 8 + 4 + 12;
    std::vector<uint8_t> bad = one;
    bad[count_at] = 0;
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad[count_at] = 2;  // two poses, one pose's bytes
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad[count_at] = uint8_t(kMaxEnemyPoses + 1);
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad.pop_back();
    bad[2] = uint8_t(bad.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    bad[count_at + 1] = 0;  // handle 0
    bad[count_at + 2] = 0;
    CHECK(!DecodeMessages(bad).has_value());
    bad = one;
    const uint32_t nan = 0x7FC00000u;
    for (int i = 0; i < 4; ++i) bad[kMessageHeaderSize + 12 + i] = uint8_t(nan >> (8 * i));
    CHECK(!DecodeMessages(bad).has_value());
    // A pose order forged past the encoder: two poses with the handles swapped.
    EnemyPoses two;
    two.poses = {EnemyPose{1, {}, 0, {}}, EnemyPose{2, {}, 0, {}}};
    std::vector<uint8_t> swapped = EncodeMessage(two);
    REQUIRE_OR_RETURN_VOID(swapped.size() == count_at + 1 + 2 * kEnemyPoseBytes);
    swapped[count_at + 1] = 2;
    swapped[count_at + 1 + kEnemyPoseBytes] = 1;
    CHECK(!DecodeMessages(swapped).has_value());
  }
}

}  // namespace

int main() {
  // Every message survives a round trip.
  {
    CHECK(RoundTrip(SampleHello()));
    CHECK(RoundTrip(Hello{}));
    CHECK(RoundTrip(Welcome{3, 0xDEADBEEF, 60, 0x0102030405060708ull, 7, "levels/zone_hub"}));
    CHECK(RoundTrip(Refuse{RefuseReason::kFull, "the session is full"}));
    CHECK(RoundTrip(Refuse{RefuseReason::kNotOwner, ""}));
    CHECK(RoundTrip(Bye{}));
    for (ByeReason why : {ByeReason::kLeave, ByeReason::kRemoved, ByeReason::kEnded, ByeReason::kReplaced}) {
      CHECK(RoundTrip(Bye{why}));
    }
    CHECK(RoundTrip(Ping{0xFFFFFFFFFFFFFFFFull}));
    CHECK(RoundTrip(Pong{123456789, 987654321}));
    CHECK(RoundTrip(LevelRequest{"a/b/c"}));
    CHECK(RoundTrip(LevelLoad{42, "z"}));
    CHECK(RoundTrip(LevelLoaded{42}));
    CHECK(RoundTrip(BarrierGo{42, 1'000'000}));
    CHECK(RoundTrip(PlayerList{}));
    CHECK(RoundTrip(PlayerList{{{1, "Owner"}, {2, "Two"}, {4, ""}}}));
    CHECK((TypeOf(Message{Hello{}}) == MessageType::kHello));
    CHECK((TypeOf(Message{PlayerList{}}) == MessageType::kPlayerList));
  }

  // The wire layout of one message: type, length, fields, little-endian.
  {
    auto b = EncodeMessage(LevelLoaded{0x01020304});
    const std::vector<uint8_t> want = {9, 0, 4, 0, 4, 3, 2, 1};
    CHECK(b == want);
    // Hello: version, digest, figure id and variant, name (length byte and bytes), owner token,
    // stage 4's trailing flags byte, written even when 0, and stage 8's nonce (8), secret (4) and
    // cookie (8), written even when 0.
    auto h = EncodeMessage(SampleHello());
    CHECK(h.size() == kMessageHeaderSize + 2 + 32 + 2 + 2 + 1 + SampleHello().name.size() + 16 + 1 + 20);
    REQUIRE_OR_RETURN(h.size() > 21);
    CHECK(h[h.size() - 21] == 0);
    Hello synthetic = SampleHello();
    synthetic.flags = kHelloSynthetic;
    const auto s = EncodeMessage(synthetic);
    CHECK(s.size() == h.size() && s.size() > 21 && s[s.size() - 21] == kHelloSynthetic);
    // Stage 8: the gate's fields, little-endian, after the flags.
    Hello gated = SampleHello();
    gated.client_nonce = 0x0102030405060708ULL;
    gated.join_secret = 0x89ABCDEF;
    gated.cookie = 0x1112131415161718ULL;
    const auto g = EncodeMessage(gated);
    REQUIRE_OR_RETURN(g.size() == h.size());
    const std::vector<uint8_t> tail(g.end() - 20, g.end());
    const std::vector<uint8_t> want_tail = {8, 7, 6, 5, 4, 3, 2, 1, 0xEF, 0xCD, 0xAB, 0x89,
                                            0x18, 0x17, 0x16, 0x15, 0x14, 0x13, 0x12, 0x11};
    CHECK(tail == want_tail);
    CHECK(RoundTrip(gated));
    // A Hello with the flags but without stage 8's fields (stage 4's) reads them as 0; one cut in
    // the middle of them is invalid.
    std::vector<uint8_t> stage4(g.begin(), g.end() - 20);
    stage4[2] = uint8_t((stage4.size() - kMessageHeaderSize) & 0xFF);
    stage4[3] = uint8_t((stage4.size() - kMessageHeaderSize) >> 8);
    auto back4 = DecodeMessages(stage4);
    REQUIRE_OR_RETURN(back4 && back4->size() == 1);
    const auto* h4 = std::get_if<Hello>(&(*back4)[0]);
    REQUIRE_OR_RETURN(h4 != nullptr);
    CHECK(h4->client_nonce == 0 && h4->join_secret == 0 && h4->cookie == 0);
    std::vector<uint8_t> cut(g.begin(), g.end() - 4);
    cut[2] = uint8_t((cut.size() - kMessageHeaderSize) & 0xFF);
    cut[3] = uint8_t((cut.size() - kMessageHeaderSize) >> 8);
    CHECK(!DecodeMessages(cut).has_value());
    // The stateless answers (stage 8's block, 55 and 56).
    const auto c = EncodeMessage(HelloCookie{0x0102030405060708ULL});
    const std::vector<uint8_t> want_cookie = {55, 0, 8, 0, 8, 7, 6, 5, 4, 3, 2, 1};
    CHECK(c == want_cookie);
    CHECK(EncodeMessage(HelloCookie{0}).empty());  // 0 means "no cookie"
    const std::vector<uint8_t> zero_cookie = {55, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!DecodeMessages(zero_cookie).has_value());
    const auto jw = EncodeMessage(JoinWait{0x01020304});
    const std::vector<uint8_t> want_wait = {56, 0, 4, 0, 4, 3, 2, 1};
    CHECK(jw == want_wait);
    CHECK(RoundTrip(HelloCookie{77}));
    CHECK(RoundTrip(JoinWait{3}));
    CHECK((TypeOf(Message{HelloCookie{1}}) == MessageType::kHelloCookie));
    CHECK((TypeOf(Message{JoinWait{}}) == MessageType::kJoinWait));
    // Swap Force Online's instant join (57): the host's save in pieces, and a new game's notice.
    SaveImage piece;
    piece.slot = 1;
    piece.kind = 0;
    piece.total = 3000;
    piece.offset = 2048;
    for (size_t i = 0; i < piece.sha256.size(); ++i) piece.sha256[i] = uint8_t(i * 7);
    piece.bytes.assign(952, 0xAB);
    CHECK(RoundTrip(piece));
    CHECK((TypeOf(Message{piece}) == MessageType::kSaveImage));
    const auto wire = EncodeMessage(piece);
    CHECK(wire.size() == kMessageHeaderSize + 3 + 8 + 32 + 952 && wire[0] == 57 && wire[1] == 0);
    SaveImage fresh;
    fresh.slot = 2;
    fresh.kind = 1;
    fresh.difficulty = 1;
    CHECK(RoundTrip(fresh));
    SaveImage bad = piece;
    bad.offset = 2049;  // past the whole
    CHECK(EncodeMessage(bad).empty());
    bad = piece;
    bad.bytes.assign(kMaxSaveImageChunk + 1, 1);
    bad.total = 100000;
    bad.offset = 0;
    CHECK(EncodeMessage(bad).empty());
    bad = fresh;
    bad.bytes = {1};
    CHECK(EncodeMessage(bad).empty());
    bad = piece;
    bad.kind = 2;
    CHECK(EncodeMessage(bad).empty());
    // A piece cut short on the wire is refused.
    std::vector<uint8_t> short_piece = wire;
    short_piece.resize(kMessageHeaderSize + 3 + 8 + 20);
    short_piece[2] = uint8_t((short_piece.size() - kMessageHeaderSize) & 0xFF);
    short_piece[3] = uint8_t((short_piece.size() - kMessageHeaderSize) >> 8);
    CHECK(!DecodeMessages(short_piece).has_value());
    // The gate's refusals keep their reasons; 10 and up still read as "other".
    for (uint8_t r = 6; r <= 9; ++r) {
      const std::vector<uint8_t> refuse = {3, 0, 2, 0, r, 0};
      auto got = DecodeMessages(refuse);
      REQUIRE_OR_RETURN(got && got->size() == 1);
      CHECK(uint8_t(std::get<Refuse>((*got)[0]).reason) == r);
    }
    const std::vector<uint8_t> ten = {3, 0, 2, 0, 10, 0};
    auto got10 = DecodeMessages(ten);
    REQUIRE_OR_RETURN(got10 && got10->size() == 1);
    CHECK(std::get<Refuse>((*got10)[0]).reason == RefuseReason::kOther);
  }

  // Limits: a name over 32 bytes, a zone over 128, bad UTF-8, too many players: not encoded.
  {
    Hello h;
    h.name = std::string(kMaxNameBytes, 'x');
    CHECK(RoundTrip(h));
    h.name.push_back('x');
    CHECK(EncodeMessage(h).empty());
    std::vector<uint8_t> out = {0xAA};
    CHECK(!EncodeMessage(h, out));
    CHECK(out.size() == 1);  // nothing appended
    CHECK(RoundTrip(LevelLoad{1, std::string(kMaxZoneBytes, 'z')}));
    CHECK(EncodeMessage(LevelLoad{1, std::string(kMaxZoneBytes + 1, 'z')}).empty());
    CHECK(EncodeMessage(LevelRequest{"\xC3"}).empty());  // cut in the middle of a character
    CHECK(EncodeMessage(LevelRequest{std::string("a\0b", 3)}).empty());
    PlayerList many;
    for (uint16_t i = 0; i <= kMaxPlayerEntries; ++i) many.players.push_back({i, "p"});
    CHECK(EncodeMessage(many).empty());
  }

  // Several messages in one buffer come back in order.
  {
    std::vector<uint8_t> b;
    CHECK(EncodeMessage(Ping{1}, b));
    CHECK(EncodeMessage(LevelLoad{2, "two"}, b));
    CHECK(EncodeMessage(Bye{}, b));
    auto back = DecodeMessages(b);
    REQUIRE_OR_RETURN(back && back->size() == 3);
    CHECK(((*back)[0] == Message{Ping{1}}));
    CHECK(((*back)[1] == Message{LevelLoad{2, "two"}}));
    CHECK(((*back)[2] == Message{Bye{}}));
  }

  // Truncated input is rejected at every length short of the whole.
  {
    std::vector<uint8_t> b;
    EncodeMessage(SampleHello(), b);
    EncodeMessage(Welcome{1, 2, 60, 4, 5, "zone"}, b);
    EncodeMessage(PlayerList{{{1, "a"}, {2, "bb"}}}, b);
    CHECK(DecodeMessages(b).has_value());
    int accepted_short = 0;
    for (size_t n = 1; n < b.size(); ++n) {
      auto r = DecodeMessages(std::span<const uint8_t>(b.data(), n));
      // A cut exactly between two messages is a valid, shorter buffer.
      if (r) ++accepted_short;
    }
    CHECK(accepted_short == 2);
    CHECK(DecodeMessages({}).has_value());
    CHECK(DecodeMessages({})->empty());
  }

  // Stage 8: the Bye's reason, one trailing byte. A Bye without it (from before it) and one with a
  // value this build does not know read as kLeave; an unknown reason is not written.
  {
    const std::vector<uint8_t> removed = {4, 0, 1, 0, 1};
    CHECK(EncodeMessage(Bye{ByeReason::kRemoved}) == removed);
    const std::vector<uint8_t> leave = {4, 0, 1, 0, 0};
    CHECK(EncodeMessage(Bye{}) == leave);
    const std::vector<uint8_t> ended = {4, 0, 1, 0, 2};
    CHECK(EncodeMessage(Bye{ByeReason::kEnded}) == ended);
    CHECK(EncodeMessage(Bye{ByeReason(4)}).empty());
    const auto reads = [](const std::vector<uint8_t>& b) {
      auto back = DecodeMessages(b);
      if (!back || back->size() != 1) return ByeReason(0xFF);
      const auto* got = std::get_if<Bye>(&(*back)[0]);
      return got ? got->reason : ByeReason(0xFF);
    };
    CHECK(reads({4, 0, 0, 0}) == ByeReason::kLeave);  // before the byte
    CHECK(reads({4, 0, 1, 0, 3}) == ByeReason::kReplaced);
    CHECK(reads({4, 0, 1, 0, 9}) == ByeReason::kLeave);     // unknown
    CHECK(reads({4, 0, 2, 0, 1, 0xEE}) == ByeReason::kRemoved);  // a later version's addition
    CHECK(std::string(ByeReasonName(ByeReason::kRemoved)) == "removed" &&
          std::string(ByeReasonName(ByeReason::kEnded)) == "ended" &&
          std::string(ByeReasonName(ByeReason(9))) == "leave");
  }

  // A known message whose fields are shorter than its type needs is rejected even when the length
  // field agrees; extra bytes after the known fields are ignored (a later version's additions).
  {
    std::vector<uint8_t> short_pong = {6, 0, 8, 0, 1, 2, 3, 4, 5, 6, 7, 8};  // Pong needs 16
    CHECK(!DecodeMessages(short_pong).has_value());
    std::vector<uint8_t> long_loaded = {9, 0, 6, 0, 7, 0, 0, 0, 0xEE, 0xEE};
    auto r = DecodeMessages(long_loaded);
    REQUIRE_OR_RETURN(r && r->size() == 1);
    CHECK(((*r)[0] == Message{LevelLoaded{7}}));
    // A string length that runs past its message.
    std::vector<uint8_t> bad_zone = {7, 0, 3, 0, 5, 'a', 'b'};
    CHECK(!DecodeMessages(bad_zone).has_value());
    // A name over the limit, though the bytes are there.
    std::vector<uint8_t> long_name;
    Hello h;
    EncodeMessage(h, long_name);
    // The name length byte sits after type, length, version, digest, figure, variant.
    const size_t at = kMessageHeaderSize + 2 + 32 + 2 + 2;
    CHECK(long_name[at] == 0);
    long_name[at] = 33;
    long_name.insert(long_name.begin() + at + 1, 33, 'n');
    long_name[2] = uint8_t(long_name.size() - kMessageHeaderSize);
    CHECK(!DecodeMessages(long_name).has_value());
    // An unknown refuse reason reads as "other".
    std::vector<uint8_t> odd_reason = {3, 0, 2, 0, 99, 0};
    auto o = DecodeMessages(odd_reason);
    REQUIRE_OR_RETURN(o && o->size() == 1);
    CHECK(std::get<Refuse>((*o)[0]).reason == RefuseReason::kOther);
  }

  // Unknown types are skipped by their length, between known ones.
  {
    std::vector<uint8_t> b;
    EncodeMessage(Ping{5}, b);
    const std::vector<uint8_t> unknown = {0x34, 0x12, 3, 0, 0xAA, 0xBB, 0xCC};
    b.insert(b.end(), unknown.begin(), unknown.end());
    const std::vector<uint8_t> empty_unknown = {0, 0, 0, 0};  // type 0, no body
    b.insert(b.end(), empty_unknown.begin(), empty_unknown.end());
    EncodeMessage(LevelLoaded{6}, b);
    size_t skipped = 0;
    auto r = DecodeMessages(b, &skipped);
    REQUIRE_OR_RETURN(r && r->size() == 2);
    CHECK(skipped == 2);
    CHECK(((*r)[0] == Message{Ping{5}}));
    CHECK(((*r)[1] == Message{LevelLoaded{6}}));
    // An unknown type whose length runs past the end is still a cut buffer.
    const std::vector<uint8_t> cut = {0x34, 0x12, 9, 0, 1};
    CHECK(!DecodeMessages(cut).has_value());
  }

  // UTF-8 helpers.
  {
    CHECK(IsValidUtf8("plain"));
    CHECK(IsValidUtf8("\xE2\x98\x85"));
    CHECK(IsValidUtf8("\xF0\x9F\x98\x80"));
    CHECK(!IsValidUtf8("\xC0\x80"));          // overlong NUL
    CHECK(!IsValidUtf8("\xED\xA0\x80"));      // a surrogate
    CHECK(!IsValidUtf8("\xF4\x90\x80\x80"));  // above U+10FFFF
    CHECK(!IsValidUtf8("\x80"));
    CHECK(TruncateUtf8("abc", 5) == "abc");
    CHECK(TruncateUtf8("ab\xE2\x98\x85", 4) == "ab");
    CHECK(TruncateUtf8("ab\xE2\x98\x85", 5) == "ab\xE2\x98\x85");
    CHECK(IsNone(OwnerToken{}));
    CHECK(!IsNone(SampleHello().owner_token));
    CHECK(std::string(RefuseReasonName(RefuseReason::kDigest)) == "digest");
  }

  Version2RoundTrips();
  Version2Item9();
  MessengerPlace();
  Version2Item11();
  Version2LateStep();
  Version2Limits();
  Version2Scenes();
  Version3();
  OwnerFlagsMessage();
  Stage4();
  Moves();
  View();
  Scale();
  Ride();
  TurretAim();
  TurretFire();
  Microgame();
  Repeat();
  Stage5();
  Stage6();

  return Finish("online_protocol");
}
