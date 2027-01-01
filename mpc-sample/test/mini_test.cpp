// Tests Choppage Mini through its VST2 entry point, from a folder laid out as SXL lays it out.
//   ./mini_test <plugin .so> <card folder> [times longer to wait for loading]

#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include <unistd.h>

#include "mpc_vst2_abi.h"

static const float SR = 44100.f;
static int g_fail = 0, g_pass = 0;
#define CHECK(ok, ...) do { if (ok) ++g_pass; else { ++g_fail; if (g_fail < 40) { printf("FAIL  "); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static VstTimeInfo g_time;
static bool g_play = false;
static double g_beat = 0, g_tick = 0;  // g_tick: a host whose song position moves in steps
static VstIntPtr host(AEffect *, VstInt32 op, VstInt32, VstIntPtr, void *, float) {
  if (op == audioMasterVersion) return 2400;
  if (op == audioMasterGetTime) return (VstIntPtr)&g_time;
  return 0;
}
static float g_slow = 1;  // more time for the loader when a checker slows it down
typedef AEffect *(*Entry)(audioMasterCallback);
static Entry g_entry;
typedef std::vector<float> Buf;  // interleaved stereo
struct Ev { double t; int a, b, c; };

struct Synth {
  AEffect *e;
  Synth() {
    e = g_entry(host);
    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, SR);
    e->dispatcher(e, effSetBlockSize, 0, 512, nullptr, 0);
    e->dispatcher(e, effSetProgram, 0, 0, nullptr, 0);
    resume();
    settle();
  }
  ~Synth() { e->dispatcher(e, effClose, 0, 0, nullptr, 0); }
  void resume() { e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0); }
  void suspend() { e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0); }
  // The browser and loader work in real time on their own thread.
  void settle(int ms = 260) { ms = (int)(ms * g_slow); for (int i = 0; i < ms / 10; ++i) { usleep(10000); run(.003); } }
  // Turn a knob through its range until it shows t.
  bool find(const char *n, const char *t) {
    const int p = par(n);
    for (int i = 0; i < 40; ++i) { e->setParameter(e, p, (i + .5f) / 40.f); settle(60); if (text(p) == t) { settle(); return true; } }
    return false;
  }
  std::string name(int p) { char b[64] = {}; e->dispatcher(e, effGetParamName, p, 0, b, 0); return b; }
  std::string text(int p) { char b[64] = {}; e->dispatcher(e, effGetParamDisplay, p, 0, b, 0); return b; }
  int par(const char *n) { for (int i = 0; i < e->numParams; ++i) if (name(i) == n) return i; return -1; }
  bool has(const char *n) { return par(n) >= 0; }
  void set(const char *n, float v) { const int p = par(n); if (p >= 0) e->setParameter(e, p, v); }
  // Set a knob to the position whose text is t.
  void pick(const char *n, const char *t) {
    const int p = par(n);
    for (int i = 0; i <= 1200; ++i) { e->setParameter(e, p, i / 1200.f); if (text(p) == t) return; }
    CHECK(false, "%s has no '%s'", n, t);
  }
  void send(int a, int b, int c, int off = 0) {
    VstMidiEvent m = {}; m.type = kVstMidiType; m.byteSize = sizeof(m); m.deltaFrames = off;
    m.midiData[0] = (char)a; m.midiData[1] = (char)b; m.midiData[2] = (char)c;
    VstEvents ev = {}; ev.numEvents = 1; ev.events[0] = (VstEvent *)&m;
    e->dispatcher(e, effProcessEvents, 0, 0, &ev, 0);
  }
  // Runs for `secs`; ev in time order; knob called before every block.
  Buf run(double secs, std::vector<Ev> ev = {}, int block = 128, std::function<void(float)> knob = nullptr) {
    const int N = (int)(secs * SR);
    Buf o((size_t)N * 2);
    std::vector<float> l(block), r(block);
    size_t k = 0;
    for (int p = 0; p < N; p += block) {
      const int n = std::min(block, N - p);
      if (knob) knob(p / SR);
      g_time.flags = kVstTempoValid | (g_play ? kVstPpqPosValid | kVstTransportPlaying : 0);
      g_time.ppqPos = g_tick > 0 ? floor(g_beat / g_tick) * g_tick : g_beat;
      if (g_play) g_beat += n * g_time.tempo / 60.0 / SR;
      for (; k < ev.size() && ev[k].t * SR < p + n; ++k) send(ev[k].a, ev[k].b, ev[k].c, std::max(0, (int)(ev[k].t * SR) - p));
      std::fill(l.begin(), l.end(), 0.f); std::fill(r.begin(), r.end(), 0.f);
      float *b[2] = {l.data(), r.data()};
      e->processReplacing(e, b, b, n);
      for (int i = 0; i < n; ++i) { o[2 * (p + i)] = l[i]; o[2 * (p + i) + 1] = r[i]; }
    }
    return o;
  }
};

