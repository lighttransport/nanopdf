// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#pragma once

#include <algorithm>
#include <vector>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

#include "nanopdf.hh"
#include "type1-parser.hh"

namespace nanopdf {

inline bool try_map_tounicode(uint32_t char_code, const BaseFont* font,
                              uint32_t* unicode_out) {
  if (!font || !unicode_out) return false;
  if (font->to_unicode_cmap.code_to_unicode.empty()) return false;
  auto it = font->to_unicode_cmap.code_to_unicode.find(char_code);
  if (it == font->to_unicode_cmap.code_to_unicode.end()) return false;
  *unicode_out = it->second;
  return true;
}

inline bool try_map_tounicode_sequence(
    uint32_t char_code, const BaseFont* font,
    const std::vector<uint32_t>** sequence_out) {
  if (!font || !sequence_out) return false;
  auto it = font->to_unicode_cmap.code_to_unicode_sequence.find(char_code);
  if (it == font->to_unicode_cmap.code_to_unicode_sequence.end()) return false;
  if (it->second.size() <= 1) return false;
  *sequence_out = &it->second;
  return true;
}

inline bool is_identity_cmap(const Type0Font* type0_font) {
  if (!type0_font) return false;
  const std::string& cmap_name = type0_font->encoding_cmap.name;
  return cmap_name == "Identity-H" || cmap_name == "Identity-V";
}

// True when the Type0 font uses a two-byte CID encoding. Identity-H/V and the
// Adobe-registered CJK CMaps (UniJIS*, UniGB*, UniKS*, UniCNS*) all decode
// input bytes in pairs.
inline bool is_type0_two_byte_cid(const Type0Font* t0) {
  if (!t0) return false;
  const std::string& cn = t0->encoding_cmap.name;
  if (cn.find("Identity") != std::string::npos ||
      cn.find("UTF16") != std::string::npos ||
      cn.find("UCS2") != std::string::npos ||
      cn.find("UniJIS") != std::string::npos ||
      cn.find("UniGB") != std::string::npos ||
      cn.find("UniKS") != std::string::npos ||
      cn.find("UniCNS") != std::string::npos) {
    return true;
  }
  const std::string& o = t0->ordering;
  return o == "Japan1" || o == "GB1" || o == "CNS1" || o == "Korea1";
}

// Adobe-Japan1 CID → Unicode for the deterministic, closed-form ranges only.
// Returns 0 for CIDs outside the regular ranges (callers should then consult
// a per-backend or per-PDF fallback table, or rely on ToUnicode CMap).
//
// Covered:
//   CID 1              → U+0020 space
//   CID 2-94           → U+FF01..U+FF5D fullwidth ASCII punctuation/letters
//   CID 231-240        → U+FF10..U+FF19 fullwidth digits
//   CID 241-266        → U+FF21..U+FF3A fullwidth uppercase
//   CID 267-292        → U+FF41..U+FF5A fullwidth lowercase
//   CID 842-924        → U+3041..U+3093 hiragana
//   CID 925-1010       → U+30A1..U+30F6 katakana
//
// Kanji CIDs (1125+ in Adobe-Japan1) are not regular and vary between fonts;
// they require authoritative CMap data or the PDF's ToUnicode map.
inline uint32_t adobe_japan1_cid_to_unicode_regular(uint32_t cid) {
  if (cid == 1) return 0x0020;
  // Fullwidth ASCII block: CID 2..94 → U+FF01..U+FF5D, with CID 61 mapping to
  // U+FFE5 (fullwidth yen sign) per Adobe-Japan1. Easier to keep the table.
  static const uint32_t cid_2_94[] = {
      0xFF01, 0xFF02, 0xFF03, 0xFF04, 0xFF05, 0xFF06, 0xFF07, 0xFF08, 0xFF09, 0xFF0A,
      0xFF0B, 0xFF0C, 0xFF0D, 0xFF0E, 0xFF0F, 0xFF10, 0xFF11, 0xFF12, 0xFF13, 0xFF14,
      0xFF15, 0xFF16, 0xFF17, 0xFF18, 0xFF19, 0xFF1A, 0xFF1B, 0xFF1C, 0xFF1D, 0xFF1E,
      0xFF1F, 0xFF20, 0xFF21, 0xFF22, 0xFF23, 0xFF24, 0xFF25, 0xFF26, 0xFF27, 0xFF28,
      0xFF29, 0xFF2A, 0xFF2B, 0xFF2C, 0xFF2D, 0xFF2E, 0xFF2F, 0xFF30, 0xFF31, 0xFF32,
      0xFF33, 0xFF34, 0xFF35, 0xFF36, 0xFF37, 0xFF38, 0xFF39, 0xFF3A, 0xFF3B, 0xFFE5,
      0xFF3D, 0xFF3E, 0xFF3F, 0xFF40, 0xFF41, 0xFF42, 0xFF43, 0xFF44, 0xFF45, 0xFF46,
      0xFF47, 0xFF48, 0xFF49, 0xFF4A, 0xFF4B, 0xFF4C, 0xFF4D, 0xFF4E, 0xFF4F, 0xFF50,
      0xFF51, 0xFF52, 0xFF53, 0xFF54, 0xFF55, 0xFF56, 0xFF57, 0xFF58, 0xFF59, 0xFF5A,
      0xFF5B, 0xFF5C, 0xFF5D};
  if (cid >= 2 && cid <= 94) return cid_2_94[cid - 2];
  if (cid >= 231 && cid <= 240) return 0xFF10 + (cid - 231);
  if (cid >= 241 && cid <= 266) return 0xFF21 + (cid - 241);
  if (cid >= 267 && cid <= 292) return 0xFF41 + (cid - 267);
  if (cid >= 842 && cid <= 924) return 0x3041 + (cid - 842);
  if (cid >= 925 && cid <= 1010) return 0x30A1 + (cid - 925);
  return 0;
}

// Adobe Symbol encoding (PDF 1.7 Annex D.5) mapped to Unicode.
// Unassigned slots use 0 so callers can fall through.
inline uint32_t lookup_adobe_symbol_encoding(uint32_t cc) {
  static const uint32_t t[256] = {
      /* 0x00 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0x10 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0x20 */ 0x0020,0x0021,0x2200,0x0023,0x2203,0x0025,0x0026,0x220D,
                 0x0028,0x0029,0x2217,0x002B,0x002C,0x2212,0x002E,0x002F,
      /* 0x30 */ 0x0030,0x0031,0x0032,0x0033,0x0034,0x0035,0x0036,0x0037,
                 0x0038,0x0039,0x003A,0x003B,0x003C,0x003D,0x003E,0x003F,
      /* 0x40 */ 0x2245,0x0391,0x0392,0x03A7,0x0394,0x0395,0x03A6,0x0393,
                 0x0397,0x0399,0x03D1,0x039A,0x039B,0x039C,0x039D,0x039F,
      /* 0x50 */ 0x03A0,0x0398,0x03A1,0x03A3,0x03A4,0x03A5,0x03C2,0x03A9,
                 0x039E,0x03A8,0x0396,0x005B,0x2234,0x005D,0x22A5,0x005F,
      /* 0x60 */ 0xF8E5,0x03B1,0x03B2,0x03C7,0x03B4,0x03B5,0x03C6,0x03B3,
                 0x03B7,0x03B9,0x03D5,0x03BA,0x03BB,0x03BC,0x03BD,0x03BF,
      /* 0x70 */ 0x03C0,0x03B8,0x03C1,0x03C3,0x03C4,0x03C5,0x03D6,0x03C9,
                 0x03BE,0x03C8,0x03B6,0x007B,0x007C,0x007D,0x223C,0,
      /* 0x80 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0x90 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0xA0 */ 0x20AC,0x03D2,0x2032,0x2264,0x2044,0x221E,0x0192,0x2663,
                 0x2666,0x2665,0x2660,0x2194,0x2190,0x2191,0x2192,0x2193,
      /* 0xB0 */ 0x00B0,0x00B1,0x2033,0x2265,0x00D7,0x221D,0x2202,0x2022,
                 0x00F7,0x2260,0x2261,0x2248,0x2026,0xF8E6,0xF8E7,0x21B5,
      /* 0xC0 */ 0x2135,0x2111,0x211C,0x2118,0x2297,0x2295,0x2205,0x2229,
                 0x222A,0x2283,0x2287,0x2284,0x2282,0x2286,0x2208,0x2209,
      /* 0xD0 */ 0x2220,0x2207,0x00AE,0x00A9,0x2122,0x220F,0x221A,0x22C5,
                 0x00AC,0x2227,0x2228,0x21D4,0x21D0,0x21D1,0x21D2,0x21D3,
      /* 0xE0 */ 0x25CA,0x27E8,0x00AE,0x00A9,0x2122,0x2211,0xF8EB,0xF8EC,
                 0xF8ED,0xF8EE,0xF8EF,0xF8F0,0xF8F1,0xF8F2,0xF8F3,0xF8F4,
      /* 0xF0 */ 0,0x27E9,0x222B,0x2320,0xF8F5,0x2321,0xF8F6,0xF8F7,
                 0xF8F8,0xF8F9,0xF8FA,0xF8FB,0xF8FC,0xF8FD,0xF8FE,0
  };
  return cc < 256 ? t[cc] : 0;
}

// Adobe ZapfDingbats encoding to Unicode.
inline uint32_t lookup_zapf_dingbats_encoding(uint32_t cc) {
  static const uint32_t t[256] = {
      /* 0x00 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0x10 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0x20 */ 0x0020,0x2701,0x2702,0x2703,0x2704,0x260E,0x2706,0x2707,
                 0x2708,0x2709,0x261B,0x261E,0x270C,0x270D,0x270E,0x270F,
      /* 0x30 */ 0x2710,0x2711,0x2712,0x2713,0x2714,0x2715,0x2716,0x2717,
                 0x2718,0x2719,0x271A,0x271B,0x271C,0x271D,0x271E,0x271F,
      /* 0x40 */ 0x2720,0x2721,0x2722,0x2723,0x2724,0x2725,0x2726,0x2727,
                 0x2605,0x2729,0x272A,0x272B,0x272C,0x272D,0x272E,0x272F,
      /* 0x50 */ 0x2730,0x2731,0x2732,0x2733,0x2734,0x2735,0x2736,0x2737,
                 0x2738,0x2739,0x273A,0x273B,0x273C,0x273D,0x273E,0x273F,
      /* 0x60 */ 0x2740,0x2741,0x2742,0x2743,0x2744,0x2745,0x2746,0x2747,
                 0x2748,0x2749,0x274A,0x274B,0x25CF,0x274D,0x25A0,0x274F,
      /* 0x70 */ 0x2750,0x2751,0x2752,0x25B2,0x25BC,0x25C6,0x2756,0x25D7,
                 0x2758,0x2759,0x275A,0x275B,0x275C,0x275D,0x275E,0,
      /* 0x80 */ 0xF8D7,0xF8D8,0xF8D9,0xF8DA,0xF8DB,0xF8DC,0xF8DD,0xF8DE,
                 0xF8DF,0xF8E0,0xF8E1,0xF8E2,0xF8E3,0xF8E4,0,0,
      /* 0x90 */ 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
      /* 0xA0 */ 0,0x2761,0x2762,0x2763,0x2764,0x2765,0x2766,0x2767,
                 0x2663,0x2666,0x2665,0x2660,0x2460,0x2461,0x2462,0x2463,
      /* 0xB0 */ 0x2464,0x2465,0x2466,0x2467,0x2468,0x2469,0x2776,0x2777,
                 0x2778,0x2779,0x277A,0x277B,0x277C,0x277D,0x277E,0x277F,
      /* 0xC0 */ 0x2780,0x2781,0x2782,0x2783,0x2784,0x2785,0x2786,0x2787,
                 0x2788,0x2789,0x278A,0x278B,0x278C,0x278D,0x278E,0x278F,
      /* 0xD0 */ 0x2790,0x2791,0x2792,0x2793,0x2794,0x2192,0x2194,0x2195,
                 0x2798,0x2799,0x279A,0x279B,0x279C,0x279D,0x279E,0x279F,
      /* 0xE0 */ 0x27A0,0x27A1,0x27A2,0x27A3,0x27A4,0x27A5,0x27A6,0x27A7,
                 0x27A8,0x27A9,0x27AA,0x27AB,0x27AC,0x27AD,0x27AE,0x27AF,
      /* 0xF0 */ 0,0x27B1,0x27B2,0x27B3,0x27B4,0x27B5,0x27B6,0x27B7,
                 0x27B8,0x27B9,0x27BA,0x27BB,0x27BC,0x27BD,0x27BE,0
  };
  return cc < 256 ? t[cc] : 0;
}

template <typename GlyphNameToUnicodeFn, typename AdobeJapanCidToUnicodeFn>
inline uint32_t map_char_to_unicode_generic(
    uint32_t char_code, const BaseFont* font, const uint16_t* win_ansi,
    const uint16_t* mac_roman, GlyphNameToUnicodeFn glyph_name_to_unicode,
    AdobeJapanCidToUnicodeFn adobe_japan1_cid_to_unicode) {
  if (!font) return char_code;

  uint32_t unicode = 0;
  if (try_map_tounicode(char_code, font, &unicode)) {
    return unicode;
  }

  auto* type0_font = as_type0_font(font);
  if (type0_font && type0_font->ordering == "Japan1") {
    uint32_t mapped = adobe_japan1_cid_to_unicode(char_code);
    if (mapped != 0) return mapped;
  }

  auto diff_it = font->encoding_differences.find(char_code);
  if (diff_it != font->encoding_differences.end()) {
    uint32_t mapped = glyph_name_to_unicode(diff_it->second);
    if (mapped != 0) return mapped;
  }

  if (win_ansi && font->encoding == "WinAnsiEncoding" && char_code < 256) {
    return win_ansi[char_code];
  }

  if (mac_roman && font->encoding == "MacRomanEncoding" && char_code < 256) {
    return mac_roman[char_code];
  }

  // Standard Adobe Symbol / ZapfDingbats encodings. These fire only when the
  // font explicitly declares one of those encodings (or its base-font name
  // post-subset-prefix strip exactly matches "Symbol" / "ZapfDingbats"). A
  // substring match like "ABCDEF+CustomSymbol" is NOT enough — subsetted
  // Symbol-named fonts typically assign their own CIDs and need ToUnicode or
  // explicit /Encoding to decode. Applying Adobe's table blindly turns the
  // PDF author's bullet at CID 0x50 into U+03A0 (Pi), etc.
  if (char_code < 256) {
    auto strip_subset = [](std::string_view s) -> std::string_view {
      if (s.size() > 7 && s[6] == '+') {
        bool all_upper = true;
        for (int i = 0; i < 6; ++i) {
          char c = s[i];
          if (c < 'A' || c > 'Z') { all_upper = false; break; }
        }
        if (all_upper) return s.substr(7);
      }
      return s;
    };
    auto eq_ci = [](std::string_view a, std::string_view b) {
      if (a.size() != b.size()) return false;
      for (size_t i = 0; i < a.size(); ++i) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return false;
      }
      return true;
    };
    std::string_view bf = strip_subset(font->base_font);
    const bool is_adobe_dingbats =
        eq_ci(bf, "ZapfDingbats") ||
        font->encoding == "ZapfDingbatsEncoding";
    if (is_adobe_dingbats) {
      uint32_t u = lookup_zapf_dingbats_encoding(char_code);
      if (u != 0) return u;
    }
    const bool is_adobe_symbol =
        !is_adobe_dingbats &&
        (eq_ci(bf, "Symbol") || font->encoding == "SymbolEncoding");
    if (is_adobe_symbol) {
      uint32_t u = lookup_adobe_symbol_encoding(char_code);
      if (u != 0) return u;
    }
  }

