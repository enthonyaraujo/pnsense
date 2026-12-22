#define _POSIX_C_SOURCE 200809L

#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "chamfer.h"
#include "driver.h"
#include "eco.h"
#include "fangauge.h"
#include "gpu-profile.h"
#include "power-hold.h"
#include "settings.h"
#include "style.h"
#include "whisper.h"

#define HISTORY 120
#define WINDOW_WIDTH 1100
#define WINDOW_HEIGHT 700
#define NARROW_BREAKPOINT 700
#define COMPACT_BREAKPOINT 520
#define DASHBOARD_MARGIN 22
#define PANEL_SPACING 12
#define CONTROL_TRACKS 7
#define MONITOR_TRACKS 6
#define CHART_HEIGHT 170
#define MAX_PROFILE_BTNS 8

typedef struct App App;

typedef struct {
    App *app;
    int index;
} FanSlot;

typedef struct {
    App *app;
    int index;
} ChartData;

struct App {
    SenseBackend backend;
    GMutex backend_lock;
    SenseSample sample;
    DriverDiagnostics diag;
    gboolean diag_ready;

    /* Window & responsive layout containers */
    GtkWidget *window;
    GtkWidget *overlay;
    GtkWidget *scrim;
    GtkWidget *main_box;
    GtkWidget *header_subtitle;
    GtkWidget *settings_btn;

    /* Dismissible relogin / driver banner */
    GtkWidget *relog_banner;
    GtkWidget *relog_label;
    GtkWidget *relog_action_btn;
    gboolean banner_dismissed;

    /* Fan control */
    GtkWidget *mode[3];
    GtkWidget *fan_hint;
    GtkWidget *custom_box[2];
    GtkWidget *auto_chk[2];
    GtkWidget *sliders[2];
    GtkWidget *pct_lbl[2];
    GtkWidget *gauge[2];
    FanSlot fan_state[2];
    gboolean pointer_dragging[2];
    guint slider_debounce[2];
    gboolean updating_sliders;

    /* Power plan & Monitoring */
    GtkWidget *dashboard;
    GtkWidget *power_tab[2]; /* 0=AC, 1=Battery */
    GtkWidget *profile_box;
    GtkWidget *profile_btns[MAX_PROFILE_BTNS];
    char profile_names[MAX_PROFILE_BTNS][64];
    int profile_count;
    int power_tab_selected; /* 0=AC, 1=Battery */
    int last_ac;            /* -1=uninitialized, 0=Battery, 1=AC */
    gboolean power_tab_initialized;
    char saved_plan_ac[64];
    char saved_plan_bat[64];
    char last_choices_for_tab[256];
    int last_built_tab;
    gboolean last_sense_labels;
    GtkWidget *power_summary;

    GtkWidget *monitor_panel_w;
    GtkWidget *chart[2];
    GtkWidget *temp_lbl[2];
    GtkWidget *load_lbl[2];
    GtkWidget *sub_lbl[2];
    ChartData chart_data[2];

    /* Settings side drawer & Toast */
    SettingsDrawer *drawer;
    GtkWidget *toast_box;
    GtkWidget *toast_lbl;
    guint toast_timer;

    /* Telemetry history */
    char choices[256];
    int temps[2][HISTORY];
    int loads[2][HISTORY];
    unsigned head;
    unsigned count;
    guint poll_timer;

    /* Runtime & power state */
    gboolean nvidia;
    gboolean poll_in_flight;
    gboolean op_in_flight;
    gboolean custom_editing;
    gboolean sliders_initialized;
    gboolean suspended;
    gboolean window_inactive;
    gboolean reduce_motion;
    gboolean is_narrow;
    int last_win_width;
    guint layout_idle;

    /* Capture support for visual verification */
    gboolean captured;
    GdkPaintable *capture_paintable;

    GDBusConnection *sys_bus;
    guint sleep_sub_id;
};

static void trigger_poll_async(App *a);
static void trigger_diag_async(App *a);
static void on_settings_hardware_changed(gpointer data);
static gboolean capture_drawer_delayed_cb(gpointer data);
static void sync_profile_buttons(App *a);

/* --- Screenshot helper (optional env-gated) --- */

static void capture_paintable_to_png(GtkWidget *w, GdkPaintable *paintable, const char *path) {
    if (!w || !paintable || !path || !*path)
        return;
    int width = gtk_widget_get_width(w);
    int height = gtk_widget_get_height(w);
    if (width <= 0 || height <= 0)
        return;
    GtkSnapshot *snap = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snap, (double)width, (double)height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snap);
    if (!node)
        return;
    GskRenderer *renderer = gtk_native_get_renderer(GTK_NATIVE(w));
    if (renderer) {
        graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height);
        GdkTexture *tex = gsk_renderer_render_texture(renderer, node, &bounds);
        if (tex) {
            gdk_texture_save_to_png(tex, path);
            g_object_unref(tex);
        }
    }
    gsk_render_node_unref(node);
}

/* --- Widget helpers --- */

static GtkWidget *os_label(const char *v, const char *klass) {
    GtkWidget *w = gtk_label_new(v);
    if (klass)
        gtk_widget_add_css_class(w, klass);
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    return w;
}

static GtkWidget *os_box(GtkOrientation o, int spacing) {
    return gtk_box_new(o, spacing);
}

static void os_add(GtkWidget *b, GtkWidget *w) {
    gtk_box_append(GTK_BOX(b), w);
}

static GtkWidget *os_button(const char *title, const char *extra_class) {
    GtkWidget *w = gtk_button_new_with_label(title);
    gtk_widget_add_css_class(w, "os-btn");
    if (extra_class)
        gtk_widget_add_css_class(w, extra_class);
    return w;
}

static GtkWidget *profile_button(const char *title) {
    GtkWidget *button = gtk_button_new_with_label(title);
    gtk_widget_add_css_class(button, "os-profile");
    GtkLabel *label = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(button)));
    gtk_label_set_xalign(label, 0);
    gtk_label_set_wrap(label, TRUE);
    gtk_label_set_wrap_mode(label, PANGO_WRAP_WORD_CHAR);
    return button;
}

static void trigger_slide_in(GtkWidget *w) {
    if (!w)
        return;
    gtk_widget_remove_css_class(w, "anim-in");
    gtk_widget_add_css_class(w, "anim-in");
}

/* --- Toast notification (auto-hides after 2.5s) --- */

static gboolean toast_hide_cb(gpointer data) {
    App *a = data;
    a->toast_timer = 0;
    if (a->toast_box && GTK_IS_WIDGET(a->toast_box))
        gtk_widget_set_visible(a->toast_box, FALSE);
    return G_SOURCE_REMOVE;
}

static void show_toast(const char *text, gpointer data) {
    App *a = data;
    if (!a->toast_box || !a->toast_lbl || !text)
        return;
    if (a->toast_timer) {
        g_source_remove(a->toast_timer);
        a->toast_timer = 0;
    }
    gtk_label_set_text(GTK_LABEL(a->toast_lbl), text);
    gtk_widget_set_visible(a->toast_box, TRUE);
    trigger_slide_in(a->toast_box);
    a->toast_timer = g_timeout_add(2500, toast_hide_cb, a);
}

/* --- Monitoring chart rendering --- */

typedef struct {
    double left, right, top, bottom;
} PlotBounds;

static void draw_series(cairo_t *cr, const App *a, const int values[HISTORY],
                        const PlotBounds *plot, gboolean temperature) {
    const GdkRGBA color = temperature ? (GdkRGBA){OS_RGB(TEMPERATURE), 1}
                                     : (GdkRGBA){OS_RGB(AMBER), 1};
    double step = (plot->right - plot->left) / (HISTORY - 1);
    unsigned oldest = (a->head + HISTORY - a->count) % HISTORY;
    unsigned j = 0;

    while (j < a->count) {
        if (values[(oldest + j) % HISTORY] < 0) {
            j++;
            continue;
        }

        unsigned first = j;
        double start_x = plot->right - (a->count - 1 - j) * step;
        double x = start_x, y = 0;
        for (; j < a->count; j++) {
            int value = values[(oldest + j) % HISTORY];
            if (value < 0)
                break;
            x = plot->right - (a->count - 1 - j) * step;
            y = plot->bottom - CLAMP(value, 0, 100) * (plot->bottom - plot->top) / 100.0;
            if (j == first)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }

        if (temperature && j > first + 1) {
            cairo_path_t *trace = cairo_copy_path(cr);
            cairo_line_to(cr, x, plot->bottom);
            cairo_line_to(cr, start_x, plot->bottom);
            cairo_close_path(cr);
            cairo_pattern_t *fill = cairo_pattern_create_linear(0, plot->top, 0, plot->bottom);
            cairo_pattern_add_color_stop_rgba(fill, 0, color.red, color.green, color.blue, 0.27);
            cairo_pattern_add_color_stop_rgba(fill, 1, color.red, color.green, color.blue, 0.025);
            cairo_set_source(cr, fill);
            cairo_fill(cr);
            cairo_pattern_destroy(fill);
            cairo_append_path(cr, trace);
            cairo_path_destroy(trace);
        }

        cairo_set_source_rgba(cr, color.red, color.green, color.blue, 1);
        cairo_set_line_width(cr, temperature ? 1.75 : 1.5);
        cairo_stroke(cr);
        if (j == first + 1 || j == a->count) {
            cairo_arc(cr, x, y, 2.2, 0, 2.0 * G_PI);
            cairo_fill(cr);
        }
    }
}

