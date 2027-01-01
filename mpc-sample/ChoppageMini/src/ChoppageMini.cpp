// Choppage Mini for the Akai MPC Sample (MPC SXL). Copyright (c) 2026-2027 TwistedGenetics.
// Eight breaks on pads 1-8, always in time with each other; Choppage's eight effects on pads 9-16.
#include "loader.h"
#include "moves.h"

#include "choppage/PerfFx.h"
#include "choppage/SoundChain.h"

using namespace mpc;

namespace {

enum {
  kSwitch, kPads_, kVolume,        // PLAY
  kPad, kBars, kFill,              // PADS
  kPlace, kFolder, kBreak,         // LOAD
  kChance, kHits, kFrom,           // CHANCE
  kSampler, kFilterK, kFit,        // SOUND
  kStutter, kRoll, kAkaize,        // FX
  kEvery, kWith, kOdds,            // PING-PONG (v0.2.0)
  kSlot, kAction, kName,           // KITS
  kMoves, kLength, kClearK,        // MOVES (v0.3.0)
  kNumParams
};

float limit(float x) {
  const float a = std::fabs(x);
  if (a <= 0.8f) return x;
  const float s = 0.8f + 0.17f * std::tanh((a - 0.8f) * (1.f / 0.17f));
  return x < 0.f ? -s : s;
}

class ChoppageMini : public Plugin {
 public:
  static PluginInfo makeInfo() {
    PluginInfo i;
    i.name = "Choppage Mini";
    i.vendor = "Twisted Genetics";
    i.uniqueId = MPC_FOURCC('T', 'G', 'c', 'm');
    i.version = 300;
    i.isInstrument = true;
    i.numInputs = 0;
    i.numOutputs = 2;
    return i;
  }
  ChoppageMini()
      : Plugin(makeInfo()), loader_(player_, [this](int k) { return getNormalised(kPad + k); }, [this](int k, float v) { setNormalised(kPad + k, v); }, [this] { kits(); }) {
    addParam(choiceParam("switch", "Switch", {"IN TIME", "SAME SPOT", "RESTART"}, mini::kInTime));
    addParam(choiceParam("pads", "Pads", {"LATCH", "HOLD", "ONE SHOT"}, mini::kLatch));
    addParam(floatParam("volume", "Volume", 0, 100, 75, "", 0));
    addParam(intParam("pad", "Pad", 0, 8, 0));
    addParam(choiceParam("bars", "Bars", {"AUTO", "1", "2", "4", "8"}, 0));
    addParam(choiceParam("fill", "Fill", {"-", "FILL 8"}, 0));
    // Positions in lists that change with the card: a project stores the files' paths instead.
    addParam(floatParam("place", "Place", 0, 1, 0, "", 4));
    addParam(floatParam("folder", "Folder", 0, 1, 0, "", 4));
    addParam(floatParam("wav", "Break", 0, 1, 0, "", 4));
    addParam(floatParam("chance", "Chance", 0, 100, 0, "", 0));
    addParam(choiceParam("hits", "Hits", {"ALL", "KICKS", "SNARES", "K + S", "HATS"}, 0));
    addParam(choiceParam("from", "Swap", {"SAME HIT", "SAME SPOT"}, 0));
    addParam(choiceParam("sampler", "Sampler", {"CLEAN", "S950", "SP-1200", "MPC60", "S1000", "LO-FI"}, 1));
    addParam(floatParam("filter", "Filter", -100, 100, 0, "", 0));
    addParam(choiceParam("fit", "Fit", {"REPITCH", "KEEP"}, 0));
    addParam(choiceParam("stutter", "Stutter", {"1/8", "1/16", "1/32", "1/64"}, 1));
    addParam(choiceParam("roll", "Roll", {"1/8", "1/16", "1/32", "1/64"}, 2));
    addParam(choiceParam("akaize", "Akaize", {"1.5x", "2x", "3x", "4x"}, 1));
    addParam(choiceParam("every", "Every", {"OFF", "1/8", "1/4", "1/2", "1 BAR", "2 BARS"}, 0));
    addParam(choiceParam("with", "With", {"LAST", "ALL", "RANDOM", "PAD 1", "PAD 2", "PAD 3", "PAD 4", "PAD 5", "PAD 6", "PAD 7", "PAD 8"}, 0));
    addParam(floatParam("odds", "Odds", 0, 100, 100, "", 0));
    addParam(intParam("slot", "Slot", 1, mini::kKits, 1));
    addParam(choiceParam("action", "Action", {"LOAD", "-", "SAVE"}, 1));
    addParam(choiceParam("name", "Name", {"AUTO", "Amens", "Thinks", "Classics", "Jungle", "Rollers", "Dark", "Hard", "Chopped", "Ragga", "Live", "Tune 1", "Tune 2", "Tune 3", "Tune 4"}, 0));
    addParam(choiceParam("moves", "Moves", {"OFF", "LISTEN", "LOCK"}, 0));
    addParam(choiceParam("length", "Length", {"1 BAR", "2 BARS", "4 BARS", "8 BARS"}, 1));
    addParam(choiceParam("clear", "Clear", {"LAST", "-", "ALL"}, 1));
    if (numParams() != kNumParams) mpc::log("ChoppageMini: parameter count mismatch");
    fx_.prepare(mini::kRate, kChunk);
    sound_.prepare(mini::kRate, kChunk);
    loader_.begin();
  }
  ~ChoppageMini() override { loader_.stop(); }