  return char_code;
}

// Sorted glyph-name-to-Unicode table (224 entries).
// Binary searched for constant-time lookup (vs std::map tree).
struct GlyphNameEntry {
  const char* name;
  uint32_t unicode;
};

static const GlyphNameEntry kGlyphNameTable[] = {
  {"A", 0x0041},
  {"AE", 0x00C6},
  {"Aacute", 0x00C1},
  {"Acircumflex", 0x00C2},
  {"Adieresis", 0x00C4},
  {"Agrave", 0x00C0},
  {"Aring", 0x00C5},
  {"Atilde", 0x00C3},
  {"B", 0x0042},
  {"C", 0x0043},
  {"Ccedilla", 0x00C7},
  {"D", 0x0044},
  {"E", 0x0045},
  {"Eacute", 0x00C9},
  {"Ecircumflex", 0x00CA},
  {"Edieresis", 0x00CB},
  {"Egrave", 0x00C8},
  {"Eth", 0x00D0},
  {"Euro", 0x20AC},
  {"F", 0x0046},
  {"G", 0x0047},
  {"H", 0x0048},
  {"I", 0x0049},
  {"Iacute", 0x00CD},
  {"Icircumflex", 0x00CE},
  {"Idieresis", 0x00CF},
  {"Igrave", 0x00CC},
  {"J", 0x004A},
  {"K", 0x004B},
  {"L", 0x004C},
  {"Lslash", 0x0141},
  {"M", 0x004D},
  {"N", 0x004E},
  {"Ntilde", 0x00D1},
  {"O", 0x004F},
  {"OE", 0x0152},
  {"Oacute", 0x00D3},
  {"Ocircumflex", 0x00D4},
  {"Odieresis", 0x00D6},
  {"Ograve", 0x00D2},
  {"Oslash", 0x00D8},
  {"Otilde", 0x00D5},
  {"P", 0x0050},
  {"Q", 0x0051},
  {"R", 0x0052},
  {"S", 0x0053},
  {"Scaron", 0x0160},
  {"T", 0x0054},
  {"Thorn", 0x00DE},
  {"U", 0x0055},
  {"Uacute", 0x00DA},
  {"Ucircumflex", 0x00DB},
  {"Udieresis", 0x00DC},
  {"Ugrave", 0x00D9},
  {"V", 0x0056},
  {"W", 0x0057},
  {"X", 0x0058},
  {"Y", 0x0059},
  {"Yacute", 0x00DD},
  {"Ydieresis", 0x0178},
  {"Z", 0x005A},
  {"Zcaron", 0x017D},
  {"a", 0x0061},
  {"aacute", 0x00E1},
  {"acircumflex", 0x00E2},
  {"acute", 0x00B4},
  {"adieresis", 0x00E4},
  {"ae", 0x00E6},
  {"agrave", 0x00E0},
  {"ampersand", 0x0026},
  {"aring", 0x00E5},
  {"asciicircum", 0x005E},
  {"asciitilde", 0x007E},
  {"asterisk", 0x002A},
  {"at", 0x0040},
  {"atilde", 0x00E3},
  {"b", 0x0062},
  {"backslash", 0x005C},
  {"bar", 0x007C},
  {"braceleft", 0x007B},
  {"braceright", 0x007D},
  {"bracketleft", 0x005B},
  {"bracketright", 0x005D},
  {"brokenbar", 0x00A6},
  {"bullet", 0x2022},
  {"c", 0x0063},
  {"ccedilla", 0x00E7},
  {"cedilla", 0x00B8},
  {"cent", 0x00A2},
  {"circumflex", 0x02C6},
  {"colon", 0x003A},
  {"comma", 0x002C},
  {"copyright", 0x00A9},
  {"currency", 0x00A4},
  {"d", 0x0064},
  {"dagger", 0x2020},
  {"daggerdbl", 0x2021},
  {"degree", 0x00B0},
  {"dieresis", 0x00A8},
  {"divide", 0x00F7},
  {"dollar", 0x0024},
  {"dotlessi", 0x0131},
  {"e", 0x0065},
  {"eacute", 0x00E9},
  {"ecircumflex", 0x00EA},
  {"edieresis", 0x00EB},
  {"egrave", 0x00E8},
  {"eight", 0x0038},
  {"ellipsis", 0x2026},
  {"emdash", 0x2014},
  {"endash", 0x2013},
  {"equal", 0x003D},
  {"eth", 0x00F0},
  {"exclam", 0x0021},
  {"exclamdown", 0x00A1},
  {"f", 0x0066},
  {"ff", 0xFB00},
  {"ffi", 0xFB03},
  {"ffl", 0xFB04},
  {"fi", 0xFB01},
  {"five", 0x0035},
  {"fl", 0xFB02},
  {"florin", 0x0192},
  {"four", 0x0034},
  {"fraction", 0x2044},
  {"g", 0x0067},
  {"germandbls", 0x00DF},
  {"grave", 0x0060},
  {"greater", 0x003E},
  {"guillemotleft", 0x00AB},
  {"guillemotright", 0x00BB},
  {"guilsinglleft", 0x2039},
  {"guilsinglright", 0x203A},
  {"h", 0x0068},
  {"hyphen", 0x002D},
  {"i", 0x0069},
  {"iacute", 0x00ED},
  {"icircumflex", 0x00EE},
  {"idieresis", 0x00EF},
  {"igrave", 0x00EC},
  {"j", 0x006A},
  {"k", 0x006B},
  {"l", 0x006C},
  {"less", 0x003C},
  {"logicalnot", 0x00AC},
  {"lslash", 0x0142},
  {"m", 0x006D},
  {"macron", 0x00AF},
  {"minus", 0x2212},
  {"mu", 0x00B5},
  {"multiply", 0x00D7},
  {"n", 0x006E},
  {"nine", 0x0039},
  {"ntilde", 0x00F1},
  {"numbersign", 0x0023},
  {"o", 0x006F},
  {"oacute", 0x00F3},
  {"ocircumflex", 0x00F4},
  {"odieresis", 0x00F6},
  {"oe", 0x0153},
  {"ograve", 0x00F2},
  {"one", 0x0031},
  {"onehalf", 0x00BD},
  {"onequarter", 0x00BC},
  {"onesuperior", 0x00B9},
  {"ordfeminine", 0x00AA},
  {"ordmasculine", 0x00BA},
  {"oslash", 0x00F8},
  {"otilde", 0x00F5},
  {"p", 0x0070},
  {"paragraph", 0x00B6},
  {"parenleft", 0x0028},
  {"parenright", 0x0029},
  {"percent", 0x0025},
  {"period", 0x002E},
  {"periodcentered", 0x00B7},
  {"perthousand", 0x2030},
  {"plus", 0x002B},
  {"plusminus", 0x00B1},
  {"q", 0x0071},
  {"question", 0x003F},
  {"questiondown", 0x00BF},
  {"quotedbl", 0x0022},
  {"quotedblleft", 0x201C},
  {"quotedblright", 0x201D},
  {"quoteleft", 0x2018},
  {"quoteright", 0x2019},
  {"quotesingle", 0x0027},
  {"r", 0x0072},
  {"registered", 0x00AE},
  {"s", 0x0073},
  {"scaron", 0x0161},
  {"section", 0x00A7},
  {"semicolon", 0x003B},
  {"seven", 0x0037},
  {"six", 0x0036},
  {"slash", 0x002F},
  {"space", 0x0020},
  {"sterling", 0x00A3},
  {"t", 0x0074},
  {"thorn", 0x00FE},
  {"three", 0x0033},
  {"threequarters", 0x00BE},
  {"threesuperior", 0x00B3},
  {"tilde", 0x02DC},
  {"trademark", 0x2122},
  {"two", 0x0032},
  {"twosuperior", 0x00B2},
  {"u", 0x0075},
  {"uacute", 0x00FA},
  {"ucircumflex", 0x00FB},
  {"udieresis", 0x00FC},
  {"ugrave", 0x00F9},
  {"underscore", 0x005F},
  {"v", 0x0076},
  {"w", 0x0077},
  {"x", 0x0078},
  {"y", 0x0079},
  {"yacute", 0x00FD},
  {"ydieresis", 0x00FF},
  {"yen", 0x00A5},
  {"z", 0x007A},
  {"zcaron", 0x017E},
  {"zero", 0x0030},
};

