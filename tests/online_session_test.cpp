#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "netplay/fake_network.h"
#include "online/join_code.h"
#include "online/pose_rate.h"
#include "online/session.h"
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
using namespace std::chrono_literals;
using skylanders::netplay::Endpoint;
using skylanders::netplay::FakeNetwork;
using skylanders::netplay::Lane;
using skylanders::netplay::LinkConditions;

namespace {

constexpr Endpoint kServerEp{0x0A000001, 7000};  // 10.0.0.1:7000 on the fake network

BuildDigest Digest(uint8_t seed) {
  BuildDigest d{};
  for (size_t i = 0; i < d.size(); ++i) d[i] = uint8_t(seed + i);
  return d;
}

OwnerToken Token(uint8_t seed) {
  OwnerToken t{};
  for (size_t i = 0; i < t.size(); ++i) t[i] = uint8_t(seed * 3 + i + 1);
  return t;
}

ServerSettings Settings() {
  ServerSettings s;
  s.hz = 60;
  s.build_digest = Digest(1);
  s.owner_token = Token(7);
  s.session_id = 0x5F0A1B2C;
  return s;
}

Hello MakeHello(std::string name, bool owner = false, uint8_t digest = 1) {
  Hello h;
  h.build_digest = Digest(digest);
  h.figure_id = 3;
  h.figure_variant = 0x1801;
  h.name = std::move(name);
  if (owner) h.owner_token = Token(7);
  return h;
}

struct Client {
  std::unique_ptr<ClientSession> session = std::make_unique<ClientSession>();
  std::vector<ClientEvent> events;
  bool paused = false;

  size_t Count(ClientEvent::Type t) const {
    return size_t(std::count_if(events.begin(), events.end(),
                                [&](const ClientEvent& e) { return e.type == t; }));
  }
  const ClientEvent* Last(ClientEvent::Type t) const {
    for (auto it = events.rbegin(); it != events.rend(); ++it) {
      if (it->type == t) return &*it;
    }
    return nullptr;
  }
};

// A server and its clients on one fake network, pumped in 5 ms steps of fake time. The network
// is declared first, so it outlives the sockets the sessions hold.
struct World {
  explicit World(uint64_t seed) : net(seed) {}

  FakeNetwork net;
  ServerSession server;
  std::vector<ServerEvent> server_events;
  bool server_paused = false;
  std::vector<std::unique_ptr<Client>> clients;
  uint32_t next_address = 0x0A000010;
  // The server's game thread: it answers each kEvaluateRequest on its next frame (here, right after
  // the Pump that reported it) with `verdict`, and drops one whose generation is no longer current
  // or that comes while End session's drain is on, as the game must.
  bool game = true;
  RefusalReason verdict = RefusalReason::kNone;
  uint32_t applied = 0;
  // The server's pose step, as the game's session_host takes each kPlayerPose: S's rate check when
  // `rate` is set (records_players; without it every pose is accepted), then, for an accepted pose
  // only, AcceptPose and the backend bridge's Server::OnPrecondition (recorded in `preconditions`).
  std::unique_ptr<PoseRateCheck> rate;
  std::vector<std::pair<uint16_t, uint32_t>> preconditions;

  void HostPose(const ServerEvent& e) {
    if (rate && rate->Check(e.peer_id, e.pose.generation, e.pose.pose_sequence, e.pose.position, e.pose.teleports,
                            net.Now()) == PoseRateCheck::Verdict::kTooFast) {
      return;  // dropped: neither request table sees it
    }
    server.AcceptPose(e.peer_id, e.pose);
    preconditions.emplace_back(e.peer_id, e.pose.pose_sequence);
  }

  bool StartServer(const ServerSettings& s) { return server.Start(net.Bind(kServerEp), s, net.Now()); }

  Client& Connect(const Hello& h) {
    auto c = std::make_unique<Client>();
    CHECK(c->session->Connect(net.Bind(next_address++, 0), kServerEp, h, net.Now()));
    clients.push_back(std::move(c));
    return *clients.back();
  }

  void Step(std::chrono::milliseconds d = 5ms) {
    if (!server_paused) {
      server.Pump(net.Now());
      ServerEvent e;
      std::vector<ServerEvent> evaluate;
      while (server.PollEvent(e)) {
        if (e.type == ServerEvent::Type::kEvaluateRequest) evaluate.push_back(e);
        if (e.type == ServerEvent::Type::kPlayerPose) HostPose(e);
        server_events.push_back(e);
      }
      for (const ServerEvent& x : evaluate) {
        if (!game || x.generation != server.Generation() || server.Closing()) continue;
        EvaluationResult r;
        r.reason = verdict;
        if (verdict == RefusalReason::kNone) r.applied_sequence = ++applied;
        server.SubmitEvaluation(x.request.key, r, net.Now());
      }
    }
    for (auto& c : clients) {
      if (c->paused) continue;
      c->session->Pump(net.Now());
      ClientEvent e;
      while (c->session->PollEvent(e)) c->events.push_back(e);
    }
    net.Advance(d);
  }

  template <class F>
  bool RunUntil(F done, std::chrono::milliseconds limit = 5000ms) {
    const auto end = net.Now() + limit;
    while (net.Now() < end) {
      Step();
      if (done()) return true;
    }
    return done();
  }
  void Run(std::chrono::milliseconds d) {
    RunUntil([] { return false; }, d);
  }

