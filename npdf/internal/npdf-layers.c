/* SPDX-License-Identifier: Apache-2.0
 * npdf-layers — optional content visibility
 */
#include "npdf-layers.h"
#include "npdf-worklist.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-document-impl.h"
#include "npdf-imap.h"
#include "npdf-text-util.h"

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

/* ---- the list ---- */

/* Index of a group, or SIZE_MAX. */
static size_t npdf_layers_find(const npdf_document *doc, uint32_t number) {
  size_t index = SIZE_MAX;
  const npdf_imap_entry *_Nullable e = npdf_imap_get(&doc->layer_index, number);
  if (e) index = (size_t)e->v0;
  return index < doc->layer_total ? index : SIZE_MAX;
}

static int npdf_layers_reserve(npdf_document *doc) {
  if (doc->layer_total < doc->layer_cap) return 1;
  size_t cap = doc->layer_cap ? doc->layer_cap * 2 : 16;
  if (cap > 1u << 20) return 0;
  npdf_layer *_Owned _Nullable *_Owned _Nullable grown = calloc(cap, sizeof(*grown));
  if (!grown) return 0;
  if (doc->layers) {
    for (size_t i = 0; i < doc->layer_total; ++i) grown[i] = _Take(doc->layers[i]);
    free(_Take(doc->layers));
  }
  _Set(doc->layers, doc->layer_cap, grown, cap);
  return 1;
}

static npdf_layer *_Nullable layer_at(npdf_document *doc, size_t index) {
  if (!doc->layers || index >= doc->layer_total) return NULL;
  return doc->layers[index];
}

/* Append a group, unless it is known, or a heading (number 0). Returns its
 * index, or SIZE_MAX. */
static size_t npdf_layers_add(npdf_document *doc, uint32_t number, int depth, int listed) {
  if (number) {
    size_t known = npdf_layers_find(doc, number);
    if (known != SIZE_MAX) return known;
  }
  if (!npdf_layers_reserve(doc) || !doc->layers) return SIZE_MAX;
  size_t index = doc->layer_total;
  if (number) {
    if (!npdf_imap_set(&doc->layer_index, number, index, 0)) return SIZE_MAX;
  }
  npdf_layer *_Owned _Nullable layer = calloc(1, sizeof(*layer));
  if (!layer) return SIZE_MAX;
  layer->number = number;
  layer->depth = depth;
  layer->listed = listed;
  layer->on = layer->initial = !doc->layers_base_off;
  doc->layers[index] = _Take(layer);
  doc->layer_total = index + 1;
  return index;
}

static char *_Owned _Nullable __null_terminated npdf_layers_text(const npdf_value *v) {
  size_t n = v->kind == NPDF_VALUE_STRING ? npdf_value_string_size(v) : 0;
  if (!n) return npdf_pdf_string((const uint8_t *)"", 0);
  return npdf_pdf_string(npdf_bytes_view(npdf_value_string_data(v), n), n);
}

static void npdf_layers_add_heading(npdf_document *doc, const npdf_value *text, int depth) {
  char *_Owned _Nullable __null_terminated title = npdf_layers_text(text);
  size_t index = npdf_layers_add(doc, 0, depth, 1);
  npdf_layer *layer = index == SIZE_MAX ? NULL : layer_at(doc, index);
  if (!layer) {
    free(title);
    return;
  }
  free(_Take(layer->heading));
  layer->heading = title;
}

/* /Order: groups, and arrays of what is below the group before them or below
 * their first element, a title. `budget` bounds arrays that share parts. */
typedef struct _View {
  const npdf_value *list;
  const npdf_value *text;
  uint32_t number;
  uint16_t generation;
  int depth;
  int nesting;
  int kind; /* 0 list, 1 heading, 2 reference */
} npdf_layer_task;

