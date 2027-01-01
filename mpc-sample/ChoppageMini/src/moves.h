// moves.h - remembers what the pads did and plays it back, round and round.
//
// LISTEN: the first pad you hit starts a take. After its bars it loops, and the next pad you hit
// starts a new one. LOCK: the take plays and pads are only played over it. What is kept is what
// was heard (this break, silence, this effect), so a loop is right from wherever it starts.
#pragma once

#include "player.h"

#include <mutex>
#include <string>

namespace mini {

enum { kOff, kListen, kLock };

struct Take {
  enum { kMost = 480, kStop = 8, kFxOn = 16, kFxOff = 32 };  // what: 0-7 a break, 8 silence, 16+ and 32+ an effect
  struct Ev { double at; int what; };
  double beats = 0, phase = 0;  // its length, and where in the song's bars it began
  int n = 0;
  Ev ev[kMost + 8];

  std::string text() const {
    if (!n) return "";
    char b[64];
    std::snprintf(b, sizeof(b), "%.0f;%.6f", beats, phase);
    std::string s = b;
    for (int i = 0; i < n; ++i) { std::snprintf(b, sizeof(b), ";%.6f:%d", ev[i].at, ev[i].what); s += b; }
    return s;
  }
  bool read(const std::string &s) {
    *this = Take();
    const char *p = s.c_str();
    char *e;
    const double len = std::strtod(p, &e);
    if (e == p || *e != ';' || !(len == 4 || len == 8 || len == 16 || len == 32)) return false;
    p = e + 1;
    const double ph = std::strtod(p, &e);
    if (e == p || !(ph >= 0 && ph < len)) return false;
    double last = 0;
    while (*e == ';' && n < kMost) {
      p = e + 1;
      const double at = std::strtod(p, &e);
      if (e == p || *e != ':' || !(at >= last && at < len) || (n == 0 && at != 0)) { n = 0; return false; }
      p = e + 1;
      const long w = std::strtol(p, &e, 10);
      if (e == p || !(w >= 0 && (w <= kStop || (w >= kFxOn && w < kFxOn + 8) || (w >= kFxOff && w < kFxOff + 8)))) { n = 0; return false; }
      ev[n++] = {at, (int)w};
      last = at;
    }
    beats = len;
    phase = ph;
    return n > 0;
  }
};

class Moves {
 public:
  enum Cmd { kNone, kUndo, kClear };
  enum Say { kIdle, kRecording, kLooping };

  explicit Moves(Player &p) : player_(p) {}
  int mode = kOff, bars = 2;            // the knobs
  std::array<bool, 8> fx{};             // effects held, by hand or by the take
  std::atomic<int> say{kIdle}, bar{0};  // for the screen
  std::atomic<bool> has{false};
  std::atomic<int> cmd{kNone};

  // ---- any thread ----
  std::string text() { std::lock_guard<std::mutex> g(m_); return in_ ? next_.text() : shown_.text(); }
  void set(const std::string &s) { std::lock_guard<std::mutex> g(m_); next_.read(s); in_ = true; }

  // ---- audio thread ----
  void reset() { silence(); rolling_ = running_ = false; }

  void block(bool song) {
    if (m_.try_lock()) {  // never waits: if the screen or a save has it, next time
      if (in_) { silence(); before_ = Take(); take_ = next_; in_ = false; out_ = true; rolling_ = running_ = false; was_ = kOff; }
      if (out_) { shown_ = take_; out_ = false; }
      m_.unlock();
    }
    const bool jumped = player_.takeJump();
    if (song_ && !song) { rolling_ = running_ = false; let(); }  // the song stopped: an unfinished take is dropped
    const int c = cmd.exchange(kNone);
    if (c == kUndo) { if (rolling_) rolling_ = false; else if (before_.n || take_.n) std::swap(before_, take_); out_ = true; if (take_.n && (song || running_)) chase(); else quit(); }
    if (c == kClear) { before_ = take_ = Take(); rolling_ = false; out_ = true; quit(); }
    if (mode != was_) {
      if (mode == kOff) { rolling_ = false; quit(); }
      else if (was_ == kOff && take_.n && song) chase();
      else if (rolling_ && mode == kLock) rolling_ = false;
      was_ = mode;
    }
    if (jumped && mode != kOff && !rolling_ && take_.n) chase();
    song_ = song;
    has = take_.n > 0;
    say = rolling_ ? kRecording : (running_ ? kLooping : kIdle);
    bar = (int)(run_ - began_) / 4;
  }