  size_t Count(ServerEvent::Type t) const {
    return size_t(std::count_if(server_events.begin(), server_events.end(),
                                [&](const ServerEvent& e) { return e.type == t; }));
  }
  const HelloGate* Gate() const { return server.Gate(); }
  const ServerEvent* Last(ServerEvent::Type t) const {
    for (auto it = server_events.rbegin(); it != server_events.rend(); ++it) {
      if (it->type == t) return &*it;
    }
    return nullptr;
  }
};

using SE = ServerEvent::Type;
using CE = ClientEvent::Type;

bool Pending(const WorldDecision& d) { return d.outcome == DecisionOutcome::kPending && !d.final; }

void FakeNetworkSession() {
  World w(2026);
  LinkConditions c;
  c.loss_percent = 10;
  c.duplicate_percent = 5;
  c.reorder_percent = 10;
  c.reorder_ms = 15;
  c.delay_ms = 10;
  c.jitter_ms = 5;
  w.net.SetDefault(c);
  if (!w.StartServer(Settings())) {
    CHECK(false);
    return;
  }
  CHECK(w.server.Running());
  CHECK(w.server.Port() == 7000);
  // Stage 8: the code is v2 (with the session's secret, drawn at Start even with the gate off).
  const JoinCodeResult code = DecodeJoinCodeV2(w.server.JoinCode());
  CHECK(code.status == JoinCodeStatus::kOk && code.target.server == kServerEp);
  CHECK(code.target.secret != 0 && code.target.secret == w.server.JoinSecret());

  // Handshake: the owner gets 1, the others 2 and 3, in the order they join.
  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return b.session->Connected(); }));
  // 2026-11-22: a third player with the second one's name is told apart ("Bee 2").
  Client& cc = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return cc.session->Connected(); }));
  CHECK(owner.session->PeerId() == 1 && owner.session->IsOwner());
  CHECK(b.session->PeerId() == 2 && !b.session->IsOwner());
  CHECK(cc.session->PeerId() == 3);
  CHECK(owner.session->SessionId() == Settings().session_id);
  CHECK(w.Count(SE::kPeerJoined) == 3);
  const ServerEvent* joined = w.Last(SE::kPeerJoined);
  CHECK(joined && joined->peer_id == 3 && joined->name == "Bee 2" && !joined->owner &&
        joined->figure_variant == 0x1801);
  CHECK(w.server_events[0].owner && w.server_events[0].peer_id == 1);
  const ClientEvent* connected = owner.Last(CE::kConnected);
  CHECK(connected && connected->peer_id == 1 && connected->generation == 0 && connected->zone.empty());
  CHECK(w.server.PeerCount() == 3);
  // Everyone ends up with the same list of three.
  CHECK(w.RunUntil([&] {
    for (Client* x : {&owner, &b, &cc}) {
      if (x->session->Players().size() != 3) return false;
    }
    return true;
  }));
  CHECK(cc.session->Players()[0].name == "Owner" && cc.session->Players()[2].peer_id == 3);
  CHECK(cc.session->Players()[1].name == "Bee" && cc.session->Players()[2].name == "Bee 2");

  // Refusals: another build, another protocol version, a wrong owner token.
  Client& d = w.Connect(MakeHello("Dee", false, 9));
  CHECK(w.RunUntil([&] { return d.session->State() == ClientState::kRefused; }));
  CHECK(d.Last(CE::kRefused) && d.Last(CE::kRefused)->refuse_reason == RefuseReason::kDigest);
  CHECK(w.Last(SE::kRefusalSent) && w.Last(SE::kRefusalSent)->refuse_reason == RefuseReason::kDigest &&
        w.Last(SE::kRefusalSent)->name == "Dee");
  Hello old = MakeHello("Old");
  old.protocol_version = kProtocolVersion + 1;
  Client& v = w.Connect(old);
  CHECK(w.RunUntil([&] { return v.session->State() == ClientState::kRefused; }));
  CHECK(v.Last(CE::kRefused) && v.Last(CE::kRefused)->refuse_reason == RefuseReason::kVersion);
  Hello thief = MakeHello("Thief");
  thief.owner_token = Token(8);
  Client& t = w.Connect(thief);
  CHECK(w.RunUntil([&] { return t.session->State() == ClientState::kRefused; }));
  CHECK(t.Last(CE::kRefused) && t.Last(CE::kRefused)->refuse_reason == RefuseReason::kNotOwner);
  CHECK(w.server.PeerCount() == 3);
  CHECK(w.Count(SE::kRefusalSent) == 3);

  // A fourth client gets 4; a fifth is refused as full; the fourth leaves again.
  Client& e = w.Connect(MakeHello("Eee"));
  CHECK(w.RunUntil([&] { return e.session->Connected(); }));
  CHECK(e.session->PeerId() == 4);
  Client& f = w.Connect(MakeHello("Eff"));
  CHECK(w.RunUntil([&] { return f.session->State() == ClientState::kRefused; }));
  CHECK(f.Last(CE::kRefused) && f.Last(CE::kRefused)->refuse_reason == RefuseReason::kFull);
  e.session->Disconnect(w.net.Now());
  CHECK(w.RunUntil([&] { return e.session->State() == ClientState::kDisconnected; }));
  CHECK(e.Last(CE::kDisconnected) &&
        e.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kLocal);
  CHECK(w.RunUntil([&] { return w.server.PeerCount() == 3; }));
  CHECK(w.Last(SE::kPeerLeft) && w.Last(SE::kPeerLeft)->peer_id == 4 &&
        w.Last(SE::kPeerLeft)->leave_reason == LeaveReason::kBye);

  // The owner's level request opens barrier 1; it releases only after the server and all three
  // clients report loaded.
  CHECK(!b.session->SendLevelRequest("levels/nope", w.net.Now()));  // owner only
  CHECK(owner.session->SendLevelRequest("levels/zone_a", w.net.Now()));
  CHECK(w.RunUntil([&] { return w.Count(SE::kLevelRequest) == 1; }));
  const ServerEvent* request = w.Last(SE::kLevelRequest);
  CHECK(request && request->zone == "levels/zone_a" && request->generation == 1 && request->peer_id == 1);
  CHECK(w.server.BarrierOpen() && w.server.Generation() == 1);
  CHECK(w.RunUntil([&] {
    return owner.Count(CE::kLevelLoad) == 1 && b.Count(CE::kLevelLoad) == 1 &&
           cc.Count(CE::kLevelLoad) == 1;
  }));
  CHECK(b.Last(CE::kLevelLoad)->zone == "levels/zone_a" && b.Last(CE::kLevelLoad)->generation == 1);
  w.server.MarkServerLoaded(1, w.net.Now());
  CHECK(owner.session->SendLevelLoaded(1, w.net.Now()));
  CHECK(b.session->SendLevelLoaded(1, w.net.Now()));
  w.Run(500ms);
  CHECK(w.server.BarrierOpen());
  CHECK(w.server.BarrierWaitingFor() == std::vector<uint16_t>{3});
  CHECK(w.Count(SE::kBarrierReleased) == 0);
  CHECK(cc.session->SendLevelLoaded(1, w.net.Now()));
  CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 1; }));
  CHECK(!w.server.BarrierOpen());
  const ServerEvent* released = w.Last(SE::kBarrierReleased);
  CHECK(released && released->generation == 1 && released->tick > 0);
  CHECK(w.RunUntil([&] {
    return owner.Count(CE::kBarrierGo) == 1 && b.Count(CE::kBarrierGo) == 1 &&
           cc.Count(CE::kBarrierGo) == 1;
  }));
  CHECK(cc.Last(CE::kBarrierGo)->generation == 1 && cc.Last(CE::kBarrierGo)->tick == released->tick);

  // Barrier 2 (the server's own request): a client that leaves mid-barrier does not block it.
  const uint32_t g2 = w.server.RequestLevel("levels/zone_b", w.net.Now());
  CHECK(g2 == 2);
  CHECK(w.RunUntil([&] { return cc.Count(CE::kLevelLoad) == 2; }));
  w.server.MarkServerLoaded(2, w.net.Now());
  owner.session->SendLevelLoaded(2, w.net.Now());
  b.session->SendLevelLoaded(2, w.net.Now());
  w.Run(500ms);
  CHECK(w.server.BarrierOpen());
  cc.session->Disconnect(w.net.Now());
  CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 2; }));
  CHECK(w.Last(SE::kBarrierReleased)->generation == 2);
  CHECK(w.Last(SE::kPeerLeft)->peer_id == 3);
  CHECK(w.RunUntil([&] { return b.Count(CE::kBarrierGo) == 2; }));

  // A client that joins while barrier 3 is open (batch 17): its Welcome names no level, the open
  // barrier's LevelLoad follows, and the barrier waits for it too.
  const uint32_t g3 = w.server.RequestLevel("levels/zone_c", w.net.Now());
  Client& g = w.Connect(MakeHello("Gee"));
  CHECK(w.RunUntil([&] { return g.session->Connected(); }));
  CHECK(g.session->PeerId() == 3);  // the lowest free one
  CHECK(g.Last(CE::kConnected)->generation == 0 && g.Last(CE::kConnected)->zone.empty());
  CHECK(w.RunUntil([&] { return g.Count(CE::kLevelLoad) == 1; }));
  CHECK(g.Last(CE::kLevelLoad)->generation == g3 && g.Last(CE::kLevelLoad)->zone == "levels/zone_c");
  CHECK(g.session->Zone() == "levels/zone_c");
  CHECK(w.server.BarrierWaitingFor() == (std::vector<uint16_t>{1, 2, 3}));
  w.server.MarkServerLoaded(g3, w.net.Now());
  owner.session->SendLevelLoaded(g3, w.net.Now());
  b.session->SendLevelLoaded(g3, w.net.Now());
  w.Run(500ms);
  CHECK(w.server.BarrierOpen() && w.server.BarrierWaitingFor() == (std::vector<uint16_t>{3}));
  CHECK(g.session->SendLevelLoaded(g3, w.net.Now()));
  CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 3; }));
  CHECK(w.RunUntil([&] { return g.Count(CE::kBarrierGo) == 1; }));
  CHECK(w.Count(SE::kBarrierWaitEnded) == 0);
  // A stale LevelLoaded changes nothing.
  CHECK(g.session->SendLevelLoaded(1, w.net.Now()));
  w.Run(200ms);
  CHECK(w.Count(SE::kBarrierReleased) == 3);

  // The tick: after a few pings the owner's estimate is within a couple of ticks of the server.
  w.Run(5000ms);
  const auto& est = owner.session->TickEstimator();
  CHECK(est.HasEstimate() && est.Accepted() >= 3);
  const double off = est.EstimateTicks(w.net.Now()) - double(w.server.Tick(w.net.Now()));
  std::printf("fake network: owner's tick estimate off by %.2f ticks (error estimate %.2f), rtt %lld us\n",
              off, est.ErrorTicks(), (long long)owner.session->Rtt().count());
  CHECK(off > -2.0 && off < 2.0);

  // Timeout: B goes silent (its game hangs) and is dropped 10 s after the last datagram the server
  // had from it (B pings once a second, so that is up to a second or two before it went silent),
  // not before.
  b.paused = true;
  w.Run(100ms);  // what B sent last has landed
  auto b_info = [&] {
    for (const PeerInfo& p : w.server.Peers()) {
      if (p.peer_id == 2) return p;
    }
    return PeerInfo{};
  };
  const PeerInfo silent = b_info();
  CHECK(silent.peer_id == 2 && silent.name == "Bee");
  const auto last_heard = silent.last_receive;
  CHECK(w.net.Now() - last_heard < 2500ms);
  CHECK(w.RunUntil([&] { return w.net.Now() >= last_heard + 9900ms; }, 11000ms));
  CHECK(w.server.PeerCount() == 3);
  CHECK(w.RunUntil([&] { return w.server.PeerCount() == 2; }, 1000ms));
  const auto took = w.net.Now() - last_heard;
  CHECK(took > 10s && took <= 10010ms);
  CHECK(w.Last(SE::kPeerLeft)->peer_id == 2 &&
        w.Last(SE::kPeerLeft)->leave_reason == LeaveReason::kTimeout);
  // B comes back: the server no longer knows it, so B times out too.
  b.paused = false;
  CHECK(w.RunUntil([&] { return b.session->State() == ClientState::kDisconnected; }, 12000ms));
  CHECK(b.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kTimeout);

  // The owner connects again from another address: the new one is the owner, the old one is told
  // Bye.
  Client& owner2 = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner2.session->Connected(); }));
  CHECK(owner2.session->PeerId() == 1);
  CHECK(w.RunUntil([&] { return owner.session->State() == ClientState::kDisconnected; }));
  CHECK(owner.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye);
  CHECK(owner.Last(CE::kDisconnected)->bye_reason == ByeReason::kReplaced);
  bool replaced = false;
  for (const ServerEvent& x : w.server_events) {
    replaced |= x.type == SE::kPeerLeft && x.peer_id == 1 && x.leave_reason == LeaveReason::kReplaced;
  }
  CHECK(replaced);

  // The server hangs: its clients time out.
  w.server_paused = true;
  CHECK(w.RunUntil([&] {
    return owner2.session->State() == ClientState::kDisconnected &&
           g.session->State() == ClientState::kDisconnected;
  }, 11000ms));
  CHECK(g.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kTimeout);
}

void FakeNetworkStopAndQuiet() {
  World w(5);
  CHECK(w.StartServer(Settings()));
  Client& a = w.Connect(MakeHello("A", true));
  CHECK(w.RunUntil([&] { return a.session->Connected(); }));
  // Nothing happens on a quiet session for a minute: pings keep it alive.
  w.Run(60000ms);
  CHECK(a.session->Connected() && w.server.PeerCount() == 1);
  // A connect to nobody times out after 10 s.
  Client& lost = *w.clients.emplace_back(std::make_unique<Client>());
  CHECK(lost.session->Connect(w.net.Bind(0x0A0000F0, 0), Endpoint{0x0A0000FE, 1}, MakeHello("L"),
                              w.net.Now()));
  CHECK(w.RunUntil([&] { return lost.session->State() == ClientState::kDisconnected; }, 11000ms));
  CHECK(lost.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kTimeout);
  // Stop says Bye: the session ended (stage 8's notice).
  w.server.Stop();
  CHECK(!w.server.Running());
  CHECK(w.RunUntil([&] { return a.session->State() == ClientState::kDisconnected; }, 1000ms));
  CHECK(a.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye);
  CHECK(a.Last(CE::kDisconnected)->bye_reason == ByeReason::kEnded);
}

