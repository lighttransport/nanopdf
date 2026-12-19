//
// Copyright 2025, nanopdf authors
// SPDX-License-Identifier: MIT
//

#include "mcp-tools.hh"
#include "text-layout.hh"
#include "table-extraction.hh"
#include "render-backend.hh"
#include "third_party/stb_image_write.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <set>

namespace nanopdf {
namespace mcp {

// ============================================================
// Global PDF state
// ============================================================

struct PdfState {
  std::unique_ptr<nanopdf::Pdf> pdf;
  std::vector<uint8_t> pdf_data;
  std::string last_error;
  std::string filename;

  void clear() {
    pdf.reset();
    pdf_data.clear();
    last_error.clear();
    filename.clear();
  }
};

static PdfState g_pdf_state;

// ============================================================
// Helper functions
// ============================================================

static const char kBase64Chars[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* data, size_t len) {
  std::string result;
  result.reserve((len + 2) / 3 * 4);

  for (size_t i = 0; i < len; i += 3) {
    uint32_t value = data[i] << 16;
    if (i + 1 < len) value |= data[i + 1] << 8;
    if (i + 2 < len) value |= data[i + 2];

    result += kBase64Chars[(value >> 18) & 0x3F];
    result += kBase64Chars[(value >> 12) & 0x3F];
    result += (i + 1 < len) ? kBase64Chars[(value >> 6) & 0x3F] : '=';
    result += (i + 2 < len) ? kBase64Chars[value & 0x3F] : '=';
  }

  return result;
}

std::vector<uint8_t> base64_decode(const std::string& encoded) {
  std::vector<uint8_t> result;
  result.reserve((encoded.size() / 4) * 3);

  auto decode_char = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };

  for (size_t i = 0; i < encoded.size(); i += 4) {
    int a = decode_char(encoded[i]);
    int b = (i + 1 < encoded.size()) ? decode_char(encoded[i + 1]) : 0;
    int c = (i + 2 < encoded.size()) ? decode_char(encoded[i + 2]) : 0;
    int d = (i + 3 < encoded.size()) ? decode_char(encoded[i + 3]) : 0;

    if (a < 0 || b < 0) break;

    result.push_back((a << 2) | (b >> 4));
    if (c >= 0 && encoded[i + 2] != '=') {
      result.push_back((b << 4) | (c >> 2));
    }
    if (d >= 0 && encoded[i + 3] != '=') {
      result.push_back((c << 6) | d);
    }
  }

