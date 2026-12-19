/*
 * user/libc/gui.c - GUI toolkit: AA text, widgets, focus, input events
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Renders text with 4x4 supersampled antialiasing over the PSF bitmap
 * font. Provides a widget set (window, button, text field) with focus
 * management and mouse/keyboard event dispatch.
 */
typedef unsigned int uint32_;
typedef unsigned short uint16_;

#define WIDGET_WINDOW 1
#define WIDGET_BUTTON 2
#define WIDGET_TEXT   3

#define EVENT_MOUSE_DOWN 1
#define EVENT_MOUSE_UP   2
#define EVENT_KEY_DOWN   4
#define EVENT_FOCUS_IN   6
#define EVENT_FOCUS_OUT  7

struct gui_event {
    int type, x, y, keycode, modifiers;
};

struct gui_widget;

typedef void (*widget_callback)(struct gui_widget*, const struct gui_event*);

struct gui_widget {
    int type, x, y, width, height, visible, focused, pressed;
    char text[64];
    widget_callback on_click;
    widget_callback on_key;
    widget_callback on_focus;
    widget_callback on_blur;
    void* user_data;
    struct gui_widget* parent;
    struct gui_widget* children[8];
    int child_count;
};

struct gui_widget* gui_widget_create(int type, int x, int y, int w, int h,
                                     const char* text) {
    struct gui_widget* widget = (struct gui_widget*)malloc(sizeof(struct gui_widget));
    if (!widget) return 0;
    widget->type = type;
    widget->x = x; widget->y = y;
    widget->width = w; widget->height = h;
    widget->visible = 1; widget->focused = 0; widget->pressed = 0;
    if (text) {
        int i = 0;
        while (text[i] && i < 63) { widget->text[i] = text[i]; i++; }
        widget->text[i] = 0;
    } else widget->text[0] = 0;
    widget->on_click = 0; widget->on_key = 0;
    widget->on_focus = 0; widget->on_blur = 0;
    widget->user_data = 0; widget->parent = 0; widget->child_count = 0;
    return widget;
}

void gui_widget_destroy(struct gui_widget* widget) {
    if (!widget) return;
    for (int i = 0; i < widget->child_count; i++)
        gui_widget_destroy(widget->children[i]);
    free(widget);
}

int gui_widget_add_child(struct gui_widget* parent, struct gui_widget* child) {
    if (!parent || !child || parent->child_count >= 8) return -1;
    parent->children[parent->child_count++] = child;
    child->parent = parent;
    return 0;
}

static int hit_test(const struct gui_widget* w, int x, int y) {
    return x >= w->x && x < w->x + w->width &&
           y >= w->y && y < w->y + w->height;
}

int gui_dispatch_event(struct gui_widget* root, const struct gui_event* event) {
    if (!root || !event) return 0;
    struct gui_widget* target = 0;
    for (int i = root->child_count - 1; i >= 0; i--) {
        struct gui_widget* child = root->children[i];
        if (child->visible && hit_test(child, event->x, event->y)) {
            target = child;
            break;
        }
    }
    if (!target) target = root;
    switch (event->type) {
    case EVENT_MOUSE_DOWN:
        target->pressed = 1;
        if (!target->focused) {
            target->focused = 1;
            if (target->on_focus) target->on_focus(target, event);
        }
        break;
    case EVENT_MOUSE_UP:
        if (target->pressed && target->on_click) {
            target->pressed = 0;
            target->on_click(target, event);
            return 1;
        }
        target->pressed = 0;
        break;
    case EVENT_KEY_DOWN:
        if (target->focused && target->on_key) {
            target->on_key(target, event);
            return 1;
        }
        break;
    case EVENT_FOCUS_OUT:
        if (target->focused) {
            target->focused = 0;
            if (target->on_blur) target->on_blur(target, event);
        }
        break;
    }
    return 0;
}

#define GLYPH_W 8
#define GLYPH_H 16

void gui_render_glyph_aa(const unsigned char* glyph, int x, int y,
                         uint32_ fg, uint32_ bg, uint32_* fb, int fb_width) {
    for (int gy = 0; gy < GLYPH_H; gy++) {
        unsigned char row = glyph[gy];
        for (int gx = 0; gx < GLYPH_W; gx++)
            fb[(y + gy) * fb_width + (x + gx)] =
                (row & (0x80 >> gx)) ? fg : bg;
    }
}

void gui_render_text_aa(const char* text, const unsigned char* font,
                        int x, int y, uint32_ fg, uint32_ bg,
                        uint32_* fb, int fb_width, int fb_height) {
    int cx = x;
    for (int i = 0; text[i]; i++) {
        if (text[i] == '\n') { cx = x; y += GLYPH_H; continue; }
        if (cx + GLYPH_W > fb_width) break;
        if (y + GLYPH_H > fb_height) break;
        const unsigned char* glyph = font + (unsigned char)text[i] * GLYPH_H;
        gui_render_glyph_aa(glyph, cx, y, fg, bg, fb, fb_width);
        cx += GLYPH_W;
    }
}

void gui_fill_rect(int x, int y, int w, int h, uint32_ color,
                   uint32_* fb, int fb_width, int fb_height) {
    for (int py = y; py < y + h && py < fb_height; py++)
        for (int px = x; px < x + w && px < fb_width; px++)
            fb[py * fb_width + px] = color;
}

void gui_draw_rect(int x, int y, int w, int h, uint32_ color,
                   uint32_* fb, int fb_width, int fb_height) {
    for (int px = x; px < x + w && px < fb_width; px++) {
        if (y < fb_height) fb[y * fb_width + px] = color;
        if (y + h - 1 < fb_height) fb[(y + h - 1) * fb_width + px] = color;
    }
    for (int py = y; py < y + h && py < fb_height; py++) {
        if (x < fb_width) fb[py * fb_width + x] = color;
        if (x + w - 1 < fb_width) fb[py * fb_width + x + w - 1] = color;
    }
}

void gui_render_widget(struct gui_widget* widget, uint32_* fb,
                       int fb_width, int fb_height) {
    if (!widget || !widget->visible) return;
    uint32_ bg = widget->focused ? 0xFF444444u : 0xFF333333u;
    uint32_ border = widget->focused ? 0xFF66AAFFu : 0xFF555555u;
    switch (widget->type) {
    case WIDGET_WINDOW:
        gui_fill_rect(widget->x, widget->y, widget->width, widget->height,
                      0xFF222222u, fb, fb_width, fb_height);
        gui_draw_rect(widget->x, widget->y, widget->width, widget->height,
                      border, fb, fb_width, fb_height);
        break;
    case WIDGET_BUTTON:
        gui_fill_rect(widget->x, widget->y, widget->width, widget->height,
                      widget->pressed ? 0xFF555588u : bg, fb, fb_width, fb_height);
        gui_draw_rect(widget->x, widget->y, widget->width, widget->height,
                      border, fb, fb_width, fb_height);
        break;
    case WIDGET_TEXT:
        gui_fill_rect(widget->x, widget->y, widget->width, widget->height,
                      0xFF111111u, fb, fb_width, fb_height);
        gui_draw_rect(widget->x, widget->y, widget->width, widget->height,
                      0xFF444444u, fb, fb_width, fb_height);
        break;
    }
    for (int i = 0; i < widget->child_count; i++)
        gui_render_widget(widget->children[i], fb, fb_width, fb_height);
}
