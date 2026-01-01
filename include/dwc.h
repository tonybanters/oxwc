#ifndef DWC_H
#define DWC_H

#include "types.h"

bool server_init(dwc_server *server, const char *config_path);
void server_run(dwc_server *server, const char *startup_cmd);
void server_cleanup(dwc_server *server);

extern dwc_server *g_server;

#endif