static void chart_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data) {
    (void)area;
    ChartData *cd = data;
    App *a = cd->app;
    int i = cd->index;
    const PlotBounds plot = {29.5, width - 10.5, 12.5, height - 12.5};

    cairo_set_line_width(cr, 1);
    cairo_set_source_rgb(cr, OS_RGB(CONTROL));
    for (int column = 0; column <= 6; column++) {
        double x = floor(plot.left + column * (plot.right - plot.left) / 6) + 0.5;
        cairo_move_to(cr, x, plot.top);
        cairo_line_to(cr, x, plot.bottom);
    }
    cairo_stroke(cr);

    PangoLayout *labels = pango_cairo_create_layout(cr);
    PangoFontDescription *font = pango_font_description_from_string("monospace");
    pango_font_description_set_absolute_size(font, 10 * PANGO_SCALE);
    pango_layout_set_font_description(labels, font);
    pango_font_description_free(font);
    const char *levels[] = {"100", "50", "0"};
    for (int row = 0; row < 3; row++) {
        double y = floor(plot.top + row * (plot.bottom - plot.top) / 2) + 0.5;
        cairo_set_source_rgb(cr, OS_RGB(EDGE));
        cairo_move_to(cr, plot.left, y);
        cairo_line_to(cr, plot.right, y);
        cairo_stroke(cr);

        int label_width, label_height;
        pango_layout_set_text(labels, levels[row], -1);
        pango_layout_get_pixel_size(labels, &label_width, &label_height);
        cairo_set_source_rgb(cr, OS_RGB(MUTED));
        cairo_move_to(cr, 22 - label_width, y - label_height / 2.0);
        pango_cairo_show_layout(cr, labels);
    }
    g_object_unref(labels);

    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    draw_series(cr, a, a->temps[i], &plot, TRUE);
    draw_series(cr, a, a->loads[i], &plot, FALSE);
}

/* --- Profile label formatting (never hardcoding assumed choices) --- */

static void format_profile_label(const char *raw, gboolean sense_driver, char *out, size_t sz) {
    if (!raw || !*raw) {
        g_strlcpy(out, "Unknown", sz);
        return;
    }
    /* Mirror the Acer thermal modes only for Nitro/Predator. Keep the kernel
     * identifiers for saved plans, comparisons and hardware writes. */
    if (!strcmp(raw, "low-power")) g_strlcpy(out, sense_driver ? "Eco" : "Low power", sz);
    else if (!strcmp(raw, "quiet")) g_strlcpy(out, "Quiet", sz);
    else if (!strcmp(raw, "balanced")) g_strlcpy(out, "Balanced", sz);
    else if (!strcmp(raw, "balanced-performance"))
        g_strlcpy(out, sense_driver ? "Performance" : "Balanced performance", sz);
    else if (!strcmp(raw, "performance"))
        g_strlcpy(out, sense_driver ? "Turbo" : "Performance", sz);
    else {
        g_strlcpy(out, raw, sz);
        out[0] = (char)g_ascii_toupper(out[0]);
    }
}

/* --- Async hardware writes (fans & profiles) with rollback on error --- */

typedef enum {
    HW_OP_FANS = 0,
    HW_OP_PROFILE
} HwOpKind;

typedef struct {
    App *app;
    HwOpKind kind;
    int ac;
    gboolean background;
    GError *plan_error;
    int cpu;
    int gpu;
    char profile[64];
} HwOpJob;

static void hw_op_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    HwOpJob *job = task_data;
    GError *err = NULL;
    gboolean ok = FALSE;
    if (job->kind == HW_OP_FANS) {
        ok = sense_set_fans(job->cpu, job->gpu, &err);
        if (ok)
            sense_save_fan_plan(job->ac, job->profile, job->cpu, job->gpu, &job->plan_error);
    } else if (job->kind == HW_OP_PROFILE) {
        ok = sense_set_profile(job->profile, &err);
        if (ok)
            sense_apply_fan_plan(job->ac, job->profile, job->background, &job->plan_error);
    }

    if (ok)
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, err);
}

static void set_controls_busy(App *a, gboolean busy) {
    a->op_in_flight = busy;
    gboolean can_fan = !busy && (a->sample.fan_writable || (a->sample.fan_available && sense_polkit_available()));
    for (int i = 0; i < 3; i++)
        gtk_widget_set_sensitive(a->mode[i], can_fan);
    for (int i = 0; i < 2; i++) {
        gtk_widget_set_sensitive(a->auto_chk[i], can_fan);
        gtk_widget_set_sensitive(a->sliders[i], can_fan && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->auto_chk[i])));
    }
    sync_profile_buttons(a);
}

static void hw_op_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    HwOpJob *job = data;
    App *a = job->app;
    GError *err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);
    a->op_in_flight = FALSE;

    if (a->window && GTK_IS_WIDGET(a->window)) {
        if (ok) {
            if (job->kind == HW_OP_FANS) {
                a->custom_editing = (sense_classify_fan_mode(job->cpu, job->gpu) == SENSE_FAN_MODE_CUSTOM);
                if (job->cpu == 0 && job->gpu == 0)
                    show_toast("Fans: Auto", a);
                else if (job->cpu == 100 && job->gpu == 100)
                    show_toast("Fans: Max", a);
                else {
                    char c0[16], c1[16];
                    if (job->cpu == 0) g_strlcpy(c0, "Auto", sizeof(c0)); else g_snprintf(c0, sizeof(c0), "%d%%", job->cpu);
                    if (job->gpu == 0) g_strlcpy(c1, "Auto", sizeof(c1)); else g_snprintf(c1, sizeof(c1), "%d%%", job->gpu);
                    g_autofree char *t = g_strdup_printf("Fans: CPU %s, GPU %s", c0, c1);
                    show_toast(t, a);
                }
            } else {
                a->custom_editing = FALSE;
                gboolean is_ac = job->ac == 1;
                gboolean saved = !job->background && job->ac >= 0 &&
                                 sense_save_power_plan(is_ac, job->profile, NULL);
                if (saved) {
                    g_strlcpy(is_ac ? a->saved_plan_ac : a->saved_plan_bat,
                              job->profile, sizeof(a->saved_plan_ac));
                    driver_ensure_user_power_daemon_async();
                }
                char nice[64];
                format_profile_label(job->profile, a->sample.driver, nice, sizeof(nice));
                g_autofree char *t = g_strdup_printf("Profile: %s", nice);
                show_toast(!saved && !job->background ? "Profile applied, power plan not saved." : t, a);
            }
            if (job->plan_error) {
                g_message("Fan plan: %s", job->plan_error->message);
                show_toast(job->kind == HW_OP_FANS ? "Fans applied, preset not saved." :
                           "Profile applied, fan settings not confirmed.", a);
            }
        } else {
            /* Roll back any optimistic Custom mode toggle on error and show real reason */
            a->custom_editing = FALSE;
            show_toast(err ? err->message : "Operation failed.", a);
        }
        trigger_poll_async(a);
    }
    g_clear_error(&err);
    g_clear_error(&job->plan_error);
    g_free(job);
}

static void run_hw_op(App *a, HwOpJob *job) {
    if (a->op_in_flight) {
        g_free(job);
        return;
    }
    job->ac = a->sample.ac;
    if (job->kind == HW_OP_FANS)
        g_strlcpy(job->profile, a->sample.profile, sizeof(job->profile));
    set_controls_busy(a, TRUE);
    GTask *task = g_task_new(NULL, NULL, hw_op_done, job);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, hw_op_thread);
    g_object_unref(task);
}

static void set_fans_async(App *a, int cpu, int gpu) {
    HwOpJob *job = g_new0(HwOpJob, 1);
    job->app = a;
    job->kind = HW_OP_FANS;
    job->cpu = cpu;
    job->gpu = gpu;
    run_hw_op(a, job);
}

/* --- Fan UI callbacks --- */

static void auto_clicked(GtkButton *w, gpointer data) {
    (void)w;
    App *a = data;
    a->custom_editing = FALSE;
    set_fans_async(a, 0, 0);
}

static void max_clicked(GtkButton *w, gpointer data) {
    (void)w;
    App *a = data;
    a->custom_editing = FALSE;
    set_fans_async(a, 100, 100);
}

static void custom_clicked(GtkButton *w, gpointer data) {
    (void)w;
    App *a = data;
    a->custom_editing = TRUE;
    for (int i = 0; i < 3; i++) {
        gboolean active = (i == 2);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mode[i]), active);
        if (active) gtk_widget_add_css_class(a->mode[i], "on");
        else gtk_widget_remove_css_class(a->mode[i], "on");
    }
    for (int i = 0; i < 2; i++) {
        if (!gtk_widget_get_visible(a->custom_box[i])) {
            gtk_widget_set_visible(a->custom_box[i], TRUE);
            trigger_slide_in(a->custom_box[i]);
        }
    }
    gtk_label_set_text(GTK_LABEL(a->fan_hint),
                       "Set each fan to Auto or 50–100%. Changes apply on release.");
}

static void apply_current_custom_fans(App *a) {
    if (a->op_in_flight)
        return;
    int vals[2];
    for (int i = 0; i < 2; i++) {
        vals[i] = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->auto_chk[i]))
                      ? 0
                      : (int)gtk_range_get_value(GTK_RANGE(a->sliders[i]));
    }
    /* Ensure at least one fan is custom when user acts inside Custom panel */
    if (vals[0] == 0 && vals[1] == 0) {
        a->custom_editing = FALSE;
    }
    set_fans_async(a, vals[0], vals[1]);
}

