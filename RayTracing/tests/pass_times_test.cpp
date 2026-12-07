// PassTimes (src/pass_times.hpp): spikes and a window's numbers on given times, as sessions 20 and 21 had them (the
// sun's pass about 0.32 ms a present, then a stretch averaging 2.7 ms).
// SPDX-License-Identifier: MIT

#include <cmath>
#include <cstdio>
#include <random>
#include <string>

#include "pass_times.hpp"

int main() {
  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok) {
      ++wrong;
      std::printf("  FAIL: %s\n", what.c_str());
    }
  };
  std::mt19937 random(20261115);
  std::uniform_real_distribution<double> jitter(0.8, 1.2);

  // Steady passes of 0.32 ms +-20%: no spike, and the window says so.
  ff7rt::PassTimes times;
  int spikes = 0;
  for (int i = 0; i < 1000; ++i) spikes += times.Add(0.32 * jitter(random));
  check(spikes == 0, std::to_string(spikes) + " spikes in steady passes");
  ff7rt::PassTimes::Window w = times.TakeWindow();
  check(w.count == 1000 && std::abs(w.median - 0.32) < 0.02 && w.slowest < 0.39 && w.over_1ms == 0,
        "the steady window: " + std::to_string(w.count) + " passes, median " + std::to_string(w.median) +
            ", slowest " + std::to_string(w.slowest));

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
  check(w.count == 200 && w.over_1ms == 200 && w.slowest > 2.7, "the stretch's window: " + std::to_string(w.over_1ms) +
                                                                     " of " + std::to_string(w.count) + " over 1 ms");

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

  std::printf("PassTimes: steady passes no spike; a 2.7 ms stretch after 0.32 ms ones a spike from its first pass "
              "(%d in all); a single slow pass one; under the floor or too early none; a long window counts every "
              "pass\n%s\n",
              spikes, wrong == 0 ? "PASS" : "FAIL");
  return wrong == 0 ? 0 : 1;
}
