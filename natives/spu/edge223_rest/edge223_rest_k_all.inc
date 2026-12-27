#include "edge223_rest_k_5740.inc"
#if EDGE_REST_HAVE_LEAN
/* the same text a second time with K_LEAN 1: the lean driver; its unused entry label is the one the first copy already reports */
#undef K_LEAN
#define K_LEAN 1
#define k_5740 k_5740_lean
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-label"
#include "edge223_rest_k_5740.inc"
#pragma GCC diagnostic pop
#undef k_5740
#undef K_LEAN
#define K_LEAN 0
#define K_LEAN_OF_5740 k_5740_lean
#else
#define K_LEAN_OF_5740 NULL
#endif
#include "edge223_rest_k_4DF8.inc"
#define K_LEAN_OF_4DF8 NULL
