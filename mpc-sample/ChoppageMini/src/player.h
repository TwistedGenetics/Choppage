// player.h - eight breaks that always know where they would be, and one that you hear.
//
// All breaks share one running position in beats. A pad only chooses which break is heard, so
// a switch in the middle of a snare carries on in the middle of the other break's snare.
// A "head" reads one break; changing what is heard starts a new head and fades the old one out.
#pragma once

#include "choppage/Model.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace mini {

constexpr double kRate = 44100.0;
constexpr int kPads = 8;

// A loaded break. Made on the loader's thread; the audio thread only reads it, and counts who does.
struct Break {
  bc::SampleData wav;
  bc::SliceTable cuts;
  std::array<bc::Badge, bc::kMaxSlices> badge{};
  int bars = 2;
  std::atomic<int> users{0};
  uint64_t retiredAt = 0;

  double beats() const { return bars * 4.0; }
  int frames() const { return wav.numSamples; }
  double bpm() const { return beats() * 60.0 * wav.sampleRate / frames(); }
  int cutAt(double src) const { return cuts.sliceAt((int)src); }
  double cutStart(int k) const { return cuts.count ? cuts.starts[(size_t)k] : 0; }
  double cutEnd(int k) const { return k + 1 < cuts.count ? cuts.starts[(size_t)k + 1] : frames(); }
  float at(int ch, double p) const {  // 4-point, and past either end the last sample is held
    const int i = (int)std::floor(p), n = frames() - 1;
    const float t = (float)(p - i), *d = wav.data(ch);
    auto s = [&](int k) { return d[k < 0 ? 0 : (k > n ? n : k)]; };
    const float a = s(i - 1), b = s(i), c = s(i + 1), e = s(i + 2);
    const float c1 = 0.5f * (c - a), c2 = a - 2.5f * b + 2.f * c - 0.5f * e, c3 = 0.5f * (e - a) + 1.5f * (b - c);
    return ((c3 * t + c2) * t + c1) * t + b;
  }
};

enum { kInTime, kSameSpot, kRestart };
enum { kLatch, kHold, kOneShot };
enum { kAll, kKicks, kSnares, kKickSnare, kHats };
enum { kSameHit, kSamePlace };
enum { kLast, kRoundAll, kRandom, kPadOne };  // ping-pong with: the pad played before, all in turn, any, or pad 1..8

class Player {
 public:
  struct Knobs {
    int change = kInTime, pads = kLatch;
    float chance = 0.f;
    int hits = kAll, from = kSameHit;
    bool keepPitch = false;
    double every = 0.0;  // ping-pong: beats each turn, 0 off
    int with = kLast;
    float odds = 1.f;
  } k;
  std::atomic<Break *> pad[kPads] = {};
  std::atomic<int> lastPad{0};

  void reset() {
    for (Head &h : h_) drop(h);
    sounding_ = false; held_ = 0; before_ = -1; shotEnd_ = -1; clock_ = at_ = 0; offset_ = spot_ = 0; quiet_ = 1e9; wasSong_ = false; half_ = false; seen_ = nullptr;
  }

  // Once a block. beat < 0: the song isn't playing.
  void block(double bpm, double beat, int frames) {
    step_ = bpm / 60.0 / kRate;
    const bool song = beat >= 0.0;
    pull_ = 1.0;
    if (song) {
      const double off = beat - clock_;
      if (!wasSong_ || std::fabs(off) > 0.06) {  // started, looped or moved: go there
        jumped_ = true;
        const double was = clock_ + offset_;
        clock_ = beat;
        if (k.change != kInTime && sounding_) offset_ -= off;  // these don't follow the bar
        else { offset_ = 0.0; if (sounding_) listen(); }
        if (shotEnd_ >= 0.0) shotEnd_ += clock_ + offset_ - was;
      } else {
        pull_ = 1.0 + std::max(-0.004, std::min(0.004, off / (bpm / 60.0 * 0.25)));  // drawn in over a quarter second
      }
    } else if (wasSong_) {
      stop();  // the song stopped: so do the breaks
    }
    wasSong_ = song;
    (void)frames;
  }

