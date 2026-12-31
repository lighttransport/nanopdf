#include "mcp-tools.hh"

#include <cassert>
#include <iostream>
#include <string>

using namespace nanopdf::mcp;

static void check(bool cond, const std::string& msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

int main() {
  register_all_tools();
  auto& reg = get_tool_registry();

  JsonValue load = JsonValue::object();
  load["path"] = JsonValue(std::string("tests/fixtures/report/report.pdf"));
  auto loaded = reg.call_tool("load_pdf", load);
  check(loaded.success, "load_pdf");

  JsonValue meta_args = JsonValue::object();
  auto meta = reg.call_tool("get_rag_metadata", meta_args);
  check(meta.success, "get_rag_metadata");
  std::string meta_text = meta.content[0]["text"].get_string();
  check(meta_text.find("\"pageCount\":3") != std::string::npos, "metadata page count");

  JsonValue page_chunks = JsonValue::object();
  page_chunks["page"] = JsonValue(0);
  page_chunks["chunk_chars"] = JsonValue(300);
  auto chunks = reg.call_tool("get_page_chunks", page_chunks);
  check(chunks.success, "get_page_chunks");
  std::string chunks_text = chunks.content[0]["text"].get_string();
  check(chunks_text.find("\"chunkCount\"") != std::string::npos, "page chunks schema");
  check(chunks_text.find("rises and falls twice a day") != std::string::npos, "page chunks text");

  JsonValue doc_chunks = JsonValue::object();
  doc_chunks["start_page"] = JsonValue(0);
  doc_chunks["end_page"] = JsonValue(2);
  auto dchunks = reg.call_tool("get_document_chunks", doc_chunks);
  check(dchunks.success, "get_document_chunks");
  std::string dchunks_text = dchunks.content[0]["text"].get_string();
  check(dchunks_text.find("\"chunkCount\"") != std::string::npos, "document chunks schema");
  check(dchunks_text.find("lighthouse") != std::string::npos, "document chunks text");
  // The line at the top of every page is left out.
  check(dchunks_text.find("\"suppressedMargins\":1") != std::string::npos, "margins");
  check(dchunks_text.find("\"text\":\"Tides in the harbour") != std::string::npos, "margin text");

  JsonValue table = JsonValue::object();
  table["page"] = JsonValue(1);
  table["format"] = JsonValue("csv");
  auto tables = reg.call_tool("get_rag_table", table);
  check(tables.success, "get_rag_table");
  std::string tables_text = tables.content[0]["text"].get_string();
  check(tables_text.find("\"tableCount\":1") != std::string::npos, "one table");
  check(tables_text.find("\"cols\":3") != std::string::npos, "table columns");
  check(tables_text.find("\\\"May \\\",\\\"398 \\\",\\\"101\\\"") != std::string::npos, "table cells");

  JsonValue ctx = JsonValue::object();
  ctx["max_tokens"] = JsonValue(500);
  ctx["query"] = JsonValue("lighthouse");
  auto context = reg.call_tool("build_rag_context", ctx);
  check(context.success, "build_rag_context");
  std::string context_text = context.content[0]["text"].get_string();
  check(context_text.find("\"context\"") != std::string::npos, "context schema");
  // The page with the word comes before the others.
  check(context_text.find("old lighthouse") < context_text.find("rises and falls"),
        "context order");
  check(context_text.find("\"citations\"") != std::string::npos, "context citations");

  JsonValue render = JsonValue::object();
  render["page"] = JsonValue(0);
  render["dpi"] = JsonValue(72);
  auto image = reg.call_tool("render_page_for_llm", render);
  check(image.success, "render_page_for_llm");
  std::string image_text = image.content[0]["text"].get_string();
  check(image_text.find("\"data\"") != std::string::npos, "render image data");

  check(image_text.find("iVBORw0KGgo") != std::string::npos, "render image is a PNG");

  std::cout << "MCP RAG tools: OK\n";
  return 0;
}