__unsafe static void npdf_layers_order(npdf_document *doc, const npdf_value *list, int depth,
                              int nesting, int *budget) {
  if (!list || list->kind != NPDF_VALUE_ARRAY || nesting > 16) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  npdf_worklist_init(&cleanup, (size_t)1 << 18);
  npdf_layer_task *first = (npdf_layer_task *)malloc(sizeof(*first));
  if (!first) goto done;
  first->list = list;
  first->text = NULL;
  first->number = 0;
  first->generation = 0;
  first->depth = depth;
  first->nesting = nesting;
  first->kind = 0;
  if (!npdf_worklist_push(&stack, (uintptr_t)first)) {
    free(first);
    goto done;
  }
  while (stack.count) {
    npdf_layer_task *task =
        __unsafe_forge_single(npdf_layer_task *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *cur = task->list;
    const npdf_value *text = task->text;
    uint32_t number = task->number;
    uint16_t generation = task->generation;
    int dep = task->depth;
    int nest = task->nesting;
    int kind = task->kind;
    free(task);
    if (kind == 3) {
      if (--*budget < 0) goto done;
      continue;
    }
    if (kind == 1) {
      if (--*budget < 0) goto done;
      npdf_layers_add_heading(doc, text, dep);
      continue;
    }
    if (kind == 2) {
      if (--*budget < 0) goto done;
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) continue;
      npdf_document_load_object(doc, number, generation, ro);
      if (ro->success && ro->value.kind == NPDF_VALUE_ARRAY && nest + 1 <= 16) {
        npdf_layer_task *next = (npdf_layer_task *)malloc(sizeof(*next));
        if (next) {
          next->list = &ro->value;
          next->text = NULL;
          next->number = 0;
          next->generation = 0;
          next->depth = dep + 1;
          next->nesting = nest + 1;
          next->kind = 0;
          if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
        }
        if (!npdf_worklist_push(&cleanup, (uintptr_t)ro)) {
          npdf_resolved_object_destroy(ro);
          free(ro);
        }
      } else {
        if (ro->success && ro->value.kind == NPDF_VALUE_DICT)
          npdf_layers_add(doc, number, dep, 1);
        npdf_resolved_object_destroy(ro);
        free(ro);
      }
      continue;
    }
    if (cur->kind != NPDF_VALUE_ARRAY || nest > 16) continue;
    size_t n = npdf_value_array_length(cur);
    for (size_t i = n; i > 0; --i) {
      size_t idx = i - 1;
      const npdf_value *_Nullable item = npdf_value_array_get_const(cur, idx);
      if (!item) continue;
      npdf_layer_task *next = (npdf_layer_task *)malloc(sizeof(*next));
      if (!next) continue;
      next->list = NULL;
      next->text = NULL;
      next->number = 0;
      next->generation = 0;
      next->depth = dep;
      next->nesting = nest;
      next->kind = 0;
      if (item->kind == NPDF_VALUE_STRING) {
        if (idx == 0 && nest > 0) {
          next->kind = 1;
          next->text = item;
          next->depth = dep - 1;
          if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
        } else {
          /* String entries still consume budget in the recursive walk. */
          next->kind = 3;
          if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
        }
      } else if (item->kind == NPDF_VALUE_ARRAY) {
        next->kind = 0;
        next->list = item;
        next->depth = dep + 1;
        next->nesting = nest + 1;
        if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
      } else if (item->kind == NPDF_VALUE_REFERENCE) {
        next->kind = 2;
        next->number = item->ref.object_number;
        next->generation = item->ref.generation;
        next->depth = dep;
        next->nesting = nest;
        if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
      } else {
        next->kind = 3;
        if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
      }
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

typedef enum { LAYERS_KNOWN, LAYERS_SWITCHED, LAYERS_LOCKED } npdf_layers_role;

/* Go through an array of groups that says something about them. */
static void npdf_layers_list(npdf_document *doc, const npdf_value *dict,
                             const char *__null_terminated key, npdf_layers_role role) {
  npdf_value list;
  npdf_layers_entry(doc, dict, key, &list);
  size_t n = list.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&list) : 0;
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *_Nullable v = npdf_value_array_get_const(&list, i);
    if (!v || v->kind != NPDF_VALUE_REFERENCE) continue;
    size_t index = role == LAYERS_LOCKED
                       ? npdf_layers_find(doc, v->ref.object_number)
                       : npdf_layers_add(doc, v->ref.object_number, 0, 0);
    npdf_layer *layer = index == SIZE_MAX ? NULL : layer_at(doc, index);
    if (!layer) continue;
    if (role == LAYERS_SWITCHED) layer->on = layer->initial = doc->layers_base_off;
    if (role == LAYERS_LOCKED) layer->locked = 1;
  }
  npdf_value_destroy(&list);
}

/* /OCProperties and its default configuration; undefined if missing. */
static void npdf_layers_config(npdf_document *doc, npdf_value *props, npdf_value *config) {
  npdf_value_init(props);
  npdf_value_init(config);
  uint32_t root = npdf_document_root_object(doc);
  if (!root) return;
  npdf_resolved_object catalog;
  npdf_document_load_object(doc, root, 0, &catalog);
  if (catalog.success) npdf_layers_entry(doc, &catalog.value, "OCProperties", props);
  npdf_resolved_object_destroy(&catalog);
  npdf_layers_entry(doc, props, "D", config);
}

static void npdf_layers_build(npdf_document *doc) {
  if (doc->layers_built) return;
  doc->layers_built = 1;
  npdf_value props, config, base, order;
  npdf_layers_config(doc, &props, &config);
  npdf_layers_entry(doc, &config, "BaseState", &base);
  npdf_layers_entry(doc, &config, "Order", &order);
  if (props.kind == NPDF_VALUE_DICT) {
    int budget = 100000;
    doc->layers_present = 1;
    doc->layers_base_off = npdf_layers_is_name(&base, "OFF");
    npdf_layers_order(doc, &order, 0, 0, &budget);
    npdf_layers_list(doc, &props, "OCGs", LAYERS_KNOWN);
    doc->layer_count = doc->layer_total;
    npdf_layers_list(doc, &config, doc->layers_base_off ? "ON" : "OFF", LAYERS_SWITCHED);
    npdf_layers_list(doc, &config, "Locked", LAYERS_LOCKED);
  }
  npdf_value_destroy(&props);
  npdf_value_destroy(&config);
  npdf_value_destroy(&base);
  npdf_value_destroy(&order);
}

uint32_t npdf_document_layer_count(npdf_document *doc) {
  npdf_layers_build(doc);
  return (uint32_t)doc->layer_count;
}

int npdf_document_layer_info(npdf_document *doc, uint32_t index, npdf_layer_info *out) {
  npdf_memset_bytes(out, 0, sizeof(*out));
  npdf_layers_build(doc);
  if (index >= doc->layer_count || !doc->layers) return 0;
  const npdf_layer *_Nullable layer = doc->layers[index];
  if (!layer) return 0;
  out->object_number = layer->number;
  out->depth = layer->depth;
  out->heading = layer->number == 0;
  out->listed = layer->listed;
  out->visible = layer->on;
  out->initially_visible = layer->initial;
  out->locked = layer->locked;
  return 1;
}

static uint32_t npdf_layers_number(npdf_document *doc, uint32_t index) {
  npdf_layers_build(doc);
  if (index >= doc->layer_count || !doc->layers) return 0;
  const npdf_layer *_Nullable layer = doc->layers[index];
  return layer ? layer->number : 0;
}

char *_Owned _Nullable __null_terminated npdf_document_layer_name(npdf_document *doc,
                                                                           uint32_t index) {
  uint32_t number = npdf_layers_number(doc, index);
  if (index >= doc->layer_count) return NULL;
  if (!number) {
    const npdf_layer *_Nullable layer = doc->layers && index < doc->layer_count ? doc->layers[index] : NULL;
    const char *_Nullable __null_terminated title = layer ? layer->heading : NULL;
    npdf_buffer copy = {0};
    npdf_buffer_puts(&copy, title ? title : "");
    return npdf_buffer_take(&copy);
  }
  npdf_resolved_object group;
  npdf_value name;
  npdf_document_load_object(doc, number, 0, &group);
  npdf_value_init(&name);
  if (group.success) npdf_layers_entry(doc, &group.value, "Name", &name);
  char *_Owned _Nullable __null_terminated text = npdf_layers_text(&name);
  npdf_value_destroy(&name);
  npdf_resolved_object_destroy(&group);
  return text;
}

static void npdf_layers_switch(npdf_document *doc, uint32_t number, int on) {
  size_t index = npdf_layers_find(doc, number);
  npdf_layer *layer = index != SIZE_MAX ? layer_at(doc, index) : NULL;
  if (layer) layer->on = on;
}

/* Switch off what may not be shown along with a group. */
static void npdf_layers_exclude(npdf_document *doc, uint32_t number) {
  npdf_value props, config, sets;
  npdf_layers_config(doc, &props, &config);
  npdf_layers_entry(doc, &config, "RBGroups", &sets);
  size_t count = sets.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&sets) : 0;
  for (size_t i = 0; i < count; ++i) {
    const npdf_value *_Nullable item = npdf_value_array_get_const(&sets, i);
    npdf_value set;
    npdf_value_init(&set);
    if (item) npdf_resolve_copy(doc, item, &set);
    size_t n = set.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&set) : 0;
    int member = 0;
    for (int pass = 0; pass < 2; ++pass)
      for (size_t k = 0; k < n; ++k) {
        const npdf_value *_Nullable v = npdf_value_array_get_const(&set, k);
        if (!v || v->kind != NPDF_VALUE_REFERENCE) continue;
        if (pass == 0)
          member |= v->ref.object_number == number;
        else if (member && v->ref.object_number != number)
          npdf_layers_switch(doc, v->ref.object_number, 0);
      }
    npdf_value_destroy(&set);
  }
  npdf_value_destroy(&props);
  npdf_value_destroy(&config);
  npdf_value_destroy(&sets);
}

