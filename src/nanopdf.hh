// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#pragma once
#define NANOPDF_HH_INCLUDED

#if defined(NANOPDF_USE_NANOSTL)
#include "nanocstddef.h"
#include "nanocstdint.h"
#include "nanocstring.h"
using namespace nanostl;
#else
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#endif

#include "stream-reader.hh"
#include "text-geometry.hh"

#if defined(NANOPDF_USE_STB_TRUETYPE)
#include "stb_truetype.h"
#endif

namespace nanopdf {

namespace color {
struct IccProfileInfo;
}

#if 0
struct Value
{
  std::vector<Value> _arr;
  std::map<std::string, Value> _dict;

  bool _b{false};
  std::vector<uint8_t> _s{false}; // string in bytes
  double _v{0.0}; // int, real
  std::string _n; // Name(Identifier)
};
#endif
struct Value;
struct StreamValue;

using Dictionary = std::map<std::string, Value>;

struct Pdf;

struct XRef {
  uint64_t offset{0};
  uint16_t generation{65535};
  bool use{false};
};

struct XRefSection {
  std::vector<XRef> xrefs;
  uint32_t start_object_id{0};
  uint32_t num_objectsid{0};
};

// Parse options for controlling error recovery behavior
struct ParseOptions {
  bool auto_repair{false};           // If true, attempt xref repair on parse failure
  bool recover_stream_length{false}; // If true, scan for endstream when Length is wrong
  size_t max_repair_scan{0};         // Max bytes to scan during repair (0 = entire file)
};

struct RenderProgressInfo {
  size_t processed_objects{0};
  size_t total_objects{0};
  uint32_t percent{0};
};

// Per-page render progress callback. Invoked at each progress step (see
// RenderOptions::progress_percent_step, e.g. 5 for every 5%). Return true to
// continue rendering, or false to interrupt it — the backend aborts the current
// page as soon as it can and reports RenderResult::interrupted. Used by the
// WASM viewer to cancel a render the user has scrolled away from, or to bound a
// render to a time budget.
using RenderProgressCallback =
    std::function<bool(const RenderProgressInfo&)>;

bool parse_from_memory(const uint8_t* addr, const size_t size);

struct StreamValue {
  std::vector<uint8_t> data;
  Dictionary dict;

  // The object this stream was loaded from (0: unknown). Decryption needs it.
  uint32_t object_number{0};
  uint16_t generation_number{0};

  StreamValue() = default;
  StreamValue(const StreamValue& other) = default;
  StreamValue& operator=(const StreamValue& other) = default;
  StreamValue(StreamValue&& other) = default;
  StreamValue& operator=(StreamValue&& other) = default;
};

class Value {
 public:
  enum Type {
    UNDEFINED,
    BOOLEAN,
    NUMBER,
    STRING,
    NAME,
    ARRAY,
    DICTIONARY,
    STREAM,
    REFERENCE,
    NULL_OBJ
  };

  Value() = default;
  explicit Value(Type new_type) { SetType(new_type); }

  Value(const Value& other) = default;
  Value(Value&& other) noexcept = default;
  Value& operator=(const Value& other) = default;
  Value& operator=(Value&& other) noexcept = default;

  ~Value() = default;

  void SetType(Type new_type);
  void clear();

  Type type{UNDEFINED};
  bool boolean{false};
  double number{0.0};
  std::string str;
  std::string name;
  std::vector<Value> array;
  Dictionary dict;
  StreamValue stream;

  uint32_t ref_object_number{0};
  uint16_t ref_generation_number{0};
};

// Font types supported in PDF
enum class FontType {
  Type1,
  TrueType,
  MMType1,
  Type3,
  Type0,
  CIDFontType0,
  CIDFontType2
};

// Embedded font file types in FontDescriptor
enum class FontFileType {
  None,        // No embedded font file
  FontFile,    // Type1 font program (PFA/PFB)
  FontFile2,   // TrueType font program
  FontFile3    // CFF font program (Type1C, CIDFontType0C, OpenType)
};

// Color space types
enum class ColorSpaceType {
  DeviceGray,
  DeviceRGB,
  DeviceCMYK,
  CalGray,
  CalRGB,
  Lab,
  ICCBased,
  Indexed,
  Pattern,
  Separation,
  DeviceN,
  CacheARGB
};

// Color space structure
struct ColorSpace {
  ColorSpaceType type;
  std::string name;

  // For Indexed color spaces
  std::unique_ptr<ColorSpace> base_color_space;
  int hival{255};  // Maximum valid index value
  std::vector<uint8_t> lookup_table;
  std::vector<std::string> colorant_names;
  Value tint_function;

  // For CalRGB/CalGray
  std::vector<double> white_point;  // [X Y Z]
  std::vector<double> black_point;  // [X Y Z]
  std::vector<double> gamma;        // [R G B] or [Gray]
  std::vector<double> matrix;       // 3x3 transformation matrix

  // For ICCBased
  int num_components{0};
  std::vector<uint8_t> icc_profile_data;
  // The profile, if colors must be converted by it: not for those near sRGB.
  std::shared_ptr<const color::IccProfileInfo> icc;

  ColorSpace() : type(ColorSpaceType::DeviceGray) {}
  explicit ColorSpace(ColorSpaceType t) : type(t) {}

  ColorSpace(const ColorSpace& other)
      : type(other.type),
        name(other.name),
        hival(other.hival),
        lookup_table(other.lookup_table),
        colorant_names(other.colorant_names),
        tint_function(other.tint_function),
        white_point(other.white_point),
        black_point(other.black_point),
        gamma(other.gamma),
        matrix(other.matrix),
        num_components(other.num_components),
        icc_profile_data(other.icc_profile_data),
        icc(other.icc) {
    if (other.base_color_space) {
      base_color_space.reset(new ColorSpace(*other.base_color_space));
    }
  }

  ColorSpace& operator=(const ColorSpace& other) {
    if (this != &other) {
      type = other.type;
      name = other.name;
      if (other.base_color_space) {
        base_color_space.reset(new ColorSpace(*other.base_color_space));
      } else {
        base_color_space.reset();
      }
      hival = other.hival;
      lookup_table = other.lookup_table;
      colorant_names = other.colorant_names;
      tint_function = other.tint_function;
      white_point = other.white_point;
      black_point = other.black_point;
      gamma = other.gamma;
      matrix = other.matrix;
      num_components = other.num_components;
      icc_profile_data = other.icc_profile_data;
      icc = other.icc;
    }
    return *this;
  }

  ColorSpace(ColorSpace&& other) noexcept = default;
  ColorSpace& operator=(ColorSpace&& other) noexcept = default;
};

// Image XObject structure
struct ImageXObject {
  // Required entries
  int width{0};
  int height{0};
  int bits_per_component{8};

  // Color space
  ColorSpace color_space;

  // Optional entries
  bool image_mask{false};
  std::vector<double> decode;  // Decode array
  bool interpolate{false};

  // Alternate image for masked images
  Value alternate;

  // Soft mask
  Value soft_mask;

  // /Mask: a stencil, or the range of colors that are not painted
  Value mask;

  // Filter information
  std::string filter;

  // Original encoded bytes from the stream
  std::vector<uint8_t> raw_data;

  // Image data (after applying filters)
  std::vector<uint8_t> data;

  ImageXObject() = default;
  ImageXObject(const ImageXObject& other) = default;
  ImageXObject& operator=(const ImageXObject& other) = default;
  ImageXObject(ImageXObject&& other) noexcept = default;
  ImageXObject& operator=(ImageXObject&& other) noexcept = default;
};

struct ImageParseOptions {
  // Keep a copy of the original encoded stream bytes in ImageXObject::raw_data.
  // Tools that export embedded images need this; renderers usually do not.
  bool keep_raw_data{true};

  // Store decoded image stream bytes in Pdf::decoded_stream_cache. Rendering
  // backends that immediately convert images to their own pixel cache can
  // disable this to avoid retaining a second large copy.
  bool cache_decoded_stream{true};
};

// Forward declarations
struct BaseFont;
struct Type0Font;
struct Type3Font;

// PDF Form field types
enum class FieldType {
  Button,    // Btn
  Text,      // Tx
  Choice,    // Ch
  Signature  // Sig
};

// Text rendering modes
enum class TextRenderingMode {
  Fill = 0,           // Fill text
  Stroke = 1,         // Stroke text
  FillAndStroke = 2,  // Fill then stroke
  Invisible = 3,      // Neither fill nor stroke (invisible)
  FillAndClip = 4,    // Fill and add to clipping path
  StrokeAndClip = 5,  // Stroke and add to clipping path
  FillStrokeAndClip = 6, // Fill, stroke and add to clipping path
  Clip = 7            // Add to clipping path
};

// Text state for content stream processing
struct TextState {
  // Text positioning
  double text_matrix[6] = {1, 0, 0, 1, 0, 0};  // [a b c d e f]
  double line_matrix[6] = {1, 0, 0, 1, 0, 0};
  double text_x = 0.0;
  double text_y = 0.0;