static uint32_t g_rng = 1;
static float rnd() { g_rng = g_rng * 1664525u + 1013904223u; return (int32_t)g_rng / 2147483648.f; }
static int ri(int n) { return std::min(n - 1, (int)((rnd() + 1.f) * .5f * n)); }
static bool finite(const Buf &b) {
  for (float x : b) { uint32_t u; memcpy(&u, &x, 4); if ((u & 0x7F800000u) == 0x7F800000u) return false; }
  return true;
}
static float peak(const Buf &b, float t0 = 0, float t1 = 1e9f) {
  float p = 0;
  for (size_t i = (size_t)(t0 * SR) * 2; i < b.size() && i < (double)t1 * SR * 2; ++i) p = std::max(p, fabsf(b[i]));
  return p;
}
static float rmsDb(const Buf &b, float t0, float t1) {
  double s = 0; size_t n = 0;
  for (size_t i = (size_t)(t0 * SR) * 2; i < b.size() && i < (size_t)(t1 * SR) * 2; ++i, ++n) s += (double)b[i] * b[i];
  return 10.f * log10f((float)(s / std::max<size_t>(n, 1)) + 1e-14f);
}
static float dcOf(const Buf &b, float t0, float t1) {
  double s = 0; size_t n = 0;
  for (size_t i = (size_t)(t0 * SR) * 2; i < b.size() && i < (size_t)(t1 * SR) * 2; i += 2, ++n) s += b[i];
  return fabsf((float)(s / std::max<size_t>(n, 1)));
}
// Click detector: the test chord has nothing above 250 Hz, so anything left
// after three 4 kHz high-passes is a click or zipper noise.
static float clickPeak(const Buf &b, float t0, float t1) {
  const float a = 1.f - expf(-6.2831853f * 4000.f / SR);
  float z[2][3] = {}, p = 0;
  for (size_t i = 0; i < b.size() / 2; ++i)
    for (int c = 0; c < 2; ++c) {
      float x = b[2 * i + c];
      for (int k = 0; k < 3; ++k) { z[c][k] += a * (x - z[c][k]); x -= z[c][k]; }
      if (i > t0 * SR && i < t1 * SR) p = std::max(p, fabsf(x));
    }
  return p;
}
static float db(float x) { return 20.f * log10f(x + 1e-9f); }

static void writeWav(const std::string &path, const Buf &b) {
  FILE *f = fopen(path.c_str(), "wb");
  if (!f) return;
  auto w32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
  auto w16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
  const uint32_t n = (uint32_t)b.size() * 2;
  fwrite("RIFF", 1, 4, f); w32(36 + n); fwrite("WAVEfmt ", 1, 8, f);
  w32(16); w16(1); w16(2); w32((uint32_t)SR); w32((uint32_t)SR * 4); w16(4); w16(16);
  fwrite("data", 1, 4, f); w32(n);
  for (float x : b) w16((uint16_t)(int16_t)lrintf(std::max(-1.f, std::min(1.f, x)) * 32767.f));
  fclose(f);
}

static double apart(const Buf &a, const Buf &b, double t0, double t1) {  // dB: how far b is from a
  double d = 0, r = 0;
  for (size_t i = (size_t)(t0 * SR) * 2; i < std::min({a.size(), b.size(), (size_t)(t1 * SR) * 2}); ++i) { d += pow(a[i] - b[i], 2); r += pow(a[i], 2); }
  return 10 * log10(d / (r + 1e-20) + 1e-20);
}
static const int P1 = 36;
// a fresh plugin with the plain sound, the song at its start (or stopped)
static double g_bpm = 174;
struct Mini : Synth { Mini(bool song = true) { pick("Sampler", "CLEAN"); g_play = false; run(.01); g_play = song; g_beat = 0; g_tick = 0; g_time.tempo = g_bpm; } ~Mini() { g_play = false; } };
typedef std::function<void(Synth &)> Setup;
static Buf solo(int p, double secs, bool song = true, Setup f = nullptr) { Mini m(song); if (f) f(m); return m.run(secs, {{0, 0x90, P1 + p, 100}}); }
static Buf play(double secs, std::vector<Ev> ev, bool song = true, Setup f = nullptr) { Mini m(song); if (f) f(m); return m.run(secs, ev); }

