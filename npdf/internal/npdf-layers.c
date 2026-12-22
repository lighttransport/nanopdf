/* SPDX-License-Identifier: Apache-2.0
 * npdf-layers — optional content visibility
 */
#include "npdf-layers.h"

#include <stdlib.h>
#include <string.h>

/* Copy dict[key], following a reference; undefined if missing. */
static void npdf_layers_entry(npdf_document *doc, const npdf_value *dict,
                              const char *__null_terminated key,
                              npdf_value *out) {
  npdf_value_init(out);
  if (dict->kind != NPDF_VALUE_DICT) return;
  const npdf_value *_Nullable v = npdf_value_dict_get_const(dict, key);
  if (!v) return;
  if (v->kind != NPDF_VALUE_REFERENCE) {
    npdf_value_copy(out, v);
    return;
  }
  npdf_resolved_object ro;
  npdf_document_load_object(doc, v->ref.object_number, v->ref.generation, &ro);
  if (ro.success) npdf_value_move(out, &ro.value);
  npdf_resolved_object_destroy(&ro);
}

static int npdf_layers_is_name(const npdf_value *_Nullable v,
                               const char *__null_terminated name) {
  if (!v || v->kind != NPDF_VALUE_NAME) return 0;
  const char *_Nullable __null_terminated have = npdf_value_name(v);
  return have && strcmp(have, name) == 0;
}

void npdf_layers_load(npdf_document *doc, npdf_layers *out) {
  uint32_t root = npdf_document_root_object(doc);
  if (!root) return;
  npdf_resolved_object catalog;
  npdf_document_load_object(doc, root, 0, &catalog);
  npdf_value props, config, base, listed;
  npdf_value_init(&props);
  npdf_value_init(&config);
  npdf_value_init(&base);
  npdf_value_init(&listed);
  if (catalog.success)
    npdf_layers_entry(doc, &catalog.value, "OCProperties", &props);
  if (props.kind == NPDF_VALUE_DICT) {
    out->present = 1;
    npdf_layers_entry(doc, &props, "D", &config);
    npdf_layers_entry(doc, &config, "BaseState", &base);
    out->base_off = npdf_layers_is_name(&base, "OFF");
    npdf_layers_entry(doc, &config, out->base_off ? "ON" : "OFF", &listed);
  }
  if (listed.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&listed) > 0) {
    size_t n = npdf_value_array_length(&listed);
    uint32_t *_Owned _Nullable numbers = (uint32_t *)calloc(n, sizeof(uint32_t));
    if (numbers) {
      size_t count = 0;
      for (size_t i = 0; i < n; ++i) {
        const npdf_value *_Nullable v = npdf_value_array_get_const(&listed, i);
        if (v && v->kind == NPDF_VALUE_REFERENCE)
          numbers[count++] = v->ref.object_number;
      }
      free(_Take(out->listed));
      out->cap = n;
      out->listed = numbers;
      out->count = count;
    }
  }
  npdf_value_destroy(&props);
  npdf_value_destroy(&config);
  npdf_value_destroy(&base);
  npdf_value_destroy(&listed);
  npdf_resolved_object_destroy(&catalog);
}

void npdf_layers_destroy(npdf_layers *_Empties layers) {
  free(_Take(layers->listed));
  layers->cap = 0;
  layers->listed = NULL;
  layers->count = 0;
}

static int npdf_layers_group_on(const npdf_layers *layers, uint32_t number) {
  const uint32_t *_Nullable __bidi_indexable listed = layers->listed;
  for (size_t i = 0; listed && i < layers->count; ++i)
    if (listed[i] == number) return layers->base_off;
  return !layers->base_off;
}

/* Visibility expression: a group, or [/And|/Or|/Not operand...]. `budget`
 * bounds the work on expressions that share parts or contain themselves. */
