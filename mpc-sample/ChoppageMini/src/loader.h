// loader.h - finds WAVs on the card and puts them on the eight pads, all on its own thread.
// The audio thread only ever picks up a finished break through an atomic pointer, and never waits.
//
// The card is seen as Place (a top-level folder, or the plugin's own Breaks), Folder (any folder
// inside it that holds WAVs, 32 at most at a time) and Break. They show and change one pad: the
// one chosen with Pad, or the one hit last. (The browsing is Stretch Sampler's.)
#pragma once

#include "player.h"
#include "mpc_plugin.h"
#include "dsp/wav.h"

#include "choppage/Analysis.h"
#include "choppage/TransientDetector.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace mini {

constexpr long long kMaxBytes = 24LL << 20;
constexpr double kMaxSeconds = 40.0;
constexpr size_t kBank = 32, kMaxFolders = 512;
constexpr int kMaxDepth = 7, kMaxDirs = 6000;
constexpr int kBarChoice[] = {0, 1, 2, 4, 8};  // 0: work it out

inline std::string dirOf(const std::string &p) {
  const size_t s = p.find_last_of('/');
  return s == std::string::npos ? "." : p.substr(0, s);
}
inline std::string leaf(const std::string &p) {
  const size_t s = p.find_last_of('/');
  return s == std::string::npos ? p : p.substr(s + 1);
}
// 11 characters at most: start and end both kept ("Think B..74").
inline std::string shortName(const std::string &n, size_t max = 11) {
  std::string a;
  for (unsigned char c : n) a += c >= 32 && c < 127 ? (char)c : '?';
  return a.size() <= max ? a : a.substr(0, max - 4) + ".." + a.substr(a.size() - 2);
}

// A knob used as a button. The MPC Sample's knobs have end stops and are shared
// by every page, so a touch can start anywhere: an action fires once, when the
// knob has rested on it for 0.6 s, and is armed again by going back to "-".
class RestButton {
 public:
  // zone: the choice it is on. at: the knob, 0..1. Returns the choice it fired, or -1.
  int poll(int zone, float at, int rest) {
    const auto now = std::chrono::steady_clock::now();
    if (zone != zone_) { const bool first = zone_ < 0; zone_ = zone; fired_ = first || zone == rest; since_ = now; at_ = at; }
    if (std::fabs(at - at_) > 0.02f) { at_ = at; since_ = now; }
    if (fired_ || now - since_ < std::chrono::milliseconds(600)) return -1;
    fired_ = true;
    return zone;
  }
  void forget() { zone_ = -1; }  // a project was loaded: that isn't a press

 private:
  int zone_ = -1;
  float at_ = 0.f;
  bool fired_ = true;
  std::chrono::steady_clock::time_point since_;
};

struct Kit {
  std::string name, pads;  // pads: as a project stores them
  std::string moves;       // what the pads did, if anything
  std::vector<std::pair<std::string, float>> values;  // parameter id, plain value
};
constexpr int kKits = 32;
constexpr const char *kKitHead = "Choppage Mini kit 1", *kPadsHead = "Choppage Mini 1";
inline std::string kitPath(const std::string &folder, int i) { return folder + "/Kit " + std::to_string(i + 1) + ".kit"; }
inline bool readKit(const std::string &p, Kit &k) {
  FILE *in = std::fopen(p.c_str(), "rb");
  if (!in) return false;
  std::string all, l;
  char b[4096];
  for (size_t n; all.size() < 200000 && (n = std::fread(b, 1, sizeof(b), in)) > 0;) all.append(b, n);
  std::fclose(in);
  size_t at = 0;
  auto line = [&] { const size_t e = all.find('\n', at); if (e == std::string::npos) return false; l = all.substr(at, e - at); at = e + 1; return true; };
  if (!line() || l != kKitHead) return false;
  k.pads = std::string(kPadsHead) + "\n";
  int pads = 0;
  while (line()) {
    if (l == "end") return !k.name.empty() && pads == kPads;
    const size_t eq = l.find('=');
    if (eq == std::string::npos) continue;
    const std::string n = l.substr(0, eq), v = l.substr(eq + 1);
    if (n == "name") { for (unsigned char c : v) k.name += c >= 32 && c < 127 ? (char)c : '?'; }
    else if (n == "take") k.moves = v;
    else if (n == "pad") { k.pads += v + "\n"; ++pads; }
    else { char *e = nullptr; const float x = std::strtof(v.c_str(), &e); if (e != v.c_str() && std::isfinite(x)) k.values.push_back({n, x}); }
  }
  return false;  // cut short
}
// Whole file first, then swapped in: a power cut leaves the old one.
inline bool writeKit(const std::string &p, const Kit &k) {
  const std::string tmp = p + ".tmp";
  FILE *o = std::fopen(tmp.c_str(), "wb");
  if (!o) return false;
  std::fprintf(o, "%s\nname=%s\n", kKitHead, k.name.c_str());
  for (size_t a = k.pads.find('\n') + 1, e; (e = k.pads.find('\n', a)) != std::string::npos; a = e + 1) std::fprintf(o, "pad=%s\n", k.pads.substr(a, e - a).c_str());
  if (!k.moves.empty()) std::fprintf(o, "take=%s\n", k.moves.c_str());
  for (const auto &v : k.values) std::fprintf(o, "%s=%.9g\n", v.first.c_str(), (double)v.second);
  std::fputs("end\n", o);
  bool ok = std::fflush(o) == 0 && !std::ferror(o);
  fsync(fileno(o));
  ok = std::fclose(o) == 0 && ok;
  if (ok) ok = std::rename(tmp.c_str(), p.c_str()) == 0;
  if (!ok) std::remove(tmp.c_str());
  return ok;
}