  // Text formatting
  double char_spacing = 0.0;    // Tc
  double word_spacing = 0.0;    // Tw
  double horizontal_scaling = 100.0; // Tz (percentage)
  double leading = 0.0;          // TL
  double font_size = 0.0;        // Tf size
  double text_rise = 0.0;        // Ts
  TextRenderingMode render_mode = TextRenderingMode::Fill; // Tr

  // Current font
  std::string font_name;
  const BaseFont* current_font = nullptr;

  // Text accumulator
  std::string current_text;

  void reset() {
    // Reset to default text state
    std::fill(text_matrix, text_matrix + 6, 0.0);
    text_matrix[0] = text_matrix[3] = 1.0;
    std::copy(text_matrix, text_matrix + 6, line_matrix);
    text_x = text_y = 0.0;
    char_spacing = word_spacing = 0.0;
    horizontal_scaling = 100.0;
    leading = font_size = text_rise = 0.0;
    render_mode = TextRenderingMode::Fill;
    font_name.clear();
    current_font = nullptr;
    current_text.clear();
  }
};

// CMap structure for Type0 fonts
struct CMap {
  std::string name;
  std::string registry;
  std::string ordering;
  int supplement = 0;

  // Code to Unicode mappings
  std::map<uint32_t, uint32_t> code_to_unicode;
  std::map<uint32_t, std::vector<uint32_t>> code_to_unicode_sequence;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> range_mappings;

  uint32_t map_code_to_unicode(uint32_t code) const {
    auto it = code_to_unicode.find(code);
    if (it != code_to_unicode.end()) {
      return it->second;
    }

    // Binary search over sorted range_mappings
    // std::map sorts by (start, end) via default pair ordering
    auto bound = range_mappings.lower_bound({code, 0});
    if (bound != range_mappings.end() && bound->first.first == code) {
      return bound->second;
    }
    if (bound != range_mappings.begin()) {
      --bound;
      if (code >= bound->first.first && code <= bound->first.second) {
        return bound->second + (code - bound->first.first);
      }
    }

    return code; // Return as-is if no mapping found
  }
};

// Font substitution entry
struct FontSubstitution {
  std::string original_name;
  std::string substitute_name;
  std::string substitute_path;
  bool is_system_font = false;
};

// Annotation types
enum class AnnotationType {
  Text,         // Text annotation (note)
  Link,         // Hyperlink
  FreeText,     // Free text annotation
  Line,         // Line annotation
  Square,       // Square annotation
  Circle,       // Circle annotation
  Polygon,      // Polygon annotation
  PolyLine,     // Polyline annotation
  Highlight,    // Text highlight
  Underline,    // Text underline
  Squiggly,     // Squiggly underline
  StrikeOut,    // Text strikeout
  Stamp,        // Rubber stamp
  Caret,        // Caret annotation
  Ink,          // Freehand drawing
  Popup,        // Popup annotation
  FileAttachment, // File attachment
  Sound,        // Sound annotation
  Movie,        // Movie annotation
  Widget,       // Form field widget
  Screen,       // Screen annotation
  PrinterMark,  // Printer mark
  TrapNet,      // Trap network
  Watermark,    // Watermark
  ThreeD,       // 3D annotation
  Redact        // Redaction annotation
};

// Annotation flags
enum class AnnotationFlags : uint32_t {
  Invisible = 0x0001,      // Annotation is invisible
  Hidden = 0x0002,         // Annotation is hidden
  Print = 0x0004,          // Print annotation
  NoZoom = 0x0008,         // Don't scale annotation
  NoRotate = 0x0010,       // Don't rotate annotation
  NoView = 0x0020,         // Don't display or print
  ReadOnly = 0x0040,       // Don't allow interaction
  Locked = 0x0080,         // Don't allow changes
  ToggleNoView = 0x0100,   // Toggle visibility
  LockedContents = 0x0200  // Don't allow content changes
};

// Annotation border style
struct AnnotationBorder {
  double width = 1.0;
  enum Style {
    Solid,
    Dashed,
    Beveled,
    Inset,
    Underline
  } style = Solid;
  std::vector<double> dash_pattern;

  AnnotationBorder() = default;
};

// Annotation appearance states
enum class AppearanceState {
  Normal,    // N - Normal appearance
  Rollover,  // R - Rollover appearance
  Down       // D - Down (pressed) appearance
};

// Base annotation class
struct Annotation {
  AnnotationType type;
  std::vector<double> rect;  // [x1, y1, x2, y2]
  std::string contents;      // Text content
  std::string name;          // Annotation name (NM)
  std::string modified_date; // Last modified date (M)
  uint32_t flags = 0;        // Annotation flags (F)

  // Appearance
  Dictionary appearance_streams;  // AP dictionary
  AppearanceState current_state = AppearanceState::Normal;

  // Visual properties
  std::vector<double> color;     // C - Color
  AnnotationBorder border;        // Border or BS

  // Page reference
  uint32_t page_ref = 0;

  uint32_t object_number = 0;  // Its own, 0 if it is not an indirect object
  Value oc;                    // OC - the layer that it is on

  virtual ~Annotation() = default;

  Annotation() : type(AnnotationType::Text) {}
  explicit Annotation(AnnotationType t) : type(t) {}
};

// Text annotation (sticky note)
struct TextAnnotation : public Annotation {
  std::string state;      // State (e.g., "Marked", "Unmarked")
  std::string state_model; // State model (e.g., "Review")
  std::string icon;       // Icon name (e.g., "Comment", "Note")
  bool open = false;      // Initially open

  TextAnnotation() : Annotation(AnnotationType::Text) {
    icon = "Note";
  }
};

// Link annotation
struct LinkAnnotation : public Annotation {
  enum ActionType {
    GoTo,        // Go to destination in document
    GoToR,       // Go to destination in another document
    Launch,      // Launch application
    URI,         // Open URI
    Named,       // Execute named action
    JavaScript   // Execute JavaScript
  };

  ActionType action_type = GoTo;
  std::string uri;           // For URI actions
  Dictionary destination;    // For GoTo actions
  std::vector<double> border_style;  // Link border

  LinkAnnotation() : Annotation(AnnotationType::Link) {}
};

// Highlight/markup annotation
struct MarkupAnnotation : public Annotation {
  std::vector<std::vector<double>> quad_points;  // QuadPoints for text region
  std::string subject;
  std::string title;     // T - Title (author)
  double opacity = 1.0;  // CA - Opacity

  MarkupAnnotation(AnnotationType t) : Annotation(t) {}
};

// Free text annotation
struct FreeTextAnnotation : public Annotation {
  std::string default_appearance;  // DA - Default appearance string
  int quadding = 0;                // Q - Justification (0=left, 1=center, 2=right)
  std::string default_style;       // DS - Default style string
  std::vector<double> callout_line; // CL - Callout line

  FreeTextAnnotation() : Annotation(AnnotationType::FreeText) {}
};

// Redaction annotation
struct RedactionAnnotation {
  std::vector<double> rect;           // Annotation rectangle
  std::vector<std::vector<double>> quad_points;  // Precise redaction areas
  double overlay_color_r{0.0};        // Overlay color (default black)
  double overlay_color_g{0.0};
  double overlay_color_b{0.0};
  bool has_overlay_color{true};
  std::string overlay_text;           // Text to show over redacted area
  std::string overlay_font;           // Font for overlay text
  double overlay_font_size{12.0};
  int repeat{0};                      // Whether to repeat overlay text
  uint32_t object_number{0};          // Source annotation object number
};

// Widget annotation for form fields
struct WidgetAnnotation : public Annotation {
  FieldType field_type;
  std::string field_name;    // T - Field name
  std::string field_value;   // V - Field value
  std::string default_value; // DV - Default value
  uint32_t field_flags = 0;  // Ff - Field flags

  // Appearance characteristics
  Dictionary mk_dict;  // MK - Appearance characteristics

  WidgetAnnotation() : Annotation(AnnotationType::Widget), field_type(FieldType::Text) {}
};

// Form field flags
enum class FormFieldFlags : uint32_t {
  ReadOnly = 0x00000001,
  Required = 0x00000002,
  NoExport = 0x00000004,

  // Text field flags
  Multiline = 0x00001000,
  Password = 0x00002000,
  FileSelect = 0x00100000,
  DoNotSpellCheck = 0x00400000,
  DoNotScroll = 0x00800000,
  Comb = 0x01000000,
  RichText = 0x02000000,

  // Button field flags
  NoToggleToOff = 0x00004000,
  Radio = 0x00008000,
  Pushbutton = 0x00010000,
  RadiosInUnison = 0x02000000,

