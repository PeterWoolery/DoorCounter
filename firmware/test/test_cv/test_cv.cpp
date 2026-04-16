// firmware/test/test_cv/test_cv.cpp
#include <unity.h>
#include <string.h>
#include "cv.h"

static void fill_frame(uint8_t* f, uint8_t val) {
    memset(f, val, CV_PIXELS);
}

void setUp(void) {}
void tearDown(void) {}

void test_frame_diff_no_change_gives_no_fg() {
    CVState state;
    cv_init(state);

    uint8_t frame[CV_PIXELS];
    fill_frame(frame, 128);

    CVResult r1 = cv_process(state, frame, 50);
    TEST_ASSERT_EQUAL_INT(0, r1.entries_delta);

    CVResult r2 = cv_process(state, frame, 50);
    TEST_ASSERT_EQUAL_INT(0, r2.entries_delta);
    TEST_ASSERT_EQUAL_INT(0, r2.exits_delta);
}

void test_frame_diff_large_change_detected_no_crash() {
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS], fg_frame[CV_PIXELS];
    fill_frame(bg, 100);
    fill_frame(fg_frame, 200);

    cv_process(state, bg, 50);
    CVResult r = cv_process(state, fg_frame, 50);

    // Tracking not yet implemented — just verify no crash and result is zero
    TEST_ASSERT_EQUAL_INT(0, r.entries_delta);
    TEST_ASSERT_EQUAL_INT(0, r.exits_delta);
}

void test_cv_init_clears_state() {
    CVState state;
    state.entries = 99; state.exits = 88;
    cv_init(state);
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
    TEST_ASSERT_FALSE(state.bg_valid);
}

void test_cv_reset_counts() {
    CVState state;
    cv_init(state);
    state.entries = 5;
    state.exits   = 3;
    cv_reset_counts(state);
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_tracking_spawns_track_for_new_blob() {
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS];
    fill_frame(bg, 100);
    cv_process(state, bg, 50); // init background

    // Frame with a bright 30x30 blob in top-left quadrant
    uint8_t blob_frame[CV_PIXELS];
    fill_frame(blob_frame, 100);
    for (int y = 5; y < 35; y++)
        for (int x = 5; x < 35; x++)
            blob_frame[y * CV_W + x] = 200;

    cv_process(state, blob_frame, 50);

    TEST_ASSERT_EQUAL_INT(1, (int)state.tracks.size());
    TEST_ASSERT_FLOAT_WITHIN(5.0f, 20.0f, state.tracks[0].x);
    TEST_ASSERT_FLOAT_WITHIN(5.0f, 20.0f, state.tracks[0].y);
}

static void make_blob_frame(uint8_t* f, int cx, int cy) {
    fill_frame(f, 100);
    for (int y = cy - 12; y <= cy + 12; y++)
        for (int x = cx - 12; x <= cx + 12; x++)
            if (y >= 0 && y < CV_H && x >= 0 && x < CV_W)
                f[y * CV_W + x] = 200;
}

void test_blob_crossing_line_top_to_bottom_is_entry() {
    CVState state;
    cv_init(state);

    // Line at 50% = y=48; step ≤14px per frame to stay within CV_MAX_MOVE
    uint8_t bg[CV_PIXELS];
    fill_frame(bg, 100);
    cv_process(state, bg, 50); // init background

    // Walk blob from y=20 toward line; crossing occurs at y=48 (above→below)
    // Stop at crossing frame and assert its result
    int setup[] = {20, 34};
    for (int i = 0; i < 2; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, setup[i]);
        cv_process(state, f, 50);
    }
    uint8_t fcross[CV_PIXELS]; make_blob_frame(fcross, 48, 48);
    CVResult r = cv_process(state, fcross, 50);

    TEST_ASSERT_EQUAL_INT(1, r.entries_delta);
    TEST_ASSERT_EQUAL_INT(0, r.exits_delta);
    TEST_ASSERT_EQUAL_INT(1, state.entries);
}

void test_blob_crossing_line_bottom_to_top_is_exit() {
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    cv_process(state, bg, 50);

    // Walk blob from y=76 toward line; crossing occurs at y=34 (below→above)
    // Stop at crossing frame and assert its result
    int setup[] = {76, 62, 48};
    for (int i = 0; i < 3; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, setup[i]);
        cv_process(state, f, 50);
    }
    uint8_t fcross[CV_PIXELS]; make_blob_frame(fcross, 48, 34);
    CVResult r = cv_process(state, fcross, 50);

    TEST_ASSERT_EQUAL_INT(0, r.entries_delta);
    TEST_ASSERT_EQUAL_INT(1, r.exits_delta);
}

void test_cv_init_populates_tuning_defaults() {
    CVState state;
    // Pre-pollute to make sure cv_init overwrites
    state.tuning.diff_thresh = 0;
    state.tuning.min_blob_px = 0;
    state.tuning.max_move    = 0.0f;
    state.tuning.max_missed  = 0;
    state.tuning.line_offset = 0;
    state.tuning.cfg_version = 0xDEADBEEF;

    cv_init(state);

    TEST_ASSERT_EQUAL_UINT8(CV_DIFF_THRESH, state.tuning.diff_thresh);
    TEST_ASSERT_EQUAL_INT(CV_MIN_BLOB_PX,   state.tuning.min_blob_px);
    TEST_ASSERT_EQUAL_FLOAT(CV_MAX_MOVE,    state.tuning.max_move);
    TEST_ASSERT_EQUAL_INT(CV_MAX_MISSED,    state.tuning.max_missed);
    TEST_ASSERT_EQUAL_UINT8(50,             state.tuning.line_offset);
    TEST_ASSERT_EQUAL_UINT32(0,             state.tuning.cfg_version);
}

void test_no_crossing_same_side_no_count() {
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    cv_process(state, bg, 50);

    uint8_t f1[CV_PIXELS]; make_blob_frame(f1, 48, 20); // above line
    cv_process(state, f1, 50);

    uint8_t f2[CV_PIXELS]; make_blob_frame(f2, 48, 30); // still above line, moved closer
    CVResult r = cv_process(state, f2, 50);

    TEST_ASSERT_EQUAL_INT(0, r.entries_delta);
    TEST_ASSERT_EQUAL_INT(0, r.exits_delta);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_frame_diff_no_change_gives_no_fg);
    RUN_TEST(test_frame_diff_large_change_detected_no_crash);
    RUN_TEST(test_cv_init_clears_state);
    RUN_TEST(test_cv_reset_counts);
    RUN_TEST(test_tracking_spawns_track_for_new_blob);
    RUN_TEST(test_blob_crossing_line_top_to_bottom_is_entry);
    RUN_TEST(test_blob_crossing_line_bottom_to_top_is_exit);
    RUN_TEST(test_no_crossing_same_side_no_count);
    RUN_TEST(test_cv_init_populates_tuning_defaults);
    return UNITY_END();
}
