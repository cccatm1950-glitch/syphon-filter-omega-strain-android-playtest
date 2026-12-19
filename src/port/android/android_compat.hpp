#pragma once
#if defined(OMEGA_ANDROID) && defined(__cplusplus) && !defined(OMEGA_ANDROID_NO_COMPAT)
#include <cstdio>
#ifndef sscanf_s
#define sscanf_s std::sscanf
#endif
#endif
