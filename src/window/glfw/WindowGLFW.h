//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef WINDOW_GLFW_H
#define WINDOW_GLFW_H

#pragma once

#include "window/Window.h"
#include <GLFW/glfw3.h>

class CWindowGLFW : public IWindow
{
public:
	CWindowGLFW();
	virtual ~CWindowGLFW() GCMGL_OVERRIDE;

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
	int32 m_WindowedRect[4];
	GLFWwindow* m_pWindow;
	bool m_IsVSync;
};

void DestroyWindowInstance(IWindow* pWindow);

#endif // WINDOW_GLFW_H