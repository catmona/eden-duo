// SPDX-FileCopyrightText: Copyright 2026 Eden DSMod fork
// SPDX-License-Identifier: GPL-3.0-or-later
// A fade page transition composes and publishes only the 64 x 64 tiles where its two pages differ
// (PageFadeDiff, mod_ui.h; DrivePageTransition, mod_pages.cpp): every frame equals the
// whole-canvas compose pixel for pixel, shared chrome is never uploaded, a re-rendered target
// rebuilds the mask, and slide / map / GPU-composite / size changes keep the whole-canvas path.
#include <algorithm>
#include <array>
#include <cstdio>
#include <span>
#include <string>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "core/mods/mod_runtime.h"
#include "core/mods/mod_ui.h"

using namespace Core::Mods;
using VideoCore::DSMod::AuxRouting;
using VideoCore::DSMod::TileMask;

namespace {
constexpr u32 W = 960, H = 540; // 15 x 9 tiles, the last row ragged (540 = 8 * 64 + 28)
constexpr u32 Cols = (W + 63) / 64, Rows = (H + 63) / 64;
constexpr std::array<float, 7> Eased{0.0f, 0.1f, 0.33f, 0.5f, 0.77f, 0.999f, 1.0f};

Widget Box(std::array<s32, 4> rect, u32 bg) {
    Widget w;
    w.type = WidgetType::Rect;
    w.rect = rect;
    w.bg = bg;
    w.color = 0;
    w.frame = 0; // fill
    return w;
}

Widget Text(std::array<s32, 4> rect, std::string text, u32 color) {
    Widget w;
    w.type = WidgetType::Label;
    w.rect = rect;
    w.text = std::move(text);
    w.text_scale = 2;
    w.color = color;
    return w;
}

/// A two-page manifest the way the companions are built: the same header bar, title and
/// background on both pages, different bodies.
Manifest TwoPages() {
    Manifest m;
    m.background = 0xFF0E151Eu;
    for (int i = 0; i < 2; ++i) {
        Page page;
        page.id = i == 0 ? "today" : "turnips";
        page.widgets.push_back(Box({0, 0, static_cast<s32>(W), 72}, 0xFF2A4D3Cu)); // header bar
        page.widgets.push_back(Text({24, 20, 0, 0}, "ISLAND", 0xFFFFFFFFu));        // header title
        page.widgets.push_back(Box({0, 500, static_cast<s32>(W), 40}, 0xFF1C2A33u)); // footer bar
        m.pages.push_back(std::move(page));
    }
    // Bodies: a card and a line of text on one, two cards somewhere else on the other.
    m.pages[0].widgets.push_back(Box({40, 120, 300, 180}, 0xFFE8D9A8u));
    m.pages[0].widgets.push_back(Text({60, 140, 0, 0}, "MONDAY 92", 0xFF202020u));
    m.pages[1].widgets.push_back(Box({420, 140, 260, 220}, 0xFFB8E0F0u));
    m.pages[1].widgets.push_back(Box({720, 300, 160, 120}, 0xFFF0B8C8u));
    return m;
}

std::vector<u32> Draw(const Manifest& m, const Page& page) {
    Canvas canvas;
    canvas.Resize(W, H);
    REQUIRE(RenderPage(canvas, m, page, StateSnapshot{}));
    return {canvas.Pixels().begin(), canvas.Pixels().end()};
}

std::vector<u32> Whole(std::span<const u32> from, std::span<const u32> to, float eased) {
    std::vector<u32> out(static_cast<size_t>(W) * H, 0xDEADBEEFu);
    ComposePageFade(out, from, to, W, H, eased);
    return out;
}

size_t Marked(const TileMask& m) {
    return m.all ? static_cast<size_t>(m.cols) * m.rows
                 : static_cast<size_t>(std::count(m.bits.begin(), m.bits.end(), u8{1}));
}

/// One take of the published frame: its pixels and how many tiles it uploads (0 = no publish).
struct Take {
    bool published{false};
    bool all{false};
    size_t tiles{0};
    std::vector<u8> bits;
    std::vector<u32> px;
};
Take TakeUi(AuxRouting& aux, u64& serial) {
    Take take;
    take.published = aux.WithUiTiles(serial, [&](std::span<const u32> px, u32, u32,
                                                 const TileMask& m, std::array<s32, 4>) {
        take.all = m.all;
        take.tiles = Marked(m);
        take.bits = m.bits;
        take.px.assign(px.begin(), px.end());
    });
    return take;
}

/// The image the aux holds right now, without consuming it (a peek serial of 0 always copies).
std::vector<u32> Held(AuxRouting& aux) {
    std::vector<u32> px;
    u32 w = 0, h = 0;
    u64 peek = 0;
    REQUIRE(aux.TakeUi(px, w, h, peek));
    return px;
}

/// The screen before the transition: the page being left, published the normal way.
void ShowFrom(AuxRouting& aux, u64& consumer, std::span<const u32> from) {
    aux.PublishUi(W, H, from);
    REQUIRE(TakeUi(aux, consumer).published);
}
} // namespace

