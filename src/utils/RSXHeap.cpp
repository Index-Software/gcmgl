//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "RSXHeap.h"

#include "OffsetAllocator/offsetAllocator.hpp"
#include "utils/UtlMemory.h"
#include <new>
#include <stdlib.h>
#include <rsx/gcm_sys.h>
#include <sys/memory.h>

static const uint32 NO_SPACE = 0xffffffff;
static const uint32 s_MaxAlignment = 128;

bool CRSXHeap::InitMemory(uint32 size)
{
	if (m_Location == RSXHeapLocation_t::Local)
	{
		m_pBase = rsxMemalign(s_MaxAlignment, size);
		if (!m_pBase)
		{
			return false;
		}
		rsxAddressToOffset(m_pBase, &m_BaseRSXOffset);

		return true;
	}

	sys_mem_addr_t addr = 0;
	if (sysMemoryAllocate(size, SYS_MEMORY_PAGE_SIZE_1M, &addr) != 0)
	{
		return false;
	}

	void* pMain = reinterpret_cast<void*>(addr);
	if (gcmMapMainMemory(pMain, size, &m_BaseRSXOffset) != 0)
	{
		sysMemoryFree(addr);

		return false;
	}
	m_pBase = pMain;

	return true;
}

void CRSXHeap::FreeMemory()
{
	if (!m_pBase)
	{
		return;
	}

	if (m_Location == RSXHeapLocation_t::Local)
	{
		rsxFree(m_pBase);
	}
	else
	{
		gcmUnmapEaIoAddress(m_pBase);
		sysMemoryFree(
			static_cast<sys_mem_addr_t>(reinterpret_cast<uintptr_t>(m_pBase)));
	}
	m_pBase = GCMGL_NULL;
}

bool CRSXHeap::Init(uint32 size, RSXHeapLocation_t::Enum location)
{
	m_Location = location;
	if (!InitMemory(size))
	{
		return false;
	}
	m_Size = size;

	void* pMem = CUtlMemory::Alloc(sizeof(OffsetAllocator::Allocator));
	if (!pMem)
	{
		FreeMemory();
		m_Size = 0;

		return false;
	}

	m_pAllocator = new(pMem) OffsetAllocator::Allocator(size);

	return true;
}

void CRSXHeap::Shutdown()
{
	if (m_pAllocator)
	{
		static_cast<OffsetAllocator::Allocator*>(m_pAllocator)->~Allocator();
		CUtlMemory::Free(m_pAllocator);
		m_pAllocator = GCMGL_NULL;
	}
	FreeMemory();

	m_Size = 0;
}

uint32 CRSXHeap::GetSize() const
{
	return m_Size;
}

uint32 CRSXHeap::GetUsedSize() const
{
	if (!m_pAllocator)
	{
		return 0;
	}

	const OffsetAllocator::StorageReport report =
		static_cast<OffsetAllocator::Allocator*>(m_pAllocator)
			->storageReport();

	return report.totalFreeSpace < m_Size
		? m_Size - report.totalFreeSpace
		: 0;
}

uint32 CRSXHeap::GetLargestFreeSize() const
{
	if (!m_pAllocator)
	{
		return 0;
	}

	return static_cast<OffsetAllocator::Allocator*>(
		m_pAllocator)->storageReport().largestFreeRegion;
}

RSXAllocation_t CRSXHeap::Alloc(uint32 size, uint32 alignment)
{
	RSXAllocation_t rsxAllocation;
	if (alignment > s_MaxAlignment)
	{
		return rsxAllocation;
	}

	const uint32 alignedSize =
		(size + s_MaxAlignment - 1) & ~(s_MaxAlignment - 1);
	OffsetAllocator::Allocator* pAlloc =
		static_cast<OffsetAllocator::Allocator*>(m_pAllocator);
	OffsetAllocator::Allocation allocation = pAlloc->allocate(alignedSize);

	rsxAllocation.m_Metadata = allocation.metadata;
	if (allocation.offset == NO_SPACE)
	{
		return rsxAllocation;
	}

	rsxAllocation.m_Offset = m_BaseRSXOffset + allocation.offset;
	rsxAllocation.m_pPtr = reinterpret_cast<uint8*>(m_pBase) + allocation.offset;

	return rsxAllocation;
}

void CRSXHeap::Free(RSXAllocation_t rsxAllocation)
{
	if (rsxAllocation.m_pPtr == GCMGL_NULL)
	{
		return;
	}

	OffsetAllocator::Allocation allocation;
	allocation.offset = static_cast<uint32>(
		reinterpret_cast<uint8*>(rsxAllocation.m_pPtr) -
		reinterpret_cast<uint8*>(m_pBase));
	allocation.metadata = rsxAllocation.m_Metadata;
	static_cast<OffsetAllocator::Allocator*>(m_pAllocator)->free(allocation);
}