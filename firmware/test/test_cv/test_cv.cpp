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

    // Line at 50% = y=48, traversal margin = 14px. Spawn must be y<34, final y>62.
    // Step ≤14px per frame to stay within CV_MAX_MOVE.
    uint8_t bg[CV_PIXELS];
    fill_frame(bg, 100);
    cv_process(state, bg, 50); // init background

    int setup[] = {20, 34, 48, 62}; // spawn firm above, walk across, not yet firm below
    for (int i = 0; i < 4; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, setup[i]);
        cv_process(state, f, 50);
    }
    // Still no count — y=62 is not firm below (needs >62)
    TEST_ASSERT_EQUAL_INT(0, state.entries);

    // One more step: y=70 is firm below → entry fires now
    uint8_t fcross[CV_PIXELS]; make_blob_frame(fcross, 48, 70);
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

    // Spawn firm below (y=76 > 62), walk toward and across line (y=48), continue
    // until firm above (y<34). Each step ≤14px.
    int setup[] = {76, 62, 48, 34};
    for (int i = 0; i < 4; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, setup[i]);
        cv_process(state, f, 50);
    }
    // y=34 not firm above (needs <34) — no count yet
    TEST_ASSERT_EQUAL_INT(0, state.exits);

    uint8_t fcross[CV_PIXELS]; make_blob_frame(fcross, 48, 22); // firm above
    CVResult r = cv_process(state, fcross, 50);

    TEST_ASSERT_EQUAL_INT(0, r.entries_delta);
    TEST_ASSERT_EQUAL_INT(1, r.exits_delta);
}

void test_track_spawned_near_line_does_not_count_on_wobble() {
    // Simulates a blob that appears right on the line (e.g. shadow or noise)
    // and wobbles across it. With directional margin, no count should fire —
    // this is the false-positive pattern the feature guards against.
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    cv_process(state, bg, 50);

    // Spawn within margin of line (y=44, margin=14 so 44 ∈ [34,62])
    // then wobble above to y=38, below to y=58. Both within margin.
    int setup[] = {44, 38, 58, 42, 56};
    for (int i = 0; i < 5; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, setup[i]);
        cv_process(state, f, 50);
    }
    TEST_ASSERT_EQUAL_INT(0, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_track_counts_at_most_once_even_if_it_wobbles_back() {
    // A track that traverses fully should count once. If it then reverses and
    // crosses back, the track should NOT fire again — it's already counted.
    // (A separate new track on the return trip would count as exit, but while
    // the same track persists, it's one trip.)
    CVState state;
    cv_init(state);

    uint8_t bg[CV_PIXELS]; fill_frame(bg, 100);
    cv_process(state, bg, 50);

    // Full traversal top→bottom
    int walk_down[] = {20, 34, 48, 62, 70};
    for (int i = 0; i < 5; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, walk_down[i]);
        cv_process(state, f, 50);
    }
    TEST_ASSERT_EQUAL_INT(1, state.entries);

    // Same track reverses back to top. counted=true prevents a second event.
    int walk_up[] = {62, 48, 34, 22};
    for (int i = 0; i < 4; i++) {
        uint8_t f[CV_PIXELS]; make_blob_frame(f, 48, walk_up[i]);
        cv_process(state, f, 50);
    }
    TEST_ASSERT_EQUAL_INT(1, state.entries);
    TEST_ASSERT_EQUAL_INT(0, state.exits);
}

void test_cooldown_suppresses_rapid_re_entry() {
    // Cooldown is a safety net on top of directional counting. Construct two
    // DIFFERENT tracks (each counts once on its own) whose crossings happen
    // within the cooldown window — the second should still be suppressed.
    CVState state;
    cv_init(state);
    state.bg_valid          = true;
    memset(state.background, 100, CV_PIXELS);
    state.frame_index       = 100;
    state.entries           = 1;
    state.last_entry_frame  = 100;

    // Track at y=50 (just below line), spawn_y=20 (firm above) — a valid trajectory.
    CVTrack t;
    t.id = 1; t.x = 48; t.y = 50; t.spawn_y = 20;
    t.above_line = false; t.counted = false; t.missed = 0;
    state.tracks.push_back(t);

    // Frame 101: blob at y=64 (delta=14, matches; firm below line+margin=62).
    // Would count but cooldown (101-100=1 < 5) suppresses.
    uint8_t f1[CV_PIXELS]; make_blob_frame(f1, 48, 64);
    CVResult r1 = cv_process(state, f1, 50);
    TEST_ASSERT_EQUAL_INT(0, r1.entries_delta);
    TEST_ASSERT_EQUAL_INT(1, state.entries);

    // Advance past cooldown; reset a fresh track (previous one had counted=true
    // set only if it actually counted — cooldown path leaves counted=false so
    // we reuse the same track).
    state.frame_index      = 200;
    state.tracks[0].y      = 50;
    state.tracks[0].spawn_y = 20;
    state.tracks[0].counted = false;
    state.tracks[0].above_line = false;
    uint8_t f2[CV_PIXELS]; make_blob_frame(f2, 48, 64);
    CVResult r2 = cv_process(state, f2, 50);
    TEST_ASSERT_EQUAL_INT(1, r2.entries_delta);
    TEST_ASSERT_EQUAL_INT(2, state.entries);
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
    RUN_TEST(test_track_spawned_near_line_does_not_count_on_wobble);
    RUN_TEST(test_track_counts_at_most_once_even_if_it_wobbles_back);
    RUN_TEST(test_no_crossing_same_side_no_count);
    RUN_TEST(test_cooldown_suppresses_rapid_re_entry);
    return UNITY_END();
}