  // What came of it: 0-7 that break is heard, 8 silence, -1 nothing changed.
  int press(int p) {
    Break *b = pad[p].load(std::memory_order_acquire);
    lastPad.store(p, std::memory_order_relaxed);
    if (!b) return -1;
    if (k.pads == kLatch && sounding_ && p == cur_) { stop(); return 8; }
    if (held_ < kPads) { for (int i = 0; i < held_; ++i) if (stack_[i] == p) { for (int j = i; j + 1 < held_; ++j) stack_[j] = stack_[j + 1]; --held_; break; } stack_[held_++] = p; }
    change(p);
    return p;
  }
  int release(int p) {
    for (int i = 0; i < held_; ++i) if (stack_[i] == p) { for (int j = i; j + 1 < held_; ++j) stack_[j] = stack_[j + 1]; --held_; break; }
    if (k.pads != kHold || !sounding_ || p != cur_) return -1;
    while (held_ > 0 && !pad[stack_[held_ - 1]].load()) --held_;
    if (held_ > 0) { change(stack_[held_ - 1]); return cur_; }  // still holding another: back to it
    stop();
    return 8;
  }
  void play(int p) { change(p); }
  void letGo() { held_ = 0; }
  bool loaded(int p) const { return pad[p].load(std::memory_order_acquire) != nullptr; }
  int chosen() const { return cur_; }
  double clock() const { return clock_; }
  double beat() const { return step_ * pull_; }  // that the next sample takes
  bool takeJump() { const bool j = jumped_; jumped_ = false; return j; }
  void stop() {
    if (!sounding_) return;
    spot_ = clock_ + offset_;
    sounding_ = false;
    quiet_ = 0.0;
    half_ = false;
    for (Head &h : h_) h.on = false;
  }
  // Half time: the position runs at half speed while held, then jumps back to where it would have been.
  void halfTime(bool on) {
    if (on == half_) return;
    half_ = on;
    if (on) back_ = offset_;
    else { offset_ = back_; if (sounding_) listen(); }
  }
  bool sounding() const { return sounding_; }
  bool busy() const { for (const Head &h : h_) if (h.b) return true; return sounding_; }

  void next(float &l, float &r) {
    l = r = 0.f;
    const double d = step_ * pull_;
    if (sounding_) {
      turns();
      if (!pad[ear_].load(std::memory_order_acquire)) ear_ = cur_;
      Break *b = pad[ear_].load(std::memory_order_acquire);
      if (!b || (shotEnd_ >= 0.0 && clock_ + offset_ >= shotEnd_ - 1e-9)) stop();
      else {
        if (b != seen_) listen();  // another WAV on this pad
        double at = loopAt(b);
        if (at < at_ - 1e-9 || at * srcPerBeat(b) >= cutTo_) hit(b, at, at < at_ - 1e-9);
        at_ = at;
      }
    } else {
      quiet_ += d;
    }
    for (Head &h : h_) {
      if (!h.b) continue;
      if (h.on && h.src >= h.end - 0.003 * h.b->wav.sampleRate && h.end < h.b->frames()) h.on = false;  // only its own hit
      h.gain += h.on ? h.rise : -1.f / 176.f;  // 4 ms out
      if (h.gain >= 1.f) h.gain = 1.f;
      if (h.gain <= 0.f) { drop(h); continue; }
      l += h.gain * h.b->at(0, h.src);
      r += h.gain * h.b->at(1, h.src);
      h.src += h.perBeat > 0.0 ? h.perBeat * d * (half_ ? 0.5 : 1.0) : h.b->wav.sampleRate / kRate;
    }
    clock_ += d;
    if (half_ && sounding_) offset_ -= 0.5 * d;
  }

 private:
  struct Head { Break *b = nullptr; double src = 0, end = 0, perBeat = 0; float gain = 0.f, rise = 0.f; bool on = false; };

  static double srcPerBeat(const Break *b) { return b->frames() / b->beats(); }
  double loopAt(const Break *b) const { const double p = clock_ + offset_, n = b->beats(); return p - std::floor(p / n) * n; }

  void drop(Head &h) { if (h.b) h.b->users.fetch_sub(1, std::memory_order_release); h = Head(); }

  void change(int p) {
    Break *b = pad[p].load(std::memory_order_acquire);
    if (!b) return;
    if (k.change == kRestart) offset_ = -clock_;
    else if (!sounding_) {
      if (k.change == kSameSpot) offset_ = spot_ - clock_;
      else if (wasSong_) offset_ = 0.0;
      else if (quiet_ > 8.0) offset_ = -clock_;  // a fresh start: from the top
    }
    if (p != cur_ && started_) before_ = cur_;
    cur_ = ear_ = p;
    started_ = true;
    sounding_ = true;
    half_ = false;
    every_ = k.every;
    turn_ = first_ = turnNow();  // the pad you hit has the first turn
    shotEnd_ = -1.0;
    if (k.pads == kOneShot) { const double left = b->beats() - loopAt(b); shotEnd_ = clock_ + offset_ + left + (left < 1.0 ? b->beats() : 0.0); }  // to its end; a last scrap goes round again
    listen();
  }

  // Ping-pong: turns of equal length on the beat; the pad you hit has the even ones.
  long long turnNow() const { return every_ > 0.0 ? (long long)std::floor((clock_ + offset_) / every_ + 1e-7) : 0; }
  void turns() {
    if (k.every != every_) { every_ = k.every; turn_ = first_ = turnNow(); hear(cur_); return; }
    if (every_ <= 0.0) return;
    const long long t = turnNow();
    if (t == turn_) return;
    turn_ = t;
    hear(whose(t - first_));
  }
  void hear(int p) { if (p != ear_) { ear_ = p; listen(); } }
  int whose(long long n) {
    int o[kPads], c = 0;  // the loaded pads, from the one you hit
    for (int i = 0; i < kPads; ++i) { const int p = (cur_ + i) % kPads; if (pad[p].load(std::memory_order_acquire)) o[c++] = p; }
    if (c < 2 || o[0] != cur_) return cur_;
    int p = cur_;
    if (k.with == kRoundAll) p = o[((n % c) + c) % c];
    else if (k.with == kRandom) { do p = o[std::min(c - 1, (int)(random() * c))]; while (p == ear_); }
    else if (n & 1) p = k.with >= kPadOne ? k.with - kPadOne : (before_ >= 0 && before_ != cur_ ? before_ : o[1]);
    if (!pad[p].load(std::memory_order_acquire)) return cur_;
    return p != cur_ && random() >= k.odds ? cur_ : p;
  }