// Batch 17 (search 11, Astra F2): a client welcomed while a barrier is open is waited for at most
// kAdmittedLoadWait: past it the barrier goes without it (kBarrierWaitEnded), it gets the go too, and
// its late LevelLoaded changes nothing.
void FakeNetworkBarrierAdmitBound() {
  World w(17);
  CHECK(w.StartServer(Settings()));
  Client& a = w.Connect(MakeHello("A", true));
  CHECK(w.RunUntil([&] { return a.session->Connected(); }));
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return a.Count(CE::kLevelLoad) == 1; }));
  const auto joined = w.net.Now();
  Client& slow = w.Connect(MakeHello("Slow"));
  CHECK(w.RunUntil([&] { return slow.Count(CE::kLevelLoad) == 1; }));
  CHECK(slow.Last(CE::kConnected)->generation == 0);
  w.server.MarkServerLoaded(g1, w.net.Now());
  a.session->SendLevelLoaded(g1, w.net.Now());
  w.Run(1000ms);
  CHECK(w.server.BarrierOpen() && w.server.BarrierWaitingFor() == (std::vector<uint16_t>{2}));
  const auto bound = std::chrono::duration_cast<std::chrono::milliseconds>(kAdmittedLoadWait);
  CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 1; }, bound + 1000ms));
  CHECK(w.net.Now() - joined >= kAdmittedLoadWait);
  CHECK(w.Count(SE::kBarrierWaitEnded) == 1);
  CHECK(w.Last(SE::kBarrierWaitEnded)->peer_id == 2 && w.Last(SE::kBarrierWaitEnded)->generation == g1);
  CHECK(w.RunUntil([&] { return a.Count(CE::kBarrierGo) == 1 && slow.Count(CE::kBarrierGo) == 1; }));
  CHECK(slow.session->Connected());
  CHECK(slow.session->SendLevelLoaded(g1, w.net.Now()));
  w.Run(200ms);
  CHECK(w.Count(SE::kBarrierReleased) == 1 && w.Count(SE::kBarrierWaitEnded) == 1);
}

// Batch 17 review r1 (Opus R10, Astra R4): an admitted client that loads before the others is not waited for again
// (its bound ends with no event); one that leaves lets the barrier go; an owner replaced while the barrier waits only
// for it is waited for again under its new connection.
void FakeNetworkBarrierAdmitPaths() {
  const auto bound = std::chrono::duration_cast<std::chrono::milliseconds>(kAdmittedLoadWait);
  {
    World w(18);
    CHECK(w.StartServer(Settings()));
    Client& a = w.Connect(MakeHello("A", true));
    CHECK(w.RunUntil([&] { return a.session->Connected(); }));
    const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
    CHECK(w.RunUntil([&] { return a.Count(CE::kLevelLoad) == 1; }));
    Client& quick = w.Connect(MakeHello("Quick"));
    CHECK(w.RunUntil([&] { return quick.Count(CE::kLevelLoad) == 1; }));
    CHECK(quick.session->SendLevelLoaded(g1, w.net.Now()));
    CHECK(w.RunUntil([&] { return w.server.BarrierWaitingFor() == (std::vector<uint16_t>{1}); }));
    CHECK(a.session->SendLevelLoaded(g1, w.net.Now()));
    w.server.MarkServerLoaded(g1, w.net.Now());
    CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 1; }));
    w.Run(bound + 1000ms);
    CHECK(w.Count(SE::kBarrierWaitEnded) == 0 && w.Count(SE::kBarrierReleased) == 1);
  }
  {
    World w(19);
    CHECK(w.StartServer(Settings()));
    Client& a = w.Connect(MakeHello("A", true));
    CHECK(w.RunUntil([&] { return a.session->Connected(); }));
    const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
    CHECK(w.RunUntil([&] { return a.Count(CE::kLevelLoad) == 1; }));
    Client& leaver = w.Connect(MakeHello("Leaver"));
    CHECK(w.RunUntil([&] { return leaver.Count(CE::kLevelLoad) == 1; }));
    CHECK(a.session->SendLevelLoaded(g1, w.net.Now()));
    w.server.MarkServerLoaded(g1, w.net.Now());
    CHECK(w.RunUntil([&] { return w.server.BarrierWaitingFor() == (std::vector<uint16_t>{2}); }));
    CHECK(w.server.BarrierOpen());
    leaver.session->Disconnect(w.net.Now());
    CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 1; }));
    CHECK(w.RunUntil([&] { return a.Count(CE::kBarrierGo) == 1; }));
    w.Run(bound + 1000ms);
    CHECK(w.Count(SE::kBarrierWaitEnded) == 0 && w.Count(SE::kBarrierReleased) == 1);
  }
  {
    World w(20);
    CHECK(w.StartServer(Settings()));
    Client& a = w.Connect(MakeHello("A", true));
    CHECK(w.RunUntil([&] { return a.session->Connected(); }));
    const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
    CHECK(w.RunUntil([&] { return a.Count(CE::kLevelLoad) == 1; }));
    Client& b = w.Connect(MakeHello("B"));
    CHECK(w.RunUntil([&] { return b.Count(CE::kLevelLoad) == 1; }));
    CHECK(b.session->SendLevelLoaded(g1, w.net.Now()));
    w.server.MarkServerLoaded(g1, w.net.Now());
    CHECK(w.RunUntil([&] { return w.server.BarrierWaitingFor() == (std::vector<uint16_t>{1}); }));
    // The owner's game comes back on a new connection while the barrier waits only for it.
    Client& a2 = w.Connect(MakeHello("A", true));
    CHECK(w.RunUntil([&] { return a2.Count(CE::kLevelLoad) == 1; }));
    CHECK(a2.session->PeerId() == 1 && a2.Last(CE::kConnected)->generation == 0);
    CHECK(w.server.BarrierOpen() && w.server.BarrierWaitingFor() == (std::vector<uint16_t>{1}));
    CHECK(w.Count(SE::kBarrierReleased) == 0);
    CHECK(a2.session->SendLevelLoaded(g1, w.net.Now()));
    CHECK(w.RunUntil([&] { return w.Count(SE::kBarrierReleased) == 1; }));
    CHECK(w.RunUntil([&] { return a2.Count(CE::kBarrierGo) == 1 && b.Count(CE::kBarrierGo) == 1; }));
  }
}

// 5000 empty datagrams (what a socket delivers for one too long to take, or an error report) from
// 5000 addresses: one Pump takes exactly kMaxReceivePerPump of them and opens no connection; a
// real client still gets in afterwards.
void FakeNetworkReceiveBudget() {
  World w(11);
  CHECK(w.StartServer(Settings()));
  constexpr size_t kFlood = 5000;
  for (uint32_t i = 0; i < kFlood; ++i) {
    auto s = w.net.Bind(0x0B000000 + i, 4000);
    CHECK(s && s->Send(kServerEp, {}));
  }
  CHECK(w.net.InFlight(kServerEp) == kFlood);
  const uint64_t delivered = w.net.Stats().delivered;
  w.server.Pump(w.net.Now());
  CHECK(w.net.Stats().delivered - delivered == uint64_t(kMaxReceivePerPump));
  CHECK(w.net.InFlight(kServerEp) == kFlood - size_t(kMaxReceivePerPump));
  CHECK(w.server.ConnectionCount() == 0);
  w.server.Pump(w.net.Now());
  CHECK(w.net.InFlight(kServerEp) == 0);
  ServerEvent none;
  CHECK(w.server.ConnectionCount() == 0 && !w.server.PollEvent(none));
  Client& a = w.Connect(MakeHello("A", true));
  CHECK(w.RunUntil([&] { return a.session->Connected(); }));
  CHECK(w.server.PeerCount() == 1 && w.server.ConnectionCount() == 1);
}

