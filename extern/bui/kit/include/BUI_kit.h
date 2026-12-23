/* BUI kit: Blender's interface as a retained-mode C runtime.
 *
 * A tree of nodes (layouts, buttons, fields, menus, views, editors), one
 * input context per window, and a renderer that draws Blender's widgets —
 * ported from editors/interface/interface_widgets.cc — into a BuiRaster.
 *
 * Rendering is damage driven: every state change marks only the node's
 * rectangle dirty, and a frame redraws and diffs just those regions, so an
 * idle UI costs nothing and a hover or a scrub costs microseconds.
 *
 * Hosts (Python, Qt, a native window) only forward input, present the
 * raster and receive callbacks through BKHost.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "GPU_raster.h"

/* ---- Version and stability ------------------------------------------------
 *
 * The C API is versioned with BUI itself, as MAJOR.MINOR.PATCH: this header,
 * the Python wheels, the Rust crates and the npm packages all carry the same
 * number (tools/check_versions.py fails a release when they differ).
 *
 * Before 1.0 there is no promise that the API stays the same: any release may
 * add to it, and a release may change or remove a function. Every change that
 * breaks existing code is listed under "C API changes" in CHANGELOG.md, with
 * what to use instead. Pin a release, not a commit.
 *
 * From 1.0 on, semantic versioning: a MAJOR release may break the API, a MINOR
 * release only adds to it, a PATCH release only fixes bugs, and a deprecated
 * function (BUI_DEPRECATED) stays for at least one MINOR release.
 *
 * ABI: nodes, contexts and the other handles are opaque and stay that way. The
 * structs you fill in or read (BKHost, BKMenuSpec, BKImageInfo, BKImageStats,
 * BKCanvasItem, BKCustomEvent) can gain fields before 1.0, so rebuild against
 * the header of the library you link. BK_version() reports the version of the
 * library at run time; compare it with BUI_KIT_VERSION from this header when
 * the two can differ (a shared build, a binding). */
#define BUI_KIT_VERSION_MAJOR 0
#define BUI_KIT_VERSION_MINOR 6
#define BUI_KIT_VERSION_PATCH 0
#define BUI_KIT_VERSION_STRING "0.6.0"
/* One number to compare: 0.4.0 is 400, 1.2.3 is 10203. */
#define BUI_KIT_VERSION \
  (BUI_KIT_VERSION_MAJOR * 10000 + BUI_KIT_VERSION_MINOR * 100 + BUI_KIT_VERSION_PATCH)
#define BUI_KIT_VERSION_AT_LEAST(major, minor, patch) \
  (BUI_KIT_VERSION >= (major) * 10000 + (minor) * 100 + (patch))

/* Marks a function that will be removed; the compiler warns where it is used. */
#if defined(__GNUC__) || defined(__clang__)
#  define BUI_DEPRECATED(message) __attribute__((deprecated(message)))
#elif defined(_MSC_VER)
#  define BUI_DEPRECATED(message) __declspec(deprecated(message))
#else
#  define BUI_DEPRECATED(message)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The version of the library you are linked against: BUI_KIT_VERSION as it was
 * when the library was built, and the same as "MAJOR.MINOR.PATCH". */
int BK_version(void);
const char *BK_version_string(void);

typedef struct BKNode BKNode;
typedef struct BKContext BKContext;
typedef struct BKTreeItem BKTreeItem;

/* Modifier / button state bits for input calls. BK_FROM_TOUCH is the kit's own: it marks the
 * pointer, scroll and gesture events it makes from touch screen contacts (BK_touch), so raw event
 * handlers and custom nodes can tell a finger from the mouse. Hosts never pass it. */
enum {
  BK_SHIFT = 1,
  BK_CTRL = 2,
  BK_ALT = 4,
  BK_BUTTON1 = 8,
  BK_BUTTON2 = 16,
  BK_BUTTON3 = 32,
  BK_FROM_TOUCH = 64
};

/* Mouse cursors requested through BKHost.set_cursor. */
enum {
  BK_CURSOR_DEFAULT = 0,
  BK_CURSOR_EW,        /* Blender's horizontal arrows over number fields */
  BK_CURSOR_NS,
  BK_CURSOR_TEXT,
  BK_CURSOR_CROSSHAIR, /* eyedropper, color areas */
  BK_CURSOR_HAND,
  BK_CURSOR_MOVE,      /* panel grip */
  BK_CURSOR_NONE,      /* hidden: continuous grab while scrubbing */
  BK_CURSOR_NESW,      /* diagonal resize (bottom-left / top-right corner) */
  BK_CURSOR_NWSE,      /* diagonal resize (top-left / bottom-right corner) */
  BK_CURSOR_NOT_ALLOWED,
  BK_CURSOR_WAIT,
  BK_CURSOR_PROGRESS,  /* busy in the background, still interactive */
};

/* Callback kinds delivered through BKHost.emit. */
enum {
  BK_EV_CHANGE = 1, /* the node's value changed */
  BK_EV_CLICK,      /* button pressed */
  BK_EV_CALL,       /* menu item / hotkey: call `ref` */
  BK_EV_RENAME,     /* list/tree rename: a = row/item index, text via BK_get_str("edit") */
  BK_EV_ACTIVATE,   /* grid view double-click / Return: a = index */
  BK_EV_TOGGLE,     /* tree toggle column: a = column, b = new value, item = ref */
  BK_EV_BROWSE,     /* path field browse button */
  /* Raw events, for nodes with the "events" property (Tk bind, Qt event
   * handlers): a, b = position relative to the node. */
  BK_EV_PRESS,
  BK_EV_RELEASE,
  BK_EV_DOUBLE,
  BK_EV_MOTION,
  BK_EV_ENTER,
  BK_EV_LEAVE,
  BK_EV_KEY,   /* ref = "text	keysym" (UTF-8), a = mods */
  BK_EV_WHEEL, /* a = delta */
  BK_EV_SUBMIT, /* text field confirmed (Return) */
  BK_EV_VIEW,   /* scrolled view changed (nodes with "viewevents") */
  BK_EV_SCROLL, /* scrollbar request: a = 0 moveto (b = fraction), 1 units, 2 pages (b = count) */
  BK_EV_CONFIGURE, /* geometry changed ("events" nodes): a = width, b = height */
  BK_EV_KEYRELEASE, /* ref = "\tkeysym", a = mods */
  BK_EV_AREA,  /* a screen's areas: a = the area's child index, b = BK_AREA_* (see "screen") */
  BK_EV_MOVE,  /* a panel was dragged to a new place: a = old index, b = new index */
  BK_EV_RESIZE, /* an area's region was resized, hidden or shown: a = size, b = hidden */
  /* Accessibility (see BK_a11y_set_subtree), on a node holding a host subtree, or the root: */
  BK_EV_A11Y_TREE,  /* a screen reader reads this window now: set your subtrees (on the root) */
  BK_EV_A11Y_ACTION, /* a screen reader asks for an action on a subtree node: ref = BKA11yRequest * */
  /* A pinch or a turn over an "events" node (two fingers, or a trackpad: BK_magnify / BK_rotate):
   * ref = "mods kind x y", kind BK_GESTURE_*, x, y its centre relative to the node; a = the amount:
   * MAGNIFY the scale change (0.1 = 10% larger), ROTATE degrees (> 0 counter-clockwise). */
  BK_EV_GESTURE
};

/* BK_EV_GESTURE kinds: Blender's MOUSEZOOM and MOUSEROTATE. A pan is a scroll (BK_scroll_px). */
enum { BK_GESTURE_MAGNIFY = 1, BK_GESTURE_ROTATE = 2 };

typedef struct BKHost {
  void *data;
  void (*request)(void *data);                     /* schedule a render */
  void (*set_cursor)(void *data, int cursor);
  void (*warp)(void *data, int x, int y);          /* move the pointer */
  char *(*clipboard_get)(void *data);              /* malloc'd UTF-8 or NULL */
  void (*clipboard_set)(void *data, const char *text);
  void (*schedule)(void *data, int ms, int timer); /* call BK_timer(timer) later */
  void (*emit)(void *data, BKNode *node, int kind, void *ref, double a, double b);
} BKHost;

/* Reference hooks for host objects attached to nodes/items/callbacks
 * (Python INCREF/DECREF). Optional. */
void BK_set_ref_hooks(void (*retain)(void *ref), void (*release)(void *ref));

/* -- global look ------------------------------------------------------------ */
void BK_set_scale(float scale); /* Blender's resolution scale (1 = 20 px widgets) */
float BK_scale(void);
/* Blender's UI text shadows (drop shadow, soft one on panel titles); on by default */
void BK_set_text_shadow(int on);
int BK_text_shadow(void);
int BK_unit(void);              /* U.widget_unit in pixels */
void BK_set_font(const char *family);
/* The UI text size in points (Blender's UI_DEFAULT_TEXT_POINTS is 11, the default). Browser-look
 * controls keep their own 13.33 px. */
void BK_set_font_size(float points);
float BK_font_size_points(void);
/* Themes: Blender's two presets, "dark" (Blender_Dark.xml = the built-in
 * default) and "light" (Blender_Light.xml), any case ("Blender Light" works
 * too). Every context relayouts and redraws (its host gets a request).
 * Returns 0 for an unknown name (the theme stays). Without a call the
 * BUI_THEME environment variable (dark|light) picks the first theme. */
int BK_set_theme(const char *name);
const char *BK_theme_name(void); /* "dark" or "light" */
/* A color of the active theme as RGBA 0..1: "region_bg", "header_bg",
 * "tabs_bg", "panel_header", "panel_back", "panel_sub_back", "panel_outline",
 * "text", "text_hi", "emboss", "cursor", "selection", "file_back",
 * "file_text", "file_header", "file_row_alternate", "node_back", "node_grid",
 * "node_wire", "node_body", "node_outline", "node_selected", "node_active",
 * "area_header", or
 * "<set>.<color>" for a widget color set (regular tool toggle radio option
 * textfield num numslider menu pulldown menu_back menu_item list_item box
 * scroll progress tooltip tab pie_menu curve; outline outline_sel inner
 * inner_sel item text text_sel), e.g. "regular.inner". 0 when unknown. */
int BK_theme_color(const char *key, float r_rgba[4]);
/* Custom themes. A theme file is JSON in the shape of gpui-kit's, with Blender's own color names:
 *
 *   { "name": "My themes", "themes": [ { "name": "My Dark", "mode": "dark",
 *       "font.family": "Inter", "font.size": 11, "radius": 0.4, "shadow": true,
 *       "colors": { "background": "#181825", "primary.background": "#89b4fa",
 *                   "button.background": "#302d41", "button.corners.top_left": false,
 *                   "button.border.width": 2, "node_editor.grid": "#1e1e2e" } } ] }
 *
 * A theme starts from the built-in theme named by "mode" ("dark" or "light") and changes what it
 * lists. "colors" takes plain-English keys ("button.background"), Blender's names
 * ("user_interface.wcol_regular.inner") and short palette names ("primary.background"), which fill
 * in several keys; keys the theme sets itself win over the short names. Keys BUI has no use for yet
 * are ignored (BK_theme_ignored counts them). docs/theming.md lists every key, and
 * docs/theme-schema.json is a JSON Schema for editors.
 *
 * Per widget (button, tool_button, toggle_button, radio_button, checkbox, text_field, number_field,
 * slider, menu, dropdown, popup, menu_item, list_item, box, scrollbar, progress_bar, tooltip, tab,
 * pie_menu): border, border.selected, background, background.selected, fill, text, text.selected
 * (colors), gradient.enabled, gradient.top, gradient.bottom, roundness, border.width (pixels, 0 for
 * none), emboss.enabled, and corners.top_left / top_right / bottom_left / bottom_right (false keeps
 * that corner square). */
/* Register the themes of a theme file's text (or file). Returns how many were added (a theme with
 * the name of an earlier one replaces it) or -1 with a message in BK_theme_error(). Nothing is added
 * from a file with an error in it. Choose one with BK_set_theme(its name). */
