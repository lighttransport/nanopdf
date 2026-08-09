// SPDX-License-Identifier: Apache-2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "../../src/c/nanopdf_write.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK_OK(expr)                                                        \
  do {                                                                        \
    status = (expr);                                                          \
    if (status != NANOPDF_STATUS_OK) {                                        \
      fprintf(stderr, "%s failed: %s\n", #expr,                               \
              nanopdf_context_last_error(context));                           \
      goto cleanup;                                                           \
    }                                                                         \
  } while (0)

int main(int argc, char** argv) {
  const char* output_path = (argc > 1) ? argv[1] : "nanopdf_c_writer_demo.pdf";
  static const unsigned char k_attachment_data[] =
      "Created by the nanopdf C writer demo.\n";
  nanopdf_status status = NANOPDF_STATUS_OK;
  nanopdf_context* context = NULL;
  nanopdf_writer* writer = NULL;
  nanopdf_page_builder* page = NULL;
  nanopdf_writer_table* table = NULL;
  nanopdf_context_options context_options;
  nanopdf_link_config link_config = {0};
  nanopdf_layer_config layer_config = {0};
  nanopdf_bookmark_config bookmark_config = {0};
  nanopdf_attachment_config attachment_config = {0};
  nanopdf_writer_table_cell banner_cell;
  nanopdf_writer_table_cell detail_cells[2];
  nanopdf_writer_table_row detail_row;
  int bookmark_id = -1;
  char* font_name = NULL;
  char* layer_name = NULL;
  const char* header_cells[] = {"Capability", "Status"};
  const double column_widths[] = {92.0, 92.0};

  nanopdf_default_context_options(&context_options);
  nanopdf_default_writer_table_cell(&banner_cell);
  nanopdf_default_writer_table_cell(&detail_cells[0]);
  nanopdf_default_writer_table_cell(&detail_cells[1]);
  nanopdf_default_writer_table_row(&detail_row);

  CHECK_OK(nanopdf_context_create(&context_options, &context));
  CHECK_OK(nanopdf_writer_create(context, &writer));
  CHECK_OK(nanopdf_writer_set_title(writer, "nanopdf C writer demo"));
  CHECK_OK(nanopdf_writer_set_author(writer, "nanopdf"));
  CHECK_OK(nanopdf_writer_add_standard_font(
      writer, NANOPDF_STANDARD_FONT_HELVETICA, &font_name));

  layer_config.name = "Overlay";
  layer_config.visible = 1;
  layer_config.printable = 1;
  layer_config.locked = 0;
  CHECK_OK(nanopdf_writer_add_layer_config(writer, &layer_config, &layer_name));

  attachment_config.filename = "demo-note.txt";
  attachment_config.description = "Attachment added from the C writer example";
  attachment_config.mime_type = "text/plain";
  attachment_config.data = k_attachment_data;
  attachment_config.size = sizeof(k_attachment_data) - 1;
  attachment_config.use_compression = 0;
  CHECK_OK(nanopdf_writer_add_attachment(writer, &attachment_config));

  CHECK_OK(nanopdf_writer_begin_page(writer, 320.0, 220.0, &page));
  CHECK_OK(nanopdf_page_builder_set_line_width(page, 1.5));
  CHECK_OK(nanopdf_page_builder_set_stroke_color_rgb(page, 0.15, 0.2, 0.4));
  CHECK_OK(nanopdf_page_builder_rectangle(page, 18.0, 18.0, 284.0, 184.0));
  CHECK_OK(nanopdf_page_builder_stroke(page));

  CHECK_OK(nanopdf_page_builder_begin_text(page));
  CHECK_OK(nanopdf_page_builder_set_font(page, font_name, 18.0));
  CHECK_OK(nanopdf_page_builder_show_text_at(
      page, 24.0, 184.0, "nanopdf C writer"));
  CHECK_OK(nanopdf_page_builder_set_font(page, font_name, 10.0));
  CHECK_OK(nanopdf_page_builder_show_text_at(
      page, 24.0, 166.0, "Shapes, links, layers, attachments, and styled tables"));
  CHECK_OK(nanopdf_page_builder_end_text(page));

  CHECK_OK(nanopdf_page_builder_begin_layer(page, layer_name));
  CHECK_OK(nanopdf_page_builder_set_fill_color_rgb(page, 0.86, 0.93, 1.0));
  CHECK_OK(nanopdf_page_builder_circle(page, 274.0, 176.0, 18.0));
  CHECK_OK(nanopdf_page_builder_fill(page));
  CHECK_OK(nanopdf_page_builder_end_layer(page));

  link_config.x = 24.0;
  link_config.y = 154.0;
  link_config.width = 160.0;
  link_config.height = 12.0;
  link_config.action = NANOPDF_LINK_ACTION_URI;
  link_config.uri = "https://github.com/lighttransport/nanopdf";
  link_config.show_border = 1;
  CHECK_OK(nanopdf_page_builder_add_link_config(page, &link_config));

  CHECK_OK(nanopdf_writer_table_create(context, &table));
  CHECK_OK(nanopdf_writer_table_set_position(table, 24.0, 34.0));
  CHECK_OK(nanopdf_writer_table_set_width(table, 184.0));
  CHECK_OK(nanopdf_writer_table_set_column_widths(table, column_widths, 2));
  CHECK_OK(nanopdf_writer_table_set_font(table, font_name, 10.0));
  CHECK_OK(nanopdf_writer_table_add_header_row(table, header_cells, 2));

  banner_cell.text = "Config-driven link and table APIs";
  banner_cell.colspan = 2;
  banner_cell.style.align = NANOPDF_TABLE_CELL_ALIGN_CENTER;
  banner_cell.style.has_background = 1;
  banner_cell.style.bg_r = 0.9;
  banner_cell.style.bg_g = 0.96;
  banner_cell.style.bg_b = 0.9;
  CHECK_OK(nanopdf_writer_table_add_row_cells(table, &banner_cell, 1));

  detail_cells[0].text = "Writer parity";
  detail_cells[0].style.font_name = font_name;
  detail_cells[0].style.font_size = 11.0;
  detail_cells[0].style.text_r = 0.1;
  detail_cells[0].style.text_g = 0.1;
  detail_cells[0].style.text_b = 0.45;
  detail_cells[1].text = "Expanded";
  detail_cells[1].style.font_name = font_name;
  detail_cells[1].style.font_size = 11.0;
  detail_cells[1].style.has_background = 1;
  detail_cells[1].style.bg_r = 1.0;
  detail_cells[1].style.bg_g = 0.95;
  detail_cells[1].style.bg_b = 0.85;
  detail_row.cells = detail_cells;
  detail_row.cell_count = 2;
  detail_row.height = 24.0;
  detail_row.row_style.align = NANOPDF_TABLE_CELL_ALIGN_CENTER;
  CHECK_OK(nanopdf_writer_table_add_row_config(table, &detail_row));
  CHECK_OK(nanopdf_page_builder_draw_table(page, table));

  CHECK_OK(nanopdf_page_builder_close(page));
  page = NULL;

  bookmark_config.title = "Demo page";
  bookmark_config.page_index = 0;
  bookmark_config.dest_y = 200.0;
  bookmark_config.open = 1;
  bookmark_config.bold = 1;
  bookmark_config.italic = 0;
  CHECK_OK(nanopdf_writer_add_bookmark_config(writer, &bookmark_config, &bookmark_id));

  CHECK_OK(nanopdf_writer_write_file(writer, output_path));
  printf("Wrote %s\n", output_path);

cleanup:
  if (page) {
    nanopdf_page_builder_discard(page);
  }
  if (table) {
    nanopdf_writer_table_destroy(table);
  }
  if (layer_name) {
    nanopdf_free(context, layer_name);
  }
  if (font_name) {
    nanopdf_free(context, font_name);
  }
  if (writer) {
    nanopdf_writer_destroy(writer);
  }
  if (context) {
    nanopdf_context_destroy(context);
  }

  return (status == NANOPDF_STATUS_OK) ? 0 : 1;
}