// 200 addresses send Hellos the server refuses at once (another protocol version). A refused
// connection lingers kCloseLinger, so it counts against kMaxUnadmitted: the server never holds more
// than kMaxClients + kMaxUnadmitted connections, refuses at most kMaxUnadmitted per linger, keeps
// the owner, and lets real clients in once the flood stops; a full session still says kFull.
void FakeNetworkHelloFlood() {
  World w(77);
  CHECK(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  const size_t refusals_before = w.Count(SE::kRefusalSent);

  Hello bad = MakeHello("Flood");
  bad.protocol_version = kProtocolVersion + 1;
  std::vector<Client*> flood;
  for (int i = 0; i < 200; ++i) flood.push_back(&w.Connect(bad));
  const size_t cap = size_t(kMaxClients) + kMaxUnadmitted;
  const auto start = w.net.Now();
  bool bounded = true;
  size_t most = 0;
  size_t early = 0;  // refusals in the first 100 ms
  while (w.net.Now() < start + 3s) {
    w.Step();
    bounded &= w.server.ConnectionCount() <= cap;
    most = std::max(most, w.server.ConnectionCount());
    if (w.net.Now() <= start + 100ms) early = w.Count(SE::kRefusalSent) - refusals_before;
  }
  const size_t refused = w.Count(SE::kRefusalSent) - refusals_before;
  std::printf("hello flood: at most %zu connections, %zu refusals in 100 ms, %zu in 3 s\n", most,
              early, refused);
  CHECK(bounded);
  CHECK(early >= 1 && early <= kMaxUnadmitted);
  // Two waves at most in 3 s: the first at once, the next when it has lingered kCloseLinger.
  CHECK(refused <= 2 * kMaxUnadmitted);
  CHECK(owner.session->Connected() && w.server.PeerCount() == 1);
  CHECK(w.Count(SE::kPeerLeft) == 0);

  // The flood stops: a good client is welcomed within kPeerTimeout, then two more fill the session
  // and a fifth is refused as full.
  for (Client* c : flood) c->paused = true;
  Client& good = w.Connect(MakeHello("Good"));
  CHECK(w.RunUntil([&] { return good.session->Connected(); }, kPeerTimeout));
  CHECK(good.session->PeerId() == 2);
  Client& c3 = w.Connect(MakeHello("Three"));
  Client& c4 = w.Connect(MakeHello("Four"));
  CHECK(w.RunUntil([&] { return c3.session->Connected() && c4.session->Connected(); }));
  CHECK(w.server.PeerCount() == size_t(kMaxClients));
  Client& fifth = w.Connect(MakeHello("Five"));
  CHECK(w.RunUntil([&] { return fifth.session->State() == ClientState::kRefused; }));
  CHECK(fifth.Last(CE::kRefused) && fifth.Last(CE::kRefused)->refuse_reason == RefuseReason::kFull);
  CHECK(owner.session->Connected() && w.server.ConnectionCount() <= cap);
}

// Stage 4 item 2 (Opus 4 B6): a synthetic Hello is welcomed only with allow_synthetic on and from
// a loopback address; from another address it is refused kOther even with the setting on. A plain
// Hello from another address is unaffected.
void FakeNetworkSyntheticHello() {
  Hello synthetic = MakeHello("Synthetic");
  synthetic.flags = kHelloSynthetic;
  const auto join = [](World& w, uint32_t address, const Hello& h) -> Client& {
    auto c = std::make_unique<Client>();
    CHECK(c->session->Connect(w.net.Bind(address, 0), kServerEp, h, w.net.Now()));
    w.clients.push_back(std::move(c));
    return *w.clients.back();
  };
  {
    World w(31);
    ServerSettings s = Settings();
    s.allow_synthetic = true;
    CHECK(w.StartServer(s));
    Client& lan = join(w, 0x0A000020, synthetic);  // 10.0.0.32: not this machine
    CHECK(w.RunUntil([&] { return lan.session->State() == ClientState::kRefused; }));
    REQUIRE_OR_RETURN_VOID(lan.Last(CE::kRefused) != nullptr);
    CHECK(lan.Last(CE::kRefused)->refuse_reason == RefuseReason::kOther);
    CHECK(lan.Last(CE::kRefused)->text == "synthetic peers only on loopback");
    CHECK(w.Count(SE::kPeerJoined) == 0);
    Client& local = join(w, 0x7F000002, synthetic);  // 127.0.0.2
    CHECK(w.RunUntil([&] { return local.session->Connected(); }));
    REQUIRE_OR_RETURN_VOID(w.Last(SE::kPeerJoined) != nullptr);
    CHECK(w.Last(SE::kPeerJoined)->synthetic && w.server.PeerCount() == 1);
    Client& plain = join(w, 0x0A000021, MakeHello("Plain"));
    CHECK(w.RunUntil([&] { return plain.session->Connected(); }));
    CHECK(!w.Last(SE::kPeerJoined)->synthetic && w.server.PeerCount() == 2);
  }
  {
    // The setting off: refused from loopback too.
    World w(32);
    CHECK(w.StartServer(Settings()));
    Client& local = join(w, 0x7F000002, synthetic);
    CHECK(w.RunUntil([&] { return local.session->State() == ClientState::kRefused; }));
    REQUIRE_OR_RETURN_VOID(local.Last(CE::kRefused) != nullptr);
    CHECK(local.Last(CE::kRefused)->text == "synthetic peers are off");
    CHECK(w.server.PeerCount() == 0);
  }
}

// ---------------------------------------------------------------------------------------------
// Version 2: requests through ServerSession's request table, on a lossy, reordering fake network
// (docs/online-1B.md section 2, "The request state machine"; requests.h has the table's own
// cell-by-cell tests).

EntityRef TestTrigger(uint32_t generation) {
  return WorldRef(generation, 2394, NameHash("JumpHint_Trigger"), NameHash("CTrigger"));
}

WorldRequest EnterRequest(uint32_t generation, uint32_t enter_sequence, uint32_t pose) {
  WorldRequest r;
  r.key = TriggerRequestKey(0, generation, TestTrigger(generation), TriggerEvent::kEnter, enter_sequence);
  r.subject = SelfRef(generation);
  r.event_bits = 0x21;
  r.pose_sequence = pose;
  return r;
}

// The client's view of a key: every decision for it, and where each sits in its events.
std::vector<std::pair<size_t, WorldDecision>> DecisionsFor(const Client& c, const RequestKey& key) {
  std::vector<std::pair<size_t, WorldDecision>> out;
  for (size_t i = 0; i < c.events.size(); ++i) {
    const ClientEvent& e = c.events[i];
    if (e.type == CE::kWorldDecision && e.decision.key == key) out.emplace_back(i, e.decision);
  }
  return out;
}

size_t IndexOf(const Client& c, CE type, uint32_t generation) {
  for (size_t i = 0; i < c.events.size(); ++i) {
    if (c.events[i].type == type && c.events[i].generation == generation) return i;
  }
  return c.events.size();
}

void FakeNetworkRequests() {
  World w(1234);
  LinkConditions c;
  c.loss_percent = 10;
  c.duplicate_percent = 5;
  c.reorder_percent = 10;
  c.reorder_ms = 15;
  c.delay_ms = 10;
  c.jitter_ms = 5;
  w.net.SetDefault(c);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return b.session->Connected(); }));
  const uint16_t bee = b.session->PeerId();
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Generation() == g1 && owner.session->Generation() == g1; }));

  auto keyed = [&](WorldRequest r) {
    r.key.peer = bee;  // what the client and the server set it to
    return r.key;
  };
  auto server_count = [&](SE type, const RequestKey& key) {
    return size_t(std::count_if(w.server_events.begin(), w.server_events.end(), [&](const ServerEvent& e) {
      return e.type == type && e.request.key == key;
    }));
  };

  // A request that arrives before its pose: pending; applied once the pose comes (the fast lane
  // loses some poses, so the client keeps sending the same one, as its 20 Hz stream would).
  const WorldRequest first = EnterRequest(g1, 1, 1);
  const RequestKey first_key = keyed(first);
  CHECK(b.session->SendWorldRequest(first, w.net.Now()));
  CHECK(w.RunUntil([&] { return server_count(SE::kRequestReceived, first_key) == 1; }));
  PlayerPose pose;
  pose.pose_sequence = 1;
  pose.generation = g1;
  pose.figure.figure_id = 3;
  CHECK(w.RunUntil([&] {
    b.session->SendPlayerPose(pose, w.net.Now());
    return DecisionsFor(b, first_key).size() >= 2;
  }));
  auto ds = DecisionsFor(b, first_key);
  REQUIRE_OR_RETURN_VOID(ds.size() == 2);
  CHECK(Pending(ds[0].second));
  CHECK(ds[1].second.outcome == DecisionOutcome::kApplied && ds[1].second.final &&
        ds[1].second.applied_sequence == w.applied);
  CHECK(server_count(SE::kEvaluateRequest, first_key) == 1);
  CHECK(w.Count(SE::kPlayerPose) == 1);  // the same pose again is dropped
  CHECK(w.Last(SE::kPlayerPose)->pose == pose && w.Last(SE::kPlayerPose)->peer_id == bee);
  // The server set the key's peer: a client cannot speak for another.
  CHECK(w.Last(SE::kRequestReceived)->request.key.peer == bee);

  // A retryable refusal, a resend with the same key that applies, and a retry of the applied key
  // answered from the cache: one apply. Each evaluation is answered `pending` first; the second
  // resend lands while the first is evaluating (a cached `pending`) or after it applied (a cached
  // `applied`), whichever the network made it.
  w.verdict = RefusalReason::kTooFar;
  const WorldRequest second = EnterRequest(g1, 2, 1);
  const RequestKey second_key = keyed(second);
  CHECK(b.session->SendWorldRequest(second, w.net.Now()));
  CHECK(w.RunUntil([&] { return DecisionsFor(b, second_key).size() == 2; }));
  ds = DecisionsFor(b, second_key);
  CHECK(Pending(ds[0].second));
  CHECK(ds[1].second.outcome == DecisionOutcome::kRefused && ds[1].second.reason == RefusalReason::kTooFar &&
        !ds[1].second.final);
  w.verdict = RefusalReason::kNone;
  CHECK(b.session->SendWorldRequest(second, w.net.Now()));
  CHECK(b.session->SendWorldRequest(second, w.net.Now()));
  CHECK(w.RunUntil([&] { return DecisionsFor(b, second_key).size() == 5; }));
  w.Run(200ms);
  ds = DecisionsFor(b, second_key);
  REQUIRE_OR_RETURN_VOID(ds.size() == 5);
  CHECK(Pending(ds[2].second) && !ds[2].second.cached);
  WorldDecision applied_second;
  int applied_count = 0;
  for (size_t i = 3; i < ds.size(); ++i) {
    const WorldDecision& d = ds[i].second;
    if (d.outcome == DecisionOutcome::kApplied && !d.cached) {
      applied_second = d;
      ++applied_count;
    }
  }
  CHECK(applied_count == 1);
  // The cached one repeats the decision before it.
  const WorldDecision& extra = ds[3].second.cached ? ds[3].second : ds[4].second;
  WorldDecision repeat = ds[3].second.cached ? ds[2].second : ds[3].second;
  repeat.cached = true;
  CHECK(extra.cached && extra == repeat);
  CHECK(server_count(SE::kEvaluateRequest, second_key) == 2);

  // The applied steps go to every client; a level end and a reaction to the one named.
  AppliedStep step;
  step.key = second_key;
  step.applied_sequence = applied_second.applied_sequence;
  AppliedStepEntry entry;
  entry.kind = StepKind::kTriggerEnter;
  entry.targets = kTargetActivator | kTargetOther;
  entry.trigger = TestTrigger(g1);
  entry.event_bits = 0x21;
  step.steps.push_back(entry);
  CHECK(w.server.SendAppliedStep(step, w.net.Now()));
  CHECK(w.server.SendLevelEnd(owner.session->PeerId(), LevelEnd{g1, NameHash("CLevelEnd"), SelfRef(g1)}, w.net.Now()));
  CHECK(w.server.SendReaction(bee, Reaction{1, g1, WorldRef(g1, 9, 8, 7), ReactionOutcome::kLanded}, w.net.Now()));
  CHECK(!w.server.SendReaction(4, Reaction{}, w.net.Now()));  // nobody is peer 4
  CHECK(w.RunUntil([&] {
    return owner.Count(CE::kAppliedStep) == 1 && b.Count(CE::kAppliedStep) == 1 &&
           owner.Count(CE::kLevelEnd) == 1 && b.Count(CE::kReaction) == 1;
  }));
  CHECK(owner.Last(CE::kAppliedStep)->applied == step && b.Last(CE::kAppliedStep)->applied == step);
  CHECK(b.Count(CE::kLevelEnd) == 0 && owner.Count(CE::kReaction) == 0);
  CHECK(b.Last(CE::kReaction)->reaction.outcome == ReactionOutcome::kLanded);

  // A late step of the owner's key (amendment w) goes to every client, the owner too (it decides
  // there whether the late step is its own), and arrives with its flag.
  AppliedStep late = step;
  late.key.peer = owner.session->PeerId();
  late.late_step = true;
  late.steps.clear();
  AppliedStepEntry late_entry;
  late_entry.kind = StepKind::kTelegram;
  late_entry.targets = kTargetOther;
  late_entry.telegram.messenger = TestTrigger(g1);
  late_entry.telegram.list_owner_hash = NameHash("CMessengerComponent");
  late.steps.push_back(late_entry);
  CHECK(w.server.SendAppliedStep(late, w.net.Now()));
  CHECK(w.RunUntil([&] { return b.Count(CE::kAppliedStep) == 2 && owner.Count(CE::kAppliedStep) == 2; }));
  CHECK(b.Last(CE::kAppliedStep)->applied == late && b.Last(CE::kAppliedStep)->applied.late_step);
  CHECK(owner.Last(CE::kAppliedStep)->applied == late && owner.Last(CE::kAppliedStep)->applied.late_step);

  // A generation change: S's final for a key in retry goes before the new LevelLoad; a first send
  // that was in flight at the change is refused `stale` after it, with one final decision.
  w.verdict = RefusalReason::kTooFar;
  const WorldRequest third = EnterRequest(g1, 3, 1);
  const RequestKey third_key = keyed(third);
  CHECK(b.session->SendWorldRequest(third, w.net.Now()));
  CHECK(w.RunUntil([&] { return DecisionsFor(b, third_key).size() == 2; }));
  const WorldRequest in_flight = EnterRequest(g1, 4, 1);
  const RequestKey in_flight_key = keyed(in_flight);
  CHECK(b.session->SendWorldRequest(in_flight, w.net.Now()));
  const uint32_t g2 = w.server.RequestLevel("levels/zone_b", w.net.Now());  // before it lands
  CHECK(w.RunUntil([&] { return DecisionsFor(b, in_flight_key).size() == 1 && b.Count(CE::kLevelLoad) >= 2; }));
  const auto third_ds = DecisionsFor(b, third_key);
  REQUIRE_OR_RETURN_VOID(third_ds.size() == 3);
  CHECK(third_ds[2].second.final && third_ds[2].second.server_final &&
        third_ds[2].second.reason == RefusalReason::kTooFar);
  const size_t load = IndexOf(b, CE::kLevelLoad, g2);
  CHECK(third_ds[2].first < load);
  const auto stale = DecisionsFor(b, in_flight_key);
  CHECK(stale[0].first > load && stale[0].second.reason == RefusalReason::kStale && stale[0].second.final);
  // The resend the client had in flight for the key in retry: the same final, cached.
  CHECK(b.session->SendWorldRequest(third, w.net.Now()));
  CHECK(w.RunUntil([&] { return DecisionsFor(b, third_key).size() == 4; }));
  CHECK(DecisionsFor(b, third_key)[3].second.cached);

  // The per-lane byte counters, per peer on the server and on each client.
  using skylanders::netplay::Lane;
  for (const PeerInfo& p : w.server.Peers()) {
    CHECK(p.stats.Bytes(Lane::kGameplay).sent > 0);
    CHECK(p.stats.Bytes(Lane::kGameplay).received > 0);
    CHECK(p.stats.Bytes(Lane::kFast).received > 0);  // pings, and B's poses
    CHECK(p.stats.BytesSent() > 0 && p.stats.BytesReceived() > 0);
  }
  const auto b_stats = b.session->Stats();
  CHECK(b_stats.Bytes(Lane::kFast).sent > 0);
  CHECK(b_stats.Bytes(Lane::kGameplay).sent > 0);
  CHECK(b_stats.Bytes(Lane::kGameplay).received > 0);

  // End session: a pending telegram gets S's final `session ended`, then the Bye; nothing more
  // leaves a client after SessionClosing.
  w.verdict = RefusalReason::kNone;
  WorldRequest tele;
  TelegramKey tk;
  tk.messenger = WorldRef(g2, 3846, NameHash("Birdee_A_Flyoff"), NameHash("CEntity"));
  tk.index = 2;
  tele.key = TelegramRequestKey(0, g2, 1, tk);
  tele.subject = SelfRef(g2);
  tele.pose_sequence = 50;  // never sent
  const RequestKey tele_key = keyed(tele);
  CHECK(b.session->SendWorldRequest(tele, w.net.Now()));
  CHECK(w.RunUntil([&] { return DecisionsFor(b, tele_key).size() == 1; }));
  w.server.EndSession(w.net.Now());
  CHECK(w.server.Closing() && !w.server.CloseComplete());
  CHECK(w.RunUntil([&] { return b.session->State() == ClientState::kDisconnected &&
                                owner.session->State() == ClientState::kDisconnected; }));
  CHECK(w.server.CloseComplete());
  const auto tele_ds = DecisionsFor(b, tele_key);
  REQUIRE_OR_RETURN_VOID(tele_ds.size() == 2);
  CHECK(tele_ds[1].second.final && tele_ds[1].second.server_final &&
        tele_ds[1].second.reason == RefusalReason::kSessionEnded);
  const size_t closing = IndexOf(b, CE::kSessionClosing, 0);
  CHECK(closing < tele_ds[1].first);
  CHECK(b.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye);
  CHECK(b.Last(CE::kDisconnected)->bye_reason == ByeReason::kEnded);  // End session's drain
  CHECK(server_count(SE::kEvaluateRequest, tele_key) == 0);
  size_t closed = 0, left_closed = 0;
  for (const ServerEvent& e : w.server_events) {
    closed += e.type == SE::kPeerClosed && !e.gone;
    left_closed += e.type == SE::kPeerLeft && e.leave_reason == LeaveReason::kClosed;
    if (e.type == SE::kDecisionSent) CHECK(e.sent);  // every answer went out
  }
  CHECK(closed == 2 && left_closed == 2);
  CHECK(w.server.PeerCount() == 0);
  CHECK(!b.session->SendWorldRequest(tele, w.net.Now()));
}