// Binary-search based glyph name to Unicode lookup.
// Replaces std::map lookup which had O(log n) tree overhead + per-lookup
// heap allocation from string keys in std::map nodes.
inline uint32_t glyph_name_to_unicode(const std::string& name) {
  int lo = 0;
  int hi = static_cast<int>(sizeof(kGlyphNameTable) / sizeof(kGlyphNameTable[0])) - 1;
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    int cmp = name.compare(kGlyphNameTable[mid].name);
    if (cmp == 0) return kGlyphNameTable[mid].unicode;
    if (cmp < 0) hi = mid - 1;
    else lo = mid + 1;
  }

  // Try uniXXXX format
  if (name.size() == 7 && name[0] == 'u' && name[1] == 'n' && name[2] == 'i') {
    uint32_t cp = 0;
    for (int j = 3; j < 7; ++j) {
      char c = name[j];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
      else { cp = 0; break; }
    }
    if (cp) return cp;
  }

  // Subset-font convention "G<hex>" / "g<hex>" where <hex> is the 2- or
  // 4-digit hex character code (e.g. "G53" -> 0x53 'S', "G2B" -> '+'). Emitted
  // by some PDF producers for re-encoded subset fonts; without this the codes
  // map to nothing and render as tofu boxes. The binary search above already
  // claimed every real AGL glyph name, so this only fires for the synthetic
  // form (a real name like "Gamma" contains non-hex letters and is rejected).
  if ((name[0] == 'G' || name[0] == 'g') &&
      (name.size() == 3 || name.size() == 5)) {
    uint32_t cp = 0;
    bool ok = true;
    for (size_t j = 1; j < name.size(); ++j) {
      char c = name[j];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= static_cast<uint32_t>(c - 'A' + 10);
      else { ok = false; break; }
    }
    if (ok && cp) return cp;
  }

  // TeX / CMEX large and extensible-delimiter glyph names — e.g.
  // "parenleftbig", "bracketrightBigg", "radicalBig", "summationdisplay",
  // "bracelefttp". None have an AGL entry, so without this they render as
  // tofu. Map each to its base symbol (the size/piece suffix is dropped); a
  // substitute font then draws an ordinary-size delimiter instead of nothing.
  {
    struct DelimPrefix { const char* prefix; uint32_t cp; };
    static const DelimPrefix kDelims[] = {
      {"parenleft", 0x0028},    {"parenright", 0x0029},
      {"bracketleft", 0x005B},  {"bracketright", 0x005D},
      {"braceleft", 0x007B},    {"braceright", 0x007D},
      {"bardbl", 0x2016},       {"bardblex", 0x2016},
      {"angbracketleft", 0x27E8}, {"angbracketright", 0x27E9},
      {"ceilingleft", 0x2308},  {"ceilingright", 0x2309},
      {"floorleft", 0x230A},    {"floorright", 0x230B},
      {"radical", 0x221A},      {"summation", 0x2211},
      {"integral", 0x222B},     {"product", 0x220F},
      {"arrowvert", 0x2223},    {"bracevert", 0x007C},
    };
    for (const auto& d : kDelims) {
      size_t plen = 0;
      while (d.prefix[plen]) ++plen;
      // Require a trailing size/piece suffix so exact AGL names (already
      // handled above) are never reinterpreted here.
      if (name.size() > plen && name.compare(0, plen, d.prefix) == 0) {
        return d.cp;
      }
    }
  }

  // Common TeX/Computer-Modern math glyph names absent from the compact AGL
  // table above. These appear throughout CMSY/CMMI/CMR/CMEX content; without
  // a mapping they render as tofu. The symbol substitute font (STIX) carries
  // these code points, so mapping them yields the right glyph.
  {
    struct NamedSym { const char* name; uint32_t cp; };
    static const NamedSym kSyms[] = {
      {"prime", 0x2032}, {"minute", 0x2032}, {"second", 0x2033},
      {"dblprime", 0x2033}, {"primereversed", 0x2035},
      {"asteriskmath", 0x2217}, {"dotmath", 0x22C5}, {"periodcentered", 0x00B7},
      {"minus", 0x2212}, {"multiply", 0x00D7}, {"divide", 0x00F7},
      {"plusminus", 0x00B1}, {"minusplus", 0x2213},
      {"element", 0x2208}, {"notelement", 0x2209}, {"owner", 0x220B},
      {"infinity", 0x221E}, {"partialdiff", 0x2202}, {"gradient", 0x2207},
      {"nabla", 0x2207}, {"emptyset", 0x2205}, {"aleph", 0x2135},
      {"existential", 0x2203}, {"universal", 0x2200},
      {"arrowright", 0x2192}, {"arrowleft", 0x2190}, {"arrowup", 0x2191},
      {"arrowdown", 0x2193}, {"arrowboth", 0x2194}, {"arrowdblright", 0x21D2},
      {"arrowdblleft", 0x21D0}, {"arrowdblboth", 0x21D4},
      {"lessequal", 0x2264}, {"greaterequal", 0x2265}, {"notequal", 0x2260},
      {"approxequal", 0x2248}, {"equivalence", 0x2261}, {"similar", 0x223C},
      {"congruent", 0x2245}, {"proportional", 0x221D}, {"propersubset", 0x2282},
      {"propersuperset", 0x2283}, {"reflexsubset", 0x2286},
      {"reflexsuperset", 0x2287}, {"angle", 0x2220}, {"perpendicular", 0x22A5},
      {"circlemultiply", 0x2297}, {"circleplus", 0x2295},
      {"union", 0x222A}, {"intersection", 0x2229},
      {"logicaland", 0x2227}, {"logicalor", 0x2228}, {"logicalnot", 0x00AC},
      {"therefore", 0x2234}, {"latticetop", 0x22A4}, {"perpendicular", 0x22A5},
      {"circledot", 0x2299}, {"circleminus", 0x2296},
      {"dagger", 0x2020}, {"daggerdbl", 0x2021},
    };
    for (const auto& s : kSyms) {
      if (name == s.name) return s.cp;
    }
  }

  // Greek letter glyph names (TeX/Computer-Modern math: "alpha", "Delta",
  // "omega", and the "var" variants "epsilon1"/"theta1"/"phi1"/...). Mapping
  // them to the Greek block lets embedded CMMI/CMR glyphs resolve through the
  // synthesized cmap (and improves text extraction); without it formula Greek
  // falls back to a substitute font with the wrong shape and spacing.
  {
    struct NamedSym { const char* name; uint32_t cp; };
    static const NamedSym kGreek[] = {
      {"alpha", 0x03B1}, {"beta", 0x03B2}, {"gamma", 0x03B3},
      {"delta", 0x03B4}, {"epsilon", 0x03B5}, {"epsilon1", 0x03B5},
      {"zeta", 0x03B6}, {"eta", 0x03B7}, {"theta", 0x03B8},
      {"theta1", 0x03D1}, {"iota", 0x03B9}, {"kappa", 0x03BA},
      {"lambda", 0x03BB}, {"mu", 0x03BC}, {"nu", 0x03BD}, {"xi", 0x03BE},
      {"omicron", 0x03BF}, {"pi", 0x03C0}, {"pi1", 0x03D6},
      {"rho", 0x03C1}, {"rho1", 0x03F1}, {"sigma", 0x03C3},
      {"sigma1", 0x03C2}, {"tau", 0x03C4}, {"upsilon", 0x03C5},
      {"phi", 0x03C6}, {"phi1", 0x03D5}, {"chi", 0x03C7},
      {"psi", 0x03C8}, {"omega", 0x03C9},
      {"Gamma", 0x0393}, {"Delta", 0x0394}, {"Theta", 0x0398},
      {"Lambda", 0x039B}, {"Xi", 0x039E}, {"Pi", 0x03A0},
      {"Sigma", 0x03A3}, {"Upsilon", 0x03A5}, {"Phi", 0x03A6},
      {"Psi", 0x03A8}, {"Omega", 0x03A9},
    };
    for (const auto& s : kGreek) {
      if (name == s.name) return s.cp;
    }
  }

  return 0;
}