  return result;
}

bool read_file(const std::string& filepath, std::vector<uint8_t>* out, std::string* error) {
  std::ifstream f(filepath.c_str(), std::ifstream::binary);
  if (!f) {
    if (error) {
      *error = "File open error: " + filepath;
    }
    return false;
  }

  f.seekg(0, f.end);
  size_t sz = static_cast<size_t>(f.tellg());
  f.seekg(0, f.beg);

  if (sz == 0) {
    if (error) {
      *error = "File is empty: " + filepath;
    }
    return false;
  }

  out->resize(sz);
  f.read(reinterpret_cast<char*>(&out->at(0)), static_cast<std::streamsize>(sz));

  if (!f) {
    if (error) {
      *error = "Failed to read file: " + filepath;
    }
    return false;
  }

  return true;
}

// ============================================================
// ToolRegistry implementation
// ============================================================

void ToolRegistry::register_tool(const Tool& tool, ToolFunction func) {
  tools_[tool.name] = tool;
  functions_[tool.name] = func;
}

std::vector<Tool> ToolRegistry::list_tools() const {
  std::vector<Tool> result;
  result.reserve(tools_.size());
  for (const auto& kv : tools_) {
    result.push_back(kv.second);
  }
  return result;
}

ToolResult ToolRegistry::call_tool(const std::string& name, const JsonValue& arguments) {
  auto it = functions_.find(name);
  if (it == functions_.end()) {
    return ToolResult::error("Tool not found: " + name);
  }

  return it->second(arguments);
}

bool ToolRegistry::has_tool(const std::string& name) const {
  return tools_.find(name) != tools_.end();
}

ToolRegistry& get_tool_registry() {
  static ToolRegistry registry;
  return registry;
}

// ============================================================
// JSON Schema helpers
// ============================================================

static JsonValue make_string_property(const std::string& description) {
  JsonValue prop = JsonValue::object();
  prop["type"] = JsonValue("string");
  prop["description"] = JsonValue(description);
  return prop;
}

static JsonValue make_number_property(const std::string& description) {
  JsonValue prop = JsonValue::object();
  prop["type"] = JsonValue("number");
  prop["description"] = JsonValue(description);
  return prop;
}

static JsonValue make_bool_property(const std::string& description) {
  JsonValue prop = JsonValue::object();
  prop["type"] = JsonValue("boolean");
  prop["description"] = JsonValue(description);
  return prop;
}

static JsonValue make_object_schema(const std::string& description,
                                     const std::map<std::string, JsonValue>& properties,
                                     const std::vector<std::string>& required = {}) {
  JsonValue schema = JsonValue::object();
  schema["type"] = JsonValue("object");
  schema["description"] = JsonValue(description);

  JsonValue props = JsonValue::object();
  for (const auto& kv : properties) {
    props[kv.first] = kv.second;
  }
  schema["properties"] = props;

  if (!required.empty()) {
    JsonValue req = JsonValue::array();
    for (const auto& r : required) {
      req.push_back(JsonValue(r));
    }
    schema["required"] = req;
  }

  return schema;
}

// ============================================================

// ============================================================
// RAG helpers
// ============================================================

struct RagChunk {
  int page{0};
  int block_index{0};
  std::string text;
  double x{0.0}, y{0.0}, width{0.0}, height{0.0};
  int char_start{0};
  int char_end{0};
  int token_estimate{0};
  bool is_table{false};
  int table_index{-1};
  int row_start{-1};
  int row_end{-1};
};

static int count_unicode_scalars(const std::string& text) {
  int count = 0;
  size_t i = 0;
  while (i < text.size()) {
    unsigned char c = static_cast<unsigned char>(text[i]);
    if ((c & 0x80) == 0) i += 1;
    else if ((c & 0xE0) == 0xC0) i += 2;
    else if ((c & 0xF0) == 0xE0) i += 3;
    else if ((c & 0xF8) == 0xF0) i += 4;
    else { i += 1; }
    ++count;
  }
  return count;
}

static std::string to_lower_copy(const std::string& s) {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

static JsonValue chunk_to_json(const RagChunk& chunk) {
  JsonValue obj = JsonValue::object();
  obj["page"] = JsonValue(chunk.page);
  obj["block"] = JsonValue(chunk.block_index);
  obj["text"] = JsonValue(chunk.text);
  obj["bounds"] = JsonValue::object();
  obj["bounds"]["x"] = JsonValue(chunk.x);
  obj["bounds"]["y"] = JsonValue(chunk.y);
  obj["bounds"]["width"] = JsonValue(chunk.width);
  obj["bounds"]["height"] = JsonValue(chunk.height);
  obj["char_start"] = JsonValue(chunk.char_start);
  obj["char_end"] = JsonValue(chunk.char_end);
  obj["token_estimate"] = JsonValue(chunk.token_estimate);
  obj["is_table"] = JsonValue(chunk.is_table);
  if (chunk.is_table) {
    obj["table"] = JsonValue(chunk.table_index);
    obj["row_start"] = JsonValue(chunk.row_start);
    obj["row_end"] = JsonValue(chunk.row_end);
  }
  return obj;
}

static bool is_margin_line(const TextLine& line, double page_height) {
  double center_y = line.y + line.height * 0.5;
  return center_y < page_height * 0.08 || center_y > page_height * 0.92;
}

static std::string normalize_margin_text(const std::string& text) {
  std::string out;
  for (char c : text) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!out.empty() && out.back() != ' ') out.push_back(' ');
    } else {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

static std::vector<RagChunk> chunk_page_lines(const TextPage& text_page,
                                             int page_number,
                                             int chunk_chars,
                                             int overlap_chars,
                                             const std::set<std::string>& suppressed_margins) {
  std::vector<RagChunk> chunks;
  struct LineInfo {
    std::string text;
    TextLine line;
    int tokens{0};
  };
  std::vector<LineInfo> lines;
  int total_chars = 0;
  for (const auto& line : text_page.lines) {
    std::string text = line.get_text();
    if (text.empty()) continue;
    if (is_margin_line(line, text_page.page_height) &&
        suppressed_margins.count(normalize_margin_text(text))) {
      continue;
    }
    LineInfo info;
    info.text = text;
    info.line = line;
    info.tokens = count_unicode_scalars(text);
    lines.push_back(info);
    total_chars += static_cast<int>(text.size());
  }

  size_t i = 0;
  int block_index = 0;
  while (i < lines.size()) {
    RagChunk chunk;
    chunk.page = page_number;
    chunk.block_index = block_index++;
    chunk.x = lines[i].line.x;
    chunk.y = lines[i].line.y;
    chunk.width = lines[i].line.width;
    chunk.height = lines[i].line.height;
    chunk.char_start = 0;

    int current_tokens = 0;
    size_t start = i;
    while (i < lines.size() && (current_tokens == 0 || current_tokens + lines[i].tokens <= chunk_chars)) {
      if (!chunk.text.empty()) chunk.text += "\n";
      chunk.text += lines[i].text;
      current_tokens += lines[i].tokens;
      chunk.x = std::min(chunk.x, lines[i].line.x);
      chunk.y = std::min(chunk.y, lines[i].line.y);
      chunk.width = std::max(chunk.width, lines[i].line.x + lines[i].line.width - chunk.x);
      chunk.height = std::max(chunk.height, lines[i].line.y + lines[i].line.height - chunk.y);
      ++i;
    }
    chunk.token_estimate = current_tokens;
    chunk.char_end = chunk.char_start + static_cast<int>(chunk.text.size());

    // overlap: carry trailing lines into next chunk
    size_t next = i;
    if (overlap_chars > 0 && i < lines.size()) {
      int carried = 0;
      size_t j = i;
      while (j > start && carried + lines[j - 1].tokens <= overlap_chars) {
        --j;
        carried += lines[j].tokens;
      }
      if (j < i) next = j;
    }
    i = next;
    if (i == start) ++i; // avoid infinite loop
    chunks.push_back(chunk);
  }
  if (chunks.empty()) {
    RagChunk chunk;
    chunk.page = page_number;
    chunk.block_index = 0;
    chunk.text = text_page.get_text();
    chunk.token_estimate = count_unicode_scalars(chunk.text);
    chunk.char_end = static_cast<int>(chunk.text.size());
    if (!text_page.lines.empty()) {
      chunk.x = text_page.lines.front().x;
      chunk.y = text_page.lines.front().y;
      chunk.width = text_page.page_width;
      chunk.height = text_page.page_height;
    }
    chunks.push_back(chunk);
  }
  return chunks;
}

// Tool implementations
// ============================================================

static JsonValue quad_to_json(const TextQuad& q) {
  JsonValue obj = JsonValue::object();
  obj["x"] = JsonValue(q.x);
  obj["y"] = JsonValue(q.y);
  obj["width"] = JsonValue(q.width);
  obj["height"] = JsonValue(q.height);
  JsonValue points = JsonValue::array();
  JsonValue p1 = JsonValue::object(); p1["x"] = JsonValue(q.x1); p1["y"] = JsonValue(q.y1);
  JsonValue p2 = JsonValue::object(); p2["x"] = JsonValue(q.x2); p2["y"] = JsonValue(q.y2);
  JsonValue p3 = JsonValue::object(); p3["x"] = JsonValue(q.x3); p3["y"] = JsonValue(q.y3);
  JsonValue p4 = JsonValue::object(); p4["x"] = JsonValue(q.x4); p4["y"] = JsonValue(q.y4);
  points.push_back(p1);
  points.push_back(p2);
  points.push_back(p3);
  points.push_back(p4);
  obj["points"] = points;
  return obj;
}

static JsonValue search_result_to_json(const TextSearchResult& hit) {
  JsonValue match = JsonValue::object();
  match["page"] = JsonValue(static_cast<int>(hit.page_number));
  match["position"] = JsonValue(static_cast<int>(hit.char_index));
  match["start"] = JsonValue(static_cast<int>(hit.char_index));
  match["end"] = JsonValue(static_cast<int>(hit.char_index + hit.length));
  match["context"] = JsonValue(hit.context);
  match["x"] = JsonValue(hit.x);
  match["y"] = JsonValue(hit.y);
  match["width"] = JsonValue(hit.width);
  match["height"] = JsonValue(hit.height);
  match["bbox"] = quad_to_json(TextQuad{hit.x, hit.y, hit.x + hit.width, hit.y,
                                        hit.x + hit.width, hit.y + hit.height,
                                        hit.x, hit.y + hit.height,
                                        hit.x, hit.y, hit.width, hit.height});
  match["score"] = JsonValue(hit.score);
  match["fuzzy"] = JsonValue(hit.fuzzy);
  match["writingMode"] = JsonValue(text_writing_mode_name(hit.writing_mode));

  JsonValue quads = JsonValue::array();
  for (const auto& q : hit.quads) {
    quads.push_back(quad_to_json(q));
  }
  match["quads"] = quads;
  return match;
}

static JsonValue selection_to_json(const TextSelectionResult& selection) {
  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(static_cast<int>(selection.page_number));
  result["start"] = JsonValue(static_cast<int>(selection.start));
  result["end"] = JsonValue(static_cast<int>(selection.start + selection.length));
  result["length"] = JsonValue(static_cast<int>(selection.length));
  result["text"] = JsonValue(selection.text);
  result["bbox"] = quad_to_json(selection.bounds);

  JsonValue segments = JsonValue::array();
  for (const auto& segment : selection.segments) {
    JsonValue s = JsonValue::object();
    s["start"] = JsonValue(static_cast<int>(segment.start));
    s["end"] = JsonValue(static_cast<int>(segment.start + segment.length));
    s["length"] = JsonValue(static_cast<int>(segment.length));
    s["text"] = JsonValue(segment.text);
    s["lineIndex"] = JsonValue(segment.line_index);
    s["writingMode"] = JsonValue(text_writing_mode_name(segment.writing_mode));
    s["quad"] = quad_to_json(segment.quad);
    segments.push_back(s);
  }
  result["segments"] = segments;
  return result;
}

ToolResult load_pdf_tool(const JsonValue& args) {
  if (!args.has("path") && !args.has("data")) {
    return ToolResult::error("Missing required parameter: 'path' or 'data'");
  }

  std::vector<uint8_t> data;
  std::string filename;

  if (args.has("path")) {
    filename = args["path"].get_string();
    std::string error;
    if (!read_file(filename, &data, &error)) {
      return ToolResult::error("Failed to read file: " + error);
    }
  } else {
    // Base64 data
    std::string base64_data = args["data"].get_string();
    data = base64_decode(base64_data);
    filename = "<base64-data>";
  }

  // Parse PDF
  g_pdf_state.clear();
  g_pdf_state.pdf.reset(new nanopdf::Pdf());
  g_pdf_state.filename = filename;

  if (!nanopdf::parse_from_memory(data.data(), data.size(), g_pdf_state.pdf.get())) {
    g_pdf_state.clear();
    return ToolResult::error("Failed to parse PDF");
  }

  // Load document structure
  if (!g_pdf_state.pdf->load_document_structure()) {
    g_pdf_state.clear();
    return ToolResult::error("Failed to load document structure");
  }

  g_pdf_state.pdf_data = std::move(data);

  // Build result
  JsonValue result = JsonValue::object();
  result["success"] = JsonValue(true);
  result["pageCount"] = JsonValue(static_cast<int>(g_pdf_state.pdf->catalog.pages.size()));
  result["filename"] = JsonValue(filename);

  // Add metadata if available
  g_pdf_state.pdf->ensure_metadata_loaded();
  const auto& doc_info = g_pdf_state.pdf->catalog.document_info;
  if (!doc_info.title.empty() || !doc_info.author.empty()) {
    JsonValue metadata = JsonValue::object();
    if (!doc_info.title.empty()) metadata["Title"] = JsonValue(doc_info.title);
    if (!doc_info.author.empty()) metadata["Author"] = JsonValue(doc_info.author);
    if (!doc_info.subject.empty()) metadata["Subject"] = JsonValue(doc_info.subject);
    if (!doc_info.keywords.empty()) metadata["Keywords"] = JsonValue(doc_info.keywords);
    if (!doc_info.creator.empty()) metadata["Creator"] = JsonValue(doc_info.creator);
    if (!doc_info.producer.empty()) metadata["Producer"] = JsonValue(doc_info.producer);
    result["metadata"] = metadata;
  }

  return ToolResult::ok(result);
}

ToolResult get_page_count_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  JsonValue result = JsonValue::object();
  result["count"] = JsonValue(static_cast<int>(g_pdf_state.pdf->catalog.pages.size()));
  return ToolResult::ok(result);
}

ToolResult extract_text_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  int start_page = 0;
  int end_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;

  if (args.has("page")) {
    start_page = end_page = args["page"].get_int();
  } else {
    if (args.has("start_page")) {
      start_page = args["start_page"].get_int();
    }
    if (args.has("end_page")) {
      end_page = args["end_page"].get_int();
    }
  }

  // Validate range
  int max_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (start_page < 0 || start_page > max_page || end_page < 0 || end_page > max_page || start_page > end_page) {
    return ToolResult::error("Invalid page range: 0-" + std::to_string(max_page) + " expected, got " +
                             std::to_string(start_page) + "-" + std::to_string(end_page));
  }

  // Extract text
  std::string text;
  for (int i = start_page; i <= end_page; i++) {
    const auto& page = g_pdf_state.pdf->catalog.pages[i];

    std::string page_text = extract_text_from_page(*g_pdf_state.pdf, page);

    if (i > start_page) {
      text += "\n\n--- Page " + std::to_string(i) + " ---\n\n";
    }
    text += page_text;
  }

  JsonValue result = JsonValue::object();
  result["text"] = JsonValue(text);
  result["start_page"] = JsonValue(start_page);
  result["end_page"] = JsonValue(end_page);
  return ToolResult::ok(result);
}