  // Choice field flags
  Combo = 0x00020000,
  Edit = 0x00040000,
  Sort = 0x00080000,
  MultiSelect = 0x00200000,
  CommitOnSelChange = 0x04000000
};

// Base form field
struct FormField {
  FieldType type;
  std::string partial_name;  // T - Partial field name
  std::string full_name;     // Fully qualified field name
  std::string alternate_name; // TU - User-friendly name
  std::string mapping_name;  // TM - Export mapping name
  uint32_t flags = 0;        // Ff - Field flags

  Value field_value;         // V - Field value
  Value default_value;       // DV - Default value

  // Widget annotations associated with this field
  std::vector<std::unique_ptr<WidgetAnnotation>> widgets;

  // Parent/children relationship
  FormField* parent = nullptr;
  std::vector<std::unique_ptr<FormField>> children;

  virtual ~FormField() = default;
  FormField(FieldType t) : type(t) {}
};

// Text field
struct TextField : public FormField {
  int max_length = 0;        // MaxLen - Maximum length
  std::string default_appearance; // DA - Default appearance
  int quadding = 0;          // Q - Justification

  TextField() : FormField(FieldType::Text) {}
};

// Button field (checkbox, radio, pushbutton)
struct ButtonField : public FormField {
  enum ButtonType {
    PushButton,
    CheckBox,
    RadioButton
  };

  ButtonType button_type;
  std::string normal_caption;  // CA - Normal caption
  std::string rollover_caption; // RC - Rollover caption
  std::string down_caption;     // AC - Down caption

  ButtonField() : FormField(FieldType::Button), button_type(CheckBox) {}
};

// Choice field (listbox, combobox)
struct ChoiceField : public FormField {
  std::vector<std::string> options;     // Opt - Options
  std::vector<int> selected_indices;    // I - Selected indices
  std::vector<std::string> top_index;   // TI - Top visible index

  ChoiceField() : FormField(FieldType::Choice) {}
};

// Signature field data structure
struct SignatureField {
  std::string name;                    // Field name (T)
  FieldType field_type{FieldType::Signature}; // Field type (FT)
  std::vector<double> rect;            // Field rectangle [x1 y1 x2 y2] (Rect)
  uint32_t page_ref{0};                // Page reference (P)
  uint32_t flags{0};                   // Field flags (F)
  
  // Signature-specific data
  Dictionary signature_dict;           // Signature dictionary (V)
  Dictionary lock_dict;                // Signature lock dictionary (Lock)
  std::vector<uint64_t> byte_range;
  std::vector<uint8_t> signature_contents;
  bool byte_range_valid{false};
  bool signature_present{false};
  std::string digest_algorithm;
  std::vector<uint8_t> signed_data_digest;
  
  // Signature validation info
  bool is_signed{false};
  std::string signing_reason;
  std::string signing_location;
  std::string signing_contact_info;
  std::string signing_date;

  // MDP (Modification Detection and Prevention) / Certification signature
  bool is_certification_signature{false};  // True if this is a DocMDP/certification signature
  int mdp_permissions{0};                  // DocMDP permissions: 1=no changes, 2=form fill+sign, 3=+annotations
  std::string transform_method;            // TransformMethod: DocMDP, UR, FieldMDP
  std::vector<std::string> locked_fields;  // Fields locked by FieldMDP
  std::string subfilter;                   // SubFilter: adbe.pkcs7.detached, adbe.pkcs7.sha1, ETSI.CAdES.detached, etc.
  std::string filter;                      // Filter: Adobe.PPKLite, Entrust.PPKEF, etc.

  // Timestamp information
  bool has_timestamp{false};               // True if signature contains a timestamp
  bool is_document_timestamp{false};       // True if this is a document timestamp signature (ETSI.RFC3161)
  std::string timestamp_date;              // Timestamp date/time if available
  std::string timestamp_authority;         // TSA (Time Stamp Authority) name if available
  std::string timestamp_hash_algorithm;    // Hash algorithm used for timestamp (SHA256, SHA384, SHA512)
  std::vector<uint8_t> timestamp_token;    // Raw RFC 3161 timestamp token

  SignatureField() = default;
};

// Result of digital signature validation
struct SignatureValidationResult {
  bool success{false};            // Overall validation succeeded
  bool integrity_valid{false};    // ByteRange hash matches digest in PKCS#7
  bool signature_valid{false};    // PKCS#7 structure is well-formed (RSA not verified)
  std::string signer_name;        // Common name from signer certificate
  std::string signing_time;       // Signing time from authenticated attributes
  std::string digest_algorithm;   // e.g., "SHA-256", "SHA-1"
  std::string error;              // Error message if validation failed
};

// Per-revision information for incremental-update PDFs.
struct RevisionHistoryEntry {
  size_t revision_number{0};
  size_t start_offset{0};
  size_t end_offset{0};
  size_t size_bytes{0};
  std::string md5_hash;
  std::string sha256_hash;

  size_t xref_offset{0};
  size_t prev_xref_offset{0};

  std::vector<uint32_t> added_objects;
  std::vector<uint32_t> modified_objects;
  std::vector<uint32_t> deleted_objects;

  std::string associated_signature;
  std::string signer_name;
  std::string signing_time;
  bool modified_after_signature{false};

  bool has_docmdp{false};
  int mdp_permissions{0};
  bool docmdp_allowed{true};
  std::string docmdp_status;
  std::vector<std::string> docmdp_violations;
};

struct RevisionHistory {
  std::vector<RevisionHistoryEntry> revisions;
  std::string current_md5;
  std::string current_sha256;
};

// Font descriptor containing metrics and font file data
struct FontDescriptor {
  std::string font_name;
  std::string font_family;
  FontType font_type{FontType::Type1};

  // Font metrics
  double ascent{0.0};
  double descent{0.0};
  double leading{0.0};
  double cap_height{0.0};
  double x_height{0.0};
  double stem_v{0.0};
  std::vector<double> font_bbox;
  int flags{0};
  double italic_angle{0.0};

  // Embedded font file data
  Value font_file;  // Can be FontFile, FontFile2, or FontFile3
  FontFileType font_file_type{FontFileType::None};  // Which type of embedded font
  uint32_t font_file_length{0};

  ~FontDescriptor() = default;
};

// Base font class for all font types
// Runtime kind tag for BaseFont-derived types. Needed in place of typeid /
// dynamic_cast so the library can be compiled with -fno-rtti.
enum class FontKind {
  Simple,  // Type1 / TrueType / MMType1 — the plain BaseFont
  Type0,   // composite CID font
  Type3    // user-defined glyph font
};

struct BaseFont {
  std::string subtype;                  // Font type (Type1, TrueType, etc.)
  std::string base_font;                // PostScript name of the font
  std::string encoding;                 // Font encoding
  FontDescriptor* descriptor{nullptr};  // Optional font descriptor
  CMap to_unicode_cmap;
  std::map<uint32_t, std::string> encoding_differences;  // Custom code->glyph overrides

  // Font widths
  std::vector<int> widths;
  int first_char{0};
  int last_char{0};

  // Runtime kind tag. Set by derived-class constructors. Use the as_*_font()
  // helpers below to downcast safely without dynamic_cast.
  virtual FontKind kind() const { return FontKind::Simple; }

  virtual ~BaseFont() {
    if (descriptor) {
      delete descriptor;
      descriptor = nullptr;
    }
  }
};

// Type0 (CID) font structure
class CompositeEncoding;  // composite-text.hh

struct Type0Font : public BaseFont {
  FontKind kind() const override { return FontKind::Type0; }

  std::string registry;
  std::string ordering;
  int supplement = 0;

  // CMap for character encoding
  CMap encoding_cmap;
  // The same with codes of any length, or null if it is not known: then codes
  // have two bytes and are the CIDs.
  std::shared_ptr<const CompositeEncoding> composite;

  int default_width{1000};
  std::map<uint32_t, int> cid_widths;

  // Vertical metrics (for vertical writing mode)
  // DW2: [v_y, w1_y] - default vertical origin Y and advance width
  //   v_y: vertical origin Y relative to horizontal origin (default 880)
  //   w1_y: vertical advance width (default -1000)
  double default_v_y{880.0};
  double default_w1_y{-1000.0};

  // W2: vertical metrics per CID
  // Key: CID, Value: [w1_y, v_x, v_y] (vertical advance, origin x, origin y)
  struct VerticalMetrics {
    double w1_y{-1000.0};  // Vertical advance width
    double v_x{0.0};       // Vertical origin X (relative to horizontal origin)
    double v_y{880.0};     // Vertical origin Y (relative to horizontal origin)
  };
  std::map<uint32_t, VerticalMetrics> cid_vertical_metrics;

  // Pre-computed flags to avoid runtime string matching in render loop
  bool is_two_byte_cid{false};  // true for Identity-H/V, UniJIS*, UniGB*, etc.
  bool is_vertical{false};      // true for CMap names ending in "-V"