// Shared WinAnsi / MacRoman code->Unicode tables (one definition across TUs via
// C++17 inline variables). Named distinctly from the per-backend static copies.
inline const uint16_t kWinAnsiToUnicode[256] = {
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007,
    0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x000F,
    0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017,
    0x0018, 0x0019, 0x001A, 0x001B, 0x001C, 0x001D, 0x001E, 0x001F,
    0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027,
    0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
    0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
    0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
    0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
    0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
    0x0058, 0x0059, 0x005A, 0x005B, 0x005C, 0x005D, 0x005E, 0x005F,
    0x0060, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
    0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
    0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
    0x0078, 0x0079, 0x007A, 0x007B, 0x007C, 0x007D, 0x007E, 0x007F,
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7,
    0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
    0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7,
    0x00B8, 0x00B9, 0x00BA, 0x00BB, 0x00BC, 0x00BD, 0x00BE, 0x00BF,
    0x00C0, 0x00C1, 0x00C2, 0x00C3, 0x00C4, 0x00C5, 0x00C6, 0x00C7,
    0x00C8, 0x00C9, 0x00CA, 0x00CB, 0x00CC, 0x00CD, 0x00CE, 0x00CF,
    0x00D0, 0x00D1, 0x00D2, 0x00D3, 0x00D4, 0x00D5, 0x00D6, 0x00D7,
    0x00D8, 0x00D9, 0x00DA, 0x00DB, 0x00DC, 0x00DD, 0x00DE, 0x00DF,
    0x00E0, 0x00E1, 0x00E2, 0x00E3, 0x00E4, 0x00E5, 0x00E6, 0x00E7,
    0x00E8, 0x00E9, 0x00EA, 0x00EB, 0x00EC, 0x00ED, 0x00EE, 0x00EF,
    0x00F0, 0x00F1, 0x00F2, 0x00F3, 0x00F4, 0x00F5, 0x00F6, 0x00F7,
    0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF};