TEST_CASE("DSMod page diff: fade frames in rects equal the whole-canvas compose",
          "[dsmod][page-diff]") {
    const Manifest m = TwoPages();
    const auto from = Draw(m, m.pages[0]);
    const auto to = Draw(m, m.pages[1]);
    AuxRouting aux;
    u64 consumer = 0;
    ShowFrom(aux, consumer, from);

    PageFadeDiff diff;
    REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H));
    REQUIRE(diff.base_owed);
    REQUIRE(!diff.rects.empty());
    REQUIRE(diff.rects.size() <= 4);
    for (const float eased : Eased) {
        std::vector<u32> dumped;
        const bool rects = PublishPageFadeFrame(aux, diff, from, to, W, H, eased,
                                                [&](std::span<const u32> out) {
                                                    dumped.assign(out.begin(), out.end());
                                                });
        REQUIRE(rects);
        const auto want = Whole(from, to, eased);
        REQUIRE(dumped == want); // DumpAnimFrame still sees the whole frame
        const Take take = TakeUi(aux, consumer);
        if (take.published) {
            REQUIRE(take.px == want);
        }
        // The held copy is the whole frame whether or not this frame uploaded anything.
        REQUIRE(Held(aux) == want);
    }
    REQUIRE(diff.whole_frames == 0);
}

TEST_CASE("DSMod page diff: a pixel that is not opaque keeps its tile in the mask",
          "[dsmod][page-diff]") {
    // The whole-canvas blend writes alpha 0xFF even where both pages agree, so a translucent
    // pixel shared by both pages must still be composed for the frames to stay identical.
    std::vector<u32> from(static_cast<size_t>(W) * H, 0xFF101010u);
    std::vector<u32> to = from;
    to[300 * W + 500] = 0xFF00FF00u;  // tile (7, 4) differs
    from[10 * W + 10] = 0x80123456u;  // tile (0, 0): equal in both, not opaque
    to[10 * W + 10] = 0x80123456u;
    PageFadeDiff diff;
    REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H));
    REQUIRE(diff.tiles.size() == static_cast<size_t>(Cols) * Rows);
    REQUIRE(diff.tiles[0] == 1);
    REQUIRE(diff.tiles[4 * Cols + 7] == 1);
    REQUIRE(std::count(diff.tiles.begin(), diff.tiles.end(), u8{1}) == 2);

    AuxRouting aux;
    u64 consumer = 0;
    ShowFrom(aux, consumer, from);
    for (const float eased : Eased) {
        PublishPageFadeFrame(aux, diff, from, to, W, H, eased, {});
        REQUIRE(Held(aux) == Whole(from, to, eased));
    }
}