static void on_fan_auto_toggled(GtkToggleButton *btn, gpointer data) {
    App *a = data;
    if (a->updating_sliders)
        return;
    for (int i = 0; i < 2; i++) {
        if (GTK_WIDGET(btn) == a->auto_chk[i]) {
            gboolean is_auto = gtk_toggle_button_get_active(btn);
            if (is_auto) gtk_widget_add_css_class(a->auto_chk[i], "on");
            else gtk_widget_remove_css_class(a->auto_chk[i], "on");
            gtk_widget_set_sensitive(a->sliders[i], !is_auto && !a->op_in_flight);
            if (is_auto) {
                gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), "Auto");
            } else {
                char buf[16];
                g_snprintf(buf, sizeof(buf), "%d%%", (int)gtk_range_get_value(GTK_RANGE(a->sliders[i])));
                gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), buf);
            }
            break;
        }
    }
    apply_current_custom_fans(a);
}

static gboolean slider_debounce_cb(gpointer data) {
    FanSlot *fg = data;
    App *a = fg->app;
    a->slider_debounce[fg->index] = 0;
    if (!a->pointer_dragging[fg->index])
        apply_current_custom_fans(a);
    return G_SOURCE_REMOVE;
}

static void on_slider_value_changed(GtkRange *range, gpointer data) {
    FanSlot *fg = data;
    App *a = fg->app;
    int i = fg->index;
    int v = (int)gtk_range_get_value(range);
    char buf[16];
    g_snprintf(buf, sizeof(buf), "%d%%", v);
    gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), buf);

    if (a->updating_sliders || !a->sliders_initialized)
        return;

    /* Keyboard changes commit after brief pause when not dragging with pointer */
    if (!a->pointer_dragging[i]) {
        if (a->slider_debounce[i])
            g_source_remove(a->slider_debounce[i]);
        a->slider_debounce[i] = g_timeout_add(250, slider_debounce_cb, fg);
    }
}

static void on_slider_pressed(GtkGestureClick *g, int n_press, double x, double y, gpointer data) {
    (void)g; (void)n_press; (void)x; (void)y;
    FanSlot *fg = data;
    fg->app->pointer_dragging[fg->index] = TRUE;
    if (fg->app->slider_debounce[fg->index]) {
        g_source_remove(fg->app->slider_debounce[fg->index]);
        fg->app->slider_debounce[fg->index] = 0;
    }
}

static void on_slider_released(GtkGestureClick *g, int n_press, double x, double y, gpointer data) {
    (void)g; (void)n_press; (void)x; (void)y;
    FanSlot *fg = data;
    App *a = fg->app;
    a->pointer_dragging[fg->index] = FALSE;
    if (!a->updating_sliders && a->sliders_initialized)
        apply_current_custom_fans(a);
}

/* --- Power profile 1-click + AC/Battery tabs --- */

static gboolean tab_matches_current_power(const App *a, int tab) {
    if (a->sample.ac == 0)
        return tab == 1;
    if (a->sample.ac == 1)
        return tab == 0;
    return tab == 0;
}

static void on_power_tab_clicked(GtkButton *btn, gpointer data) {
    App *a = data;
    int clicked = (GTK_WIDGET(btn) == a->power_tab[1]) ? 1 : 0;
    a->power_tab_selected = clicked;
    sync_profile_buttons(a);
}

static void on_profile_btn_clicked(GtkButton *btn, gpointer data) {
    App *a = data;
    if (a->op_in_flight)
        return;
    for (int i = 0; i < a->profile_count; i++) {
        if (GTK_WIDGET(btn) == a->profile_btns[i]) {
            const char *chosen = a->profile_names[i];
            gboolean is_ac_tab = (a->power_tab_selected == 0);
            if (tab_matches_current_power(a, a->power_tab_selected)) {
                HwOpJob *job = g_new0(HwOpJob, 1);
                job->app = a;
                job->kind = HW_OP_PROFILE;
                g_strlcpy(job->profile, chosen, sizeof(job->profile));
                run_hw_op(a, job);
            } else {
                /* Inactive power source tab: save preference without applying now */
                GError *err = NULL;
                if (sense_save_power_plan(is_ac_tab, chosen, &err)) {
                    g_strlcpy(is_ac_tab ? a->saved_plan_ac : a->saved_plan_bat,
                              chosen, sizeof(a->saved_plan_ac));
                    driver_ensure_user_power_daemon_async();
                    sync_profile_buttons(a);
                    char nice[64];
                    format_profile_label(chosen, a->sample.driver, nice, sizeof(nice));
                    g_autofree char *t = g_strdup_printf("%s plan saved: %s",
                                                         is_ac_tab ? "AC" : "Battery", nice);
                    show_toast(t, a);
                } else {
                    show_toast(err ? err->message : "Failed to save power plan.", a);
                }
                g_clear_error(&err);
            }
            break;
        }
    }
}

static void sync_profile_buttons(App *a) {
    const SenseSample *s = &a->sample;

    for (int t = 0; t < 2; t++) {
        gboolean active = (a->power_tab_selected == t);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->power_tab[t]), active);
        if (active) gtk_widget_add_css_class(a->power_tab[t], "on");
        else gtk_widget_remove_css_class(a->power_tab[t], "on");
    }

    int tab_ac_flag = (a->power_tab_selected == 0) ? 1 : 0;
    if (strcmp(a->last_choices_for_tab, s->choices) != 0 ||
        a->last_built_tab != a->power_tab_selected || a->last_sense_labels != s->driver) {
        g_strlcpy(a->last_choices_for_tab, s->choices, sizeof(a->last_choices_for_tab));
        a->last_built_tab = a->power_tab_selected;
        a->last_sense_labels = s->driver;

        GtkWidget *child;
        while ((child = gtk_widget_get_first_child(a->profile_box)) != NULL)
            gtk_grid_remove(GTK_GRID(a->profile_box), child);
        a->profile_count = 0;

        g_auto(GStrv) tokens = g_strsplit_set(s->choices, " \t\n", -1);
        for (int i = 0; tokens[i] && a->profile_count < MAX_PROFILE_BTNS; i++) {
            if (!*tokens[i])
                continue;
            /* List ONLY profiles the driver accepts on this tab's power source */
            if (!sense_profile_allowed_on_power(tokens[i], tab_ac_flag))
                continue;
            int idx = a->profile_count++;
            g_strlcpy(a->profile_names[idx], tokens[i], sizeof(a->profile_names[idx]));
            char nice[64];
            format_profile_label(tokens[i], s->driver, nice, sizeof(nice));
            GtkWidget *btn = profile_button(nice);
            g_signal_connect(btn, "clicked", G_CALLBACK(on_profile_btn_clicked), a);
            a->profile_btns[idx] = btn;
            gtk_grid_attach(GTK_GRID(a->profile_box), btn, idx % 2, idx / 2, 1, 1);
        }

        if (a->profile_count == 0) {
            GtkWidget *empty = os_label("Unavailable until PNSense Driver is loaded.", "subtle");
            gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
            gtk_grid_attach(GTK_GRID(a->profile_box), empty, 0, 0, 2, 1);
        }
    }

    gboolean is_live_tab = tab_matches_current_power(a, a->power_tab_selected);
    const char *saved_for_tab = (a->power_tab_selected == 0) ? a->saved_plan_ac : a->saved_plan_bat;
    const char *highlight = is_live_tab ? s->profile : saved_for_tab;
    gboolean polkit = sense_polkit_available();
    gboolean writable = s->profile_writable || (s->profile_available && polkit);

    for (int i = 0; i < a->profile_count; i++) {
        gboolean active = (*highlight != '\0' && !g_strcmp0(a->profile_names[i], highlight));
        if (active) gtk_widget_add_css_class(a->profile_btns[i], "on");
        else gtk_widget_remove_css_class(a->profile_btns[i], "on");

        if (is_live_tab) {
            gboolean allowed = sense_profile_allowed_on_power(a->profile_names[i], s->ac);
            gtk_widget_set_sensitive(a->profile_btns[i], !a->op_in_flight && writable && allowed);
            const char *hint = (!allowed && s->ac == 0) ? "Requires AC power" : NULL;
            if (s->driver && s->ac == 1 && g_str_equal(a->profile_names[i], "balanced-performance"))
                hint = "Also requests Linux Performance. CPU temperature and fan speed may increase.";
            gtk_widget_set_tooltip_text(a->profile_btns[i], hint);
        } else {
            /* Inactive source tab: always allow picking/saving preference when profile feature exists */
            gtk_widget_set_sensitive(a->profile_btns[i], !a->op_in_flight && s->profile_available);
            gtk_widget_set_tooltip_text(a->profile_btns[i],
                                        a->power_tab_selected == 0
                                            ? "Save preference for AC (applied when plugged in)"
                                            : "Save preference for Battery (applied when unplugged)");
        }
    }
}

/* --- Apply live sample to UI --- */

static void update_header_and_banner(App *a) {
    const SenseSample *s = &a->sample;
    const char *drv_str = "checking driver";

    if (s->driver) {
        if (s->fan_writable)
            drv_str = "driver connected";
        else if (sense_polkit_available())
            drv_str = "driver connected (Polkit auth)";
        else
            drv_str = "driver read-only";
    } else if (a->diag_ready) {
        switch (a->diag.state) {
        case DRIVER_STATE_INSTALLED_NOT_LOADED: drv_str = "driver not loaded"; break;
        case DRIVER_STATE_KERNEL_MISMATCH:      drv_str = "kernel update rebuild needed"; break;
        case DRIVER_STATE_SECURE_BOOT_BLOCKED:  drv_str = "Secure Boot signing required"; break;
        case DRIVER_STATE_UNSUPPORTED_HARDWARE: drv_str = "non-Acer hardware"; break;
        default:                                drv_str = "driver not installed"; break;
        }
    } else {
        drv_str = "driver not detected";
    }

    g_autofree char *sub = g_strdup_printf("%s  ·  %s", s->model[0] ? s->model : "Unknown model", drv_str);
    gtk_label_set_text(GTK_LABEL(a->header_subtitle), sub);
    gtk_widget_set_tooltip_text(a->header_subtitle, sub);

    /* Keep driver setup discoverable when the module is missing. */
    gboolean show_driver_setup = !a->banner_dismissed && a->diag_ready &&
                                 !s->driver && a->diag.is_acer_hardware &&
                                 a->diag.state != DRIVER_STATE_NEEDS_RELOGIN;
    if (show_driver_setup)
        gtk_label_set_text(GTK_LABEL(a->relog_label), a->diag.summary);
    gtk_widget_set_visible(a->relog_action_btn, show_driver_setup);
    gtk_widget_set_visible(a->relog_banner, show_driver_setup);
}