inline const uint16_t kMacRomanToUnicode[256] = {
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007,
    0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x000F,
    0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017,
    0x0018, 0x0019, 0x001A, 0x001B, 0x001C, 0x001D, 0x001E, 0x001F,
    0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027,
    0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
    0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
    0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
    0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
    0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
    0x0058, 0x0059, 0x005A, 0x005B, 0x005C, 0x005D, 0x005E, 0x005F,
    0x0060, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
    0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
    0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
    0x0078, 0x0079, 0x007A, 0x007B, 0x007C, 0x007D, 0x007E, 0x007F,
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
    0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
    0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
    0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
    0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
    0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
    0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
    0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
    0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
    0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
    0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7};

// Convenience wrapper: full PDF code->Unicode mapping for a font, using the
// shared tables + glyph-name / Adobe-Japan1 helpers. Use this from any TU
// (text extraction, export, ...) for consistent behaviour with the backends.
inline uint32_t map_char_to_unicode(const BaseFont* font, uint32_t char_code) {
  return map_char_to_unicode_generic(char_code, font, kWinAnsiToUnicode,
                                     kMacRomanToUnicode, glyph_name_to_unicode,
                                     adobe_japan1_cid_to_unicode_regular);
}

inline uint32_t normalize_render_codepoint(uint32_t cp) {
  if (cp <= 0x10FFFFu) return cp;
  uint32_t hi = (cp >> 16) & 0xFFFFu;
  uint32_t lo = cp & 0xFFFFu;
  if (hi >= 0xD800u && hi <= 0xDBFFu &&
      lo >= 0xDC00u && lo <= 0xDFFFu) {
    return 0x10000u + ((hi - 0xD800u) << 10) + (lo - 0xDC00u);
  }
  if (hi == 'f' && lo == 'f') return 0xFB00u;
  if (hi == 'f' && lo == 'i') return 0xFB01u;
  if (hi == 'f' && lo == 'l') return 0xFB02u;
  if (hi >= 0x20u && hi <= 0x7Eu) return hi;
  return cp;
}