int BK_theme_load_json(const char *json);
int BK_theme_load_file(const char *path);
const char *BK_theme_error(void);
int BK_theme_ignored(void);        /* keys of the last load that BUI has no use for */
/* Those keys are not lost: a color ("#rrggbb") or a number a theme lists that BUI has no field for
 * is the theme's own, and BK_theme_color / BK_theme_num read it by that key while the theme is in
 * use ("muted.foreground": "#8696A0"; the application decides what it means). */
int BK_theme_count(void);          /* registered themes */
const char *BK_theme_at(int index); /* their names, NULL past the end */
/* Set one value of the active theme now (until the next BK_set_theme): a color by key as above, or
 * a number / boolean (roundness, border.width, gradient.top, emboss.enabled, corners.*, ...).
 * Return 0 for an unknown key. BK_theme_color reads colors by these keys too. */
int BK_theme_set_color(const char *key, const float rgba[4]);
int BK_theme_set_num(const char *key, double value);
int BK_theme_num(const char *key, double *r_value);
/* For hosts that derive their own colors from the theme (a stylesheet, say): a number that changes
 * whenever any theme value does, and the built-in theme ("dark" or "light") the active one is
 * based on. */
int BK_theme_generation(void);
const char *BK_theme_mode(void);
int BK_icon_id(const char *name); /* 0 when unknown */
int BK_icon_count(void);
const char *BK_icon_name(int id);
/* Every icon name (Blender's SVG icons, then BUI-only ones), for listings. */
int BK_icon_list_count(void);
const char *BK_icon_list_name(int i);

/* -- nodes -------------------------------------------------------------------- */
/* Types: column row grid box panel tabs sidetabs scroll label separator
 * progress button toggle checkbox decorator text search hotkey number slider
 * dropdown enum swatch popover menubutton menubar list tree gridview ramp
 * curve normal histogram radio textarea meter custom (see "custom nodes" below)
 * screen area areaheader sidebar (see "screens, areas and regions" below) */
BKNode *BK_node_new(const char *type);
void BK_node_free(BKNode *node);
const char *BK_node_type(const BKNode *node);
void BK_node_set_ref(BKNode *node, void *ref); /* host object (not retained) */
void *BK_node_ref(const BKNode *node);
/* A borrowed wrapper for a C-owned node (a panel body, a popup, a picker
 * part): retained by the node until it is freed, so host handlers stay
 * reachable for the node's lifetime. */
void BK_node_set_borrowed_ref(BKNode *node, void *ref);
void *BK_node_borrowed_ref(const BKNode *node);
/* index -1: append. A child with a parent moves here. Returns 0 (and does nothing) when child is
 * parent or one of its ancestors: the tree would be a cycle. */
int BK_node_add(BKNode *parent, BKNode *child, int index);
void BK_node_remove(BKNode *parent, BKNode *child);
/* Move a child to `index` among its parent's children (-1: last) without taking it out, so it
 * keeps the keyboard focus and a text edit, which a remove and add would end. 0 when child is not
 * parent's. */
int BK_node_move(BKNode *parent, BKNode *child, int index);
int BK_node_child_count(const BKNode *node);
BKNode *BK_node_child(const BKNode *node, int i);
BKNode *BK_node_parent(const BKNode *node);
void BK_node_rect(const BKNode *node, int r_rect[4]);
void BK_node_natural(BKNode *node, int r_size[2]);
void BK_node_invalidate(BKNode *node); /* redraw */
void BK_node_relayout(BKNode *node);   /* size/structure changed */

/* Properties by name (see kit_props in kit_core.c for the list). Return 0 when
 * the key is unknown for this node.
 *
 * "html" (number, any node, default 0): 1 switches the node to the browser
 * look — Chrome's default form controls (2020+ refresh, Windows, light) —
 * for drawing, natural size and interaction; 0 keeps Blender's. Values,
 * events and the other properties behave the same in both. It may change at
 * any time (the node relayouts). Classes with a browser look: button, toggle
 * (as a button, pressed while on), checkbox, radio, text, search, number
 * (typed, with spin buttons), slider (<input type=range>: absolute drag),
 * dropdown (<select>; its popup too), swatch (<input type=color>), progress
 * ("factor" < 0: indeterminate), meter, textarea. Others ignore it.
 * Natural sizes at scale 1: text/number 153x21, button text+16 x 21,
 * checkbox/radio 20x19 (13px box + 3px 3px 3px 4px margins, label after it),
 * range 129x16, select widest+24 x 19, color 50x27, progress 160x16,
 * meter 80x16, textarea 182 x (rows*15+6) with rows 2 unless "rows" is set.
 * Dropdown items starting with '\x01' are <optgroup> labels in the html look
 * (bold, not selectable, the following options indented).
 * "meter" nodes: value in min..max (default 0..1) plus "low", "high",
 * "optimum" (the HTML meter's green / yellow / red regions). */
int BK_set_num(BKNode *node, const char *key, double value);
int BK_set_str(BKNode *node, const char *key, const char *value);
int BK_set_color(BKNode *node, const char *key, const float rgba[4]);
int BK_set_strs(BKNode *node, const char *key, const char *const *values, int n);
double BK_get_num(BKNode *node, const char *key);
const char *BK_get_str(BKNode *node, const char *key);
int BK_get_color(BKNode *node, const char *key, float r_rgba[4]);
int BK_strs_count(BKNode *node, const char *key);
const char *BK_strs_get(BKNode *node, const char *key, int i);
/* Link number fields edited together with Alt (vector fields). */
void BK_link_fields(BKNode *const *fields, int n);

/* Color ramp / curve / histogram data. */
int BK_ramp_count(BKNode *ramp);
void BK_ramp_get(BKNode *ramp, int i, float *r_pos, float r_rgba[4]);
void BK_ramp_set(BKNode *ramp, const float *pos, const float (*rgba)[4], int n);
int BK_ramp_active(BKNode *ramp);
void BK_ramp_evaluate(BKNode *ramp, float t, float r_rgba[4]);
int BK_curve_count(BKNode *curve, int channel);
void BK_curve_get(BKNode *curve, int channel, int i, float r_xy[2]);
void BK_curve_set(BKNode *curve, int channel, const float (*xy)[2], int n);
float BK_curve_evaluate(BKNode *curve, int channel, float x);
void BK_ramp_set_active_color(BKNode *ramp, const float rgba[4]);
void BK_histogram_set(BKNode *hist, const float *bins, int n, int channels);
/* Grid view preview colors (alpha 0 = use the item's icon). */
void BK_gridview_set_colors(BKNode *grid, const float (*colors)[4], int n);

/* Tree items (owned by their host ref; trees retain the refs). */
BKTreeItem *BK_tree_item_new(const char *label, int icon);
void BK_tree_item_free(BKTreeItem *item);
void BK_tree_item_set_ref(BKTreeItem *item, void *ref);
void *BK_tree_item_ref(const BKTreeItem *item);
BKTreeItem *BK_tree_item_parent(const BKTreeItem *item); /* NULL for a root */
void BK_tree_item_add(BKTreeItem *parent, BKTreeItem *child);
void BK_tree_item_clear(BKTreeItem *parent); /* detach (and release) all children */
void BK_tree_item_set(BKTreeItem *item, const char *key, double value);
double BK_tree_item_get(const BKTreeItem *item, const char *key);
void BK_tree_item_set_label(BKTreeItem *item, const char *label);
const char *BK_tree_item_label(const BKTreeItem *item);
int BK_tree_item_child_count(const BKTreeItem *item);
BKTreeItem *BK_tree_item_child(const BKTreeItem *item, int i);
void BK_tree_set_roots(BKNode *tree, BKTreeItem *const *roots, int n);
/* A tree's metrics, as node properties (`BK_set_num`): how tall a row is, how
 * far one level steps in, and whether the hierarchy lines under expanded
 * parents are drawn. All three default to Blender's - the widget unit, 0.7 of
 * it, lines on - so a tree that says nothing looks like an outliner. A host
 * whose rows are a list of file names sets them once:
 *
 *   BK_set_num(tree, "row_h", 24);
 *   BK_set_num(tree, "indent", 18);
 *   BK_set_num(tree, "guides", 0);
 *
 * Row height moves the scrolling, the hit tests and the reader's row rects with
 * it; `indent` moves the disclosure column and the label with it; `guides` only
 * changes what is painted. */
BKTreeItem *BK_tree_selected(BKNode *tree);
void BK_tree_select(BKNode *tree, BKTreeItem *item);
int BK_tree_row_count(BKNode *tree);
BKTreeItem *BK_tree_row(BKNode *tree, int row);
void BK_tree_row_rect(BKNode *tree, int row, int r_rect[4]);

/* A row's marks, drawn by the host.
 *
 * The kit draws a row's disclosure and its item icon from its own icon set,
 * at Blender's weight and in Blender's shapes. A host with its own pen takes
 * both over: `draw` is called once per mark, with the geometry and the ink the
 * kit would have used, and the kit still places the label - the metrics do not
 * change, so the text stays where it was and only the marks differ.
 *
 * `part` says which mark: BK_ROW_ICON_DISCLOSURE for the expander, called only
 * on rows that have children, and BK_ROW_ICON_ITEM for the item's icon, called
 * only when the item has one. `icon` is the id the kit would have drawn, so a
 * tree keeps its icon vocabulary ("FILE_FOLDER", "FILE_BLANK"); `color` is the
 * row's ink (its label's) and `selected` the row's state, for a host whose
 * icons change with the selection. Draw into `raster` at once: it is only
 * valid during the call. */
enum { BK_ROW_ICON_DISCLOSURE = 0, BK_ROW_ICON_ITEM = 1 };

typedef struct BKRowIcon {
  const BKTreeItem *item; /* the row being drawn */
  BuiRaster *raster;      /* the frame's target */
  int part;               /* BK_ROW_ICON_* */
  int icon;               /* the icon id the kit would have drawn */
  float cx, cy;           /* the mark's centre, in the tree's pixels */
  float size;             /* the square the mark fits in */
  unsigned char color[4]; /* the row's ink, straight alpha */
  int selected;           /* non-zero on the selected row */
} BKRowIcon;

typedef void (*BKRowIconFn)(void *user, const BKRowIcon *mark);

/* Draw the marks of `tree`'s rows with `draw` and `user` (NULL: the kit's own
 * icons again). The tree keeps neither: release them in the callback's owner. */
void BK_tree_set_row_icon(BKNode *tree, BKRowIconFn draw, void *user);

/* Clear the host-drawn marks of `node` and its descendants without calling
 * them and without touching layout. A binding that owns a mark's callback
 * object calls this before the kit frees a subtree whose surviving nodes would
 * otherwise keep a pointer to that object. */
void BK_node_clear_marks(BKNode *node);

/* Menus. A spec array describes items; nested submenus via `sub`. */
typedef struct BKMenuSpec {
  const char *text;     /* NULL or "-" = separator */
  int icon;
  const char *shortcut;
  int checked;          /* -1 none, 0/1 checkbox */
  int enabled;
  void *ref;            /* callable for BK_EV_CALL (retained while open) */
  const struct BKMenuSpec *sub;
  int nsub;
  void (*fn)(void *data); /* C callback (built-in menus), used when set */
  void *data;
} BKMenuSpec;
/* The items of a "menubutton" (copied; other kinds of node are left alone). */
void BK_menubutton_set_items(BKNode *button, const BKMenuSpec *items, int n);
void BK_open_menu(BKContext *ctx,
                  BKNode *owner,
                  const BKMenuSpec *items,
                  int n,
                  const char *title,
                  int at_x,
                  int at_y);
/* The interactive node under (x, y) in window pixels (ui_but_find_mouse_over): the top popup
 * first, then the header and the root. NULL over nothing. A pie answers for the whole window. */
BKNode *BK_hit_at(BKContext *ctx, int x, int y);
/* The pie centre is (at_x, at_y) in window pixels, or the pointer when either is -100000. */
void BK_open_pie(
    BKContext *ctx, const BKMenuSpec *items, int n, const char *title, int at_x, int at_y);

