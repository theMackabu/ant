#pragma once

#include "vfs_bundle.h"

void Ant_SelfStart_TakeEnv(char *run_key, size_t size);
char **Ant_SelfStart_ChildEnv(char **env);

bool Ant_SelfStart_EnterMain(const char *exe_path);
const ant_bundle_module_t *Ant_SelfStart_TakeEntry(const ant_bundle_t *bundle, int *argc, char ***argv);
