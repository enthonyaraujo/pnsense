#define _POSIX_C_SOURCE 200809L

#include "settings.h"
#include "driver.h"
#include "power-hold.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

struct SettingsDrawer {
    GtkWindow *parent_window;
    GtkWidget *root_panel;
    GtkWidget *stack;
    GtkWidget *tab_btn[3];

    /* Hardware tab */
    GtkWidget *hw_box;
    GtkWidget *hw_unavailable_lbl;
    GtkWidget *cal_btn;
    GtkWidget *turbo_row;
    GtkWidget *turbo_lbl;

    /* RGB tab */
    GtkWidget *rgb_box;
    GtkWidget *rgb_empty_box;
    GtkWidget *rgb_controls_box;
    GtkWidget *rgb_empty_title;
    GtkWidget *rgb_empty_desc;
    GtkWidget *rgb_mode;
    GtkWidget *rgb_speed;
    GtkWidget *rgb_bright;
    GtkWidget *rgb_dir;
    GtkWidget *rgb_r;
    GtkWidget *rgb_g;
    GtkWidget *rgb_b;
    GtkWidget *rgb_apply_fx;
    GtkWidget *keyboard, *wheel, *effects, *zone_buttons[5];
    GdkRGBA colors[5];
    int zone;
    double brightness[2];
    gboolean sync_color;


    /* Driver tab */
    GtkWidget *drv_state_lbl;
    GtkWidget *drv_details_lbl;
    GtkWidget *drv_power_lbl;
    GtkWidget *drv_hw_values[6];
    GtkWidget *drv_extra_fans_key;
    GtkWidget *drv_summary_lbl;
    GtkWidget *drv_guidance_lbl;
    GtkWidget *drv_log_lbl;
    GtkWidget *btn_install;
    GtkWidget *btn_repair;
    GtkWidget *btn_load;
    GtkWidget *btn_uninstall;
    GtkWidget *btn_refresh_drv;
    GtkWidget *btn_hotkey;

    /* State */
    DriverDiagnostics diag;
    SenseSample sample;
    gboolean nvidia_enabled;
    gboolean busy;
    gboolean open;
    gboolean destroyed;
    gboolean cal_confirm_pending;
    gboolean hw_built;
    gboolean hw_driver_present;
    gint refcount;

    SettingsRefreshCallback on_changed;
    SettingsToastCallback on_toast;
    SettingsCloseCallback on_closed;
    gpointer callback_data;
};

static SettingsDrawer *sd_ref(SettingsDrawer *sd) {
    if (sd)
        g_atomic_int_inc(&sd->refcount);
    return sd;
}

static void sd_unref(SettingsDrawer *sd) {
    if (sd && g_atomic_int_dec_and_test(&sd->refcount))
        g_free(sd);
}

static GtkWidget *s_label(const char *v, const char *klass) {
    GtkWidget *w = gtk_label_new(v);
    if (klass)
        gtk_widget_add_css_class(w, klass);
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    return w;
}

static GtkWidget *s_box(GtkOrientation o, int spacing) {
    return gtk_box_new(o, spacing);
}

static void s_add(GtkWidget *b, GtkWidget *w) {
    gtk_box_append(GTK_BOX(b), w);
}

static GtkWidget *s_button(const char *title, const char *extra_class) {
    GtkWidget *w = gtk_button_new_with_label(title);
    gtk_widget_add_css_class(w, "os-btn");
    if (extra_class)
        gtk_widget_add_css_class(w, extra_class);
    return w;
}

static void emit_toast(SettingsDrawer *sd, const char *text) {
    if (sd && !sd->destroyed && sd->on_toast && text)
        sd->on_toast(text, sd->callback_data);
}

static void notify_parent_changed(SettingsDrawer *sd) {
    if (sd && !sd->destroyed && sd->on_changed)
        sd->on_changed(sd->callback_data);
}

static void clear_box_children(GtkWidget *box_w) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box_w)) != NULL)
        gtk_box_remove(GTK_BOX(box_w), child);
}

static void trigger_slide_anim(GtkWidget *w) {
    if (!w)
        return;
    gtk_widget_remove_css_class(w, "anim-in");
    gtk_widget_add_css_class(w, "anim-in");
}

static void select_tab_by_name(SettingsDrawer *sd, const char *name) {
    const char *names[] = {"hardware", "rgb", "driver"};
    for (int i = 0; i < 3; i++) {
        gboolean active = !g_strcmp0(names[i], name);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sd->tab_btn[i]), active);
        if (active) {
            gtk_widget_add_css_class(sd->tab_btn[i], "on");
            gtk_stack_set_visible_child_name(GTK_STACK(sd->stack), names[i]);
            GtkWidget *child = gtk_stack_get_child_by_name(GTK_STACK(sd->stack), names[i]);
            trigger_slide_anim(child);
        } else {
            gtk_widget_remove_css_class(sd->tab_btn[i], "on");
        }
    }
}

static void on_tab_clicked(GtkButton *btn, gpointer data) {
    SettingsDrawer *sd = data;
    const char *names[] = {"hardware", "rgb", "driver"};
    for (int i = 0; i < 3; i++) {
        if (GTK_WIDGET(btn) == sd->tab_btn[i]) {
            select_tab_by_name(sd, names[i]);
            break;
        }
    }
}

/* --- 1-click Hardware Option Switches (confirm only after driver confirms) --- */

typedef struct {
    SettingsDrawer *sd;
    const char *name;
    const char *label;
    GtkWidget *btn;
    gboolean usb;
    int current_val;
    int next_val;
} SwitchCtrl;

typedef struct {
    SettingsDrawer *sd;
    SwitchCtrl *ctrl;
    int prev_val;
    int target_val;
} SwitchJob;

static void update_switch_visual(SwitchCtrl *c) {
    if (!c || !GTK_IS_BUTTON(c->btn))
        return;
    if (c->usb) {
        char buf[16];
        if (c->current_val <= 0)
            g_strlcpy(buf, "Off", sizeof(buf));
        else
            g_snprintf(buf, sizeof(buf), "%d%%", c->current_val);
        gtk_button_set_label(GTK_BUTTON(c->btn), buf);
        if (c->current_val > 0)
            gtk_widget_add_css_class(c->btn, "on");
        else
            gtk_widget_remove_css_class(c->btn, "on");
    } else {
        gtk_button_set_label(GTK_BUTTON(c->btn), c->current_val ? "On" : "Off");
        if (c->current_val)
            gtk_widget_add_css_class(c->btn, "on");
        else
            gtk_widget_remove_css_class(c->btn, "on");
    }
}

static void switch_write_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    SwitchJob *job = task_data;
    GError *err = NULL;
    if (sense_set_option(job->ctrl->name, job->target_val, &err))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, err);
}

