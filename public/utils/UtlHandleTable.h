//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef UTL_HANDLE_TABLE_H
#define UTL_HANDLE_TABLE_H

#pragma once

#include "platform.h"
#include "dbg.h"
#include "utils/UtlVector.h"

inline uint32 UtlHandleTableNextTag()
{
	static uint32 s_NextTag = 1u;
	const uint32 tag = s_NextTag;
	s_NextTag = (s_NextTag % 15u) + 1u;

	return tag;
}

template <class T, class Handle_t = uint32>
class CUtlHandleTable
{
public:
	typedef int32 Index_t;

	static const uint32 s_IndexBits = 14;
	static const uint32 s_SerialBits = 14;
	static const uint32 s_TagBits = 4;
	static const uint32 s_IndexMask = (1u << s_IndexBits) - 1u;
	static const uint32 s_SerialMask = (1u << s_SerialBits) - 1u;
	static const uint32 s_TagMask = (1u << s_TagBits) - 1u;
	static const uint32 s_SerialShift = s_IndexBits;
	static const uint32 s_TagShift = s_IndexBits + s_SerialBits;
	static const uint32 s_MaxSlots = 1u << s_IndexBits;
	static const Handle_t s_InvalidHandle = 0;

	CUtlHandleTable() :
		m_Tag(UtlHandleTableNextTag()),
		m_Count(0)
	{
	}

	~CUtlHandleTable()
	{
		RemoveAll();
	}

	CUtlHandleTable(const CUtlHandleTable&) = delete;
	CUtlHandleTable& operator=(const CUtlHandleTable&) = delete;

	Handle_t AddHandle(const T& value)
	{
		const Index_t index = AllocateSlot();
		if (index == InvalidIndex())
		{
			return s_InvalidHandle;
		}

		Slot_t& slot = m_Slots[index];
		slot.m_pValue = new T(value);
		++m_Count;

		return MakeHandle(index, slot.m_Serial);
	}

	T* GetHandle(Handle_t handle)
	{
		if (!IsHandleValid(handle))
		{
			return GCMGL_NULL;
		}

		return m_Slots[GetIndexFromHandle(handle)].m_pValue;
	}

	const T* GetHandle(Handle_t handle) const
	{
		if (!IsHandleValid(handle))
		{
			return GCMGL_NULL;
		}

		return m_Slots[GetIndexFromHandle(handle)].m_pValue;
	}

	void RemoveHandle(Handle_t handle)
	{
		if (!IsHandleValid(handle))
		{
			return;
		}

		const Index_t index = GetIndexFromHandle(handle);
		Slot_t& slot = m_Slots[index];
		delete slot.m_pValue;
		slot.m_pValue = GCMGL_NULL;
		slot.m_Serial = NextSerial(slot.m_Serial);
		m_FreeList.AddToTail(index);
		--m_Count;
	}

	void RemoveAll()
	{
		for (Index_t i = 0; i < m_Slots.Count(); ++i)
		{
			delete m_Slots[i].m_pValue;
			m_Slots[i].m_pValue = GCMGL_NULL;
		}
		m_Slots.RemoveAll();
		m_FreeList.RemoveAll();
		m_Count = 0;
	}

	bool IsHandleValid(Handle_t handle) const
	{
		if (handle == s_InvalidHandle)
		{
			return false;
		}

		const uint32 raw = static_cast<uint32>(handle);
		if (((raw >> s_TagShift) & s_TagMask) != m_Tag)
		{
			return false;
		}

		const Index_t index = GetIndexFromHandle(handle);
		if (index < 0 || index >= m_Slots.Count())
		{
			return false;
		}

		const Slot_t& slot = m_Slots[index];
		const uint32 serial = (raw >> s_SerialShift) & s_SerialMask;

		return slot.m_pValue != GCMGL_NULL && serial != 0 &&
			slot.m_Serial == serial;
	}

	static Index_t GetIndexFromHandle(Handle_t handle)
	{
		return static_cast<Index_t>(static_cast<uint32>(handle) & s_IndexMask);
	}

	Index_t FirstInorder() const
	{
		return NextValid(0);
	}

	Index_t NextInorder(Index_t index) const
	{
		return NextValid(index + 1);
	}

	bool IsValidIndex(Index_t index) const
	{
		return index >= 0 && index < m_Slots.Count() &&
			m_Slots[index].m_pValue != GCMGL_NULL;
	}

	T& Element(Index_t index)
	{
		AssertMsg(IsValidIndex(index), "CUtlHandleTable: Invalid index");

		return *m_Slots[index].m_pValue;
	}

	const T& Element(Index_t index) const
	{
		AssertMsg(IsValidIndex(index), "CUtlHandleTable: Invalid index");

		return *m_Slots[index].m_pValue;
	}

	static Index_t InvalidIndex()
	{
		return -1;
	}

	int32 Count() const
	{
		return m_Count;
	}
private:
	struct Slot_t
	{
		Slot_t() :
			m_pValue(GCMGL_NULL),
			m_Serial(1)
		{
		}

		T* m_pValue;
		uint32 m_Serial;
	};

	static uint32 NextSerial(uint32 serial)
	{
		const uint32 next = (serial + 1u) & s_SerialMask;

		return next == 0 ? 1u : next;
	}

	Handle_t MakeHandle(Index_t index, uint32 serial) const
	{
		const uint32 raw = (m_Tag << s_TagShift) |
			((serial & s_SerialMask) << s_SerialShift) |
			(static_cast<uint32>(index) & s_IndexMask);

		return static_cast<Handle_t>(raw);
	}

	Index_t AllocateSlot()
	{
		if (!m_FreeList.IsEmpty())
		{
			const Index_t index = m_FreeList.Tail();
			m_FreeList.RemoveAt(m_FreeList.Count() - 1);

			return index;
		}

		if (static_cast<uint32>(m_Slots.Count()) >= s_MaxSlots)
		{
			Error(
				"[CUtlHandleTable] Exceeded maximum capacity (%u)\n",
				s_MaxSlots);

			return InvalidIndex();
		}

		const Index_t index = m_Slots.Count();
		m_Slots.SetCount(index + 1);
		m_Slots[index].m_Serial = 1u;
		m_Slots[index].m_pValue = GCMGL_NULL;

		return index;
	}

	Index_t NextValid(Index_t index) const
	{
		for (; index >= 0 && index < m_Slots.Count(); ++index)
		{
			if (m_Slots[index].m_pValue != GCMGL_NULL)
			{
				return index;
			}
		}

		return InvalidIndex();
	}

	CUtlVector<Slot_t> m_Slots;
	CUtlVector<Index_t> m_FreeList;
	uint32 m_Tag;
	int32 m_Count;
};

#endif // UTL_HANDLE_TABLE_H