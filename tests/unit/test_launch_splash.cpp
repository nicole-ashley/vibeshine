#include "src/launch_splash.h"
#include "src/launch_splash_canvases.h"
#include "src/launch_splash_input.h"
#include "src/launch_splash_scene.h"
#include "src/launch_splash_software.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <nlohmann/json.hpp>

namespace {
  using namespace launch_splash;
  using namespace std::chrono_literals;

  art::image_t solid(const int width, const int height, const art::color_t color, const std::uint8_t alpha = 255) {
    art::image_t image {width, height, {}};
    for (int i = 0; i < width * height; ++i) {
      image.bgra.insert(image.bgra.end(), {color.b, color.g, color.r, alpha});
    }
    return image;
  }

  const std::uint8_t *pixel(const art::image_t &image, const double x, const double y) {
    return &image.bgra[(static_cast<std::size_t>(y * (image.height - 1)) * image.width + static_cast<std::size_t>(x * (image.width - 1))) * 4];
  }

  splash_t drawn_splash(const clock::time_point start) {
    splash_t splash {7, {.game = "Game", .source = {}, .texts = {}}, start};
    splash.mark_drawn(start);
    return splash;
  }

  TEST(LaunchSplash, FadesOnceAndThenHasNothingToDraw) {
    const auto start = clock::now();
    auto splash = drawn_splash(start);
    EXPECT_FLOAT_EQ(splash.frame(start + 10s)->opacity, 1.0f);
    EXPECT_TRUE(splash.reveal(start + 10s));
    EXPECT_FALSE(splash.reveal(start + 11s));
    EXPECT_NEAR(splash.frame(start + 10s + fade_time / 2)->opacity, 0.125f, 0.01f);
    EXPECT_FALSE(splash.frame(start + 10s + fade_time));
  }

  TEST(LaunchSplash, FadesInFromBlackOnceAClientSeesIt) {
    const auto start = clock::now();
    splash_t splash {1, {}, start};
    EXPECT_FLOAT_EQ(splash.frame(start + 10s)->brightness, 0.0f);
    splash.mark_drawn(start + 10s);
    splash.mark_drawn(start + 10s + fade_in_time / 2);
    EXPECT_NEAR(splash.frame(start + 10s + fade_in_time / 2)->brightness, 0.875f, 0.01f);
    EXPECT_FLOAT_EQ(splash.frame(start + 10s + fade_in_time)->brightness, 1.0f);
    EXPECT_FLOAT_EQ(splash.frame(start + 10s)->opacity, 1.0f);
  }

  TEST(LaunchSplash, CoversTheScreenAgainWhenTheApplicationCloses) {
    const auto start = clock::now();
    auto splash = drawn_splash(start);
    EXPECT_FALSE(splash.cover(start + 5s));
    EXPECT_TRUE(splash.reveal(start + 10s));
    EXPECT_FALSE(splash.frame(start + 60s));
    EXPECT_FALSE(splash.closing());

    EXPECT_TRUE(splash.cover(start + 60s));
    EXPECT_TRUE(splash.closing());
    EXPECT_FALSE(splash.cover(start + 61s));
    // Opaque black at once.
    const auto first = splash.frame(start + 60s);
    EXPECT_FLOAT_EQ(first->opacity, 1.0f);
    EXPECT_FLOAT_EQ(first->brightness, 0.0f);
    EXPECT_EQ(first->message, "Closing, just a moment…");
    splash.mark_drawn(start + 60s);
    EXPECT_FLOAT_EQ(splash.frame(start + 61s)->brightness, 1.0f);
    EXPECT_TRUE(splash.showing(start + 60s + closing_limit));
    EXPECT_FALSE(splash.frame(start + 60s + closing_hard_limit + fade_time));
    // The stream should end soon after the application.
    auto ended = splash;
    ended.end(start + 90s);
    EXPECT_TRUE(ended.showing(start + 89s + closing_limit));
    EXPECT_FALSE(ended.showing(start + 90s + closing_limit));
    splash.mark_drawn(start + 62s);
    EXPECT_TRUE(splash.press(start + 62s));
    EXPECT_FALSE(splash.frame(start + 63s));
    EXPECT_TRUE(splash.cover(start + 70s));
  }

