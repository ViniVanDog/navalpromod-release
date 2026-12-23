// Forced first include for the Windows build (build.sh, TARGET=windows).
// Loads the Windows headers once, before any of our code, then takes back
// names they define as macros that our code uses as identifiers. The headers
// are guarded, so a later #include <windows.h> does not bring them back.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>  // timeBeginPeriod (winmm); it needs the two macros below
#undef near
#undef far
#undef ERROR
#undef IN
#undef OUT
#undef DELETE
#undef TRANSPARENT
#undef interface
