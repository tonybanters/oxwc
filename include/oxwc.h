#ifndef OXWC_H
#define OXWC_H

#include "types.h"

char *resolve_config_path(const char *path);
void gen_config(const char *path);
bool server_init(oxwc_server *server, const char *config_path);
void server_run(oxwc_server *server, const char *startup_cmd);
void server_cleanup(oxwc_server *server);
void server_apply_config(oxwc_server *server);
void server_notify(oxwc_server *server, const char *title, const char *body);
bool server_dispatch(
        oxwc_server *server,
        oxwc_action action,
        int32_t int_arg,
        const char *str_arg
    );
oxwc_layout server_current_layout(oxwc_server *server);
void server_broadcast_outputs(oxwc_server *server, bool force);

oxwc_toplevel *toplevel_create(oxwc_server *server, owl_window *window);
void toplevel_destroy(oxwc_toplevel *toplevel);
void toplevel_focus(oxwc_toplevel *toplevel);
oxwc_toplevel *toplevel_at(oxwc_server *server, int x, int y);

void arrange(oxwc_server *server);

bool handle_keybinding(
        oxwc_server *server,
        uint32_t keysym,
        uint32_t keysym_base,
        uint32_t modifiers
    );

void begin_interactive(oxwc_toplevel *toplevel, oxwc_cursor_mode mode, uint32_t edges);
void reset_cursor_mode(oxwc_server *server);
void process_cursor_move(oxwc_server *server, int x, int y);
void process_cursor_resize(oxwc_server *server, int x, int y);

bool ipc_init(oxwc_server *server);
void ipc_cleanup(oxwc_server *server);
void ipc_broadcast(oxwc_server *server, const char *fmt, ...);

extern oxwc_server *g_server;

#endif