  TEST(LaunchSplash, OnlyAClosingSplashOutlivesTheApplication) {
    const auto launch = show({.game = "Game", .source = {}, .texts = {}});
    release();
    EXPECT_FALSE(current());
    EXPECT_FALSE(cover(launch));
    const auto next = show({.game = "Game", .source = {}, .texts = {}});
    reveal(next, "test");
    EXPECT_FALSE(cover(launch));
    EXPECT_TRUE(cover(next));
    release();
    EXPECT_TRUE(current());
    remove();
    EXPECT_FALSE(current());
  }

  TEST(LaunchSplash, AlwaysEndsEvenWithoutADetector) {
    const auto start = clock::now();
    auto splash = drawn_splash(start);
    EXPECT_TRUE(splash.frame(start + hard_limit - 1s));
    EXPECT_FALSE(splash.frame(start + hard_limit + fade_time));
    splash.mark_drawn(start + hard_limit);
    EXPECT_FALSE(splash.holds_input(start + hard_limit));
  }

  TEST(LaunchSplash, DoesNotComeBackWhenItIsRevealedTooLate) {
    const auto start = clock::now();
    splash_t splash {1, {}, start};
    splash.mark_drawn(start);
    EXPECT_FALSE(splash.reveal(start + hard_limit));
    EXPECT_FALSE(splash.reveal(start + hard_limit + 1s));
    EXPECT_FALSE(splash.frame(start + hard_limit + 1s));
    EXPECT_TRUE(splash.cover(start + hard_limit + 2s));
    EXPECT_TRUE(splash.reveal(start + hard_limit + 3s));
  }

  TEST(LaunchSplash, SpinnerAppearsAfterADelayAndTurns) {
    const auto start = clock::now();
    const auto splash = drawn_splash(start);
    EXPECT_FLOAT_EQ(splash.frame(start + 500ms)->spinner_opacity, 0.0f);
    EXPECT_FLOAT_EQ(splash.frame(start + 2s)->spinner_opacity, 1.0f);
    EXPECT_NE(splash.frame(start + 2s)->spinner_turn, splash.frame(start + 2100ms)->spinner_turn);
  }

  TEST(LaunchSplash, OnlyHoldsInputWhileAClientCanSeeIt) {
    const auto start = clock::now();
    splash_t splash {1, {}, start};
    EXPECT_FALSE(splash.holds_input(start));
    splash.mark_drawn(start + 1s);
    EXPECT_TRUE(splash.holds_input(start + 1200ms));
    EXPECT_FALSE(splash.holds_input(start + 2s));
    splash.mark_drawn(start + 3s);
    splash.reveal(start + 3s);
    EXPECT_FALSE(splash.holds_input(start + 3s));
  }

  TEST(LaunchSplash, APressRevealsAfterTheGracePeriod) {
    const auto start = clock::now();
    auto splash = drawn_splash(start);
    EXPECT_FALSE(splash.press(start + 400ms));
    splash.mark_drawn(start + 2s);
    EXPECT_TRUE(splash.press(start + 2s));
    EXPECT_FALSE(splash.press(start + 2s));
  }

  TEST(LaunchSplash, MessagesOfferAPressOnlyWhenItHelps) {
    const auto start = clock::now();
    auto splash = drawn_splash(start);
    EXPECT_EQ(splash.frame(start)->message, "Launching, just a moment…");
    EXPECT_TRUE(splash.frame(start)->hint.empty());
    splash.set_message(message_e::needs_attention, "Xbox");
    EXPECT_EQ(splash.frame(start)->message, "Xbox may need your attention");
    EXPECT_FALSE(splash.frame(start)->hint.empty());
  }