// Stage 4 (Sol F1): a pose S's rate check drops meets no pose precondition, neither in the
// session's request table nor in the backend's (the bridge's OnPrecondition). Pose N-1 accepted,
// pose N too fast: a request naming N stays pending until a later pose the check passes.
void FakeNetworkRateDroppedPose() {
  World w(4404);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  w.rate = std::make_unique<PoseRateCheck>(10.0f);  // 10 units per second
  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return b.session->Connected(); }));
  const uint16_t bee = b.session->PeerId();
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Generation() == g1 && owner.session->Generation() == g1; }));

  auto poses_seen = [&](uint32_t seq) {
    return size_t(std::count_if(w.server_events.begin(), w.server_events.end(), [&](const ServerEvent& e) {
      return e.type == SE::kPlayerPose && e.peer_id == bee && e.pose.pose_sequence == seq;
    }));
  };
  auto bridged = [&](uint32_t seq) {
    return std::count(w.preconditions.begin(), w.preconditions.end(), std::pair<uint16_t, uint32_t>{bee, seq});
  };
  auto send_pose = [&](uint32_t seq, float x) {
    PlayerPose pose;
    pose.pose_sequence = seq;
    pose.generation = g1;
    pose.position = {x, 0, 0};
    pose.figure.figure_id = 3;
    CHECK(b.session->SendPlayerPose(pose, w.net.Now()));
    CHECK(w.RunUntil([&] { return poses_seen(seq) == 1; }));
  };

  send_pose(4, 0.0f);    // N-1: the peer's first pose, accepted
  send_pose(5, 100.0f);  // N: 100 units in one pose interval, dropped by the rate check
  CHECK(bridged(4) == 1 && bridged(5) == 0);

  WorldRequest r = EnterRequest(g1, 1, 5);
  CHECK(b.session->SendWorldRequest(r, w.net.Now()));
  r.key.peer = bee;  // what the client and the server set it to
  auto evaluations = [&] {
    return std::count_if(w.server_events.begin(), w.server_events.end(), [&](const ServerEvent& e) {
      return e.type == SE::kEvaluateRequest && e.request.key == r.key;
    });
  };
  CHECK(w.RunUntil([&] { return DecisionsFor(b, r.key).size() == 1; }));
  w.Run(150ms);  // well inside kPoseWait
  CHECK(evaluations() == 0 && w.server.Requests().StateOf(r.key) == RequestState::kPending);
  auto ds = DecisionsFor(b, r.key);
  REQUIRE_OR_RETURN_VOID(ds.size() == 1);
  CHECK(Pending(ds[0].second));

  // The next pose the check passes (close to the last accepted one) meets N: the request goes on.
  send_pose(6, 0.1f);
  CHECK(bridged(6) == 1);
  CHECK(w.RunUntil([&] { return DecisionsFor(b, r.key).size() == 2; }));
  ds = DecisionsFor(b, r.key);
  REQUIRE_OR_RETURN_VOID(ds.size() == 2);
  CHECK(ds[1].second.outcome == DecisionOutcome::kApplied && ds[1].second.final);
  CHECK(evaluations() == 1);
}

