#ifndef FLY_GUI_ICON_H
#define FLY_GUI_ICON_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

/* Render the crisp procedural fly app icon (squircle + wings spark) into an RGBA8 buffer. */
void fly_icon_render_rgba(uint8_t *rgba_out, uint32_t size);

/* Apply the icon to the SDL window / macOS Dock (replaces generic "exec" icon). */
bool fly_icon_apply_window(SDL_Window *window);

/* Write icon as binary PPM (P6) for generating fly.icns via sips/iconutil in `make app`. */
bool fly_icon_write_ppm(const char *path, uint32_t size);

#endif /* FLY_GUI_ICON_H */