  TEST(LaunchSplash, NamesAreNotTreatedAsPlaceholders) {
    EXPECT_EQ(texts_t {}.format(message_e::waiting_for_store, "{store}"), "Waiting for {store}…");
    EXPECT_EQ(texts_t {}.format(message_e::starting_anti_cheat, "BattlEye"), "Waiting for BattlEye…");
    EXPECT_EQ(texts_t {}.format(message_e::needs_attention, ""), "Something may need your attention");
  }

  TEST(LaunchSplash, SwallowsAWholePressEvenWhenTheSplashEndsInBetween) {
    input_filter_t filter;
    auto down = filter.press(1, true, true);
    EXPECT_FALSE(down.forward);
    EXPECT_TRUE(down.pressed);
    auto repeat = filter.press(1, true, false);
    EXPECT_FALSE(repeat.forward);
    EXPECT_FALSE(repeat.pressed);
    EXPECT_FALSE(filter.press(1, false, false).forward);
    EXPECT_TRUE(filter.press(1, true, false).forward);
  }

  TEST(LaunchSplash, CancelledFingersAreNotSwallowedAgain) {
    input_filter_t filter;
    for (const auto id : {1, 10, 19, 20}) {
      EXPECT_FALSE(filter.press(id, true, true).forward);
    }
    filter.cancel(10, 19);
    EXPECT_TRUE(filter.press(10, true, false).forward);
    EXPECT_TRUE(filter.press(19, true, false).forward);
    // Other kinds of input are still held down.
    EXPECT_TRUE(filter.swallowed(1));
    EXPECT_TRUE(filter.swallowed(20));
  }

  TEST(LaunchSplash, ReleasesAKeyThatTheHostAlreadyHolds) {
    input_filter_t filter;
    EXPECT_TRUE(filter.press(1, true, false).forward);
    EXPECT_TRUE(filter.press(1, false, true).forward);
  }

  TEST(LaunchSplash, ControllerButtonsAreSwallowedUntilReleased) {
    input_filter_t filter;
    auto pad = filter.controller(0, 0x1000, 0, 0, true);
    EXPECT_TRUE(pad.pressed);
    EXPECT_FALSE(pad.sticks);
    EXPECT_EQ(pad.buttons, 0u);
    // Same button still down: not another press.
    EXPECT_FALSE(filter.controller(0, 0x1000, 0, 0, true).pressed);
    // The splash is gone, but the button is still held. A second one works normally.
    pad = filter.controller(0, 0x3000, 0, 0, false);
    EXPECT_EQ(pad.buttons, 0x2000u);
    EXPECT_TRUE(pad.sticks);
    filter.controller(0, 0, 0, 0, false);
    EXPECT_EQ(filter.controller(0, 0x1000, 0, 0, false).buttons, 0x1000u);
  }

  TEST(LaunchSplash, SticksDoNotPressButTriggersDo) {
    input_filter_t filter;
    EXPECT_FALSE(filter.controller(0, 0, 0, 0, true).pressed);
    const auto pad = filter.controller(0, 0, 200, 0, true);
    EXPECT_TRUE(pad.pressed);
    EXPECT_EQ(pad.left_trigger, 0);
    EXPECT_EQ(filter.controller(0, 0, 200, 90, false).left_trigger, 0);
    EXPECT_EQ(filter.controller(0, 0, 200, 90, false).right_trigger, 90);
  }

  TEST(LaunchSplash, ControllersAreIndependent) {
    input_filter_t filter;
    filter.controller(0, 0x1000, 0, 0, true);
    EXPECT_EQ(filter.controller(1, 0x1000, 0, 0, false).buttons, 0x1000u);
  }