TEST_CASE("DSMod page diff: the shared header, footer and background are never published",
          "[dsmod][page-diff]") {
    const Manifest m = TwoPages();
    const auto from = Draw(m, m.pages[0]);
    const auto to = Draw(m, m.pages[1]);
    AuxRouting aux;
    u64 consumer = 0;
    ShowFrom(aux, consumer, from);

    PageFadeDiff diff;
    REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H));
    // Header (tile row 0: y 0..63, the bar is 72 px so row 1 holds its last rows too, equal in
    // both pages) and footer (row 8) are outside the mask.
    for (u32 c = 0; c < Cols; ++c) {
        REQUIRE(diff.tiles[c] == 0);
        REQUIRE(diff.tiles[(Rows - 1) * Cols + c] == 0);
    }
    const size_t mask_tiles = static_cast<size_t>(std::count(diff.tiles.begin(), diff.tiles.end(),
                                                             u8{1}));
    const size_t canvas_tiles = static_cast<size_t>(Cols) * Rows;

    // Before: every fade frame replaced the whole image.
    {
        AuxRouting old_aux;
        u64 old_consumer = 0;
        ShowFrom(old_aux, old_consumer, from);
        PageFadeDiff off; // diff.on == false: the PublishUiWith path, unchanged
        PublishPageFadeFrame(old_aux, off, from, to, W, H, 0.5f, {});
        const Take take = TakeUi(old_aux, old_consumer);
        REQUIRE(take.published);
        REQUIRE(take.all);
        REQUIRE(off.whole_frames == 1);
    }

    // After: frame by frame, only mask tiles are uploaded and the header row never is.
    size_t uploaded = 0;
    u32 frames = 0;
    constexpr u32 Frames = 12;
    for (u32 f = 0; f <= Frames; ++f) {
        const float eased = static_cast<float>(f) / Frames;
        REQUIRE(PublishPageFadeFrame(aux, diff, from, to, W, H, eased, {}));
        const Take take = TakeUi(aux, consumer);
        ++frames;
        if (!take.published) {
            continue;
        }
        REQUIRE_FALSE(take.all);
        REQUIRE(take.tiles <= mask_tiles);
        for (u32 c = 0; c < Cols; ++c) {
            REQUIRE(take.bits[c] == 0);
            REQUIRE(take.bits[(Rows - 1) * Cols + c] == 0);
        }
        uploaded += take.tiles;
    }
    const double before = 100.0;
    const double after = 100.0 * static_cast<double>(uploaded) /
                         static_cast<double>(frames * canvas_tiles);
    std::printf("[page-diff] two-page fade %ux%u, %u frames: mask %zu of %zu tiles in %zu rect(s); "
                "published area per frame before %.0f%%, after %.1f%%\n",
                W, H, frames, mask_tiles, canvas_tiles, diff.rects.size(), before, after);
    REQUIRE(after < 50.0);

    // Two identical pages: nothing to compose, nothing published, the serial does not move.
    PageFadeDiff same;
    REQUIRE(StartPageFadeDiff(same, PageTransition::Fade, false, false, to, to, W, H));
    REQUIRE(same.rects.empty());
    PublishPageFadeFrame(aux, same, to, to, W, H, 0.5f, {}); // base `to` == the held last frame
    REQUIRE_FALSE(TakeUi(aux, consumer).published);
}

TEST_CASE("DSMod page diff: a late re-render of the target rebuilds the mask",
          "[dsmod][page-diff]") {
    const Manifest m = TwoPages();
    const auto from = Draw(m, m.pages[0]);
    // First draw of the target: its picture has not landed yet.
    const auto to_early = Draw(m, m.pages[1]);
    // Re-rendered mid-transition: the picture landed in the header's right end (tile row 0),
    // and the second card turned out to be the page background after all.
    Manifest late = m;
    late.pages[1].widgets.pop_back();
    late.pages[1].widgets.push_back(Box({832, 8, 96, 48}, 0xFFFFC040u));
    const auto to_late = Draw(late, late.pages[1]);

    AuxRouting aux;
    u64 consumer = 0;
    ShowFrom(aux, consumer, from);
    PageFadeDiff diff;
    REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to_early, W, H));
    const auto early_tiles = diff.tiles;
    REQUIRE(early_tiles[13] == 0); // tile (13, 0): the picture is not there yet
    REQUIRE(early_tiles[5 * Cols + 12] == 1); // tile (12, 5): the second card
    REQUIRE(PublishPageFadeFrame(aux, diff, from, to_early, W, H, 0.4f, {}));
    REQUIRE(TakeUi(aux, consumer).published);

    // DrivePageTransition's re-render path: the same call, the base owed again.
    REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to_late, W, H));
    REQUIRE(diff.base_owed);
    REQUIRE(diff.tiles[13] == 1);           // the landed picture joined the mask
    REQUIRE(diff.tiles[5 * Cols + 12] == 0); // the card left it
    for (const float eased : {0.6f, 0.9f, 1.0f}) {
        REQUIRE(PublishPageFadeFrame(aux, diff, from, to_late, W, H, eased, {}));
        // Tile (12, 5) held a 40% blend toward the old card: the base brought it back.
        REQUIRE(Held(aux) == Whole(from, to_late, eased));
    }
    const Take last = TakeUi(aux, consumer);
    REQUIRE(last.published);
    REQUIRE(last.px == to_late); // the transition ends on the target exactly
}