int npdf_document_set_layer_visible(npdf_document *doc, uint32_t index, int visible) {
  uint32_t number = npdf_layers_number(doc, index);
  if (!number) return 0;
  if (visible) npdf_layers_exclude(doc, number);
  npdf_layers_switch(doc, number, visible != 0);
  return 1;
}

void npdf_document_reset_layers(npdf_document *doc) {
  if (doc->layers)
    for (size_t i = 0; i < doc->layer_total; ++i) {
      npdf_layer *_Nullable layer = doc->layers[i];
      if (layer) layer->on = layer->initial;
    }
}

/* ---- visibility ---- */

int npdf_layers_present(npdf_document *doc) {
  npdf_layers_build(doc);
  return doc->layers_present;
}

static int npdf_layers_group_on(const npdf_document *doc, uint32_t number) {
  size_t index = npdf_layers_find(doc, number);
  if (index != SIZE_MAX && doc->layers && index < doc->layer_total) {
    const npdf_layer *_Nullable layer = doc->layers[index];
    if (layer) return layer->on;
  }
  return !doc->layers_base_off;
}

/* Visibility expression: a group, or [/And|/Or|/Not operand...]. `budget`
 * bounds the work on expressions that share parts or contain themselves. */
typedef struct {
  const npdf_value *_Unchecked e;
  npdf_value *_Nullable _Owned owned;
  int depth;
  int stage;
  int all;
  int invert;
  size_t n;
  size_t i;
} npdf_expr_frame;