  TEST(LaunchSplashScene, PrefersTheApplicationsChoiceThenItsArtworkThenTheGlobalImage) {
    EXPECT_EQ(choose_source({"image", "mine.png", ""}, {}, {"cover.png"})->image_path, "mine.png");
    EXPECT_TRUE(choose_source({"image", "mine.png", ""}, {}, {"cover.png"})->chosen_by_user);
    EXPECT_FALSE(choose_source({"image", "mine.png", ""}, {}, {"cover.png"})->hide_name);
    EXPECT_TRUE(choose_source({"image", "mine.png", "", true}, {}, {"cover.png"})->hide_name);
    EXPECT_EQ(choose_source({}, {.image = "all.png"}, {"cover.png"})->image_path, "cover.png");
    EXPECT_FALSE(choose_source({}, {.image = "all.png"}, {"cover.png"})->chosen_by_user);
    EXPECT_EQ(choose_source({}, {.image = "all.png"}, {})->image_path, "all.png");
    EXPECT_EQ(choose_source({}, {.image = "all.png", .always_use_image = true}, {"cover.png"})->image_path, "all.png");
    EXPECT_EQ(choose_source({"image", "", ""}, {}, {"cover.png"})->image_path, "cover.png");
  }

  TEST(LaunchSplashScene, PlainBackgroundUsesNoImage) {
    const auto source = choose_source({"plain", "mine.png", "#102030"}, {.image = "all.png", .always_use_image = true}, {"cover.png"});
    EXPECT_TRUE(source->image_path.empty());
    EXPECT_EQ(source->color, (art::color_t {0x10, 0x20, 0x30}));
    EXPECT_EQ(choose_source({"plain", "", ""}, {.color = "#040506"}, {})->color, (art::color_t {4, 5, 6}));
  }

  TEST(LaunchSplashScene, KeepsOtherArtworkForUnreadablePictures) {
    const auto automatic = choose_source({}, {}, {"background.jpg", "", "icon.png"});
    EXPECT_EQ(automatic->image_path, "background.jpg");
    EXPECT_EQ(automatic->fallbacks, std::vector<std::string> {"icon.png"});
    const auto chosen = choose_source({"image", "mine.png", ""}, {}, {"cover.png"});
    EXPECT_EQ(chosen->image_path, "mine.png");
    EXPECT_EQ(chosen->fallbacks, std::vector<std::string> {"cover.png"});
    EXPECT_TRUE(choose_source({"plain", "", ""}, {}, {"cover.png"})->fallbacks.empty());
  }

  TEST(LaunchSplashScene, CanBeTurnedOff) {
    EXPECT_FALSE(choose_source({"off", "", ""}, {}, {}));
    EXPECT_FALSE(choose_source({}, {.enabled = false}, {}));
    EXPECT_TRUE(choose_source({"unknown", "", ""}, {}, {}));
  }

  TEST(LaunchSplashScene, MissingTranslationsStayEnglish) {
    const auto directory = std::filesystem::temp_directory_path() / "launch-splash-locale-test";
    std::filesystem::create_directories(directory);
    std::ofstream(directory / "xx.json") << R"({"launch_splash": {"starting": "Go", "loading": 4}})";
    std::ofstream(directory / "yy.json") << "not json";
    EXPECT_EQ(load_texts(directory, "xx").starting, "Go");
    EXPECT_EQ(load_texts(directory, "xx").loading, texts_t {}.loading);
    EXPECT_EQ(load_texts(directory, "yy").starting, texts_t {}.starting);
    EXPECT_EQ(load_texts(directory, "zz").starting, texts_t {}.starting);
    EXPECT_EQ(load_texts(directory, "../xx").starting, texts_t {}.starting);
    std::filesystem::remove_all(directory);
  }

  TEST(LaunchSplashScene, EveryShippedSentenceIsRead) {
    const auto repository = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
    std::ifstream file(repository / "src_assets/common/assets/web/public/assets/locale/en.json", std::ios::binary);
    auto catalog = nlohmann::json::parse(file);
    for (auto &text : catalog.at("launch_splash")) {
      text = "translated " + text.get<std::string>();
    }
    const auto directory = std::filesystem::temp_directory_path() / "launch-splash-catalog-test";
    std::filesystem::create_directories(directory);
    std::ofstream(directory / "xx.json") << catalog.dump();
    const auto texts = load_texts(directory, "xx");
    std::filesystem::remove_all(directory);
    const texts_t english;
    for (const auto text : {&texts_t::starting, &texts_t::waiting_for_store, &texts_t::loading, &texts_t::needs_attention, &texts_t::something_needs_attention, &texts_t::taking_longer, &texts_t::not_responding, &texts_t::closing, &texts_t::press_any_button}) {
      EXPECT_EQ(texts.*text, "translated " + english.*text);
    }
  }

