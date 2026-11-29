// firmware/test/test_cv/test_cv.cpp
#include <unity.h>
#include <string.h>
#include "cv.h"

static void fill_frame(uint8_t* f, uint8_t val) {
    memset(f, val, CV_PIXELS);
}

// Draw a rectangular walker-blob spanning rows [y0, y1], columns [cx-hw, cx+hw].
// Pixel value 200 over background 100 -> frame_diff threshold (30) is cleared.
static void draw_walker(uint8_t* f, int y0, int y1, int cx, int hw) {
    fill_frame(f, 100);
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= CV_H) continue;
        for (int x = cx - hw; x <= cx + hw; x++) {
            if (x < 0 || x >= CV_W) continue;
            f[y * CV_W + x] = 200;
        }
    }
}

static void prime_bg(CVState& state) {
    uint8_t bg[CV_PIXELS];
    fill_frame(bg, 100);
    cv_process(state, bg, 50);
}

// Let the event state machine see QUIET_FRAMES+1 empty frames so any active
// event finalizes before the next test assertion.
static void quiesce(CVState& state) {
    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    for (int i = 0; i < CV_EVENT_QUIET_FRAMES + 1; i++) cv_process(state, bg, 50);
}

void setUp(void) {}
void tearDown(void) {}

void test_no_change_no_event() {
    CVState state; cv_init(state);
    uint8_t frame[CV_PIXELS]; fill_frame(frame, 128);
    CVResult r1 = cv_process(state, frame, 50);
    TEST_ASSERT_EQUAL_INT(0, r1.entries_delta);
    CVResult r2 = cv_process(state, frame, 50);
    TEST_ASSERT_EQUAL_INT(0, r2.entries_delta);
    TEST_ASSERT_EQUAL_INT(0, r2.exits_delta);
}

void test_cv_init_clears_state() {
    CVState state;
    state.entries = 99; state.exits = 88; state.event_active = true;
    cv_init(state);
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
    TEST_ASSERT_FALSE(state.bg_valid);
    TEST_ASSERT_FALSE(state.event_active);
}

