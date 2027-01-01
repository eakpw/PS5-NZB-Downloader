#ifndef DM_FAVORITES_H
#define DM_FAVORITES_H

#include "json.h"

void favorites_init(const char *state_dir);
int favorites_set_json(const char *json_array, char *err, size_t errn);
void favorites_json_array(jb_t *b);

#endif /* DM_FAVORITES_H */
