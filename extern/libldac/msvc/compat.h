/* MSVC does not support the unused-parameter attribute in this upstream C source. */
#ifdef _MSC_VER
#ifndef __attribute__
#define __attribute__(attributes)
#endif
#endif
