#ifndef DWC_H
#define DWC_H

#include "types.h"

bool server_init(dwc_server *server, const char *config_path);
void server_run(dwc_server *server, const char *startup_cmd);
void server_cleanup(dwc_server *server);
bool server_dispatch(
        dwc_server *server,
        dwc_action action,
        int32_t int_arg,
        const char *str_arg
    );
dwc_layout server_current_layout(dwc_server *server);

dwc_toplevel *toplevel_create(dwc_server *server, owl_window *window);
void toplevel_destroy(dwc_toplevel *toplevel);
void toplevel_focus(dwc_toplevel *toplevel);
dwc_toplevel *toplevel_at(dwc_server *server, int x, int y);

void arrange(dwc_server *server);

void begin_interactive(dwc_toplevel *toplevel, dwc_cursor_mode mode, uint32_t edges);
void reset_cursor_mode(dwc_server *server);
void process_cursor_move(dwc_server *server, int x, int y);
void process_cursor_resize(dwc_server *server, int x, int y);

extern dwc_server *g_server;

#endif