  void reset() override {
    moves_.reset();
    player_.reset();
    fx_.reset();
    sound_.reset();
    idle_ = 0;
  }
  void saveExtraState(std::vector<uint8_t> &out) override {
    const std::string s = loader_.saved() + "moves=" + moves_.text() + "\n";
    out.assign(s.begin(), s.end());
  }
  void loadExtraState(const uint8_t *d, size_t n) override {
    std::string s((const char *)d, n);
    const size_t at = s.find("\nmoves=");
    std::string m;
    if (at != std::string::npos) { m = s.substr(at + 7); m = m.substr(0, m.find('\n')); s.resize(at + 1); }
    opened_ = true;
    moves_.set(m);
    loader_.restore(s);
  }

  void process(ProcessContext &ctx) override {
    loader_.tick();
    if (loader_.takeChanged()) requestDisplayUpdate();
    if (ctx.transport.valid && ctx.transport.tempoValid && ctx.transport.bpm > 20) bpm_ = ctx.transport.bpm;
    const bool song = ctx.transport.valid && ctx.transport.playing && ctx.transport.ppqValid;
    player_.k.change = getInt(kSwitch);
    player_.k.pads = getInt(kPads_);
    player_.k.chance = get(kChance) * 0.01f;
    player_.k.hits = getInt(kHits);
    player_.k.from = getInt(kFrom);
    player_.k.keepPitch = getInt(kFit) == 1;
    static const double every[] = {0.0, 0.5, 1.0, 2.0, 4.0, 8.0};
    player_.k.every = every[getInt(kEvery)];
    player_.k.with = getInt(kWith);
    player_.k.odds = get(kOdds) * 0.01f;
    player_.block(bpm_, song ? std::max(0.0, ctx.transport.ppqPos) : -1.0, ctx.numFrames);
    static const int bars[] = {1, 2, 4, 8};
    moves_.mode = getInt(kMoves);
    moves_.bars = bars[getInt(kLength)];
    moves_.block(song);
    const int look = moves_.say * 100 + moves_.bar + (moves_.has ? 50 : 0);
    if (look != look_) { look_ = look; requestDisplayUpdate(); }

    bc::PerfFx::Settings f;
    static const int div[] = {8, 16, 32, 64};
    static const double ak[] = {1.5, 2.0, 3.0, 4.0};
    f.samplesPerBeat = mini::kRate * 60.0 / bpm_;
    f.stutterDiv = div[getInt(kStutter)];
    f.rollDiv = div[getInt(kRoll)];
    f.akRatio = ak[getInt(kAkaize)];
    bc::SoundChain::Settings s;
    s.character = getInt(kSampler);
    const float x = get(kFilterK) * 0.01f;  // left: low-pass, right: high-pass
    s.highPass = x > 0.005f || (high_ && x > -0.005f);
    high_ = s.highPass;
    s.filter = s.highPass ? std::max(0.f, x) * 0.85f : 1.f - std::max(0.f, -x) * 0.75f;
    const float vol = get(kVolume) * 0.01f;
    s.volumeDb = vol < 0.005f ? -100.f : 20.f * std::log10(vol * vol * 1.6f);

    int ev = 0;
    for (int pos = 0; pos < ctx.numFrames; pos += kChunk) {
      const int n = std::min(kChunk, ctx.numFrames - pos);
      float l[kChunk], r[kChunk];
      for (int i = 0; i < n; ++i) {
        while (ev < ctx.numMidiEvents && ctx.midi[ev].sampleOffset <= pos + i) midi(ctx.midi[ev++]);
        moves_.tick(player_.beat());
        player_.next(l[i], r[i]);
      }
      bool any = player_.busy();
      for (bool h : moves_.fx) any = any || h;
      for (int p = 0; p < bc::kFxPads; ++p) any = any || fx_.isAudible(p);
      idle_ = any ? 0 : std::min(idle_ + n, 1 << 20);
      if (idle_ < 8820) {
        const double beat = (song ? std::max(0.0, ctx.transport.ppqPos) : free_) + pos * bpm_ / 60.0 / mini::kRate;
        f.samplesSinceGrid = (beat * 4.0 - std::floor(beat * 4.0)) * f.samplesPerBeat / 4.0;
        fx_.process(l, r, n, moves_.fx, f);
        s.dropHeld = moves_.fx[bc::PerfFx::s950Drop];
        sound_.process(l, r, n, s);
      }
      for (int i = 0; i < n; ++i) {
        const float a = limit(l[i]), b = limit(r[i]);
        ctx.outputs[0][pos + i] = std::fabs(a) < 1e-15f ? 0.f : a;
        ctx.outputs[1][pos + i] = std::fabs(b) < 1e-15f ? 0.f : b;
      }
    }
    while (ev < ctx.numMidiEvents) midi(ctx.midi[ev++]);
    free_ += ctx.numFrames * bpm_ / 60.0 / mini::kRate;
  }