  TEST(LaunchSplashScene, FindsTheSteamIdOfAnApplication) {
    EXPECT_EQ(parse_steam_id(""), 0u);
    EXPECT_EQ(parse_steam_id("none"), 0u);
    EXPECT_EQ(parse_steam_id("620"), 620u);
    EXPECT_EQ(parse_steam_id("4294967295"), 4294967295u);
    EXPECT_EQ(parse_steam_id("4294967296"), 0u);
    EXPECT_EQ(steam_app_id("notepad.exe", {}), 0u);
    EXPECT_EQ(steam_app_id("", {"notepad.exe", "steam://rungameid/620", "steam://rungameid/400"}), 620u);
    EXPECT_EQ(steam_app_id("steam://rungameid/70", {"steam://rungameid/620"}), 70u);
  }

  class LaunchSplashCanvases: public testing::Test {
  protected:
    std::atomic_int loads {0};
    std::atomic_int compositions {0};
    std::shared_ptr<const scene_t> scene = std::make_shared<scene_t>();
    canvases_t canvases {
      [this](const scene_t &) {
        ++loads;
        return canvases_t::artwork_t {};
      },
      [this](const scene_t &, const canvases_t::artwork_t &, const int width, const int height) {
        ++compositions;
        return art::compose({}, {}, width, height);
      }
    };
  };

  TEST_F(LaunchSplashCanvases, PreparedPicturesAreOnlyMadeOnce) {
    canvases.prepare(1, scene, 64, 36);
    const auto first = canvases.get(1, scene, 64, 36);
    ASSERT_TRUE(first);
    EXPECT_EQ(first, canvases.get(1, scene, 64, 36));
    EXPECT_EQ(loads, 1);
    EXPECT_EQ(compositions, 1);
  }

  TEST_F(LaunchSplashCanvases, AnotherSizeUsesTheArtworkThatIsAlreadyRead) {
    canvases.prepare(1, scene, 64, 36);
    EXPECT_EQ(canvases.get(1, scene, 32, 18)->picture.width, 32);
    // Waits for the prepared picture, which is made on another thread.
    EXPECT_EQ(canvases.get(1, scene, 64, 36)->picture.width, 64);
    EXPECT_EQ(loads, 1);
    EXPECT_EQ(compositions, 2);
  }

  TEST_F(LaunchSplashCanvases, ANewLaunchReplacesTheOldPictures) {
    const auto old = canvases.get(1, scene, 64, 36);
    const auto current = canvases.get(2, scene, 64, 36);
    EXPECT_NE(old, current);
    // An encoder that still shows the old launch does not push out the new one.
    EXPECT_TRUE(canvases.get(1, scene, 64, 36));
    EXPECT_EQ(current, canvases.get(2, scene, 64, 36));
    EXPECT_EQ(loads, 3);
  }

  TEST_F(LaunchSplashCanvases, FreesPicturesThatNobodyDraws) {
    const std::weak_ptr picture = canvases.get(1, scene, 64, 36);
    EXPECT_FALSE(picture.expired());
    canvases.clear();
    EXPECT_TRUE(picture.expired());
    EXPECT_TRUE(canvases.get(1, scene, 64, 36));
  }

  TEST(LaunchSplashArt, RecognisesArtworkByShape) {
    EXPECT_EQ(art::classify({}), art::kind_e::none);
    EXPECT_EQ(art::classify(solid(1920, 620, {1, 2, 3})), art::kind_e::background);
    EXPECT_EQ(art::classify(solid(600, 900, {1, 2, 3})), art::kind_e::cover);
    EXPECT_EQ(art::classify(solid(256, 256, {1, 2, 3})), art::kind_e::icon);
    EXPECT_EQ(art::classify(solid(600, 900, {1, 2, 3}, 0)), art::kind_e::icon);
  }