ToolResult get_page_info_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Calculate width and height from media_box [left, bottom, right, top]
  double width = 0.0;
  double height = 0.0;
  if (page.media_box.size() >= 4) {
    width = page.media_box[2] - page.media_box[0];
    height = page.media_box[3] - page.media_box[1];
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["width"] = JsonValue(width);
  result["height"] = JsonValue(height);
  result["rotation"] = JsonValue(static_cast<int>(page.rotate));

  return ToolResult::ok(result);
}

ToolResult get_metadata_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  JsonValue result = JsonValue::object();

  // Load metadata
  g_pdf_state.pdf->ensure_metadata_loaded();
  const auto& doc_info = g_pdf_state.pdf->catalog.document_info;

  // Add standard fields
  if (!doc_info.title.empty()) result["Title"] = JsonValue(doc_info.title);
  if (!doc_info.author.empty()) result["Author"] = JsonValue(doc_info.author);
  if (!doc_info.subject.empty()) result["Subject"] = JsonValue(doc_info.subject);
  if (!doc_info.keywords.empty()) result["Keywords"] = JsonValue(doc_info.keywords);
  if (!doc_info.creator.empty()) result["Creator"] = JsonValue(doc_info.creator);
  if (!doc_info.producer.empty()) result["Producer"] = JsonValue(doc_info.producer);
  if (!doc_info.creation_date.empty()) result["CreationDate"] = JsonValue(doc_info.creation_date);
  if (!doc_info.mod_date.empty()) result["ModDate"] = JsonValue(doc_info.mod_date);
  if (!doc_info.trapped.empty()) result["Trapped"] = JsonValue(doc_info.trapped);

  // Add custom fields
  for (const auto& kv : doc_info.custom) {
    result[kv.first] = JsonValue(kv.second);
  }

  return ToolResult::ok(result);
}

ToolResult extract_text_layout_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Extract text layout
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["pageWidth"] = JsonValue(text_page->page_width);
  result["pageHeight"] = JsonValue(text_page->page_height);

  JsonValue chars_array = JsonValue::array();
  for (const auto& ch : text_page->chars) {
    JsonValue char_obj = JsonValue::object();
    // Convert unicode codepoint to UTF-8 string
    std::string char_str;
    if (ch.unicode < 0x80) {
      char_str += static_cast<char>(ch.unicode);
    } else {
      char_str = unicode_to_utf8(ch.unicode);
    }
    char_obj["c"] = JsonValue(char_str);
    char_obj["x"] = JsonValue(ch.x);
    char_obj["y"] = JsonValue(ch.y);
    char_obj["w"] = JsonValue(ch.width);
    char_obj["h"] = JsonValue(ch.height);
    char_obj["fontSize"] = JsonValue(ch.font_size);
    char_obj["fontName"] = JsonValue(ch.font_name);
    char_obj["writingMode"] = JsonValue(text_writing_mode_name(ch.writing_mode));
    char_obj["charIndex"] = JsonValue(static_cast<int>(ch.char_index));
    char_obj["quad"] = quad_to_json(ch.quad);
    chars_array.push_back(char_obj);
  }
  result["chars"] = chars_array;

  return ToolResult::ok(result);
}


ToolResult get_rag_metadata_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  g_pdf_state.pdf->ensure_metadata_loaded();
  const auto& info = g_pdf_state.pdf->catalog.document_info;

  JsonValue result = JsonValue::object();
  result["filename"] = JsonValue(g_pdf_state.filename);
  result["pageCount"] = JsonValue(static_cast<int>(g_pdf_state.pdf->catalog.pages.size()));
  result["title"] = JsonValue(info.title);
  result["author"] = JsonValue(info.author);
  result["subject"] = JsonValue(info.subject);
  result["keywords"] = JsonValue(info.keywords);
  result["creator"] = JsonValue(info.creator);
  result["producer"] = JsonValue(info.producer);
  result["outlineCount"] = JsonValue(static_cast<int>(g_pdf_state.pdf->catalog.outlines.size()));
  result["pageLabelCount"] = JsonValue(static_cast<int>(g_pdf_state.pdf->catalog.page_labels.labels.size()));
  result["schemaVersion"] = JsonValue(1);
  return ToolResult::ok(result);
}

ToolResult get_page_chunks_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range");
  }

  int chunk_chars = args.has("chunk_chars") ? args["chunk_chars"].get_int() : 2000;
  int overlap_chars = args.has("overlap_chars") ? args["overlap_chars"].get_int() : 200;
  if (chunk_chars < 1) chunk_chars = 2000;
  if (overlap_chars < 0) overlap_chars = 0;

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  std::set<std::string> empty;
  auto chunks = chunk_page_lines(*text_page, page_num, chunk_chars, overlap_chars, empty);

  JsonValue arr = JsonValue::array();
  for (const auto& chunk : chunks) arr.push_back(chunk_to_json(chunk));

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["chunkCount"] = JsonValue(static_cast<int>(chunks.size()));
  result["chunks"] = arr;
  return ToolResult::ok(result);
}

ToolResult get_document_chunks_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  int start_page = 0;
  int end_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (args.has("start_page")) start_page = args["start_page"].get_int();
  if (args.has("end_page")) end_page = args["end_page"].get_int();
  int max_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (start_page < 0 || end_page > max_page || start_page > end_page) {
    return ToolResult::error("Invalid page range");
  }

  int chunk_chars = args.has("chunk_chars") ? args["chunk_chars"].get_int() : 2000;
  int overlap_chars = args.has("overlap_chars") ? args["overlap_chars"].get_int() : 200;
  bool include_tables = !args.has("include_tables") || args["include_tables"].get_boolean();

  // First pass: identify repeated margin text.
  std::map<std::string, int> margin_counts;
  for (int i = start_page; i <= end_page; ++i) {
    const auto& page = g_pdf_state.pdf->catalog.pages[i];
    auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
    if (!text_page) continue;
    for (const auto& line : text_page->lines) {
      if (!is_margin_line(line, text_page->page_height)) continue;
      std::string normalized = normalize_margin_text(line.get_text());
      if (!normalized.empty()) ++margin_counts[normalized];
    }
  }
  std::set<std::string> suppressed;
  for (const auto& kv : margin_counts) {
    if (kv.second >= 2) suppressed.insert(kv.first);
  }

  JsonValue all_chunks = JsonValue::array();
  int block_counter = 0;
  for (int i = start_page; i <= end_page; ++i) {
    const auto& page = g_pdf_state.pdf->catalog.pages[i];
    auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
    if (!text_page) continue;

    auto chunks = chunk_page_lines(*text_page, i, chunk_chars, overlap_chars, suppressed);
    for (auto& chunk : chunks) {
      chunk.block_index = block_counter++;
      all_chunks.push_back(chunk_to_json(chunk));
    }

    if (include_tables) {
      auto tables = extract_tables(*text_page);
      for (size_t t = 0; t < tables.size(); ++t) {
        RagChunk chunk;
        chunk.page = i;
        chunk.block_index = block_counter++;
        chunk.is_table = true;
        chunk.table_index = static_cast<int>(t);
        chunk.text = tables[t].to_markdown();
        chunk.token_estimate = count_unicode_scalars(chunk.text);
        chunk.x = tables[t].x;
        chunk.y = tables[t].y;
        chunk.width = tables[t].width;
        chunk.height = tables[t].height;
        chunk.char_start = 0;
        chunk.char_end = static_cast<int>(chunk.text.size());
        all_chunks.push_back(chunk_to_json(chunk));
      }
    }
  }

  JsonValue result = JsonValue::object();
  result["start_page"] = JsonValue(start_page);
  result["end_page"] = JsonValue(end_page);
  result["chunkCount"] = JsonValue(static_cast<int>(all_chunks.size()));
  result["chunks"] = all_chunks;
  result["suppressedMargins"] = JsonValue(static_cast<int>(suppressed.size()));
  return ToolResult::ok(result);
}

ToolResult get_rag_table_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }
  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range");
  }

  std::string format = args.has("format") ? args["format"].get_string() : "markdown";
  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  auto tables = extract_tables(*text_page);
  JsonValue arr = JsonValue::array();
  for (size_t i = 0; i < tables.size(); ++i) {
    JsonValue table = JsonValue::object();
    table["index"] = JsonValue(static_cast<int>(i));
    table["rows"] = JsonValue(tables[i].rows);
    table["cols"] = JsonValue(tables[i].cols);
    table["x"] = JsonValue(tables[i].x);
    table["y"] = JsonValue(tables[i].y);
    table["width"] = JsonValue(tables[i].width);
    table["height"] = JsonValue(tables[i].height);
    if (format == "csv") table["content"] = JsonValue(tables[i].to_csv());
    else if (format == "json") table["content"] = JsonValue(tables[i].to_json());
    else if (format == "html") table["content"] = JsonValue(tables[i].to_html());
    else table["content"] = JsonValue(tables[i].to_markdown());
    arr.push_back(table);
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["tableCount"] = JsonValue(static_cast<int>(tables.size()));
  result["tables"] = arr;
  return ToolResult::ok(result);
}