static void switch_write_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    SwitchJob *job = data;
    SettingsDrawer *sd = job->sd;
    GError *err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);

    if (!sd->destroyed && GTK_IS_WIDGET(job->ctrl->btn)) {
        gtk_widget_set_sensitive(job->ctrl->btn, TRUE);
        if (ok) {
            job->ctrl->current_val = job->target_val;
            update_switch_visual(job->ctrl);
            g_autofree char *msg = job->ctrl->usb
                                       ? g_strdup_printf("%s set to %s", job->ctrl->label,
                                                         job->target_val ? g_strdup_printf("%d%%", job->target_val) : "Off")
                                       : g_strdup_printf("%s %s", job->ctrl->label, job->target_val ? "on" : "off");
            /* avoid nested g_strdup_printf leak */
            if (job->ctrl->usb) {
                if (job->target_val > 0) {
                    g_autofree char *umsg = g_strdup_printf("%s set to %d%%", job->ctrl->label, job->target_val);
                    emit_toast(sd, umsg);
                } else {
                    g_autofree char *umsg = g_strdup_printf("%s off", job->ctrl->label);
                    emit_toast(sd, umsg);
                }
            } else {
                emit_toast(sd, msg);
            }
            notify_parent_changed(sd);
        } else {
            /* Revert to previous confirmed value on error */
            job->ctrl->current_val = job->prev_val;
            update_switch_visual(job->ctrl);
            emit_toast(sd, err ? err->message : "Failed to apply hardware setting.");
        }
    }
    g_clear_error(&err);
    sd_unref(sd);
    g_free(job);
}

static void on_switch_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    SwitchCtrl *c = data;
    if (c->sd->busy)
        return;

    int prev = c->current_val;
    int next;
    if (c->usb) {
        if (prev <= 0) next = 10;
        else if (prev == 10) next = 20;
        else if (prev == 20) next = 30;
        else next = 0;
    } else {
        next = prev ? 0 : 1;
    }

    gtk_widget_set_sensitive(c->btn, FALSE);
    SwitchJob *job = g_new0(SwitchJob, 1);
    job->sd = sd_ref(c->sd);
    job->ctrl = c;
    job->prev_val = prev;
    job->target_val = next;

    GTask *task = g_task_new(NULL, NULL, switch_write_done, job);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, switch_write_thread);
    g_object_unref(task);
}

/* --- Battery Calibration (2-click confirm + AC required) --- */

typedef struct {
    SettingsDrawer *sd;
    gboolean start;
} CalJob;

static void cal_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    CalJob *job = task_data;
    GError *err = NULL;
    if (sense_set_battery_calibration(job->start, TRUE, &err))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, err);
}

static void cal_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    CalJob *job = data;
    SettingsDrawer *sd = job->sd;
    GError *err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);
    if (!sd->destroyed && GTK_IS_BUTTON(sd->cal_btn)) {
        sd->cal_confirm_pending = FALSE;
        gtk_widget_set_sensitive(sd->cal_btn, TRUE);
        int cur = sense_get_option("battery_calibration");
        if (cur == 1) {
            gtk_button_set_label(GTK_BUTTON(sd->cal_btn), "Stop battery calibration");
            gtk_widget_add_css_class(sd->cal_btn, "on");
        } else {
            gtk_button_set_label(GTK_BUTTON(sd->cal_btn), "Calibrate battery");
            gtk_widget_remove_css_class(sd->cal_btn, "on");
        }
        if (ok) {
            emit_toast(sd, job->start ? "Battery calibration started. Keep AC connected."
                                      : "Battery calibration stopped.");
            notify_parent_changed(sd);
        } else {
            emit_toast(sd, err ? err->message : "Battery calibration failed.");
        }
    }
    g_clear_error(&err);
    sd_unref(sd);
    g_free(job);
}

static void on_calibration_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    SettingsDrawer *sd = data;
    int cur = sense_get_option("battery_calibration");
    if (cur == 1) {
        gtk_widget_set_sensitive(sd->cal_btn, FALSE);
        CalJob *job = g_new0(CalJob, 1);
        job->sd = sd_ref(sd);
        job->start = FALSE;
        GTask *task = g_task_new(NULL, NULL, cal_done, job);
        g_task_set_task_data(task, job, NULL);
        g_task_run_in_thread(task, cal_thread);
        g_object_unref(task);
        return;
    }

    if (sd->sample.ac == 0) {
        sd->cal_confirm_pending = FALSE;
        gtk_button_set_label(GTK_BUTTON(sd->cal_btn), "Calibrate battery");
        gtk_widget_remove_css_class(sd->cal_btn, "on");
        emit_toast(sd, "Connect AC power before starting battery calibration.");
        return;
    }

    if (!sd->cal_confirm_pending) {
        sd->cal_confirm_pending = TRUE;
        gtk_button_set_label(GTK_BUTTON(sd->cal_btn), "Confirm: start battery calibration");
        gtk_widget_add_css_class(sd->cal_btn, "on");
        emit_toast(sd, "Click again to confirm full 100%-0%-100% calibration.");
        return;
    }

    gtk_widget_set_sensitive(sd->cal_btn, FALSE);
    CalJob *job = g_new0(CalJob, 1);
    job->sd = sd_ref(sd);
    job->start = TRUE;
    GTask *task = g_task_new(NULL, NULL, cal_done, job);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, cal_thread);
    g_object_unref(task);
}

static void rebuild_hardware_tab(SettingsDrawer *sd) {
    clear_box_children(sd->hw_box);
    sd->cal_btn = NULL;
    sd->cal_confirm_pending = FALSE;

    const char *names[] = {
        "battery_limiter",
        "backlight_timeout",
        "usb_charging",
        "boot_animation_sound",
        "lcd_override"
    };
    const char *titles[] = {
        "Battery limit (80%)",
        "Keyboard light timeout (30s)",
        "USB charging cutoff",
        "Boot animation sound",
        "LCD override"
    };
    const char *short_names[] = {
        "battery limit",
        "keyboard light timeout",
        "USB charging cutoff",
        "boot sound",
        "LCD override"
    };

    gboolean polkit_ok = sense_polkit_available();
    GString *unavail = g_string_new(NULL);
    int available_count = 0;

    for (int i = 0; i < 5; i++) {
        int val = sense_get_option(names[i]);
        if (val < 0) {
            if (unavail->len > 0)
                g_string_append(unavail, ", ");
            g_string_append(unavail, short_names[i]);
            continue;
        }
        available_count++;

        GtkWidget *row = s_box(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *lbl = s_label(titles[i], NULL);
        gtk_widget_set_hexpand(lbl, TRUE);
        gtk_label_set_wrap(GTK_LABEL(lbl), TRUE);
        s_add(row, lbl);

        gboolean can_write = sense_option_writable(names[i]) || polkit_ok;
        SwitchCtrl *ctrl = g_new0(SwitchCtrl, 1);
        ctrl->sd = sd;
        ctrl->name = names[i];
        ctrl->label = titles[i];
        ctrl->usb = (i == 2);
        ctrl->current_val = val;
        ctrl->btn = s_button("", NULL);
        update_switch_visual(ctrl);
        gtk_widget_set_sensitive(ctrl->btn, can_write);
        g_object_set_data_full(G_OBJECT(ctrl->btn), "sw-ctrl", ctrl, g_free);
        g_signal_connect(ctrl->btn, "clicked", G_CALLBACK(on_switch_clicked), ctrl);
        s_add(row, ctrl->btn);
        s_add(sd->hw_box, row);
    }

    int cal_val = sense_get_option("battery_calibration");
    if (cal_val >= 0) {
        available_count++;
        gboolean can_write = sense_option_writable("battery_calibration") || polkit_ok;
        sd->cal_btn = s_button(cal_val == 1 ? "Stop battery calibration" : "Calibrate battery", NULL);
        if (cal_val == 1)
            gtk_widget_add_css_class(sd->cal_btn, "on");
        gtk_widget_set_sensitive(sd->cal_btn, can_write);
        g_signal_connect(sd->cal_btn, "clicked", G_CALLBACK(on_calibration_clicked), sd);
        s_add(sd->hw_box, sd->cal_btn);
    } else {
        if (unavail->len > 0)
            g_string_append(unavail, ", ");
        g_string_append(unavail, "battery calibration");
    }

    if (sd->sample.turbo_available) {
        GtkWidget *trow = s_box(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *tl = s_label("Turbo hotkey state", NULL);
        gtk_widget_set_hexpand(tl, TRUE);
        s_add(trow, tl);
        const char *tstate = sd->sample.turbo_state == 1 ? "Turbo" : "Auto";
        s_add(trow, s_label(tstate, "subtle"));
        s_add(sd->hw_box, trow);
    }

    if (unavail->len > 0)
        g_string_append(unavail, ", CoolBoost");
    else
        g_string_append(unavail, "CoolBoost");

    if (available_count == 0 && !sd->sample.driver) {
        GtkWidget *empty = s_label("Load PNSense Driver in the Driver tab to inspect and change hardware switches.", "subtle");
        gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
        s_add(sd->hw_box, empty);
    }

    g_autofree char *summary = g_strdup_printf("Not available on this model: %s.", unavail->str);
    GtkWidget *unavail_lbl = s_label(summary, "subtle");
    gtk_label_set_wrap(GTK_LABEL(unavail_lbl), TRUE);
    s_add(sd->hw_box, unavail_lbl);
    g_string_free(unavail, TRUE);

    sd->hw_built = TRUE;
    sd->hw_driver_present = sd->sample.driver;
}

/* --- Keyboard RGB tab (hidden controls when model lacks RGB) --- */

typedef struct {
    SettingsDrawer *sd;
    gboolean per_zone;
    SenseFourZoneRgb fx;
    SensePerZoneRgb zones;
} RgbJob;

static void rgb_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    RgbJob *job = task_data;
    GError *err = NULL;
    gboolean ok = job->per_zone
                      ? sense_set_per_zone_rgb(&job->zones, &err)
                      : sense_set_four_zone_rgb(&job->fx, &err);
    if (ok)
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, err);
}

