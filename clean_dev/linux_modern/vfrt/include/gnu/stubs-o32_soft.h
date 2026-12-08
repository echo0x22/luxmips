/* vfrt: the SCPU is built -msoft-float against the hard-float glibc headers (never linked):
 * glibc wants this file to exist; it only lists unimplemented functions. */
#include <gnu/stubs-o32_hard.h>
