/* Runs the engine from a shell, for tests. SPDX-License-Identifier: GPL-2.0-or-later */
#include <dlfcn.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    void *lib = dlopen("liblightemu-qemu.so", RTLD_NOW);
    int (*run)(int, char **) = lib ? (int (*)(int, char **))dlsym(lib, "lightemu_run") : NULL;

    if (!run) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    return run(argc, argv);
}