static void rgb_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    RgbJob *job = data;
    SettingsDrawer *sd = job->sd;
    GError *err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);
    if (!sd->destroyed) {
        gtk_widget_set_sensitive(sd->rgb_apply_fx, TRUE);

        emit_toast(sd, ok ? "Keyboard RGB updated" : (err ? err->message : "RGB update failed."));
    }
    g_clear_error(&err);
    sd_unref(sd);
    g_free(job);
}

static void draw_keyboard(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data) {
    (void)area;
    SettingsDrawer *sd = data;
    /* Widths in quarter-key units, including the numeric keypad. */
    static const int rows[6][20] = {
        {4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4},
        {4,4,4,4,4,4,4,4,4,4,4,4,4,8,4,4,4,4},
        {6,4,4,4,4,4,4,4,4,4,4,4,4,6,4,4,4,4},
        {7,4,4,4,4,4,4,4,4,4,4,4,9,4,4,4,4},
        {9,4,4,4,4,4,4,4,4,4,4,7,4,4,4,4,4},
        {5,4,5,22,4,4,4,4,4,4,8,4,4}
    };
    double unit = (w - 8) / 76.0, pitch = (h - 6) / 6.0;
    double brightness = gtk_range_get_value(GTK_RANGE(sd->rgb_bright)) / 100;
    for (int row = 0; row < 6; row++) {
        int x = 0;
        for (int i = 0; rows[row][i]; i++) {
            int width = rows[row][i];
            int zone = MIN(4, 1 + (x + width / 2) / 19);
            const GdkRGBA *c = &sd->colors[sd->zone ? zone : 0];
            double left = 6 + x * unit, top = 5 + row * pitch;
            double right = left + width * unit - 4, bottom = top + pitch - 4;
            cairo_new_sub_path(cr);
            cairo_arc(cr, right-2, top+2, 2, -G_PI_2, 0);
            cairo_arc(cr, right-2, bottom-2, 2, 0, G_PI_2);
            cairo_arc(cr, left+2, bottom-2, 2, G_PI_2, G_PI);
            cairo_arc(cr, left+2, top+2, 2, G_PI, 1.5*G_PI);
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, c->red, c->green, c->blue,
                                  brightness * (sd->zone == zone ? .52 : .18));
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, .18 + brightness*(c->red-.18),
                                 .18 + brightness*(c->green-.18), .18 + brightness*(c->blue-.18));
            cairo_set_line_width(cr, sd->zone == zone ? 2 : 1.25);
            cairo_stroke(cr);
            x += width;
        }
    }
}

static void draw_wheel(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data) {
    (void)area;
    SettingsDrawer *sd = data;
    double radius = MIN(w,h)/2.0 - 6;
    cairo_translate(cr, w/2.0, h/2.0);
    for (int i = 0; i < 360; i++) {
        float r,g,b;
        gtk_hsv_to_rgb(i/360.f, 1, 1, &r,&g,&b);
        cairo_move_to(cr, 0, 0);
        cairo_arc(cr, 0, 0, radius, i*G_PI/180, (i+2)*G_PI/180);
        cairo_set_source_rgb(cr,r,g,b);
        cairo_fill(cr);
    }
    cairo_pattern_t *white = cairo_pattern_create_radial(0,0,0,0,0,radius);
    cairo_pattern_add_color_stop_rgba(white,0,1,1,1,1);
    cairo_pattern_add_color_stop_rgba(white,1,1,1,1,0);
    cairo_set_source(cr,white);
    cairo_paint(cr);
    cairo_pattern_destroy(white);
    GdkRGBA c = sd->colors[sd->zone];
    float hue,sat,value;
    gtk_rgb_to_hsv(c.red,c.green,c.blue,&hue,&sat,&value);
    cairo_arc(cr,cos(hue*2*G_PI)*sat*radius,sin(hue*2*G_PI)*sat*radius,4,0,2*G_PI);
    cairo_set_source_rgb(cr,0,0,0);
    cairo_set_line_width(cr,4);
    cairo_stroke_preserve(cr);
    cairo_set_source_rgb(cr,1,1,1);
    cairo_set_line_width(cr,2);
    cairo_stroke(cr);
}

static void refresh_color(SettingsDrawer *sd) {
    GdkRGBA c = sd->colors[sd->zone];
    sd->sync_color = TRUE;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sd->rgb_r), round(c.red*255));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sd->rgb_g), round(c.green*255));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sd->rgb_b), round(c.blue*255));
    sd->sync_color = FALSE;
    gtk_widget_queue_draw(sd->keyboard);
    gtk_widget_queue_draw(sd->wheel);
}

static void edit_color(GtkWidget *widget, gpointer data) {
    (void)widget;
    SettingsDrawer *sd = data;
    if (sd->sync_color) return;
    sd->colors[sd->zone] = (GdkRGBA){
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(sd->rgb_r))/255,
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(sd->rgb_g))/255,
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(sd->rgb_b))/255, 1};
    gtk_widget_queue_draw(sd->keyboard);
    gtk_widget_queue_draw(sd->wheel);
}

static void pick_color(GtkGestureDrag *drag, double x, double y, gpointer data) {
    SettingsDrawer *sd = data;
    int w = gtk_widget_get_width(sd->wheel), h = gtk_widget_get_height(sd->wheel);
    double sx,sy;
    gtk_gesture_drag_get_start_point(drag,&sx,&sy);
    x += sx - w/2.0;
    y += sy - h/2.0;
    GdkRGBA *c = &sd->colors[sd->zone];
    double hue = atan2(y,x)/(2*G_PI);
    gtk_hsv_to_rgb(hue < 0 ? hue+1 : hue, MIN(1.,hypot(x,y)/(MIN(w,h)/2.0-6)),
                   1,&c->red,&c->green,&c->blue);
    refresh_color(sd);
}