// A knob with n choices, as the framework counts them.
inline int step(float v, int n) { return std::max(0, std::min(n - 1, (int)std::lround(v * (float)(n - 1)))); }
inline float knobAt(int i, int n) { return (float)i / (float)(n - 1); }

class Loader {
 public:
  enum { kPadKnob, kBarsKnob, kFillKnob, kPlaceKnob, kFolderKnob, kBreakKnob, kKnobs };
  Loader(Player &p, std::function<float(int)> knob, std::function<void(int, float)> move, std::function<void()> also)
      : player_(p), knob_(std::move(knob)), move_(std::move(move)), also_(std::move(also)) {}
  ~Loader() { stop(); }

  void begin() { findCard(); thread_ = std::thread([this] { run(); }); }
  void stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    for (auto &p : player_.pad) delete p.exchange(nullptr);
    for (Break *b : retired_) delete b;
    retired_.clear();
  }

  // ---- audio thread ----
  void tick() { blocks_.fetch_add(1, std::memory_order_acq_rel); }
  bool takeChanged() { return changed_.exchange(false); }

  // ---- any thread ----
  std::string placeText() { std::lock_guard<std::mutex> g(m_); return shortName(place_ < places_.size() ? places_[place_].name : "MY BREAKS"); }
  std::string folderText() { std::lock_guard<std::mutex> g(m_); return folder_ < folders_.size() ? folders_[folder_].name : "NO WAVS"; }
  std::string breakText() {
    std::lock_guard<std::mutex> g(m_);
    const Pad &p = pads_[pad_];
    if (!p.note.empty()) return p.note;
    if (p.path.empty()) return "EMPTY";
    const std::string f = leaf(p.path);
    return shortName(f.substr(0, f.size() - 4));
  }
  std::string barsText(int choice) {
    std::lock_guard<std::mutex> g(m_);
    return choice ? std::to_string(kBarChoice[choice]) : "AUTO " + std::to_string(pads_[pad_].bars);
  }
  bool filled() const { return filled_; }
  // What a project stores for each pad: the file's place on the card, and its bars.
  std::string saved() {
    std::lock_guard<std::mutex> g(m_);
    if (!want_.empty()) return want_;
    std::string s = std::string(kPadsHead) + "\n";
    for (const Pad &p : pads_) s += std::to_string(p.choice) + " " + relative(p.path) + "\n";
    return s;
  }
  void redraw() { changed_ = true; }
  // For also(), on the loader's own thread:
  std::string dataFolder() const { return dirOf(own_); }
  std::string firstName() {
    std::lock_guard<std::mutex> g(m_);
    for (const Pad &p : pads_) if (!p.path.empty()) { const std::string f = leaf(p.path); return shortName(f.substr(0, f.size() - 4)); }
    return "Empty kit";
  }
  void openKit(const std::string &pads, const std::function<void()> &settings) {
    pending_.clear();
    open(pads, settings);
    due_ = true;
    showAt_ = std::chrono::steady_clock::now();
  }
  void restore(const std::string &s) { std::lock_guard<std::mutex> g(m_); want_ = s; }

 private:
  struct Pad { std::string path, note; int choice = 0, bars = 0; };
  struct Place { std::string name, path; bool deep; };
  struct Folder { std::string name, path; size_t first, count; };

  void findCard() {
    const std::string lib = mpc::detail::libraryPath();
    std::string base = dirOf(lib);
    struct stat st;
    if (stat((base + "/data/Breaks").c_str(), &st) != 0) base = dirOf(base);  // (VST/ in Akai's layout)
    own_ = base + "/data/Breaks";
    // SXL runs the plugin from a folder in RAM where each file is a link to
    // the card: README.txt's link leads to the real one.
    if (char *real = realpath((own_ + "/README.txt").c_str(), nullptr)) {
      own_ = dirOf(real);
      free(real);
    }
    for (const char *mark : {"/SXL/VST2 Plugins/", "/Melodee/Plugins/", "/VST2 Plugins/"}) {
      const size_t at = own_.rfind(mark);
      if (at != std::string::npos) { card_ = own_.substr(0, at); break; }
    }
  }

  std::string relative(const std::string &p) const {
    if (p.empty()) return p;
    if (p.compare(0, own_.size() + 1, own_ + "/") == 0) return p.substr(own_.size() + 1);  // just the name
    if (!card_.empty() && p.compare(0, card_.size() + 1, card_ + "/") == 0) return p.substr(card_.size());  // "/Samples/..."
    return p;
  }

  static bool isWav(const std::string &n) {
    if (n.size() < 5 || n[0] == '.') return false;
    std::string x = n.substr(n.size() - 4);
    std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return x == ".wav";
  }
  static bool lessName(const std::string &a, const std::string &b) {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
        [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
  }
  static void list(const std::string &dir, std::vector<std::string> *dirs, std::vector<std::string> *wavs) {
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (const dirent *e = readdir(d)) {
      const std::string n = e->d_name;
      if (n.empty() || n[0] == '.') continue;
      bool isDir = e->d_type == DT_DIR;
      if (e->d_type == DT_UNKNOWN) {
        struct stat st;
        isDir = lstat((dir + "/" + n).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
      }
      if (isDir) { if (dirs && n != "VST2 Plugins" && n != "System Volume Information") dirs->push_back(n); }
      else if (wavs && isWav(n)) wavs->push_back(n);
    }
    closedir(d);
    if (dirs) std::sort(dirs->begin(), dirs->end(), lessName);
    if (wavs) std::sort(wavs->begin(), wavs->end(), lessName);
  }

  void scanPlaces() {
    std::vector<Place> p = {{"MY BREAKS", own_, true}};
    if (!card_.empty()) {
      std::vector<std::string> dirs, wavs;
      list(card_, &dirs, &wavs);
      if (!wavs.empty()) p.push_back({"CARD", card_, false});
      for (const std::string &d : dirs) p.push_back({d, card_ + "/" + d, true});
    }
    std::lock_guard<std::mutex> g(m_);
    places_ = std::move(p);
    place_ = std::min(place_, places_.size() - 1);
  }

  void walk(const std::string &dir, int depth, int &left, std::vector<Folder> &out) {
    if (quit_ || --left < 0 || out.size() >= kMaxFolders) return;
    std::vector<std::string> dirs, wavs;
    list(dir, depth < kMaxDepth ? &dirs : nullptr, &wavs);
    for (size_t a = 0; a < wavs.size(); a += kBank) {
      std::string n = leaf(dir);
      if (wavs.size() > kBank) { const std::string num = " " + std::to_string(a / kBank + 1); n = shortName(n, 11 - num.size()) + num; }
      else n = shortName(n);
      out.push_back({n, dir, a, std::min(kBank, wavs.size() - a)});
    }
    for (const std::string &d : dirs) walk(dir + "/" + d, depth + 1, left, out);
  }
  void scanFolders() {
    Place p;
    { std::lock_guard<std::mutex> g(m_); p = places_[place_]; }
    std::vector<Folder> f;
    int left = kMaxDirs;
    walk(p.path, p.deep ? 0 : kMaxDepth, left, f);
    std::lock_guard<std::mutex> g(m_);
    folders_ = std::move(f);
  }
  std::vector<std::string> files() {
    Folder f;
    { std::lock_guard<std::mutex> g(m_); if (folder_ >= folders_.size()) return {}; f = folders_[folder_]; }
    std::vector<std::string> w;
    list(f.path, nullptr, &w);
    if (f.first >= w.size()) return {};
    w = std::vector<std::string>(w.begin() + (long)f.first, w.begin() + (long)std::min(w.size(), f.first + kBank));
    for (std::string &x : w) x = f.path + "/" + x;
    return w;
  }

  static size_t index(float v, size_t n) { return n ? std::min(n - 1, (size_t)(v * (float)n)) : 0; }
  static float middle(size_t i, size_t n) { return n ? ((float)i + 0.5f) / (float)n : 0.f; }
  void setKnob(int k, float v) { move_(k, v); last_[k] = knob_(k); }


  // Put a WAV on a pad (or work out one that is there again).
  void put(int i, const std::string &path, int choice) { Ready r = prepare(path, choice); publish(i, r); }
  struct Ready { Pad pad; std::unique_ptr<Break> b; };
  static Ready prepare(const std::string &path, int choice) {
    Ready r{{path, "", choice, 0}, std::unique_ptr<Break>(path.empty() ? nullptr : new Break)};
    if (!r.b) return r;
    r.pad.note = read(path, choice, *r.b);
    if (r.pad.note.empty()) r.pad.bars = r.b->bars;
    else r.b.reset();
    return r;
  }
  void publish(int i, Ready &r) {
    { std::lock_guard<std::mutex> g(m_); pads_[i] = r.pad; }
    if (Break *old = player_.pad[i].exchange(r.b.release(), std::memory_order_acq_rel)) {
      old->retiredAt = blocks_.load(std::memory_order_acquire);
      retired_.push_back(old);
    }
    changed_ = true;
  }
  static std::string read(const std::string &path, int choice, Break &b) {
    struct stat st;
    ::dsp::WavData w;
    if (stat(path.c_str(), &st) != 0) return "MISSING";
    if (st.st_size > kMaxBytes) return "TOO BIG";
    if (!::dsp::loadWav(path, w)) return "CAN'T READ";
    const int n = (int)w.numFrames(), chans = w.numChannels() > 1 ? 2 : 1;
    if (n < 2000 || !(w.sampleRate >= 4000.0 && w.sampleRate <= 200000.0)) return "TOO SHORT";
    if (n / w.sampleRate > kMaxSeconds) return "TOO LONG";
    float top = 0.f;
    for (int c = 0; c < chans; ++c) for (float &x : w.channels[c]) { if (!std::isfinite(x)) x = 0.f; top = std::max(top, std::fabs(x)); }
    if (top < 1e-5f) return "SILENT";
    b.wav.allocate(chans, n);
    b.wav.sampleRate = w.sampleRate;
    for (int c = 0; c < chans; ++c) for (int i = 0; i < n; ++i) b.wav.ch[c][(size_t)i] = w.channels[c][(size_t)i] * (0.8f / top);  // all as loud at their peaks
    const std::string f = leaf(path);
    b.bars = choice ? kBarChoice[choice] : bc::Analysis::estimateTempo(n / w.sampleRate, f.substr(0, f.size() - 4)).bars;
    b.cuts = bc::TransientDetector::detect(b.wav, 0.62f, std::min(bc::kMaxSlices, std::max(16, b.bars * 16)));
    b.badge = bc::Analysis::classify(b.wav, b.cuts);
    return "";
  }
  void sweep() {
    const uint64_t now = blocks_.load(std::memory_order_acquire);
    for (size_t i = 0; i < retired_.size();) {
      Break *b = retired_[i];
      if (now > b->retiredAt + 2 && b->users.load(std::memory_order_acquire) == 0) { delete b; retired_.erase(retired_.begin() + (long)i); }
      else ++i;
    }
  }
  std::string full(const std::string &stored) const {
    if (stored.empty()) return stored;
    if (stored[0] != '/') return own_ + "/" + stored;
    return !card_.empty() && stored.compare(0, card_.size() + 1, card_ + "/") != 0 ? card_ + stored : stored;
  }
  // A project or a kit: everything is made ready first, then changes at once.
  void open(const std::string &all, const std::function<void()> &settings = nullptr) {
    std::vector<std::string> l;
    size_t a = 0;
    for (size_t e; (e = all.find('\n', a)) != std::string::npos; a = e + 1) l.push_back(all.substr(a, e - a));
    if (l.size() < 1 + kPads || l[0] != kPadsHead) return;
    Ready r[kPads];
    for (int i = 0; i < kPads && !quit_; ++i) {
      const std::string &x = l[(size_t)i + 1];
      const int c = x.empty() ? 0 : std::max(0, std::min(4, x[0] - '0'));
      r[i] = prepare(x.size() > 2 ? full(x.substr(2)) : "", c);
    }
    if (quit_) return;
    if (settings) settings();
    for (int i = 0; i < kPads; ++i) publish(i, r[i]);
  }

  // Turn the knobs to what the chosen pad holds. The card is only read again for another folder.
  void show() {
    std::string p;
    int choice;
    { std::lock_guard<std::mutex> g(m_); p = pads_[pad_].path; choice = pads_[pad_].choice; }
    due_ = false;
    setKnob(kBarsKnob, knobAt(choice, 5));
    changed_ = true;
    if (p.empty()) return;
    bool here = false;
    { std::lock_guard<std::mutex> g(m_); here = folder_ < folders_.size() && folders_[folder_].path == dirOf(p); }
    if (!here || std::find(files_.begin(), files_.end(), p) == files_.end()) {
      size_t pl = 0, np, nf;
      { std::lock_guard<std::mutex> g(m_);
        np = places_.size();
        for (size_t i = 0; i < np; ++i) { const Place &q = places_[i]; if (q.deep ? p.compare(0, q.path.size() + 1, q.path + "/") == 0 : dirOf(p) == q.path) { pl = i; break; } } }
      const bool other = pl != place_ || folders_.empty();
      if (other) { { std::lock_guard<std::mutex> g(m_); place_ = pl; folder_ = 0; } scanFolders(); }
      { std::lock_guard<std::mutex> g(m_); nf = folders_.size(); }
      for (size_t i = 0; i < nf; ++i) {
        { std::lock_guard<std::mutex> g(m_); if (folders_[i].path != dirOf(p)) continue; folder_ = i; }
        files_ = files();
        if (std::find(files_.begin(), files_.end(), p) != files_.end()) break;
      }
      setKnob(kPlaceKnob, middle(pl, np));
      setKnob(kFolderKnob, middle(folder_, nf));
    }
    const auto f = std::find(files_.begin(), files_.end(), p);
    if (f != files_.end()) { sample_ = (size_t)(f - files_.begin()); setKnob(kBreakKnob, middle(sample_, files_.size())); }
  }
  void choose(size_t i) { sample_ = i; loadAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(150); pending_ = files_[i]; }
  void enterFolder(size_t f) {  // browsing: nothing is loaded until Break is turned
    { std::lock_guard<std::mutex> g(m_); folder_ = f; }
    files_ = files();
    sample_ = files_.size();
    last_[kBreakKnob] = knob_(kBreakKnob);
    changed_ = true;
  }
  // Eight in a row from this folder, starting with the chosen one.
  void fill() {
    if (files_.empty()) return;
    const size_t from = sample_ < files_.size() ? sample_ : 0;
    for (size_t i = 0; i < (size_t)kPads && !quit_; ++i) if (from + i < files_.size()) put((int)i, files_[from + i], 0);
    filled_ = true;
    show();
  }

  void run() {
    // The host may have started us from its audio thread: never run at its priority.
    sched_param sp{};
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    scanPlaces();
    scanFolders();
    files_ = files();
    if (!hasWant()) fill();
    filled_ = false;
    for (int i = 0; i < kKnobs; ++i) last_[i] = knob_(i);
    int idle = 0;
    while (!quit_) {
      std::string want;
      { std::lock_guard<std::mutex> g(m_); want = want_; }
      if (!want.empty()) {
        for (int i = 0; i < kKnobs; ++i) last_[i] = knob_(i);
        open(want);
        { std::lock_guard<std::mutex> g(m_); if (want_ == want) want_.clear(); }
        button_.forget();
        pending_.clear();
        show();
      }
      // which pad the knobs are for
      const int pk = step(knob_(kPadKnob), 1 + kPads), p = pk ? pk - 1 : player_.lastPad.load(std::memory_order_relaxed);
      if (p != pad_ || (pk == 0) != follow_) {
        if (!pending_.empty()) { put(pad_, pending_, 0); pending_.clear(); }
        { std::lock_guard<std::mutex> g(m_); pad_ = p; follow_ = pk == 0; }
        changed_ = true;
        due_ = true;  // the knobs follow once the playing settles: no reading the card on every hit
        showAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
      }
      bool touched = false;
      for (int i : {(int)kBarsKnob, (int)kPlaceKnob, (int)kFolderKnob, (int)kBreakKnob}) touched = touched || knob_(i) != last_[i];
      if (due_ && (touched || std::chrono::steady_clock::now() >= showAt_)) {
        show();
        if (touched) for (int i = 0; i < kKnobs; ++i) last_[i] = knob_(i);
      }
      const float a = knob_(kPlaceKnob), b = knob_(kFolderKnob), c = knob_(kBreakKnob), d = knob_(kBarsKnob);
      if (d != last_[kBarsKnob]) {
        last_[kBarsKnob] = d;
        const int choice = step(d, 5);
        if (choice != pads_[pad_].choice) put(pad_, pads_[pad_].path, choice);
      }
      size_t np, nf;
      { std::lock_guard<std::mutex> g(m_); np = places_.size(); nf = folders_.size(); }
      if (a != last_[kPlaceKnob]) {
        last_[kPlaceKnob] = a;
        const size_t i = index(a, np);
        if (i != place_) {
          { std::lock_guard<std::mutex> g(m_); place_ = i; folder_ = 0; }
          scanFolders();
          { std::lock_guard<std::mutex> g(m_); nf = folders_.size(); }
          setKnob(kFolderKnob, middle(0, nf));
          enterFolder(0);
        }
      } else if (b != last_[kFolderKnob]) {
        last_[kFolderKnob] = b;
        const size_t i = index(b, nf);
        if (i != folder_) enterFolder(i);
      } else if (c != last_[kBreakKnob]) {
        last_[kBreakKnob] = c;
        const size_t i = index(c, files_.size());
        if (!files_.empty() && i != sample_) { choose(i); std::lock_guard<std::mutex> g(m_); pads_[pad_].note = shortName(leaf(files_[i]).substr(0, leaf(files_[i]).size() - 4)); changed_ = true; }
      }
      if (!pending_.empty() && std::chrono::steady_clock::now() >= loadAt_) { const std::string f = pending_; pending_.clear(); put(pad_, f, 0); setKnob(kBarsKnob, 0.f); }
      const float fk = knob_(kFillKnob);
      if (button_.poll(fk >= 0.5f, fk, 0) == 1) fill();
      if (filled_ && fk < 0.5f) { filled_ = false; changed_ = true; }
      also_();  // the kits
      sweep();
      if (++idle >= 200) { idle = 0; refresh(); }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  bool hasWant() { std::lock_guard<std::mutex> g(m_); return !want_.empty(); }

  // A folder made on the card since (RESAMPLES, say) turns up in Place.
  void lookAgain() {
    std::string at;
    size_t was, n;
    { std::lock_guard<std::mutex> g(m_); was = places_.size(); if (place_ < was) at = places_[place_].path; }
    scanPlaces();
    { std::lock_guard<std::mutex> g(m_);
      n = places_.size();
      if (n == was) return;
      for (size_t i = 0; i < n; ++i) if (places_[i].path == at) place_ = i; }
    setKnob(kPlaceKnob, middle(place_, n));
    changed_ = true;
  }
  void refresh() {  // files added on the card turn up by themselves
    if (!pending_.empty()) return;
    lookAgain();
    size_t nf;
    { std::lock_guard<std::mutex> g(m_); nf = folders_.size(); }
    if (nf == 0) { scanPlaces(); scanFolders(); files_ = files(); sample_ = files_.size(); return; }
    std::vector<std::string> now = files();
    if (now == files_ || now.empty()) return;
    const std::string was = sample_ < files_.size() ? files_[sample_] : "";
    files_ = std::move(now);
    const auto f = std::find(files_.begin(), files_.end(), was);
    sample_ = (size_t)(f - files_.begin());
    if (f != files_.end()) setKnob(kBreakKnob, middle(sample_, files_.size()));
    changed_ = true;
  }

  Player &player_;
  std::function<float(int)> knob_;
  std::function<void(int, float)> move_;
  std::function<void()> also_;
  std::string own_, card_;

  std::mutex m_;  // what the screen and project saving read
  std::vector<Place> places_;
  std::vector<Folder> folders_;
  size_t place_ = 0, folder_ = 0;
  Pad pads_[kPads];
  int pad_ = 0;
  bool follow_ = true;
  std::string want_;

  std::vector<std::string> files_;  // the loader thread's own
  size_t sample_ = 0;
  float last_[kKnobs] = {};
  std::string pending_;
  std::chrono::steady_clock::time_point loadAt_{};
  bool due_ = false;
  std::chrono::steady_clock::time_point showAt_{};
  RestButton button_;
  std::vector<Break *> retired_;

  std::atomic<uint64_t> blocks_{0};
  std::atomic<bool> changed_{false}, quit_{false}, filled_{false};
  std::thread thread_;
};

}  // namespace mini