static void apply_sample_to_ui(App *a, const SenseSample *new_sample) {
    if (a->sample.ac != new_sample->ac || strcmp(a->sample.profile, new_sample->profile)) {
        a->custom_editing = FALSE;
        for (int i = 0; i < 2; i++)
            g_clear_handle_id(&a->slider_debounce[i], g_source_remove);
    }
    a->sample = *new_sample;
    SenseSample *s = &a->sample;

    update_header_and_banner(a);

    /* Power summary: "On AC, battery 100%, health 78%" */
    char bat_buf[32], health_buf[32], pwr_buf[192];
    if (s->battery >= 0) g_snprintf(bat_buf, sizeof(bat_buf), "battery %d%%", s->battery);
    else g_strlcpy(bat_buf, "battery --", sizeof(bat_buf));
    if (s->battery_health >= 0) g_snprintf(health_buf, sizeof(health_buf), "health %d%%", s->battery_health);
    else g_strlcpy(health_buf, "health --", sizeof(health_buf));

    const char *ac_str = s->ac == 1 ? "On AC" : (s->ac == 0 ? "On battery" : "Power unknown");
    g_snprintf(pwr_buf, sizeof(pwr_buf), "%s  ·  %s  ·  %s", ac_str, bat_buf, health_buf);
    gtk_label_set_text(GTK_LABEL(a->power_summary), pwr_buf);

    /* Monitoring rows + Fan gauges */
    a->updating_sliders = TRUE;
    for (int i = 0; i < 2; i++) {
        a->temps[i][a->head] = s->temp[i];
        a->loads[i][a->head] = s->load[i];
        gtk_widget_queue_draw(a->chart[i]);

        /* Accessible names for charts and fan gauges */
        char alt[96];
        if (s->rpm[i] >= 0)
            g_snprintf(alt, sizeof(alt), "%s at %d RPM", i ? "GPU fan" : "CPU fan", s->rpm[i]);
        else
            g_snprintf(alt, sizeof(alt), "%s speed unavailable", i ? "GPU fan" : "CPU fan");
        gtk_accessible_update_property(GTK_ACCESSIBLE(a->gauge[i]),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL, alt, -1);

        char tbuf[24], lbuf[24], sbuf[64];
        if (s->temp[i] >= 0) g_snprintf(tbuf, sizeof(tbuf), "%d°C", s->temp[i]);
        else g_strlcpy(tbuf, "— °C", sizeof(tbuf));

        if (s->load[i] >= 0) g_snprintf(lbuf, sizeof(lbuf), "%d%% load", s->load[i]);
        else g_strlcpy(lbuf, "— %", sizeof(lbuf));

        gtk_label_set_text(GTK_LABEL(a->temp_lbl[i]), tbuf);
        gtk_label_set_text(GTK_LABEL(a->load_lbl[i]), lbuf);

        if (i == 0 && s->freq_mhz[0] > 0)
            g_snprintf(sbuf, sizeof(sbuf), "%.2f GHz", s->freq_mhz[0] / 1000.0);
        else if (i == 1 && s->dgpu_power_state == SENSE_GPU_POWER_SUSPENDED)
            g_strlcpy(sbuf, "dGPU suspended", sizeof(sbuf));
        else if (i == 1 && s->freq_mhz[1] > 0)
            g_snprintf(sbuf, sizeof(sbuf), "%d MHz", s->freq_mhz[1]);
        else
            g_strlcpy(sbuf, "", sizeof(sbuf));
        gtk_label_set_text(GTK_LABEL(a->sub_lbl[i]), sbuf);
        gtk_widget_set_visible(a->sub_lbl[i], sbuf[0] != '\0');

        /* Fan power ring target % & GPU-accelerated gauge update */
        double ring_pct = 0.0;
        if (s->fan_mode == SENSE_FAN_MODE_MAX) ring_pct = 100.0;
        else if (s->fan[i] > 0) ring_pct = (double)s->fan[i];
        else if (s->rpm[i] > 0) ring_pct = CLAMP(((double)s->rpm[i] / 7200.0) * 100.0, 12.0, 95.0);
        os_fan_gauge_set_values(OS_FAN_GAUGE(a->gauge[i]), s->rpm[i], ring_pct, a->reduce_motion);

        /* Sync Custom controls when user isn't actively dragging */
        if (!a->pointer_dragging[i]) {
            gboolean is_auto = (s->fan[i] == 0);
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->auto_chk[i]), is_auto);
            if (is_auto) gtk_widget_add_css_class(a->auto_chk[i], "on");
            else gtk_widget_remove_css_class(a->auto_chk[i], "on");

            if (s->fan[i] >= 50 && s->fan[i] <= 100) {
                gtk_range_set_value(GTK_RANGE(a->sliders[i]), s->fan[i]);
                g_snprintf(sbuf, sizeof(sbuf), "%d%%", s->fan[i]);
                gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), sbuf);
            } else if (is_auto) {
                gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), "Auto");
            } else {
                gtk_label_set_text(GTK_LABEL(a->pct_lbl[i]), "--");
            }
        }
    }
    a->updating_sliders = FALSE;
    a->sliders_initialized = TRUE;
    a->head = (a->head + 1) % HISTORY;
    a->count = MIN(a->count + 1, HISTORY);

    int active_mode = a->custom_editing ? 2 : (int)s->fan_mode;
    gboolean show_custom = (active_mode == 2) && s->fan_available;
    gboolean can_fan = !a->op_in_flight &&
                       (s->fan_writable || (s->fan_available && sense_polkit_available()));

    for (int i = 0; i < 3; i++) {
        gboolean active = (active_mode == i);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->mode[i]), active);
        if (active) gtk_widget_add_css_class(a->mode[i], "on");
        else gtk_widget_remove_css_class(a->mode[i], "on");
        gtk_widget_set_sensitive(a->mode[i], can_fan);
    }

    for (int i = 0; i < 2; i++) {
        gboolean was_vis = gtk_widget_get_visible(a->custom_box[i]);
        gtk_widget_set_visible(a->custom_box[i], show_custom);
        if (show_custom && !was_vis)
            trigger_slide_in(a->custom_box[i]);
        gtk_widget_set_sensitive(a->auto_chk[i], can_fan);
        gtk_widget_set_sensitive(a->sliders[i], can_fan && !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->auto_chk[i])));
    }

    if (!s->driver) {
        gtk_label_set_text(GTK_LABEL(a->fan_hint), "Load PNSense Driver in Settings to enable fan control.");
    } else if (active_mode == SENSE_FAN_MODE_UNKNOWN && s->fan_available) {
        gtk_label_set_text(GTK_LABEL(a->fan_hint), "Fan settings unconfirmed. Select a mode to apply it.");
    } else if (active_mode == 0) {
        gtk_label_set_text(GTK_LABEL(a->fan_hint), "The firmware is controlling the CPU and GPU fans.");
    } else if (active_mode == 1) {
        gtk_label_set_text(GTK_LABEL(a->fan_hint), "CPU and GPU fans set to Max.");
    } else {
        gtk_label_set_text(GTK_LABEL(a->fan_hint),
                           "Set each fan to Auto or 50–100%. Changes apply on release.");
    }

    sync_profile_buttons(a);
    settings_drawer_update_sample(a->drawer, s);

    /* Open on the current power source's tab; auto-apply saved profile when AC/Battery changes */
    if (s->ac == 0 || s->ac == 1) {
        if (!a->power_tab_initialized) {
            a->power_tab_initialized = TRUE;
            a->last_ac = s->ac;
            a->power_tab_selected = (s->ac == 0) ? 1 : 0;
            sync_profile_buttons(a);
        } else if (a->last_ac != -1 && s->ac != a->last_ac) {
            a->last_ac = s->ac;
            a->power_tab_selected = (s->ac == 0) ? 1 : 0;
            sync_profile_buttons(a);
            const char *target = (s->ac == 1) ? a->saved_plan_ac : a->saved_plan_bat;
            if (*target && s->profile_available &&
                sense_profile_allowed_on_power(target, s->ac) &&
                g_strcmp0(s->profile, target) != 0 && !a->op_in_flight) {
                HwOpJob *job = g_new0(HwOpJob, 1);
                job->app = a;
                job->kind = HW_OP_PROFILE;
                job->background = TRUE;
                g_strlcpy(job->profile, target, sizeof(job->profile));
                run_hw_op(a, job);
            }
        }
    }

    /* Optional automated screenshot hook */
    const char *cap_main = g_getenv("PNSENSE_CAPTURE_MAIN");
    const char *cap_set = g_getenv("PNSENSE_CAPTURE_SETTINGS");
    if ((cap_main || cap_set) && !a->captured && a->count >= 4 && a->diag_ready) {
        a->captured = TRUE;
        if (cap_set && *cap_set) {
            const char *tab = g_getenv("PNSENSE_CAPTURE_TAB");
            settings_drawer_open_tab(a->drawer, &a->sample, tab);
            gtk_widget_set_visible(a->scrim, TRUE);
            g_timeout_add(450, capture_drawer_delayed_cb, a);
        } else if (cap_main && *cap_main) {
            const char *ptab = g_getenv("PNSENSE_CAPTURE_POWER_TAB");
            if (ptab && !strcmp(ptab, "battery")) {
                a->power_tab_selected = 1;
                sync_profile_buttons(a);
                g_timeout_add(150, capture_drawer_delayed_cb, a);
            } else if (g_getenv("PNSENSE_CAPTURE_CUSTOM")) {
                custom_clicked(NULL, a);
                g_timeout_add(400, capture_drawer_delayed_cb, a);
            } else {
                capture_paintable_to_png(a->window, a->capture_paintable, cap_main);
                if (g_getenv("PNSENSE_CAPTURE_QUIT"))
                    gtk_window_close(GTK_WINDOW(a->window));
            }
        }
    }
}