static void npdf_expr_frame_drop(npdf_expr_frame *f) {
  npdf_value *_Nullable _Owned o = _Take(f->owned);
  if (o) {
    npdf_value_destroy(o);
    free(o);
  }
}

__unsafe static int npdf_layers_expression(npdf_document *doc, const npdf_value *root, int depth,
                                  int *budget) {
  npdf_expr_frame stack[20];
  int nf = 0;
  int result = 1;
  int have_result = 0;
  if (!root) return 1;
  stack[nf].e = root;
  stack[nf].owned = NULL;
  stack[nf].depth = depth;
  stack[nf].stage = 0;
  stack[nf].all = 0;
  stack[nf].invert = 0;
  stack[nf].n = 0;
  stack[nf].i = 0;
  nf++;
  while (nf > 0) {
    npdf_expr_frame *f = &stack[nf - 1];
    if (have_result) {
      have_result = 0;
      if (f->stage != 1) {
        result = 1;
        continue;
      }
      int child = result;
      if (f->invert) {
        result = !child;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
      } else if (child != f->all) {
        result = child;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
      } else {
        f->i++;
        if (f->i < f->n) {
          const npdf_value *part = npdf_value_array_get_const(f->e, f->i);
          if (!part) {
            result = 1;
            have_result = 1;
            continue;
          }
          if (nf >= 20 || f->depth + 1 > 16) {
            result = 1;
            have_result = 1;
            continue;
          }
          stack[nf].e = part;
          stack[nf].owned = NULL;
          stack[nf].depth = f->depth + 1;
          stack[nf].stage = 0;
          stack[nf].all = 0;
          stack[nf].invert = 0;
          stack[nf].n = 0;
          stack[nf].i = 0;
          nf++;
        } else {
          result = f->all;
          npdf_expr_frame_drop(f);
          nf--;
          have_result = 1;
        }
      }
      continue;
    }
    /* entering a frame */
    if (f->stage == 0) {
      if (f->depth > 16 || --*budget < 0) {
        result = 1;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
        continue;
      }
      const npdf_value *e = f->e;
      if (!e) {
        result = 1;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
        continue;
      }
      if (e->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object ro;
        npdf_document_load_object(doc, e->ref.object_number, e->ref.generation, &ro);
        if (ro.success && ro.value.kind == NPDF_VALUE_ARRAY && f->depth < 16) {
          npdf_value *_Nullable _Owned owned = (npdf_value *)calloc(1, sizeof(*owned));
          if (owned) {
            npdf_value_init(owned);
            npdf_value_move(owned, &ro.value);
            f->owned = _Take(owned);
            f->e = owned;
            f->depth++;
            (void)budget;
            npdf_resolved_object_destroy(&ro);
            continue;
          }
        }
        int on = ro.success && ro.value.kind == NPDF_VALUE_ARRAY
                     ? 1
                     : npdf_layers_group_on(doc, e->ref.object_number);
        npdf_resolved_object_destroy(&ro);
        result = on;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
        continue;
      }
      if (e->kind != NPDF_VALUE_ARRAY || npdf_value_array_length(e) < 2) {
        result = 1;
        npdf_expr_frame_drop(f);
        nf--;
        have_result = 1;
        continue;
      }
      const npdf_value *_Nullable op = npdf_value_array_get_const(e, 0);
      f->all = npdf_layers_is_name(op, "And");
      f->invert = npdf_layers_is_name(op, "Not");
      f->n = f->invert ? 2 : npdf_value_array_length(e);
      f->i = 1;
      f->stage = 1;
      const npdf_value *part = npdf_value_array_get_const(e, 1);
      if (!part || nf >= 20) {
        result = 1;
        have_result = 1;
        continue;
      }
      stack[nf].e = part;
      stack[nf].owned = NULL;
      stack[nf].depth = f->depth + 1;
      stack[nf].stage = 0;
      stack[nf].all = 0;
      stack[nf].invert = 0;
      stack[nf].n = 0;
      stack[nf].i = 0;
      nf++;
    }
  }
  return result;
}