/* -- geometry managers (children of a "frame") ------------------------------------
 * Tk's pack / grid / place, also used for Qt layouts. Keys (numbers):
 *  pack:  side (0 top, 1 bottom, 2 left, 3 right), fill (1 x, 2 y, 3 both),
 *         expand, anchor (BK_ANCHOR_*), padx0 padx1 pady0 pady1 ipadx ipady
 *  grid:  row column rowspan columnspan sticky (BK_ANCHOR_* bits) + pads
 *  place: x y relx rely width height relwidth relheight anchor
 * Any manager: reqwidth / reqheight override the natural size (Tk width=). */
enum { BK_GEOM_NONE = 0, BK_GEOM_PACK, BK_GEOM_GRID, BK_GEOM_PLACE };
enum { BK_ANCHOR_N = 1, BK_ANCHOR_S = 2, BK_ANCHOR_W = 4, BK_ANCHOR_E = 8 };
void BK_geom_set_manager(BKNode *child, int manager);
int BK_geom_manager(const BKNode *child);
void BK_geom_set(BKNode *child, const char *key, double value);
double BK_geom_get(const BKNode *child, const char *key);
/* Frame grid weights (Tk columnconfigure / Qt setColumnStretch). */
void BK_frame_grid_weight(BKNode *frame, int column_axis, int index, double weight, int minsize);

/* -- screens, areas and regions (Blender's editors/screen) ------------------------------
 * "screen" (bScreen): areas on a graph of shared vertices and edges. The user drags an edge
 * between areas to resize them (Shift: move every aligned edge; Ctrl: snap to fractions and
 * other edges; Escape or right-click cancels), and drags an area's corner to split it (inside
 * the area), join it into a neighbor, dock it beside or into any other area (left, right, top,
 * bottom, or center to replace it), or out of the window (BK_AREA_WINDOW). Ctrl-drag on a
 * corner swaps two areas. Right-click on an edge or a header offers the same as a menu, with
 * Maximize Area (Ctrl+Space) and Focus Mode (Ctrl+Alt+Space).
 *
 * Its children are "area" nodes. The first is added with BK_node_add and fills the screen; the
 * others come from BK_area_split, BK_area_dock and the user. Removing an area (BK_node_remove)
 * closes it: a neighbor takes its place.
 *  screen properties: "layout" (string: the arrangement, to save and restore; set it after the
 *                     areas exist: it applies to them in child order), "ops" (string: "all", or
 *                     "resize" for edges only), "transparent" (number: 1 = the host draws what
 *                     is inside the regions, the screen only edges and handles; the screen then
 *                     sends BK_EV_CONFIGURE whenever an area or region moved, so the host lays
 *                     its content out again, and leaves the pointer to the host's content)
 *  screen events:     BK_EV_AREA with BK_AREA_NEW (a = the new area's child index; the screen
 *                     made it, the host fills it) and BK_EV_CHANGE (the layout changed: save
 *                     "layout"), both once an edit is done (as Blender queues its notifiers),
 *                     so a handler may edit the screen again; an area made and closed by the
 *                     same edit is never announced (nor closed). Areas get BK_EV_AREA with
 *                     BK_AREA_CLOSE and BK_AREA_WINDOW themselves (a = their child index), so a
 *                     host that handles events later still knows which.
 *
 * "area" (ScrArea): "editor" (string, which editor it shows: new areas copy it, the host fills
 * them on BK_AREA_NEW), "full" (string: "", "maximized" or "focus"). An area also works on its
 * own, outside a screen. Its children are regions and one main view: a child is a region when
 * it is an "areaheader" (a header), a "sidebar" (the sidebar) or has the "region" property:
 * "header", "tool_header", "footer", "asset_shelf", "channels", "nav_bar", "toolbar",
 * "sidebar", "execute" or "hud" (floating, the Adjust Last Operation panel). One of each.
 *  region properties: "size" (unscaled pixels across the area), "hidden", "overlap" (drawn over
 *                     the main view, the default for toolbars, sidebars, tool headers, footers),
 *                     "resizable", "maxsize", "side" ("left", "right", "top", "bottom": the
 *                     ones its type allows), "hotkey" (toggles it while the pointer is over the
 *                     area: "n", "t", "ctrl+]" ...)
 *  region events:     BK_EV_RESIZE (a = size, b = hidden) when the user resizes, hides, shows
 *                     or flips it
 *
 * Setters return 0 for a value they don't take (a second region of a type, a side the type
 * can't be on, an unknown name).
 *
 * Panels ("panel") in a region: drag one by its grip to reorder (BK_EV_MOVE when it lands
 * elsewhere: lists of panels reorder their data); in a sidebar with category tabs Shift+click
 * on a header pins the panel ("pinned": shown in every category; BK_EV_TOGGLE, a = -1, b =
 * pinned), and a click on the pin unpins it. */
typedef enum { BK_AXIS_H = 'h', BK_AXIS_V = 'v' } BKScreenAxis; /* the new edge's direction */
typedef enum { BK_DOCK_LEFT, BK_DOCK_RIGHT, BK_DOCK_TOP, BK_DOCK_BOTTOM, BK_DOCK_CENTER } BKDock;
enum {
  BK_AREA_NEW = 1, /* a new area (a split): fill it for its "editor" */
  BK_AREA_CLOSE,   /* the area is about to leave the screen (joined, closed, docked away) */
  BK_AREA_WINDOW   /* the user dragged the area out of the window: open it in one */
};
/* Splits `area` at `factor` (0..1, from the left or bottom): the new area (the side past 0.5) or
 * NULL when the area is too small, or when its BK_AREA_NEW handler closed it. */
BKNode *BK_area_split(BKNode *area, BKScreenAxis axis, float factor);
/* `gone` joins into `keep`, neighbors along an edge (trimming what overhangs). 0: not neighbors. */
int BK_area_join(BKNode *keep, BKNode *gone);
/* Moves `area` beside `target` (taking `factor` of it) or into its place (BK_DOCK_CENTER). */
int BK_area_dock(BKNode *area, BKNode *target, BKDock where, float factor);
int BK_area_swap(BKNode *a, BKNode *b);
int BK_area_close(BKNode *area); /* 0: no neighbor to take its place */

/* -- images (kit/intern/image: Blender's imbuf design) ----------------------------------
 * One decoder per format for every binding: PNG, GIF (animated), BMP, TGA, QOI, PNM
 * (Wuffs), JPEG (libjpeg-turbo, DCT-scaled thumbnails, EXIF orientation), WebP
 * (libwebp: lossy, lossless, animated), Radiance HDR, SVG (nanosvg; BUI_IMAGE_SVG), TIFF
 * (libtiff), OpenEXR (OpenEXRCore), AVIF (libavif + dav1d; animated), JPEG XL (libjxl;
 * animated) and HEIC (the OS decoder, loaded at run time). A format the build is without
 * (features.json), or HEIC on a system without a decoder, probes as no image.
 * Pixels are premultiplied 0xAARRGGBB, decoded at the size they are drawn.
 * Synchronous decodes run on any thread; the cache and loader are UI-thread APIs. */
typedef struct BKImBuf BKImBuf;
enum {
  BK_IMAGE_NONE = 0,
  BK_IMAGE_PNG,
  BK_IMAGE_JPEG,
  BK_IMAGE_WEBP,
  BK_IMAGE_GIF,
  BK_IMAGE_BMP,
  BK_IMAGE_TGA,
  BK_IMAGE_QOI,
  BK_IMAGE_HDR,
  BK_IMAGE_PNM,
  BK_IMAGE_SVG,
  BK_IMAGE_VIDEO, /* a frame of a BKVideo */
  BK_IMAGE_TIFF,
  BK_IMAGE_EXR,
  BK_IMAGE_AVIF,
  BK_IMAGE_JXL,
  BK_IMAGE_HEIC,
};
/* CSS object-fit */
enum { BK_FIT_FILL = 0, BK_FIT_CONTAIN, BK_FIT_COVER, BK_FIT_NONE, BK_FIT_SCALE_DOWN };
typedef struct BKImageInfo {
  int format; /* BK_IMAGE_* */
  int width, height, frames;
  int flags; /* BK_IMAGE_INFO_* */
} BKImageInfo;
/* BKImageInfo.flags. A vector image (SVG) decodes at any size, sharp. One without a natural
 * width or height (an SVG's is a percentage, or missing) has `width` x `height` only for its
 * ratio (its viewBox), or not even that (NO_RATIO: 300 x 150), as CSS sizes images. */
#define BK_IMAGE_INFO_VECTOR 1
#define BK_IMAGE_INFO_NO_WIDTH 2
#define BK_IMAGE_INFO_NO_HEIGHT 4
#define BK_IMAGE_INFO_NO_RATIO 8
/* Header only (no pixels): 0 when the data is not an image BUI reads. */
int BK_image_probe(const void *data, size_t len, BKImageInfo *r_info);
int BK_image_probe_file(const char *path, BKImageInfo *r_info);
const char *BK_image_format_name(int format); /* "png", NULL for unknown */
/* Decode (any thread). max_w/max_h: fit within, never upscaled; 0 = no limit.
 * NULL on failure. Free with BK_imbuf_free. */
BKImBuf *BK_imbuf_decode(const void *data, size_t len, int max_w, int max_h);
BKImBuf *BK_imbuf_load(const char *path, int max_w, int max_h);
BKImBuf *BK_imbuf_from_rgba(const unsigned char *rgba, int w, int h, int stride); /* straight RGBA */
BKImBuf *BK_imbuf_from_argb(const uint32_t *argb, int w, int h); /* premultiplied */
void BK_imbuf_free(BKImBuf *ib);
int BK_imbuf_size(const BKImBuf *ib, int *r_w, int *r_h); /* returns the frame count */
int BK_imbuf_format(const BKImBuf *ib);
const uint32_t *BK_imbuf_pixels(const BKImBuf *ib, int frame); /* premultiplied 0xAARRGGBB */
int BK_imbuf_delay(const BKImBuf *ib, int frame); /* ms; 0 for stills */
int BK_imbuf_loops(const BKImBuf *ib);            /* 0 = forever */
int BK_imbuf_rgba(const BKImBuf *ib, int frame, unsigned char *dst); /* straight RGBA, w*h*4 */
/* Frame `frame` alone (GIF / animated WebP decode up to it; stills: frame 0). */
BKImBuf *BK_imbuf_decode_frame(const void *data, size_t len, int frame, int max_w, int max_h);
/* A BUI_texture_* (RGBA) holding a frame, for Dear ImGui and textured meshes;
 * free with BUI_texture_free. 0 on failure. */
int BK_imbuf_texture(const BKImBuf *ib, int frame);
/* Replaces texture `tex` (same size) with a frame: an animation's next one. */
int BK_imbuf_texture_update(const BKImBuf *ib, int frame, int tex);

/* An animation stepped by the caller (GIF, animated WebP): one frame at a
 * time at the size drawn (fit within max_w x max_h; 0 = free), looping.
 * The data is copied. NULL when it is not an animation BUI reads. */
typedef struct BKAnim BKAnim;
BKAnim *BK_anim_open(const void *data, size_t len, int max_w, int max_h);
/* The next frame (yours: BK_imbuf_free) and how long to show it; NULL on errors. */
BKImBuf *BK_anim_next(BKAnim *anim, int *r_delay_ms);
/* Intrinsic size and loop count (0 = forever); returns the frame count. */
int BK_anim_info(const BKAnim *anim, int *r_w, int *r_h, int *r_loops);
void BK_anim_free(BKAnim *anim);

/* -- video (kit/intern/image: one player for GIF, WebP and video) ---------------------
 * A <video>: decoded by the OS (Media Foundation, AVFoundation, GStreamer) or
 * streamed from the file at
 * the size it is drawn, frames in one GPU texture updated in place (NV12:
 * YCbCr converted in the shader; the CPU raster converts what it draws).
 * It loads when first drawn; its frames are decoded only while it shows (off
 * screen, clipped, in a hidden window: none). Its sound plays on the default
 * output (WASAPI, CoreAudio, PulseAudio / PipeWire) and the frames follow it;
 * the sound plays on off screen, and the picture catches up when it shows
 * again. At a rate other than 1 the sound pauses.
 * UI-thread API; the state listener runs on the UI thread. */
