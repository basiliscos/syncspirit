// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2024-2026 Ivan Baidakou

#include "symbols.h"
#include <initializer_list>

#ifdef _WIN32
#include <FL/Enumerations.H>
#include <FL/fl_utf8.h>
#include <FL/Fl.H>
#include <windows.h>
#endif

#define UTF8_CAST(X) std::string_view(reinterpret_cast<const char *>((X)))

namespace syncspirit::fltk::symbols {

// https://www.vertex42.com/ExcelTips/unicode-symbols.html

// ⇌
// ♨
// ♻
// ⚙
// ✆
// °
// …
// ≈
// ∞
// ∴
// ↑
// ‡;

std::string_view scanning;
std::string_view synchronizing;
std::string_view online_1;
std::string_view online_2;
std::string_view offline;
std::string_view connecting;
std::string_view discovering;

using variants_t = std::initializer_list<const char8_t *>;

struct prober_t {

#ifdef _WIN32
    HDC dc = nullptr;
    HFONT font = nullptr;
    HFONT prev_font = nullptr;

    prober_t() noexcept {
        auto fl_font = FL_HELVETICA;
        auto font_name = Fl::get_font(fl_font);

        // FLTK font names on Windows carry a style prefix char (' ', 'B', 'I', 'P'), skip them
        if (font_name && *font_name) {
            ++font_name;
        }
        wchar_t font_wname[LF_FACESIZE] = {};
        fl_utf8towc(font_name, static_cast<unsigned>(strlen(font_name)), font_wname, LF_FACESIZE - 1);

        dc = CreateCompatibleDC(nullptr);
        font = CreateFontW(-FL_NORMAL_SIZE, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, font_wname);
        if (dc && font) {
            prev_font = static_cast<HFONT>(SelectObject(dc, font));
        }
    }
    ~prober_t() {
        if (prev_font) {
            SelectObject(dc, prev_font);
        }
        if (font) {
            DeleteObject(font);
        }
        if (dc) {
            DeleteDC(dc);
        };
    }
#endif

    constexpr bool is_available(std::string_view utf8) const noexcept {
        (void)utf8;
#ifdef _WIN32
        if (dc && font) {
            wchar_t buff[16];
            auto n = fl_utf8towc(utf8.data(), static_cast<unsigned>(utf8.size()), buff, sizeof(buff));
            if (n > 0 && static_cast<std::size_t>(n) < sizeof(buff)) {
                WORD idx[16];
                if (GetGlyphIndicesW(dc, buff, n, idx, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR) {
                    for (unsigned i = 0; i < n; ++i) {
                        if (idx[i] == 0xFFFF) {
                            return false;
                        }
                    }
                    return true;
                }
            }
            return false;
        }
#endif
        return true;
    }

    std::string_view select_available(variants_t variants) const noexcept {
        auto it = variants.end();
        --it;
        auto r = UTF8_CAST(*it);

        while (it != variants.begin()) {
            --it;
            auto v = UTF8_CAST(*it);
            if (is_available(v)) {
                r = v;
            }
        }
        return r;
    }
};

void initialize() noexcept {
    auto p = prober_t();
    scanning = p.select_available({u8"∴", u8"*"});
    synchronizing = p.select_available({u8"↓", u8"v"});
    online_1 = p.select_available({u8"⇋", u8"<->"});
    online_2 = p.select_available({u8"⇌", u8"<=>"});
    offline = p.select_available({u8"⊘", u8"x"});
    connecting = p.select_available({u8"→", u8" -> "});
    discovering = p.select_available({u8"…", u8"..."});
}

std::string_view get_description(std::string_view symbol) {
    if (symbol == scanning) {
        return "scanning";
    } else if (symbol == synchronizing) {
        return "synchronizing";
    } else if (symbol == online_1) {
        return "online";
    } else if (symbol == online_2) {
        return "online";
    } else if (symbol == offline) {
        return "offline";
    } else if (symbol == connecting) {
        return "connecting";
    }
    return "?";
}

} // namespace syncspirit::fltk::symbols
