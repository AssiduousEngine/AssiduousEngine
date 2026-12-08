// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// Foundation::Audio.Miniaudio - the one translation unit that compiles the miniaudio implementation,
// without its decoders (the library's MA_NO_* definitions: the engine decodes). A plain TU, not a module unit:
// vendored code stays out of the module graph entirely (GCC module hygiene) and builds
// without our -Werror expectations applying to third-party warnings suppressed below.

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#pragma clang diagnostic ignored "-Wshift-op-parentheses"
#pragma clang diagnostic ignored "-Wtautological-compare"
#endif

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