static gboolean capture_drawer_delayed_cb(gpointer data) {
    App *a = data;
    const char *cap = g_getenv("PNSENSE_CAPTURE_SETTINGS");
    if (!cap || !*cap)
        cap = g_getenv("PNSENSE_CAPTURE_MAIN");
    if (cap && *cap && a->window && GTK_IS_WIDGET(a->window)) {
        capture_paintable_to_png(a->window, a->capture_paintable, cap);
        if (g_getenv("PNSENSE_CAPTURE_QUIT"))
            gtk_window_close(GTK_WINDOW(a->window));
    }
    return G_SOURCE_REMOVE;
}

/* --- Non-blocking worker thread polling & diagnostics --- */

static void poll_thread_func(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    App *a = task_data;
    SenseSample *out = g_new0(SenseSample, 1);
    g_mutex_lock(&a->backend_lock);
    sense_read(&a->backend, out);
    g_mutex_unlock(&a->backend_lock);
    g_task_return_pointer(task, out, g_free);
}

static void poll_done_cb(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    App *a = data;
    a->poll_in_flight = FALSE;
    SenseSample *out = g_task_propagate_pointer(G_TASK(res), NULL);
    if (!out)
        return;
    if (a->window && GTK_IS_WIDGET(a->window))
        apply_sample_to_ui(a, out);
    g_free(out);
}

static void trigger_poll_async(App *a) {
    if (!a->window || a->poll_in_flight || a->suspended)
        return;
    a->poll_in_flight = TRUE;
    GTask *task = g_task_new(NULL, NULL, poll_done_cb, a);
    g_task_set_task_data(task, a, NULL);
    g_task_run_in_thread(task, poll_thread_func);
    g_object_unref(task);
}

static gboolean poll_timer_cb(gpointer data) {
    App *a = data;
    if (!a->window || !gtk_widget_get_mapped(a->window) || a->window_inactive || a->suspended)
        return G_SOURCE_CONTINUE;
    trigger_poll_async(a);
    return G_SOURCE_CONTINUE;
}

static void diag_thread_func(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)task_data;
    (void)cancellable;
    DriverDiagnostics *d = g_new0(DriverDiagnostics, 1);
    driver_diagnose(d);
    g_task_return_pointer(task, d, g_free);
}

static void diag_done_cb(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    App *a = data;
    DriverDiagnostics *d = g_task_propagate_pointer(G_TASK(res), NULL);
    if (!d)
        return;
    a->diag = *d;
    a->diag_ready = TRUE;
    g_free(d);
    if (a->window && GTK_IS_WIDGET(a->window))
        update_header_and_banner(a);
}

static void trigger_diag_async(App *a) {
    GTask *task = g_task_new(NULL, NULL, diag_done_cb, a);
    g_task_run_in_thread(task, diag_thread_func);
    g_object_unref(task);
}

/* --- Drawer, Banner, Responsive Layout, Accessibility & Reduced Motion --- */

static void on_settings_hardware_changed(gpointer data) {
    App *a = data;
    trigger_diag_async(a);
    trigger_poll_async(a);
}

static void on_drawer_closed(gpointer data) {
    App *a = data;
    if (a->scrim)
        gtk_widget_set_visible(a->scrim, FALSE);
    if (a->settings_btn) {
        gtk_widget_remove_css_class(a->settings_btn, "on");
        gtk_accessible_update_state(GTK_ACCESSIBLE(a->settings_btn),
                                    GTK_ACCESSIBLE_STATE_EXPANDED, FALSE, -1);
    }
}

static void open_drawer_tab(App *a, const char *tab_name) {
    if (settings_drawer_is_open(a->drawer)) {
        settings_drawer_close(a->drawer);
        return;
    }
    if (a->last_win_width > 0)
        settings_drawer_set_width(a->drawer, a->last_win_width);
    gtk_widget_set_visible(a->scrim, TRUE);
    settings_drawer_open_tab(a->drawer, &a->sample, tab_name);
    gtk_widget_add_css_class(a->settings_btn, "on");
    gtk_accessible_update_state(GTK_ACCESSIBLE(a->settings_btn),
                                GTK_ACCESSIBLE_STATE_EXPANDED, TRUE, -1);
}

static void settings_clicked(GtkButton *w, gpointer data) {
    (void)w;
    open_drawer_tab(data, NULL);
}

static void open_driver_tab_clicked(GtkButton *w, gpointer data) {
    (void)w;
    App *a = data;
    if (!settings_drawer_is_open(a->drawer))
        open_drawer_tab(a, "driver");
}

static void dismiss_banner_clicked(GtkButton *w, gpointer data) {
    (void)w;
    App *a = data;
    a->banner_dismissed = TRUE;
    gtk_widget_set_visible(a->relog_banner, FALSE);
}

static void on_scrim_pressed(GtkGestureClick *g, int n_press, double x, double y, gpointer data) {
    (void)g; (void)n_press; (void)x; (void)y;
    settings_drawer_close(((App *)data)->drawer);
}

static gboolean on_window_key_pressed(GtkEventControllerKey *ctrl, guint keyval,
                                      guint keycode, GdkModifierType state, gpointer data) {
    (void)ctrl; (void)keycode; (void)state;
    App *a = data;
    if (keyval == GDK_KEY_Escape && settings_drawer_is_open(a->drawer)) {
        settings_drawer_close(a->drawer);
        return TRUE;
    }
    return FALSE;
}

static void fit_window_layout(App *a, int width) {
    if (width <= 0 || width == a->last_win_width)
        return;
    a->last_win_width = width;
    settings_drawer_set_width(a->drawer, width);

    /* GTK can fit the fixed window to a smaller monitor's work area. */
    gboolean compact = width < COMPACT_BREAKPOINT;
    int margin = compact ? 12 : DASHBOARD_MARGIN;
    gtk_widget_set_margin_start(a->main_box, margin);
    gtk_widget_set_margin_end(a->main_box, margin);
    gtk_orientable_set_orientation(GTK_ORIENTABLE(a->relog_banner),
                                   compact ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);

    gboolean narrow = width < NARROW_BREAKPOINT;
    if (narrow != a->is_narrow) {
        a->is_narrow = narrow;
        GtkLayoutManager *layout = gtk_widget_get_layout_manager(a->dashboard);
        GtkGridLayoutChild *monitor = GTK_GRID_LAYOUT_CHILD(
            gtk_layout_manager_get_layout_child(layout, a->monitor_panel_w));
        gtk_grid_layout_child_set_column(monitor, narrow ? 0 : CONTROL_TRACKS);
        gtk_grid_layout_child_set_row(monitor, narrow ? 1 : 0);
        gtk_grid_layout_child_set_column_span(monitor, narrow ? CONTROL_TRACKS : MONITOR_TRACKS);
    }
}

static gboolean update_layout_from_allocation(gpointer data) {
    App *a = data;
    a->layout_idle = 0;
    fit_window_layout(a, gtk_widget_get_width(a->overlay));
    return G_SOURCE_REMOVE;
}

static void on_overlay_resize(GtkDrawingArea *area, int width, int height, gpointer data) {
    (void)area;
    (void)width;
    (void)height;
    App *a = data;
    /* Apply layout changes outside the allocation pass. */
    if (!a->layout_idle)
        a->layout_idle = g_idle_add(update_layout_from_allocation, a);
}

static void sync_reduce_motion(App *a) {
    GtkSettings *st = gtk_settings_get_default();
    gboolean enable_anim = TRUE;
    if (st)
        g_object_get(st, "gtk-enable-animations", &enable_anim, NULL);
    a->reduce_motion = !enable_anim;
    if (a->window && GTK_IS_WIDGET(a->window)) {
        if (a->reduce_motion)
            gtk_widget_add_css_class(a->window, "reduce-motion");
        else
            gtk_widget_remove_css_class(a->window, "reduce-motion");
    }
}

static void on_animations_setting_changed(GObject *obj, GParamSpec *pspec, gpointer data) {
    (void)obj;
    (void)pspec;
    sync_reduce_motion(data);
}

static void on_toplevel_state_notify(GObject *obj, GParamSpec *pspec, gpointer data) {
    (void)pspec;
    App *a = data;
    GdkToplevelState st = gdk_toplevel_get_state(GDK_TOPLEVEL(obj));
    if ((st & GDK_TOPLEVEL_STATE_MAXIMIZED) && a->window)
        gtk_window_unmaximize(GTK_WINDOW(a->window));
    gboolean inactive = (st & (GDK_TOPLEVEL_STATE_MINIMIZED | GDK_TOPLEVEL_STATE_SUSPENDED)) != 0;
    gboolean was_inactive = a->window_inactive;
    a->window_inactive = inactive;
    for (int i = 0; i < 2; i++) {
        if (a->gauge[i])
            os_fan_gauge_set_paused(OS_FAN_GAUGE(a->gauge[i]), inactive || a->suspended);
    }
    if (was_inactive && !inactive && !a->suspended)
        trigger_poll_async(a);
}