typedef struct BKVideo BKVideo;
enum { BK_VIDEO_LOADING = 0, BK_VIDEO_PLAYING, BK_VIDEO_PAUSED, BK_VIDEO_ENDED, BK_VIDEO_ERROR };
/* Autoplays with sound (BK_video_set_muted first for a silent autoplay);
 * BK_video_pause before the first draw shows the first frame instead. NULL
 * for an empty src. */
BKVideo *BK_video_new(const char *src);
void BK_video_free(BKVideo *v);
void BK_video_play(BKVideo *v); /* an ended video starts over */
void BK_video_pause(BKVideo *v);
void BK_video_seek(BKVideo *v, double seconds); /* the frame there shows, paused or not */
void BK_video_set_rate(BKVideo *v, double rate); /* playback speed, 1/16 .. 16 */
void BK_video_set_loop(BKVideo *v, int loop);
/* An image file shown until the first frame (HTML poster); NULL: none. */
void BK_video_set_poster(BKVideo *v, const char *src);
/* Blender-style controls over it (play/pause, scrubber, time, and mute when it
 * has sound) in "video" nodes. */
void BK_video_set_controls(BKVideo *v, int on);
/* Sound: muted (the clock still follows it), and the volume (0 .. 1).
 * Audio effects: on Windows the sound plays RAW, without the system's effects chain
 * (Realtek, Dolby, Nahimic "enhancements"), which opens the output in half the time; turn
 * them on for a video that should have them (before it is drawn, or later: the output
 * opens again). Other systems ignore it. The environment variable BUI_AUDIO_EFFECTS=1
 * does it for every video. */
void BK_video_set_muted(BKVideo *v, int muted);
int BK_video_muted(const BKVideo *v);
void BK_video_set_audio_effects(BKVideo *v, int on); /* default off, see below */
int BK_video_audio_effects(const BKVideo *v);
void BK_video_set_volume(BKVideo *v, double volume);
double BK_video_volume(const BKVideo *v);
/* Its sound plays (the file has an audio track this system decodes, and an
 * output device): 0 until it has started. */
int BK_video_has_audio(const BKVideo *v);
int BK_video_state(const BKVideo *v);        /* BK_VIDEO_* */
double BK_video_time(const BKVideo *v);      /* seconds */
double BK_video_duration(const BKVideo *v);  /* seconds; 0 until loaded or unknown */
int BK_video_size(const BKVideo *v, int *r_w, int *r_h); /* intrinsic; 0 until loaded */
/* Called on every state change (loaded, playing, paused, ended, error). */
void BK_video_set_listener(BKVideo *v, void (*fn)(BKVideo *v, int state, void *data), void *data);
/* Dear ImGui and textured meshes: the current frame in a BUI_texture (RGBA),
 * created when `tex` is 0 (or the size changed: the old one is freed) and
 * updated in place when a new frame came; returns the texture (0 before
 * the first frame). Calling it each frame is what keeps it playing: the
 * host keeps rendering while BK_video_state is BK_VIDEO_PLAYING. */
int BK_video_texture(BKVideo *v, int tex, int max_w, int max_h);
/* Shown on a "video" node (fitted, with its controls) or an "image" node; the
 * node borrows it (free the video after the node lets go: set NULL). */
void BK_node_set_video(BKNode *node, BKVideo *v, int fit);
/* The backends this build reads video with ("mf", "avfoundation", "gstreamer"),
 * comma-separated; "" when built without video. */
const char *BK_video_backends(void);

/* -- sound (kit/intern/audio: a video's sound, without the picture) --------------------
 * An audio file or url (m4a/AAC, MP3, WAV, ... whatever the video backend of this
 * platform decodes) played on the default output. The track opens and decodes on the
 * output's own thread, so no call here waits on a decoder, a disk or the network (but
 * BK_sound_free when the system can't start a thread: see there).
 * UI-thread API; poll BK_sound_state for changes (an ended sound reports BK_SOUND_ENDED).
 * BK_SOUND_NO_OUTPUT: playing, but there is no output to play to (none connected, the
 * sound server down); the sound plays from where it is once one is there. */
typedef struct BKSound BKSound;
enum {
  BK_SOUND_LOADING = 0,
  BK_SOUND_PLAYING,
  BK_SOUND_PAUSED,
  BK_SOUND_ENDED,
  BK_SOUND_ERROR,
  BK_SOUND_NO_OUTPUT
};
/* Autoplays. NULL for an empty src, or when this build has no sound backend or output. */
BKSound *BK_sound_new(const char *src);
/* Returns at once: the output closes on a thread of its own. When the system can't start
 * one, it closes here, waiting for the output's thread (which may be in a decoder call). */
void BK_sound_free(BKSound *s);
void BK_sound_play(BKSound *s);       /* an ended sound starts over */
void BK_sound_pause(BKSound *s);
void BK_sound_seek(BKSound *s, double seconds); /* clamped to the duration when it is known */
void BK_sound_set_volume(BKSound *s, double volume); /* 0 .. 1 */
double BK_sound_volume(const BKSound *s);
int BK_sound_state(const BKSound *s);       /* BK_SOUND_* */
double BK_sound_time(const BKSound *s);     /* seconds */
double BK_sound_duration(const BKSound *s); /* seconds; 0 until opened or when unknown */

/* The shared cache and loader. Sources (file paths) decode on a few worker
 * threads at the size they are drawn, visible first; results arrive on the UI
 * thread (the window loop wakes for them) and redraw only where they show. */
typedef struct BKImageStats {
  size_t bytes, budget; /* decoded pixels held / the budget */
  int entries, pending; /* cached entries, decodes queued or running */
  int decoded, failed, cancelled, evicted; /* since start (or BK_image_exit) */
  double decode_ms; /* time the workers spent decoding, since the process started */
} BKImageStats;
void BK_image_set_budget(size_t bytes); /* default 256 MiB */
void BK_image_set_threads(int n);       /* 0 = cores - 1, at most 4; before the first request */
/* Called on a worker thread when results are ready (default: BK_window_wake).
 * Hosts with their own loop call BK_image_poll from it. */
void BK_image_set_notify(void (*notify)(void *data), void *data);
int BK_image_poll(void); /* hands finished decodes to the cache; returns how many */
void BK_image_stats(BKImageStats *r_stats);
/* Intrinsic size of a source from its header (read once): layout without pixels. */
int BK_image_info(const char *src, BKImageInfo *r_info);
/* Decode ahead (lower priority than what is drawn): rows a list will show next. */
void BK_image_prefetch(const char *src, int w, int h, int fit);
void BK_image_clear_cache(void); /* drops every settled entry */
void BK_image_exit(void);        /* joins the workers, frees the cache */

/* -- GPU effects: application shaders ------------------------------------------------
 * A canvas item (BK_ITEM_EFFECT) that runs a pixel shader of the app's over its box on the GPU
 * renderers (Direct3D 11, OpenGL), in paint order. GPU_raster.h has the dialect and the
 * BUI_effect_* calls; these are the kit's names for the same functions. Create an effect once,
 * draw it every frame with its inputs and floats, free it when done. BK_effect_create returns an
 * id > 0, or 0 for bad arguments (n_inputs 0..BK_EFFECT_MAX_INPUTS, n_floats
 * 0..BK_EFFECT_MAX_FLOATS, a non-empty source of at most BK_EFFECT_MAX_SOURCE bytes); nothing
 * compiles until a GPU frame draws it. BK_effect_error: the compile/link log of the last GPU
 * attempt, "" when fine or not tried yet, NULL for an unknown id. */
#define BK_EFFECT_MAX_INPUTS BUI_EFFECT_MAX_INPUTS
#define BK_EFFECT_MAX_FLOATS BUI_EFFECT_MAX_FLOATS
#define BK_EFFECT_MAX_SOURCE BUI_EFFECT_MAX_SOURCE
#define BK_effect_create BUI_effect_create
#define BK_effect_free BUI_effect_free
#define BK_effect_error BUI_effect_error

/* -- canvas (Tk Canvas, QPainter)-------------------------------------------------- */
enum { BK_ITEM_RECT, BK_ITEM_OVAL, BK_ITEM_LINE, BK_ITEM_POLYGON, BK_ITEM_TEXT, BK_ITEM_ARC,
       BK_ITEM_IMAGE, BK_ITEM_ROUNDRECT, BK_ITEM_EFFECT, BK_ITEM_PASS, BK_ITEM_SHADOW };
/* BK_ITEM_SHADOW: CSS `box-shadow` (an outer one). 8 coords: the shadow's box x0 y0 x1 y1 (offset
 * and spread already applied), then the box that casts it, x0 y0 x1 y1 (the shadow is drawn only
 * outside it). `radius`: the shadow box's corner radius; `size`: the casting box's; `width`: the
 * blur's Gaussian sigma (0: a hard edge); `fill`: the colour. */
typedef struct BKCanvasItem {
  int id, type;
  const float *coords; /* x0 y0 x1 y1 ... in canvas space */
  int ncoords;
  float fill[4], outline[4]; /* alpha 0 = none */
  float width, radius, size; /* line width, corner radius, text size (0 = UI) */
  float start, extent;       /* arcs, degrees */
  const char *text;
  int anchor;                /* BK_ANCHOR_* bits, 0 = center */
  const unsigned char *rgba; /* images: iw * ih RGBA pixels */
  int iw, ih;
  int hidden;
  int text_flags;  /* BUI_FONT_BOLD | ITALIC | UNDERLINE */
  int clip_on;     /* clip the item to `clip` (x, y, w, h in canvas space) */
  float clip[4];
  const char *family; /* text font family; NULL = the UI font. Not copied:
                         it must outlive the item (e.g. a static string) */
  /* Images: exactly one of rgba (copied), imbuf (borrowed: must outlive the
   * item) or src (a file, decoded through the cache at the box size). With
   * 4 coords the image is fitted into the box x0 y0 x1 y1 by `fit`; with 2 it
   * is drawn at its intrinsic size, placed by `anchor`. */
  const BKImBuf *imbuf;
  const char *src;
  int fit;   /* BK_FIT_* */
  int frame; /* animated src: 0 plays (each frame for its delay, looping as the file
              * says; paused while off screen); n > 0 shows frame n - 1 */
  BKVideo *video; /* images: a video's current frame (borrowed, as imbuf) */
  int no_hit;     /* a canvas with `hititems` lets the pointer through this item */
  /* BK_ITEM_EFFECT: a GPU shader (BK_effect_create) over the box x0 y0 x1 y1 (4 coords): the BUI
   * textures it samples (BUI_texture_*; unused slots 0) and its floats (copied; the effect's
   * n_floats are read, missing ones are 0). Where the GPU cannot run it (software raster, no
   * shader compiler, a compile error: BK_effect_error) the image of this item is drawn instead:
   * rgba / imbuf / src / video as for BK_ITEM_IMAGE, fitted into the box by `fit`; none: nothing. */
  int effect;
  int effect_inputs[BK_EFFECT_MAX_INPUTS];
  const float *effect_floats;
  int n_effect_floats;
  /* BK_ITEM_IMAGE: how far the image is faded out, 0 (opaque, the default)
   * to 1 (not drawn): an opacity that changes without a new image. */
  float fade;
  /* BK_ITEM_PASS: not drawn into the canvas but into a render target (BUI_target_create, GPU_raster.h):
   * `effect` over all of `effect_target`, sampling effect_inputs with effect_floats, as
   * BUI_raster_effect_to does; `effect` 0 fills the target with the 4 floats instead. The box x0 y0 x1
   * y1 (4 coords) is the canvas's own: the pass runs when the whole canvas is redrawn, in list order
   * (before the items that sample what it drew), once per such frame. Nothing is drawn where the GPU
   * cannot run it. */
  int effect_target;
} BKCanvasItem;
void BK_canvas_set_item(BKNode *canvas, const BKCanvasItem *item); /* insert or replace by id */
void BK_canvas_add_item(BKNode *canvas, const BKCanvasItem *item);
/* Immediate-mode hosts that rebuild the whole list each frame: overwrite the
 * item at `index` (index == count appends), reusing its buffers, then call
 * BK_canvas_truncate with the new count (drops the rest). Only items that changed are redrawn. */