  bool formatValue(int index, float v, std::string &out) override {
    char b[24];
    const int n = (int)std::lround(v);
    mini::Loader &ld = loader_;
    switch (index) {
      case kVolume: case kChance: case kOdds: std::snprintf(b, sizeof(b), "%d%%", n); break;
      case kFilterK:
        if (n == 0) { out = "OFF"; return true; }
        std::snprintf(b, sizeof(b), n < 0 ? "LOW %d" : "HIGH %d", std::abs(n));
        break;
      case kPad: out = n ? std::to_string(n) : "HIT " + std::to_string(player_.lastPad.load() + 1); return true;
      case kBars: out = ld.barsText(clamp(n, 0, 4)); return true;
      case kFill: out = n == 0 ? "-" : (ld.filled() ? "FILLED" : "FILL 8"); return true;
      case kMoves:
        if (n == mini::kOff || getInt(kMoves) != n) return false;
        if (moves_.say == mini::Moves::kRecording) { std::snprintf(b, sizeof(b), "REC %d", moves_.bar + 1); break; }
        if (n == mini::kLock) { out = moves_.has ? "LOCK" : "NO TAKE"; return true; }
        out = moves_.say == mini::Moves::kLooping ? "LOOPING" : "LISTEN";
        return true;
      case kClearK: {
        const int s = sayClear_;
        if (s && n != 1 && getInt(kClearK) == n) { out = n == 0 ? "UNDONE" : "CLEARED"; return true; }
        return false;
      }
      case kSlot: {
        const int i = clamp(n, 1, mini::kKits) - 1;
        std::lock_guard<std::mutex> g(names_);
        out = std::to_string(i + 1) + " " + (name_[(size_t)i].empty() ? "Empty" : name_[(size_t)i]);
        return true;
      }
      case kAction: {
        const int s = say_;
        if (s && s >> 4 == n && getInt(kAction) == n) { out = (s & 15) == 1 ? (n == 0 ? "LOADED" : "SAVED") : ((s & 15) == 2 ? "EMPTY" : "FAILED"); return true; }
        return false;
      }
      case kPlace: out = ld.placeText(); return true;
      case kFolder: out = ld.folderText(); return true;
      case kBreak: out = ld.breakText(); return true;
      default: return false;
    }
    out = b;
    return true;
  }