// A client whose SessionClosed never comes (its game hangs): after kCloseWait the server takes it
// as gone, sends its finals and its Bye; the owner closes normally.
void FakeNetworkCloseGone() {
  World w(4321);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return owner.session->Connected() && b.session->Connected(); }));
  // Barrier 1 stays open (nobody loads): the drain's leave path stops it waiting for each client.
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Generation() == g1 && owner.session->Generation() == g1; }));
  const WorldRequest pending = EnterRequest(g1, 1, 7);  // pose 7 never comes
  CHECK(b.session->SendWorldRequest(pending, w.net.Now()));
  CHECK(w.RunUntil([&] { return b.Count(CE::kWorldDecision) == 1; }));
  CHECK(w.server.BarrierWaitingFor().size() == 2);
  b.paused = true;
  const auto start = w.net.Now();
  w.server.EndSession(start);
  // While the drain is on: no new generation (the server's own call, or the owner's LevelRequest,
  // sent here before its SessionClosing lands), and no Hello is welcomed.
  CHECK(w.server.RequestLevel("levels/zone_b", w.net.Now()) == 0 && w.server.Generation() == g1);
  CHECK(owner.session->SendLevelRequest("levels/zone_c", w.net.Now()));
  Client& late = w.Connect(MakeHello("Late"));
  CHECK(w.RunUntil([&] { return w.server.CloseComplete(); }, 3000ms));
  const auto took = w.net.Now() - start;
  CHECK(took >= kCloseWait && took < kCloseWait + 100ms);
  CHECK(w.RunUntil([&] { return late.session->State() == ClientState::kRefused; }));
  CHECK(late.Last(CE::kRefused) && late.Last(CE::kRefused)->refuse_reason == RefuseReason::kOther &&
        late.Last(CE::kRefused)->text == "the session is ending");
  CHECK(w.Count(SE::kLevelRequest) == 0 && w.server.Generation() == g1);
  CHECK(w.Count(SE::kPeerJoined) == 2);
  bool owner_closed = false, bee_gone = false;
  for (const ServerEvent& e : w.server_events) {
    if (e.type != SE::kPeerClosed) continue;
    owner_closed |= e.peer_id == kOwnerPeerId && !e.gone;
    bee_gone |= e.peer_id == b.session->PeerId() && e.gone;
  }
  CHECK(owner_closed && bee_gone);
  // Each drained client left by the leave path: kPeerClosed, then kPeerLeft (closed); the barrier
  // waits for neither, and neither is connected any more.
  for (const uint16_t id : {kOwnerPeerId, b.session->PeerId()}) {
    size_t closed_at = w.server_events.size(), left_at = w.server_events.size();
    for (size_t i = 0; i < w.server_events.size(); ++i) {
      const ServerEvent& e = w.server_events[i];
      if (e.peer_id != id) continue;
      if (e.type == SE::kPeerClosed) closed_at = std::min(closed_at, i);
      if (e.type == SE::kPeerLeft && e.leave_reason == LeaveReason::kClosed) left_at = std::min(left_at, i);
    }
    CHECK(closed_at < left_at && left_at < w.server_events.size());
  }
  CHECK(w.server.BarrierWaitingFor().empty() && w.server.PeerCount() == 0);
  CHECK(w.RunUntil([&] { return owner.session->State() == ClientState::kDisconnected; }));
  CHECK(owner.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye);
  // The final S owed the gone client went out (it reaches the client if it ever reads again).
  bool final_sent = false;
  for (const ServerEvent& e : w.server_events) {
    final_sent |= e.type == SE::kDecisionSent && e.peer_id == b.session->PeerId() && e.decision.final &&
                  e.decision.reason == RefusalReason::kSessionEnded && e.sent;
  }
  CHECK(final_sent);
}

// The scene barrier (item 12): S's open, release and end reach every client in order over a lossy
// network; each client's ack comes back as kSceneAck with its peer id; a client cannot send S's
// phases and S cannot send the clients'; after End session no ack is sent or reported.
void FakeNetworkScenes() {
  World w(77);
  LinkConditions c;
  c.loss_percent = 10;
  c.duplicate_percent = 5;
  c.reorder_percent = 10;
  c.reorder_ms = 15;
  c.delay_ms = 10;
  w.net.SetDefault(c);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return owner.session->Connected() && b.session->Connected(); }));
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Generation() == g1 && owner.session->Generation() == g1; }));

  const SceneKey key{1, EntityRef{RefKind::kNone, g1}, NameHash("Tutorial_B_Intro")};
  const SceneBarrier open{ScenePhase::kOpen, g1, key, SceneKind::kCutscene};
  SceneBarrier release = open;
  release.phase = ScenePhase::kRelease;
  SceneBarrier end = open;
  end.phase = ScenePhase::kEnd;
  end.end = SceneEndReason::kNatural;
  CHECK(w.server.SendSceneBarrier(open, w.net.Now()));
  CHECK(w.server.SendSceneBarrier(release, w.net.Now()));
  SceneBarrier ack_phase = open;
  ack_phase.phase = ScenePhase::kAck;
  CHECK(!w.server.SendSceneBarrier(ack_phase, w.net.Now()));  // the clients' phase
  SceneBarrier bad = open;
  bad.kind = SceneKind(9);
  CHECK(!w.server.SendSceneBarrier(bad, w.net.Now()));  // not encoded
  CHECK(w.RunUntil([&] { return owner.Count(CE::kSceneBarrier) == 2 && b.Count(CE::kSceneBarrier) == 2; }));
  for (Client* cl : {&owner, &b}) {
    std::vector<SceneBarrier> got;
    for (const ClientEvent& e : cl->events) {
      if (e.type == CE::kSceneBarrier) got.push_back(e.scene);
    }
    REQUIRE_OR_RETURN_VOID(got.size() == 2);
    CHECK(got[0] == open && got[1] == release);  // in order: the gameplay lane is ordered
  }

  // Each client acks with S's key; whatever phase it passes, kAck goes out.
  CHECK(b.session->SendSceneAck(release, w.net.Now()));
  CHECK(owner.session->SendSceneAck(open, w.net.Now()));
  CHECK(w.RunUntil([&] { return w.Count(SE::kSceneAck) == 2; }));
  w.Run(100ms);
  CHECK(w.Count(SE::kSceneAck) == 2);  // duplicated datagrams are not reported twice
  std::vector<uint16_t> ackers;
  for (const ServerEvent& e : w.server_events) {
    if (e.type != SE::kSceneAck) continue;
    ackers.push_back(e.peer_id);
    CHECK(e.scene.phase == ScenePhase::kAck && e.scene.scene == key && e.scene.generation == g1 &&
          e.scene.kind == SceneKind::kCutscene);
  }
  std::sort(ackers.begin(), ackers.end());
  CHECK((ackers == std::vector<uint16_t>{kOwnerPeerId, b.session->PeerId()}));

  CHECK(w.server.SendSceneBarrier(end, w.net.Now()));
  CHECK(w.RunUntil([&] { return owner.Count(CE::kSceneBarrier) == 3 && b.Count(CE::kSceneBarrier) == 3; }));
  CHECK(b.Last(CE::kSceneBarrier)->scene == end);

  // To one client: the shared skip's kSkip naming that client's own play; the other gets nothing.
  SceneBarrier skip = open;
  skip.phase = ScenePhase::kSkip;
  skip.scene.scene_sequence = 2;
  CHECK(w.server.SendSceneBarrierTo(b.session->PeerId(), skip, w.net.Now()));
  CHECK(!w.server.SendSceneBarrierTo(b.session->PeerId(), ack_phase, w.net.Now()));  // the clients' phase
  CHECK(!w.server.SendSceneBarrierTo(999, skip, w.net.Now()));                       // no such client
  CHECK(w.RunUntil([&] { return b.Count(CE::kSceneBarrier) == 4; }));
  w.Run(100ms);
  CHECK(owner.Count(CE::kSceneBarrier) == 3);
  CHECK(b.Last(CE::kSceneBarrier)->scene == skip);

  // End session: a client stops acking (SessionClosed was its last message).
  w.server.EndSession(w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Closing(); }));
  CHECK(!b.session->SendSceneAck(open, w.net.Now()));
  CHECK(w.RunUntil([&] { return b.session->State() == ClientState::kDisconnected &&
                                owner.session->State() == ClientState::kDisconnected; }));
  CHECK(w.Count(SE::kSceneAck) == 2);
  CHECK(!b.session->SendSceneAck(open, w.net.Now()));  // not connected
}

// Stage 5 (future/online-5.md sections 3.4 and 3.6): OccurrenceAccept and AttackPress reach S as
// events from the sender's peer, each once and in send order (gameplay lane) under loss,
// duplication and reordering; S's own messages to a client are not taken from it; after End session
// a client sends neither.
void FakeNetworkStage5() {
  World w(55);
  LinkConditions c;
  c.loss_percent = 15;
  c.duplicate_percent = 10;
  c.reorder_percent = 15;
  c.reorder_ms = 20;
  c.delay_ms = 10;
  w.net.SetDefault(c);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return owner.session->Connected() && b.session->Connected(); }));
  const uint32_t g1 = w.server.RequestLevel("levels/zone_a", w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Generation() == g1 && owner.session->Generation() == g1; }));

  std::vector<OccurrenceAccept> sent;
  for (uint8_t i = 1; i <= 6; ++i) {
    OccurrenceAccept a;
    a.generation = g1;
    OccurrenceKeyBytes k{};
    k[0] = i;
    k[24] = uint8_t(0x80 | i);
    a.keys.push_back(k);
    if (i % 2 == 0) a.keys.push_back(OccurrenceKeyBytes{});
    CHECK(b.session->SendOccurrenceAccept(a, w.net.Now()));
    sent.push_back(a);
  }
  CHECK(!b.session->SendOccurrenceAccept(OccurrenceAccept{g1, {}}, w.net.Now()));  // not encoded
  const AttackPress press{7, g1, 1, false, 33, 1000};
  const AttackPress release{7, g1, 1, true, 35, 1040};
  CHECK(owner.session->SendAttackPress(press, w.net.Now()));
  CHECK(owner.session->SendAttackPress(release, w.net.Now()));
  CHECK(w.RunUntil([&] { return w.Count(SE::kOccurrenceAccept) == 6 && w.Count(SE::kAttackPress) == 2; }));
  w.Run(200ms);
  CHECK(w.Count(SE::kOccurrenceAccept) == 6 && w.Count(SE::kAttackPress) == 2);  // no duplicates
  std::vector<OccurrenceAccept> got;
  std::vector<AttackPress> presses;
  for (const ServerEvent& e : w.server_events) {
    if (e.type == SE::kOccurrenceAccept) {
      CHECK(e.peer_id == b.session->PeerId());
      got.push_back(e.occurrence_accept);
    } else if (e.type == SE::kAttackPress) {
      CHECK(e.peer_id == kOwnerPeerId);
      presses.push_back(e.attack_press);
    }
  }
  CHECK(got == sent);  // in order: the gameplay lane is ordered
  CHECK((presses == std::vector<AttackPress>{press, release}));

  // End session: neither goes out any more.
  w.server.EndSession(w.net.Now());
  CHECK(w.RunUntil([&] { return b.session->Closing(); }));
  CHECK(!b.session->SendOccurrenceAccept(sent[0], w.net.Now()));
  CHECK(!b.session->SendAttackPress(press, w.net.Now()));
}