void BK_canvas_put_item(BKNode *canvas, int index, const BKCanvasItem *item);
void BK_canvas_truncate(BKNode *canvas, int count); /* append, ids not checked */
void BK_canvas_delete(BKNode *canvas, int id);                     /* id < 0: all */
void BK_canvas_raise(BKNode *canvas, int id, int to_top);
int BK_canvas_count(BKNode *canvas);

/* Images on labels/buttons (drawn at their size) and "image" nodes (fitted):
 * straight RGBA (copied), a borrowed BKImBuf, or a source decoded through the cache. */
void BK_node_set_image(BKNode *node, const unsigned char *rgba, int w, int h);
void BK_node_set_imbuf(BKNode *node, const BKImBuf *ib);
void BK_node_set_image_source(BKNode *node, const char *src, int fit);
/* Animated sources play (0, the default) or show frame n - 1 (n > 0: paused). */
void BK_node_set_image_frame(BKNode *node, int frame);

/* -- custom nodes ("custom") ------------------------------------------------------------
 * A node whose drawing and input belong to the host: other UI systems embedded
 * in the kit (Dear ImGui, bindings/imgui) or hand-written editors. It gets
 *  - every pointer event over it, for all three buttons (several may be held),
 *    with the pointer grabbed from a press until the last release (motion keeps
 *    arriving outside the node, before any drag threshold);
 *  - precise wheel deltas (BK_scroll), vertical and horizontal;
 *  - keyboard focus when clicked (until another widget is clicked or
 *    BK_focus_node moves it), then every key press, typed text and key release
 *    (also while merely hovered, like other widgets);
 *  - a `frame` call at the start of BK_render when it asked for one
 *    (BK_custom_request_frame), its size changed or it was never drawn: the
 *    place to update state and BK_node_invalidate() itself (an immediate-mode
 *    frame). Requests while a frame runs are honored by BK_animating(), so
 *    window hosts render the next one paced to the display;
 *  - `draw` with the raster, clipped to the redrawn region inside the node.
 *    It may be called several times per render (one per damaged region) and
 *    for regions other widgets damaged, so it must draw the current state
 *    without changing it;
 *  - touch screen contacts as BK_custom_set_touch says (BK_TOUCH_MODE_*), and pinches and turns
 *    (two fingers or a trackpad) as MAGNIFY / ROTATE.
 * Positions are in raster pixels relative to the node's top-left corner. */
enum {
  BK_CUSTOM_PRESS = 1, /* button: 1 left, 2 middle, 3 right */
  BK_CUSTOM_RELEASE,
  BK_CUSTOM_MOTION,
  BK_CUSTOM_LEAVE,     /* the pointer left the node (not sent while grabbed) */
  BK_CUSTOM_WHEEL,     /* wheel_x, wheel_y */
  BK_CUSTOM_KEY,       /* keysym and/or text */
  BK_CUSTOM_KEYUP,     /* keysym */
  BK_CUSTOM_FOCUS,     /* keyboard focus gained */
  BK_CUSTOM_BLUR,      /* keyboard focus lost */
  BK_CUSTOM_TOUCH,     /* one contact (BK_TOUCH_MODE_RAW): touch_id, touch_phase, x, y */
  BK_CUSTOM_MAGNIFY,   /* magnify: a pinch about x, y */
  BK_CUSTOM_ROTATE,    /* rotate: a turn about x, y */
};

/* What a touch screen finger that lands on a custom node does (BK_custom_set_touch). */
enum {
  /* The default, as on a phone: a tap is a click, a drag scrolls (the node gets wheel events; a
   * contact in the widget-unit strip at its right edge is its scrollbar's: a press and a drag) and
   * two fingers pan, pinch and turn. */
  BK_TOUCH_MODE_SCROLL = 0,
  /* The finger is the pointer: a press at once, and its drag is the node's (ImGui's sliders and
   * window moves); two fingers still pan, pinch and turn. */
  BK_TOUCH_MODE_POINTER,
  /* Every contact that begins over the node arrives as BK_CUSTOM_TOUCH, any number at once, and
   * the node does its own gestures. */
  BK_TOUCH_MODE_RAW,
};

typedef struct BKCustomEvent {
  int type;            /* BK_CUSTOM_* */
  float x, y;          /* pointer, relative to the node */
  int button;          /* PRESS / RELEASE */
  int mods;            /* BK_SHIFT | BK_CTRL | BK_ALT (| BK_BUTTON* on pointer events) */
  int clicks;          /* PRESS: 2 for a double click */
  float wheel_x;       /* notches; > 0: scroll right (wheel tilted right) */
  float wheel_y;       /* notches; > 0: scroll up (wheel turned away) */
  const char *text;    /* KEY: UTF-8 text the key typed ("" for none) */
  const char *keysym;  /* KEY / KEYUP: X11 keysym name ("Return", "a", "F1"; "" for none) */
  int touch_id;        /* TOUCH: the host's id of the contact (unique while it is down) */
  int touch_phase;     /* TOUCH: BK_TOUCH_DOWN / MOVE / UP / CANCEL */
  float magnify;       /* MAGNIFY: scale change since the last one (0.1 = 10% larger) */
  float rotate;        /* ROTATE: degrees since the last one, > 0 counter-clockwise */
} BKCustomEvent;

typedef struct BKCustomClass {
  /* All optional. `event` returns 1 when it used the event (keys it ignores
   * reach the kit's shortcuts). */
  int (*event)(void *data, BKNode *node, const BKCustomEvent *e);
  void (*frame)(void *data, BKNode *node);
  /* `rect` = 4 ints: node x, y, w, h in raster pixels; the raster's clip is already set */
  void (*draw)(void *data, BKNode *node, BuiRaster *r, const int *rect);
  void (*free)(void *data, BKNode *node); /* the node is being freed */
  int natural_w, natural_h;               /* natural size (0: 8 x 8 widget units) */
} BKCustomClass;

/* Attaches the callbacks (copied) and their `data` to a "custom" node. */
int BK_custom_set(BKNode *node, const BKCustomClass *cls, void *data);
void *BK_custom_data(BKNode *node);
/* Ask for a `frame` call: ms <= 0 at the next render (requested right away;
 * from inside a frame: the next display frame), else in about `ms`
 * milliseconds (through BKHost.schedule; headless loops get it at the first
 * BK_render after the time passed). */
void BK_custom_request_frame(BKNode *node, int ms);
/* Pointer shape over the node (BK_CURSOR_*), applied right away when hovered. */
void BK_custom_set_cursor(BKNode *node, int cursor);
/* What a finger that lands on the node does: BK_TOUCH_MODE_* (BK_TOUCH_MODE_SCROLL by default). */
void BK_custom_set_touch(BKNode *node, int mode);
int BK_custom_has_focus(BKNode *node);
/* The context a node is shown in (NULL while detached). */
BKContext *BK_node_context(const BKNode *node);

/* -- text area (multi-line) -----------------------------------------------------------
 * Text via BK_set_str/get_str("value"); edits are byte offsets. */
void BK_textarea_insert(BKNode *n, int offset, const char *text);
void BK_textarea_delete(BKNode *n, int start, int end);
int BK_textarea_caret(BKNode *n);
void BK_textarea_set_caret(BKNode *n, int offset);
int BK_textarea_selection(BKNode *n, int *r_start, int *r_end);
void BK_textarea_set_selection(BKNode *n, int start, int end);
/* Colored spans (Text tags / syntax highlight): start/end offsets + RGBA. */
/* Styled ranges (Tk text tags): foreground and/or background color. */
typedef struct BKTextSpan {
  int start, end; /* byte offsets */
  float fg[4], bg[4];
  int has_fg, has_bg;
} BKTextSpan;
void BK_textarea_set_spans(BKNode *n, const BKTextSpan *spans, int count);
int BK_textarea_index_at(BKNode *n, int x, int y); /* window coordinates -> byte offset */
/* The window position (device pixels) of the top-left of the glyph at `offset`, and the line height. */
void BK_textarea_pos(BKNode *n, int offset, float *r_x, float *r_y, float *r_h);
void BK_textarea_see(BKNode *n, int offset);

/* -- tree columns ------------------------------------------------------------------------ */
void BK_tree_item_set_values(BKTreeItem *item, const char *const *values, int n);
/* Column headers via BK_set_strs(tree, "headers", ...). */

/* -- undo (Blender's Ctrl+Z / Ctrl+Shift+Z over UI value edits) ----------------------------- */
int BK_undo(BKContext *ctx);
int BK_redo(BKContext *ctx);
int BK_undo_depth(BKContext *ctx, int *r_redo);

/* -- animation (panel open/close) --------------------------------------------------------------
 * While BK_animating() is non-zero the host should keep rendering frames. */
int BK_animating(BKContext *ctx);
void BK_set_animations(int enabled); /* also animated images (off: reduced motion) */

/* -- context ------------------------------------------------------------------- */
BKContext *BK_context_new(BKNode *root);
void BK_context_free(BKContext *ctx);
void BK_context_set_host(BKContext *ctx, const BKHost *host);
/* The host object this context was given (BKHost.data), or NULL after the host
 * detached. A host that draws its own widgets into the kit finds its own
 * object back this way: the kit calls back with no other handle. */
void *BK_context_host_data(BKContext *ctx);
/* The binding's own pointer, stored and returned as it is. A native window
 * replaces BKHost.data with its own pointer (the window), so a binding that
 * needs its object back from a callback keeps it here: the kit never reads or
 * frees it. NULL by default, and the binding clears it before freeing. */
void BK_context_set_user(BKContext *ctx, void *user);
void *BK_context_user(BKContext *ctx);
void BK_context_set_header(BKContext *ctx, BKNode *header); /* fixed top bar */
BKNode *BK_context_root(BKContext *ctx);

/* Render into `r` (w x h). Redraws only damaged regions unless `full`.
 * Returns the number of redrawn regions (0 = nothing changed). The context keeps `r` as its
 * last frame (the eyedropper picks colors from it): keep it alive until the next BK_render
 * into another raster, or BK_context_free. */
int BK_render(BKContext *ctx, BuiRaster *r, int w, int h, int full);
/* The window is now w x h: lays out and reports the geometry (BK_EV_CONFIGURE) without drawing,
 * so a host whose handlers rebuild the tree does that before the first draw at the new size.
 * Returns 1 when the size changed. BK_render does the same, so calling this is optional. */
int BK_configure(BKContext *ctx, int w, int h);
int BK_needs_render(BKContext *ctx);

/* Input; each returns non-zero when something changed. */
int BK_press(BKContext *ctx, int x, int y, int mods);
int BK_release(BKContext *ctx, int x, int y, int mods);
int BK_motion(BKContext *ctx, int x, int y, int mods);
/* The host lost the pointer mid-press (a lost pointer capture, a dialog): Blender's EVT_BUT_CANCEL.
 * The pressed widget's interaction is cancelled whether it was dragged or not (a dragged value goes
 * back, as with Escape), a modal ends, and the press ends where the pointer last was, with no click
 * and no BK_EV_RELEASE. Every touch contact down is cancelled too (BK_TOUCH_CANCEL): the window
 * hosts do all of this when the window loses the focus. */
int BK_cancel(BKContext *ctx, int mods);
int BK_wheel(BKContext *ctx, int x, int y, int delta, int mods);
/* Precise scrolling (touchpads, tilt wheels): dx, dy in wheel notches,
 * dx > 0 right, dy > 0 up. Custom nodes receive the deltas as they are;
 * other widgets get BK_wheel steps (horizontal ones as Shift + wheel). */
int BK_scroll(BKContext *ctx, int x, int y, float dx, float dy, int mods);

/* Like BK_scroll, in pixels: dx / dy are the distance the content moves (touch drags and flings),
 * so scroll containers follow it exactly instead of stepping a notch per event. Raw wheel events
 * (BK_EV_WHEEL) carry the pixels in `b`. */
int BK_scroll_px(BKContext *ctx, int x, int y, float dx, float dy, int mods);

/* How the scrolls that follow come, for views that react to it (a list stretches past its end
 * while a finger drags, and lets go when the finger lifts). A wheel event's raw text carries it as
 * its third number. BK_SCROLL_END with zero deltas sends one last wheel event, with nothing to
 * scroll, to the node under (x, y): the finger lifted. */
