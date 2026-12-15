//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "dbg.h"
#include <stdarg.h>
#include <stdio.h>

static const int32 s_MaxMessageLength = 1024;

static LogCallback_t s_pLogCallback = GCMGL_NULL;

static void Print(
	LogLevel_t::Enum level,
	const char* pPrefix,
	const char* pFormat,
	va_list args)
{
	char message[s_MaxMessageLength];
	const int32 prefixLength =
		snprintf(message, sizeof(message), "%s", pPrefix);
	vsnprintf(
		message + prefixLength,
		sizeof(message) - prefixLength,
		pFormat,
		args);

	if (s_pLogCallback)
	{
		s_pLogCallback(level, message);
	}
	else
	{
		fputs(message, stdout);
	}
}

void SetLogCallback(LogCallback_t pCallback)
{
	s_pLogCallback = pCallback;
}

void Msg(const char* pFormat, ...)
{
	va_list args;
	va_start(args, pFormat);
	Print(LogLevel_t::Message, "", pFormat, args);
	va_end(args);
}

void Warning(const char* pFormat, ...)
{
	va_list args;
	va_start(args, pFormat);
	Print(LogLevel_t::Warning, "[WARNING] ", pFormat, args);
	va_end(args);
}

void Error(const char* pFormat, ...)
{
	va_list args;
	va_start(args, pFormat);
	Print(LogLevel_t::Error, "[ERROR] ", pFormat, args);
	va_end(args);
}