  TEST(LaunchSplashArt, ShippedPicturesAreNotArtwork) {
    EXPECT_TRUE(art::is_placeholder(""));
    EXPECT_TRUE(art::is_placeholder("./assets/box.png"));
    EXPECT_TRUE(art::is_placeholder("desktop.png"));
    EXPECT_FALSE(art::is_placeholder("C:\\covers\\box.png"));
  }

  TEST(LaunchSplashArt, ReadsColors) {
    EXPECT_EQ(art::parse_color("#102030"), (art::color_t {0x10, 0x20, 0x30}));
    EXPECT_EQ(art::parse_color("aabbcc"), (art::color_t {0xAA, 0xBB, 0xCC}));
    EXPECT_FALSE(art::parse_color("#12345"));
    EXPECT_FALSE(art::parse_color("#12345g"));
    EXPECT_FALSE(art::parse_color(""));
  }

  TEST(LaunchSplashArt, GreyIconsUseTheConfiguredColor) {
    EXPECT_FALSE(art::dark_hue(solid(64, 64, {200, 200, 200})));
    const auto red = art::dark_hue(solid(64, 64, {220, 30, 30}));
    ASSERT_TRUE(red);
    EXPECT_GT(red->r, red->g);
    EXPECT_LT(red->r, 60);
  }

  TEST(LaunchSplashArt, PlainColorIsExactAndPicksReadableText) {
    const auto light = art::compose({.image_path = {}, .color = {240, 230, 200}}, {}, 64, 36);
    EXPECT_EQ(pixel(light.picture, 0.5, 0.5)[0], 200);
    EXPECT_EQ(pixel(light.picture, 0.5, 0.5)[2], 240);
    EXPECT_TRUE(light.dark_text);
    EXPECT_FALSE(light.glow);
    EXPECT_TRUE(light.name_y);
    EXPECT_FALSE(art::compose({}, {}, 64, 36).dark_text);
  }

  TEST(LaunchSplashArt, ACoverStandsOnADarkCopyWithoutTheName) {
    const auto canvas = art::compose({}, solid(600, 900, {200, 100, 50}), 640, 360);
    EXPECT_FALSE(canvas.name_y);
    EXPECT_TRUE(canvas.glow);
    EXPECT_NEAR(pixel(canvas.picture, 0.5, 0.43)[2], 200, 2);
    EXPECT_LT(pixel(canvas.picture, 0.05, 0.43)[2], 90);
  }

  TEST(LaunchSplashArt, AChosenImageFillsTheScreenWhateverItsShape) {
    const auto canvas = art::compose({.image_path = {}, .chosen_by_user = true}, solid(600, 900, {200, 100, 50}), 640, 360);
    EXPECT_TRUE(canvas.name_y);
    EXPECT_NEAR(pixel(canvas.picture, 0.0, 0.1)[2], 200, 2);
  }

  TEST(LaunchSplashArt, TheNameCanBeHidden) {
    const auto wide = solid(1600, 900, {200, 100, 50});
    for (const auto &image : {art::image_t {}, wide, solid(64, 64, {200, 100, 50})}) {
      EXPECT_TRUE(art::compose({}, image, 640, 360).name_y);
      EXPECT_FALSE(art::compose({.image_path = {}, .hide_name = true}, image, 640, 360).name_y);
    }
    const auto chosen = art::compose({.image_path = {}, .chosen_by_user = true}, solid(600, 900, {200, 100, 50}), 640, 360);
    EXPECT_EQ(chosen.name_y, art::compose({}, wide, 640, 360).name_y);
  }