// Stage 5 (future/online-5.md section 3.4, D10): EnemyPoses go to the one client named, on the fast
// lane, and arrive there as they were sent (a frame lost on the fast lane is never resent, so a
// clean link is used for the content check); no other client gets them; a peer that is not a
// welcomed client gets nothing.
void FakeNetworkEnemyPoses() {
  World w(56);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  Client& owner = w.Connect(MakeHello("Owner", true));
  Client& b = w.Connect(MakeHello("Bee"));
  CHECK(w.RunUntil([&] { return owner.session->Connected() && b.session->Connected(); }));
  EnemyPoses p;
  p.tick = 1234;
  p.generation = 1;
  p.anchor = {1, 2, 3};
  p.poses = {EnemyPose{3, {100, -200, 300}, 0x4000, {5, -5, 0}}, EnemyPose{9, {0, 0, 0}, 0, {0, 0, 0}}};
  CHECK(w.server.SendEnemyPoses(b.session->PeerId(), p, w.net.Now()));
  CHECK(!w.server.SendEnemyPoses(99, p, w.net.Now()));  // not a peer
  CHECK(!w.server.SendEnemyPoses(b.session->PeerId(), EnemyPoses{}, w.net.Now()));  // not encoded
  CHECK(w.RunUntil([&] { return b.Count(ClientEvent::Type::kEnemyPoses) == 1; }));
  w.Run(100ms);
  CHECK(b.Count(ClientEvent::Type::kEnemyPoses) == 1);
  CHECK(owner.Count(ClientEvent::Type::kEnemyPoses) == 0);
  for (const ClientEvent& e : b.events) {
    if (e.type == ClientEvent::Type::kEnemyPoses) CHECK(e.enemy_poses == p);
  }
}

// Real UDP sockets on 127.0.0.1 (port 0: any free one), real time.
// Version 3 (stage 3 section 3.2): Welcome carries S's backend mode and digest; backend frames go
// both ways on the lane they were sent on, in order; SendBackend's answers; a version 2 Hello is
// refused.
void FakeNetworkBackendFrames() {
  World w(31);
  ServerSettings s = Settings();
  s.backend_mode = kBackendModeRecordsPilot;
  s.backend_table_digest = 0xABCDEF0123456789ull;
  REQUIRE_OR_RETURN_VOID(w.StartServer(s));
  Client& c = w.Connect(MakeHello("Owner", true));
  REQUIRE_OR_RETURN_VOID(w.RunUntil([&] { return c.session->Connected(); }));
  const ClientEvent* connected = c.Last(CE::kConnected);
  REQUIRE_OR_RETURN_VOID(connected);
  CHECK(connected->backend_mode == kBackendModeRecordsPilot);
  CHECK(connected->backend_table_digest == 0xABCDEF0123456789ull);
  CHECK(c.session->BackendMode() == kBackendModeRecordsPilot);
  const uint16_t peer = c.session->PeerId();

  // S to the client: three frames on two lanes; each lane keeps its order.
  const std::vector<uint8_t> a = {1, 0, 1, 0, 0xA1}, b = {3, 0, 1, 0, 0xB2}, d = {40, 0, 1, 0, 0xD3};
  CHECK(w.server.SendBackend(peer, Lane::kState, a, w.net.Now()) == BackendSend::kSent);
  CHECK(w.server.SendBackend(peer, Lane::kGameplay, d, w.net.Now()) == BackendSend::kSent);
  CHECK(w.server.SendBackend(peer, Lane::kState, b, w.net.Now()) == BackendSend::kSent);
  CHECK(w.server.BackendUnacked(peer, Lane::kState) >= 1);
  CHECK(w.RunUntil([&] { return c.Count(CE::kBackendFrame) == 3; }));
  std::vector<std::vector<uint8_t>> state, gameplay;
  for (const ClientEvent& e : c.events) {
    if (e.type != CE::kBackendFrame) continue;
    (e.lane == Lane::kState ? state : gameplay).push_back(e.frame);
  }
  CHECK(state.size() == 2 && state[0] == a && state[1] == b);
  CHECK(gameplay.size() == 1 && gameplay[0] == d);
  CHECK(w.RunUntil([&] { return w.server.BackendUnacked(peer, Lane::kState) == 0; }));
  CHECK(w.server.PeerConnected(peer));

  // The client to S.
  const std::vector<uint8_t> ack = {20, 0, 1, 0, 0x55};
  CHECK(c.session->SendBackend(Lane::kState, ack, w.net.Now()) == BackendSend::kSent);
  CHECK(w.RunUntil([&] { return w.Count(SE::kBackendFrame) == 1; }));
  const ServerEvent* got = w.Last(SE::kBackendFrame);
  CHECK(got && got->peer_id == peer && got->lane == Lane::kState && got->frame == ack);

  // Refusals: no such peer, an empty frame, one over the limit.
  CHECK(w.server.SendBackend(9, Lane::kState, a, w.net.Now()) == BackendSend::kGone);
  CHECK(w.server.SendBackend(peer, Lane::kState, std::vector<uint8_t>{}, w.net.Now()) ==
        BackendSend::kTooBig);
  std::vector<uint8_t> over(kMaxBackendFrameBytes + 1, 1);
  CHECK(w.server.SendBackend(peer, Lane::kState, over, w.net.Now()) == BackendSend::kTooBig);
  CHECK(c.session->SendBackend(Lane::kState, over, w.net.Now()) == BackendSend::kTooBig);
  CHECK(w.server.BackendUnacked(9, Lane::kState) == 0);
  CHECK(w.server.BackendRtt(9).count() == 0);
  CHECK(!w.server.PeerConnected(9));

  // kFull: the client paused, S fills the lane's window; nothing past it is queued.
  c.paused = true;
  size_t sent = 0;
  BackendSend r = BackendSend::kSent;
  while (sent < skylanders::netplay::kLaneWindow + 8) {
    r = w.server.SendBackend(peer, Lane::kState, a, w.net.Now());
    if (r != BackendSend::kSent) break;
    ++sent;
  }
  CHECK(r == BackendSend::kFull);
  CHECK(w.server.BackendUnacked(peer, Lane::kState) <= skylanders::netplay::kLaneWindow);
  c.paused = false;

  // A level the client reports up: kPeerLevelLoaded for the current generation only.
  const uint32_t g = w.server.RequestLevel("levels/zone_hub", w.net.Now());
  REQUIRE_OR_RETURN_VOID(g != 0);
  CHECK(w.RunUntil([&] { return c.Count(CE::kLevelLoad) == 1; }));
  CHECK(c.session->SendLevelLoaded(g, w.net.Now()));
  CHECK(c.session->SendLevelLoaded(g + 7, w.net.Now()));  // not the current one: no event
  CHECK(w.RunUntil([&] { return w.Count(SE::kPeerLevelLoaded) == 1; }));
  w.RunUntil([] { return false; }, 100ms);
  CHECK(w.Count(SE::kPeerLevelLoaded) == 1);
  CHECK(w.Last(SE::kPeerLevelLoaded)->peer_id == peer && w.Last(SE::kPeerLevelLoaded)->generation == g);

  // The game removes the client: Bye, kPeerLeft kRemoved; a second removal does nothing.
  CHECK(w.server.RemoveClient(peer, w.net.Now()));
  CHECK(!w.server.RemoveClient(peer, w.net.Now()));
  CHECK(w.RunUntil([&] { return c.session->State() == ClientState::kDisconnected; }));
  CHECK(c.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye &&
        c.Last(CE::kDisconnected)->bye_reason == ByeReason::kRemoved);  // stage 8: the kick's notice
  const ServerEvent* left = w.Last(SE::kPeerLeft);
  CHECK(left && left->peer_id == peer && left->leave_reason == LeaveReason::kRemoved);
  CHECK(!w.server.PeerConnected(peer));
  CHECK(w.server.SendBackend(peer, Lane::kState, a, w.net.Now()) == BackendSend::kGone);

  // A version 2 game is refused at its Hello.
  Hello old = MakeHello("Two");
  old.protocol_version = 2;
  Client& v = w.Connect(old);
  CHECK(w.RunUntil([&] { return v.session->State() == ClientState::kRefused; }));
  CHECK(v.Last(CE::kRefused) && v.Last(CE::kRefused)->refuse_reason == RefuseReason::kVersion);
}

void LoopbackSession() {
  ServerSession server;
  if (!server.Start("127.0.0.1", 0, Settings())) {
    std::fprintf(stderr, "loopback server: %s\n", server.Error().c_str());
    CHECK(false);
    return;
  }
  const uint16_t port = server.Port();
  CHECK(port != 0);
  CHECK(server.LocalEndpoint().address == skylanders::netplay::kLoopback);
  const JoinCodeResult code = DecodeJoinCodeV2(server.JoinCode());
  CHECK(code.status == JoinCodeStatus::kOk && code.target.server.address == skylanders::netplay::kLoopback &&
        code.target.server.port == port);

  ClientSession owner, other;
  CHECK(owner.Connect("127.0.0.1", port, MakeHello("Owner", true)));
  CHECK(other.Connect("127.0.0.1", port, MakeHello("Other")));
  CHECK(owner.LocalEndpoint().address == skylanders::netplay::kLoopback);

  std::vector<ServerEvent> server_events;
  std::vector<ClientEvent> owner_events, other_events;
  auto pump = [&] {
    server.Pump();
    owner.Pump();
    other.Pump();
    ServerEvent se;
    while (server.PollEvent(se)) server_events.push_back(se);
    ClientEvent ce;
    while (owner.PollEvent(ce)) owner_events.push_back(ce);
    while (other.PollEvent(ce)) other_events.push_back(ce);
  };
  auto run_until = [&](auto done) {
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < end) {
      pump();
      if (done()) return true;
      std::this_thread::sleep_for(1ms);
    }
    return false;
  };
  auto has = [](const std::vector<ClientEvent>& v, CE t) {
    return std::any_of(v.begin(), v.end(), [&](const ClientEvent& e) { return e.type == t; });
  };

  CHECK(run_until([&] { return owner.Connected() && other.Connected(); }));
  CHECK(owner.PeerId() == 1 && other.PeerId() == 2);
  CHECK(owner.SendLevelRequest("levels/loopback"));
  CHECK(run_until([&] { return has(owner_events, CE::kLevelLoad) && has(other_events, CE::kLevelLoad); }));
  CHECK(server.BarrierOpen() && server.Zone() == "levels/loopback");
  server.MarkServerLoaded(1);
  owner.SendLevelLoaded(1);
  other.SendLevelLoaded(1);
  CHECK(run_until([&] { return has(owner_events, CE::kBarrierGo) && has(other_events, CE::kBarrierGo); }));
  CHECK(!server.BarrierOpen());
  // The first ping went right after the Welcome.
  CHECK(run_until([&] { return owner.TickEstimator().HasEstimate(); }));
  const auto now = std::chrono::steady_clock::now();
  const double off = owner.TickEstimator().EstimateTicks(now) - double(server.Tick(now));
  std::printf("loopback: port %u, tick estimate off by %.2f ticks, rtt %lld us\n", port, off,
              (long long)owner.Rtt().count());
  CHECK(off > -2.0 && off < 2.0);

  other.Disconnect();
  CHECK(run_until([&] { return other.State() == ClientState::kDisconnected && server.PeerCount() == 1; }));
  server.Stop();
  CHECK(run_until([&] { return owner.State() == ClientState::kDisconnected; }));
}

}  // namespace

