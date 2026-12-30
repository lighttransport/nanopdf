/*
 * lightvg/scene.h — Ordered layer stack with dirty-region compositing
 *
 * A scene holds an ordered list of layers (back to front).  Compositing
 * paints only the dirty regions of each visible layer onto the target canvas,
 * and can respect a caller-supplied deadline callback for early termination.
 *
 * Dirty propagation model:
 *   1. Application modifies layer content →
 *        lvg_scene_invalidate_layer(scene, idx, rect)
 *      which records the dirty rect in both the layer and the scene.
 *   2. lvg_scene_composite() composites only dirty scene regions.
 *   3. lvg_scene_flush_dirty() clears the scene dirty after presenting.
 *
 * Early-termination / tearing:
 *   If the deadline callback trips mid-composite, the function returns before
 *   all layers are drawn.  The remaining layers stay dirty, and the next
 *   composite will pick up where this one left off.  The partial frame can be
 *   presented immediately when the caller wants lower latency.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTVG_SCENE_H
#define LIGHTVG_SCENE_H

#include "layer.h"
#include "canvas.h"
#include "dirty.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LVG_SCENE_MAX_LAYERS 64

typedef struct {
    lvg_layer_t *LVG_OWNED LVG_NULLABLE layers[LVG_SCENE_MAX_LAYERS];
    int          count;
    lvg_dirty_t  dirty;   /* scene-space aggregate dirty */
} lvg_scene_t;

/* Optional deadline callback for interruptible compositing. Return non-zero
 * to stop before compositing the next layer. */
typedef int (*lvg_deadline_fn)(void *LVG_NULLABLE userdata);

/* Initialise a scene (stack allocation OK). The scene owns its layers; end it
 * with lvg_scene_destroy(). */
void lvg_scene_init(lvg_scene_t *scene);

/* Destroy all layers still in the scene and leave it empty. */
void lvg_scene_destroy(lvg_scene_t *scene);

/*
 * Append a layer to the scene (drawn last = on top) and give it to the scene:
 * *layer becomes NULL. Reach it again through scene->layers[index].
 * Returns the layer index, or -1 if the scene is full or *layer is NULL; then
 * the caller still owns the layer.
 */
int lvg_scene_add_layer(lvg_scene_t *scene, lvg_layer_t *LVG_OWNED LVG_NULLABLE *layer);

/* Take a layer out by index and give it back to the caller, who destroys it.
 * Remaining layers shift down. NULL if there is no such layer. */
lvg_layer_t *LVG_OWNED LVG_NULLABLE lvg_scene_remove_layer(lvg_scene_t *scene, int index);

/*
 * Invalidate a rect in layer-local coordinates.
 * Marks both the layer and the corresponding scene-space region dirty.
 * Pass rect==NULL to invalidate the entire layer.
 */
void lvg_scene_invalidate_layer(lvg_scene_t *scene, int index,
                                 const lvg_rect_t *LVG_NULLABLE rect);

/* Mark the entire scene dirty (forces full re-composite). */
void lvg_scene_invalidate_all(lvg_scene_t *scene);

/*
 * Composite all visible layers back-to-front onto @canvas.
 *
 * Only regions that intersect the scene's dirty list are painted.
 * Before compositing each layer, @deadline_fn is checked; if it returns
 * non-zero, compositing stops and the function returns.
 *
 * @deadline_fn  Deadline callback (may be NULL to disable deadline checking).
 *
 * Returns the number of layers fully composited.  If the return value is
 * less than scene->count, some layers were skipped due to the deadline —
 * the scene's dirty list is NOT cleared for those layers.
 */
int lvg_scene_composite(lvg_scene_t *scene, lvg_canvas_t *canvas,
                        lvg_deadline_fn LVG_NULLABLE deadline_fn,
                        void *LVG_NULLABLE deadline_userdata);

/*
 * Clear the scene dirty list after the frame has been presented.
 * Only call this after a complete composite (all layers painted).
 */
void lvg_scene_flush_dirty(lvg_scene_t *scene);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIGHTVG_SCENE_H */