  // Whether the font has vertical metrics defined
  bool has_vertical_metrics{false};

  // CIDToGIDMap for glyph mapping
  std::vector<uint16_t> cid_to_gid_map;

  // Descendant font (CIDFontType0 or CIDFontType2)
  std::unique_ptr<BaseFont> descendant_font;

  Type0Font() {
    subtype = "Type0";
  }
};

// Type3 font structure
struct Type3Font : public BaseFont {
  FontKind kind() const override { return FontKind::Type3; }

  std::vector<double> font_bbox;
  std::vector<double> font_matrix = {0.001, 0, 0, 0.001, 0, 0};

  // CharProcs dictionary containing glyph procedures
  Dictionary char_procs;

  // Resources for glyph procedures
  Dictionary resources;

  Type3Font() {
    subtype = "Type3";
  }
};

// Safe downcasts that replace dynamic_cast<...>(base_font). The runtime
// `kind()` tag lets us static_cast without RTTI. Return nullptr when the
// input is null or the kind does not match, matching dynamic_cast semantics.
inline const Type0Font* as_type0_font(const BaseFont* f) {
  return (f && f->kind() == FontKind::Type0)
             ? static_cast<const Type0Font*>(f)
             : nullptr;
}
inline Type0Font* as_type0_font(BaseFont* f) {
  return (f && f->kind() == FontKind::Type0) ? static_cast<Type0Font*>(f)
                                              : nullptr;
}
inline const Type3Font* as_type3_font(const BaseFont* f) {
  return (f && f->kind() == FontKind::Type3)
             ? static_cast<const Type3Font*>(f)
             : nullptr;
}
inline Type3Font* as_type3_font(BaseFont* f) {
  return (f && f->kind() == FontKind::Type3) ? static_cast<Type3Font*>(f)
                                              : nullptr;
}

/// Error classification for parse/decode operations
enum class ErrorKind {
  None,        /// No error
  Malformed,   /// Input data is structurally invalid
  Unsupported, /// Valid PDF but uses unsupported features
  Encrypted,   /// PDF is encrypted and password not provided/incorrect
  IOError,     /// Data access or memory error
  Internal     /// Internal library error (bug)
};

/// PDF/A validation violation
struct PdfAViolation {
  enum class Rule {
    MissingXMPMetadata,
    MissingOutputIntent,
    FontNotEmbedded,
    TransparencyUsed,        // PDF/A-1 forbids transparency
    MissingDocumentInfo,
    EncryptionPresent,       // PDF/A forbids standard encryption
    InvalidColorSpace,       // DeviceCMYK without OutputIntent
  };
  Rule rule;
  std::string message;
  std::string detail;        // e.g., font name, page number
};

/// PDF/A validation result
struct PdfAValidationResult {
  bool valid{false};
  std::string claimed_level;  // e.g., "PDF/A-1b"
  std::vector<PdfAViolation> violations;
};

/// Result of a PDF parse operation
struct ParseResult {
  bool success{false};
  std::string error;
  ErrorKind kind{ErrorKind::None};

  /// Implicit conversion to bool for backward compatibility
  operator bool() const { return success; }

  static ParseResult Ok() {
    ParseResult r;
    r.success = true;
    return r;
  }
  static ParseResult Fail(ErrorKind k, const std::string& msg) {
    ParseResult r;
    r.kind = k;
    r.error = msg;
    return r;
  }
};

// Result types declared before they are used
struct DecodedStream {
  std::vector<uint8_t> data;
  bool success{false};
  std::string error;
  ErrorKind kind{ErrorKind::None};

  // Image metadata (for image decoders like JBIG2, JPX)
  int width{0};
  int height{0};
  int bits_per_component{0};
};

struct ResolvedObject {
  bool success{false};
  std::string error;
  ErrorKind kind{ErrorKind::None};
  Value value;

  ResolvedObject() = default;

  // Implement move operations
  ResolvedObject(ResolvedObject&& other) noexcept
      : success(other.success),
        error(std::move(other.error)),
        kind(other.kind),
        value(std::move(other.value)) {
    other.success = false;
  }

  ResolvedObject& operator=(ResolvedObject&& other) noexcept {
    if (this != &other) {
      success = other.success;
      error = std::move(other.error);
      kind = other.kind;
      value = std::move(other.value);
      other.success = false;
    }
    return *this;
  }

  // Delete copy operations
  ResolvedObject(const ResolvedObject&) = delete;
  ResolvedObject& operator=(const ResolvedObject&) = delete;
};

struct Pdf;   // Forward declare
struct Page;  // Forward declare

struct PageContent {
  std::vector<uint8_t> data;
  bool success{false};
  std::string error;
};

// Action types for document/page actions (forward-declared before Page)
enum class ActionType {
  None,
  GoTo,        // Go to destination in this document
  GoToR,       // Go to destination in another document
  Launch,      // Launch application
  URI,         // Open URI
  Named,       // Execute named action (NextPage, PrevPage, FirstPage, LastPage)
  JavaScript   // Execute JavaScript
};

// PDF Action (for /OpenAction, /AA, link annotations, etc.)
struct Action {
  ActionType type{ActionType::None};
  std::string uri;                     // For URI actions
  std::string named_action;            // For Named actions
  std::string javascript;              // For JavaScript actions
  std::string file;                    // For GoToR/Launch
  uint32_t dest_page{0};               // For GoTo actions
  std::vector<double> dest_position;   // For GoTo actions [x, y, zoom, ...]
  std::string dest_fit_type;           // Fit, FitH, FitV, etc.

  bool has_action() const { return type != ActionType::None; }
};

// Additional actions dictionary (/AA)
struct AdditionalActions {
  Action on_open;      // O - Action on page open
  Action on_close;     // C - Action on page close
  Action on_visible;   // PV - Action when page becomes visible
  Action on_invisible; // PI - Action when page becomes invisible

  // Document-level additional actions
  Action will_close;   // WC - Before closing document
  Action will_save;    // WS - Before saving document
  Action did_save;     // DS - After saving document
  Action will_print;   // WP - Before printing
  Action did_print;    // DP - After printing
};

struct Page {
  uint32_t object_number{0};
  uint32_t page_number{0};
  Dictionary resources;
  std::vector<Value> contents;
  std::vector<double> media_box;  // [left, bottom, right, top]
  std::vector<double> crop_box;
  double rotate{0.0};
  mutable std::map<std::string, std::unique_ptr<BaseFont>> fonts;  // Font resources
  mutable bool fonts_loaded{false};  // Lazy font loading flag
  std::vector<std::unique_ptr<Annotation>> annotations;  // Page annotations
  std::vector<RedactionAnnotation> redaction_annotations;  // Redaction annotations
  AdditionalActions additional_actions;  // /AA (page-level)

  PageContent load_contents(const Pdf& pdf) const;
  void ensure_fonts_loaded(const Pdf& pdf) const;  // Lazy font loading
  const BaseFont* get_font(const std::string& name, const Pdf& pdf) const;
};

// Phase 4: Document Structure

// Outline (Bookmarks) structures
enum class OutlineAction {
  GoTo,     // Go to page
  GoToR,    // Go to remote document
  URI,      // Open URI
  Launch    // Launch application
};

struct OutlineItem {
  std::string title;                       // Bookmark title
  std::vector<std::unique_ptr<OutlineItem>> children;  // Child bookmarks

  // Destination
  OutlineAction action_type = OutlineAction::GoTo;
  uint32_t dest_page = 0;                 // For GoTo action
  std::vector<double> dest_position;      // [x, y, zoom] or other parameters
  std::string uri;                        // For URI action
  std::string file;                       // For GoToR/Launch actions

  // Appearance
  std::vector<double> color;              // RGB color (0-1)
  bool italic = false;                    // Text style flags
  bool bold = false;

  // Set on the top-level items after the first. DocumentCatalog::outline_root
  // is the first top-level item and lists those among its children.
  bool top_level_sibling = false;

  // State
  bool open = true;                       // Whether children are visible
  int count = 0;                          // Number of visible descendants
};

// Page labels for custom page numbering
enum class PageLabelStyle {
  None,           // No style
  DecimalArabic,  // 1, 2, 3...
  UppercaseRoman, // I, II, III...
  LowercaseRoman, // i, ii, iii...
  UppercaseLetters, // A, B, C...
  LowercaseLetters  // a, b, c...
};

struct PageLabel {
  PageLabelStyle style = PageLabelStyle::DecimalArabic;
  std::string prefix;    // Label prefix
  uint32_t start_value = 1;  // Starting value for numbering
};

struct PageLabels {
  std::map<uint32_t, PageLabel> labels;  // Page index -> label definition