/* Membership dictionary: an expression, or a policy over some groups. */
static int npdf_layers_member_visible(npdf_document *doc,
    const npdf_value *dict) {
  npdf_value expression, policy;
  npdf_layers_entry(doc, dict, "VE", &expression);
  npdf_layers_entry(doc, dict, "P", &policy);
  int visible = 1;
  if (expression.kind == NPDF_VALUE_ARRAY) {
    int budget = 10000;
    visible = npdf_layers_expression(doc, &expression, 0, &budget);
  } else {
    const npdf_value *_Nullable groups = npdf_value_dict_get_const(dict, "OCGs");
    size_t on = 0, off = 0;
    npdf_value list;
    npdf_layers_entry(doc, dict, "OCGs", &list);
    if (list.kind == NPDF_VALUE_ARRAY) {
      for (size_t i = 0; i < npdf_value_array_length(&list); ++i) {
        const npdf_value *_Nullable g = npdf_value_array_get_const(&list, i);
        if (!g || g->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_layers_group_on(doc, g->ref.object_number))
          ++on;
        else
          ++off;
      }
    } else if (groups && groups->kind == NPDF_VALUE_REFERENCE &&
               list.kind == NPDF_VALUE_DICT) {
      if (npdf_layers_group_on(doc, groups->ref.object_number))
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

int npdf_layers_visible(npdf_document *doc, 
                        const npdf_value *oc) {
  if (!npdf_layers_present(doc)) return 1;
  if (oc->kind == NPDF_VALUE_DICT)
    return npdf_layers_member_visible(doc, oc);
  if (oc->kind != NPDF_VALUE_REFERENCE) return 1;
  npdf_resolved_object ro;
  npdf_document_load_object(doc, oc->ref.object_number, oc->ref.generation, &ro);
  int visible = 1;
  if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
    if (npdf_layers_is_name(npdf_value_dict_get_const(&ro.value, "Type"), "OCMD"))
      visible = npdf_layers_member_visible(doc, &ro.value);
    else
      visible = npdf_layers_group_on(doc, oc->ref.object_number);
  }
  npdf_resolved_object_destroy(&ro);
  return visible;
}

int npdf_layers_named_visible(npdf_document *doc, const npdf_value *_Nullable resources,
                              const char *__null_terminated name) {
  if (!resources || resources->kind != NPDF_VALUE_DICT || !npdf_layers_present(doc)) return 1;
  npdf_value properties;
  npdf_layers_entry(doc, resources, "Properties", &properties);
  const npdf_value *_Nullable oc = properties.kind == NPDF_VALUE_DICT
                                       ? npdf_value_dict_get_const(&properties, name)
                                       : NULL;
  int visible = !oc || npdf_layers_visible(doc, oc);
  npdf_value_destroy(&properties);
  return visible;
}
