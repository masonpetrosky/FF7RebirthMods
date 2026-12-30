// PassTimes (src/gpu/pass_times.hpp): spikes and a window's numbers on given times, as sessions 20 and 21 had them (the
// sun's pass about 0.32 ms a present, then a stretch averaging 2.7 ms).
// SPDX-License-Identifier: MIT

#include "gpu/pass_times.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <string>

#include "gpu/frame_clock.hpp"
#include "gpu/frame_spikes.hpp"

int main() {
  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok) {
      ++wrong;
      std::printf("  FAIL: %s\n", what.c_str());
    }
  };
  ff7rt::FrameWindow interval;
  interval.Add(100);
  interval.Add(103);
  const auto first = interval.Take();
  check(first.rendered == 2 && first.shown == 4, "exclude presents before the first interval");
  interval.Add(106);
  interval.Add(109);
  const auto second = interval.Take();
  check(second.rendered == 2 && second.shown == 6, "count only new presents across log boundaries");
  interval.Add(110);
  const auto plain = interval.Take();
  check(plain.rendered == 1 && plain.shown == 1, "frame generation off after a generated interval");

  std::mt19937 random(20261115);
  std::uniform_real_distribution<double> jitter(0.8, 1.2);

  // Steady passes of 0.32 ms +-20%: no spike, and the window says so.
  ff7rt::PassTimes times;
  int spikes = 0;
  for (int i = 0; i < 1000; ++i) spikes += times.Add(0.32 * jitter(random));
  check(spikes == 0, std::to_string(spikes) + " spikes in steady passes");
  ff7rt::PassTimes::Window w = times.TakeWindow();
  check(w.count == 1000 && std::abs(w.median - 0.32) < 0.02 && w.slowest < 0.39 && w.over_1ms == 0,
        "the steady window: " + std::to_string(w.count) + " passes, median " + std::to_string(w.median) + ", slowest " +
            std::to_string(w.slowest));

  // Then a stretch of 2.7 ms passes: its first pass is a spike, and once it fills the recent passes it stops being
  // one; the window counts them all over 1 ms.
  int first_spike = -1;
  spikes = 0;
  for (int i = 0; i < 200; ++i)
    if (times.Add(2.7 * jitter(random))) {
      ++spikes;
      if (first_spike < 0) first_spike = i;
    }
  check(first_spike == 0 && spikes >= 30 && spikes <= ff7rt::PassTimes::kRecent,
        "the stretch: first spike at " + std::to_string(first_spike) + ", " + std::to_string(spikes) + " spikes");
  w = times.TakeWindow();
  check(w.count == 200 && w.over_1ms == 200 && w.slowest > 2.7,
        "the stretch's window: " + std::to_string(w.over_1ms) + " of " + std::to_string(w.count) + " over 1 ms");

  // A single slow pass among steady ones is one spike; one under the floor, however many times the median, is none.
  ff7rt::PassTimes single;
  for (int i = 0; i < 100; ++i) single.Add(0.2);
  check(single.Add(5.0), "a single 5 ms pass after 0.2 ms ones is not a spike");
  check(!single.Add(0.2), "the pass after it is a spike");
  ff7rt::PassTimes floor;
  for (int i = 0; i < 100; ++i) floor.Add(0.1);
  check(!floor.Add(0.9), "0.9 ms after 0.1 ms ones (under the floor) is a spike");
  // A window of more passes than it keeps times of still counts them all, and its slowest.
  ff7rt::PassTimes long_window;
  const size_t passes = ff7rt::PassTimes::kWindowMost + 1000;
  for (size_t i = 0; i < passes; ++i) long_window.Add(i == passes - 1 ? 3.0 : 0.3);
  w = long_window.TakeWindow();
  check(w.count == passes && w.over_1ms == 1 && w.slowest == 3.0 && w.median == 0.3,
        "a window past kWindowMost: " + std::to_string(w.count) + " passes, " + std::to_string(w.over_1ms) +
            " over 1 ms, slowest " + std::to_string(w.slowest));
  w = long_window.TakeWindow();
  check(w.count == 0 && w.over_1ms == 0 && w.slowest == 0, "the window after it is not empty");
  // Too few passes known: no spike yet.
  ff7rt::PassTimes early;
  for (int i = 0; i < 10; ++i) early.Add(0.2);
  check(!early.Add(5.0), "a spike before kRecent passes are known");

  // FrameSpikes (src/gpu/frame_spikes.hpp): presents of 11.6 ms +-10% with three late ones, each with the frame's
  // values. Value 0 stands for our callbacks' time: 2 ms a frame, 9 ms in the first late one (ours), 2 ms in the others
  // (the game's own).
  ff7rt::FrameSpikes frames;
  std::uniform_real_distribution<double> frame_jitter(0.9, 1.1);
  int frame_spikes = 0;
  for (int i = 0; i < 600; ++i) {
    ff7rt::FrameSpikes::Values v = {};
    double ms = 11.6 * frame_jitter(random);
    v[0] = 2.0;
    if (i == 200) ms = 48.0, v[0] = 9.0;
    if (i == 300) ms = 30.0;
    if (i == 400) ms = 21.0;
    if (i == 500) ms = 14.5;  // under the floor (3 ms over the median) and the factor: none
    frame_spikes += frames.Add(ms, i * 0.0116, v);
  }
  ff7rt::FrameSpikes::Window fw = frames.TakeWindow();
  check(frame_spikes == 3 && fw.spikes == 3 && fw.presents == 600 && fw.slowest == 48.0,
        "the frames' window: " + std::to_string(fw.spikes) + " spikes of " + std::to_string(fw.presents) +
            " presents, the slowest " + std::to_string(fw.slowest));
  check(fw.worst.size() == 3 && fw.worst[0].ms == 48.0 && fw.worst[1].ms == 30.0 && fw.worst[2].ms == 21.0 &&
            fw.worst[0].values[0] == 9.0 && fw.worst[1].values[0] == 2.0 && std::abs(fw.worst[0].median - 11.6) < 0.6 &&
            std::abs(fw.worst[0].at - 200 * 0.0116) < 1e-9,
        "the worst spikes are not the three late presents, the worst first, with their values");
  check(std::abs(fw.mean[0] - (2.0 * 599 + 9.0) / 600) < 1e-9 && std::abs(fw.ms - 11.7) < 0.2 &&
            std::abs(fw.excess - (48.0 + 30.0 + 21.0 - 3 * 11.6)) < 2.0,
        "the window's means: value 0 " + std::to_string(fw.mean[0]) + ", present " + std::to_string(fw.ms) +
            " ms, excess " + std::to_string(fw.excess));
  check(
      fw.most[0] == 9.0 && fw.most[1] == 0.0 && frames.TakeWindow().most[0] == 0.0,
      "the window's most of value 0 in one present: " + std::to_string(fw.most[0]) + ", none left for the next window");
  // More spikes than it keeps: the worst kWorst only, every one counted. And a slow stretch is one spike at its
  // start, not one a frame.
  for (int i = 0; i < 400; ++i) {
    const bool late = i >= 40 && i % 40 == 0;  // 9 late presents, each later than the one before
    frames.Add(late ? 20.0 + i * 0.1 : 10.0, 0, {});
  }
  fw = frames.TakeWindow();
  check(fw.spikes == 9 && fw.worst.size() == ff7rt::FrameSpikes::kWorst && fw.worst[0].ms == 20.0 + 360 * 0.1 &&
            fw.worst.back().ms == 20.0 + 200 * 0.1,
        "nine spikes: " + std::to_string(fw.spikes) + " counted, " + std::to_string(fw.worst.size()) + " kept");
  int stretch_spikes = 0;
  for (int i = 0; i < 200; ++i) stretch_spikes += frames.Add(25.0, 0, {});
  check(stretch_spikes >= 1 && stretch_spikes <= static_cast<int>(ff7rt::FrameSpikes::kRecent) / 2 + 1,
        "a stretch of 25 ms presents after 10 ms ones: " + std::to_string(stretch_spikes) + " spikes");
  fw = frames.TakeWindow();
  check(frames.TakeWindow().presents == 0, "the frames' window after a take is not empty");
  // A window whose slowest present is no spike (1.5x the median): kept with its values all the same.
  for (int i = 0; i < 100; ++i) {
    ff7rt::FrameSpikes::Values v = {};
    v[0] = i == 60 ? 7.0 : 2.0;
    frames.Add(i == 60 ? 17.4 : 11.6, i * 0.0116, v);
  }
  fw = frames.TakeWindow();
  check(fw.spikes == 0 && !fw.slowest_late && fw.slowest_present.ms == 17.4 && fw.slowest_present.values[0] == 7.0 &&
            std::abs(fw.slowest_present.median - 11.6) < 1e-9 && std::abs(fw.slowest_present.at - 60 * 0.0116) < 1e-9,
        "the slowest present, no spike, with its values: " + std::to_string(fw.slowest_present.ms) + " ms, value 0 " +
            std::to_string(fw.slowest_present.values[0]));
  ff7rt::FrameSpikes early_frames;
  for (int i = 0; i < 10; ++i) early_frames.Add(10.0, 0, {});
  check(!early_frames.Add(80.0, 0, {}), "a frame spike before kRecent presents are known");
  std::printf(
      "FrameSpikes: 3 late presents of 600 found, the worst first with their frames' values; a present under "
      "the floor none; of nine the worst %zu kept; a slow stretch %d spikes at its start; a window's slowest "
      "present kept with its values where it was no spike\n",
      ff7rt::FrameSpikes::kWorst, stretch_spikes);

  std::printf(
      "PassTimes: steady passes no spike; a 2.7 ms stretch after 0.32 ms ones a spike from its first pass "
      "(%d in all); a single slow pass one; under the floor or too early none; a long window counts every "
      "pass\n%s\n",
      spikes, wrong == 0 ? "PASS" : "FAIL");
  return wrong == 0 ? 0 : 1;
}