static void start_color(GtkGestureDrag *drag, double x, double y, gpointer data) {
    (void)x;
    (void)y;
    pick_color(drag,0,0,data);
}

static void update_effect_controls(GObject *mode, GParamSpec *pspec, gpointer data) {
    (void)pspec;
    SettingsDrawer *sd = data;
    guint effect = gtk_drop_down_get_selected(GTK_DROP_DOWN(mode));
    gtk_widget_set_visible(sd->rgb_dir, effect == 3 || effect == 4);
    gtk_widget_set_visible(gtk_widget_get_parent(sd->rgb_speed), effect != 0);
}

static void select_zone(GtkToggleButton *button, gpointer data) {
    SettingsDrawer *sd = data;
    if (!gtk_toggle_button_get_active(button)) return;
    sd->brightness[sd->zone != 0] = gtk_range_get_value(GTK_RANGE(sd->rgb_bright));
    for (int i=0; i<=4; i++)
        if (GTK_WIDGET(button) == sd->zone_buttons[i]) sd->zone = i;
    gtk_range_set_value(GTK_RANGE(sd->rgb_bright), sd->brightness[sd->zone != 0]);
    gtk_widget_set_visible(sd->effects, sd->zone == 0);
    gtk_button_set_label(GTK_BUTTON(sd->rgb_apply_fx), sd->zone ? "Apply zones" : "Apply effect");
    refresh_color(sd);
}

static void keyboard_pressed(GtkGestureClick *click, int count, double x, double y, gpointer data) {
    (void)click;
    (void)count;
    (void)y;
    SettingsDrawer *sd = data;
    if (gtk_widget_get_visible(sd->zone_buttons[1])) {
        int zone = CLAMP(1 + (int)(4*x/gtk_widget_get_width(sd->keyboard)),1,4);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sd->zone_buttons[zone]),TRUE);
    }
}

static void on_rgb_fx_apply(GtkButton *btn, gpointer data) {
    (void)btn;
    SettingsDrawer *sd = data;
    RgbJob *job = g_new0(RgbJob, 1);
    job->sd = sd_ref(sd);
    job->per_zone = sd->zone != 0;
    int brightness = (int)gtk_range_get_value(GTK_RANGE(sd->rgb_bright));
    if (job->per_zone) {
        for (int i = 0; i < 4; i++) {
            GdkRGBA c = sd->colors[i + 1];
            g_snprintf(job->zones.zone[i], sizeof(job->zones.zone[i]), "%02x%02x%02x",
                       (unsigned)round(c.red*255), (unsigned)round(c.green*255), (unsigned)round(c.blue*255));
        }
        job->zones.brightness = brightness;
    } else {
        job->fx.mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(sd->rgb_mode));
        job->fx.speed = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sd->rgb_speed));
        job->fx.brightness = brightness;
        job->fx.direction = gtk_drop_down_get_selected(GTK_DROP_DOWN(sd->rgb_dir)) + 1;
        job->fx.red = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sd->rgb_r));
        job->fx.green = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sd->rgb_g));
        job->fx.blue = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sd->rgb_b));
    }
    gtk_widget_set_sensitive(sd->rgb_apply_fx, FALSE);
    GTask *task = g_task_new(NULL, NULL, rgb_done, job);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, rgb_thread);
    g_object_unref(task);
}

static void sync_rgb_visibility(SettingsDrawer *sd) {
    gboolean supported = sd->sample.rgb_available && !sd->sample.rgb_enek5130_hid;
    SenseFourZoneRgb fx = {0};
    SensePerZoneRgb zones = {0};
    gboolean has_fx = supported && sense_get_four_zone_rgb(&fx);
    gboolean has_zones = supported && sense_get_per_zone_rgb(&zones);
    gboolean available = has_fx || has_zones;
    gtk_widget_set_visible(sd->rgb_controls_box, available);
    gtk_widget_set_visible(sd->rgb_empty_box, !available);

    if (!available) {
        if (sd->sample.rgb_enek5130_hid) {
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_title), "ENEK5130 HID keyboard detected");
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_desc),
                               "On this model, keyboard lighting uses the i2c-HID controller instead of WMI. Use kbrgb via hidraw.");
        } else if (supported) {
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_title), "Keyboard lighting unavailable");
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_desc), "Could not read the keyboard lighting settings.");
        } else {
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_title), "This keyboard has no RGB zones");
            gtk_label_set_text(GTK_LABEL(sd->rgb_empty_desc),
                               "The driver does not expose four-zone lighting on this model, so there is nothing to adjust here.");
        }
        return;
    }

    gboolean writable = sd->sample.rgb_writable || sense_polkit_available();
    gtk_widget_set_visible(sd->zone_buttons[0], has_fx);
    if (has_fx) {
        sd->colors[0] = (GdkRGBA){fx.red/255.f, fx.green/255.f, fx.blue/255.f, 1};
        gtk_drop_down_set_selected(GTK_DROP_DOWN(sd->rgb_mode), fx.mode);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(sd->rgb_dir), fx.direction == 2);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(sd->rgb_speed), fx.speed);
    }
    for (int i=1; i<=4; i++) {
        gtk_widget_set_visible(sd->zone_buttons[i],has_zones);
        if (has_zones) {
            char hex[8];
            g_snprintf(hex,sizeof(hex),"#%s",zones.zone[i-1]);
            gdk_rgba_parse(&sd->colors[i],hex);
        }
    }
    sd->brightness[0] = fx.brightness;
    sd->brightness[1] = zones.brightness;
    gtk_range_set_value(GTK_RANGE(sd->rgb_bright), sd->brightness[sd->zone != 0]);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(sd->zone_buttons[has_fx ? 0 : 1]),TRUE);
    refresh_color(sd);
    gtk_widget_set_sensitive(sd->rgb_controls_box, writable);
}

/* --- Driver diagnostics & Polkit actions --- */

