/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "TestPlatform.h"
#include <LibJSON/JSON.h>
#include <LibTest/TestCase.h>
#include <LibUI/Appearance.h>

extern "C" int printf(char const* format, ...);

// Inter, as tracked, against the system font on a Mac: the same words, at each size and weight Meta/Calibration/measure.m
// set them in (Tests/UI/Measured/appkit.json), take the same room in all, to within a little. What's laid out in it, a
// button or a menu, is then as wide as a Mac's.

namespace {

// How far the total width of all the words may be from the system font's, as a part of it.
constexpr double most_off = 0.005;

struct Setting {
    float size { 0 };
    UI::FontWeight weight { UI::FontWeight::Regular };
};

Optional<Setting> setting_of(StringView key)
{
    auto const at = key.find('@');
    if (!at.has_value())
        return {};
    Setting setting;
    auto const size = key.substring_view(0, at.value()).to_number<int>();
    if (!size.has_value())
        return {};
    setting.size = static_cast<float>(size.value());
    auto const weight = key.substring_view(at.value() + 1);
    if (weight == "regular"_sv)
        setting.weight = UI::FontWeight::Regular;
    else if (weight == "medium"_sv)
        setting.weight = UI::FontWeight::Medium;
    else if (weight == "semibold"_sv)
        setting.weight = UI::FontWeight::SemiBold;
    else if (weight == "bold"_sv)
        setting.weight = UI::FontWeight::Bold;
    else
        return {};
    return setting;
}

size_t code_points_in(StringView text)
{
    size_t count = 0;
    for (size_t i = 0; i < text.length(); ++i) {
        if ((static_cast<u8>(text[i]) & 0xc0) != 0x80)
            ++count;
    }
    return count;
}

}

TEST_CASE(inter_takes_the_room_the_system_font_does)
{
    (void)TestPlatform::the();
    auto bytes = MUST(TestPlatform::the().read_file(VULTURE_MEASURED_DIRECTORY "/appkit.json"_sv));
    auto json = MUST(JSON::parse(StringView(reinterpret_cast<char const*>(bytes.data()), bytes.size())));
    auto const* metrics = json.get_object("metrics"_sv);
    EXPECT(metrics != nullptr);
    auto const* widths = metrics ? metrics->get_object("textWidths"_sv) : nullptr;
    EXPECT(widths != nullptr);
    if (!widths)
        return;
    size_t off = 0;
    for (size_t i = 0; i < widths->size(); ++i) {
        auto const key = widths->key_at(i);
        auto const setting = setting_of(key);
        EXPECT(setting.has_value());
        if (!setting.has_value())
            continue;
        UI::FontSpec spec;
        spec.size = setting->size;
        spec.weight = setting->weight;
        auto const& words = widths->at(i);
        double ours = 0, theirs = 0;
        size_t glyphs = 0;
        for (size_t j = 0; j < words.size(); ++j) {
            auto const word = words.key_at(j);
            ours += UI::Appearance::text_width(spec, word);
            theirs += words.at(j).as_number();
            glyphs += code_points_in(word);
        }
        double const part_off = (ours - theirs) / theirs;
        // What would make them the same, for whoever's fitting it.
        double const fitted = UI::Appearance::the().tracking_for(spec) + (theirs - ours) / static_cast<double>(glyphs);
        bool const too_far = part_off > most_off || part_off < -most_off;
        if (too_far)
            ++off;
        printf("tracking: %.*s: %.1f where the system font's %.1f (%+.2f%%): tracking %.3f, which would be %.3f%s\n",
            static_cast<int>(key.length()), key.characters_without_null_termination(), ours, theirs, part_off * 100,
            static_cast<double>(UI::Appearance::the().tracking_for(spec)), fitted, too_far ? " OFF" : "");
    }
    printf("tracking: %zu of %zu sizes and weights off by more than %.1f%%\n", off, widths->size(), most_off * 100);
    EXPECT_EQ(off, static_cast<size_t>(0));
}