static void on_window_realize(GtkWidget *w, gpointer data) {
    App *a = data;
    GtkNative *native = gtk_widget_get_native(w);
    if (!native)
        return;
    GdkSurface *surface = gtk_native_get_surface(native);
    if (surface) {
        if (GDK_IS_TOPLEVEL(surface))
            g_signal_connect(surface, "notify::state", G_CALLBACK(on_toplevel_state_notify), a);
    }
}

/* --- systemd-logind PrepareForSleep --- */

static void on_prepare_for_sleep(GDBusConnection *conn, const gchar *sender,
                                 const gchar *path, const gchar *iface,
                                 const gchar *signal_name, GVariant *params,
                                 gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal_name;
    App *a = data;
    gboolean going_to_sleep = FALSE;
    g_variant_get(params, "(b)", &going_to_sleep);
    if (going_to_sleep) {
        a->suspended = TRUE;
        for (int i = 0; i < 2; i++) {
            if (a->gauge[i])
                os_fan_gauge_set_paused(OS_FAN_GAUGE(a->gauge[i]), TRUE);
        }
    } else {
        a->suspended = FALSE;
        for (int i = 0; i < 2; i++) {
            if (a->gauge[i])
                os_fan_gauge_set_paused(OS_FAN_GAUGE(a->gauge[i]), a->window_inactive);
        }
        g_mutex_lock(&a->backend_lock);
        sense_on_resume(&a->backend);
        g_mutex_unlock(&a->backend_lock);
        if (a->window && GTK_IS_WIDGET(a->window)) {
            show_toast("System resumed, refreshing hardware", a);
            trigger_diag_async(a);
            trigger_poll_async(a);
        }
    }
}

static void setup_sleep_monitor(App *a) {
    if (a->sys_bus)
        return;
    a->sys_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    if (!a->sys_bus)
        return;
    a->sleep_sub_id = g_dbus_connection_signal_subscribe(
        a->sys_bus,
        "org.freedesktop.login1",
        "org.freedesktop.login1.Manager",
        "PrepareForSleep",
        "/org/freedesktop/login1",
        NULL,
        G_DBUS_SIGNAL_FLAGS_NONE,
        on_prepare_for_sleep,
        a,
        NULL);
}

/* --- Main UI construction --- */