static void update_driver_ui(SettingsDrawer *sd) {
    const DriverDiagnostics *d = &sd->diag;
    const SenseSample *s = &sd->sample;

    gtk_label_set_text(GTK_LABEL(sd->drv_state_lbl), driver_state_label(d->state));
    gtk_label_set_text(GTK_LABEL(sd->drv_summary_lbl), d->summary);

    const char *sb_str = d->secure_boot == 1 ? "Secure Boot enabled"
                         : (d->secure_boot == 0 ? "Secure Boot disabled" : "Secure Boot unknown");
    const char *dkms_str = d->dkms_installed_for_running_kernel ? "DKMS installed"
                           : (d->dkms_registered ? "DKMS mismatch" : (d->has_dkms ? "DKMS ready" : "DKMS missing"));
    const char *perm_str = d->sysfs_writable ? "writable"
                           : (d->user_in_group_config && !d->user_in_group_session)
                               ? "group pending relogin"
                               : "Polkit / read-only";

    g_autofree char *details = g_strdup_printf(
        "Kernel %s\n%s · %s\nPermissions %s · Polkit helper %s",
        d->kernel_release, dkms_str, sb_str, perm_str,
        d->helper_available ? "available" : "missing");
    gtk_label_set_text(GTK_LABEL(sd->drv_details_lbl), details);

    g_autofree char *power = g_strdup_printf("Acer · %s (%s)\n%s",
        *s->profile ? s->profile : "unknown", s->ac == 1 ? "AC" : s->ac == 0 ? "Battery" : "unknown",
        d->power_summary);
    gtk_label_set_text(GTK_LABEL(sd->drv_power_lbl), power);

    char cpu_f[24], igpu_f[24], dgpu_f[24], health_buf[16], bat_line[96];
    if (s->freq_mhz[0] > 0) g_snprintf(cpu_f, sizeof(cpu_f), "%d MHz", s->freq_mhz[0]);
    else g_strlcpy(cpu_f, "--", sizeof(cpu_f));

    if (s->igpu_freq_mhz >= 0) g_snprintf(igpu_f, sizeof(igpu_f), "%d MHz", s->igpu_freq_mhz);
    else g_strlcpy(igpu_f, "--", sizeof(igpu_f));

    if (s->freq_mhz[1] > 0) g_snprintf(dgpu_f, sizeof(dgpu_f), "%d MHz", s->freq_mhz[1]);
    else g_strlcpy(dgpu_f, "--", sizeof(dgpu_f));

    const char *dgpu_pm = s->dgpu_power_state == SENSE_GPU_POWER_SUSPENDED ? "suspended"
                          : s->dgpu_power_state == SENSE_GPU_POWER_ACTIVE  ? "active"
                                                                           : "unavailable";

    if (s->battery_health >= 0) g_snprintf(health_buf, sizeof(health_buf), "%d%%", s->battery_health);
    else g_strlcpy(health_buf, "--", sizeof(health_buf));

    if (s->battery >= 0) {
        g_snprintf(bat_line, sizeof(bat_line), "%d%% (%s) · health %s · %d cycles · %.2f V",
                   s->battery,
                   s->battery_status[0] ? s->battery_status : "Unknown",
                   health_buf,
                   s->battery_cycles >= 0 ? s->battery_cycles : 0,
                   s->battery_voltage_mv > 0 ? s->battery_voltage_mv / 1000.0 : 0.0);
    } else {
        g_strlcpy(bat_line, "Unavailable", sizeof(bat_line));
    }

    char sys2[32] = "", gpu2[32] = "";
    if (d->sys2_rpm >= 0)
        g_snprintf(sys2, sizeof(sys2), "SYS2 %d RPM", d->sys2_rpm);
    if (d->gpu2_rpm >= 0)
        g_snprintf(gpu2, sizeof(gpu2), "GPU2 %d RPM", d->gpu2_rpm);

    g_autofree char *cpu = g_strdup_printf("%s (%s)",
        s->cpu_name[0] ? s->cpu_name : "Unknown CPU", cpu_f);
    g_autofree char *igpu = g_strdup_printf("%s (%s)",
        s->has_igpu ? s->igpu_name : "Not detected", igpu_f);
    g_autofree char *dgpu = g_strdup_printf("%s\n%s · %s · NVML %s",
        s->has_dgpu ? s->dgpu_name : "Not detected", dgpu_pm, dgpu_f,
        sd->nvidia_enabled ? "wake-safe" : "disabled");
    g_autofree char *fans = g_strdup_printf("%s%s%s", sys2,
        *sys2 && *gpu2 ? " · " : "", gpu2);
    const char *values[] = {cpu, igpu, dgpu, d->bios_version, bat_line, fans};
    for (gsize i = 0; i < G_N_ELEMENTS(values); i++)
        gtk_label_set_text(GTK_LABEL(sd->drv_hw_values[i]), values[i]);
    gtk_widget_set_visible(sd->drv_extra_fans_key, *fans != '\0');
    gtk_widget_set_visible(sd->drv_hw_values[5], *fans != '\0');

    gtk_label_set_text(GTK_LABEL(sd->drv_guidance_lbl), d->guidance);
    gtk_label_set_text(GTK_LABEL(sd->drv_log_lbl),
                       d->kernel_log_excerpt[0] ? d->kernel_log_excerpt : "No recent PNSense Driver or acer_wmi kernel messages.");

    gboolean can_act = d->helper_available && !sd->busy && d->is_acer_hardware;
    gboolean has_src = d->source_dir[0] != '\0';

    gtk_widget_set_visible(sd->btn_install, !d->module_loaded && !d->module_installed);
    gtk_widget_set_visible(sd->btn_load, d->module_installed && !d->module_loaded);
    gtk_widget_set_visible(sd->btn_uninstall, d->module_loaded || d->module_installed || d->dkms_registered);

    gtk_widget_set_sensitive(sd->btn_install, can_act && has_src && !d->module_loaded);
    gtk_widget_set_sensitive(sd->btn_repair, can_act && has_src);
    gtk_widget_set_sensitive(sd->btn_load, can_act && d->module_installed && !d->module_loaded);
    gtk_widget_set_sensitive(sd->btn_uninstall, can_act && (d->module_loaded || d->module_installed || d->dkms_registered));
    gtk_widget_set_sensitive(sd->btn_refresh_drv, !sd->busy);
}

static void diag_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)task_data;
    (void)cancellable;
    DriverDiagnostics *d = g_new0(DriverDiagnostics, 1);
    driver_diagnose(d);
    power_hold_diagnose(d->power_summary, sizeof(d->power_summary));
    g_task_return_pointer(task, d, g_free);
}

static void diag_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    SettingsDrawer *sd = data;
    DriverDiagnostics *d = g_task_propagate_pointer(G_TASK(res), NULL);
    if (d) {
        if (!sd->destroyed) {
            sd->diag = *d;
            update_driver_ui(sd);
        }
        g_free(d);
    }
    sd_unref(sd);
}

static void refresh_diagnostics_async(SettingsDrawer *sd) {
    GTask *task = g_task_new(NULL, NULL, diag_done, sd_ref(sd));
    g_task_run_in_thread(task, diag_thread);
    g_object_unref(task);
}

typedef struct {
    SettingsDrawer *sd;
    DriverAction action;
    DriverDiagnostics diag_copy;
    char *output;
} DriverJob;

static void driver_action_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    DriverJob *job = task_data;
    GError *err = NULL;
    if (driver_run_action(job->action, &job->diag_copy, &job->output, &err))
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, err);
}

static void driver_action_done(GObject *source, GAsyncResult *res, gpointer data) {
    (void)source;
    DriverJob *job = data;
    SettingsDrawer *sd = job->sd;
    GError *err = NULL;
    gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);

    if (!sd->destroyed) {
        sd->busy = FALSE;
        if (ok) {
            emit_toast(sd, "Driver operation completed");
        } else {
            emit_toast(sd, err ? err->message : "Driver operation failed or cancelled.");
        }
        sd->hw_built = FALSE;
        refresh_diagnostics_async(sd);
        notify_parent_changed(sd);
    }
    g_clear_error(&err);
    g_free(job->output);
    sd_unref(sd);
    g_free(job);
}

typedef struct {
    SettingsDrawer *sd;
    DriverAction action;
    GtkWidget *dialog;
} ConfirmDriverData;

