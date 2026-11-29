// tools/replay_cv.cpp
//
// Replay a recorded 96x96 grayscale clip through the REAL firmware detector
// (firmware/lib/cv/cv.cpp) and score the result against a manual tally.
//
// Because this links cv.cpp directly, its behaviour cannot drift from the
// firmware the way the Python port in tools/replay_frames.py can.
//
// Build (from the repo root):
//   g++ -std=c++17 -O2 -Ifirmware/lib/cv tools/replay_cv.cpp firmware/lib/cv/cv.cpp -o .agent/replay_cv
//
// Usage:
//   .agent/replay_cv walk.bin --entries 3 --exits 2
//   .agent/replay_cv walk.bin --entries 3 --frames
//
// Clip format (written by tools/capture_frames.py), little-endian records:
//   u32 magic 'FRM1', u32 frame_ix, u32 millis, 9216 bytes of 96x96 gray.
//
// Exit codes: 0 all given tallies match, 1 a tally differs, 2 usage/file error.
// Fire lines use the 0-based record position within the file.

#include "cv.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

const uint32_t kMagic      = 0x314D5246u;  // 'FRM1'
const size_t   kHeaderLen  = 12;
const size_t   kRecordLen  = kHeaderLen + (size_t)CV_PIXELS;  // 9228
const uint8_t  kLinePct    = 50;

struct Frame {
    uint32_t ix;
    uint32_t millis;
};

void usage(const char* argv0) {
    std::fprintf(stderr,
        "usage: %s <clip.bin> [--entries N] [--exits N] [--frames]\n"
        "  Scores the real firmware detector (firmware/lib/cv/cv.cpp) on a\n"
        "  recorded clip. --entries/--exits give the manual tally to score\n"
        "  against; --frames prints one [F] line per frame.\n",
        argv0);
}

uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool parse_int(const char* s, int& out) {
    if (s == nullptr || *s == '\0') return false;
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (end == s || *end != '\0') return false;
    if (v < 0 || v > 1000000L) return false;
    out = (int)v;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    int          expect_entries = -1;
    int          expect_exits   = -1;
    bool         show_frames    = false;

    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (std::strcmp(a, "--frames") == 0) {
            show_frames = true;
        } else if (std::strcmp(a, "--entries") == 0) {
            if (i + 1 >= argc || !parse_int(argv[++i], expect_entries)) {
                std::fprintf(stderr, "error: --entries needs a non-negative integer\n");
                return 2;
            }
        } else if (std::strcmp(a, "--exits") == 0) {
            if (i + 1 >= argc || !parse_int(argv[++i], expect_exits)) {
                std::fprintf(stderr, "error: --exits needs a non-negative integer\n");
                return 2;
            }
        } else if (a[0] == '-' && a[1] != '\0') {
            std::fprintf(stderr, "error: unknown option '%s'\n", a);
            usage(argv[0]);
            return 2;
        } else if (path == nullptr) {
            path = a;
        } else {
            std::fprintf(stderr, "error: more than one clip path given\n");
            usage(argv[0]);
            return 2;
        }
    }
    if (path == nullptr) {
        usage(argv[0]);
        return 2;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "error: cannot open '%s'\n", path);
        return 2;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    if (!in.eof() && in.fail()) {
        std::fprintf(stderr, "error: read failed for '%s'\n", path);
        return 2;
    }

    const size_t n_frames = data.size() / kRecordLen;  // trailing partial ignored
    if (n_frames == 0) {
        std::fprintf(stderr,
            "error: '%s' holds %zu bytes, less than one %zu-byte record\n",
            path, data.size(), kRecordLen);
        return 2;
    }

    std::vector<Frame> frames;
    frames.reserve(n_frames);
    // Validate the record layout before running anything, so a bad file is a
    // clear error rather than a silent mis-score.
    for (size_t i = 0; i < n_frames; i++) {
        const size_t off = i * kRecordLen;
        const uint32_t magic = rd_u32(&data[off]);
        if (magic != kMagic) {
            std::fprintf(stderr,
                "error: bad magic 0x%08x at record offset %zu (frame %zu of '%s'); "
                "expected 0x%08x 'FRM1'\n",
                magic, off, i, path, kMagic);
            return 2;
        }
        frames.push_back(Frame{rd_u32(&data[off + 4]), rd_u32(&data[off + 8])});
    }

    // CVState holds a 9216-byte background plus vectors; keep it off the stack.
    static CVState state;
    cv_init(state);

    const uint32_t t0 = frames.front().millis;
    int gaps = 0;
    for (size_t i = 1; i < frames.size(); i++) {
        if (frames[i].ix != frames[i - 1].ix + 1) gaps++;
    }

    for (size_t i = 0; i < n_frames; i++) {
        const uint8_t* pixels = &data[i * kRecordLen + kHeaderLen];
        const CVResult r = cv_process(state, pixels, kLinePct);
        const double t = (double)((int64_t)frames[i].millis - (int64_t)t0) / 1000.0;

        if (show_frames) {
            std::printf("[F] n=%d y=%d..%d c=%.1f\n",
                        r.fg_count, r.fg_min_y, r.fg_max_y, (double)r.fg_centroid_y);
        }
        if (r.entries_delta != 0 || r.exits_delta != 0) {
            const char* kind = (r.entries_delta != 0) ? "ENTRY" : "EXIT";
            std::printf("fire frame=%zu t=%.2fs %s first=%.1f min=%.1f "
                        "max=%.1f last=%.1f dur=%d\n",
                        i, t, kind,
                        (double)r.fire_first_c, (double)r.fire_min_c,
                        (double)r.fire_max_c, (double)r.fire_last_c,
                        r.fire_duration);
        }
    }

    const long duration_ms =
        (long)((int64_t)frames.back().millis - (int64_t)t0);
    const double duration_s = (double)duration_ms / 1000.0;
    double fps = 0.0;
    if (n_frames > 1 && duration_ms > 0) {
        fps = (double)(n_frames - 1) * 1000.0 / (double)duration_ms;
    }

    std::printf("\nframes=%zu duration=%.2fs fps=%.2f frame_ix_gaps=%d "
                "entries=%d exits=%d\n",
                n_frames, duration_s, fps, gaps, state.entries, state.exits);

    bool all_match = true;
    const struct { const char* name; int expected; int counted; } tallies[] = {
        {"ENTRY", expect_entries, state.entries},
        {"EXIT",  expect_exits,   state.exits},
    };
    for (const auto& t : tallies) {
        if (t.expected < 0) continue;
        const int diff = t.counted - t.expected;
        std::printf("score %s expected=%d counted=%d diff=%+d",
                    t.name, t.expected, t.counted, diff);
        if (t.expected == 0) {
            std::printf(" false_counts=%d\n", t.counted);
        } else {
            const double err = (double)diff < 0 ? (double)-diff : (double)diff;
            std::printf(" error=%.1f%%\n", err / (double)t.expected * 100.0);
        }
        if (diff != 0) all_match = false;
    }

    return all_match ? 0 : 1;
}