// Stage 8 item 4 (design 3.4; `hello-cookie`, `let-in` and `join-code-v2` at the library): the
// Hello gate on the fake network. The code round-trips through join code v2 into a joiner's Hello;
// the owner gets in on its token after the cookie; a joiner with the code waits (held as a pending
// entry, no connection) through several cookie lifetimes, then gets in on the owner's let in; a
// wrong code, the owner's refusal, an unanswered entry and another build are refused in plain
// words, statelessly (no connection is ever made for them).
void FakeNetworkHelloGate() {
  World w(88);
  LinkConditions c;
  c.loss_percent = 5;
  c.delay_ms = 10;
  w.net.SetDefault(c);
  ServerSettings s = Settings();
  s.gate = true;
  s.join_secret = 0x89ABCDEF;
  REQUIRE_OR_RETURN_VOID(w.StartServer(s));
  CHECK(w.server.GateOn());
  const JoinCodeResult code = DecodeJoinCodeV2(w.server.JoinCode());
  REQUIRE_OR_RETURN_VOID(code.status == JoinCodeStatus::kOk);
  CHECK(code.target.server == kServerEp && code.target.secret == 0x89ABCDEF);
  // Another address and port for the code (the router's external ones), the same secret.
  const JoinCodeResult external = DecodeJoinCodeV2(w.server.JoinCodeFor(0xCB007107, 50000));
  CHECK(external.status == JoinCodeStatus::kOk && external.target.server.address == 0xCB007107 &&
        external.target.server.port == 50000 && external.target.secret == 0x89ABCDEF);

  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  CHECK(owner.session->PeerId() == kOwnerPeerId);

  Hello joiner = MakeHello("Joiner");
  joiner.join_secret = code.target.secret;
  Client& j = w.Connect(joiner);
  CHECK(w.RunUntil([&] { return w.Count(SE::kJoinPending) == 1 && j.Count(CE::kJoinWaiting) == 1; }));
  CHECK(w.server.ConnectionCount() == 1);  // the owner's only: a pending joiner holds no connection
  const ServerEvent* pending = w.Last(SE::kJoinPending);
  REQUIRE_OR_RETURN_VOID(pending != nullptr);
  CHECK(pending->name == "Joiner" && pending->figure_id == 3 && pending->figure_variant == 0x1801);
  const uint32_t id = pending->pending_id;
  // 20 s of waiting outlives several cookies: still one entry, the joiner still connecting.
  w.Run(20000ms);
  CHECK(w.Count(SE::kJoinPending) == 1);
  CHECK(j.session->State() == ClientState::kConnecting && j.session->JoinWaiting());
  CHECK(w.server.ConnectionCount() == 1);
  CHECK(w.server.LetIn(id, w.net.Now()));
  CHECK(!w.server.LetIn(id, w.net.Now()));  // answered already
  CHECK(w.RunUntil([&] { return j.session->Connected(); }));
  CHECK(j.session->PeerId() == 2);
  CHECK(w.server.PeerCount() == 2);

  // A wrong code.
  Hello guess = MakeHello("Guess");
  guess.join_secret = 0x12345678;
  Client& g = w.Connect(guess);
  CHECK(w.RunUntil([&] { return g.session->State() == ClientState::kRefused; }));
  CHECK(g.Last(CE::kRefused) && g.Last(CE::kRefused)->refuse_reason == RefuseReason::kWrongCode);
  const uint32_t wrong = w.Gate()->WrongSecrets();  // 1, or more if a refusal was lost and resent
  CHECK(wrong >= 1);

  // Another build: refused once its cookie is valid, before the secret (nothing counted).
  Hello other = MakeHello("Other", false, 9);
  other.join_secret = code.target.secret;
  Client& o = w.Connect(other);
  CHECK(w.RunUntil([&] { return o.session->State() == ClientState::kRefused; }));
  CHECK(o.Last(CE::kRefused) && o.Last(CE::kRefused)->refuse_reason == RefuseReason::kDigest);
  CHECK(w.Gate()->WrongSecrets() == wrong);

  // The owner's refusal.
  Client& r = w.Connect(joiner);  // a new Connect draws a new nonce: a new join
  CHECK(w.RunUntil([&] { return w.Count(SE::kJoinPending) == 2; }));
  CHECK(w.server.RefuseJoin(w.Last(SE::kJoinPending)->pending_id, w.net.Now()));
  CHECK(w.RunUntil([&] { return r.session->State() == ClientState::kRefused; }));
  CHECK(r.Last(CE::kRefused) && r.Last(CE::kRefused)->refuse_reason == RefuseReason::kNotLetIn &&
        r.Last(CE::kRefused)->text == "not let in");

  // Unanswered: timed out 60 s after it was shown.
  Client& t = w.Connect(joiner);
  CHECK(w.RunUntil([&] { return w.Count(SE::kJoinPending) == 3; }));
  CHECK(w.RunUntil([&] { return t.session->State() == ClientState::kRefused; }, 75000ms));
  CHECK(w.Count(SE::kJoinGone) == 1);
  CHECK(t.Last(CE::kRefused) && t.Last(CE::kRefused)->text == "not let in: timed out");
  // None of the refused joins ever held a connection; the two players are still in.
  CHECK(w.server.PeerCount() == 2);
  CHECK(owner.session->Connected() && j.session->Connected());

  // A new code: the old secret is wrong from now on, the new one waits.
  w.server.NewJoinSecret(0x0BADC0DE);
  const JoinCodeResult fresh = DecodeJoinCodeV2(w.server.JoinCode());
  CHECK(fresh.status == JoinCodeStatus::kOk && fresh.target.secret == 0x0BADC0DE);
  Client& stale = w.Connect(joiner);
  CHECK(w.RunUntil([&] { return stale.session->State() == ClientState::kRefused; }));
  CHECK(stale.Last(CE::kRefused) && stale.Last(CE::kRefused)->refuse_reason == RefuseReason::kWrongCode);
}

// Sol 8B F2: with the gate on and the session full, the owner's game coming back (a restart, a new
// address) still gets in at once: its Hello replaces the owner's connection and takes no new place;
// the old connection is told Bye. Another joiner is still refused "full".
void FakeNetworkGateOwnerReplacesWhenFull() {
  World w(90);
  ServerSettings s = Settings();
  s.gate = true;
  s.join_secret = 0x89ABCDEF;
  s.max_clients = 1;
  REQUIRE_OR_RETURN_VOID(w.StartServer(s));
  Client& owner = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner.session->Connected(); }));
  CHECK(w.server.PeerCount() == 1);
  Client& owner2 = w.Connect(MakeHello("Owner", true));
  CHECK(w.RunUntil([&] { return owner2.session->Connected(); }));
  CHECK(owner2.session->PeerId() == kOwnerPeerId);
  CHECK(w.RunUntil([&] { return owner.session->State() == ClientState::kDisconnected; }));
  CHECK(owner.Last(CE::kDisconnected) &&
        owner.Last(CE::kDisconnected)->disconnect_reason == DisconnectReason::kBye);
  CHECK(w.server.PeerCount() == 1);
  Hello joiner = MakeHello("Joiner");
  joiner.join_secret = s.join_secret;
  Client& j = w.Connect(joiner);
  CHECK(w.RunUntil([&] { return j.session->State() == ClientState::kRefused; }));
  CHECK(j.Last(CE::kRefused) && j.Last(CE::kRefused)->refuse_reason == RefuseReason::kFull);
}

// The gate off (every loopback session without the game's test switch): a Hello with no secret
// and no cookie is welcomed at once, as before stage 8; no stateless answer is ever sent.
void FakeNetworkGateOff() {
  World w(89);
  REQUIRE_OR_RETURN_VOID(w.StartServer(Settings()));
  CHECK(!w.server.GateOn() && w.server.Gate() == nullptr);
  Client& a = w.Connect(MakeHello("Plain"));
  CHECK(w.RunUntil([&] { return a.session->Connected(); }));
  CHECK(a.Count(CE::kJoinWaiting) == 0);
  CHECK(!w.server.LetIn(1, w.net.Now()) && !w.server.RefuseJoin(1, w.net.Now()));
}

int main() {
  FakeNetworkHelloGate();
  FakeNetworkGateOwnerReplacesWhenFull();
  FakeNetworkGateOff();
  FakeNetworkSession();
  FakeNetworkStopAndQuiet();
  FakeNetworkBarrierAdmitBound();
  FakeNetworkBarrierAdmitPaths();
  FakeNetworkReceiveBudget();
  FakeNetworkHelloFlood();
  FakeNetworkSyntheticHello();
  FakeNetworkRequests();
  FakeNetworkRateDroppedPose();
  FakeNetworkCloseGone();
  FakeNetworkScenes();
  FakeNetworkBackendFrames();
  FakeNetworkStage5();
  FakeNetworkEnemyPoses();
  LoopbackSession();
  return Finish("online_session");
}
