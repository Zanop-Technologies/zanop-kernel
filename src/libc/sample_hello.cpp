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

    char formatted[32];
    const int formatted_len = snprintf(formatted, sizeof(formatted), "value=%#06x %d", 0x2a, -17);
    if (formatted_len != 16 || strcmp(formatted, "value=0x002a -17") != 0) {
        puts("snprintf formatting failed");
        return 1;
    }
    const long long min_long_long = -9223372036854775807LL - 1;
    if (snprintf(formatted, sizeof(formatted), "%lld", min_long_long) != 20 ||
        strcmp(formatted, "-9223372036854775808") != 0) {
        puts("signed integer formatting failed");
        return 1;
    }
    int counted = -1;
    if (snprintf(formatted, sizeof(formatted), "abc%n", &counted) != 3 ||
        counted != 3 || strcmp(formatted, "abc") != 0) {
        puts("formatted character count failed");
        return 1;
    }
    char truncated[5];
    if (snprintf(truncated, sizeof(truncated), "abcdef") != 6 ||
        strcmp(truncated, "abcd") != 0) {
        puts("snprintf truncation failed");
        return 1;
    }
    char* number_end = nullptr;
    if (strtol(" -0x2a!", &number_end, 0) != -42 || *number_end != '!' ||
        atoi(" 17tail") != 17 || abs(-17) != 17) {
        puts("integer conversion failed");
        return 1;
    }

    char text[16];
    strcpy(text, "zanop");
    memmove(text + 1, text, 5);
    if (memcmp(text, "zzanop", 6) != 0 || strncmp(text + 1, "zan", 3) != 0 ||
        strchr(text, 'n') != text + 3 || strrchr(text, 'z') != text + 1 ||
        strstr(text, "ano") != text + 2) {
        puts("memory/string functions failed");
        return 1;
    }
    strncpy(text, "ok", sizeof(text));
    strcat(text, "!");
    if (strcmp(text, "ok!") != 0 || strnlen(text, 2) != 2) {
        puts("string copy/concat failed");
        return 1;
    }

    void* reusable = malloc(32);
    if (!reusable) return 1;
    free(reusable);
    if (malloc(16) != reusable) {
        puts("free-list reuse failed");
        return 1;
    }
    void* adjacent_a = malloc(32);
    void* adjacent_b = malloc(32);
    if (!adjacent_a || !adjacent_b) return 1;
    free(adjacent_a);
    free(adjacent_b);
    if (malloc(80) != adjacent_a) {
        puts("free-list coalescing failed");
        return 1;
    }

    unsigned char* zeroed = static_cast<unsigned char*>(calloc(8, 1));
    if (!zeroed) return 1;
    for (int i = 0; i < 8; ++i) {
        if (zeroed[i] != 0) return 1;
    }
    free(zeroed);

    char* resized = static_cast<char*>(malloc(4));
    if (!resized) return 1;
    strcpy(resized, "abc");
    resized = static_cast<char*>(realloc(resized, 32));
    if (!resized || strcmp(resized, "abc") != 0) {
        puts("realloc failed");
        return 1;
    }
    free(resized);
    if (close(-1) != -1 || errno != EBADF) {
        puts("syscall errno translation failed");
        return 1;
    }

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