  std::string get_label(uint32_t page_index) const;
};

// Named destinations
struct NamedDestination {
  std::string name;
  uint32_t page_number = 0;
  std::vector<double> position;  // [x, y, zoom] or other view parameters
  std::string fit_type;  // Fit, FitH, FitV, FitR, etc.
};

// Document information dictionary
struct DocumentInfo {
  std::string title;
  std::string author;
  std::string subject;
  std::string keywords;
  std::string creator;     // Application that created the original document
  std::string producer;    // PDF producer
  std::string creation_date;   // D:YYYYMMDDHHmmSSOHH'mm
  std::string mod_date;        // Modification date
  std::string trapped;         // Trapping state: True, False, Unknown

  // Custom metadata fields
  std::map<std::string, std::string> custom;
};

// XMP metadata
struct XMPMetadata {
  std::string raw_xml;  // Raw XMP XML data

  // Common extracted fields
  std::string dc_title;
  std::string dc_creator;
  std::string dc_description;
  std::vector<std::string> dc_subject;  // Keywords
  std::string xmp_create_date;
  std::string xmp_modify_date;
  std::string xmp_metadata_date;
  std::string pdf_producer;
  std::string pdf_version;
  std::string xmp_creator_tool;        // xmp:CreatorTool
  std::string xmpmm_document_id;       // xmpMM:DocumentID
  std::string xmpmm_instance_id;       // xmpMM:InstanceID

  // PDF/A identification (from pdfaid namespace)
  int pdfa_part{0};                  // pdfaid:part (1, 2, 3, 4)
  std::string pdfa_conformance;      // pdfaid:conformance ("A", "B", "U")

  // PDF/A helpers
  bool is_pdfa() const { return pdfa_part > 0; }
  std::string pdfa_level() const {
    if (pdfa_part <= 0) return "";
    std::string level = "PDF/A-" + std::to_string(pdfa_part);
    if (!pdfa_conformance.empty()) level += pdfa_conformance;
    return level;
  }

  bool parse_xml(const std::string& xml);
};

// Output intent information (from /OutputIntents array in catalog)
struct OutputIntentInfo {
  std::string subtype;                // /S - e.g., "GTS_PDFA1"
  std::string output_condition;       // /OutputCondition
  std::string output_condition_id;    // /OutputConditionIdentifier
  std::string registry_name;          // /RegistryName
  std::string info;                   // /Info
  std::vector<uint8_t> dest_output_profile;  // /DestOutputProfile ICC data
};

// Forward declarations
struct StructureTreeRoot;

// Phase 5: Security and Encryption

enum class EncryptionAlgorithm {
  None,
  RC4_40,      // PDF 1.1 - RC4 with 40-bit key
  RC4_128,     // PDF 1.4 - RC4 with 128-bit key
  AES_128,     // PDF 1.6 - AES with 128-bit key
  AES_256,     // PDF 1.7 ext 3 - AES with 256-bit key
};

enum class PermissionFlags : uint32_t {
  PrintDocument = 0x00000004,        // Bit 3
  ModifyDocument = 0x00000008,       // Bit 4
  ExtractContent = 0x00000010,       // Bit 5
  AddAnnotations = 0x00000020,       // Bit 6
  FillForms = 0x00000100,            // Bit 9
  ExtractForAccessibility = 0x00000200, // Bit 10
  AssembleDocument = 0x00000400,     // Bit 11
  PrintHighQuality = 0x00000800      // Bit 12
};

// Crypt filter entry from CF dictionary
struct CryptFilterEntry {
  std::string name;             // Filter name (e.g., "StdCF")
  std::string cfm;              // Crypt filter method: "None", "V2" (RC4), "AESV2", "AESV3"
  int length{0};                // Key length in bytes (0 = use default from encrypt dict)
  std::string auth_event;       // "DocOpen" or "EFOpen"
};

struct EncryptionDictionary {
  std::string filter;           // Security handler name (usually "Standard")
  int v = 0;                    // Encryption algorithm version (1-5)
  int length = 40;              // Key length in bits
  int r = 2;                    // Revision number
  std::string o;                // Owner password hash (32 bytes)
  std::string u;                // User password hash (32 bytes)
  uint32_t p = 0;              // Permission flags
  bool encrypt_metadata = true; // Whether to encrypt metadata

  // For AES encryption (V=4)
  std::string cf;               // Crypt filter
  std::string stm_f;            // Stream filter name
  std::string str_f;            // String filter name

  // Parsed crypt filter entries from CF dictionary
  std::map<std::string, CryptFilterEntry> crypt_filters;

  // For AES-256 (V=5)
  std::string oe;               // Owner encryption key
  std::string ue;               // User encryption key
  std::string perms;            // Encrypted permissions
};

struct SecurityHandler {
  EncryptionAlgorithm algorithm = EncryptionAlgorithm::None;
  EncryptionDictionary encrypt_dict;
  std::vector<uint8_t> encryption_key;
  std::string file_id;  // First element of trailer ID array
  bool authenticated = false;
  bool is_owner = false;

  // Password processing
  bool authenticate_user_password(const std::string& password);
  bool authenticate_owner_password(const std::string& password);

  // Encryption/decryption
  std::vector<uint8_t> decrypt_string(const std::string& str, uint32_t obj_num, uint16_t gen_num,
                                       const std::string& crypt_filter_name = "") const;
  std::vector<uint8_t> decrypt_stream(const std::vector<uint8_t>& data, uint32_t obj_num, uint16_t gen_num,
                                       const std::string& crypt_filter_name = "") const;
  std::vector<uint8_t> encrypt_string(const std::string& str, uint32_t obj_num, uint16_t gen_num);
  std::vector<uint8_t> encrypt_stream(const std::vector<uint8_t>& data, uint32_t obj_num, uint16_t gen_num);

  // Key generation
  void compute_encryption_key(const std::string& password, bool is_owner_password);
  std::vector<uint8_t> compute_object_key(uint32_t obj_num, uint16_t gen_num,
                                          EncryptionAlgorithm algo) const;

  // The cipher a crypt filter stands for; None for /Identity. An empty or
  // unknown name gives the document's own algorithm.
  EncryptionAlgorithm filter_algorithm(const std::string& name) const;
};

// PDF password padding
extern const uint8_t PDF_PADDING[32];

// Security helper functions
EncryptionDictionary parse_encryption_dictionary(const Pdf& pdf, const Dictionary& encrypt_dict);
SecurityHandler create_security_handler(const Pdf& pdf);
std::vector<uint8_t> pad_password(const std::string& password);
std::vector<uint8_t> compute_owner_key(const std::string& owner_password, const std::string& user_password, int key_length, int revision);
std::vector<uint8_t> compute_user_key(const std::string& user_password, const std::vector<uint8_t>& owner_key, uint32_t permissions, const std::string& file_id, int key_length, int revision, bool encrypt_metadata = true);
bool verify_user_password(const std::string& password, const EncryptionDictionary& encrypt_dict, const std::string& file_id);
bool verify_owner_password(const std::string& password, const EncryptionDictionary& encrypt_dict, const std::string& file_id);

// Optional Content Groups (Layers) support
struct OptionalContentGroup {
  uint32_t object_number{0};
  uint32_t generation_number{0};
  std::string name;           // Layer name displayed to users
  std::string intent;         // "View" or "Design"
  bool visible{true};         // Current visibility state
  bool locked{false};         // Whether user can change visibility
  int creator_order{-1};      // Order in creator-defined list

  // Usage dictionary fields
  bool print_never{false};    // Don't print this layer
  bool view_never{false};     // Don't view this layer
  std::string language;       // Language preference
};

// Optional Content Membership Dictionary (combines OCGs)
struct OptionalContentMembership {
  enum class VisibilityPolicy {
    AllOn,    // All listed OCGs must be ON
    AnyOn,    // Any listed OCG must be ON
    AllOff,   // All listed OCGs must be OFF
    AnyOff    // Any listed OCG must be OFF
  };

  std::vector<uint32_t> ocg_refs;  // Object numbers of referenced OCGs
  VisibilityPolicy policy{VisibilityPolicy::AnyOn};
  std::vector<uint32_t> ve_ocgs;   // Visibility expression OCGs (advanced)
};

// Optional Content Properties (document-level OCG configuration)
struct OptionalContentProperties {
  std::vector<OptionalContentGroup> ocgs;  // All OCGs in the document
  std::vector<uint32_t> on_list;           // OCGs that are ON by default
  std::vector<uint32_t> off_list;          // OCGs that are OFF by default
  std::string base_state;                  // "ON", "OFF", or "Unchanged"
  std::vector<std::string> intent;         // Active intents

  // Order array - defines how layers appear in UI (can be hierarchical)
  // Simplified as flat list of OCG references for now
  std::vector<uint32_t> order;

  // Locked layers that user cannot toggle
  std::vector<uint32_t> locked;