  TEST(LaunchSplashArt, TheSpinnerStandsHalfwayToTheMessage) {
    // The cover ends at 70% of the height, and the capitals of the message start at 87.7%.
    EXPECT_NEAR(art::compose({}, solid(600, 900, {200, 100, 50}), 1920, 1080).spinner_y, 0.789, 0.001);
    const auto below_name = [](const art::canvas_t &canvas) {
      const double baseline = *canvas.name_y + canvas.name_height * 0.72 * 0.41;
      return std::pair {canvas.spinner_y - baseline, canvas.message_y - 0.026 * 0.29 - canvas.spinner_y};
    };
    for (const auto &image : {art::image_t {}, solid(1920, 1080, {200, 100, 50}), solid(64, 64, {200, 100, 50})}) {
      const auto [above, below] = below_name(art::compose({}, image, 1920, 1080));
      EXPECT_NEAR(above, below, 0.001);
      EXPECT_GT(above, 0.03);
    }
  }

  TEST(LaunchSplashArt, HandlesTinyAndOddSizes) {
    for (const auto &image : {solid(1, 1, {9, 9, 9}), solid(3000, 1, {9, 9, 9}), solid(1, 3000, {9, 9, 9})}) {
      EXPECT_FALSE(art::compose({}, image, 33, 17).picture.empty());
    }
  }

  TEST(LaunchSplashArt, TextGlowsEvenlyAndFadesOut) {
    std::vector<std::uint8_t> coverage(400 * 300);
    for (int y = 145; y < 155; ++y) {
      std::fill_n(coverage.begin() + y * 400 + 195, 10, 255);
    }
    const auto glow = art::text_glow(coverage, 400, 300, 20);
    const auto at = [&](const int x, const int y) {
      return static_cast<int>(glow[y * 400 + x]);
    };
    EXPECT_GT(at(199, 149), at(210, 149));
    EXPECT_GT(at(210, 149), at(230, 149));
    EXPECT_GT(at(230, 149), 0);
    // No side is darker, unlike a shadow.
    EXPECT_NEAR(at(215, 149), at(184, 149), 2);
    EXPECT_NEAR(at(199, 165), at(199, 134), 2);
    EXPECT_EQ(at(0, 0), 0);
    EXPECT_EQ(at(199, 149 - static_cast<int>(20 * art::glow_reach) - 12), 0);
  }

  TEST(LaunchSplashArt, OnlyANameOnArtworkGlows) {
    std::vector<std::uint8_t> coverage(200 * 4);
    std::fill_n(coverage.begin() + 90, 20, 255);
    art::canvas_t canvas;
    canvas.picture = solid(200, 100, {200, 200, 200});
    canvas.glow = true;
    art::draw_name(canvas, coverage, 50, 5);
    EXPECT_EQ(canvas.picture.bgra[(50 * 200 + 100) * 4], 255);
    EXPECT_LT(pixel(canvas.picture, 0.5, 0.48)[0], 190);
    EXPECT_EQ(pixel(canvas.picture, 0.0, 0.0)[0], 200);

    canvas.picture = solid(200, 100, {200, 200, 200});
    canvas.glow = false;
    art::draw_name(canvas, coverage, 50, 5);
    EXPECT_EQ(pixel(canvas.picture, 0.5, 0.48)[0], 200);
    software::strip_t strip {50, 4, coverage};
    software::add_glow(strip, canvas, 5);
    EXPECT_TRUE(strip.glow.empty());
  }

  TEST(LaunchSplash, TheSpinnersGlowFadesWithIt) {
    auto canvas = std::make_shared<art::canvas_t>();
    canvas->picture = solid(200, 100, {200, 200, 200});
    canvas->spinner_radius = 0.1;
    canvas->glow = true;
    software::strip_t message {50, 50, std::vector<std::uint8_t>(200 * 50)};
    add_glow(message, *canvas, 5);
    software::blender_t blender;
    blender.set(canvas, message);
    frame_t frame;
    const auto beside = [&](const float opacity) {
      frame.spinner_opacity = opacity;
      // Just outside of the ring.
      return static_cast<int>(blender.draw(frame, nullptr, 0)[(81 * 200 + 113) * 4]);
    };
    EXPECT_EQ(beside(0), 200);
    const int half = beside(0.5);
    const int full = beside(1);
    EXPECT_LT(half, 200);
    EXPECT_LT(full, half);
    EXPECT_EQ(beside(0), 200);
  }

