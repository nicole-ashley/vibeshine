#include "src/platform/windows/launch_reveal_policy.h"

#include <gtest/gtest.h>

namespace {
  using namespace platf::launch_reveal::policy;
  using namespace std::chrono_literals;

  picture_t solid(const int width, const int height, const std::uint8_t value) {
    return {width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 3, value)};
  }

  void paint(picture_t &picture, const int left, const int top, const int right, const int bottom, const std::uint8_t value) {
    for (int y = top; y < bottom; ++y) {
      for (int x = left * 3; x < right * 3; ++x) {
        picture.rgb[static_cast<std::size_t>(y) * picture.width * 3 + x] = value;
      }
    }
  }

  observation_t drawn(const clock::time_point now, const double coverage) {
    return {.now = now, .window_present = true, .coverage = coverage, .changed = 0.9, .detail = 0.4};
  }

  TEST(LaunchReveal, ShrinkAveragesEachCell) {
    auto picture = solid(4, 2, 0);
    paint(picture, 2, 0, 4, 2, 200);
    paint(picture, 0, 0, 1, 2, 100);
    const auto small = shrink(picture, 2);
    ASSERT_EQ(small.width, 2);
    ASSERT_EQ(small.height, 1);
    EXPECT_EQ(small.rgb[0], 50);
    EXPECT_EQ(small.rgb[3], 200);
  }

  TEST(LaunchReveal, ChangeIsMeasuredInsideTheWindowOnly) {
    const auto before = solid(64, 36, 30);
    auto after = before;
    paint(after, 0, 0, 32, 36, 200);
    EXPECT_DOUBLE_EQ(*changed_share(before, after, {0, 0, 0.5, 1}), 1.0);
    EXPECT_DOUBLE_EQ(*changed_share(before, after, {0.5, 0, 1, 1}), 0.0);
    EXPECT_DOUBLE_EQ(*changed_share(before, after, {}), 0.5);
    EXPECT_FALSE(changed_share(solid(32, 18, 0), after, {}));
  }

  TEST(LaunchReveal, CursorSizedChangeIsNegligible) {
    const auto before = solid(64, 36, 30);
    auto after = before;
    paint(after, 10, 10, 12, 12, 255);
    EXPECT_LT(*changed_share(before, after, {}), 0.01);
  }

  TEST(LaunchReveal, BlankWindowsHaveNoDetailButALogoDoes) {
    auto picture = solid(64, 36, 0);
    EXPECT_DOUBLE_EQ(detail_share(picture, {}), 0.0);
    EXPECT_DOUBLE_EQ(detail_share(solid(64, 36, 255), {}), 0.0);
    paint(picture, 26, 14, 38, 22, 220);
    EXPECT_GT(detail_share(picture, {}), minimum_detail);
  }

  TEST(LaunchReveal, StoreIdentityComesFromTheIdentityElement) {
    const std::string manifest = "<Package><mp:PhoneIdentity PhoneProductId=\"x\"/>\n<Identity\n  Publisher='CN=A' Name=\"Studio.Game\" Version='1.0.0.0'/></Package>";
    EXPECT_EQ(manifest_identity_name(manifest), "Studio.Game");
    EXPECT_EQ(manifest_identity_name("<Package/>"), "");
    EXPECT_TRUE(package_has_name("studio.game_1.2.3.0_x64__abc", "Studio.Game"));
    EXPECT_FALSE(package_has_name("Studio.GameTools_1.2.3.0_x64__abc", "Studio.Game"));
    EXPECT_FALSE(package_has_name("Studio.Game_1.2.3.0_x64__abc", ""));
    // Application IDs of windows start in the same way.
    EXPECT_TRUE(package_has_name("Studio.Game_abc!App", "Studio.Game"));
    EXPECT_FALSE(package_has_name("", "Studio.Game"));
  }

  TEST(LaunchReveal, ClassifiesWhyAWindowCannotRevealYet) {
    auto sample = drawn(clock::now(), 1.0);
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::ready);
    sample.detail = 0.0;
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::blank);
    sample.changed = 0.0;
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::unchanged);
    sample.changed.reset();
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::waiting_for_picture);
    sample.covered = 0.9;
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::window_covered);
    sample.window_present = false;
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::no_window);
  }

  TEST(LaunchReveal, MissingBaselineFallsBackToDetail) {
    auto sample = drawn(clock::now(), 1.0);
    sample.changed.reset();
    sample.baseline_missing = true;
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::ready);
  }

  TEST(LaunchReveal, ABlankScreenAtTheStartIsSkippedUnlessItLasts) {
    const auto start = clock::now();
    const auto black = solid(64, 36, 0);
    auto desktop = black;
    paint(desktop, 10, 10, 30, 26, 200);

    first_picture_t shown;
    EXPECT_TRUE(shown.usable(start, desktop));
    EXPECT_TRUE(shown.usable(start + 100ms, black));

    first_picture_t late;
    EXPECT_FALSE(late.usable(start, black));
    EXPECT_FALSE(late.usable(start + 200ms, black));
    EXPECT_TRUE(late.usable(start + 300ms, desktop));
    EXPECT_TRUE(late.usable(start + 400ms, black));

    first_picture_t loading;
    EXPECT_FALSE(loading.usable(start, black));
    EXPECT_FALSE(loading.usable(start + first_blank_delay - 1ms, black));
    EXPECT_TRUE(loading.usable(start + first_blank_delay, black));
  }

  TEST(LaunchReveal, AWindowFromBeforeTheFirstPictureMayStillShowTheDesktop) {
    const auto start = clock::now();
    observation_t seen {.window_present = true, .window = 1, .coverage = 1.0, .baseline_late = true};
    const auto at = [&](reveal_t &reveal, const clock::duration time, const double changed, const double detail) {
      seen.now = start + time;
      seen.changed = changed;
      seen.detail = detail;
      return reveal.update(seen);
    };

    // The desktop, a black screen and then a logo.
    reveal_t drawing {start, fullscreen_coverage};
    for (auto time = 0ms; time < 3s; time += 100ms) {
      EXPECT_EQ(at(drawing, time, 0.0, 0.22), reveal_t::result_e::waiting);
      EXPECT_EQ(drawing.state(), state_e::unchanged);
    }
    at(drawing, 3s, 0.22, 0.0);
    EXPECT_EQ(at(drawing, 4s, 0.22, 0.01), reveal_t::result_e::waiting);
    EXPECT_EQ(at(drawing, 4500ms, 0.22, 0.01), reveal_t::result_e::reveal);

    // The application had already drawn a picture that stands still.
    reveal_t still {start, fullscreen_coverage};
    at(still, 0s, 0.0, 0.5);
    EXPECT_EQ(at(still, maximum_baseline_doubt - 100ms, 0.0, 0.5), reveal_t::result_e::waiting);
    EXPECT_EQ(still.state(), state_e::unchanged);
    EXPECT_EQ(at(still, maximum_baseline_doubt, 0.0, 0.5), reveal_t::result_e::waiting);
    EXPECT_EQ(at(still, maximum_baseline_doubt + required_ready_time, 0.0, 0.5), reveal_t::result_e::reveal);

    // A launcher was open for long before the game window, which still shows the desktop.
    reveal_t launcher {start, fullscreen_coverage};
    seen.coverage = 0.1;
    for (auto time = 0s; time < 20s; ++time) {
      EXPECT_EQ(at(launcher, time, 0.0, 0.4), reveal_t::result_e::waiting);
    }
    seen.coverage = 1.0;
    seen.window = 2;
    EXPECT_EQ(at(launcher, 20s, 0.05, 0.4), reveal_t::result_e::waiting);
    EXPECT_EQ(at(launcher, 29s, 0.05, 0.4), reveal_t::result_e::waiting);
    EXPECT_EQ(launcher.state(), state_e::unchanged);
    // The same when the launcher's own window grows.
    reveal_t growing {start, fullscreen_coverage};
    seen.coverage = 0.1;
    at(growing, 0s, 0.0, 0.4);
    at(growing, 20s, 0.0, 0.4);
    seen.coverage = 1.0;
    at(growing, 21s, 0.05, 0.4);
    EXPECT_EQ(at(growing, 30s, 0.05, 0.4), reveal_t::result_e::waiting);
    EXPECT_EQ(growing.state(), state_e::unchanged);
  }

  TEST(LaunchReveal, ThePictureHasToLastAndRevealsOnce) {
    const auto start = clock::now();
    reveal_t reveal {start, minimum_window_coverage};
    auto blank = drawn(start + 400ms, 0.2);
    blank.detail = 0.0;
    EXPECT_EQ(reveal.update(drawn(start, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 300ms, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(blank), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 500ms, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 900ms, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 1000ms, 0.2)), reveal_t::result_e::reveal);
    EXPECT_EQ(reveal.update(drawn(start + 1100ms, 0.2)), reveal_t::result_e::done);
  }

  TEST(LaunchReveal, FullscreenRuleIgnoresASmallLoadingWindow) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    EXPECT_EQ(reveal.update(drawn(start, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 5s, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.state(), state_e::window_too_small);
    EXPECT_EQ(reveal.update(drawn(start + 6s, 1.0)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 7s, 1.0)), reveal_t::result_e::reveal);
  }

  TEST(LaunchReveal, TimeoutFiresOnceAndALateSignalIsStillReported) {
    const auto start = clock::now();
    reveal_t reveal {start, minimum_window_coverage};
    observation_t nothing;
    nothing.now = start + reveal_timeout;
    EXPECT_EQ(reveal.update(nothing), reveal_t::result_e::timeout);
    EXPECT_EQ(reveal.update(nothing), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 60s, 1.0)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 61s, 1.0)), reveal_t::result_e::reveal);
  }

  TEST(LaunchReveal, AVisibleGameWindowGetsLongerToLoad) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    EXPECT_EQ(reveal.update(drawn(start + reveal_timeout, 0.2)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + loading_timeout, 0.2)), reveal_t::result_e::timeout);
  }

  TEST(LaunchReveal, EachNewGameWindowStartsTheTimeoutAgain) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    const auto at = [&](const clock::duration time, const clock::duration window_since) {
      auto seen = drawn(start + time, 0.1);
      seen.window_since = start + window_since;
      return reveal.update(seen);
    };
    EXPECT_EQ(at(13s, 13s), reveal_t::result_e::waiting);
    EXPECT_EQ(at(88s, 88s), reveal_t::result_e::waiting);
    EXPECT_EQ(at(88s + loading_timeout - 1s, 88s), reveal_t::result_e::waiting);
    // Going back to an older window is not progress.
    EXPECT_EQ(at(88s + loading_timeout, 13s), reveal_t::result_e::timeout);
  }

  TEST(LaunchReveal, DetailIgnoresEdgesAndCursorsButSeesASmallLogo) {
    auto title_bar = solid(64, 36, 255);
    paint(title_bar, 0, 0, 64, 1, 30);
    paint(title_bar, 54, 33, 64, 36, 30);
    paint(title_bar, 30, 20, 31, 21, 30);
    EXPECT_LT(detail_share(title_bar, {}), minimum_detail);
    auto logo = solid(64, 36, 0);
    paint(logo, 29, 17, 35, 19, 90);
    EXPECT_GT(detail_share(logo, {}), minimum_detail);
  }

  TEST(LaunchReveal, MessagesFollowTheLaunch) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity;
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      return message.update(activity);
    };
    EXPECT_FALSE(at(5s));
    EXPECT_EQ(message.shown(), message_e::starting);
    activity.store_idle_since = start + 7s;
    EXPECT_FALSE(at(7s));
    EXPECT_TRUE(at(9s));
    EXPECT_EQ(message.shown(), message_e::waiting_for_store);
    // The store sits there: it may want a click.
    EXPECT_FALSE(at(17s));
    EXPECT_TRUE(at(19s));
    EXPECT_EQ(message.shown(), message_e::needs_attention);
    activity.game_window = true;
    activity.game_window_since = start + 20s;
    EXPECT_FALSE(at(20s));
    EXPECT_TRUE(at(22s));
    EXPECT_EQ(message.shown(), message_e::loading);
    // Counted from when the game window appeared.
    EXPECT_FALSE(at(32s));
    EXPECT_FALSE(at(50s));
    EXPECT_TRUE(at(52s));
    EXPECT_EQ(message.shown(), message_e::taking_longer);
  }

  TEST(LaunchReveal, EachGameWindowCountsAsLoadingAgain) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity;
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      message.update(activity);
      return message.shown();
    };
    at(31s);
    EXPECT_EQ(at(33s), message_e::taking_longer);
    activity.game_window = true;
    activity.game_window_since = start + 40s;
    at(40s);
    EXPECT_EQ(at(42s), message_e::loading);
    at(71s);
    EXPECT_EQ(at(73s), message_e::taking_longer);
    // An anti-cheat window makes way for the game itself.
    activity.game_window_since = start + 80s;
    at(80s);
    EXPECT_EQ(at(82s), message_e::loading);
  }

  TEST(LaunchReveal, LogosOnBlackRevealOverADarkDesktop) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    observation_t seen {.now = start, .window_present = true, .window = 1, .coverage = 1.0};
    const auto at = [&](const clock::duration time, const double changed, const double detail) {
      seen.now = start + time;
      seen.changed = changed;
      seen.detail = detail;
      return reveal.update(seen);
    };
    // The window still shows the desktop.
    at(1s, 0.02, 0.20);
    at(2s, 0.02, 0.20);
    EXPECT_EQ(reveal.state(), state_e::unchanged);
    at(3s, 0.18, 0.0);
    EXPECT_EQ(reveal.state(), state_e::blank);
    EXPECT_EQ(at(4s, 0.22, 0.06), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.state(), state_e::ready);
    // Another window starts over: it can show the desktop again.
    seen.window = 2;
    EXPECT_EQ(at(5s, 0.02, 0.20), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.state(), state_e::unchanged);
    // The black screen alone changes enough here, but the logos hide some of that change.
    at(6s, 0.32, 0.0);
    at(7s, 0.28, 0.06);
    EXPECT_EQ(at(8s, 0.28, 0.06), reveal_t::result_e::reveal);
  }

  TEST(LaunchReveal, ADesktopThatReturnsAfterABlankScreenDoesNotReveal) {
    const auto start = clock::now();
    // Recorded from a game on a dark wallpaper: changed and detail, every 100 ms from each time on.
    struct step_t {
      std::chrono::milliseconds until;
      double changed;
      double detail;
    };

    for (const double blank : {0.35, 0.18}) {
      reveal_t reveal {start, fullscreen_coverage};
      auto time = 13'600ms;
      for (const auto &step : {step_t {13'800ms, 0.0, 0.12}, step_t {14'900ms, blank, 0.0}, step_t {16'800ms, 0.0, 0.12}, step_t {20'300ms, blank, 0.0}}) {
        for (; time < step.until; time += 100ms) {
          EXPECT_EQ(reveal.update({.now = start + time, .window_present = true, .window = 1, .coverage = 1.0, .changed = step.changed, .detail = step.detail}), reveal_t::result_e::waiting) << time.count();
        }
      }
      reveal.update({.now = start + time, .window_present = true, .window = 1, .coverage = 1.0, .changed = blank, .detail = 0.01});
      EXPECT_EQ(reveal.update({.now = start + time + 500ms, .window_present = true, .window = 1, .coverage = 1.0, .changed = blank, .detail = 0.01}), reveal_t::result_e::reveal);
    }
  }

  TEST(LaunchReveal, AnythingOnAPlainDesktopIsNew) {
    observation_t seen {.window_present = true, .coverage = 1.0, .changed = 0.0, .detail = 0.0, .baseline_blank = true};
    EXPECT_EQ(classify(seen, fullscreen_coverage), state_e::blank);
    seen.changed = 0.05;
    seen.detail = 0.05;
    EXPECT_EQ(classify(seen, fullscreen_coverage), state_e::ready);
  }

  TEST(LaunchReveal, WaitsForTheTaskbarToLeaveAFullScreenGame) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    auto sample = drawn(start, 1.0);
    sample.under_taskbar = true;
    sample.frozen = true;
    // A frozen game keeps the taskbar in front for as long as it is frozen.
    for (auto second = 0s; second < 30s; ++second) {
      sample.now = start + second;
      EXPECT_EQ(reveal.update(sample), reveal_t::result_e::waiting);
    }
    EXPECT_EQ(reveal.state(), state_e::under_taskbar);
    EXPECT_EQ(reveal.update(drawn(start + 30s, 1.0)), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.update(drawn(start + 30s + required_ready_time, 1.0)), reveal_t::result_e::reveal);
  }

  TEST(LaunchReveal, AStuckTaskbarDoesNotHoldTheSplash) {
    const auto start = clock::now();
    reveal_t reveal {start, fullscreen_coverage};
    auto sample = drawn(start, 1.0);
    sample.under_taskbar = true;
    EXPECT_EQ(reveal.update(sample), reveal_t::result_e::waiting);
    sample.now = start + maximum_taskbar_wait;
    EXPECT_EQ(reveal.update(sample), reveal_t::result_e::reveal);
    EXPECT_EQ(classify(sample, minimum_window_coverage), state_e::ready);
  }

  TEST(LaunchReveal, AMessageBoxFromTheGameAsksForAttention) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity {.now = start + 5s, .game_window = true, .dialog_since = start + 5s};
    EXPECT_FALSE(message.update(activity));
    activity.now = start + 7s;
    message.update(activity);
    activity.now = start + 9s;
    EXPECT_TRUE(message.update(activity));
    EXPECT_EQ(message.shown(), message_e::needs_attention);
    EXPECT_EQ(message.waiting(), waiting_e::game);
  }

  TEST(LaunchReveal, NamesWhoMayBeWaiting) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity;
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      return message.update(activity);
    };
    activity.store_idle_since = start;
    at(10s);
    EXPECT_TRUE(at(12s));
    EXPECT_EQ(message.waiting(), waiting_e::store);
    // The same message about someone else.
    activity.system_dialog_since = start + 13s;
    EXPECT_FALSE(at(14s));
    at(15s);
    EXPECT_TRUE(at(17s));
    EXPECT_EQ(message.shown(), message_e::needs_attention);
    EXPECT_EQ(message.waiting(), waiting_e::windows);
  }

  TEST(LaunchReveal, SignsOfAPromptAskForAttentionUntilTheyEnd) {
    const auto start = clock::now();
    const auto shown = [&](activity_t activity, const clock::duration time) {
      message_t message {start};
      activity.game_window = true;
      activity.now = start + time;
      message.update(activity);
      activity.now += message_settle_time;
      message.update(activity);
      return message.shown();
    };
    EXPECT_EQ(shown({.likely_dialog_since = start}, 3s), message_e::loading);
    EXPECT_EQ(shown({.likely_dialog_since = start}, 5s), message_e::needs_attention);
    EXPECT_EQ(shown({.idle_since = start}, 5s), message_e::loading);
    EXPECT_EQ(shown({.idle_since = start}, 10s), message_e::needs_attention);
    // Neither an anti-cheat program nor a frozen window waits for the player.
    EXPECT_EQ(shown({.anti_cheat = true, .likely_dialog_since = start, .idle_since = start}, 20s), message_e::starting_anti_cheat);
    EXPECT_EQ(shown({.frozen_since = start + 10s, .idle_since = start}, 20s), message_e::loading);

    message_t message {start};
    activity_t activity {.now = start + 10s, .game_window = true, .idle_since = start};
    message.update(activity);
    activity.now = start + 12s;
    message.update(activity);
    EXPECT_EQ(message.shown(), message_e::needs_attention);
    activity.idle_since.reset();
    message.update(activity);
    activity.now = start + 14s;
    message.update(activity);
    EXPECT_EQ(message.shown(), message_e::loading);
  }

  TEST(LaunchReveal, AnIdleLauncherWaitsForThePlayer) {
    const auto start = clock::now();
    const activity_t launcher {.now = start + 5s, .game_window = true, .idle_since = start, .idle_coverage = 0.08};
    EXPECT_TRUE(launcher_waits(launcher));
    const auto waits = [&](const auto &change) {
      auto activity = launcher;
      change(activity);
      return launcher_waits(activity);
    };
    EXPECT_FALSE(waits([&](auto &activity) { activity.now = start + 4s; }));
    EXPECT_FALSE(waits([](auto &activity) { activity.idle_since.reset(); }));
    // Such as a small picture while the game loads.
    EXPECT_FALSE(waits([](auto &activity) { activity.idle_coverage = 0.01; }));
    EXPECT_FALSE(waits([](auto &activity) { activity.anti_cheat = true; }));
    EXPECT_FALSE(waits([&](auto &activity) { activity.frozen_since = start; }));
    EXPECT_FALSE(waits([&](auto &activity) { activity.dialog_since = start; }));
    EXPECT_FALSE(waits([&](auto &activity) { activity.system_dialog_since = start; }));
    EXPECT_FALSE(waits([&](auto &activity) { activity.likely_dialog_since = start; }));
  }

  TEST(LaunchReveal, AStillWindowIsMeasuredByItsOwnPicture) {
    const auto start = clock::now();
    const area_t area {0.25, 0.25, 0.75, 0.75};
    stillness_t stillness;
    auto picture = solid(64, 36, 40);
    EXPECT_FALSE(stillness.update(start, 1, area, nullptr));
    EXPECT_EQ(stillness.update(start + 1s, 1, area, &picture), start + 1s);
    // The desktop around it does not matter.
    paint(picture, 0, 0, 10, 36, 200);
    EXPECT_EQ(stillness.update(start + 2s, 1, area, &picture), start + 1s);
    paint(picture, 30, 15, 31, 16, 200);
    EXPECT_EQ(stillness.update(start + 3s, 1, area, &picture), start + 3s);
    EXPECT_EQ(stillness.update(start + 4s, 1, area, &picture), start + 3s);
    EXPECT_EQ(stillness.update(start + 5s, 2, area, &picture), start + 5s);
  }

  TEST(LaunchReveal, AnApplicationIsQuietWhileItDoesAlmostNothing) {
    const auto start = clock::now();
    quietness_t quietness;
    EXPECT_TRUE(quietness.due(start));
    quietness.update(start, {{1, {5s, 1000}}});
    EXPECT_FALSE(quietness.due(start + 500ms));
    EXPECT_FALSE(quietness.since());
    quietness.update(start + 1s, {{1, {5s + 20ms, 2000}}});
    quietness.update(start + 2s, {{1, {5s + 40ms, 3000}}});
    EXPECT_EQ(quietness.since(), start);
    EXPECT_NEAR(quietness.cpu(), 0.02, 0.001);
    // Work, downloads and new programs are progress.
    quietness.update(start + 3s, {{1, {5s + 540ms, 3000}}});
    EXPECT_FALSE(quietness.since());
    quietness.update(start + 4s, {{1, {5s + 540ms, 3000}}});
    EXPECT_EQ(quietness.since(), start + 3s);
    quietness.update(start + 5s, {{1, {5s + 540ms, 9'000'000}}});
    EXPECT_FALSE(quietness.since());
    quietness.update(start + 6s, {{1, {5s + 540ms, 9'000'000}}, {2, {0s, 0}}});
    EXPECT_FALSE(quietness.since());
    // A process that ends changes nothing.
    quietness.update(start + 7s, {{1, {5s + 540ms, 9'000'000}}});
    EXPECT_EQ(quietness.since(), start + 6s);
    quietness.update(start + 8s, {});
    EXPECT_FALSE(quietness.since());
  }

  TEST(LaunchReveal, AShortStepDoesNotFlicker) {
    const auto start = clock::now();
    message_t message {start};
    EXPECT_FALSE(message.update({.now = start + 1s, .store_idle_since = start + 1s}));
    EXPECT_FALSE(message.update({.now = start + 2s}));
    EXPECT_FALSE(message.update({.now = start + 9s}));
    EXPECT_EQ(message.shown(), message_e::starting);
  }

  TEST(LaunchReveal, OnlyALongUnbrokenFreezeIsReported) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity;
    activity.game_window = true;
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      return message.update(activity);
    };
    at(0s);
    EXPECT_TRUE(at(2s));
    activity.frozen_since = start + 3s;
    EXPECT_FALSE(at(17s));
    // A short recovery starts the count again.
    activity.frozen_since = start + 18s;
    EXPECT_FALSE(at(29s));
    EXPECT_EQ(message.shown(), message_e::loading);
    EXPECT_FALSE(at(33s));
    EXPECT_TRUE(at(35s));
    EXPECT_EQ(message.shown(), message_e::not_responding);
    activity.frozen_since.reset();
    EXPECT_FALSE(at(36s));
    EXPECT_TRUE(at(38s));
    EXPECT_EQ(message.shown(), message_e::taking_longer);
  }

  TEST(LaunchReveal, NamesTheAntiCheatUntilTheGameOpens) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity {.game_window = true, .game_window_since = start + 10s, .anti_cheat = true};
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      message.update(activity);
      return message.shown();
    };
    at(10s);
    EXPECT_EQ(at(12s), message_e::starting_anti_cheat);
    at(62s);
    EXPECT_EQ(at(64s), message_e::starting_anti_cheat);
    activity.anti_cheat = false;
    activity.game_window_since = start + 65s;
    at(65s);
    EXPECT_EQ(at(67s), message_e::loading);
  }

  TEST(LaunchReveal, AMessageBoxDuringTheAntiCheatHasToStayLonger) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity {.game_window = true, .game_window_since = start, .anti_cheat = true, .dialog_since = start + 10s};
    const auto at = [&](const clock::duration time) {
      activity.now = start + time;
      message.update(activity);
      return message.shown();
    };
    at(10s);
    at(17s);
    EXPECT_EQ(at(17900ms), message_e::starting_anti_cheat);
    at(18s);
    EXPECT_EQ(at(20s), message_e::needs_attention);
  }

  TEST(LaunchReveal, AStuckAntiCheatIsReportedAsSlow) {
    const auto start = clock::now();
    message_t message {start};
    activity_t activity {.now = start + 70s, .game_window = true, .game_window_since = start + 10s, .anti_cheat = true};
    message.update(activity);
    activity.now += 2s;
    message.update(activity);
    EXPECT_EQ(message.shown(), message_e::taking_longer);
  }

  TEST(LaunchReveal, KeepsHidingTheScreenOnceTheApplicationEnded) {
    using result_e = closing_t::result_e;
    const auto start = clock::now();
    closing_t closing {start};
    EXPECT_EQ(closing.update({.now = start, .running = true}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 9s, .running = true}), result_e::hide);
    // Slow to end.
    EXPECT_EQ(closing.update({.now = start + 10s, .running = true}), result_e::slow);
    EXPECT_EQ(closing.update({.now = start + 40s, .running = true}), result_e::slow);
    EXPECT_EQ(closing.update({.now = start + 41s}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 60s}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 61s}), result_e::ended);
    // A replacement window is still loading.
    EXPECT_EQ(closing.update({.now = start + 61s, .running = true, .full_screen_window = true}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 61s, .running = true}), result_e::still_running);
  }

  TEST(LaunchReveal, ShowsLaunchersAndMessagesThatStay) {
    using result_e = closing_t::result_e;
    const auto start = clock::now();
    closing_t closing {start};
    EXPECT_EQ(closing.update({.now = start, .other_window = true}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 500ms}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 1s, .other_window = true}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 1900ms, .other_window = true}), result_e::hide);
    EXPECT_EQ(closing.update({.now = start + 2s, .other_window = true}), result_e::other_window);
  }

  TEST(LaunchReveal, TurnsPicturesOfRotatedDisplaysUpright) {
    // 3x2 pixels, numbered by row.
    const auto numbered = [](const int width, const int height, const std::vector<std::uint8_t> &values) {
      picture_t picture {width, height, {}};
      for (const auto value : values) {
        picture.rgb.insert(picture.rgb.end(), 3, value);
      }
      return picture;
    };
    const auto captured = numbered(3, 2, {0, 1, 2, 3, 4, 5});
    EXPECT_EQ(upright(captured, 0).rgb, captured.rgb);
    // Like the cursor in display_vram.cpp: a display turned by 90 degrees has its top left at the bottom left.
    const auto quarter = upright(captured, 1);
    EXPECT_EQ(quarter.width, 2);
    EXPECT_EQ(quarter.height, 3);
    EXPECT_EQ(quarter.rgb, numbered(2, 3, {3, 0, 4, 1, 5, 2}).rgb);
    EXPECT_EQ(upright(captured, 2).rgb, numbered(3, 2, {5, 4, 3, 2, 1, 0}).rgb);
    EXPECT_EQ(upright(captured, 3).rgb, numbered(2, 3, {2, 5, 1, 4, 0, 3}).rgb);
    EXPECT_EQ(upright(upright(captured, 1), 3).rgb, captured.rgb);
  }

  TEST(LaunchReveal, WatchesTheLauncherAfterTheGameWasFullScreen) {
    using windows_t = std::vector<app_window_t>;
    const app_window_t game {1.0};
    const app_window_t launcher {0.3};
    const app_window_t tooltip {0.01};
    EXPECT_EQ(window_to_watch({}, true), std::nullopt);
    EXPECT_EQ(window_to_watch(windows_t {launcher, game}, false), 1);
    EXPECT_EQ(window_to_watch(windows_t {launcher, {1.0, true}}, true), std::nullopt);
    // A windowed application never hid the desktop.
    EXPECT_EQ(window_to_watch(windows_t {launcher}, false), std::nullopt);
    EXPECT_EQ(window_to_watch(windows_t {tooltip, launcher}, true), 1);
    EXPECT_EQ(window_to_watch(windows_t {tooltip}, true), std::nullopt);
    EXPECT_EQ(window_to_watch(windows_t {{0.3, true}}, true), std::nullopt);
    // Closing one would leave the other.
    EXPECT_EQ(window_to_watch(windows_t {launcher, launcher}, true), std::nullopt);
  }

  TEST(LaunchReveal, ARunningApplicationComesBackQuicklyInItsNextWindow) {
    using result_e = closing_t::result_e;
    const clock::time_point start {};
    const auto update = [&](closing_t &closing, const clock::duration time, const bool running, const bool reopened) {
      return closing.update({.now = start + time, .running = running, .full_screen_window = reopened, .reopened = reopened});
    };
    closing_t next_video {start};
    EXPECT_EQ(update(next_video, 0ms, true, false), result_e::hide);
    EXPECT_EQ(update(next_video, 100ms, true, true), result_e::hide);
    EXPECT_EQ(update(next_video, 500ms, true, true), result_e::hide);
    EXPECT_EQ(update(next_video, 600ms, true, true), result_e::reopened);
    // A window that is only there for a moment while the application closes.
    closing_t ending {start};
    EXPECT_EQ(update(ending, 0ms, true, true), result_e::hide);
    EXPECT_EQ(update(ending, 300ms, true, false), result_e::hide);
    EXPECT_EQ(update(ending, 400ms, true, true), result_e::hide);
    EXPECT_EQ(update(ending, 800ms, true, true), result_e::hide);
    EXPECT_EQ(update(ending, 900ms, false, true), result_e::hide);
  }

  TEST(LaunchReveal, AdoptsANewFullScreenWindowWhenNothingIsKnown) {
    using windows_t = std::vector<unknown_window_t>;
    const clock::time_point start {};
    const auto opened = start + 5s;
    const auto now = opened + unidentified_delay;
    const unknown_window_t game {1.0, false, true, opened};
    const unknown_window_t overlay {1.0, false, false, opened};
    const unknown_window_t launcher {0.3, false, true, opened};
    EXPECT_EQ(window_to_adopt({}, start, now), std::nullopt);
    EXPECT_EQ(window_to_adopt(windows_t {overlay, launcher, game}, start, now), 2);
    // There is still time to learn whose it is.
    EXPECT_EQ(window_to_adopt(windows_t {game}, start, now - 1ms), std::nullopt);
    // Open since before the launch.
    EXPECT_EQ(window_to_adopt(windows_t {{1.0, false, true, start}}, start, now), std::nullopt);
    EXPECT_EQ(window_to_adopt(windows_t {{1.0, true, true, opened}}, start, now), std::nullopt);
    EXPECT_EQ(window_to_adopt(windows_t {launcher, overlay}, start, now), std::nullopt);
  }

  TEST(LaunchReveal, LaunchersAndOverlaysAreNotTheApplication) {
    EXPECT_TRUE(can_be_application("Game.exe", ""));
    EXPECT_FALSE(can_be_application("steamwebhelper.exe", store_name("steamwebhelper.exe", "")));
    EXPECT_FALSE(can_be_application("playnite.fullscreenapp.exe", ""));
    EXPECT_FALSE(can_be_application("", ""));
  }

  TEST(LaunchReveal, KnowsStoresByProgramOrPackage) {
    EXPECT_EQ(store_name("Steam.exe", ""), "Steam");
    EXPECT_EQ(store_name("anything.exe", "Microsoft.GamingApp_1.0.0.0_x64__8wekyb3d8bbwe"), "Xbox");
    EXPECT_EQ(store_name("notepad.exe", ""), "");
  }

  TEST(LaunchReveal, HistoryKeepsThePictureFromBeforeAStillDesktop) {
    const auto start = clock::now();
    history_t<int> history {3s};
    EXPECT_TRUE(history.empty());
    EXPECT_FALSE(history.at(start));
    history.push(start + 5700ms, 1);
    history.push(start + 8800ms, 2);
    // The desktop stays still until the game window appears five seconds later.
    history.push(start + 14200ms, 3);
    EXPECT_EQ(history.newest(), 3);
    EXPECT_EQ(history.at(start + 13900ms), 2);
    EXPECT_EQ(history.at(start + 14200ms), 3);
    // Entries that a newer old one replaced are dropped.
    EXPECT_FALSE(history.at(start + 5700ms));
  }

  TEST(LaunchReveal, WaitsWhileANewWindowStillShowsTheDesktop) {
    const auto start = clock::now();
    auto desktop = solid(64, 36, 10);
    paint(desktop, 20, 10, 44, 34, 90);
    const auto game = solid(64, 36, 60);
    reveal_t reveal {start, minimum_window_coverage};
    const auto observe = [&](const clock::duration time, const picture_t &picture) {
      auto observation = drawn(start + time, 1.0);
      observation.changed = changed_share(desktop, picture, {});
      observation.detail = 0.2;
      return reveal.update(observation);
    };
    EXPECT_EQ(observe(0s, desktop), reveal_t::result_e::waiting);
    EXPECT_EQ(observe(2s, desktop), reveal_t::result_e::waiting);
    EXPECT_EQ(reveal.state(), state_e::unchanged);
    EXPECT_EQ(observe(3s, game), reveal_t::result_e::waiting);
    EXPECT_EQ(observe(4s, game), reveal_t::result_e::reveal);
  }

  // Two bars that swap places, over everything between `top` and `bottom`.
  picture_t moving(picture_t picture, const int step, const int top, const int bottom) {
    paint(picture, 0, top, 64, bottom, 120);
    paint(picture, step % 2 * 32, top, step % 2 * 32 + 32, bottom, 200);
    return picture;
  }

  /**
   * @return When it counted as movement, or nothing within 12 seconds.
   */
  template<class T>
  std::optional<clock::duration> moves_after(T &&picture_at, const bool possible = true) {
    const auto start = clock::now();
    movement_t movement;
    for (auto time = 0ms; time <= 12s; time += 100ms) {
      const auto picture = picture_at(time);
      if (movement.update(start + time, &picture, possible)) {
        return time;
      }
    }
    return std::nullopt;
  }

  TEST(LaunchReveal, AFullScreenVideoNeedsNoWindow) {
    const auto desktop = solid(64, 36, 30);
    const auto video = [&](const std::chrono::milliseconds time) {
      return time < 2s ? desktop : moving(desktop, static_cast<int>(time / 500ms), 0, 36);
    };
    EXPECT_EQ(moves_after(video), 2s + required_movement_time);
    // A launcher or the desktop is in front.
    EXPECT_FALSE(moves_after(video, false));
  }

  TEST(LaunchReveal, MovementOnPartOfTheDisplayIsNotAFullScreenVideo) {
    const auto desktop = solid(64, 36, 30);
    // The taskbar stays.
    EXPECT_FALSE(moves_after([&](const std::chrono::milliseconds time) {
      return moving(desktop, static_cast<int>(time / 500ms), 0, 34);
    }));
  }

  TEST(LaunchReveal, AStillOrBrieflyMovingPictureIsNotAVideo) {
    const auto desktop = solid(64, 36, 30);
    EXPECT_FALSE(moves_after([&](const std::chrono::milliseconds time) {
      return time < 2s ? desktop : solid(64, 36, 200);
    }));
    EXPECT_FALSE(moves_after([&](const std::chrono::milliseconds time) {
      return moving(desktop, static_cast<int>(std::min(time, std::chrono::milliseconds(3s)) / 500ms), 0, 36);
    }));
    movement_t movement;
    EXPECT_FALSE(movement.update(clock::now(), nullptr, true));
  }
}  // namespace