  // Helper methods
  bool is_ocg_visible(uint32_t obj_num) const;
  const OptionalContentGroup* find_ocg(uint32_t obj_num) const;
  void set_ocg_visibility(uint32_t obj_num, bool visible);
};

struct DocumentCatalog {
  uint32_t object_number{0};
  uint32_t pages_count{0};
  std::vector<Page> pages;
  std::string version;
  Dictionary names;
  Dictionary outlines;
  Dictionary acro_form;
  std::vector<SignatureField> signature_fields;  // Parsed signature fields
  std::vector<std::unique_ptr<FormField>> form_fields;  // All form fields

  // Phase 4 features
  std::unique_ptr<OutlineItem> outline_root;  // Document outline (bookmarks)
  PageLabels page_labels;                      // Custom page numbering
  std::map<std::string, NamedDestination> named_destinations;  // Named destinations
  DocumentInfo document_info;                  // Document information
  XMPMetadata xmp_metadata;                   // XMP metadata

  // Phase 6.3: Tagged PDF
  Dictionary mark_info;                       // MarkInfo dictionary for tagged PDFs
  std::unique_ptr<StructureTreeRoot> structure_tree;  // Structure tree for tagged PDFs

  // Optional Content Groups (Layers)
  OptionalContentProperties ocg_properties;

  // Output intents (PDF/A, PDF/X)
  std::vector<OutputIntentInfo> output_intents;

  // Document actions
  Action open_action;                    // /OpenAction
  AdditionalActions additional_actions;  // /AA (document-level)
};

// Linearization parameters (PDF 1.2+, "fast web view")
struct LinearizationParams {
  bool is_linearized{false};
  double version{1.0};       // Linearization version (e.g. 1.0)
  uint64_t file_length{0};   // /L - File length
  uint32_t first_page_obj{0}; // /O - Object number of first page's page object
  uint64_t first_page_end{0}; // /E - Offset of end of first page
  uint32_t num_pages{0};      // /N - Number of pages
  uint64_t xref_offset{0};    // /T - Offset of main xref (in non-linearized part)
  // Hint table offsets: /H array [offset length]
  uint64_t hint_offset{0};
  uint64_t hint_length{0};
  // Optional second hint table entry
  uint64_t hint_offset2{0};
  uint64_t hint_length2{0};
};

// Now we can define Pdf after its dependencies
// Another one each time.
uint64_t next_cache_id();

struct Pdf {
  // Tells the documents apart in caches that they share.
  uint64_t cache_id{next_cache_id()};

  int version_major{1};
  int version_minor{5};

  uint32_t size{0};
  uint32_t root{0};
  uint32_t info{0};
  std::string id;
  uint32_t encrypt{0};
  // The user or owner password (UTF-8), for a document that does not open with
  // an empty one. Set it before parsing.
  std::string password;
  uint32_t prev{0};
  Dictionary trailer;

  std::vector<XRefSection> xref_sections;

  const uint8_t* data{nullptr};
  size_t data_size{0};
  bool swap_endian{false};

  DocumentCatalog catalog;
  SecurityHandler security;
  LinearizationParams linearization;
  mutable std::mutex cache_mutex;
  mutable std::map<uint64_t, Value> object_cache;
  mutable std::unordered_map<uint64_t, uint64_t> object_offsets;
  mutable bool object_offsets_built{false};
  mutable bool object_offsets_failed{false};
  mutable std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> object_stream_entries;
  mutable std::unordered_map<uint32_t, std::vector<uint8_t>> object_stream_cache;
  mutable std::deque<uint32_t> object_stream_cache_order;
  static const size_t kDefaultObjectStreamCacheCapacity = 32;
  mutable size_t object_stream_cache_capacity{kDefaultObjectStreamCacheCapacity};

  // Decoded stream cache (LRU) - caches decoded stream data
  // Key format: (obj_num << 32) | (gen_num << 16) | flags
  // where flags encode image dimensions if applicable
  struct DecodedStreamCacheEntry {
    std::vector<uint8_t> data;
    int width{0};
    int height{0};
    int bits_per_component{0};
    bool success{false};
    std::string error;
  };
  mutable std::unordered_map<uint64_t, DecodedStreamCacheEntry> decoded_stream_cache;
  mutable std::deque<uint64_t> decoded_stream_cache_order;
  static const size_t kDefaultDecodedStreamCacheCapacity = 64;
  mutable size_t decoded_stream_cache_capacity{kDefaultDecodedStreamCacheCapacity};

  void set_decoded_stream_cache_capacity(size_t capacity) const;
  void clear_decoded_stream_cache() const;

  // Error state for bool-returning APIs (set on failure, cleared on success)
  mutable std::string last_error;
  mutable ErrorKind last_error_kind{ErrorKind::None};

  /// Get the last error message (empty if last operation succeeded)
  const std::string& get_last_error() const { return last_error; }
  /// Get the last error kind (None if last operation succeeded)
  ErrorKind get_last_error_kind() const { return last_error_kind; }
  /// Clear error state
  void clear_error() const { last_error.clear(); last_error_kind = ErrorKind::None; }

  // Lazy loading state flags
  mutable bool pages_loaded{false};
  mutable bool acro_form_loaded{false};
  mutable bool outline_loaded{false};
  mutable bool page_labels_loaded{false};
  mutable bool named_destinations_loaded{false};
  mutable bool document_info_loaded{false};
  mutable bool xmp_metadata_loaded{false};
  mutable bool optional_content_loaded{false};

  bool load_document_structure();

  // Lazy loading API - ensure specific parts are loaded
  void ensure_pages_loaded() const;
  void ensure_acro_form_loaded() const;
  void ensure_outline_loaded() const;
  void ensure_page_labels_loaded() const;
  void ensure_named_destinations_loaded() const;
  void ensure_metadata_loaded() const;
  void ensure_optional_content_loaded() const;
  const Page* get_page(uint32_t page_number) const;
  ResolvedObject load_object(uint32_t obj_num, uint16_t gen_num) const;
  bool build_object_offset_cache() const;
  bool load_object_from_stream(uint32_t object_number, uint16_t generation,
                               uint32_t stream_object_number, uint32_t index,
                               Value* out_value) const;

  void set_object_stream_cache_capacity(size_t capacity) const;

  static std::unique_ptr<BaseFont> parse_font(const Pdf& pdf,
                                              const Value& font_val);
  static std::unique_ptr<FontDescriptor> parse_font_descriptor(
      const Pdf& pdf, const Value& font_dict);
  static bool parse_font_resources(const Pdf& pdf, Page& page,
                                   const Dictionary& resources);
  
  // Signature field parsing functions
  bool parse_signature_fields();
  static bool parse_acro_form_fields(const Pdf& pdf, const Dictionary& acro_form,
                                     std::vector<SignatureField>& signature_fields);
  static SignatureField parse_signature_field(const Pdf& pdf, const Dictionary& field_dict);