enum {
  BK_SCROLL_WHEEL = 1, /* a wheel notch or a touchpad: the default */
  BK_SCROLL_DRAG = 2,  /* a finger is on the screen and moves the content */
  BK_SCROLL_FLING = 3, /* the content coasts on after the finger */
  BK_SCROLL_END = 4,   /* the finger lifted */
};
void BK_scroll_phase(BKContext *ctx, int phase);

/* -- Touch screens and trackpad gestures -----------------------------------------------------
 * A host sends every contact of a touch screen: `id` is the platform's (unique while the finger is
 * down), x, y window pixels as for BK_motion, `time_ms` the event's own time in milliseconds on any
 * monotonic clock (only differences count; <= 0: now) for the fling's velocity. The kit turns them
 * into what its widgets know, one model on every platform (Android's):
 *  - a finger that lands on a widget with a drag of its own (a slider, a number or text field, a
 *    scrollbar, an editor; BK_TOUCH_MODE_POINTER custom nodes) is the pointer at once: press,
 *    drag, release, with BK_FROM_TOUCH in the mods;
 *  - anywhere else the finger waits: lifted in place it is a click (a tap; two are a double
 *    click), held still for half a second it opens the context menu (BK_context_menu), moved past
 *    the touch slop it scrolls what is under it exactly as far as it went (BK_scroll_px with
 *    BK_SCROLL_DRAG) and when it lifts the content flings on along Android's curve
 *    (BK_SCROLL_FLING, then BK_SCROLL_END; BK_animating is non-zero meanwhile). A finger that
 *    lands on a fling stops it and clicks nothing;
 *  - a second finger cancels what the first one did (as BK_cancel: a dragged value goes back,
 *    nothing is clicked) and the two are a gesture until they lift: moving together they scroll
 *    (Blender's MOUSEPAN), spreading they magnify and turning they rotate about their centre
 *    (MOUSEZOOM, MOUSEROTATE: as BK_magnify, BK_rotate). No finger is the pointer again until all
 *    have lifted;
 *  - a custom node in BK_TOUCH_MODE_RAW gets the contacts that begin over it as they are;
 *  - no hover is left behind: the pointer leaves when the finger lifts.
 * BK_TOUCH_CANCEL: the platform took the contact back (a system gesture, a lost capture); nothing
 * it did is kept, and its x, y are not used. Returns non-zero when something changed. */
enum { BK_TOUCH_DOWN = 0, BK_TOUCH_MOVE, BK_TOUCH_UP, BK_TOUCH_CANCEL };
int BK_touch(BKContext *ctx, int id, int phase, float x, float y, double time_ms, int mods);
/* A trackpad pinch (GHOST_kTrackpadEventMagnify, Blender's MOUSEZOOM) about x, y: `delta` is the
 * scale change since the last one (0.1 = 10% larger). The node editor zooms; custom nodes get
 * BK_CUSTOM_MAGNIFY and "events" nodes BK_EV_GESTURE. */
int BK_magnify(BKContext *ctx, int x, int y, float delta, int mods);
/* A trackpad turn (GHOST_kTrackpadEventRotate, MOUSEROTATE) about x, y: degrees since the last
 * one, > 0 counter-clockwise (as NSEvent.rotation). */
int BK_rotate(BKContext *ctx, int x, int y, float degrees, int mods);

int BK_key(BKContext *ctx, const char *text, const char *keysym, int mods);
/* Called by a binding while it handles a key's raw event (BK_EV_KEY) when it acted on the key:
 * BK_key then returns 1 and no widget or shortcut sees the key. A host acts on a key BK_key
 * returned 0 for (Android's Back key finishes the activity). */
void BK_key_taken(BKContext *ctx);
int BK_context_menu(BKContext *ctx, int x, int y, int mods);

/* -- Input methods (IME) ------------------------------------------------------
 * Blender's model (GHOST_ImeWin32, wmIMEData, the text button's IME handling), one API for every
 * window host and binding. The IME is off until a text field or text area is being edited and
 * on only while it is, so shortcuts keep working with a CJK keyboard.
 *
 * Host side: forward the platform's composition events to BK_ime_event, then after each render
 * ask BK_ime_state whether the IME must be (re)started or moved, and tell the platform.
 * The kit draws the composition (underlined, at the caret) and inserts the result. */
typedef struct BKImeEvent {
  const char *result;     /* text the IME committed (UTF-8), "" = none */
  const char *composite;  /* text still being composed, "" = none */
  int cursor_pos;         /* the IME's caret as a byte offset in composite, -1 = none */
  int sel_start, sel_end; /* the clause being converted, bytes in composite, -1 = none */
} BKImeEvent;
enum { BK_IME_COMPOSITION_START = 0, BK_IME_COMPOSITION, BK_IME_COMPOSITION_END };
int BK_ime_event(BKContext *ctx, int type, const BKImeEvent *e);

typedef struct BKImeState {
  int enabled; /* a field takes text: the IME should be on */
  int restart; /* another field began being edited: end any composition, then begin */
  int x, y;    /* candidate window position in window pixels (top left origin) */
} BKImeState;
/* Fills `state`; returns non-zero when enabled, restart or the position changed since the last
 * call, which is the only time the host has anything to tell the platform. */
int BK_ime_state(BKContext *ctx, BKImeState *state);
/* Non-zero while a composition is in progress (a host should not treat keys as shortcuts). */
int BK_ime_composing(BKContext *ctx);
/* Raw-only input for host bindings (Tk's <KeyRelease>, <Button-2>, <ButtonRelease-3>):
 * forwarded to "events" nodes, no widget behavior. */
int BK_key_release(BKContext *ctx, const char *keysym, int mods);
int BK_button(BKContext *ctx, int x, int y, int button, int release, int mods);
void BK_timer(BKContext *ctx, int timer);
void BK_bind(BKContext *ctx, const char *combo, void *ref); /* "ctrl+s" -> BK_EV_CALL */
void BK_close_popups(BKContext *ctx);
void BK_set_pointer(BKContext *ctx, int x, int y);

/* Introspection (tests, tools). */
int BK_cursor(BKContext *ctx);
BKNode *BK_hover(BKContext *ctx);
BKNode *BK_focus(BKContext *ctx);
/* Give a text-editing node keyboard focus (starts editing, like a click);
 * NULL ends the current edit. Other nodes are ignored. */
void BK_focus_node(BKContext *ctx, BKNode *n);
char *BK_clipboard_get(BKContext *ctx); /* malloc'd UTF-8 or NULL */
void BK_clipboard_set(BKContext *ctx, const char *text);
int BK_modal_active(BKContext *ctx);
int BK_tooltip_visible(BKContext *ctx);
int BK_popup_count(BKContext *ctx);
BKNode *BK_popup(BKContext *ctx, int i);
BKNode *BK_popup_owner(BKContext *ctx, int i);
/* Menu popups: visible rows and their rects. */
int BK_menu_row_count(BKNode *menu);
const char *BK_menu_row_text(BKNode *menu, int i);
void BK_menu_row_rect(BKNode *menu, int i, int r_rect[4]);
/* Color picker popup parts: "area", "strip", "tabs", "slider0".."slider2",
 * "alpha", "hex", "dropper". */
BKNode *BK_picker_part(BKNode *picker, const char *name);

/* -- accessibility (screen readers; the "a11y" feature) ----------------------------------------
 * Each context has one accessibility tree, built by the kit when a screen reader (or any UI
 * Automation / AT-SPI / NSAccessibility client) asks for it, and kept up to date while one reads
 * it: nothing is built before. The kit's own nodes describe themselves (role, name, value, states
 * and bounds); a host that draws its own content into a node (an HTML engine on a canvas) attaches
 * it as a subtree of flat BKA11yNodes. The native window hosts serve the tree to the platform
 * (bui-a11y, AccessKit); headless hosts and tests read it with BK_a11y_tree.
 *
 * Requests from the screen reader come back as BK_a11y_action: on the kit's nodes the kit performs
 * them; on a subtree's nodes it sends the subtree's node BK_EV_A11Y_ACTION (ref = BKA11yRequest *,
 * valid during the call) and the host performs them. Without the feature the API stays and
 * reports it missing (BK_a11y_supported() 0). */

/* Roles: what a node is (WAI-ARIA's roles, as AccessKit has them). Hosts map their own elements
 * (HTML tags and ARIA roles) to these. BK_ROLE_GENERIC is a container a reader skips (its children
 * are its parent's). */
enum {
  BK_ROLE_GENERIC = 0,
  BK_ROLE_WINDOW,
  BK_ROLE_DOCUMENT,
  BK_ROLE_GROUP,
  BK_ROLE_PANE, /* a screen area or region */
  BK_ROLE_LABEL, /* static text */
  BK_ROLE_PARAGRAPH,
  BK_ROLE_HEADING, /* level: 1..6 */
  BK_ROLE_LINK,
  BK_ROLE_BUTTON,
  BK_ROLE_CHECKBOX,
  BK_ROLE_RADIO,
  BK_ROLE_SWITCH,
  BK_ROLE_TEXT_INPUT,
  BK_ROLE_MULTILINE_TEXT_INPUT,
  BK_ROLE_SEARCH_INPUT,
  BK_ROLE_PASSWORD_INPUT,
  BK_ROLE_SPIN_BUTTON, /* number fields */
  BK_ROLE_SLIDER,
  BK_ROLE_COMBO_BOX,
  BK_ROLE_LIST_BOX,
  BK_ROLE_LIST_BOX_OPTION,
  BK_ROLE_LIST,
  BK_ROLE_LIST_ITEM,
  BK_ROLE_TREE,
  BK_ROLE_TREE_ITEM, /* level: depth from 1 */
  BK_ROLE_TABLE,
  BK_ROLE_ROW,
  BK_ROLE_CELL,
  BK_ROLE_COLUMN_HEADER,
  BK_ROLE_ROW_HEADER,
  BK_ROLE_MENU,
  BK_ROLE_MENU_BAR,
  BK_ROLE_MENU_ITEM,
  BK_ROLE_MENU_ITEM_CHECKBOX,
  BK_ROLE_MENU_ITEM_RADIO,
  BK_ROLE_TAB_LIST,
  BK_ROLE_TAB,
  BK_ROLE_TAB_PANEL,
  BK_ROLE_PROGRESS,
  BK_ROLE_METER,
  BK_ROLE_IMAGE,
  BK_ROLE_COLOR_WELL,
  BK_ROLE_SCROLL_BAR,
  BK_ROLE_SCROLL_VIEW,
  BK_ROLE_TOOLBAR,
  BK_ROLE_DIALOG,
  BK_ROLE_ALERT_DIALOG,
  BK_ROLE_ALERT,
  BK_ROLE_STATUS,
  BK_ROLE_LOG,
  BK_ROLE_NAVIGATION,
  BK_ROLE_MAIN,
  BK_ROLE_BANNER,
  BK_ROLE_CONTENT_INFO,
  BK_ROLE_COMPLEMENTARY,
  BK_ROLE_REGION,
  BK_ROLE_FORM,
  BK_ROLE_SEARCH,
  BK_ROLE_ARTICLE,
  BK_ROLE_FIGURE,
  BK_ROLE_DETAILS,
  BK_ROLE_SUMMARY,
  BK_ROLE_CANVAS,
  BK_ROLE_VIDEO,
  BK_ROLE_RADIO_GROUP,
  BK_ROLE_TOOLTIP,
  BK_ROLE_CODE,
  BK_ROLE_BLOCKQUOTE,
  BK_ROLE_CAPTION,
  BK_ROLE_LEGEND,
  BK_ROLE_TERM,
  BK_ROLE_DEFINITION,
  BK_ROLE_DESCRIPTION_LIST,
  BK_ROLE_TIME,
  BK_ROLE_COUNT
};

/* States and abilities (BKA11yNode.flags). A state needs its ability: CHECKED / MIXED need
 * CHECKABLE (not both), EXPANDED needs EXPANDABLE, SELECTED needs SELECTABLE, FOCUSED needs
 * FOCUSABLE; one LIVE_ at most. */