  // What is heard from here on is the current break, wherever it has got to.
  void listen() {
    Break *b = pad[ear_].load(std::memory_order_acquire);
    seen_ = b;
    swapped_ = false;
    if (!b) return;
    at_ = loopAt(b);
    const double src = at_ * srcPerBeat(b);
    const int c = b->cutAt(src);
    cutTo_ = b->cutEnd(c);
    main(b, c, at_);
  }
  void main(Break *b, int c, double at) {
    const double src = at * srcPerBeat(b);
    if (!k.keepPitch) { start(b, src, b->frames(), srcPerBeat(b)); return; }
    const double into = (src - b->cutStart(c)) / srcPerBeat(b) / (step_ * kRate) * b->wav.sampleRate;  // at its own speed
    start(b, b->cutStart(c) + into, b->cutEnd(c), 0.0);
  }

  // The current break reached its next hit.
  void hit(Break *b, double at, bool wrapped) {
    const int c = b->cutAt(at * srcPerBeat(b) + 1e-6);
    cutTo_ = b->cutEnd(c);
    if (k.chance > 0.f && wanted(b->badge[(size_t)c]) && random() < k.chance && swap(b, c, at)) { swapped_ = true; return; }
    if (k.keepPitch != keep_ || k.keepPitch || wrapped || swapped_) { keep_ = k.keepPitch; main(b, c, at); }
    swapped_ = false;
  }
  bool wanted(bc::Badge g) const {
    const bool kick = g == bc::Badge::kick, snare = g == bc::Badge::snare;
    switch (k.hits) { case kKicks: return kick; case kSnares: return snare; case kKickSnare: return kick || snare; case kHats: return !kick && !snare; default: return true; }
  }
  // This hit comes from another break: its nearest hit of the same kind, or whatever it has at this place.
  bool swap(Break *b, int c, double at) {
    Break *o[kPads];
    int n = 0;
    for (int i = 0; i < kPads; ++i) if (i != ear_) if (Break *x = pad[i].load(std::memory_order_acquire)) o[n++] = x;
    if (!n) return false;
    Break *x = o[std::min(n - 1, (int)(random() * n))];
    if (k.from == kSameHit) {
      int best = -1;
      double far = 1e9;
      for (int i = 0; i < x->cuts.count; ++i) {
        if (x->badge[(size_t)i] != b->badge[(size_t)c]) continue;
        const double e = std::fabs(std::fmod(x->cutStart(i) / srcPerBeat(x), 4.0) - std::fmod(at, 4.0)), w = std::min(e, 4.0 - e);
        if (w < far) { far = w; best = i; }
      }
      if (best >= 0) { start(x, x->cutStart(best), x->cutEnd(best), k.keepPitch ? 0.0 : srcPerBeat(x)); return true; }
    }
    const double a = std::fmod(at, x->beats());
    main(x, x->cutAt(a * srcPerBeat(x) + 1e-6), a);
    return true;
  }
  void start(Break *b, double src, double end, double perBeat) {
    Head *to = nullptr;
    for (Head &h : h_) { h.on = false; if (!h.b) to = &h; }
    if (!to) { to = &h_[0]; for (Head &h : h_) if (h.gain < to->gain) to = &h; drop(*to); }
    to->b = b; to->src = src; to->end = end; to->perBeat = perBeat; to->gain = 0.f; to->on = src < end;
    // A hit keeps its edge (1 ms); joining in the middle of one is softer (4 ms).
    const int c = b->cutAt(src);
    to->rise = src - b->cutStart(c) < 0.003 * b->wav.sampleRate ? 1.f / 44.f : 1.f / 176.f;
    b->users.fetch_add(1, std::memory_order_acquire);
    keep_ = k.keepPitch;
  }
  float random() { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; return (float)(rng_ >> 8) * (1.f / 16777216.f); }

  Head h_[8];
  double clock_ = 0, offset_ = 0, spot_ = 0, back_ = 0, step_ = 0, pull_ = 1, quiet_ = 1e9;
  double at_ = 0, cutTo_ = 0;  // where the current break is (beats into its loop), and its next hit (source samples)
  Break *seen_ = nullptr;
  int cur_ = 0, stack_[kPads] = {}, held_ = 0;
  int ear_ = 0, before_ = -1;  // heard now (ping-pong: not always cur_), and the pad played before cur_
  double every_ = 0, shotEnd_ = -1;
  long long turn_ = 0, first_ = 0;
  bool started_ = false, jumped_ = false;
  bool sounding_ = false, wasSong_ = false, swapped_ = false, half_ = false, keep_ = false;
  uint32_t rng_ = 0x9E3779B9u;
};

}  // namespace mini