 private:
  void set_error(ErrorKind kind, const std::string& msg) const {
    last_error_kind = kind;
    last_error = msg;
  }
  bool parse_font_resources(Page& page, const Dictionary& resources) const;
  std::unique_ptr<BaseFont> parse_font(const Value& font_val) const;
  std::unique_ptr<FontDescriptor> parse_font_descriptor(const Value& font_dict) const;
};

class Parser;

// Function declarations
bool parse_from_memory(const uint8_t* addr, const size_t size, Pdf* out_pdf);
bool parse_from_memory(const uint8_t* addr, const size_t size, Pdf* out_pdf,
                       const ParseOptions& options);
ParseResult parse_pdf(const uint8_t* addr, size_t size, Pdf* out_pdf);
ParseResult parse_pdf(const uint8_t* addr, size_t size, Pdf* out_pdf,
                      const ParseOptions& options);
bool repair_xref(const uint8_t* data, size_t size, Pdf* out_pdf);
bool recover_stream_length(const uint8_t* data, size_t size, size_t stream_start,
                           size_t* out_length);
ResolvedObject resolve_reference(const Pdf& pdf, uint32_t obj_num,
                                 uint16_t gen_num);
bool parse_indirect_object(StreamReader& sr, Parser& parser, Value* out_value);
DecodedStream decode_stream(const Pdf& pdf, const Value& stream_obj);

// The stream's data as stored, decrypted but with its filters still applied.
// `obj_num` 0 means the object the stream was loaded from.
std::vector<uint8_t> decrypt_stream_data(const Pdf& pdf, const Value& stream_obj,
                                         uint32_t obj_num = 0,
                                         uint16_t gen_num = 0);
DecodedStream decode_stream(const Pdf& pdf, const Value& stream_obj,
                           uint32_t obj_num, uint16_t gen_num);
DecodedStream decode_stream(const Pdf& pdf, const Value& stream_obj,
                           uint32_t obj_num, uint16_t gen_num,
                           int image_width, int image_height,
                           bool cache_result = true);

// Add parse_string function declaration
bool parse_string(StreamReader& sr, Parser& parser, std::string* out_str);

// Whether content that carries the /OC entry @oc (a layer or a membership
// dictionary, usually by reference) is shown.
bool optional_content_visible(const Pdf& pdf, const Value& oc);

// Color space and image parsing functions
ColorSpace parse_color_space(const Pdf& pdf, const Value& cs_value);
ImageXObject parse_image_xobject(const Pdf& pdf, const Value& stream_value,
                                 uint32_t obj_num = 0, uint16_t gen_num = 0);
ImageXObject parse_image_xobject(const Pdf& pdf, const Value& stream_value,
                                 uint32_t obj_num, uint16_t gen_num,
                                 const ImageParseOptions& options);
std::map<std::string, ImageXObject> parse_xobject_resources(const Pdf& pdf, const Dictionary& resources);

// Text extraction functions
std::string extract_text_from_page(const Pdf& pdf, const Page& page);

// Text search result
struct TextSearchResult {
  uint32_t page_number{0};
  size_t char_index{0};      // Index of first matching character in text
  size_t length{0};          // Length of match
  double x{0.0}, y{0.0};    // Position of first character
  double width{0.0}, height{0.0};  // Bounding box of match
  std::vector<TextQuad> quads; // Per-line/per-column highlight geometry
  std::string context;       // Surrounding text context
  double score{1.0};         // 1.0 for exact match, lower for fuzzy
  bool fuzzy{false};         // Whether this result came from approximate match
  TextWritingMode writing_mode{TextWritingMode::Horizontal};
};

// Search text across all pages
std::vector<TextSearchResult> search_text(const Pdf& pdf,
                                          const std::string& query,
                                          bool case_sensitive = false,
                                          int max_results = -1);

// Search text on a specific page
std::vector<TextSearchResult> search_text_on_page(const Pdf& pdf,
                                                  const Page& page,
                                                  const std::string& query,
                                                  bool case_sensitive = false);

// Font parsing functions
std::unique_ptr<BaseFont> parse_type0_font(const Pdf& pdf, const Dictionary& font_dict);
std::unique_ptr<BaseFont> parse_type3_font(const Pdf& pdf, const Dictionary& font_dict);

// Annotation and form parsing functions
std::unique_ptr<Annotation> parse_annotation(const Pdf& pdf, const Value& annot_val);
void parse_page_annotations(const Pdf& pdf, Page& page, const Dictionary& page_dict);
std::unique_ptr<FormField> parse_form_field(const Pdf& pdf, const Dictionary& field_dict);
void parse_acro_form(const Pdf& pdf, DocumentCatalog& catalog);
std::string generate_annotation_appearance(const Annotation& annot);

// Phase 3: Form field value manipulation
bool set_text_field_value(TextField* field, const std::string& value);
bool set_button_field_checked(ButtonField* field, bool checked);
bool set_choice_field_selection(ChoiceField* field, const std::vector<int>& indices);

// Field validation
bool validate_field_value(const FormField* field, const Value& value);
std::string get_field_export_value(const FormField* field);

// Find field by name
FormField* find_field_by_name(DocumentCatalog& catalog, const std::string& field_name);

// FDF (Forms Data Format) support
struct FDFField {
  std::string name;
  Value value;
};

struct FDFData {
  std::vector<FDFField> fields;
  std::string pdf_file;  // F - Source PDF file
  std::vector<std::string> field_names;  // Fields - List of field names
};

bool export_form_data_fdf(const Pdf& pdf, const std::string& output_path);
std::string export_form_data_fdf_string(const Pdf& pdf);
bool import_form_data_fdf(Pdf& pdf, const std::string& fdf_path);
bool import_form_data_fdf_string(Pdf& pdf, const std::string& fdf_data);

// Phase 4: Document Structure - Function declarations
std::unique_ptr<OutlineItem> parse_outline_item(const Pdf& pdf, const Dictionary& outline_dict);
void parse_document_outline(const Pdf& pdf, DocumentCatalog& catalog);
void parse_page_labels(const Pdf& pdf, DocumentCatalog& catalog);
void parse_named_destinations(const Pdf& pdf, DocumentCatalog& catalog);
void parse_document_info(const Pdf& pdf, DocumentCatalog& catalog);
void parse_xmp_metadata(const Pdf& pdf, DocumentCatalog& catalog);
void parse_optional_content(const Pdf& pdf, DocumentCatalog& catalog);
void parse_output_intents(const Pdf& pdf, DocumentCatalog& catalog);

/// Validate PDF/A conformance. The PDF must have been parsed and
/// document structure loaded before calling this.
PdfAValidationResult validate_pdfa(const Pdf& pdf);

Action parse_action(const Pdf& pdf, const Dictionary& action_dict);
Action parse_action(const Pdf& pdf, const Value& action_val);
AdditionalActions parse_additional_actions(const Pdf& pdf, const Dictionary& aa_dict);
void parse_document_actions(const Pdf& pdf, DocumentCatalog& catalog);

// Phase 6.2: Advanced Graphics - Transparency and Blending

// Blend modes supported by PDF
enum class BlendMode {
  Normal,
  Multiply,
  Screen,
  Overlay,
  Darken,
  Lighten,
  ColorDodge,
  ColorBurn,
  HardLight,
  SoftLight,
  Difference,
  Exclusion,
  Hue,
  Saturation,
  Color,
  Luminosity
};

// Soft mask types
enum class SoftMaskType {
  None,
  Alpha,      // Use alpha channel
  Luminosity  // Use luminosity
};

// Graphics state parameters
struct ExtendedGraphicsState {
  // Line parameters
  double line_width{1.0};
  int line_cap{0};      // 0=butt, 1=round, 2=square
  int line_join{0};     // 0=miter, 1=round, 2=bevel
  double miter_limit{10.0};
  std::vector<double> dash_pattern;
  double dash_phase{0.0};

  // Transparency parameters
  double ca{1.0};       // Stroking alpha constant
  double CA{1.0};       // Non-stroking alpha constant
  BlendMode blend_mode{BlendMode::Normal};
  bool alpha_is_shape{false};
  bool knockout_group{false};

  // Soft mask
  SoftMaskType soft_mask_type{SoftMaskType::None};
  Dictionary soft_mask_dict;
  Value soft_mask_value;
  Value transfer_function;  // Transfer function for soft mask

  // Rendering intent
  std::string rendering_intent{"RelativeColorimetric"};

  // Overprint control
  bool overprint_stroking{false};
  bool overprint_nonstroking{false};
  int overprint_mode{0};

  // Black generation and undercolor removal
  Value black_generation;
  Value undercolor_removal;

  // Halftone
  Dictionary halftone_dict;

  // Smoothness tolerance
  double smoothness{0.0};
};

// Transparency group attributes
struct TransparencyGroup {
  std::unique_ptr<ColorSpace> color_space;
  bool isolated{false};
  bool knockout{false};
};

// Pattern types
enum class PatternType {
  Tiling = 1,
  Shading = 2
};

// Tiling pattern paint types
enum class TilingPaintType {
  ColoredTiles = 1,
  UncoloredTiles = 2
};

// Tiling pattern structure
struct TilingPattern {
  TilingPaintType paint_type{TilingPaintType::ColoredTiles};
  int tiling_type{1};  // 1=constant, 2=no distortion, 3=constant/faster
  std::vector<double> bbox;  // Pattern bounding box
  double x_step{0.0};
  double y_step{0.0};
  Dictionary resources;
  std::vector<double> matrix{1, 0, 0, 1, 0, 0};  // Pattern matrix
  std::vector<uint8_t> content_stream;  // Pattern drawing instructions
};

// Shading types
enum class ShadingType {
  FunctionBased = 1,
  Axial = 2,
  Radial = 3,
  FreeFormTriangleMesh = 4,
  LatticeFormTriangleMesh = 5,
  CoonsPatchMesh = 6,
  TensorProductPatchMesh = 7
};

// Base shading structure
struct Shading {
  ShadingType type;
  std::unique_ptr<ColorSpace> color_space;
  std::vector<double> bbox;  // Optional bounding box
  std::vector<double> background;  // Optional background color
  bool anti_alias{false};

  // Function-based shading (Type 1)
  std::vector<double> domain{0, 1, 0, 1};
  std::vector<double> matrix{1, 0, 0, 1, 0, 0};
  Value function;  // Color function

  // Axial shading (Type 2)
  std::vector<double> coords;  // [x0, y0, x1, y1]
  std::vector<bool> extend{false, false};

  // Radial shading (Type 3)
  // coords = [x0, y0, r0, x1, y1, r1]