enum {
  BK_A11Y_FOCUSABLE = 1 << 0,
  BK_A11Y_FOCUSED = 1 << 1, /* has the keyboard focus (one node of the tree at most) */
  BK_A11Y_DISABLED = 1 << 2,
  BK_A11Y_CHECKABLE = 1 << 3, /* has a checked state: checkboxes, radios, switches, toggles */
  BK_A11Y_CHECKED = 1 << 4,
  BK_A11Y_MIXED = 1 << 5,
  BK_A11Y_EXPANDABLE = 1 << 6,
  BK_A11Y_EXPANDED = 1 << 7,
  BK_A11Y_SELECTABLE = 1 << 8,
  BK_A11Y_SELECTED = 1 << 9,
  BK_A11Y_CLICKABLE = 1 << 10,
  BK_A11Y_EDITABLE = 1 << 11, /* its text value can be set */
  BK_A11Y_NUMERIC = 1 << 12,  /* num, min, max and step hold its value */
  BK_A11Y_READONLY = 1 << 13,
  BK_A11Y_REQUIRED = 1 << 14,
  BK_A11Y_MULTISELECTABLE = 1 << 15,
  BK_A11Y_LIVE_POLITE = 1 << 16, /* its changes are announced when the reader is idle */
  BK_A11Y_LIVE_ASSERTIVE = 1 << 17, /* ... at once */
  BK_A11Y_POPUP = 1 << 18,    /* opens a menu */
  BK_A11Y_MODAL = 1 << 19,
  BK_A11Y_INVALID = 1 << 20,
  BK_A11Y_VISITED = 1 << 21,
  BK_A11Y_CONTEXT_MENU = 1 << 22, /* has a context menu */
  BK_A11Y_CLIPS = 1 << 23,    /* clips its children (scroll containers) */
  BK_A11Y_DEFAULT = 1 << 24,  /* the default button */
  BK_A11Y_FLAGS_ALL = (1 << 25) - 1
};

/* One node of a flat accessibility tree: a parent comes before its children, and siblings come
 * in reading order. */
typedef struct BKA11yNode {
  uint64_t id;      /* a subtree: the host's key, nonzero and unique in it (kept across updates) */
  int32_t parent;   /* index of the parent node; -1: a child of the node holding the subtree */
  uint16_t role;    /* BK_ROLE_* */
  uint16_t level;   /* headings 1..6, tree items' depth from 1; 0: none */
  uint32_t flags;   /* BK_A11Y_* */
  const char *name; /* UTF-8; NULL or "": none */
  const char *description;
  const char *value; /* the value as text (text fields, combo boxes ...) */
  float x, y, w, h;  /* bounds in window pixels */
  double num, min, max, step; /* BK_A11Y_NUMERIC: the value and its range (NaN: unbounded) */
  /* a subtree: a kit node shown here (an HTML form control that is a kit widget). Its role,
   * value, states and actions are the kit node's; a name given here replaces its own. */
  BKNode *widget;
} BKA11yNode;

/* What a screen reader asks for (BK_a11y_action, BK_EV_A11Y_ACTION). */
enum {
  BK_A11Y_CLICK = 0, /* the default action */
  BK_A11Y_FOCUS,
  BK_A11Y_SET_VALUE, /* text, else num */
  BK_A11Y_INCREMENT,
  BK_A11Y_DECREMENT,
  BK_A11Y_EXPAND,
  BK_A11Y_COLLAPSE,
  BK_A11Y_SCROLL_INTO_VIEW,
  BK_A11Y_CONTEXT_MENU_SHOW,
  BK_A11Y_ACTION_COUNT
};
typedef struct BKA11yRequest {
  uint64_t id; /* BK_a11y_action: a tree node's id; BK_EV_A11Y_ACTION: the host's key */
  int action;  /* BK_A11Y_CLICK ... */
  double num;
  const char *text; /* BK_A11Y_SET_VALUE's text, NULL: num */
} BKA11yRequest;

/* 1 when the kit was built with the "a11y" feature. */
int BK_a11y_supported(void);
/* 1 while a screen reader reads the context `node` is in: only then does a host need to keep its
 * subtrees. When one starts, the root gets BK_EV_A11Y_TREE. */
int BK_a11y_wanted(const BKNode *node);
/* The host's content of `node` as its accessibility subtree (copied), shown in place of the
 * node's own children; n = 0 removes it. Checked here: ids nonzero and unique, parents earlier,
 * roles, flags and strings (UTF-8) valid, widgets in the same tree and not around `node`. Returns
 * 1, or 0 for bad input (the previous subtree stays). */
int BK_a11y_set_subtree(BKNode *node, const BKA11yNode *nodes, int n);
/* The context's tree, built now (and the context counts as read from then on): its root first
 * (a BK_ROLE_WINDOW named `title`), *r_focus the id of the focused node. The array and its
 * strings stay valid until the next call. Returns the node count (0 without the feature). */
int BK_a11y_tree(BKContext *ctx, const char *title, const BKA11yNode **r_nodes, uint64_t *r_focus);
/* Perform a screen reader's request on a node of the last tree (req->id). Returns 1 when done. */
int BK_a11y_action(BKContext *ctx, const BKA11yRequest *req);

/* -- native window host (Win32, X11, macOS Cocoa; BK_window_supported() is 0 elsewhere,
 * and on macOS off the main thread: AppKit is main-thread only) -----------------------
 * The window owns a raster, drives the context (input -> render -> present
 * without leaving C) and installs the host services (cursor, warp,
 * clipboard, tooltip timer); BKHost.emit set before is kept for callbacks. */
typedef struct BKWindow BKWindow;
typedef struct BKWindowCallbacks {
  void *data;
  void (*on_timer)(void *data, BKWindow *win, int id); /* BK_window_timer fired */
  int (*on_close)(void *data, BKWindow *win);          /* return 0 to keep it open */
  /* BK_window_request_frame: called right before the frame renders, so a host
   * can rebuild its UI for exactly the frame that presents it. */
  void (*on_frame)(void *data, BKWindow *win);
  /* The window got (1) or lost (0) the keyboard focus (GHOST_kEventWindowActivate). */
  void (*on_focus)(void *data, BKWindow *win, int active);
  /* What the app draws at (x, y), in physical pixels, in a window whose title bar it draws
   * ("override" 2): a BK_WINDOW_AREA_*. Windows asks as the pointer moves (WM_NCHITTEST), so the
   * system moves the window from a drag area and shows its snap layouts over a maximize button.
   * NULL: all of it is the app's. */
  int (*hit_test)(void *data, BKWindow *win, int x, int y);
} BKWindowCallbacks;
enum {
  BK_WINDOW_AREA_CLIENT = 0, /* the app's own (buttons, text ...) */
  BK_WINDOW_AREA_DRAG = 1,   /* moves the window, as a title bar does */
  BK_WINDOW_AREA_MIN = 2,
  BK_WINDOW_AREA_MAX = 3,
  BK_WINDOW_AREA_CLOSE = 4,
};
int BK_window_supported(void);
BKWindow *BK_window_new(BKContext *ctx, const char *title, int width, int height);
void BK_window_free(BKWindow *win);
void BK_window_set_callbacks(BKWindow *win, const BKWindowCallbacks *cb);
void BK_window_show(BKWindow *win);
void BK_window_close(BKWindow *win);
int BK_window_is_open(BKWindow *win);
void BK_window_set_title(BKWindow *win, const char *title);
void BK_window_set_size(BKWindow *win, int width, int height); /* logical pixels */
void BK_window_get_size(BKWindow *win, int *r_width, int *r_height);
BuiRaster *BK_window_raster(BKWindow *win);
/* GPU rendering (Direct3D 11): windows start on the GPU when
 * BUI_gpu_set_default(1) was called or BUI_GPU=1; this turns it on for one
 * window. The device is created in the background (the first frames use the
 * software raster) and the window falls back to software if it fails.
 * BK_window_gpu() is 1 once frames are drawn on the GPU. */
void BK_window_set_gpu(BKWindow *win, int on);
int BK_window_gpu(BKWindow *win);
int BK_window_frames(BKWindow *win);
void BK_window_render_now(BKWindow *win);
int BK_window_timer(BKWindow *win, int ms); /* one-shot; returns its id, -1 when the window holds no more timers */
/* Ask for an animation frame: `on_frame` runs before the next render. With
 * `vsync`, consecutive frames are paced to the display's refresh. */
void BK_window_request_frame(BKWindow *win, int vsync);
void BK_window_cancel_timer(BKWindow *win, int id);
void *BK_window_handle(BKWindow *win);       /* HWND / X11 Window / NSWindow * */
/* Window-manager requests (Tk's wm): "pos" (x, y), "minsize"/"maxsize" (w, h),
 * "resizable" (w, h), "topmost" (a), "alpha" (a), "override" (a), "state"
 * (0 normal, 1 iconic, 2 withdrawn, 3 zoomed), "lift", "lower", "focus".
 * "override" 1 has no frame (pop-ups); 2 is a window whose title bar the app draws: on Windows it
 * keeps the system's resize edges, snap and shadow and asks `hit_test` for the rest, elsewhere it
 * has no frame. "move" (from a press): the window manager moves the window with the pointer, and
 * the press ends there: its release clicks and releases nothing.
 * "transparent" (a): per-pixel alpha, no region background. On Linux set it
 * before show (X11 makes the window again; the OpenGL renderer uses its 32-bit visual). On Windows
 * the window has no frame: with the Direct3D 11 renderer DWM blends the alpha of its frames
 * (blur-behind), else the raster is shown with UpdateLayeredWindow (the window is made again). On macOS it is a
 * non-opaque window with a clear background.
 * "layer" (layer, keyboard; Wayland with wlr-layer-shell): a layer surface instead of a
 * toplevel, layer 0 background .. 3 overlay (-1: a toplevel again), keyboard 0 none,
 * 1 exclusive, 2 on demand. "anchor" (edges, exclusive zone): edges top 1, bottom 2, left 4,
 * right 8; anchored at both edges of an axis, the surface fills it. wm_get("layer") gives
 * (1 when the compositor has layer shell, the window's layer). */
void BK_window_wm(BKWindow *win, const char *key, double a, double b);
/* Queries: "pos", "state", "screen" (w, h), "pointer" (x, y), "scale". */
int BK_window_wm_get(BKWindow *win, const char *key, double *r_a, double *r_b);
/* Message loop: run until every window is closed (or BK_window_quit). */
void BK_window_run(void);
int BK_window_pump(void); /* handle pending messages; returns open windows */
void BK_window_quit(void);
void BK_window_set_stop_check(int (*stop)(void)); /* polled after each message */
/* Waking the loop from other threads (a UI thread driven by another runtime,
 * e.g. Node): BK_window_wake_init(cb) on the loop's thread, then
 * BK_window_wake() from any thread makes the loop call cb soon (wakes are
 * coalesced, and survive Win32's modal move/resize loops). With keep-alive,
 * BK_window_run keeps running with no windows open, until BK_window_quit. */
int BK_window_wake_init(void (*cb)(void));
void BK_window_wake(void);
void BK_window_set_keep_alive(int on);

/* -- desktop shell (kit/intern/shell): tray icons, notifications, taskbar progress, recent files
 * UI-thread API (the window loop's thread; on macOS the main thread); the loop delivers the
 * events. Blender's GHOST is the model where it has the part: the taskbar progress is
 * GHOST_IWindow::setProgressBar / endProgressBar and the recent files are
 * GHOST_ISystemPaths::addToSystemRecentFiles. The tray and notifications follow tauri's
 * tray-icon / muda and notify-rust:
 *   Windows  Shell_NotifyIconW (menu: TrackPopupMenu); notifications are the tray icon's balloon,
 *            which Windows 10 and 11 show as a toast; ITaskbarList3; SHAddToRecentDocs
 *   Linux    D-Bus with libdbus-1 loaded at run time: StatusNotifierItem + com.canonical.dbusmenu,
 *            org.freedesktop.Notifications, the launcher entry (com.canonical.Unity.LauncherEntry,
 *            per app), ~/.local/share/recently-used.xbel
 *   macOS    NSStatusItem + NSMenu, UNUserNotificationCenter (an app bundle; else
 *            NSUserNotificationCenter), the Dock icon's progress, NSDocumentController
 * BK_shell_features() has a bit for each part this build and system have; without one, its calls
 * return 0 (NULL) and do nothing. Built without BUI_SHELL, it is 0. */