static void stbi_write_callback(void* context, void* data, int size) {
  auto* out = static_cast<std::vector<uint8_t>*>(context);
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  out->insert(out->end(), bytes, bytes + size);
}

ToolResult render_page_for_llm_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }
  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range");
  }

  int dpi = args.has("dpi") ? args["dpi"].get_int() : 96;
  if (dpi < 36) dpi = 36;
  if (dpi > 300) dpi = 300;

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  auto backend = make_backend(BackendKind::LightVG);
  if (!backend) {
    return ToolResult::error("No rendering backend available");
  }

  RenderOptions options;
  options.dpi = static_cast<float>(dpi);
  options.format = RenderOptions::Format::PNG;
  auto result = backend->render_page(*g_pdf_state.pdf, page, options);
  if (!result.success || result.pixels.empty()) {
    return ToolResult::error("Failed to render page: " + result.error);
  }

  std::vector<uint8_t> png;
  int ok = stbi_write_png_to_func(stbi_write_callback, &png, static_cast<int>(result.width),
                                  static_cast<int>(result.height), 4, result.pixels.data(),
                                  static_cast<int>(result.width) * 4);
  if (!ok || png.empty()) {
    return ToolResult::error("Failed to encode PNG");
  }

  JsonValue out = JsonValue::object();
  out["page"] = JsonValue(page_num);
  out["width"] = JsonValue(static_cast<int>(result.width));
  out["height"] = JsonValue(static_cast<int>(result.height));
  out["format"] = JsonValue("png");
  out["data"] = JsonValue(base64_encode(png.data(), png.size()));
  return ToolResult::ok(out);
}

ToolResult build_rag_context_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  int max_tokens = args.has("max_tokens") ? args["max_tokens"].get_int() : 4000;
  if (max_tokens < 1) max_tokens = 4000;
  std::string query = args.has("query") ? args["query"].get_string() : "";
  std::string query_lower = to_lower_copy(query);

  int start_page = 0;
  int end_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (args.has("start_page")) start_page = args["start_page"].get_int();
  if (args.has("end_page")) end_page = args["end_page"].get_int();

  // Reuse document chunk generation.
  // Rebuild chunks in memory (duplicate collection, acceptable for MCP request).
  int chunk_chars = 1200;
  int overlap_chars = 120;
  std::map<std::string, int> margin_counts;
  for (int i = start_page; i <= end_page; ++i) {
    const auto& page = g_pdf_state.pdf->catalog.pages[i];
    auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
    if (!text_page) continue;
    for (const auto& line : text_page->lines) {
      if (!is_margin_line(line, text_page->page_height)) continue;
      std::string normalized = normalize_margin_text(line.get_text());
      if (!normalized.empty()) ++margin_counts[normalized];
    }
  }
  std::set<std::string> suppressed;
  for (const auto& kv : margin_counts) {
    if (kv.second >= 2) suppressed.insert(kv.first);
  }

  struct Candidate {
    RagChunk chunk;
    bool matches{false};
  };
  std::vector<Candidate> candidates;
  for (int i = start_page; i <= end_page; ++i) {
    const auto& page = g_pdf_state.pdf->catalog.pages[i];
    auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
    if (!text_page) continue;
    auto chunks = chunk_page_lines(*text_page, i, chunk_chars, overlap_chars, suppressed);
    for (auto& c : chunks) {
      Candidate cand;
      cand.chunk = c;
      cand.matches = query_lower.empty() || to_lower_copy(c.text).find(query_lower) != std::string::npos;
      candidates.push_back(cand);
    }
    if (args.has("include_tables") ? args["include_tables"].get_boolean() : true) {
      auto tables = extract_tables(*text_page);
      for (size_t t = 0; t < tables.size(); ++t) {
        Candidate cand;
        cand.chunk.page = i;
        cand.chunk.is_table = true;
        cand.chunk.table_index = static_cast<int>(t);
        cand.chunk.text = tables[t].to_markdown();
        cand.chunk.token_estimate = count_unicode_scalars(cand.chunk.text);
        cand.chunk.x = tables[t].x;
        cand.chunk.y = tables[t].y;
        cand.chunk.width = tables[t].width;
        cand.chunk.height = tables[t].height;
        cand.matches = query_lower.empty() || to_lower_copy(cand.chunk.text).find(query_lower) != std::string::npos;
        candidates.push_back(cand);
      }
    }
  }

  // Prioritize query matches, then page order.
  std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    if (a.matches != b.matches) return a.matches > b.matches;
    if (a.chunk.page != b.chunk.page) return a.chunk.page < b.chunk.page;
    return a.chunk.block_index < b.chunk.block_index;
  });

  std::ostringstream context;
  JsonValue citations = JsonValue::array();
  int used_tokens = 0;
  int included = 0;
  for (const auto& cand : candidates) {
    if (used_tokens + cand.chunk.token_estimate > max_tokens && included > 0) break;
    if (!context.str().empty()) context << "\n\n";
    context << cand.chunk.text;
    used_tokens += cand.chunk.token_estimate;
    ++included;

    JsonValue citation = JsonValue::object();
    citation["page"] = JsonValue(cand.chunk.page);
    citation["block"] = JsonValue(cand.chunk.block_index);
    citation["token_estimate"] = JsonValue(cand.chunk.token_estimate);
    if (cand.chunk.is_table) {
      citation["table"] = JsonValue(cand.chunk.table_index);
      citation["row_start"] = JsonValue(cand.chunk.row_start);
      citation["row_end"] = JsonValue(cand.chunk.row_end);
    }
    citation["bounds"] = JsonValue::object();
    citation["bounds"]["x"] = JsonValue(cand.chunk.x);
    citation["bounds"]["y"] = JsonValue(cand.chunk.y);
    citation["bounds"]["width"] = JsonValue(cand.chunk.width);
    citation["bounds"]["height"] = JsonValue(cand.chunk.height);
    citations.push_back(citation);
  }

  JsonValue result = JsonValue::object();
  result["context"] = JsonValue(context.str());
  result["max_tokens"] = JsonValue(max_tokens);
  result["used_tokens"] = JsonValue(used_tokens);
  result["chunk_count"] = JsonValue(included);
  result["total_candidates"] = JsonValue(static_cast<int>(candidates.size()));
  result["citations"] = citations;
  return ToolResult::ok(result);
}

ToolResult find_text_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  if (!args.has("query")) {
    return ToolResult::error("Missing required parameter: 'query'");
  }

  int page_num = args["page"].get_int();
  std::string query = args["query"].get_string();

  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  std::vector<TextSearchResult> found =
      search_text_on_page(*g_pdf_state.pdf, page, query, false);

  JsonValue matches = JsonValue::array();
  for (const auto& hit : found) {
    matches.push_back(search_result_to_json(hit));
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["query"] = JsonValue(query);
  result["matchCount"] = JsonValue(static_cast<int>(matches.size()));
  result["matches"] = matches;

  return ToolResult::ok(result);
}

ToolResult search_text_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("query")) {
    return ToolResult::error("Missing required parameter: 'query'");
  }

  const std::string query = args["query"].get_string();
  const bool case_sensitive = args.has("case_sensitive") && args["case_sensitive"].get_boolean();
  const bool fuzzy = args.has("fuzzy") && args["fuzzy"].get_boolean();
  const int max_results = args.has("max_results") ? args["max_results"].get_int() : -1;

  int start_page = 0;
  int end_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (args.has("page")) {
    start_page = end_page = args["page"].get_int();
  } else {
    if (args.has("start_page")) start_page = args["start_page"].get_int();
    if (args.has("end_page")) end_page = args["end_page"].get_int();
  }

  int max_page = static_cast<int>(g_pdf_state.pdf->catalog.pages.size()) - 1;
  if (start_page < 0 || end_page < 0 || start_page > end_page || end_page > max_page) {
    return ToolResult::error("Invalid page range: 0-" + std::to_string(max_page) + " expected");
  }

  JsonValue results = JsonValue::array();
  int total = 0;
  for (int page_num = start_page; page_num <= end_page; ++page_num) {
    const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
    std::vector<TextSearchResult> hits =
        search_text_on_page(*g_pdf_state.pdf, page, query, case_sensitive);
    for (auto& hit : hits) {
      if (!fuzzy && hit.fuzzy) {
        continue;
      }
      hit.page_number = static_cast<uint32_t>(page_num);
      results.push_back(search_result_to_json(hit));
      ++total;
      if (max_results >= 0 && total >= max_results) {
        break;
      }
    }
    if (max_results >= 0 && total >= max_results) {
      break;
    }
  }

  JsonValue result = JsonValue::object();
  result["query"] = JsonValue(query);
  result["caseSensitive"] = JsonValue(case_sensitive);
  result["fuzzy"] = JsonValue(fuzzy);
  result["startPage"] = JsonValue(start_page);
  result["endPage"] = JsonValue(end_page);
  result["matchCount"] = JsonValue(total);
  result["matches"] = results;
  return ToolResult::ok(result);
}

