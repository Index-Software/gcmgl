//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef GCMGL_DBG_H
#define GCMGL_DBG_H

#pragma once

#include "platform.h"
#include <stdio.h>
#include <stdlib.h>

struct LogLevel_t
{
	enum Enum
	{
		Message,
		Warning,
		Error
	};
};

typedef void (*LogCallback_t)(LogLevel_t::Enum level, const char* pText);

void SetLogCallback(LogCallback_t pCallback);

#if defined(__GNUC__) || defined(__clang__)
void Msg(const char* pFormat, ...) __attribute__((format(printf, 1, 2)));
void Warning(const char* pFormat, ...) __attribute__((format(printf, 1, 2)));
void Error(const char* pFormat, ...) __attribute__((format(printf, 1, 2)));
#else // defined(__GNUC__) || defined(__clang__)
void Msg(const char* pFormat, ...);
void Warning(const char* pFormat, ...);
void Error(const char* pFormat, ...);
#endif // defined(__GNUC__) || defined(__clang__)

#define WARNING_ONCE_JOIN(a, b) a##b
#define WARNING_ONCE_JOIN2(a, b) WARNING_ONCE_JOIN(a, b)
#define WarningOnce(...) \
	do { \
		static bool WARNING_ONCE_JOIN2(s_warned, __LINE__) = false; \
		if (!WARNING_ONCE_JOIN2(s_warned, __LINE__)) \
		{ \
			WARNING_ONCE_JOIN2(s_warned, __LINE__) = true; \
			Warning(__VA_ARGS__); \
		} \
	} while (0)

// Assert
#ifndef NDEBUG

	#define Assert(x) \
		do { \
			if (!(x)) { \
				Error("[Assert] %s, line %d: %s\n", \
					__FILE__, __LINE__, #x); \
				fflush(stdout); \
			} \
		} while (0)

	#define AssertMsg(x, msg) \
		do { \
			if (!(x)) { \
				Error("[Assert] %s, line %d: %s - %s\n", \
					__FILE__, __LINE__, #x, msg); \
				fflush(stdout); \
			} \
		} while (0)

	#define AssertFatal(x) \
		do { \
			if (!(x)) { \
				Error("[AssertFatal] %s, line %d: %s\n", \
					__FILE__, __LINE__, #x); \
				fflush(stdout); \
				abort(); \
			} \
		} while (0)

#else // !NDEBUG
	#define Assert(x) do { } while (0)
	#define AssertMsg(x, msg) do { } while (0)
	#define AssertFatal(x) do { if (!(x)) abort(); } while (0)
#endif // NDEBUG

#ifndef NDEBUG
	#define DebugMsg(...) Msg(__VA_ARGS__)
#else // !NDEBUG
	#define DebugMsg(...) do { } while (0)
#endif // NDEBUG

#endif // GCMGL_DBG_H