enum {
  BK_SHELL_TRAY = 1 << 0,     /* BK_tray_* */
  BK_SHELL_NOTIFY = 1 << 1,   /* BK_notify */
  BK_SHELL_PROGRESS = 1 << 2, /* BK_window_set_progress */
  BK_SHELL_RECENT = 1 << 3,   /* BK_shell_add_recent */
};
int BK_shell_features(void);
/* Who the app is to the shell (set it first): Windows' AppUserModelID
 * (SetCurrentProcessExplicitAppUserModelID, as GHOST_SystemWin32), the desktop file's id on Linux
 * ("org.example.App" for org.example.App.desktop: the launcher entry, the tray's id and the
 * notifications' app name). Default: the executable's name. */
void BK_shell_set_app_id(const char *id);
/* One listener for every shell event (copied; NULL: none):
 *   BK_EV_CLICK     a tray icon was clicked: a = button (1 left, 2 middle, 3 right; a right click
 *                   on an icon with a menu opens the menu instead)
 *   BK_EV_DOUBLE    a tray icon was double-clicked (Windows)
 *   BK_EV_CALL      a tray menu item was chosen: ref = its BKMenuSpec.ref, a = its id (items
 *                   numbered from 1 in order, submenus' items after their parent)
 *   BK_EV_ACTIVATE  a notification was clicked: tray = NULL, a = its id (BK_notify) */
typedef struct BKTray BKTray;
typedef struct BKShellCallbacks {
  void *data;
  void (*emit)(void *data, BKTray *tray, int kind, void *ref, double a, double b);
} BKShellCallbacks;
void BK_shell_set_callbacks(const BKShellCallbacks *cb);
/* A tray icon (Windows' notification area, the status bar). `icon`: an image file (any format
 * BK_imbuf_load reads) or a Blender icon's name ("BLENDER", see BK_icon_id), drawn at the
 * system's size; NULL: the app's own icon. NULL when there is no tray (see BK_shell_features). */
BKTray *BK_tray_new(const char *icon, const char *tooltip);
void BK_tray_free(BKTray *tray);
int BK_tray_set_icon(BKTray *tray, const char *icon); /* 0: not an image or icon BUI reads */
int BK_tray_set_tooltip(BKTray *tray, const char *tooltip);
/* Its menu, copied as BK_menubutton_set_items (refs retained while set): text, `checked` (-1
 * none, 0/1 a check mark), `enabled`, `sub` (a submenu), NULL or "-" text for a separator, `fn`
 * called instead of BK_EV_CALL; icon and shortcut are not shown. n = 0 removes it. */
int BK_tray_set_menu(BKTray *tray, const BKMenuSpec *items, int n);
/* A desktop notification; `icon` as a tray icon's (NULL: the app's). Returns its id (> 0), 0
 * when it cannot be shown. On Windows it is a tray icon's balloon: the first BKTray's, else an
 * icon of its own that shows while the notification does. */
int BK_notify(const char *title, const char *body, const char *icon);
/* The window's taskbar button shows a progress (Windows: ITaskbarList3; macOS: the Dock icon, as
 * GHOST_WindowCocoa::setProgressBar; Linux: the app's launcher entry). `value` 0..1 (clamped).
 * Returns 1 when shown. */
enum {
  BK_PROGRESS_NONE = 0,      /* hidden (GHOST endProgressBar) */
  BK_PROGRESS_NORMAL,
  BK_PROGRESS_INDETERMINATE, /* busy, no value (Windows' marquee) */
  BK_PROGRESS_PAUSED,
  BK_PROGRESS_ERROR,
};
int BK_window_set_progress(BKWindow *win, int state, float value);
/* Adds a file to the system's recent documents (Windows: the jump list's Recent and Explorer's
 * recent items). Returns 1 when added. */
int BK_shell_add_recent(const char *path);

#ifdef __ANDROID__
/* Android: the host is the activity's surface (kit_window_android.c). `android_main` passes its
 * `struct android_app *` before anything else, which installs the host's input and lifecycle
 * callbacks and starts a new run (a relaunch after Back reuses the process); BK_window_supported()
 * is 1 from then on. `android_main` calls BK_android_detach before it returns (the glue then frees
 * the app): a BK_window_wake from another thread does nothing from then on. BK_android_assets is
 * the APK's `AAssetManager *` (the assets/ folder). BK_android_activity is the `ANativeActivity *`
 * (its `vm` and `clazz` are what JNI code needs), NULL while no activity runs.
 *
 * Attaching points HOME at the app's private files folder, XDG_CACHE_HOME and TMPDIR at its cache
 * folder (which the system may clear), so code that asks for the usual folders (Rust's `dirs`)
 * gets folders the app may write. Variables already set are left alone. */
void BK_android_attach(void *android_app);
void BK_android_detach(void);
void *BK_android_assets(void);
void *BK_android_activity(void);
#endif

/* One of Blender's widgets drawn straight into a raster, outside any BKContext: the same
 * drawing (interface_widgets.cc port, theme, Inter text) the kit's own nodes use. For
 * other toolkits drawing Blender's widgets (Dear ImGui's Blender widgets,
 * bindings/imgui/blender). Coordinates in raster pixels at BK_scale(). */
enum {
  BK_WIDGET_BUTTON = 1,   /* push button (wcol_regular), text centered */
  BK_WIDGET_TOGGLE,       /* toggle button (wcol_toggle), SELECTED = on */
  BK_WIDGET_CHECKBOX,     /* option box + text (wcol_option), SELECTED = checked */
  BK_WIDGET_RADIO,        /* round option + text, SELECTED = chosen */
  BK_WIDGET_NUMBER,       /* number field with step arrows (wcol_num) */
  BK_WIDGET_SLIDER,       /* number slider (wcol_numslider), value = fill factor */
  BK_WIDGET_TEXT,         /* text field (wcol_text) */
  BK_WIDGET_MENU,         /* menu button with the pulldown arrows (wcol_menu) */
  BK_WIDGET_PULLDOWN,     /* header pulldown (wcol_pulldown) */
  BK_WIDGET_MENU_ITEM,    /* menu row (wcol_menu_item); text2 = shortcut; value: 1/2 = check
                             box off/on at aux[0..1], 3 = submenu arrow */
  BK_WIDGET_LIST_ITEM,    /* list row (wcol_list_item) */
  BK_WIDGET_SWATCH,       /* color swatch, color = rgba (checker under alpha) */
  BK_WIDGET_PROGRESS,     /* progress bar (wcol_progress), value = factor */
  BK_WIDGET_TAB,          /* tab (wcol_tab), SELECTED = the current tab */
  BK_WIDGET_PANEL_HEADER, /* panel header: disclosure arrow + title, OPEN */
  BK_WIDGET_DISCLOSURE,   /* tree row: hover/selected row, disclosure triangle, text, OPEN;
                             aux[0] = triangle center x (0: no triangle) */
  BK_WIDGET_MENU_BACK,    /* menu / popup backdrop with its shadow */
  BK_WIDGET_TOOLTIP_BACK, /* tooltip backdrop */
  BK_WIDGET_SEPARATOR,    /* separator line (horizontal unless h > w) */
  BK_WIDGET_LABEL,        /* text alone, at text_rect, color (a < 0: theme text) */
  BK_WIDGET_ARROW,        /* push button with a triangle, value = 0 right 1 down 2 left 3 up */
  BK_WIDGET_BOX,          /* box backdrop (wcol_box) */
};
enum {
  BK_WS_HOVER = 1 << 0,
  BK_WS_PRESSED = 1 << 1,
  BK_WS_SELECTED = 1 << 2,
  BK_WS_DISABLED = 1 << 3,
  BK_WS_EDITING = 1 << 4,    /* text being typed (text field look) */
  BK_WS_HOVER_LEFT = 1 << 5, /* number field: over the left / right step arrow */
  BK_WS_HOVER_RIGHT = 1 << 6,
  BK_WS_MIXED = 1 << 7,      /* checkbox: indeterminate */
  BK_WS_FLAT = 1 << 8,       /* no emboss: backdrop on hover only */
  BK_WS_OPEN = 1 << 9,       /* panel header / tree row expanded */
};
/* Corners for aligned groups (Blender's CNR_*): top-left 1, top-right 2, bottom-right 4,
 * bottom-left 8; BK_CORNERS_ALL for a lone widget. */
enum { BK_CORNERS_ALL = 15 };
typedef struct BKWidgetDraw {
  int kind, state, corners;
  int align;          /* text alignment: 0 left, 1 center, 2 right; -1 the widget's own */
  float rect[4];      /* x, y, w, h */
  float clip[4];      /* x0, y0, x1, y1 narrowing the raster's clip; x1 <= x0: none */
  float text_rect[4]; /* where text goes for LABEL / LIST_ITEM / MENU_ITEM / DISCLOSURE;
                         w <= 0: the widget's own text placement */
  float value;
  float color[4];     /* SWATCH color; LABEL text color (a < 0: theme) */
  float aux[4];
  const char *text;   /* label (UTF-8, may be NULL) */
  const char *text2;  /* NUMBER / SLIDER: value text drawn right of `text`; MENU_ITEM: shortcut */
} BKWidgetDraw;
void BK_draw_widget(BuiRaster *r, const BKWidgetDraw *w);
/* Width of `s` (len < 0: NUL-terminated) in the UI font at BK_scale(). */
float BK_text_width(const char *s, int len);

/* Evaluate Blender-style number input ("2*pi", "1/3 + 2^2"): Blender's
 * BLI_expr_pylike_eval (+ - * / // % ** ^, comparisons, and/or/not, x if c
 * else y, pi e tau, min max sin cos sqrt atan2 floor ...). */
int BK_eval_number(const char *expr, double *r_value);

/* -- file browser (Blender's File Browser, editors/space_file) -------------------------------
 * BK_node_new("filebrowser") is the whole browser: bookmark panels (Volumes, System,
 * Bookmarks, Recent), the directory-path bar, the file list (Name / Date Modified / Size,
 * click a header to sort) and the execute bar. Put it in any window; it fills its rect.
 *  strings  "dir", "file" (a name, or a path whose folder becomes "dir"), "button" (execute
 *           label), "search", "bookmarks_file" (default $XDG_CONFIG_HOME/bui/bookmarks.txt,
 *           %APPDATA%\bui\bookmarks.txt, or $BUI_BOOKMARKS); get "path" (first result)
 *  numbers  "mode" (0 open, 1 save, 2 directory), "multiple", "hidden", "filter" (index),
 *           "sort" (0 name, 1 date, 2 size), "invert"; get "state" (0 browsing, 1 chosen,
 *           -1 cancelled), "count", "selected"; set "execute", "cancel", "refresh" to act
 *  lists    "filters": one "Label\tpattern pattern ..." per entry ("*.py", or ".py");
 *           get "result": the chosen paths
 *  events   BK_EV_SUBMIT (a = state) when chosen or cancelled, BK_EV_CHANGE on a folder change
 * Keys: Return opens / executes, BackSpace or Alt+Up parent, Alt+Left / Alt+Right history,
 * Ctrl+H hidden files, Ctrl+B bookmark the folder, Delete on a bookmark removes it, I new
 * folder, F2 rename, R refresh, A / Alt+A (de)select all with "multiple", Escape cancels.
 *
 * BK_file_dialog runs one in its own native window until it is answered: returns the number
 * of chosen paths (0 cancelled, -1 no window host), stored NULL-terminated in *r_paths
 * (free with BK_file_dialog_free). `filters` as above. */
int BK_file_dialog(const char *title,
                   int mode,
                   const char *dir,
                   const char *file,
                   const char *const *filters,
                   int nfilters,
                   int multiple,
                   char ***r_paths);
void BK_file_dialog_free(char **paths);

/* Menu search ranks with Blender's string search (word initials, typos);
 * items chosen from a search rank first for short queries (Blender's recent
 * searches). On by default, kept in memory; load/save use one line per item. */
void BK_recent_searches_enable(int enabled);
void BK_recent_searches_clear(void);
void BK_recent_searches_load(const char *path);
void BK_recent_searches_save(const char *path);

#ifdef __cplusplus
}
#endif