ToolResult select_text_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  std::string mode = args.has("mode") ? args["mode"].get_string() : "rect";
  TextSelectionResult selection;
  if (mode == "range") {
    if (!args.has("start") || !args.has("length")) {
      return ToolResult::error("Range selection requires 'start' and 'length'");
    }
    selection = text_page->select_text_range(
        static_cast<size_t>(args["start"].get_int()),
        static_cast<size_t>(args["length"].get_int()));
  } else if (mode == "rect") {
    if (!args.has("x1") || !args.has("y1") || !args.has("x2") || !args.has("y2")) {
      return ToolResult::error("Rectangle selection requires 'x1', 'y1', 'x2', and 'y2'");
    }
    selection = text_page->select_text_in_rect(args["x1"].get_number(),
                                               args["y1"].get_number(),
                                               args["x2"].get_number(),
                                               args["y2"].get_number());
  } else {
    return ToolResult::error("Unsupported selection mode: " + mode);
  }

  selection.page_number = static_cast<uint32_t>(page_num);
  JsonValue result = selection_to_json(selection);
  result["mode"] = JsonValue(mode);
  return ToolResult::ok(result);
}

ToolResult get_fonts_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  JsonValue fonts = JsonValue::array();

  if (args.has("page")) {
    // Fonts for specific page
    int page_num = args["page"].get_int();
    if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
      return ToolResult::error("Page index out of range: " + std::to_string(page_num));
    }

    auto& page = g_pdf_state.pdf->catalog.pages[page_num];
    page.ensure_fonts_loaded(*g_pdf_state.pdf);

    for (const auto& kv : page.fonts) {
      if (!kv.second) continue;  // Skip null fonts
      JsonValue font = JsonValue::object();
      font["name"] = JsonValue(kv.first);
      font["subtype"] = JsonValue(kv.second->subtype);
      if (!kv.second->base_font.empty()) {
        font["baseFont"] = JsonValue(kv.second->base_font);
      }
      // Check if font has embedded data
      bool embedded = (kv.second->descriptor && kv.second->descriptor->font_file_type != FontFileType::None);
      font["embedded"] = JsonValue(embedded);
      fonts.push_back(font);
    }
  } else {
    // All fonts in document
    std::map<std::string, bool> seen_fonts;
    for (size_t i = 0; i < g_pdf_state.pdf->catalog.pages.size(); i++) {
      auto& page = g_pdf_state.pdf->catalog.pages[i];
      page.ensure_fonts_loaded(*g_pdf_state.pdf);

      for (const auto& kv : page.fonts) {
        if (!kv.second) continue;  // Skip null fonts
        if (seen_fonts.find(kv.first) == seen_fonts.end()) {
          seen_fonts[kv.first] = true;
          JsonValue font = JsonValue::object();
          font["name"] = JsonValue(kv.first);
          font["subtype"] = JsonValue(kv.second->subtype);
          if (!kv.second->base_font.empty()) {
            font["baseFont"] = JsonValue(kv.second->base_font);
          }
          // Check if font has embedded data
          bool embedded = (kv.second->descriptor && kv.second->descriptor->font_file_type != FontFileType::None);
          font["embedded"] = JsonValue(embedded);
          fonts.push_back(font);
        }
      }
    }
  }

  JsonValue result = JsonValue::object();
  result["fonts"] = fonts;
  return ToolResult::ok(result);
}

ToolResult get_images_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Parse image XObjects from page resources
  auto image_xobjects = parse_xobject_resources(*g_pdf_state.pdf, page.resources);

  JsonValue images = JsonValue::array();
  for (const auto& kv : image_xobjects) {
    JsonValue img = JsonValue::object();
    img["name"] = JsonValue(kv.first);
    img["width"] = JsonValue(kv.second.width);
    img["height"] = JsonValue(kv.second.height);

    // Color space name
    if (kv.second.color_space.type == ColorSpaceType::DeviceGray) {
      img["colorSpace"] = JsonValue("DeviceGray");
    } else if (kv.second.color_space.type == ColorSpaceType::DeviceRGB) {
      img["colorSpace"] = JsonValue("DeviceRGB");
    } else if (kv.second.color_space.type == ColorSpaceType::DeviceCMYK) {
      img["colorSpace"] = JsonValue("DeviceCMYK");
    } else if (kv.second.color_space.type == ColorSpaceType::Indexed) {
      img["colorSpace"] = JsonValue("Indexed");
    } else {
      img["colorSpace"] = JsonValue("Unknown");
    }

    images.push_back(img);
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["images"] = images;
  return ToolResult::ok(result);
}

ToolResult close_pdf_tool(const JsonValue& args) {
  g_pdf_state.clear();

  JsonValue result = JsonValue::object();
  result["success"] = JsonValue(true);
  return ToolResult::ok(result);
}

ToolResult query_region_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }

  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }
  if (!args.has("x1") || !args.has("y1") || !args.has("x2") || !args.has("y2")) {
    return ToolResult::error("Missing required parameters: 'x1', 'y1', 'x2', 'y2'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  double x1 = args["x1"].get_number();
  double y1 = args["y1"].get_number();
  double x2 = args["x2"].get_number();
  double y2 = args["y2"].get_number();

  // Normalize rectangle
  if (x1 > x2) std::swap(x1, x2);
  if (y1 > y2) std::swap(y1, y2);

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Extract text layout
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  // Collect characters in the region
  // Group by line for structured output
  struct CharInfo {
    uint32_t unicode;
    double x, y, w, h;
    double font_size;
    std::string font_name;
    double rotation;
    double matrix[6];
    int line_index;
  };

  std::vector<CharInfo> hits;
  for (const auto& ch : text_page->chars) {
    // Check if character center is within the query rectangle
    double cx = ch.x + ch.width * 0.5;
    double cy = ch.y + ch.height * 0.5;
    if (cx >= x1 && cx <= x2 && cy >= y1 && cy <= y2) {
      CharInfo ci;
      ci.unicode = ch.unicode;
      ci.x = ch.x;
      ci.y = ch.y;
      ci.w = ch.width;
      ci.h = ch.height;
      ci.font_size = ch.font_size;
      ci.font_name = ch.font_name;
      ci.rotation = ch.rotation;
      for (int i = 0; i < 6; i++) ci.matrix[i] = ch.matrix[i];
      ci.line_index = ch.line_index;
      hits.push_back(ci);
    }
  }

  // Build text spans grouped by line_index and font
  // Sort by line_index then x position
  std::sort(hits.begin(), hits.end(), [](const CharInfo& a, const CharInfo& b) {
    if (a.line_index != b.line_index) return a.line_index < b.line_index;
    return a.x < b.x;
  });

  // Group into text spans (contiguous chars with same line + font + rotation)
  JsonValue spans = JsonValue::array();
  size_t i = 0;
  while (i < hits.size()) {
    JsonValue span = JsonValue::object();
    std::string text;
    double span_x = hits[i].x;
    double span_y = hits[i].y;
    double span_x2 = hits[i].x + hits[i].w;
    double span_y2 = hits[i].y + hits[i].h;
    double rotation = hits[i].rotation;
    std::string font_name = hits[i].font_name;
    double font_size = hits[i].font_size;
    int line_idx = hits[i].line_index;

    // Collect contiguous chars in same line with same font/rotation
    while (i < hits.size() &&
           hits[i].line_index == line_idx &&
           hits[i].font_name == font_name &&
           std::abs(hits[i].rotation - rotation) < 0.1) {
      // Append character
      if (hits[i].unicode < 0x80) {
        text += static_cast<char>(hits[i].unicode);
      } else {
        text += unicode_to_utf8(hits[i].unicode);
      }
      // Expand bounding box
      if (hits[i].x < span_x) span_x = hits[i].x;
      if (hits[i].y < span_y) span_y = hits[i].y;
      if (hits[i].x + hits[i].w > span_x2) span_x2 = hits[i].x + hits[i].w;
      if (hits[i].y + hits[i].h > span_y2) span_y2 = hits[i].y + hits[i].h;
      font_size = hits[i].font_size;  // use last (they should be same)
      i++;
    }

    span["text"] = JsonValue(text);
    span["fontName"] = JsonValue(font_name);
    span["fontSize"] = JsonValue(font_size);
    span["rotation"] = JsonValue(rotation);

    // Determine text direction from rotation
    std::string direction;
    double rot = std::fmod(rotation, 360.0);
    if (rot < 0) rot += 360.0;
    if (rot < 5.0 || rot > 355.0) {
      direction = "ltr-horizontal";
    } else if (std::abs(rot - 90.0) < 5.0) {
      direction = "vertical-up";
    } else if (std::abs(rot - 180.0) < 5.0) {
      direction = "rtl-horizontal";
    } else if (std::abs(rot - 270.0) < 5.0) {
      direction = "vertical-down";
    } else {
      direction = "rotated-" + std::to_string(static_cast<int>(rot));
    }
    span["direction"] = JsonValue(direction);

    // Writing mode: check if font is Type0 with vertical metrics
    {
      auto& mutable_page = const_cast<Page&>(page);
      mutable_page.ensure_fonts_loaded(*g_pdf_state.pdf);
      const BaseFont* bf = mutable_page.get_font(font_name, *g_pdf_state.pdf);
      std::string writing_mode = "horizontal";
      if (bf) {
        const Type0Font* t0 = as_type0_font(bf);
        if (t0 && t0->has_vertical_metrics) {
          writing_mode = "vertical";
        }
      }
      span["writingMode"] = JsonValue(writing_mode);
    }

    // Bounding box [x, y, width, height]
    JsonValue bbox = JsonValue::object();
    bbox["x"] = JsonValue(span_x);
    bbox["y"] = JsonValue(span_y);
    bbox["width"] = JsonValue(span_x2 - span_x);
    bbox["height"] = JsonValue(span_y2 - span_y);
    span["bbox"] = bbox;

    if (line_idx >= 0) {
      span["lineIndex"] = JsonValue(line_idx);
    }

    spans.push_back(span);
  }

  // Also list image XObjects on the page (names + dimensions, no placement info)
  auto image_xobjects = parse_xobject_resources(*g_pdf_state.pdf, page.resources);
  JsonValue images = JsonValue::array();
  for (const auto& kv : image_xobjects) {
    JsonValue img = JsonValue::object();
    img["name"] = JsonValue(kv.first);
    img["width"] = JsonValue(kv.second.width);
    img["height"] = JsonValue(kv.second.height);
    if (kv.second.color_space.type == ColorSpaceType::DeviceGray)
      img["colorSpace"] = JsonValue("DeviceGray");
    else if (kv.second.color_space.type == ColorSpaceType::DeviceRGB)
      img["colorSpace"] = JsonValue("DeviceRGB");
    else if (kv.second.color_space.type == ColorSpaceType::DeviceCMYK)
      img["colorSpace"] = JsonValue("DeviceCMYK");
    else if (kv.second.color_space.type == ColorSpaceType::Indexed)
      img["colorSpace"] = JsonValue("Indexed");
    images.push_back(img);
  }

  // Build result
  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);

  JsonValue query_rect = JsonValue::object();
  query_rect["x1"] = JsonValue(x1);
  query_rect["y1"] = JsonValue(y1);
  query_rect["x2"] = JsonValue(x2);
  query_rect["y2"] = JsonValue(y2);
  result["queryRect"] = query_rect;

  result["pageWidth"] = JsonValue(text_page->page_width);
  result["pageHeight"] = JsonValue(text_page->page_height);
  result["textSpans"] = spans;
  result["textSpanCount"] = JsonValue(static_cast<int>(spans.size()));
  result["charCount"] = JsonValue(static_cast<int>(hits.size()));
  result["pageImages"] = images;

  return ToolResult::ok(result);
}

