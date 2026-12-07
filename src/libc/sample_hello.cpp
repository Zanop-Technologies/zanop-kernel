// Sample Zanop user program: exercises the libc and the ELF loader.
// Built by `make user-programs`; the binary lands in user-programs/hello
// and can be run from the shell with `run hello`.
#include "libc.h"

// crt0.asm calls the C symbol `main`.
extern "C" int main(int argc, char** argv) {
    printf("hello from ring 3, argc=%d\n", argc);
    for (int i = 0; i < argc; ++i)
        printf("argv[%d] = %s\n", i, argv[i]);

    printf("pid = %d\n", getpid());

    // Heap: brk()-backed malloc.
    char* buf = static_cast<char*>(malloc(64));
    if (!buf) {
        printf("malloc failed\n");
        return 1;
    }
    for (int i = 0; i < 8; ++i) buf[i] = static_cast<char>('a' + i);
    buf[8] = '\0';
    printf("malloc: %s\n", buf);
    free(buf);

    // String functions.
    char msg[16];
    strcpy(msg, "zanop");
    printf("strcpy: %s (len %u)\n", msg, static_cast<unsigned>(strlen(msg)));

    if (strcmp(msg, "zanop") == 0) printf("strcmp works\n");

    return 0;
}