static void on_driver_confirm_proceed(GtkButton *btn, gpointer data) {
    (void)btn;
    ConfirmDriverData *cd = data;
    SettingsDrawer *sd = cd->sd;
    DriverAction act = cd->action;
    gtk_window_destroy(GTK_WINDOW(cd->dialog));

    sd->busy = TRUE;
    update_driver_ui(sd);
    emit_toast(sd, "Waiting for Polkit authorization…");

    DriverJob *job = g_new0(DriverJob, 1);
    job->sd = sd_ref(sd);
    job->action = act;
    job->diag_copy = sd->diag;

    GTask *task = g_task_new(NULL, NULL, driver_action_done, job);
    g_task_set_task_data(task, job, NULL);
    g_task_run_in_thread(task, driver_action_thread);
    g_object_unref(task);
}

static void on_driver_confirm_cancel(GtkButton *btn, gpointer data) {
    (void)btn;
    gtk_window_destroy(GTK_WINDOW(data));
}

static void prompt_driver_action(SettingsDrawer *sd, DriverAction action, const char *title) {
    GtkWidget *dlg = gtk_window_new();
    gtk_widget_add_css_class(dlg, "sense");
    gtk_window_set_title(GTK_WINDOW(dlg), title);
    gtk_window_set_transient_for(GTK_WINDOW(dlg), sd->parent_window);
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 480, 260);

    GtkWidget *root = s_box(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(root, 16);
    gtk_widget_set_margin_bottom(root, 16);
    gtk_widget_set_margin_start(root, 16);
    gtk_widget_set_margin_end(root, 16);
    gtk_window_set_child(GTK_WINDOW(dlg), root);

    s_add(root, s_label("Authorize system operation", "section"));
    g_autofree char *desc = driver_describe_action(action, &sd->diag);
    GtkWidget *lbl = s_label(desc, "subtle");
    gtk_label_set_wrap(GTK_LABEL(lbl), TRUE);
    s_add(root, lbl);

    GtkWidget *btns = s_box(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cancel = s_button("Cancel", NULL);
    GtkWidget *proceed = s_button("Authorize & continue", "action");
    gtk_widget_set_hexpand(cancel, TRUE);
    gtk_widget_set_hexpand(proceed, TRUE);
    s_add(btns, cancel);
    s_add(btns, proceed);
    s_add(root, btns);

    ConfirmDriverData *cd = g_new0(ConfirmDriverData, 1);
    cd->sd = sd;
    cd->action = action;
    cd->dialog = dlg;
    g_object_set_data_full(G_OBJECT(dlg), "drv-confirm", cd, g_free);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_driver_confirm_cancel), dlg);
    g_signal_connect(proceed, "clicked", G_CALLBACK(on_driver_confirm_proceed), cd);
    gtk_window_present(GTK_WINDOW(dlg));
}

static void on_btn_install(GtkButton *b, gpointer data) {
    (void)b;
    prompt_driver_action(data, DRIVER_ACTION_INSTALL, "Install PNSense Driver");
}

static void on_btn_repair(GtkButton *b, gpointer data) {
    (void)b;
    prompt_driver_action(data, DRIVER_ACTION_REPAIR, "Repair / rebuild PNSense Driver");
}

static void on_btn_load(GtkButton *b, gpointer data) {
    (void)b;
    prompt_driver_action(data, DRIVER_ACTION_LOAD, "Load PNSense Driver");
}

static void on_btn_uninstall(GtkButton *b, gpointer data) {
    (void)b;
    prompt_driver_action(data, DRIVER_ACTION_UNINSTALL, "Uninstall PNSense Driver");
}

static void on_btn_refresh_drv(GtkButton *b, gpointer data) {
    (void)b;
    SettingsDrawer *sd = data;
    refresh_diagnostics_async(sd);
    emit_toast(sd, "Driver diagnostics refreshed");
}

static void on_hotkey_clicked(GtkButton *b, gpointer data) {
    (void)b;
    SettingsDrawer *sd = data;
    gboolean currently_bound = driver_gnome_hotkey_is_bound();
    GError *err = NULL;
    gboolean ok = driver_gnome_hotkey_set_bound(!currently_bound, &err);
    if (ok) {
        gboolean now_bound = !currently_bound;
        gtk_button_set_label(GTK_BUTTON(sd->btn_hotkey),
                             now_bound ? "Unbind NitroSense key" : "Bind NitroSense key");
        if (now_bound)
            gtk_widget_add_css_class(sd->btn_hotkey, "on");
        else
            gtk_widget_remove_css_class(sd->btn_hotkey, "on");
        emit_toast(sd, now_bound ? "NitroSense key bound to PNSense" : "NitroSense key unbound");
    } else {
        emit_toast(sd, err ? err->message : "Failed to update shortcut.");
    }
    g_clear_error(&err);
}

static void on_close_clicked(GtkButton *b, gpointer data) {
    (void)b;
    settings_drawer_close(data);
}

/* --- Build tabs --- */