// ============================================================
// get_page_structure tool
// ============================================================

ToolResult get_page_structure_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];
  auto text_page = extract_text_layout(*g_pdf_state.pdf, page);
  if (!text_page) {
    return ToolResult::error("Failed to extract text layout");
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["pageWidth"] = JsonValue(text_page->page_width);
  result["pageHeight"] = JsonValue(text_page->page_height);
  result["numColumns"] = JsonValue(text_page->num_columns);

  // Lines
  JsonValue lines_arr = JsonValue::array();
  for (size_t i = 0; i < text_page->lines.size(); i++) {
    const auto& line = text_page->lines[i];
    JsonValue lo = JsonValue::object();
    lo["text"] = JsonValue(line.get_text());
    JsonValue bbox = JsonValue::object();
    bbox["x"] = JsonValue(line.x);
    bbox["y"] = JsonValue(line.y);
    bbox["width"] = JsonValue(line.width);
    bbox["height"] = JsonValue(line.height);
    lo["bbox"] = bbox;
    lo["readingOrder"] = JsonValue(line.reading_order);
    lo["rotation"] = JsonValue(line.rotation);
    lo["isRtl"] = JsonValue(line.is_rtl);
    lo["baseline"] = JsonValue(line.baseline);
    lo["writingMode"] = JsonValue(text_writing_mode_name(line.writing_mode));
    lines_arr.push_back(lo);
  }
  result["lines"] = lines_arr;

  // Words
  JsonValue words_arr = JsonValue::array();
  for (const auto& word : text_page->words) {
    JsonValue wo = JsonValue::object();
    wo["text"] = JsonValue(word.get_text());
    JsonValue bbox = JsonValue::object();
    bbox["x"] = JsonValue(word.x);
    bbox["y"] = JsonValue(word.y);
    bbox["width"] = JsonValue(word.width);
    bbox["height"] = JsonValue(word.height);
    wo["bbox"] = bbox;
    wo["lineIndex"] = JsonValue(word.line_index);
    wo["writingMode"] = JsonValue(text_writing_mode_name(word.writing_mode));
    words_arr.push_back(wo);
  }
  result["words"] = words_arr;

  return ToolResult::ok(result);
}

// ============================================================
// query_annotations tool
// ============================================================

static std::string annotation_type_to_string(AnnotationType t) {
  switch (t) {
    case AnnotationType::Text: return "Text";
    case AnnotationType::Link: return "Link";
    case AnnotationType::FreeText: return "FreeText";
    case AnnotationType::Line: return "Line";
    case AnnotationType::Square: return "Square";
    case AnnotationType::Circle: return "Circle";
    case AnnotationType::Polygon: return "Polygon";
    case AnnotationType::PolyLine: return "PolyLine";
    case AnnotationType::Highlight: return "Highlight";
    case AnnotationType::Underline: return "Underline";
    case AnnotationType::Squiggly: return "Squiggly";
    case AnnotationType::StrikeOut: return "StrikeOut";
    case AnnotationType::Stamp: return "Stamp";
    case AnnotationType::Caret: return "Caret";
    case AnnotationType::Ink: return "Ink";
    case AnnotationType::Popup: return "Popup";
    case AnnotationType::FileAttachment: return "FileAttachment";
    case AnnotationType::Sound: return "Sound";
    case AnnotationType::Movie: return "Movie";
    case AnnotationType::Widget: return "Widget";
    case AnnotationType::Screen: return "Screen";
    case AnnotationType::PrinterMark: return "PrinterMark";
    case AnnotationType::TrapNet: return "TrapNet";
    case AnnotationType::Watermark: return "Watermark";
    case AnnotationType::ThreeD: return "3D";
    case AnnotationType::Redact: return "Redact";
    default: return "Unknown";
  }
}

static std::string action_type_to_string(LinkAnnotation::ActionType t) {
  switch (t) {
    case LinkAnnotation::GoTo: return "GoTo";
    case LinkAnnotation::GoToR: return "GoToR";
    case LinkAnnotation::Launch: return "Launch";
    case LinkAnnotation::URI: return "URI";
    case LinkAnnotation::Named: return "Named";
    case LinkAnnotation::JavaScript: return "JavaScript";
    default: return "Unknown";
  }
}

static std::string field_type_to_string(FieldType t) {
  switch (t) {
    case FieldType::Button: return "Button";
    case FieldType::Text: return "Text";
    case FieldType::Choice: return "Choice";
    case FieldType::Signature: return "Signature";
    default: return "Unknown";
  }
}

ToolResult query_annotations_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Parse annotations if not already done
  if (page.annotations.empty() && page.object_number > 0) {
    auto resolved = resolve_reference(*g_pdf_state.pdf, page.object_number, 0);
    if (resolved.success && resolved.value.type == Value::DICTIONARY) {
      parse_page_annotations(*g_pdf_state.pdf, page, resolved.value.dict);
    }
  }

  // Optional region filter
  bool has_region = args.has("x1") && args.has("y1") && args.has("x2") && args.has("y2");
  double rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
  if (has_region) {
    rx1 = args["x1"].get_number();
    ry1 = args["y1"].get_number();
    rx2 = args["x2"].get_number();
    ry2 = args["y2"].get_number();
    if (rx1 > rx2) std::swap(rx1, rx2);
    if (ry1 > ry2) std::swap(ry1, ry2);
  }

  JsonValue annots_arr = JsonValue::array();
  for (const auto& ann : page.annotations) {
    if (!ann) continue;

    // Check region overlap if specified
    if (has_region && ann->rect.size() >= 4) {
      double ax1 = ann->rect[0], ay1 = ann->rect[1];
      double ax2 = ann->rect[2], ay2 = ann->rect[3];
      // No overlap check
      if (ax2 < rx1 || ax1 > rx2 || ay2 < ry1 || ay1 > ry2) continue;
    }

    JsonValue ao = JsonValue::object();
    ao["type"] = JsonValue(annotation_type_to_string(ann->type));

    if (ann->rect.size() >= 4) {
      JsonValue rect = JsonValue::object();
      rect["x1"] = JsonValue(ann->rect[0]);
      rect["y1"] = JsonValue(ann->rect[1]);
      rect["x2"] = JsonValue(ann->rect[2]);
      rect["y2"] = JsonValue(ann->rect[3]);
      ao["rect"] = rect;
    }

    if (!ann->contents.empty()) ao["contents"] = JsonValue(ann->contents);
    if (!ann->name.empty()) ao["name"] = JsonValue(ann->name);

    // Type-specific fields
    if (auto* link = dynamic_cast<LinkAnnotation*>(ann.get())) {
      ao["actionType"] = JsonValue(action_type_to_string(link->action_type));
      if (!link->uri.empty()) ao["uri"] = JsonValue(link->uri);
    } else if (auto* widget = dynamic_cast<WidgetAnnotation*>(ann.get())) {
      ao["fieldType"] = JsonValue(field_type_to_string(widget->field_type));
      if (!widget->field_name.empty()) ao["fieldName"] = JsonValue(widget->field_name);
      if (!widget->field_value.empty()) ao["fieldValue"] = JsonValue(widget->field_value);
    } else if (auto* ft = dynamic_cast<FreeTextAnnotation*>(ann.get())) {
      if (!ft->default_appearance.empty()) ao["defaultAppearance"] = JsonValue(ft->default_appearance);
    }

    annots_arr.push_back(ao);
  }

  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);
  result["annotationCount"] = JsonValue(static_cast<int>(annots_arr.size()));
  result["annotations"] = annots_arr;
  return ToolResult::ok(result);
}