  TEST(LaunchSplash, FindsSteamGamesInCommands) {
    EXPECT_EQ(steam_app_id("steam://rungameid/1234"), 1234u);
    EXPECT_EQ(steam_app_id("cmd /c start steam://run/1234//-windowed/"), 1234u);
    EXPECT_EQ(steam_app_id(R"("C:\\Program Files (x86)\\Steam\\Steam.exe" -applaunch 1234 -novid)"), 1234u);
    EXPECT_EQ(steam_app_id("Steam://RunGameID/1234"), 1234u);
    // Added to Steam by hand.
    EXPECT_EQ(steam_app_id("steam://rungameid/17375808096043008000"), 0xf1234567u);
    EXPECT_EQ(steam_app_id("steam://rungameid/12345678901234567890"), 0u);
    EXPECT_EQ(steam_app_id("steam://open/bigpicture"), 0u);
    EXPECT_EQ(steam_app_id("notepad.exe"), 0u);
    EXPECT_EQ(steam_app_id(""), 0u);
  }

  TEST(LaunchSplash, DrawsInMainMemory) {
    auto canvas = std::make_shared<art::canvas_t>();
    canvas->picture = solid(200, 100, {100, 50, 0});
    software::strip_t message {90, 1, std::vector<std::uint8_t>(200)};
    message.coverage[7] = 255;
    software::blender_t blender;
    blender.set(canvas, message);

    frame_t frame;
    const auto pixel = [](const std::uint8_t *picture, const int x, const int y) {
      const auto *at = picture + (y * 200 + x) * 4;
      return art::color_t {at[2], at[1], at[0]};
    };
    // Rows of the captured picture can be padded.
    std::vector<std::uint8_t> captured(100 * 900, 200);
    auto *picture = blender.draw(frame, captured.data(), 900);
    EXPECT_EQ(pixel(picture, 0, 0), (art::color_t {100, 50, 0}));
    EXPECT_EQ(pixel(picture, 7, 90), (art::color_t {255, 255, 255}));
    EXPECT_EQ(pixel(picture, 8, 90), (art::color_t {100, 50, 0}));

    // The spinner's bright quarter starts at the top and moves clockwise without leaving a trail.
    canvas->spinner_radius = 0.1;
    frame.spinner_opacity = 1;
    picture = blender.draw(frame, captured.data(), 900);
    const auto top = pixel(picture, 99, 71);
    const auto bottom = pixel(picture, 99, 90);
    EXPECT_GT(top.b, bottom.b);
    EXPECT_GT(bottom.b, 0);
    frame.spinner_turn = 0.5;
    picture = blender.draw(frame, captured.data(), 900);
    EXPECT_GT(pixel(picture, 100, 90).b, pixel(picture, 100, 71).b);
    frame.spinner_opacity = 0;
    EXPECT_EQ(pixel(blender.draw(frame, captured.data(), 900), 99, 90), (art::color_t {100, 50, 0}));

    frame.brightness = 0.5;
    EXPECT_EQ(pixel(blender.draw(frame, captured.data(), 900), 0, 0), (art::color_t {50, 25, 0}));
    frame.brightness = 1;
    frame.opacity = 0.5;
    EXPECT_EQ(pixel(blender.draw(frame, captured.data(), 900), 0, 50), (art::color_t {150, 125, 100}));
    EXPECT_EQ(pixel(blender.draw(frame, nullptr, 0), 0, 50), (art::color_t {50, 25, 0}));
    frame.opacity = 0;
    EXPECT_EQ(pixel(blender.draw(frame, captured.data(), 900), 199, 99), (art::color_t {200, 200, 200}));
  }
}  // namespace