 private:
  static constexpr int kChunk = 64;

  // The 16 pads of every bank do the same: 1-8 breaks, 9-16 effects.
  void midi(const MidiEvent &m) {
    const int type = m.data[0] & 0xF0, note = m.data[1] & 127;
    if (type == 0xB0 && (note == 120 || note == 123)) { moves_.allOff(); return; }
    if (type != 0x90 && type != 0x80) return;
    const bool on = type == 0x90 && (m.data[2] & 127) > 0;
    moves_.pad((note - 36 + 128) % 16, on);
  }

  // ---- kits: eight breaks and every setting. On the loader's thread ----
  static bool inKit(int i) { return i < kPad || (i > kBreak && i < kSlot) || i == kMoves || i == kLength; }
  void kits() {
    const std::string dir = loader_.dataFolder();
    if (--namesIn_ < 0) {  // now and then: another Choppage Mini may have saved one
      namesIn_ = 200;
      for (int i = 0; i < mini::kKits; ++i) { mini::Kit k; const bool ok = mini::readKit(mini::kitPath(dir, i), k); nameSlot(i, ok ? k.name : ""); }
    }
    if (opened_.exchange(false)) { button_.forget(); clear_.forget(); say_ = 0; }
    const int cz = getInt(kClearK), cf = clear_.poll(cz, getNormalised(kClearK), 1);
    if (cf >= 0) { moves_.cmd = cf == 0 ? mini::Moves::kUndo : mini::Moves::kClear; sayClear_ = 1; loader_.redraw(); }
    if (cz == 1 && sayClear_) { sayClear_ = 0; loader_.redraw(); }
    const int slot = getInt(kSlot) - 1, zone = getInt(kAction);
    if (slot != slotSeen_) { slotSeen_ = slot; tell(0); }
    if (say_ && zone != say_ >> 4) tell(0);
    const int what = button_.poll(zone, getNormalised(kAction), 1);
    if (what < 0) return;
    mini::Kit k;
    if (what == 0) {
      if (!mini::readKit(mini::kitPath(dir, slot), k)) { tell(2 | zone << 4); return; }
      loader_.openKit(k.pads, [&] {
        for (int i = 0; i < numParams(); ++i) {
          if (!inKit(i)) continue;
          float v = param(i).def;
          for (const auto &x : k.values) if (x.first == param(i).id) v = x.second;
          set(i, v);
        }
        moves_.set(k.moves);
      });
      tell(1 | zone << 4);
    } else {
      const int n = getInt(kName);
      k.name = n ? param(kName).choices[(size_t)n] : loader_.firstName();
      k.pads = loader_.saved();
      k.moves = moves_.text();
      for (int i = 0; i < numParams(); ++i) if (inKit(i)) k.values.push_back({param(i).id, get(i)});
      const bool ok = mini::writeKit(mini::kitPath(dir, slot), k);
      if (ok) nameSlot(slot, k.name);
      tell((ok ? 1 : 3) | zone << 4);
    }
  }
  void tell(int what) { if (say_.exchange(what) != what) loader_.redraw(); }
  void nameSlot(int i, const std::string &n) {
    std::lock_guard<std::mutex> g(names_);
    if (name_[(size_t)i] != n) { name_[(size_t)i] = n; loader_.redraw(); }
  }

  mini::RestButton button_, clear_;
  std::atomic<int> sayClear_{0};
  int slotSeen_ = -1, namesIn_ = 0;
  std::atomic<int> say_{0};  // 1 done, 2 empty, 3 failed; and the choice it is about << 4
  std::atomic<bool> opened_{false};
  std::mutex names_;
  std::array<std::string, mini::kKits> name_;

  mini::Player player_;
  bc::PerfFx fx_;
  bc::SoundChain sound_;
  mini::Moves moves_{player_};
  int look_ = 0;
  double bpm_ = 120, free_ = 0;
  int idle_ = 0;
  bool high_ = false;
  mini::Loader loader_;  // last: its thread stops before anything it uses goes
};

}  // namespace

MPC_PLUGIN_ENTRY(ChoppageMini)