static int npdf_layers_expression(npdf_document *doc, const npdf_layers *layers,
                                  const npdf_value *e, int depth, int *budget) {
  if (depth > 16 || --*budget < 0) return 1;
  if (e->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(doc, e->ref.object_number, e->ref.generation, &ro);
    int on = ro.success && ro.value.kind == NPDF_VALUE_ARRAY
                 ? npdf_layers_expression(doc, layers, &ro.value, depth + 1, budget)
                 : npdf_layers_group_on(layers, e->ref.object_number);
    npdf_resolved_object_destroy(&ro);
    return on;
  }
  if (e->kind != NPDF_VALUE_ARRAY || npdf_value_array_length(e) < 2) return 1;
  const npdf_value *_Nullable op = npdf_value_array_get_const(e, 0);
  const int all = npdf_layers_is_name(op, "And");
  const int invert = npdf_layers_is_name(op, "Not");
  size_t n = invert ? 2 : npdf_value_array_length(e);
  for (size_t i = 1; i < n; ++i) {
    const npdf_value *_Nullable part = npdf_value_array_get_const(e, i);
    int on = part ? npdf_layers_expression(doc, layers, part, depth + 1, budget) : 1;
    if (invert) return !on;
    if (on != all) return on; /* decided */
  }
  return all;
}

/* Membership dictionary: an expression, or a policy over some groups. */
static int npdf_layers_member_visible(npdf_document *doc,
                                      const npdf_layers *layers,
                                      const npdf_value *dict) {
  npdf_value expression, policy;
  npdf_layers_entry(doc, dict, "VE", &expression);
  npdf_layers_entry(doc, dict, "P", &policy);
  int visible = 1;
  if (expression.kind == NPDF_VALUE_ARRAY) {
    int budget = 10000;
    visible = npdf_layers_expression(doc, layers, &expression, 0, &budget);
  } else {
    const npdf_value *_Nullable groups = npdf_value_dict_get_const(dict, "OCGs");
    size_t on = 0, off = 0;
    npdf_value list;
    npdf_layers_entry(doc, dict, "OCGs", &list);
    if (list.kind == NPDF_VALUE_ARRAY) {
      for (size_t i = 0; i < npdf_value_array_length(&list); ++i) {
        const npdf_value *_Nullable g = npdf_value_array_get_const(&list, i);
        if (!g || g->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_layers_group_on(layers, g->ref.object_number))
          ++on;
        else
          ++off;
      }
    } else if (groups && groups->kind == NPDF_VALUE_REFERENCE &&
               list.kind == NPDF_VALUE_DICT) {
      if (npdf_layers_group_on(layers, groups->ref.object_number))
        ++on;
      else
        ++off;
    }
    npdf_value_destroy(&list);
    if (on + off > 0) {
      if (npdf_layers_is_name(&policy, "AllOn"))
        visible = off == 0;
      else if (npdf_layers_is_name(&policy, "AnyOff"))
        visible = off > 0;
      else if (npdf_layers_is_name(&policy, "AllOff"))
        visible = on == 0;
      else /* AnyOn */
        visible = on > 0;
    }
  }
  npdf_value_destroy(&expression);
  npdf_value_destroy(&policy);
  return visible;
}

int npdf_layers_visible(npdf_document *doc, const npdf_layers *layers,
                        const npdf_value *oc) {
  if (!layers->present) return 1;
  if (oc->kind == NPDF_VALUE_DICT)
    return npdf_layers_member_visible(doc, layers, oc);
  if (oc->kind != NPDF_VALUE_REFERENCE) return 1;
  npdf_resolved_object ro;
  npdf_document_load_object(doc, oc->ref.object_number, oc->ref.generation, &ro);
  int visible = 1;
  if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
    if (npdf_layers_is_name(npdf_value_dict_get_const(&ro.value, "Type"), "OCMD"))
      visible = npdf_layers_member_visible(doc, layers, &ro.value);
    else
      visible = npdf_layers_group_on(layers, oc->ref.object_number);
  }
  npdf_resolved_object_destroy(&ro);
  return visible;
}