static GtkWidget *build_rgb_tab(SettingsDrawer *sd) {
    sd->rgb_box = s_box(GTK_ORIENTATION_VERTICAL, 12);

    /* Unavailable summary */
    sd->rgb_empty_box = s_box(GTK_ORIENTATION_VERTICAL, 8);
    sd->rgb_empty_title = s_label("This keyboard has no RGB zones", "device");
    gtk_label_set_wrap(GTK_LABEL(sd->rgb_empty_title), TRUE);
    sd->rgb_empty_desc = s_label("", "subtle");
    gtk_label_set_wrap(GTK_LABEL(sd->rgb_empty_desc), TRUE);
    s_add(sd->rgb_empty_box, sd->rgb_empty_title);
    s_add(sd->rgb_empty_box, sd->rgb_empty_desc);
    s_add(sd->rgb_box, sd->rgb_empty_box);

    /* Full 4-zone controls (shown only when hardware exposes four_zoned_kb) */
    GtkWidget *box = s_box(GTK_ORIENTATION_VERTICAL, 8);
    sd->rgb_controls_box = box;
    GtkWidget *brightness = s_box(GTK_ORIENTATION_HORIZONTAL, 8);
    s_add(brightness, s_label("Brightness", "subtle"));
    sd->rgb_bright = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,0,100,1);
    gtk_widget_add_css_class(sd->rgb_bright,"os-scale");
    gtk_widget_set_hexpand(sd->rgb_bright,TRUE);
    gtk_scale_set_draw_value(GTK_SCALE(sd->rgb_bright),TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(sd->rgb_bright),GTK_POS_RIGHT);
    s_add(brightness,sd->rgb_bright);
    s_add(box,brightness);
    sd->keyboard = gtk_drawing_area_new();
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(sd->keyboard),116);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(sd->keyboard),draw_keyboard,sd,NULL);
    g_signal_connect_swapped(sd->rgb_bright,"value-changed",G_CALLBACK(gtk_widget_queue_draw),sd->keyboard);
    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect(click,"pressed",G_CALLBACK(keyboard_pressed),sd);
    gtk_widget_add_controller(sd->keyboard,GTK_EVENT_CONTROLLER(click));
    s_add(box,sd->keyboard);
    GtkWidget *zones = s_box(GTK_ORIENTATION_HORIZONTAL,4);
    gtk_box_set_homogeneous(GTK_BOX(zones),TRUE);
    const char *labels[] = {"All","Zone 1","Zone 2","Zone 3","Zone 4"};
    for (int i=0; i<=4; i++) {
        GtkWidget *button = gtk_toggle_button_new_with_label(labels[i]);
        sd->zone_buttons[i] = button;
        if (i) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(button),GTK_TOGGLE_BUTTON(sd->zone_buttons[0]));
        gtk_widget_add_css_class(button,"os-segment");
        g_signal_connect(button,"toggled",G_CALLBACK(select_zone),sd);
        s_add(zones,button);
    }
    s_add(box,zones);
    GtkWidget *colors = s_box(GTK_ORIENTATION_HORIZONTAL,16);
    sd->wheel = gtk_drawing_area_new();
    gtk_widget_set_size_request(sd->wheel,134,134);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(sd->wheel),draw_wheel,sd,NULL);
    GtkGesture *drag = gtk_gesture_drag_new();
    g_signal_connect(drag,"drag-begin",G_CALLBACK(start_color),sd);
    g_signal_connect(drag,"drag-update",G_CALLBACK(pick_color),sd);
    gtk_widget_add_controller(sd->wheel,GTK_EVENT_CONTROLLER(drag));
    s_add(colors,sd->wheel);
    GtkWidget *channels = s_box(GTK_ORIENTATION_VERTICAL,6);
    gtk_widget_set_hexpand(channels,TRUE);
    gtk_widget_set_valign(channels,GTK_ALIGN_CENTER);
    GtkWidget **fields[] = {&sd->rgb_r,&sd->rgb_g,&sd->rgb_b};
    const char *names[] = {"Red","Green","Blue"};
    for (int i=0;i<3;i++) {
        GtkWidget *row = s_box(GTK_ORIENTATION_HORIZONTAL,6);
        GtkWidget *label = s_label(names[i],"subtle");
        gtk_widget_set_hexpand(label,TRUE);
        s_add(row,label);
        *fields[i] = gtk_spin_button_new_with_range(0,255,1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(*fields[i]),GTK_ACCESSIBLE_PROPERTY_LABEL,names[i],-1);
        g_signal_connect(*fields[i],"value-changed",G_CALLBACK(edit_color),sd);
        s_add(row,*fields[i]);
        s_add(channels,row);
    }
    s_add(colors,channels);
    s_add(box,colors);
    sd->effects = s_box(GTK_ORIENTATION_VERTICAL,6);
    s_add(sd->effects,s_label("Lighting effect","section"));
    const char *modes[] = {"Static", "Breathing", "Neon", "Wave", "Shifting", "Zoom", "Meteor", "Twinkling", NULL};
    const char *dirs[] = {"Right to left", "Left to right", NULL};

    GtkWidget *r1 = s_box(GTK_ORIENTATION_HORIZONTAL, 8);
    sd->rgb_mode = gtk_drop_down_new_from_strings(modes);
    gtk_widget_set_hexpand(sd->rgb_mode, TRUE);
    sd->rgb_dir = gtk_drop_down_new_from_strings(dirs);
    gtk_widget_set_hexpand(sd->rgb_dir, TRUE);
    s_add(r1, sd->rgb_mode);
    s_add(r1, sd->rgb_dir);
    s_add(sd->effects, r1);
    GtkWidget *speed = s_box(GTK_ORIENTATION_HORIZONTAL,8);
    s_add(speed,s_label("Speed","subtle"));
    sd->rgb_speed = gtk_spin_button_new_with_range(0,9,1);
    gtk_widget_set_hexpand(sd->rgb_speed,TRUE);
    gtk_widget_set_halign(sd->rgb_speed,GTK_ALIGN_END);
    s_add(speed,sd->rgb_speed);
    s_add(sd->effects,speed);
    g_signal_connect(sd->rgb_mode, "notify::selected", G_CALLBACK(update_effect_controls), sd);
    update_effect_controls(G_OBJECT(sd->rgb_mode), NULL, sd);
    s_add(box,sd->effects);
    sd->rgb_apply_fx = s_button("Apply effect", "action");
    g_signal_connect(sd->rgb_apply_fx, "clicked", G_CALLBACK(on_rgb_fx_apply), sd);
    s_add(box,sd->rgb_apply_fx);
    s_add(sd->rgb_box, sd->rgb_controls_box);
    return sd->rgb_box;
}