static GtkWidget *build_fan_panel(App *a) {
    GtkWidget *p = os_chamfer_panel_new("Fan control");
    GtkWidget *content = os_chamfer_panel_get_content(OS_CHAMFER_PANEL(p));
    GtkWidget *modes = os_box(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_set_homogeneous(GTK_BOX(modes), TRUE);
    gtk_widget_add_css_class(modes, "segments");
    gtk_accessible_update_property(GTK_ACCESSIBLE(modes), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Fan mode", -1);
    const char *names[] = {"Auto", "Max", "Custom"};
    GCallback callbacks[] = {G_CALLBACK(auto_clicked), G_CALLBACK(max_clicked), G_CALLBACK(custom_clicked)};
    for (int i = 0; i < 3; i++) {
        a->mode[i] = gtk_toggle_button_new_with_label(names[i]);
        gtk_widget_add_css_class(a->mode[i], "os-segment");
        g_signal_connect(a->mode[i], "clicked", callbacks[i], a);
        os_add(modes, a->mode[i]);
    }
    os_add(content, modes);

    GtkWidget *gauges = os_box(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(gauges), TRUE);
    for (int i = 0; i < 2; i++) {
        a->fan_state[i] = (FanSlot){.app = a, .index = i};

        GtkWidget *col = os_box(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(col, "fan-well");

        GtkWidget *title = os_label(i ? "GPU fan" : "CPU fan", "device");
        gtk_label_set_xalign(GTK_LABEL(title), 0.5);
        os_add(col, title);

        a->gauge[i] = os_fan_gauge_new(i ? "GPU fan speed" : "CPU fan speed");
        gtk_widget_set_halign(a->gauge[i], GTK_ALIGN_CENTER);
        os_add(col, a->gauge[i]);

        /* Custom slider row (hidden unless Custom mode is active) */
        a->custom_box[i] = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(a->custom_box[i]), 8);
        gtk_widget_set_visible(a->custom_box[i], FALSE);

        a->auto_chk[i] = gtk_toggle_button_new_with_label("Auto");
        gtk_widget_add_css_class(a->auto_chk[i], "os-btn");
        gtk_widget_add_css_class(a->auto_chk[i], "os-compact");
        g_signal_connect(a->auto_chk[i], "toggled", G_CALLBACK(on_fan_auto_toggled), a);
        gtk_grid_attach(GTK_GRID(a->custom_box[i]), a->auto_chk[i], 0, 0, 1, 1);

        a->sliders[i] = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 50, 100, 1);
        gtk_widget_add_css_class(a->sliders[i], "os-scale");
        gtk_scale_set_draw_value(GTK_SCALE(a->sliders[i]), FALSE);
        gtk_range_set_value(GTK_RANGE(a->sliders[i]), 70);
        gtk_widget_set_hexpand(a->sliders[i], TRUE);
        gtk_accessible_update_property(GTK_ACCESSIBLE(a->sliders[i]),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       i ? "GPU fan custom percentage" : "CPU fan custom percentage", -1);
        g_signal_connect(a->sliders[i], "value-changed", G_CALLBACK(on_slider_value_changed), &a->fan_state[i]);

        GtkGesture *click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect(click, "pressed", G_CALLBACK(on_slider_pressed), &a->fan_state[i]);
        g_signal_connect(click, "released", G_CALLBACK(on_slider_released), &a->fan_state[i]);
        gtk_widget_add_controller(a->sliders[i], GTK_EVENT_CONTROLLER(click));
        gtk_grid_attach(GTK_GRID(a->custom_box[i]), a->sliders[i], 1, 0, 1, 1);

        a->pct_lbl[i] = os_label("70%", "pct-readout");
        gtk_label_set_xalign(GTK_LABEL(a->pct_lbl[i]), 1.0);
        gtk_grid_attach(GTK_GRID(a->custom_box[i]), a->pct_lbl[i], 2, 0, 1, 1);

        os_add(col, a->custom_box[i]);
        os_add(gauges, col);
    }

    os_add(content, gauges);
    a->fan_hint = os_label("Reading fan settings…", "subtle");
    gtk_label_set_wrap(GTK_LABEL(a->fan_hint), TRUE);
    os_add(content, a->fan_hint);
    return p;
}

static GtkWidget *build_power_panel(App *a) {
    GtkWidget *panel = os_chamfer_panel_new("Power plan");
    GtkWidget *content = os_chamfer_panel_get_content(OS_CHAMFER_PANEL(panel));

    GtkWidget *tabs = os_box(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_set_homogeneous(GTK_BOX(tabs), TRUE);
    gtk_widget_add_css_class(tabs, "segments");
    gtk_accessible_update_property(GTK_ACCESSIBLE(tabs), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Power source", -1);
    const char *tab_names[] = {"AC", "Battery"};
    for (int i = 0; i < 2; i++) {
        a->power_tab[i] = gtk_toggle_button_new_with_label(tab_names[i]);
        gtk_widget_add_css_class(a->power_tab[i], "os-segment");
        g_signal_connect(a->power_tab[i], "clicked", G_CALLBACK(on_power_tab_clicked), a);
        os_add(tabs, a->power_tab[i]);
    }
    os_add(content, tabs);

    a->profile_box = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(a->profile_box), TRUE);
    gtk_grid_set_column_spacing(GTK_GRID(a->profile_box), 6);
    gtk_grid_set_row_spacing(GTK_GRID(a->profile_box), 5);
    os_add(content, a->profile_box);

    a->power_summary = os_label("Reading power state…", "power-summary");
    gtk_label_set_wrap(GTK_LABEL(a->power_summary), TRUE);
    os_add(content, a->power_summary);
    return panel;
}

static GtkWidget *build_monitor_panel(App *a) {
    a->monitor_panel_w = os_chamfer_panel_new("Monitoring");
    GtkWidget *content = os_chamfer_panel_get_content(OS_CHAMFER_PANEL(a->monitor_panel_w));

    GtkWidget *legend = os_box(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(legend, "plot-legend");
    os_add(legend, os_label("Temperature", "temp-key"));
    os_add(legend, os_label("Load", "load-key"));
    g_autofree char *history_label = g_strdup_printf("Last %d samples", HISTORY);
    GtkWidget *window = os_label(history_label, "subtle");
    gtk_widget_set_hexpand(window, TRUE);
    gtk_label_set_xalign(GTK_LABEL(window), 1);
    os_add(legend, window);
    os_add(content, legend);

    GtkWidget *cards = os_box(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(cards), TRUE);
    for (int i = 0; i < 2; i++) {
        a->chart_data[i] = (ChartData){.app = a, .index = i};

        GtkWidget *card = os_box(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(card, "monitor-card");

        GtkWidget *title = os_box(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(title, "monitor-title");
        GtkWidget *device = os_label(i ? "GPU" : "CPU", "device");
        gtk_widget_set_hexpand(device, TRUE);
        os_add(title, device);
        a->sub_lbl[i] = os_label("", "clock-readout");
        gtk_widget_set_visible(a->sub_lbl[i], FALSE);
        os_add(title, a->sub_lbl[i]);
        os_add(card, title);

        GtkWidget *metrics = os_box(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_add_css_class(metrics, "monitor-metrics");
        a->temp_lbl[i] = os_label("— °C", "temp-readout");
        a->load_lbl[i] = os_label("— %", "load-readout");
        gtk_widget_set_valign(a->load_lbl[i], GTK_ALIGN_CENTER);
        os_add(metrics, a->temp_lbl[i]);
        os_add(metrics, a->load_lbl[i]);
        os_add(card, metrics);

        a->chart[i] = gtk_drawing_area_new();
        gtk_widget_add_css_class(a->chart[i], "plot");
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a->chart[i]), chart_draw, &a->chart_data[i], NULL);
        gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(a->chart[i]), 164);
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(a->chart[i]), CHART_HEIGHT);
        const char *description = i ? "GPU temperature and load history" : "CPU temperature and load history";
        gtk_accessible_update_property(GTK_ACCESSIBLE(a->chart[i]),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL, description, -1);
        gtk_widget_set_tooltip_text(a->chart[i], "Last 120 samples; red: temperature, amber: load");
        os_add(card, a->chart[i]);

        os_add(cards, card);
    }
    os_add(content, cards);
    return a->monitor_panel_w;
}

static gboolean close_window(GtkWindow *w, gpointer data) {
    (void)w;
    App *a = data;
    g_clear_handle_id(&a->layout_idle, g_source_remove);
    if (a->poll_timer) {
        g_source_remove(a->poll_timer);
        a->poll_timer = 0;
    }
    if (a->toast_timer) {
        g_source_remove(a->toast_timer);
        a->toast_timer = 0;
    }
    for (int i = 0; i < 2; i++) {
        if (a->slider_debounce[i]) {
            g_source_remove(a->slider_debounce[i]);
            a->slider_debounce[i] = 0;
        }
    }
    g_clear_object(&a->capture_paintable);
    if (a->drawer) {
        settings_drawer_destroy(a->drawer);
        a->drawer = NULL;
    }
    a->window = NULL;
    return FALSE;
}

static void activate(GtkApplication *application, gpointer data) {
    App *a = data;
    if (a->window) {
        gtk_window_present(GTK_WINDOW(a->window));
        return;
    }

    GtkSettings *gtk_settings = gtk_settings_get_default();
    if (gtk_settings) {
#if GTK_CHECK_VERSION(4, 20, 0)
        g_object_set(gtk_settings, "gtk-interface-color-scheme", GTK_INTERFACE_COLOR_SCHEME_DARK, NULL);
#else
        g_object_set(gtk_settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
#endif
        g_signal_connect(gtk_settings, "notify::gtk-enable-animations",
                         G_CALLBACK(on_animations_setting_changed), a);
    }

    theme_select(sense_is_predator());
    GtkCssProvider *cssp = gtk_css_provider_new();
    g_autofree char *palette_css = theme_css();
    g_autofree char *full_css = g_strconcat(palette_css, PNSENSE_CSS_1, PNSENSE_CSS_2, NULL);
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(cssp, full_css);
#else
    gtk_css_provider_load_from_data(cssp, full_css, -1);
#endif
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
                                               GTK_STYLE_PROVIDER(cssp),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(cssp);

    a->window = gtk_application_window_new(application);
    gtk_window_set_icon_name(GTK_WINDOW(a->window), "io.github.enthonyaraujo.pnsense");
    gtk_window_set_title(GTK_WINDOW(a->window), "PNSense");
    gtk_window_set_default_size(GTK_WINDOW(a->window), WINDOW_WIDTH, WINDOW_HEIGHT);
    gtk_window_set_resizable(GTK_WINDOW(a->window), FALSE);
    gtk_window_unmaximize(GTK_WINDOW(a->window));
    gtk_widget_add_css_class(a->window, "sense");
    g_signal_connect(a->window, "close-request", G_CALLBACK(close_window), a);
    g_signal_connect(a->window, "realize", G_CALLBACK(on_window_realize), a);
    sync_reduce_motion(a);

    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_window_key_pressed), a);
    gtk_widget_add_controller(a->window, key_ctrl);

    a->overlay = gtk_overlay_new();
    gtk_window_set_child(GTK_WINDOW(a->window), a->overlay);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_overlay_set_child(GTK_OVERLAY(a->overlay), scroll);

    /* Reflow if the compositor places the window on a smaller work area. */
    GtkWidget *allocation_observer = gtk_drawing_area_new();
    gtk_widget_set_can_target(allocation_observer, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(a->overlay), allocation_observer);
    g_signal_connect(allocation_observer, "resize", G_CALLBACK(on_overlay_resize), a);

    a->main_box = os_box(GTK_ORIENTATION_VERTICAL, PANEL_SPACING);
    gtk_widget_set_margin_top(a->main_box, 16);
    gtk_widget_set_margin_bottom(a->main_box, 16);
    gtk_widget_set_margin_start(a->main_box, DASHBOARD_MARGIN);
    gtk_widget_set_margin_end(a->main_box, DASHBOARD_MARGIN);
    gtk_widget_set_valign(a->main_box, GTK_ALIGN_START);
    GtkWidget *viewport = gtk_viewport_new(NULL, NULL);
    /* Fit flexible widgets before the dashboard needs vertical scrolling. */
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(viewport), GTK_SCROLL_MINIMUM);
    gtk_viewport_set_child(GTK_VIEWPORT(viewport), a->main_box);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), viewport);

    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(header), ":minimize,close");
    gtk_widget_add_css_class(header, "sense-header");
    GtkWidget *identity = os_box(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(identity, "identity");
    GtkWidget *brand = os_label(NULL, "brand");
    g_autofree char *brand_markup = g_strdup_printf(
        "PN<span foreground=\"#%06x\">Sense</span>", theme_color(THEME_COLOR_ACCENT));
    gtk_label_set_markup(GTK_LABEL(brand), brand_markup);
    os_add(identity, brand);
    a->header_subtitle = os_label("Detecting hardware…", "subtle");
    gtk_label_set_ellipsize(GTK_LABEL(a->header_subtitle), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(a->header_subtitle), 55);
    os_add(identity, a->header_subtitle);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), identity);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header), os_box(GTK_ORIENTATION_HORIZONTAL, 0));

    a->settings_btn = gtk_button_new_from_icon_name("emblem-system-symbolic");
    gtk_widget_add_css_class(a->settings_btn, "os-btn");
    gtk_widget_set_valign(a->settings_btn, GTK_ALIGN_CENTER);
    gtk_accessible_update_property(GTK_ACCESSIBLE(a->settings_btn), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Settings", -1);
    gtk_accessible_update_state(GTK_ACCESSIBLE(a->settings_btn), GTK_ACCESSIBLE_STATE_EXPANDED, FALSE, -1);
    gtk_widget_set_tooltip_text(a->settings_btn, "Settings");
    g_signal_connect(a->settings_btn, "clicked", G_CALLBACK(settings_clicked), a);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), a->settings_btn);
    gtk_window_set_titlebar(GTK_WINDOW(a->window), header);

    /* Relogin / driver alert banner (hidden by default unless needed) */
    a->relog_banner = os_box(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(a->relog_banner, "banner-warn");
    gtk_widget_set_visible(a->relog_banner, FALSE);
    a->relog_label = os_label("", NULL);
    gtk_widget_set_hexpand(a->relog_label, TRUE);
    gtk_label_set_wrap(GTK_LABEL(a->relog_label), TRUE);
    os_add(a->relog_banner, a->relog_label);

    GtkWidget *banner_actions = os_box(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(banner_actions, GTK_ALIGN_END);
    a->relog_action_btn = os_button("Driver setup", "os-compact");
    gtk_widget_set_visible(a->relog_action_btn, FALSE);
    g_signal_connect(a->relog_action_btn, "clicked", G_CALLBACK(open_driver_tab_clicked), a);
    os_add(banner_actions, a->relog_action_btn);

    GtkWidget *dismiss_btn = os_button("Dismiss", "os-compact");
    g_signal_connect(dismiss_btn, "clicked", G_CALLBACK(dismiss_banner_clicked), a);
    os_add(banner_actions, dismiss_btn);
    os_add(a->relog_banner, banner_actions);
    os_add(a->main_box, a->relog_banner);

    a->dashboard = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(a->dashboard), TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(a->dashboard), PANEL_SPACING);
    gtk_grid_set_column_spacing(GTK_GRID(a->dashboard), PANEL_SPACING);
    gtk_widget_set_hexpand(a->dashboard, TRUE);

    GtkWidget *controls = os_box(GTK_ORIENTATION_VERTICAL, PANEL_SPACING);
    gtk_widget_set_valign(controls, GTK_ALIGN_START);
    os_add(controls, build_fan_panel(a));
    os_add(controls, build_power_panel(a));
    GtkWidget *monitor = build_monitor_panel(a);
    gtk_widget_set_valign(monitor, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(a->dashboard), controls, 0, 0, CONTROL_TRACKS, 1);
    gtk_grid_attach(GTK_GRID(a->dashboard), monitor, CONTROL_TRACKS, 0, MONITOR_TRACKS, 1);
    os_add(a->main_box, a->dashboard);

    /* Overlay Scrim + Settings Lateral Drawer (<= 440px) */
    a->scrim = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(a->scrim, "scrim");
    gtk_widget_set_hexpand(a->scrim, TRUE);
    gtk_widget_set_vexpand(a->scrim, TRUE);
    gtk_widget_set_visible(a->scrim, FALSE);
    GtkGesture *scrim_click = gtk_gesture_click_new();
    g_signal_connect(scrim_click, "pressed", G_CALLBACK(on_scrim_pressed), a);
    gtk_widget_add_controller(a->scrim, GTK_EVENT_CONTROLLER(scrim_click));
    gtk_overlay_add_overlay(GTK_OVERLAY(a->overlay), a->scrim);

    a->drawer = settings_drawer_create(GTK_WINDOW(a->window), a->nvidia,
                                       on_settings_hardware_changed, show_toast,
                                       on_drawer_closed, a);
    gtk_overlay_add_overlay(GTK_OVERLAY(a->overlay), settings_drawer_widget(a->drawer));

    /* Overlay Toast (bottom-right, 2.5s) */
    a->toast_box = os_box(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(a->toast_box, "toast");
    gtk_widget_set_halign(a->toast_box, GTK_ALIGN_END);
    gtk_widget_set_valign(a->toast_box, GTK_ALIGN_END);
    gtk_widget_set_margin_end(a->toast_box, 20);
    gtk_widget_set_margin_bottom(a->toast_box, 20);
    gtk_widget_set_visible(a->toast_box, FALSE);
    a->toast_lbl = os_label("", NULL);
    gtk_label_set_wrap(GTK_LABEL(a->toast_lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(a->toast_lbl), 36);
    os_add(a->toast_box, a->toast_lbl);
    gtk_overlay_add_overlay(GTK_OVERLAY(a->overlay), a->toast_box);

    a->choices[0] = '\0';
    a->last_choices_for_tab[0] = '\0';
    a->last_built_tab = -1;
    a->last_ac = -1;
    a->power_tab_initialized = FALSE;
    a->power_tab_selected = 0;
    sense_load_power_plans(a->saved_plan_ac, sizeof(a->saved_plan_ac),
                           a->saved_plan_bat, sizeof(a->saved_plan_bat));
    a->head = 0;
    a->count = 0;
    a->sliders_initialized = FALSE;

    setup_sleep_monitor(a);
    fit_window_layout(a, WINDOW_WIDTH);
    if (g_getenv("PNSENSE_CAPTURE_MAIN") || g_getenv("PNSENSE_CAPTURE_SETTINGS"))
        a->capture_paintable = gtk_widget_paintable_new(a->window);

    gtk_window_present(GTK_WINDOW(a->window));
    trigger_diag_async(a);
    trigger_poll_async(a);
    a->poll_timer = g_timeout_add_seconds(1, poll_timer_cb, a);
}

/* --- Lightweight background AC/Battery daemon (--power-daemon) --- */

typedef struct {
    GMainLoop *loop;
    PowerHold power;
    guint debounce_id;
    GDBusConnection *bus;
    const char *board;
    EcoSession eco;
} PowerDaemon;

static gboolean sync_session_profile(gpointer data) {
    PowerDaemon *pd = data;
    power_hold_sync(&pd->power, FALSE);
    if (!pd->board)
        return G_SOURCE_CONTINUE;
    int ac = sense_read_ac_online();
    GpuMode mode = gpu_read_mode("/", ac);
    char mains[64] = "", battery[64] = "";
    if (mode == GPU_QUIET || mode == GPU_ECO)
        sense_load_power_plans(mains, sizeof(mains), battery, sizeof(battery));
    const char *saved = ac == 1 ? mains : battery;
    gboolean quiet = (ac == 0 || ac == 1) &&
                     ((mode == GPU_QUIET && !strcmp(saved, "quiet")) ||
                      (mode == GPU_ECO && !strcmp(saved, "low-power")));
    whisper_sync(quiet, gpu_is_awake(pd->board));
    eco_sync(&pd->eco, pd->bus, quiet && ac == 0 && mode == GPU_ECO);
    return G_SOURCE_CONTINUE;
}

static gboolean daemon_debounce_cb(gpointer data) {
    PowerDaemon *pd = data;
    pd->debounce_id = 0;
    power_hold_sync(&pd->power, FALSE);
    return G_SOURCE_REMOVE;
}

static void on_upower_props_changed(GDBusConnection *conn, const gchar *sender,
                                    const gchar *path, const gchar *iface,
                                    const gchar *signal_name, GVariant *params,
                                    gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal_name; (void)params;
    PowerDaemon *pd = data;
    if (pd->debounce_id)
        g_source_remove(pd->debounce_id);
    pd->debounce_id = g_timeout_add(250, daemon_debounce_cb, pd);
}

/* React to a confirmed GTK selection without waiting for the periodic
 * check. The request ID filters duplicate notifications and fan writes. */
static void on_plan_changed(GFileMonitor *monitor, GFile *file, GFile *other,
                            GFileMonitorEvent event, gpointer data) {
    (void)monitor; (void)file; (void)other;
    PowerDaemon *pd = data;
    if (event == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || event == G_FILE_MONITOR_EVENT_CREATED)
        power_hold_sync(&pd->power, FALSE);
}

static void on_daemon_sleep(GDBusConnection *conn, const gchar *sender,
                            const gchar *path, const gchar *iface,
                            const gchar *signal_name, GVariant *params,
                            gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal_name;
    PowerDaemon *pd = data;
    gboolean going_to_sleep = FALSE;
    g_variant_get(params, "(b)", &going_to_sleep);
    if (!going_to_sleep)
        power_hold_sync(&pd->power, TRUE);
}

static gboolean on_daemon_term(gpointer data) {
    g_main_loop_quit((GMainLoop *)data);
    return G_SOURCE_CONTINUE;
}

static int run_power_daemon(void) {
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!bus) {
        g_printerr("pnsense --power-daemon: cannot connect to system D-Bus: %s\n",
                   err ? err->message : "unknown error");
        g_clear_error(&err);
        return 1;
    }

    g_autofree char *board = gpu_find_board("/");
    PowerDaemon pd = {.loop = g_main_loop_new(NULL, FALSE), .power.last_ac = -1,
                      .bus = bus, .board = board};

    /* Initial sync at login/service start only if user previously saved a plan */
    if (board && !whisper_available())
        g_message("WhisperMode unavailable: NVIDIA JPAC controls are missing.");
    g_autofree char *plan_path = sense_power_plans_config_path();
    g_autoptr(GFile) plan = g_vfs_get_file_for_path(g_vfs_get_local(), plan_path);
    g_autoptr(GFileMonitor) monitor = g_file_monitor_file(plan, G_FILE_MONITOR_NONE, NULL, NULL);
    if (monitor)
        g_signal_connect(monitor, "changed", G_CALLBACK(on_plan_changed), &pd);
    sync_session_profile(&pd);
    guint session_timer = g_timeout_add_seconds(2, sync_session_profile, &pd);

    guint sub_upower = g_dbus_connection_signal_subscribe(
        bus, "org.freedesktop.UPower", "org.freedesktop.DBus.Properties",
        "PropertiesChanged", NULL, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, on_upower_props_changed, &pd, NULL);

    guint sub_sleep = g_dbus_connection_signal_subscribe(
        bus, "org.freedesktop.login1", "org.freedesktop.login1.Manager",
        "PrepareForSleep", "/org/freedesktop/login1", NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, on_daemon_sleep, &pd, NULL);

    guint sig_term = g_unix_signal_add(SIGTERM, on_daemon_term, pd.loop);
    guint sig_int = g_unix_signal_add(SIGINT, on_daemon_term, pd.loop);

    g_main_loop_run(pd.loop);

    g_source_remove(session_timer);
    if (monitor)
        g_file_monitor_cancel(monitor);
    power_hold_clear(&pd.power);
    if (board) {
        whisper_sync(FALSE, TRUE);
        eco_sync(&pd.eco, bus, FALSE);
    }
    g_source_remove(sig_term);
    g_source_remove(sig_int);
    if (pd.debounce_id)
        g_source_remove(pd.debounce_id);
    g_dbus_connection_signal_unsubscribe(bus, sub_upower);
    g_dbus_connection_signal_unsubscribe(bus, sub_sleep);
    g_object_unref(bus);
    g_main_loop_unref(pd.loop);
    return 0;
}

int main(int argc, char **argv) {
    if (geteuid() == 0) {
        g_printerr("Run PNSense as a regular user, not root.\n");
        return 1;
    }

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--power-daemon"))
            return run_power_daemon();
    }

    App a = {0};
    a.nvidia = TRUE;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-nvidia")) {
            a.nvidia = FALSE;
            for (int j = i; j < argc; j++)
                argv[j] = argv[j + 1];
            argc--;
            i--;
        } else if (!strcmp(argv[i], "--nvidia")) {
            a.nvidia = TRUE;
            for (int j = i; j < argc; j++)
                argv[j] = argv[j + 1];
            argc--;
            i--;
        }
    }

    g_mutex_init(&a.backend_lock);
    sense_init(&a.backend, a.nvidia);

    g_autofree char *helper = driver_find_helper_path();
    sense_set_polkit_helper(helper, helper != NULL);

    /* Upgrades can happen while a desktop session is already running. */
    char *migration[] = {PNSENSE_LIBEXECDIR "/pnsense-nitro-shortcut", "--migrate", NULL};
    if (g_file_test(migration[0], G_FILE_TEST_IS_EXECUTABLE))
        g_spawn_async(NULL, migration, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL);
    GtkApplication *app = gtk_application_new("io.github.enthonyaraujo.pnsense",
                                              G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), &a);
    int result_code = g_application_run(G_APPLICATION(app), argc, argv);

    if (a.poll_timer)
        g_source_remove(a.poll_timer);
    if (a.toast_timer)
        g_source_remove(a.toast_timer);
    if (a.sys_bus) {
        if (a.sleep_sub_id)
            g_dbus_connection_signal_unsubscribe(a.sys_bus, a.sleep_sub_id);
        g_object_unref(a.sys_bus);
    }
    g_mutex_lock(&a.backend_lock);
    sense_close(&a.backend);
    g_mutex_unlock(&a.backend_lock);
    g_mutex_clear(&a.backend_lock);
    g_object_unref(app);
    return result_code;
}
