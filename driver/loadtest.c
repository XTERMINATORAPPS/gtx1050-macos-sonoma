// loads each library given and prints the one that fails
#include <dlfcn.h>
#include <stdio.h>
int main(int n, char **v) {
    for (int i = 1; i < n; i++)
        if (!dlopen(v[i], RTLD_NOW | RTLD_LOCAL)) { printf("   %s\n", dlerror()); return 1; }
    void *h = dlopen(v[1], RTLD_NOW | RTLD_LOCAL);
    void *(*make)(void) = (void *(*)(void))dlsym(h, "LLVMContextCreate");
    void (*drop)(void *) = (void (*)(void *))dlsym(h, "LLVMContextDispose");
    if (!make || !drop) { printf("   the shader reader has no entry points\n"); return 1; }
    void *c = make(); if (!c) return 1;
    drop(c);
    return 0;
}