int main(int argc, char **argv) {
  void *l = dlopen(argv[1], RTLD_NOW);
  if (!l) { printf("%s\n", dlerror()); return 1; }
  g_entry = (Entry)dlsym(l, "VSTPluginMain");
  if (argc > 3) g_slow = (float)atof(argv[3]);
  const std::string card = argc > 2 ? argv[2] : "", own = card + "/SXL/VST2 Plugins/Twisted Genetics - VST - Choppage Mini/data/Breaks";
  g_time.tempo = 174; g_time.flags = kVstTempoValid;
  const double S = 60. / 174 / 4, G = .006;  // a 16th; a switch is done within 6 ms

  printf("1) Switching: against the other break having played all along\n");
  for (const char *fit : {"REPITCH", "KEEP"}) {
    Setup f = [&](Synth &s) { s.pick("Fit", fit); };
    const Buf a = solo(0, 6, true, f), b = solo(1, 6, true, f), c = solo(2, 6, true, f);
    CHECK(peak(a) > .2f && peak(b) > .2f && apart(a, b, 0, 6) > -10, "the breaks");
    for (double at : {S * 4, S * 4 + .031, S * 9 + .02, S * 33 + .003}) {
      const Buf o = play(6, {{0, 0x90, P1, 100}, {at, 0x90, P1 + 1, 100}, {at + 1.3, 0x90, P1 + 2, 1}}, true, f);
      const double x = apart(a, o, 0, at), y = apart(b, o, at + G, at + 1.3), z = apart(c, o, at + 1.3 + G, 6);
      printf("   %s, switched at step %.2f: %.0f, %.0f, %.0f dB\n", fit, at / S, x, y, z);
      CHECK(x < -90 && y < -90 && z < -90, "%s at %.3f: %.0f %.0f %.0f", fit, at, x, y, z);
    }
    // a gap, and joining a song that is already going
    Setup h = [&](Synth &s) { f(s); s.pick("Pads", "HOLD"); };
    const Buf o = play(6, {{0, 0x90, P1, 100}, {1, 0x80, P1, 0}, {2.1, 0x90, P1 + 1, 100}}, true, h);
    CHECK(peak(o, 1.01, 2.099) == 0.f && apart(b, o, 2.1 + G, 6) < -90, "%s: in time through a gap (%.0f dB)", fit, apart(b, o, 2.1 + G, 6));
  }
  { // the song stopped: the same, from the first press
    const Buf b = solo(1, 5, false), o = play(5, {{0, 0x90, P1, 100}, {1.234, 0x90, P1 + 1, 100}}, false); CHECK(apart(b, o, 1.24, 5) < -90, "stopped: %.0f", apart(b, o, 1.24, 5));
    const Buf q = play(9, {{0, 0x90, P1, 100}, {.5, 0x90, P1, 100}, {4, 0x90, P1 + 1, 100}}, false); Buf d(q.begin() + 2 * (size_t)(4 * SR), q.end()); CHECK(apart(b, d, .006, 4.9) < -60, "after a long silence: from the top (%.0f)", apart(b, d, .006, 4.9)); }
  auto later = [](const Buf &q, double t) { return Buf(q.begin() + 2 * (size_t)lrint(t * SR), q.end()); };
  { // SAME SPOT: picks up where the old one stopped
    const Buf b = solo(1, 6), o = play(6, {{0, 0x90, P1, 100}, {1, 0x80, P1, 0}, {2, 0x90, P1 + 1, 100}}, true, [](Synth &s) { s.pick("Pads", "HOLD"); s.pick("Switch", "SAME SPOT"); });
    const double d = apart(later(b, 1), later(o, 2), G, 3.9); printf("   SAME SPOT after a second's gap: %.0f dB\n", d); CHECK(d < -60, "same spot %.0f", d);
    const Buf r = play(6, {{0, 0x90, P1, 100}, {1, 0x90, P1 + 1, 100}}, true, [](Synth &s) { s.pick("Switch", "RESTART"); }); CHECK(apart(b, later(r, 1), G, 4.9) < -60, "restart %.0f", apart(b, later(r, 1), G, 4.9)); }

  printf("2) Pads\n");
  { const double bar = 4 * 60. / 174;
    Buf o = play(4, {{0, 0x90, P1, 100}, {.1, 0x80, P1, 0}, {2, 0x90, P1, 100}}); CHECK(peak(o, 1, 2) > .1f && peak(o, 2.01, 4) == 0.f, "LATCH");
    Setup h = [](Synth &s) { s.pick("Pads", "HOLD"); };
    const Buf a = solo(0, 4);
    o = play(4, {{0, 0x90, P1, 100}, {1, 0x90, P1 + 1, 100}, {2, 0x80, P1 + 1, 0}, {3, 0x80, P1, 0}}, true, h); CHECK(apart(a, o, 2 + G, 2.99) < -90 && peak(o, 3.01, 4) == 0.f, "HOLD: back to the one still held");
    Setup s1 = [](Synth &s) { s.pick("Pads", "ONE SHOT"); };
    o = play(5, {{0, 0x90, P1, 100}, {.1, 0x80, P1, 0}}, true, s1); CHECK(peak(o, 2 * bar - .4, 2 * bar) > .02f && peak(o, 2 * bar + .01, 5) == 0.f, "ONE SHOT");
    o = play(5, {{1, 0x90, P1, 100}}, true, s1); CHECK(peak(o, 0, 1) == 0.f && peak(o, 2 * bar + .01, 5) == 0.f, "ONE SHOT from the middle");
    o = play(5, {{0, 0x90, P1, 100}, {1, 0x90, P1 + 6, 100}}); CHECK(apart(solo(0, 5), o, 0, 5) < -90, "an empty pad stopped it");
    { Mini m; m.run(1, {{0, 0x90, P1, 100}}); g_play = false; const Buf q = m.run(1); CHECK(peak(q, .01, 1) == 0.f, "the song stopped"); }
    { Mini m; const Buf q = m.run(1, {{0, 0x90, P1 + 16, 100}}); CHECK(apart(solo(0, 1), q, 0, 1) < -90, "the next bank"); } }

  printf("3) Chance\n");
  { const Buf a = solo(0, 8);
    auto with = [&](float c, const char *hits, const char *sw) { return solo(0, 8, true, [&](Synth &s) { s.set("Chance", c); s.pick("Hits", hits); s.pick("Swap", sw); }); };
    for (const char *sw : {"SAME HIT", "SAME SPOT"}) {
      int n = 0, tot = 0; const Buf o = with(.3f, "ALL", sw), all = with(1, "ALL", sw), k = with(1, "KICKS", sw);
      for (double t = 0; t < 7.9; t += S, ++tot) n += apart(a, o, t + G, t + S) > -60;
      int kn = 0; for (double t = 0; t < 7.9; t += S) kn += apart(a, k, t + G, t + S) > -60;
      printf("   %s: 30 %% changed %d of %d steps, KICKS at 100 %% changed %d\n", sw, n, tot, kn); CHECK(n > tot / 10 && n < tot / 2, "30 %% changed %d of %d", n, tot); CHECK(kn > 8 && kn < tot * .6, "kicks changed %d", kn);
      CHECK(apart(a, all, 0, 8) > -12 && peak(all) > .2f, "100 %%"); } }

  printf("4) Effects\n");
  { const Buf a = solo(0, 6); const char *fx[] = {"STUTTER", "ROLL", "REVERSE", "TAPE STOP", "HALF TIME", "AKAIZE", "FILTER DIVE", "S950 DROP"};
    for (int i = 0; i < 8; ++i) { const Buf o = play(6, {{0, 0x90, P1, 100}, {1.1, 0x90, P1 + 8 + i, 100}, {2.3, 0x80, P1 + 8 + i, 0}}); const double in = apart(a, o, 1.2, 2.3), out = apart(a, o, 3, 6);
      printf("   %-12s %5.0f dB held, %5.0f dB after\n", fx[i], in, out); CHECK(apart(a, o, 0, 1.09) < -90 && in > -25 && out < -60, "%s: %.0f held, %.0f after", fx[i], in, out); }
    for (const char *p : {"Sampler", "Filter", "Stutter", "Roll", "Akaize"}) { auto one = [&](float v) { return play(3, {{0, 0x90, P1, 100}, {.5, 0x90, P1 + 8 + (p[1] == 'o' ? 1 : p[1] == 'k' ? 5 : 0), 100}}, true, [&](Synth &s) { s.set(p, v); }); }; CHECK(apart(one(.1f), one(.95f), 0, 3) > -25, "%s does nothing", p); } }

  printf("5) Clicks, on a dark tone (dB above 4 kHz)\n");
  if (!card.empty()) { std::vector<std::string> f;
    for (int i = 0; i < 2; ++i) { Buf t((size_t)(SR * 8 * 60. / 174) * 2); for (size_t k = 0; k < t.size() / 2; ++k) t[2 * k] = t[2 * k + 1] = .5f * sinf(6.2831853f * (i ? 97 : 130) * k / SR + i); f.push_back(own + (i ? "/0 Tone B.wav" : "/0 Tone A.wav")); writeWav(f.back(), t); }
    std::vector<Ev> sw; for (int i = 0; i < 40; ++i) sw.push_back({i * .0937, 0x90, P1 + i % 2, 100});
    struct { const char *n; Setup f; double tick; bool loop; } c[] = {{"switching", nullptr, 0, false}, {"switching, KEEP", [](Synth &s) { s.pick("Fit", "KEEP"); }, 0, false}, {"RESTART", [](Synth &s) { s.pick("Switch", "RESTART"); }, 0, false}, {"song in 1/96 steps", nullptr, 1 / 96., false}, {"song loops", nullptr, 0, true}, {"Chance", [](Synth &s) { s.set("Chance", 1); }, 0, false}, {"ping-pong 1/8", [](Synth &s) { s.pick("Every", "1/8"); }, 0, false}};
    for (auto &x : c) { Mini m; if (x.f) x.f(m); g_tick = x.tick; const Buf o = m.run(3.8, sw, 128, [&](float) { if (x.loop && g_beat >= 1.7) g_beat -= 1.7; }); const float d = db(clickPeak(o, .05f, 3.8f) / peak(o)); printf("   %-20s %6.1f\n", x.n, d); CHECK(d < -38, "%s clicks: %.1f", x.n, d); }
    for (auto &p : f) remove(p.c_str()); }

  printf("6) Loading\n");
  if (!card.empty()) {
    auto save = [](Synth &s) { void *c = nullptr; const VstIntPtr n = s.e->dispatcher(s.e, effGetChunk, 0, 0, &c, 0); return std::vector<char>((char *)c, (char *)c + n); };
    auto load = [](Synth &s, const std::vector<char> &c) { s.e->dispatcher(s.e, effSetChunk, 0, (VstIntPtr)c.size(), (void *)c.data(), 0); s.settle(1500); };
    auto t = [](Synth &s, const char *n) { return s.text(s.par(n)); };
    auto hit = [](Synth &s, int p) { s.run(.05, {{0, 0x90, P1 + p, 100}}); s.settle(); };
    std::vector<char> pj; Buf was[3];
    { Mini m(false); hit(m, 1); CHECK(t(m, "Pad") == "HIT 2" && t(m, "Break") == "Demo B 160" && t(m, "Bars") == "AUTO 2", "%s %s %s", t(m, "Pad").c_str(), t(m, "Break").c_str(), t(m, "Bars").c_str());
      hit(m, 6); CHECK(t(m, "Break") == "EMPTY", "pad 7: %s", t(m, "Break").c_str());
      CHECK(m.find("Place", "Samples") && m.find("Folder", "Deep"), "folders"); CHECK(t(m, "Break") == "EMPTY", "looking loaded something"); m.set("Break", .9f); m.settle(600); m.set("Break", .2f); m.settle(600); CHECK(t(m, "Break") == "Only One", "loaded %s", t(m, "Break").c_str());
      hit(m, 0); CHECK(t(m, "Place") == "MY BREAKS" && t(m, "Break") == "Demo A 170", "pad 1 again: %s %s", t(m, "Place").c_str(), t(m, "Break").c_str());
      m.pick("Pad", "3"); m.settle(); CHECK(t(m, "Break") == "Demo C 174", "pad 3 by knob: %s", t(m, "Break").c_str()); m.pick("Bars", "4"); m.settle(600); hit(m, 1); CHECK(t(m, "Pad") == "3" && t(m, "Bars") == "4", "pad 3 stays: %s", t(m, "Bars").c_str());
      pj = save(m); }
    { Mini m; load(m, pj); CHECK(t(m, "Pad") == "3" && t(m, "Bars") == "4", "opened: %s %s", t(m, "Pad").c_str(), t(m, "Bars").c_str()); m.set("Pad", 0); m.settle(); hit(m, 6); CHECK(t(m, "Break") == "Only One" && t(m, "Folder") == "Deep", "opened pad 7: %s", t(m, "Break").c_str());
      m.pick("Fill", "FILL 8"); m.run(.1); CHECK(t(m, "Break") == "Only One", "Fill at once"); CHECK(m.find("Folder", "Kit"), "Kit"); m.pick("Fill", "-"); m.settle(); m.pick("Fill", "FILL 8"); m.settle(1800); CHECK(t(m, "Fill") == "FILLED", "fill says %s", t(m, "Fill").c_str()); hit(m, 7); CHECK(t(m, "Break") == "Kit 18", "pad 8: %s", t(m, "Break").c_str()); }
    CHECK(rename((card + "/Samples/Kit/Deep/Only One.wav").c_str(), (card + "/gone").c_str()) == 0, "mv");
    { Mini m; load(m, pj); m.set("Pad", 0); hit(m, 6); CHECK(t(m, "Break") == "MISSING", "missing: %s", t(m, "Break").c_str()); CHECK(save(m) == save(m) && std::string(save(m).data(), save(m).size()).find("Only One") != std::string::npos, "the missing file is forgotten"); hit(m, 0); CHECK(peak(m.run(.5)) > .1f, "the others play"); }
    rename((card + "/gone").c_str(), (card + "/Samples/Kit/Deep/Only One.wav").c_str());
    { std::vector<char> bad = pj; for (size_t i = 40; i < bad.size(); ++i) bad[i] = (char)(i * 37); Mini m; load(m, bad); CHECK(finite(m.run(.5, {{0, 0x90, P1, 100}})), "a damaged project"); } }

  printf("6b) Ping-pong\n");
  for (const char *fit : {"REPITCH", "KEEP"}) { Setup f = [&](Synth &s) { s.pick("Fit", fit); }; std::vector<Buf> a; for (int p = 0; p < 4; ++p) a.push_back(solo(p, 6, true, f));
    auto order = [&](const char *every, const char *with, float odds, double turn, std::vector<Ev> ev, double from) { const Buf o = play(6, ev, true, [&](Synth &s) { f(s); s.pick("Every", every); s.pick("With", with); s.set("Odds", odds); });
      std::string r; for (double t = from; t + turn < 5.9; t += turn) { char c = '?'; for (int p = 0; p < 4; ++p) if (apart(a[p], o, t + G, t + turn - .001) < -90) c = (char)('1' + p); r += c; } return r; };
    const double B = 60. / 174; auto same = [&](const std::string &got, const std::string &unit, const char *n) { std::string w; while (w.size() < got.size()) w += unit; w.resize(got.size()); printf("   %s %-8s %s\n", fit, n, got.c_str()); CHECK(got == w, "%s %s: %s", fit, n, got.c_str()); };
    same(order("1/4", "LAST", 1, B, {{0, 0x90, P1 + 2, 100}, {B * .5, 0x90, P1, 100}}, B), "31", "LAST"); same(order("1/2", "PAD 4", 1, 2 * B, {{0, 0x90, P1, 100}}, 0), "14", "PAD 4"); same(order("1/8", "ALL", 1, B / 2, {{0, 0x90, P1 + 1, 100}}, 0), "2341", "ALL");
    same(order("1/4", "LAST", 0, B, {{0, 0x90, P1, 100}}, 0), "1", "Odds 0"); same(order("1/4", "PAD 7", 1, B, {{0, 0x90, P1, 100}}, 0), "1", "empty"); const std::string r = order("1/4", "RANDOM", 1, B, {{0, 0x90, P1, 100}}, 0); printf("   %s RANDOM   %s\n", fit, r.c_str()); CHECK(r.find('?') == std::string::npos, "RANDOM %s", r.c_str()); for (size_t i = 1; i < r.size(); ++i) CHECK(r[i] != r[i - 1], "RANDOM repeats: %s", r.c_str()); }
  { const double bar = 4 * 60. / 174; Mini m; m.pick("Pads", "ONE SHOT"); m.pick("Every", "1/4"); const Buf o = m.run(5, {{0, 0x90, P1, 100}}); CHECK(peak(o, 2 * bar - .4, 2 * bar) > .02f && peak(o, 2 * bar + .01, 5) == 0.f, "ONE SHOT with ping-pong"); }

  if (!card.empty()) { Mini m; m.run(.05, {{0, 0x90, P1, 100}}); m.settle(); const std::string d = card + "/RESAMPLES"; CHECK(system(("mkdir '" + d + "' && cp '" + own + "/Demo C 174.wav' '" + d + "/R01 Think 174.wav'").c_str()) == 0, "cp"); m.settle(3500); CHECK(m.text(m.par("Break")) == "Demo A 170" && m.text(m.par("Place")) == "MY BREAKS", "a new folder moved the knobs"); CHECK(m.find("Place", "RESAMPLES"), "a new folder isn't there"); m.set("Break", .9f); m.settle(600); m.set("Break", .2f); m.settle(600); CHECK(m.text(m.par("Break")) == "R01 Thi..74" && m.text(m.par("Bars")) == "AUTO 2", "resample: %s, %s", m.text(m.par("Break")).c_str(), m.text(m.par("Bars")).c_str()); CHECK(system(("rm -r '" + d + "'").c_str()) == 0, "rm"); }

  printf("6c) Kits\n");
  if (!card.empty()) {
    auto t = [](Synth &s, const char *n) { return s.text(s.par(n)); };
    auto hit = [](Synth &s, int p) { s.run(.05, {{0, 0x90, P1 + p, 100}}); s.settle(); };
    auto act = [](Synth &s, const char *w) { s.pick("Action", "-"); s.settle(60); s.pick("Action", w); s.settle(1500); };
    Buf was; const std::string file = own + "/../Kit 5.kit";
    { Mini m; m.pick("Every", "1/2"); m.set("Chance", .25f); m.pick("Switch", "RESTART"); m.pick("Pad", "4"); m.settle(); m.pick("Bars", "1"); m.settle(600); m.set("Slot", 4 / 31.f); m.settle(60); CHECK(t(m, "Slot") == "5 Empty", "slot: %s", t(m, "Slot").c_str()); act(m, "LOAD"); CHECK(t(m, "Action") == "EMPTY" && t(m, "Every") == "1/2", "an empty slot: %s", t(m, "Action").c_str());
      act(m, "SAVE"); CHECK(t(m, "Action") == "SAVED" && t(m, "Slot") == "5 Demo A 170", "save: %s %s", t(m, "Action").c_str(), t(m, "Slot").c_str()); }
    { Mini m; CHECK(m.find("Place", "Samples") && m.find("Folder", "Kit"), "Kit folder"); m.pick("Fill", "FILL 8"); m.settle(1800); m.set("Pad", 0); hit(m, 7); CHECK(t(m, "Break") == "Kit 18", "filled: %s", t(m, "Break").c_str()); hit(m, 7); m.set("Slot", 4 / 31.f); m.settle(60); m.pick("Action", "LOAD"); m.run(.1); CHECK(t(m, "Every") == "OFF", "loaded at a touch"); m.settle(1800);
      CHECK(t(m, "Action") == "LOADED" && t(m, "Every") == "1/2" && t(m, "Chance") == "25%" && t(m, "Switch") == "RESTART", "load: %s %s %s", t(m, "Action").c_str(), t(m, "Every").c_str(), t(m, "Chance").c_str()); CHECK(t(m, "Break") == "EMPTY", "pad 8 after the kit: %s", t(m, "Break").c_str()); m.pick("Pad", "4"); m.settle(); CHECK(t(m, "Bars") == "1" && t(m, "Break") == "Demo D 136", "pad 4 after the kit: %s %s", t(m, "Bars").c_str(), t(m, "Break").c_str());
      m.pick("Every", "OFF"); m.settle(1200); CHECK(t(m, "Every") == "OFF", "loaded twice"); }
    { Mini m; m.run(.05, {{0, 0x90, P1, 100}}); m.set("Slot", 4 / 31.f); m.pick("Action", "LOAD"); Buf o; for (int i = 0; i < (int)(180 * g_slow); ++i) { usleep(10000); const Buf x = m.run(.01); CHECK(finite(x) && peak(x) <= .971f, "a kit while playing"); o = x; } CHECK(t(m, "Action") == "LOADED", "while playing: %s", t(m, "Action").c_str()); CHECK(peak(m.run(1)) > .1f, "it plays on"); }
    { FILE *f = fopen(file.c_str(), "wb"); fputs("Choppage Mini kit 1\nname=Half", f); fclose(f); Mini m; m.set("Slot", 4 / 31.f); act(m, "LOAD"); CHECK(t(m, "Action") == "EMPTY" && peak(m.run(.5, {{0, 0x90, P1, 100}})) > .1f, "a cut short kit: %s", t(m, "Action").c_str()); }
    remove(file.c_str()); }

  printf("6d) Moves\n");
  g_bpm = 175;  // a beat is 15120 samples exactly
  { const double B = 60. / 175; std::vector<Buf> a; for (int p = 0; p < 4; ++p) a.push_back(solo(p, 14));
    auto who = [&](const Buf &o, double from, double to, double turn) { std::string r; for (double t = from; t + turn <= to + .001; t += turn) { char c = peak(o, t + G, t + turn - .002) < 1e-6f ? '-' : '?'; if (c == '?') for (int p = 0; p < 4; ++p) if (apart(a[p], o, t + G, t + turn - .002) < -85) c = (char)('1' + p); r += c; } return r; };
    auto eq = [&](const std::string &g, const std::string &w, const char *n) { printf("   %-26s %s\n", n, g.c_str()); CHECK(g == w, "%s: %s, not %s", n, g.c_str(), w.c_str()); };
    Setup L1 = [](Synth &s) { s.pick("Moves", "LISTEN"); s.pick("Length", "1 BAR"); };
    eq(who(play(8, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}, {2 * B, 0x90, P1 + 2, 100}}, true, L1), 0, 16 * B, B), "1233123312331233", "a bar, looped");
    eq(who(play(8, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}, {2 * B, 0x90, P1 + 1, 100}, {3 * B, 0x90, P1 + 3, 100}}, true, L1), 0, 16 * B, B), "12-412-412-412-4", "with a stop");
    eq(who(play(9, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}, {10 * B, 0x90, P1 + 3, 100}, {12 * B, 0x90, P1 + 2, 100}}, true, L1), 0, 22 * B, B), "1222122212443344334433", "a new take over it");
    eq(who(play(8, {{0, 0x90, P1, 100}, {.5 * B, 0x80, P1, 0}, {B, 0x90, P1 + 1, 100}, {2 * B, 0x90, P1 + 2, 100}, {3 * B, 0x80, P1 + 2, 0}}, true, [&](Synth &s) { L1(s); s.pick("Pads", "HOLD"); }), 0, 12 * B, B / 2), "1-2233221-2233221-223322", "HOLD, one left held");
    eq(who(play(8, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}}, true, [](Synth &s) { s.pick("Length", "1 BAR"); }), 0, 12 * B, B), "122222222222", "OFF");
    { Mini m; L1(m); m.run(6 * B, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}}); g_beat = 9; Buf o = m.run(3 * B); const Buf c = later(a[1], 9 * B), d = later(a[0], 12 * B); CHECK(apart(c, o, G, 3 * B - .01) < -60, "a jump in the song: %.0f", apart(c, o, G, 3 * B - .01));
      g_play = false; CHECK(peak(m.run(1), .02, 1) < 1e-6f, "the song stopped"); g_play = true; g_beat = 0; o = m.run(3); eq(who(o, 0, 8 * B, B), "12221222", "stopped and started"); g_beat = 8; m.run(.01);
      m.pick("Moves", "LOCK"); g_beat = 0; o = m.run(3, {{1.5 * B, 0x90, P1 + 3, 100}}); eq(who(o, 0, 8 * B, B / 2), "1124444411222222", "LOCK, a pad over it");
      void *ch = nullptr; const VstIntPtr n = m.e->dispatcher(m.e, effGetChunk, 0, 0, &ch, 0); const std::vector<char> pj((char *)ch, (char *)ch + n); Mini q; g_play = false; q.e->dispatcher(q.e, effSetChunk, 0, n, (void *)pj.data(), 0); q.settle(1500); CHECK(q.text(q.par("Moves")) == "LOCK", "project: %s", q.text(q.par("Moves")).c_str()); g_play = true; g_beat = 0; eq(who(q.run(3), 0, 8 * B, B), "12221222", "from a project");
      g_play = false; q.run(.1); const Buf f = q.run(3, {{.5, 0x90, P1 + 5, 100}}); CHECK(peak(f, 0, .5) < 1e-6f && peak(f, .5, 3) > .1f, "LOCK with the song stopped"); }
    { Mini m; L1(m); m.run(5 * B, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}}); m.run(7 * B, {{0, 0x90, P1 + 2, 100}}); auto press = [&](const char *w) { g_play = false; m.pick("Clear", w); m.settle(900); const std::string r = m.text(m.par("Clear")); m.pick("Clear", "-"); m.settle(60); g_play = true; g_beat = 0; return r; };
      CHECK(press("LAST") == "UNDONE", "says UNDONE"); eq(who(m.run(3), 0, 8 * B, B), "12221222", "Clear LAST"); press("LAST"); eq(who(m.run(3), 0, 8 * B, B), "33333333", "and again"); press("ALL"); eq(who(m.run(3), 0, 4 * B, B), "----", "Clear ALL"); CHECK(m.text(m.par("Moves")) == "LISTEN", "after ALL: %s", m.text(m.par("Moves")).c_str()); }
    { const Buf o = play(14, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 8, 100}, {2 * B, 0x80, P1 + 8, 0}, {5 * B, 0x90, P1 + 12, 100}, {6 * B, 0x80, P1 + 12, 0}, {7.5 * B, 0x90, P1 + 10, 100}, {9 * B, 0x80, P1 + 10, 0}}, true, [&](Synth &s) { s.pick("Moves", "LISTEN"); s.pick("Length", "2 BARS"); });
      const Buf one = later(o, 8 * B), two = later(o, 16 * B); printf("   effects, second and third time round: %.0f dB apart\n", apart(one, two, .02, 8 * B - .05)); CHECK(apart(one, two, .02, 8 * B - .05) < -40, "effects repeat"); CHECK(apart(a[0], o, 9 * B + .01, 10 * B - .01) > -25, "the stutter is in the loop"); CHECK(apart(a[0], o, 8 * B + .02, 9 * B - .01) < -60, "an effect hangs over the join"); }
    { const Buf o = play(6, {{.3, 0x90, P1, 100}, {.3 + B, 0x90, P1 + 1, 100}}, false, L1); const Buf q = later(o, .3); CHECK(apart(later(q, 8 * B), q, 0, 1e9) > -200 && apart(solo(0, 1, false), q, .006, B - .01) < -60 && peak(o, 5, 6) > .1f, "the song stopped: free"); } }
  if (!card.empty()) { const double B = 60. / 175; Mini m; m.pick("Moves", "LISTEN"); m.pick("Length", "1 BAR"); m.run(6 * B, {{0, 0x90, P1, 100}, {B, 0x90, P1 + 1, 100}}); g_play = false; m.set("Slot", 6 / 31.f); m.settle(60); m.pick("Action", "SAVE"); m.settle(1200); CHECK(m.text(m.par("Action")) == "SAVED", "save"); Mini q; q.pick("Pad", "2"); g_play = false; q.set("Slot", 6 / 31.f); q.settle(60); q.pick("Action", "LOAD"); q.settle(1800); CHECK(q.text(q.par("Action")) == "LOADED" && q.text(q.par("Moves")) == "LISTEN", "kit: %s", q.text(q.par("Moves")).c_str()); q.pick("Sampler", "CLEAN"); g_play = true; g_beat = 0; const Buf o = q.run(3); CHECK(apart(solo(0, 3), o, G, B - .002) < -80 && apart(solo(1, 3), o, B + G, 4 * B - .002) < -80, "a kit keeps the take"); remove((own + "/../Kit 7.kit").c_str()); }

  g_bpm = 174;
  printf("7) Anything goes\n");
  for (int r = 0; r < 12; ++r) { Mini m(r % 3 != 0); g_rng = (uint32_t)r + 5; for (int s = 0; s < 40; ++s) { std::vector<Ev> ev; for (int i = 0; i < 12; ++i) ev.push_back({i * .01, ri(3) ? 0x90 : 0x80, P1 + ri(16), ri(128)});
      for (int i = 0; i < 3; ++i) { const int p = ri(m.e->numParams); if (p != m.par("Action") && (p < 6 || p > 8 || !ri(4))) m.e->setParameter(m.e, p, ri(101) / 100.f); } if (!ri(8)) g_beat = ri(64) / 3.; if (!ri(6)) g_play = !g_play; g_time.tempo = 60 + ri(200); const int bl[] = {1, 16, 77, 128, 512};
      const Buf o = m.run(.15, ev, bl[ri(5)]); CHECK(finite(o) && peak(o) <= .971f, "round %d: %.2f", r, peak(o)); } m.settle(200); }
  g_time.tempo = 174;
  { Mini m; for (int p = 0; p < m.e->numParams; ++p) for (int i = 0; i <= 50; ++i) { m.e->setParameter(m.e, p, i / 50.f); const std::string x = m.text(p); CHECK(!x.empty() && x.size() <= (m.name(p) == "Slot" ? 14u : 11u), "%s: %s", m.name(p).c_str(), x.c_str()); } }
  { Mini m; m.set("Chance", .5f); m.pick("Sampler", "S950"); m.set("Filter", .3f); std::vector<Ev> ev; for (int i = 0; i < 200; ++i) ev.push_back({i * .05, 0x90, P1 + i % 4, 100}); ev.push_back({9.99, 0x90, P1 + 13, 100}); const auto t = std::chrono::steady_clock::now(); m.run(10, ev); const double c = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() * 10; printf("8) CPU, switching 20 times a second: %.2f %% of real time on this machine\n", c); CHECK(c < 15, "CPU"); }
  printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
