#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

int run_color_slices(int argc, char **argv, const char *default_path);
bool has_bambu_project_settings(const char *path);

#ifdef __cplusplus
}
#endif