TEST_CASE("DSMod page diff: slide, grow, map, GPU composite and a full-canvas change fall back",
          "[dsmod][page-diff]") {
    const Manifest m = TwoPages();
    const auto from = Draw(m, m.pages[0]);
    const auto to = Draw(m, m.pages[1]);
    PageFadeDiff diff;
    for (const auto kind : {PageTransition::SlideUp, PageTransition::SlideDown,
                            PageTransition::Grow, PageTransition::Shrink, PageTransition::None}) {
        REQUIRE_FALSE(StartPageFadeDiff(diff, kind, false, false, from, to, W, H));
        REQUIRE_FALSE(diff.on);
        REQUIRE_FALSE(diff.base_owed);
    }
    REQUIRE_FALSE(StartPageFadeDiff(diff, PageTransition::Fade, true, false, from, to, W, H));
    REQUIRE_FALSE(StartPageFadeDiff(diff, PageTransition::Fade, false, true, from, to, W, H));
    // Pages differing nearly everywhere: compose the whole canvas.
    std::vector<u32> other(static_cast<size_t>(W) * H, 0xFF445566u);
    REQUIRE_FALSE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, other, W, H));
    REQUIRE(diff.rects.empty());
    // A size mismatch never builds.
    REQUIRE_FALSE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H - 1));

    // Off: PublishPageFadeFrame is the old whole-canvas PublishUiWith frame.
    AuxRouting aux;
    u64 consumer = 0;
    ShowFrom(aux, consumer, from);
    REQUIRE_FALSE(PublishPageFadeFrame(aux, diff, from, other, W, H, 0.5f, {}));
    Take take = TakeUi(aux, consumer);
    REQUIRE(take.all);
    REQUIRE(take.px == Whole(from, other, 0.5f));
}

TEST_CASE("DSMod page diff: a size change or a foreign publish mid-fade goes out whole",
          "[dsmod][page-diff]") {
    const Manifest m = TwoPages();
    const auto from = Draw(m, m.pages[0]);
    const auto to = Draw(m, m.pages[1]);

    SECTION("the held image is another size") {
        AuxRouting aux;
        u64 consumer = 0;
        const std::vector<u32> small(static_cast<size_t>(640) * 360, 0xFF000000u);
        aux.PublishUi(640, 360, small);
        REQUIRE(TakeUi(aux, consumer).published);
        PageFadeDiff diff;
        REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H));
        REQUIRE_FALSE(PublishPageFadeFrame(aux, diff, from, to, W, H, 0.3f, {}));
        const Take take = TakeUi(aux, consumer);
        REQUIRE(take.all);
        REQUIRE(take.px == Whole(from, to, 0.3f));
        REQUIRE(diff.whole_frames == 1);
        // In step again: the next frame is rects only.
        REQUIRE(PublishPageFadeFrame(aux, diff, from, to, W, H, 0.6f, {}));
        const Take next = TakeUi(aux, consumer);
        REQUIRE_FALSE(next.all);
        REQUIRE(next.px == Whole(from, to, 0.6f));
    }
    SECTION("a late worker publish lands between two frames") {
        AuxRouting aux;
        u64 consumer = 0;
        ShowFrom(aux, consumer, from);
        PageFadeDiff diff;
        REQUIRE(StartPageFadeDiff(diff, PageTransition::Fade, false, false, from, to, W, H));
        REQUIRE(PublishPageFadeFrame(aux, diff, from, to, W, H, 0.2f, {}));
        std::vector<u32> stale = from;
        std::fill_n(stale.begin(), W * 10, 0xFFFF00FFu); // paints over the shared header
        aux.PublishUi(W, H, stale);
        REQUIRE_FALSE(PublishPageFadeFrame(aux, diff, from, to, W, H, 0.5f, {}));
        const Take take = TakeUi(aux, consumer);
        REQUIRE(take.all);
        REQUIRE(take.px == Whole(from, to, 0.5f)); // the header is right again
    }
}
