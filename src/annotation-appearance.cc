// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.

#include "annotation-appearance.hh"

#include <algorithm>
#include <cstdlib>
#include <string>

#include "npdf-annot-appearance.h"
#include "npdf-document.h"
#include "npdf-std-widths.h"

namespace nanopdf {

namespace {

constexpr uint32_t kHidden = 1u << 1, kNoView = 1u << 5;

Value from_c(const npdf_value& from, int depth = 0) {
  Value to;
  if (depth > 32) return to;
  switch (from.kind) {
    case NPDF_VALUE_BOOL:
      to.type = Value::BOOLEAN;
      to.boolean = from.boolean != 0;
      break;
    case NPDF_VALUE_NUMBER:
      to.type = Value::NUMBER;
      to.number = from.is_integer ? static_cast<double>(from.integer) : from.real;
      break;
    case NPDF_VALUE_STRING:
      to.type = Value::STRING;
      if (from.str.data) {
        to.str.assign(reinterpret_cast<const char*>(from.str.data), from.str.size);
      }
      break;
    case NPDF_VALUE_NAME:
      to.type = Value::NAME;
      if (from.name) to.name = from.name;
      break;
    case NPDF_VALUE_ARRAY:
      to.type = Value::ARRAY;
      for (size_t i = 0; i < from.array.count; ++i) {
        to.array.push_back(from_c(from.array.items[i], depth + 1));
      }
      break;
    case NPDF_VALUE_DICT:
      to.type = Value::DICTIONARY;
      for (size_t i = 0; i < from.dict.count; ++i) {
        const npdf_dict_entry& entry = from.dict.entries[i];
        if (entry.key) to.dict[entry.key] = from_c(entry.value, depth + 1);
      }
      break;
    case NPDF_VALUE_REFERENCE:
      to.type = Value::REFERENCE;
      to.ref_object_number = from.ref.object_number;
      to.ref_generation_number = from.ref.generation;
      break;
    default:
      break;
  }
  return to;
}

}  // namespace

struct AnnotationAppearances::Opened {
  npdf_document* doc = nullptr;
  npdf_value acroform = {};

  ~Opened() {
    npdf_value_destroy(&acroform);
    if (doc) npdf_document_close(doc);
  }

  // By the metrics of the standard fonts, which nearly all forms use.
  static double measure(void* self, const npdf_value* resources, const char* font, uint8_t code) {
    npdf_document* doc = static_cast<Opened*>(self)->doc;
    std::string base = "Helvetica";
    auto entry = [doc](const npdf_value* dict, const char* key, npdf_resolved_object* loaded) {
      const npdf_value* value = dict ? npdf_value_dict_get_const(dict, key) : nullptr;
      if (value && value->kind == NPDF_VALUE_REFERENCE) {
        npdf_document_load_object(doc, value->ref.object_number, value->ref.generation, loaded);
        value = loaded->success ? &loaded->value : nullptr;
      }
      return value;
    };
    npdf_resolved_object fonts = {}, one = {}, name = {};
    const npdf_value* found = entry(entry(resources, "Font", &fonts), font, &one);
    const npdf_value* base_font = entry(found, "BaseFont", &name);
    if (base_font && base_font->kind == NPDF_VALUE_NAME && base_font->name) base = base_font->name;
    npdf_resolved_object_destroy(&name);
    npdf_resolved_object_destroy(&one);
    npdf_resolved_object_destroy(&fonts);

    auto has = [&](const char* what) { return base.find(what) != std::string::npos; };
    if (has("Cour")) return 0.6;
    const bool bold = has("Bold") || base == "HeBo" || base == "TiBo";
    const bool slanted = has("Italic") || has("Oblique");
    const int column = has("Times") || base.compare(0, 2, "Ti") == 0
                           ? 3 + (bold ? 1 : 0) + (slanted ? 2 : 0)
                           : 1 + (bold ? 1 : 0);
    for (const auto& row : kStdWidths) {
      if (row[0] == code) return row[column] / 1000.0;
    }
    return 0.5;
  }
};

AnnotationAppearances::AnnotationAppearances(const Pdf& pdf) : pdf_(pdf) {}
AnnotationAppearances::~AnnotationAppearances() = default;

bool AnnotationAppearances::is_shown(const Annotation& annotation) const {
  if (annotation.flags & (kHidden | kNoView)) return false;
  return annotation.oc.type == Value::UNDEFINED || optional_content_visible(pdf_, annotation.oc);
}

Value AnnotationAppearances::make(const Annotation& annotation) {
  Value form;
  // The frames that links may have are left out, as they always were.
  if (annotation.object_number == 0 || annotation.type == AnnotationType::Link ||
      annotation.type == AnnotationType::Popup || annotation.rect.size() < 4 || !pdf_.data) {
    return form;
  }
  if (!opened_) {
    opened_ = std::make_unique<Opened>();
    npdf_document_out out = {};
    npdf_document_open_password(pdf_.data, pdf_.data_size, pdf_.password.c_str(), &out);
    opened_->doc = out.doc;
    if (opened_->doc) npdf_annot_acroform(opened_->doc, &opened_->acroform);
  }
  if (!opened_->doc) return form;

  npdf_resolved_object object = {};
  npdf_document_load_object(opened_->doc, annotation.object_number, 0, &object);
  if (object.success && object.value.kind == NPDF_VALUE_DICT) {
    npdf_buffer content = {};
    npdf_value resources = {};
    if (npdf_annot_appearance(opened_->doc, &object.value, &opened_->acroform, Opened::measure,
                              opened_.get(), &content, &resources) &&
        !content.failed && content.data) {
      form.type = Value::STREAM;
      form.stream.data.assign(content.data, content.data + content.size);
      form.stream.dict["Resources"] = from_c(resources);
      Value box;
      box.type = Value::ARRAY;
      const auto& r = annotation.rect;
      for (double v : {std::min(r[0], r[2]), std::min(r[1], r[3]), std::max(r[0], r[2]),
                       std::max(r[1], r[3])}) {
        Value number;
        number.type = Value::NUMBER;
        number.number = v;
        box.array.push_back(number);
      }
      form.stream.dict["BBox"] = box;
    }
    npdf_value_destroy(&resources);
    std::free(content.data);
  }
  npdf_resolved_object_destroy(&object);
  return form;
}

}  // namespace nanopdf