static GtkWidget *build_driver_tab(SettingsDrawer *sd) {
    GtkWidget *root = s_box(GTK_ORIENTATION_VERTICAL, 10);

    GtkWidget *status = s_box(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(status, "driver-card");
    s_add(root, status);
    sd->drv_state_lbl = s_label("Inspecting driver state…", "driver-state");
    gtk_label_set_wrap(GTK_LABEL(sd->drv_state_lbl), TRUE);
    s_add(status, sd->drv_state_lbl);

    sd->drv_summary_lbl = s_label("", NULL);
    gtk_label_set_wrap(GTK_LABEL(sd->drv_summary_lbl), TRUE);
    s_add(status, sd->drv_summary_lbl);

    sd->drv_details_lbl = s_label("", "subtle");
    gtk_label_set_wrap(GTK_LABEL(sd->drv_details_lbl), TRUE);
    gtk_label_set_selectable(GTK_LABEL(sd->drv_details_lbl), TRUE);
    s_add(status, sd->drv_details_lbl);

    sd->drv_guidance_lbl = s_label("", "subtle");
    gtk_label_set_wrap(GTK_LABEL(sd->drv_guidance_lbl), TRUE);
    s_add(status, sd->drv_guidance_lbl);

    GtkWidget *power = s_box(GTK_ORIENTATION_VERTICAL, 5);
    gtk_widget_add_css_class(power, "driver-card");
    s_add(root, power);
    s_add(power, s_label("Power profiles", "section-title"));
    sd->drv_power_lbl = s_label("Checking power profiles…", NULL);
    gtk_label_set_wrap(GTK_LABEL(sd->drv_power_lbl), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(sd->drv_power_lbl), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(sd->drv_power_lbl), TRUE);
    s_add(power, sd->drv_power_lbl);

    GtkWidget *hardware = s_box(GTK_ORIENTATION_VERTICAL, 7);
    gtk_widget_add_css_class(hardware, "driver-card");
    s_add(root, hardware);
    s_add(hardware, s_label("Hardware", "section-title"));
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 5);
    s_add(hardware, grid);

    const char *labels[] = {"CPU", "iGPU", "dGPU", "BIOS", "Battery", "Fans"};
    for (gsize i = 0; i < G_N_ELEMENTS(labels); i++) {
        GtkWidget *key = s_label(labels[i], "subtle");
        gtk_widget_set_valign(key, GTK_ALIGN_START);
        GtkWidget *value = s_label(i == 0 ? "Reading telemetry…" : "", NULL);
        gtk_label_set_wrap(GTK_LABEL(value), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(value), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_selectable(GTK_LABEL(value), TRUE);
        gtk_widget_set_hexpand(value, TRUE);
        gtk_grid_attach(GTK_GRID(grid), key, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), value, 1, i, 1, 1);
        sd->drv_hw_values[i] = value;
        if (i == G_N_ELEMENTS(labels) - 1) {
            sd->drv_extra_fans_key = key;
            gtk_widget_set_visible(key, FALSE);
            gtk_widget_set_visible(value, FALSE);
        }
    }

    /* Action buttons (all driver maintenance operations preserved) */
    sd->btn_install = s_button("Install driver", "action");
    sd->btn_load = s_button("Load module", "action");
    sd->btn_repair = s_button("Repair / rebuild", NULL);
    sd->btn_uninstall = s_button("Uninstall driver", NULL);
    sd->btn_refresh_drv = s_button("Refresh diagnostics", NULL);

    g_signal_connect(sd->btn_install, "clicked", G_CALLBACK(on_btn_install), sd);
    g_signal_connect(sd->btn_load, "clicked", G_CALLBACK(on_btn_load), sd);
    g_signal_connect(sd->btn_repair, "clicked", G_CALLBACK(on_btn_repair), sd);
    g_signal_connect(sd->btn_uninstall, "clicked", G_CALLBACK(on_btn_uninstall), sd);
    g_signal_connect(sd->btn_refresh_drv, "clicked", G_CALLBACK(on_btn_refresh_drv), sd);

    s_add(root, sd->btn_install);
    s_add(root, sd->btn_load);
    s_add(root, sd->btn_repair);

    GtkWidget *row_misc = s_box(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(sd->btn_uninstall, TRUE);
    gtk_widget_set_hexpand(sd->btn_refresh_drv, TRUE);
    s_add(row_misc, sd->btn_uninstall);
    s_add(row_misc, sd->btn_refresh_drv);
    s_add(root, row_misc);

    gboolean hk_supported = driver_gnome_hotkey_supported();
    gboolean hk_bound = hk_supported && driver_gnome_hotkey_is_bound();
    sd->btn_hotkey = s_button(hk_bound ? "Unbind NitroSense key" : "Bind NitroSense key", NULL);
    if (hk_bound)
        gtk_widget_add_css_class(sd->btn_hotkey, "on");
    gtk_widget_set_sensitive(sd->btn_hotkey, hk_supported);
    if (!hk_supported)
        gtk_widget_set_tooltip_text(sd->btn_hotkey, "Map XF86Launch1 to 'pnsense' in your desktop settings.");
    g_signal_connect(sd->btn_hotkey, "clicked", G_CALLBACK(on_hotkey_clicked), sd);
    s_add(root, sd->btn_hotkey);

    GtkWidget *expander = gtk_expander_new("Kernel diagnostic log");
    sd->drv_log_lbl = s_label("Checking kernel logs…", "subtle");
    gtk_label_set_wrap(GTK_LABEL(sd->drv_log_lbl), TRUE);
    gtk_label_set_selectable(GTK_LABEL(sd->drv_log_lbl), TRUE);
    gtk_expander_set_child(GTK_EXPANDER(expander), sd->drv_log_lbl);
    s_add(root, expander);

    return root;
}

/* --- Public Drawer API --- */

SettingsDrawer *settings_drawer_create(GtkWindow *parent_window,
                                       gboolean nvidia_enabled,
                                       SettingsRefreshCallback on_hardware_changed,
                                       SettingsToastCallback on_toast,
                                       SettingsCloseCallback on_closed,
                                       gpointer callback_data) {
    SettingsDrawer *sd = g_new0(SettingsDrawer, 1);
    sd->refcount = 1;
    sd->parent_window = parent_window;
    sd->nvidia_enabled = nvidia_enabled;
    sd->on_changed = on_hardware_changed;
    sd->on_toast = on_toast;
    sd->on_closed = on_closed;
    sd->callback_data = callback_data;

    sd->root_panel = s_box(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(sd->root_panel, "drawer");
    gtk_widget_set_halign(sd->root_panel, GTK_ALIGN_END);
    gtk_widget_set_vexpand(sd->root_panel, TRUE);
    gtk_widget_set_size_request(sd->root_panel, 440, -1);
    gtk_widget_set_visible(sd->root_panel, FALSE);

    GtkWidget *head = s_box(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *title = s_label("Settings", "drawer-title");
    gtk_widget_set_hexpand(title, TRUE);
    GtkWidget *close_btn = s_button("Close", NULL);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), sd);
    s_add(head, title);
    s_add(head, close_btn);
    s_add(sd->root_panel, head);

    GtkWidget *tabs = s_box(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(tabs, "segments");
    const char *tab_titles[] = {"Hardware", "Keyboard RGB", "Driver"};
    for (int i = 0; i < 3; i++) {
        sd->tab_btn[i] = gtk_toggle_button_new_with_label(tab_titles[i]);
        gtk_widget_add_css_class(sd->tab_btn[i], "os-segment");
        gtk_widget_set_hexpand(sd->tab_btn[i], TRUE);
        g_signal_connect(sd->tab_btn[i], "clicked", G_CALLBACK(on_tab_clicked), sd);
        s_add(tabs, sd->tab_btn[i]);
    }
    s_add(sd->root_panel, tabs);

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    s_add(sd->root_panel, scroll);

    sd->stack = gtk_stack_new();
    sd->hw_box = s_box(GTK_ORIENTATION_VERTICAL, 12);
    gtk_stack_add_named(GTK_STACK(sd->stack), sd->hw_box, "hardware");
    gtk_stack_add_named(GTK_STACK(sd->stack), build_rgb_tab(sd), "rgb");
    gtk_stack_add_named(GTK_STACK(sd->stack), build_driver_tab(sd), "driver");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), sd->stack);

    return sd;
}

GtkWidget *settings_drawer_widget(SettingsDrawer *sd) {
    return sd ? sd->root_panel : NULL;
}

void settings_drawer_open_tab(SettingsDrawer *sd, const SenseSample *current_sample, const char *tab_name) {
    if (!sd || sd->destroyed)
        return;
    if (current_sample)
        sd->sample = *current_sample;

    rebuild_hardware_tab(sd);
    sync_rgb_visibility(sd);

    const char *target = tab_name ? tab_name : (sd->sample.driver ? "hardware" : "driver");
    select_tab_by_name(sd, target);

    sd->open = TRUE;
    gtk_widget_set_visible(sd->root_panel, TRUE);
    trigger_slide_anim(sd->root_panel);
    refresh_diagnostics_async(sd);
}

void settings_drawer_open(SettingsDrawer *sd, const SenseSample *current_sample) {
    settings_drawer_open_tab(sd, current_sample, NULL);
}

void settings_drawer_update_sample(SettingsDrawer *sd, const SenseSample *current_sample) {
    if (!sd || sd->destroyed || !current_sample)
        return;
    gboolean rgb_changed = sd->sample.rgb_available != current_sample->rgb_available ||
                           sd->sample.rgb_enek5130_hid != current_sample->rgb_enek5130_hid;
    gboolean driver_changed = (sd->sample.driver != current_sample->driver);
    sd->sample = *current_sample;
    if (sd->open && (!sd->hw_built || driver_changed || rgb_changed)) {
        rebuild_hardware_tab(sd);
        sync_rgb_visibility(sd);
    }
}

void settings_drawer_close(SettingsDrawer *sd) {
    if (!sd || sd->destroyed || !sd->open)
        return;
    sd->open = FALSE;
    sd->cal_confirm_pending = FALSE;
    gtk_widget_set_visible(sd->root_panel, FALSE);
    if (sd->on_closed)
        sd->on_closed(sd->callback_data);
}

gboolean settings_drawer_is_open(SettingsDrawer *sd) {
    return sd && sd->open;
}

void settings_drawer_set_width(SettingsDrawer *sd, int window_width) {
    if (!sd || sd->destroyed || !sd->root_panel)
        return;
    gboolean full_width = window_width <= 440;
    gtk_widget_set_halign(sd->root_panel, full_width ? GTK_ALIGN_FILL : GTK_ALIGN_END);
    gtk_widget_set_size_request(sd->root_panel, full_width ? -1 : 440, -1);
}

void settings_drawer_destroy(SettingsDrawer *sd) {
    if (!sd)
        return;
    sd->destroyed = TRUE;
    sd_unref(sd);
}
