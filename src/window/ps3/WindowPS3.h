//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef WINDOW_PS3_H
#define WINDOW_PS3_H

#pragma once

#include "window/Window.h"
#include <sysutil/sysutil.h>

class CWindowPS3 : public IWindow
{
public:
	CWindowPS3();
	virtual ~CWindowPS3() GCMGL_OVERRIDE;

	virtual bool Init(const WindowConfig_t& windowConfig) GCMGL_OVERRIDE;
	virtual void Shutdown() GCMGL_OVERRIDE;

	virtual void PollEvents() GCMGL_OVERRIDE;
	virtual void MakeContextCurrent() GCMGL_OVERRIDE;
	virtual bool ShouldClose() GCMGL_OVERRIDE;
	virtual void* GetNativeHandle() GCMGL_OVERRIDE;
	virtual void GetSize(uint32& width, uint32& height) const GCMGL_OVERRIDE;
	virtual void GetFramebufferSize(
		uint32& width,
		uint32& height) const GCMGL_OVERRIDE;
	virtual void SetVSync(bool isEnabled) GCMGL_OVERRIDE;
	virtual void SetTripleBuffering(bool isEnabled) GCMGL_OVERRIDE;
	virtual void SetFullscreen(bool isFullscreen) GCMGL_OVERRIDE;
	virtual bool IsFullscreen() const GCMGL_OVERRIDE;
	virtual bool IsFocused() const GCMGL_OVERRIDE;
	virtual void WaitEvents(float64 timeoutSeconds) GCMGL_OVERRIDE;
	virtual void RequestClose() GCMGL_OVERRIDE;
private:
	bool m_IsRunning;
	uint32 m_Width;
	uint32 m_Height;

	static void SysutilExitCallback(
		u64 status,
		u64 param,
		void* pUserData);
};

void DestroyWindowInstance(IWindow* pWindow);

#endif // WINDOW_PS3_H