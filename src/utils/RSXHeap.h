//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef RSX_HEAP_H
#define RSX_HEAP_H

#pragma once

#include "platform.h"
#include <rsx/rsx.h>

struct RSXAllocation_t
{
	void* m_pPtr;
	uint32 m_Offset;
	uint32 m_Metadata;

	RSXAllocation_t() :
		m_pPtr(GCMGL_NULL),
		m_Offset(0xffffffff),
		m_Metadata(0xffffffff)
	{
	}
};

struct RSXHeapLocation_t
{
	enum Enum
	{
		Local,
		Main
	};
};

class CRSXHeap
{
public:
	CRSXHeap() :
		m_pBase(GCMGL_NULL),
		m_pAllocator(GCMGL_NULL),
		m_BaseRSXOffset(0),
		m_Size(0),
		m_Location(RSXHeapLocation_t::Local)
	{
	}

	bool Init(
		uint32 size,
		RSXHeapLocation_t::Enum location = RSXHeapLocation_t::Local);
	void Shutdown();
	uint32 GetSize() const;
	uint32 GetUsedSize() const;
	uint32 GetLargestFreeSize() const;

	RSXAllocation_t Alloc(uint32 size, uint32 alignment);
	void Free(RSXAllocation_t rsxAllocation);
private:
	bool InitMemory(uint32 size);
	void FreeMemory();

	void* m_pBase;
	void* m_pAllocator;
	uint32 m_BaseRSXOffset;
	uint32 m_Size;
	RSXHeapLocation_t::Enum m_Location;
};

#endif // RSX_HEAP_H