  // Mesh-based shadings (Types 4-7)
  int bits_per_coordinate{0};
  int bits_per_component{0};
  int bits_per_flag{0};
  std::vector<double> decode;
  std::vector<uint8_t> data_stream;
  // The stream that this is the dictionary of.
  Value stream;
};

// Pattern structure
struct Pattern {
  PatternType type;
  std::unique_ptr<TilingPattern> tiling;
  std::unique_ptr<Shading> shading;
  std::vector<double> matrix{1, 0, 0, 1, 0, 0};
};

// Helper functions for graphics state
ExtendedGraphicsState parse_ext_gstate(const Pdf& pdf, const Dictionary& gs_dict);
BlendMode parse_blend_mode(const std::string& mode_name);
std::unique_ptr<Pattern> parse_pattern(const Pdf& pdf, const Dictionary& pattern_dict);

// Overload that takes a Value directly. Resolves references, pulls the
// dictionary from STREAM or DICTIONARY values, and for Tiling patterns also
// decodes the stream body into `pattern->tiling->content_stream`. obj_num/
// gen_num are the resolved object's number/generation (used for decryption
// and cache lookup); pass 0/0 for inline dictionaries with no object id.
std::unique_ptr<Pattern> parse_pattern(const Pdf& pdf, const Value& value,
                                       uint32_t obj_num, uint16_t gen_num);
// @shading is a dictionary, a stream (of a mesh), or a reference to one.
std::unique_ptr<Shading> parse_shading(const Pdf& pdf, const Value& shading);
std::unique_ptr<Shading> parse_shading(const Pdf& pdf, const Dictionary& shading_dict);
TransparencyGroup parse_transparency_group(const Pdf& pdf, const Dictionary& group_dict);

// Phase 6.3: Tagged PDF - Logical Structure

// Standard structure types in tagged PDFs
enum class StructureType {
  // Grouping elements
  Document,
  Part,
  Art,      // Article
  Sect,     // Section
  Div,      // Division
  BlockQuote,
  Caption,
  TOC,      // Table of contents
  TOCI,     // TOC item
  Index,
  NonStruct,
  Private,

  // Block-level structure elements
  H, H1, H2, H3, H4, H5, H6,  // Heading levels
  P,        // Paragraph
  L,        // List
  LI,       // List item
  Lbl,      // List label
  LBody,    // List body

  // Table elements
  Table,
  TR,       // Table row
  TH,       // Table header
  TD,       // Table data cell
  THead,    // Table header group
  TBody,    // Table body group
  TFoot,    // Table footer group

  // Inline-level structure elements
  Span,
  Quote,
  Note,
  Reference,
  BibEntry,  // Bibliography entry
  Code,
  Link,
  Annot,     // Annotation

  // Illustration elements
  Figure,
  Formula,
  Form,

  // Ruby and Warichu elements (Japanese text)
  Ruby,
  RB,        // Ruby base
  RT,        // Ruby text
  RP,        // Ruby punctuation
  Warichu,
  WT,        // Warichu text
  WP,        // Warichu punctuation

  Unknown
};

// Structure element attributes
struct StructureElementAttributes {
  std::string owner{"Layout"};  // Attribute owner (Layout, List, Table, etc.)

  // Layout attributes
  std::string placement;        // Block, Inline, Before, Start, End
  std::string writing_mode;     // LrTb, RlTb, TbRl
  std::string text_align;       // Start, Center, End, Justify
  std::vector<double> bbox;     // Bounding box
  double width{0};
  double height{0};
  double block_align{0};
  double inline_align{0};
  double tbs{0};               // Text baseline shift
  std::string text_decoration_type;  // None, Underline, Overline, LineThrough

  // List attributes
  std::string list_numbering;  // None, Disc, Circle, Square, Decimal, etc.

  // Table attributes
  int row_span{1};
  int col_span{1};
  std::vector<std::string> headers;  // IDs of header cells
  std::string scope;           // Row, Column, Both
  std::string summary;
};

// Marked content identifier
struct MarkedContentID {
  int mcid{-1};                // Marked content identifier
  uint32_t page_ref{0};        // Reference to page object
  uint16_t page_gen{0};
};

// Object reference (for non-content items like images)
struct ObjectReference {
  uint32_t obj_ref{0};
  uint16_t obj_gen{0};
};

// Structure tree element
struct StructureElement {
  StructureType type{StructureType::Unknown};
  std::string type_string;     // Original type name from PDF
  std::string id;              // Element ID
  std::string title;           // T - Title
  std::string lang;            // Lang - Language
  std::string alt_text;        // Alt - Alternative text
  std::string actual_text;     // ActualText - Replacement text
  std::string expansion;       // E - Expanded form of abbreviation

  StructureElementAttributes attributes;

  // Parent and children
  StructureElement* parent{nullptr};
  std::vector<std::unique_ptr<StructureElement>> children;

  // Content items (either marked content or object references)
  std::vector<MarkedContentID> marked_content;
  std::vector<ObjectReference> object_refs;

  // Class attributes
  std::vector<std::string> classes;  // C - Class names
  Dictionary class_attributes;       // A - Attributes from class

  // Associated page
  uint32_t page_ref{0};
  uint16_t page_gen{0};
};

// Role mapping
struct RoleMap {
  std::map<std::string, std::string> mappings;

  std::string get_standard_type(const std::string& custom_type) const {
    auto it = mappings.find(custom_type);
    return (it != mappings.end()) ? it->second : custom_type;
  }
};

// Structure tree root
struct StructureTreeRoot {
  std::unique_ptr<StructureElement> root_element;
  RoleMap role_map;
  std::vector<std::string> class_map;  // Class names
  Dictionary parent_tree;               // Parent tree (number tree)
  std::string id_tree;                  // ID tree name
  Dictionary parent_tree_next_key;     // Next key for parent tree
};

// Marked content properties
struct MarkedContentProperties {
  int mcid{-1};
  std::string tag;
  std::string lang;
  std::string alt_text;
  std::string actual_text;
  std::string expansion;
  Dictionary properties;
};

// Helper functions for tagged PDF
StructureTreeRoot parse_structure_tree(const Pdf& pdf, const Dictionary& struct_tree_dict);
std::unique_ptr<StructureElement> parse_structure_element(const Pdf& pdf, const Value& elem_val);
StructureType parse_structure_type(const std::string& type_name);
StructureElementAttributes parse_structure_attributes(const Pdf& pdf, const Dictionary& attr_dict);
RoleMap parse_role_map(const Dictionary& role_map_dict);
MarkedContentProperties parse_marked_content_props(const Dictionary& props_dict);

// Check if a PDF is tagged
bool is_tagged_pdf(const Pdf& pdf);

// Get structure element for a marked content ID
StructureElement* find_structure_element_by_mcid(StructureElement* root, int mcid, uint32_t page_ref);

// Digital signature validation
// Validates the integrity of a PDF digital signature by checking the ByteRange
// digest against the message digest embedded in the PKCS#7/CMS SignedData
// structure. Does not perform RSA/ECDSA cryptographic verification.
SignatureValidationResult validate_signature(const Pdf& pdf,
                                             const SignatureField& field);

// Detect PDF incremental-update revisions and correlate them with digital
// signatures. DocMDP permission analysis is conservative: disallowed changes
// are reported when an appended revision clearly violates the certification
// signature permissions; otherwise the result is marked allowed or unknown.
RevisionHistory detect_revision_history(const Pdf& pdf);

// Stream filter processing namespace declaration remains the same
namespace filters {

struct DecodeParams {
  // Common parameters
  int predictor{1};
  int colors{1};
  int bits_per_component{8};
  int columns{1};

  // LZWDecode parameters
  bool early_change{true};

  // ASCII85Decode parameters
  bool ascii85_strip_terminator{true};

  // CCITTFaxDecode parameters
  int k{0};                    // Encoding type: <0 = Group 4, 0 = Group 3 1D, >0 = Group 3 2D
  bool end_of_line{false};     // EOL marker present
  bool encoded_byte_align{false}; // Align EOL to byte boundary
  bool end_of_block{true};     // EOFB present at end
  bool black_is_1{false};     // Black pixels are 1 (default: white is 1)
  int rows{0};                 // Number of rows (0 = determine from data)
  int damaged_rows_before_error{0}; // Continue decoding past errors

  // JBIG2Decode parameters
  std::vector<uint8_t> jbig2_globals;  // JBIG2Globals stream data
};

DecodedStream decode_flate(const uint8_t* data, size_t size,
                           const DecodeParams& params);
DecodedStream decode_ascii85(const uint8_t* data, size_t size,
                             const DecodeParams& params);
DecodedStream decode_asciihex(const uint8_t* data, size_t size,
                              const DecodeParams& params);
DecodedStream decode_lzw(const uint8_t* data, size_t size,
                         const DecodeParams& params);
DecodedStream decode_jbig2(const uint8_t* data, size_t size,
                           const DecodeParams& params);
DecodedStream decode_runlength(const uint8_t* data, size_t size,
                               const DecodeParams& params);
DecodedStream decode_dct(const uint8_t* data, size_t size,
                        const DecodeParams& params);
DecodedStream decode_ccittfax(const uint8_t* data, size_t size,
                              const DecodeParams& params);
DecodeParams parse_decode_params(const Dictionary& params);

}  // namespace filters

}  // namespace nanopdf