void test_cv_reset_counts() {
    CVState state; cv_init(state);
    state.entries = 5; state.exits = 3;
    cv_reset_counts(state);
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_walker_up_through_frame_is_entry() {
    // Simulate a walker traversing from bottom to top of frame.
    // Per-frame fg_count and centroid (11-wide column, height H -> n=11*H):
    //   t0 y=60..95 n=396 c=77   <- event starts (n >= ENTER=300)
    //   t1 y=30..95 n=726 c=62
    //   t2 y=0..95  n=1056 c=47
    //   t3 y=0..60  n=671 c=30
    //   t4 y=0..25  n=286 c=12   (below EXIT=200, quiet=1)
    //   t5 y=0..10  n=121 c=5    (below EXIT, quiet=2)
    //   t6 empty                  quiet=3 -> finalize
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(1, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_walker_down_through_frame_is_exit() {
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{0,35},{0,65},{0,95},{35,95},{70,95},{85,95}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(1, state.exits);
}

void test_approach_retreat_without_full_extent_does_not_fire() {
    // Walker approaches from bottom, reaches y=30, retreats, never reaches top.
    // Extent gate requires min_y_seen <= 10; this event tops out at y=30 so
    // extent never clears and no fire occurs regardless of trajectory score.
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{40,95},{30,95},{40,95},{60,95},{80,95}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_brief_burst_below_min_duration_does_not_fire() {
    // One frame of large fg, then gone. Event starts, immediately quiesces,
    // duration ends up below CV_EVENT_MIN_FRAMES.
    CVState state; cv_init(state);
    prime_bg(state);

    uint8_t f[CV_PIXELS]; draw_walker(f, 0, 95, 48, 5);
    cv_process(state, f, 50);
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_stationary_large_blob_does_not_fire() {
    // Static large blob in frame for many frames, then removed. Centroid
    // never moves -> MIN_TRAJ gate blocks fire.
    CVState state; cv_init(state);
    prime_bg(state);

    for (int i = 0; i < 10; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, 0, 95, 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

// Wait out the refractory period with bg-only frames so the next walker
// event is accepted.
static void wait_refractory(CVState& state) {
    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    for (uint32_t i = 0; i < CV_EVENT_REFRACTORY_FRAMES + 2; i++) {
        cv_process(state, bg, 50);
    }
}

void test_two_sequential_walkers_count_twice() {
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    wait_refractory(state);

    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(2, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_full_reversal_counts_entry_then_exit() {
    CVState state; cv_init(state);
    prime_bg(state);

    int up_rows[][2]   = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    int down_rows[][2] = {{0,35},{0,65},{0,95},{35,95},{70,95},{85,95}};

    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, up_rows[i][0], up_rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    wait_refractory(state);

    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, down_rows[i][0], down_rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(1, state.entries);
    TEST_ASSERT_EQUAL_INT(1, state.exits);
}

void test_refractory_suppresses_back_to_back_fire() {
    // After a fire, a second event attempted within CV_EVENT_REFRACTORY_FRAMES
    // is suppressed. Simulates walker lingering / ghost re-triggering.
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    TEST_ASSERT_EQUAL_INT(1, state.entries);

    // Immediate second walker within refractory window — should NOT count.
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    TEST_ASSERT_EQUAL_INT(1, state.entries);
}

void test_event_counts_after_refractory_expires() {
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    TEST_ASSERT_EQUAL_INT(1, state.entries);

    // Wait out the refractory period.
    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    for (uint32_t i = 0; i < CV_EVENT_REFRACTORY_FRAMES + 2; i++) {
        cv_process(state, bg, 50);
    }

    // Second walker — should now count.
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
    }
    quiesce(state);
    TEST_ASSERT_EQUAL_INT(2, state.entries);
}

void test_noise_below_enter_thresh_does_not_start_event() {
    // Tiny 5x5 blob (25 px) never crosses ENTER=300, event never starts.
    CVState state; cv_init(state);
    prime_bg(state);

    auto small = [](uint8_t* f, int cy) {
        fill_frame(f, 100);
        for (int y = cy-2; y <= cy+2; y++)
            for (int x = 46; x <= 50; x++)
                if (y>=0 && y<CV_H && x>=0 && x<CV_W) f[y*CV_W+x] = 200;
    };
    for (int cy = 10; cy <= 90; cy += 8) {
        uint8_t f[CV_PIXELS]; small(f, cy);
        cv_process(state, f, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_walker_with_brief_flood_still_counts_entry() {
    // Two whole-frame flood frames mid-walk are held (below CV_FLOOD_FRAMES):
    // they must not reset the active event or bake the subject into bg.
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50);
        if (i == 1) {
            for (int k = 0; k < 2; k++) {
                uint8_t fl[CV_PIXELS]; fill_frame(fl, 200);
                cv_process(state, fl, 50);
            }
        }
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(1, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_brief_flood_without_walker_does_not_count() {
    // A short whole-frame flash (below CV_FLOOD_FRAMES) must not count.
    CVState state; cv_init(state);
    prime_bg(state);

    for (int k = 0; k < 3; k++) {
        uint8_t fl[CV_PIXELS]; fill_frame(fl, 200);
        cv_process(state, fl, 50);
    }
    quiesce(state);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_sustained_flood_adapts_background() {
    // CV_FLOOD_FRAMES consecutive flood frames snap bg to the new scene.
    CVState state; cv_init(state);
    prime_bg(state);

    for (int k = 0; k < CV_FLOOD_FRAMES + 1; k++) {
        uint8_t fl[CV_PIXELS]; fill_frame(fl, 200);
        cv_process(state, fl, 50);
    }
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);

    uint8_t bright[CV_PIXELS]; fill_frame(bright, 200);
    CVResult r = cv_process(state, bright, 50);
    TEST_ASSERT_EQUAL_INT(0, r.fg_count);

    // A walker over the adapted bright bg still counts once. Use a value that
    // differs from the new bg by more than CV_DIFF_THRESH.
    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; fill_frame(f, 200);
        for (int y = rows[i][0]; y <= rows[i][1]; y++) {
            for (int x = 48 - 5; x <= 48 + 5; x++) {
                if (y >= 0 && y < CV_H && x >= 0 && x < CV_W) f[y * CV_W + x] = 100;
            }
        }
        cv_process(state, f, 50);
    }
    for (int i = 0; i < CV_EVENT_QUIET_FRAMES + 1; i++) cv_process(state, bright, 50);

    TEST_ASSERT_EQUAL_INT(1, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_invert_direction_makes_up_walker_exit() {
    CVState state; cv_init(state);
    prime_bg(state);

    int rows[][2] = {{60,95},{30,95},{0,95},{0,60},{0,25},{0,10}};
    for (int i = 0; i < 6; i++) {
        uint8_t f[CV_PIXELS]; draw_walker(f, rows[i][0], rows[i][1], 48, 5);
        cv_process(state, f, 50, true);
    }
    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    for (int i = 0; i < CV_EVENT_QUIET_FRAMES + 1; i++) cv_process(state, bg, 50, true);

    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(1, state.exits);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_no_change_no_event);
    RUN_TEST(test_cv_init_clears_state);
    RUN_TEST(test_cv_reset_counts);
    RUN_TEST(test_walker_up_through_frame_is_entry);
    RUN_TEST(test_walker_down_through_frame_is_exit);
    RUN_TEST(test_approach_retreat_without_full_extent_does_not_fire);
    RUN_TEST(test_brief_burst_below_min_duration_does_not_fire);
    RUN_TEST(test_stationary_large_blob_does_not_fire);
    RUN_TEST(test_two_sequential_walkers_count_twice);
    RUN_TEST(test_full_reversal_counts_entry_then_exit);
    RUN_TEST(test_refractory_suppresses_back_to_back_fire);
    RUN_TEST(test_event_counts_after_refractory_expires);
    RUN_TEST(test_noise_below_enter_thresh_does_not_start_event);
    RUN_TEST(test_walker_with_brief_flood_still_counts_entry);
    RUN_TEST(test_brief_flood_without_walker_does_not_count);
    RUN_TEST(test_sustained_flood_adapts_background);
    RUN_TEST(test_invert_direction_makes_up_walker_exit);
    return UNITY_END();
}
