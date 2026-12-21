#include <float.h>
#include <inttypes.h>
#include <locale.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

static _Thread_local int tls_value = 40;

static void exit_hook(void)
{
    puts("musl atexit ok");
}

static int fail(const char *message)
{
    fprintf(stderr, "musl smoke: %s\n", message);
    return 1;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc < 1)
        return fail("startup arguments");
    if (tls_value++ != 40 || tls_value != 41)
        return fail("thread-local storage");
    if (atexit(exit_hook) != 0)
        return fail("atexit registration");
    puts("musl startup/TLS ok");

    char *text = malloc(8);
    if (!text)
        return fail("malloc");
    strcpy(text, "zanop");
    text = realloc(text, 32);
    if (!text || strcmp(text, "zanop"))
        return fail("realloc/string");

    const size_t large_size = 1u << 20;
    unsigned char *large = malloc(large_size);
    if (!large)
        return fail("large mmap allocation");
    large[0] = 0x5a;
    large[large_size - 1] = 0xa5;
    if (large[0] != 0x5a || large[large_size - 1] != 0xa5)
        return fail("large mmap access");
    free(large);

    char *zeroed = calloc(4, 1);
    if (!zeroed || zeroed[0] || zeroed[3])
        return fail("calloc");
    free(zeroed);

    char formatted[64];
    volatile double square = 81.0;
    if (snprintf(formatted, sizeof formatted, "%s:%" PRIuMAX ":%.2f",
                 text, (uintmax_t)42, sqrt(square)) != 13 ||
        strcmp(formatted, "zanop:42:9.00"))
        return fail("formatted I/O/math");

    int parsed = 0;
    if (sscanf("17", "%d", &parsed) != 1 || parsed != 17)
        return fail("formatted input");

    if (!setlocale(LC_ALL, "C") || strcmp(localeconv()->decimal_point, "."))
        return fail("locale");

    wchar_t wide[8];
    if (mbstowcs(wide, "zanop", 8) != 5 || wcslen(wide) != 5)
        return fail("wide characters");

    struct tm calendar = {
        .tm_sec = 0, .tm_min = 0, .tm_hour = 0,
        .tm_mday = 1, .tm_mon = 0, .tm_year = 100
    };
    const time_t timestamp = mktime(&calendar);
    const struct tm *roundtrip = timestamp == (time_t)-1 ? NULL : localtime(&timestamp);
    if (!roundtrip || roundtrip->tm_year != 100 || roundtrip->tm_mon != 0 ||
        roundtrip->tm_mday != 1)
        return fail("calendar conversion");

    free(text);
    puts("musl C17 runtime ok");
    return 0;
}