inline std::vector<std::string> type1_glyph_name_candidates_for_unicode(uint32_t cp) {
  cp = normalize_render_codepoint(cp);
  std::vector<std::string> names;
  switch (cp) {
    case 0x0028:
      names = {"parenleft", "parenleftbig", "parenleftBig",
               "parenlefttp", "parenleftbt", "parenleftex"};
      break;
    case 0x0029:
      names = {"parenright", "parenrightbig", "parenrightBig",
               "parenrighttp", "parenrightbt", "parenrightex"};
      break;
    case 0x002B: names = {"plus"}; break;
    case 0x002C: names = {"comma"}; break;
    case 0x002E: names = {"period"}; break;
    case 0x002F: names = {"slash"}; break;
    case 0x003D: names = {"equal"}; break;
    case 0x005B:
      names = {"bracketleft", "bracketlefttp", "bracketleftbt",
               "bracketleftex", "bracketleftbig"};
      break;
    case 0x005D:
      names = {"bracketright", "bracketrighttp", "bracketrightbt",
               "bracketrightex", "bracketrightbig"};
      break;
    case 0x007B:
      names = {"braceleft", "bracelefttp", "braceleftmid", "braceleftbt",
               "braceleftex", "braceleftbig", "braceleftbigg"};
      break;
    case 0x007D:
      names = {"braceright", "bracerighttp", "bracerightmid", "bracerightbt",
               "bracerightex", "bracerightbig", "bracerightbigg"};
      break;
    case 0x007C: names = {"bar", "vert", "uni007C", "bar1", "barex"}; break;
    case 0x00B7: names = {"periodcentered"}; break;
    case 0x03A9: names = {"Omega", "uni03A9"}; break;
    case 0xFB00: names = {"ff"}; break;
    case 0xFB01: names = {"fi"}; break;
    case 0xFB02: names = {"fl"}; break;
    case 0xFB03: names = {"ffi"}; break;
    case 0xFB04: names = {"ffl"}; break;
    case 0x2190: names = {"arrowleft"}; break;
    case 0x2192: names = {"arrowright"}; break;
    case 0x2207: names = {"nabla"}; break;
    case 0x2211: names = {"summationdisplay.1", "summationtext.1", "summation"}; break;
    case 0x2212: names = {"minus"}; break;
    case 0x221A: names = {"radical"}; break;
    case 0x2223: names = {"bar"}; break;
    case 0x2225: names = {"bardbl", "bardblex"}; break;
    case 0x222B: names = {"integraldisplay", "integraltext", "integral"}; break;
    case 0x2264: names = {"lessequal"}; break;
    case 0x2286: names = {"subsetorequal"}; break;
    case 0x2295: names = {"circleplus"}; break;
    case 0x230A: names = {"floorleft"}; break;
    case 0x230B: names = {"floorright"}; break;
    case 0x2308: names = {"ceilingleft"}; break;
    case 0x2309: names = {"ceilingright"}; break;
    case 0x27E8: names = {"angleleft"}; break;
    case 0x27E9: names = {"angleright"}; break;
    default: break;
  }
  if (cp >= 'A' && cp <= 'Z') names.push_back(std::string(1, static_cast<char>(cp)));
  if (cp >= 'a' && cp <= 'z') names.push_back(std::string(1, static_cast<char>(cp)));
  if (cp > 0xFFFFu && cp <= 0x10FFFFu) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "u%04X", cp);
    names.push_back(buf);
  }
  if (cp > 0 && cp <= 0xFFFFu) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "uni%04X", cp);
    names.push_back(buf);
  }
  return names;
}

inline bool looks_like_type1_font_program(const std::vector<uint8_t>& data) {
  if (data.size() >= 2 && data[0] == 0x80 && data[1] == 0x01) {
    return true;  // PFB ASCII segment marker.
  }
  const size_t n = std::min<size_t>(data.size(), 256);
  std::string_view head(reinterpret_cast<const char*>(data.data()), n);
  return head.find("%!PS-AdobeFont-") != std::string_view::npos ||
         head.find("%!FontType1-") != std::string_view::npos ||
         head.find("/FontType 1") != std::string_view::npos;
}

// The advance of @code in the embedded Type 1 program of @font, in ems.
inline float type1_program_advance(const Type1FontData& type1, const BaseFont* font,
                                   uint32_t code) {
  std::string name;
  if (font) {
    const auto it = font->encoding_differences.find(code);
    if (it != font->encoding_differences.end()) name = it->second;
  }
  if (name.empty() && code < type1.encoding.size()) name = type1.encoding[code];
  const auto it = type1.char_widths.find(name);
  return it != type1.char_widths.end() ? it->second / 1000.0f : 0.6f;
}

}  // namespace nanopdf
