// A WCLAP can't load libraries: MTS-ESP and others that look for one at run time find nothing.
#include <stddef.h>

void *dlopen(const char *name, int flags) { (void)name; (void)flags; return NULL; }
void *dlsym(void *handle, const char *name) { (void)handle; (void)name; return NULL; }
int dlclose(void *handle) { (void)handle; return 0; }
char *dlerror(void) { return "WCLAP modules can't load libraries"; }
