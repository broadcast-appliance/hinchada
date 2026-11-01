/* ============================================================================
 * cmake/glibc_compat.c — que el binario de Linux ande con glibc 2.35 (Ubuntu 22.04)
 *
 * Compilando en una distro con glibc 2.38 o más (Ubuntu 24.04), los headers
 * redirigen strtol/strtoll/… de C++ (que define _GNU_SOURCE) a __isoc23_strtol…,
 * que no existen antes de 2.38: el binario no arrancaría en Debian 12 ni en
 * Ubuntu 22.04. Acá se definen llamando a las de siempre; este archivo es C sin
 * _GNU_SOURCE, así que sus llamadas NO se redirigen. (libwebrtc de Shiguredo ya
 * pide glibc 2.35: ese es el piso.)
 * ============================================================================ */
#include <stdlib.h>

long __isoc23_strtol(const char* s, char** fin, int base) { return strtol(s, fin, base); }
long long __isoc23_strtoll(const char* s, char** fin, int base) { return strtoll(s, fin, base); }
unsigned long __isoc23_strtoul(const char* s, char** fin, int base) { return strtoul(s, fin, base); }
unsigned long long __isoc23_strtoull(const char* s, char** fin, int base) { return strtoull(s, fin, base); }