  void pad(int p, bool on) {
    if (on) {
      if (mode == kListen && !rolling_ && (p >= 8 || player_.loaded(p))) start();
      if (mode == kLock && !running_ && take_.n) { down_[(size_t)p] = false; index_ = 0; due_ = run_; running_ = true; return; }  // the song is stopped: any pad sets it off
      down_[(size_t)p] = true;
    } else {
      if (!down_[(size_t)p]) return;  // it belonged to a take that is over
      down_[(size_t)p] = false;
    }
    if (p >= 8) { hand_[(size_t)p - 8] = on; write((on ? Take::kFxOn : Take::kFxOff) + p - 8); effects(); return; }
    const int did = on ? player_.press(p) : player_.release(p);
    if (did >= 0) write(did);
  }
  void allOff() { rolling_ = running_ = false; let(); player_.stop(); }

  // Every sample, before the player's: d beats pass.
  void tick(double d) {
    if (rolling_ && run_ >= began_ + take_len_ - 0.5 * d) finish();
    if (running_) while (run_ >= due_ - 1e-9) {
      play(take_.ev[index_].what);
      const double at = take_.ev[index_].at;
      if (++index_ >= take_.n) { index_ = 0; due_ += take_.beats - at; }
      else due_ += take_.ev[index_].at - at;
    }
    run_ += d;
  }

 private:
  void start() {
    running_ = false;
    mine_.fill(false);
    effects();
    rolling_ = true;
    began_ = run_;
    take_len_ = bars * 4.0;
    new_.n = 0;
    new_.beats = take_len_;
    new_.phase = std::fmod(std::max(0.0, player_.clock()), take_len_);
  }
  void write(int what) {
    if (!rolling_ || (new_.n >= Take::kMost && what < Take::kFxOff)) return;
    if (new_.n < Take::kMost + 8) new_.ev[new_.n++] = {std::min(run_ - began_, take_len_ - 1e-6), what};
  }
  void finish() {
    for (int i = 0; i < 8; ++i) if (hand_[(size_t)i]) write(Take::kFxOff + i);  // nothing hangs over the join
    rolling_ = false;
    if (!new_.n) return;
    if (new_.ev[0].at != 0.0) new_.ev[0].at = 0.0;
    before_ = take_;
    take_ = new_;
    out_ = true;
    let();
    index_ = 0;
    due_ = began_ + take_.beats;
    running_ = true;
  }
  // Go to where the take is at this place in the song, as if it had been playing all along.
  void chase() {
    double at = std::fmod(player_.clock() - take_.phase, take_.beats);
    if (at < 0) at += take_.beats;
    mine_.fill(false);
    int heard = -1, i = 0;
    for (int k = 0; k < take_.n; ++k) if (take_.ev[k].at > at + 1e-6 && take_.ev[k].what <= Take::kStop) heard = take_.ev[k].what;  // from the end of the last time round
    for (; i < take_.n && take_.ev[i].at < at - 1e-6; ++i) { const int w = take_.ev[i].what; if (w <= Take::kStop) heard = w; else if (w < Take::kFxOff) mine_[(size_t)w - Take::kFxOn] = true; else mine_[(size_t)w - Take::kFxOff] = false; }
    if (heard == Take::kStop) player_.stop();
    else if (heard >= 0 && !(player_.sounding() && player_.chosen() == heard)) player_.play(heard);
    effects();
    index_ = i < take_.n ? i : 0;
    due_ = run_ + (i < take_.n ? take_.ev[i].at - at : take_.beats - at);
    running_ = true;
  }
  void play(int what) {
    if (what < Take::kStop) player_.play(what);
    else if (what == Take::kStop) player_.stop();
    else { const bool on = what < Take::kFxOff; mine_[(size_t)(what - (on ? Take::kFxOn : Take::kFxOff))] = on; effects(); }
  }
  void effects() {
    for (size_t i = 0; i < 8; ++i) {
      const bool on = hand_[i] || mine_[i];
      if (on == fx[i]) continue;
      fx[i] = on;
      if (i == 4) player_.halfTime(on);  // HALF TIME is the player's
    }
  }
  void let() { down_.fill(false); hand_.fill(false); mine_.fill(false); effects(); player_.letGo(); }
  void quit() { if (running_ && player_.k.pads != kLatch) player_.stop(); running_ = false; mine_.fill(false); effects(); }
  void silence() { if (running_) player_.stop(); let(); }

  Player &player_;
  Take take_, before_, new_;
  double run_ = 0, began_ = 0, take_len_ = 8, due_ = 0;  // beats gone by, whatever the song does
  int index_ = 0, was_ = kOff;
  bool rolling_ = false, running_ = false, song_ = false;
  std::array<bool, 16> down_{};
  std::array<bool, 8> hand_{}, mine_{};

  std::mutex m_;
  Take shown_, next_;
  bool in_ = false, out_ = false;
};

}  // namespace mini