// ============================================================
// get_image_placements tool
// ============================================================

ToolResult get_image_placements_tool(const JsonValue& args) {
  if (!g_pdf_state.pdf) {
    return ToolResult::error("No PDF loaded. Call load_pdf first.");
  }
  if (!args.has("page")) {
    return ToolResult::error("Missing required parameter: 'page'");
  }

  int page_num = args["page"].get_int();
  if (page_num < 0 || page_num >= static_cast<int>(g_pdf_state.pdf->catalog.pages.size())) {
    return ToolResult::error("Page index out of range: " + std::to_string(page_num));
  }

  const auto& page = g_pdf_state.pdf->catalog.pages[page_num];

  // Parse image XObjects to know dimensions
  auto image_xobjects = parse_xobject_resources(*g_pdf_state.pdf, page.resources);

  // Decode content streams and parse for q/Q/cm/Do
  // CTM stack
  struct Matrix {
    double a, b, c, d, e, f;
    Matrix() : a(1), b(0), c(0), d(1), e(0), f(0) {}
    Matrix(double a_, double b_, double c_, double d_, double e_, double f_)
        : a(a_), b(b_), c(c_), d(d_), e(e_), f(f_) {}
    // Multiply: this = m * this (pre-multiply)
    Matrix concat(const Matrix& m) const {
      return Matrix(
          m.a * a + m.b * c,
          m.a * b + m.b * d,
          m.c * a + m.d * c,
          m.c * b + m.d * d,
          m.e * a + m.f * c + e,
          m.e * b + m.f * d + f);
    }
  };

  Matrix ctm;
  std::vector<Matrix> ctm_stack;
  std::vector<double> num_stack;

  struct ImagePlacement {
    std::string name;
    Matrix ctm;
  };
  std::vector<ImagePlacement> placements;

  // Get content stream data
  auto page_content = page.load_contents(*g_pdf_state.pdf);
  if (!page_content.success) {
    return ToolResult::error("Failed to load page content: " + page_content.error);
  }

  // Simple tokenizer over the content stream
  std::string stream(page_content.data.begin(), page_content.data.end());
  size_t pos = 0;
  size_t len = stream.size();

  auto skip_whitespace = [&]() {
    while (pos < len && (stream[pos] == ' ' || stream[pos] == '\n' ||
                         stream[pos] == '\r' || stream[pos] == '\t'))
      pos++;
  };

  std::function<bool(std::string&)> read_token = [&](std::string& token) -> bool {
    skip_whitespace();
    if (pos >= len) return false;
    token.clear();
    char ch = stream[pos];

    // Skip comments
    if (ch == '%') {
      while (pos < len && stream[pos] != '\n' && stream[pos] != '\r') pos++;
      return read_token(token);
    }

    // Skip strings (...)
    if (ch == '(') {
      int depth = 1;
      pos++;
      while (pos < len && depth > 0) {
        if (stream[pos] == '\\') { pos++; }
        else if (stream[pos] == '(') depth++;
        else if (stream[pos] == ')') depth--;
        pos++;
      }
      token = "(string)";
      return true;
    }

    // Skip hex strings <...>
    if (ch == '<' && pos + 1 < len && stream[pos + 1] != '<') {
      pos++;
      while (pos < len && stream[pos] != '>') pos++;
      if (pos < len) pos++;
      token = "<hex>";
      return true;
    }

    // Skip dict << ... >>
    if (ch == '<' && pos + 1 < len && stream[pos + 1] == '<') {
      pos += 2;
      int depth = 1;
      while (pos + 1 < len && depth > 0) {
        if (stream[pos] == '<' && stream[pos + 1] == '<') { depth++; pos += 2; }
        else if (stream[pos] == '>' && stream[pos + 1] == '>') { depth--; pos += 2; }
        else pos++;
      }
      token = "<<dict>>";
      return true;
    }

    // Skip arrays [...]
    if (ch == '[') {
      pos++;
      int depth = 1;
      while (pos < len && depth > 0) {
        if (stream[pos] == '[') depth++;
        else if (stream[pos] == ']') depth--;
        pos++;
      }
      token = "[array]";
      return true;
    }

    // Name /Xxx
    if (ch == '/') {
      pos++;
      while (pos < len && stream[pos] != ' ' && stream[pos] != '\n' &&
             stream[pos] != '\r' && stream[pos] != '\t' && stream[pos] != '/' &&
             stream[pos] != '[' && stream[pos] != '(' && stream[pos] != '<' &&
             stream[pos] != '{' && stream[pos] != '}') {
        token += stream[pos++];
      }
      token = "/" + token;
      return true;
    }

    // Number or operator
    size_t start = pos;
    while (pos < len && stream[pos] != ' ' && stream[pos] != '\n' &&
           stream[pos] != '\r' && stream[pos] != '\t' && stream[pos] != '/' &&
           stream[pos] != '[' && stream[pos] != '(' && stream[pos] != '<' &&
           stream[pos] != '{' && stream[pos] != '}') {
      pos++;
    }
    token = stream.substr(start, pos - start);
    return !token.empty();
  };

  std::string token;
  std::string last_name;  // last /Name seen (for Do operand)

  while (read_token(token)) {
    // Try parsing as number
    if (!token.empty() && (token[0] == '-' || token[0] == '+' || token[0] == '.' ||
                           (token[0] >= '0' && token[0] <= '9'))) {
      char* end = nullptr;
      double val = strtod(token.c_str(), &end);
      if (end && end != token.c_str()) {
        num_stack.push_back(val);
        continue;
      }
    }

    // Name
    if (!token.empty() && token[0] == '/') {
      last_name = token.substr(1);
      num_stack.clear();
      continue;
    }

    // Operators
    if (token == "q") {
      ctm_stack.push_back(ctm);
      num_stack.clear();
    } else if (token == "Q") {
      if (!ctm_stack.empty()) {
        ctm = ctm_stack.back();
        ctm_stack.pop_back();
      }
      num_stack.clear();
    } else if (token == "cm") {
      if (num_stack.size() >= 6) {
        size_t base = num_stack.size() - 6;
        Matrix m(num_stack[base], num_stack[base + 1], num_stack[base + 2],
                 num_stack[base + 3], num_stack[base + 4], num_stack[base + 5]);
        ctm = m.concat(ctm);
      }
      num_stack.clear();
    } else if (token == "Do") {
      if (!last_name.empty()) {
        ImagePlacement ip;
        ip.name = last_name;
        ip.ctm = ctm;
        placements.push_back(ip);
      }
      num_stack.clear();
    } else {
      num_stack.clear();
    }
  }

  // Build result
  JsonValue result = JsonValue::object();
  result["page"] = JsonValue(page_num);

  JsonValue arr = JsonValue::array();
  for (const auto& ip : placements) {
    // Only include if it's an image XObject
    auto it = image_xobjects.find(ip.name);
    if (it == image_xobjects.end()) continue;

    JsonValue obj = JsonValue::object();
    obj["name"] = JsonValue(ip.name);
    obj["imageWidth"] = JsonValue(it->second.width);
    obj["imageHeight"] = JsonValue(it->second.height);

    JsonValue ctm_arr = JsonValue::array();
    ctm_arr.push_back(JsonValue(ip.ctm.a));
    ctm_arr.push_back(JsonValue(ip.ctm.b));
    ctm_arr.push_back(JsonValue(ip.ctm.c));
    ctm_arr.push_back(JsonValue(ip.ctm.d));
    ctm_arr.push_back(JsonValue(ip.ctm.e));
    ctm_arr.push_back(JsonValue(ip.ctm.f));
    obj["ctm"] = ctm_arr;

    // Derived placement info
    obj["x"] = JsonValue(ip.ctm.e);
    obj["y"] = JsonValue(ip.ctm.f);
    obj["displayWidth"] = JsonValue(std::sqrt(ip.ctm.a * ip.ctm.a + ip.ctm.b * ip.ctm.b));
    obj["displayHeight"] = JsonValue(std::sqrt(ip.ctm.c * ip.ctm.c + ip.ctm.d * ip.ctm.d));

    arr.push_back(obj);
  }

  result["imagePlacements"] = arr;
  result["count"] = JsonValue(static_cast<int>(arr.size()));
  return ToolResult::ok(result);
}

// ============================================================
// Register all tools
// ============================================================

void register_all_tools() {
  auto& registry = get_tool_registry();

  // load_pdf
  {
    std::map<std::string, JsonValue> props;
    props["path"] = make_string_property("Path to PDF file (mutually exclusive with 'data')");
    props["data"] = make_string_property("Base64-encoded PDF data (mutually exclusive with 'path')");

    Tool tool("load_pdf",
              "Load a PDF document from file path or base64 data",
              make_object_schema("Load PDF parameters", props));
    registry.register_tool(tool, load_pdf_tool);
  }

  // get_page_count
  {
    Tool tool("get_page_count",
              "Get the total number of pages in the loaded PDF",
              make_object_schema("Get page count parameters", {}));
    registry.register_tool(tool, get_page_count_tool);
  }

  // extract_text
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Single page to extract (0-indexed)");
    props["start_page"] = make_number_property("Start page for range extraction (0-indexed)");
    props["end_page"] = make_number_property("End page for range extraction (0-indexed)");

    Tool tool("extract_text",
              "Extract text content from page(s)",
              make_object_schema("Extract text parameters", props));
    registry.register_tool(tool, extract_text_tool);
  }

  // get_page_info
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");

    Tool tool("get_page_info",
              "Get page dimensions and metadata",
              make_object_schema("Get page info parameters", props, {"page"}));
    registry.register_tool(tool, get_page_info_tool);
  }

  // get_metadata
  {
    Tool tool("get_metadata",
              "Get PDF document metadata (title, author, etc.)",
              make_object_schema("Get metadata parameters", {}));
    registry.register_tool(tool, get_metadata_tool);
  }

  // extract_text_layout
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");

    Tool tool("extract_text_layout",
              "Extract text with position and layout information",
              make_object_schema("Extract text layout parameters", props, {"page"}));
    registry.register_tool(tool, extract_text_layout_tool);
  }

  // find_text
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number to search (0-indexed)");
    props["query"] = make_string_property("Text to search for");

    Tool tool("find_text",
              "Search for text in a specific page",
              make_object_schema("Find text parameters", props, {"page", "query"}));
    registry.register_tool(tool, find_text_tool);
  }

  // search_text
  {
    std::map<std::string, JsonValue> props;
    props["query"] = make_string_property("Text to search for");
    props["page"] = make_number_property("Optional single page to search (0-indexed)");
    props["start_page"] = make_number_property("Optional first page for range search (0-indexed)");
    props["end_page"] = make_number_property("Optional last page for range search (0-indexed)");
    props["case_sensitive"] = make_bool_property("Case-sensitive search when true");
    props["fuzzy"] = make_bool_property("Include approximate matches when true");
    props["max_results"] = make_number_property("Maximum number of matches to return");

    Tool tool("search_text",
              "Search text across a page range and return match context, bounding boxes, "
              "highlight quads, score, fuzzy flag, and writing mode.",
              make_object_schema("Search text parameters", props, {"query"}));
    registry.register_tool(tool, search_text_tool);
  }

  // select_text
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["mode"] = make_string_property("Selection mode: 'rect' or 'range'");
    props["x1"] = make_number_property("Left X coordinate for rectangle selection");
    props["y1"] = make_number_property("Bottom Y coordinate for rectangle selection");
    props["x2"] = make_number_property("Right X coordinate for rectangle selection");
    props["y2"] = make_number_property("Top Y coordinate for rectangle selection");
    props["start"] = make_number_property("Reading-order text start offset for range selection");
    props["length"] = make_number_property("Reading-order text length for range selection");

    Tool tool("select_text",
              "Select text by page rectangle or reading-order range. Returns selected text, "
              "overall bounds, per-line/per-column quads, and writing mode metadata.",
              make_object_schema("Select text parameters", props, {"page"}));
    registry.register_tool(tool, select_text_tool);
  }

  // get_fonts
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed). If omitted, returns all fonts in document");

    Tool tool("get_fonts",
              "List fonts used in the document or a specific page",
              make_object_schema("Get fonts parameters", props));
    registry.register_tool(tool, get_fonts_tool);
  }

  // get_images
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");

    Tool tool("get_images",
              "List images in a specific page",
              make_object_schema("Get images parameters", props, {"page"}));
    registry.register_tool(tool, get_images_tool);
  }

  // close_pdf
  {
    Tool tool("close_pdf",
              "Close the currently loaded PDF and free resources",
              make_object_schema("Close PDF parameters", {}));
    registry.register_tool(tool, close_pdf_tool);
  }

  // query_region
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["x1"] = make_number_property("Left X coordinate in PDF points");
    props["y1"] = make_number_property("Bottom Y coordinate in PDF points");
    props["x2"] = make_number_property("Right X coordinate in PDF points");
    props["y2"] = make_number_property("Top Y coordinate in PDF points");

    Tool tool("query_region",
              "Extract PDF object info (text spans with bbox, font, direction/rotation, "
              "line grouping) for a specified coordinate region. Returns structured data "
              "useful for image recognition post-processing: text direction metadata, "
              "bounding boxes, font info, and page image resources.",
              make_object_schema("Query region parameters", props,
                                 {"page", "x1", "y1", "x2", "y2"}));
    registry.register_tool(tool, query_region_tool);
  }

  // get_page_structure
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");

    Tool tool("get_page_structure",
              "Get structured text layout (lines and words with bounding boxes, "
              "reading order, rotation, RTL detection) for a page. Lighter than "
              "extract_text_layout which returns per-character data.",
              make_object_schema("Get page structure parameters", props, {"page"}));
    registry.register_tool(tool, get_page_structure_tool);
  }

  // query_annotations
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["x1"] = make_number_property("Optional left X coordinate to filter by region");
    props["y1"] = make_number_property("Optional bottom Y coordinate to filter by region");
    props["x2"] = make_number_property("Optional right X coordinate to filter by region");
    props["y2"] = make_number_property("Optional top Y coordinate to filter by region");

    Tool tool("query_annotations",
              "List annotations on a page, optionally filtered by region. Returns "
              "type, rect, contents, and type-specific fields (URI for links, "
              "field info for widgets, etc.).",
              make_object_schema("Query annotations parameters", props, {"page"}));
    registry.register_tool(tool, query_annotations_tool);
  }

  // get_image_placements
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");

    Tool tool("get_image_placements",
              "Get placement info for all images on a page. Returns image name, "
              "native dimensions, CTM matrix, and derived display position/size.",
              make_object_schema("Get image placements parameters", props, {"page"}));
    registry.register_tool(tool, get_image_placements_tool);
  }

  // render_page_for_llm
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["dpi"] = make_number_property("Render DPI (36-300, default 96)");

    Tool tool("render_page_for_llm",
              "Render a page to a bounded PNG for LLM vision",
              make_object_schema("Render page for LLM parameters", props, {"page"}));
    registry.register_tool(tool, render_page_for_llm_tool);
  }

  // get_rag_metadata
  {
    Tool tool("get_rag_metadata",
              "Get retrieval metadata for the loaded PDF",
              make_object_schema("RAG metadata parameters", {}));
    registry.register_tool(tool, get_rag_metadata_tool);
  }

  // get_page_chunks
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["chunk_chars"] = make_number_property("Target chunk size in Unicode scalars");
    props["overlap_chars"] = make_number_property("Overlap size in Unicode scalars");

    Tool tool("get_page_chunks",
              "Chunk a page into retrieval units with citations",
              make_object_schema("Page chunks parameters", props, {"page"}));
    registry.register_tool(tool, get_page_chunks_tool);
  }

  // get_document_chunks
  {
    std::map<std::string, JsonValue> props;
    props["start_page"] = make_number_property("First page (0-indexed)");
    props["end_page"] = make_number_property("Last page (0-indexed)");
    props["chunk_chars"] = make_number_property("Target chunk size in Unicode scalars");
    props["overlap_chars"] = make_number_property("Overlap size in Unicode scalars");
    props["include_tables"] = make_bool_property("Include table chunks");

    Tool tool("get_document_chunks",
              "Chunk a page range into retrieval units with citations",
              make_object_schema("Document chunks parameters", props));
    registry.register_tool(tool, get_document_chunks_tool);
  }

  // get_rag_table
  {
    std::map<std::string, JsonValue> props;
    props["page"] = make_number_property("Page number (0-indexed)");
    props["format"] = make_string_property("Output format: markdown, csv, json, or html");

    Tool tool("get_rag_table",
              "Extract tables from a page for retrieval",
              make_object_schema("RAG table parameters", props, {"page"}));
    registry.register_tool(tool, get_rag_table_tool);
  }

  // build_rag_context
  {
    std::map<std::string, JsonValue> props;
    props["query"] = make_string_property("Optional query for prioritization");
    props["max_tokens"] = make_number_property("Token budget using Unicode scalar counts");
    props["start_page"] = make_number_property("First page (0-indexed)");
    props["end_page"] = make_number_property("Last page (0-indexed)");

    Tool tool("build_rag_context",
              "Build a token-budgeted RAG context with citations",
              make_object_schema("Build RAG context parameters", props));
    registry.register_tool(tool, build_rag_context_tool);
  }
}

}  // namespace mcp
}  // namespace nanopdf
