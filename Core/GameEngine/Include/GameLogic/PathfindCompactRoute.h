#pragma once

// The pathfinder owns one contiguous, fixed-capacity pool. Only links
// between records in that pool can be encoded. Keep cell pointers and
// coordinates full-width (including layer cells and signed positions).
template<class Record, class Cell, class Position, class ID, ID Invalid>
struct PathfindCompactRoute
{
	enum : unsigned { IndexBits = 18, MaxCapacity = (1u << IndexBits) - 1u };

	struct ObjectIDs
	{
		ID m_goalUnitID, m_posUnitID, m_goalAircraftID, m_obstacleID;
	};

private:
	static unsigned ordinal(const Record *record)
	{
		return record ? static_cast<unsigned>(record - Record::s_infoArray) + 1u : 0u;
	}

	static Record *resolve(unsigned index)
	{
		return index ? Record::s_infoArray + (index - 1u) : nullptr;
	}

	// The next link is followed by every FIFO pop. Give it its own word
	// so appending to the tail needs no read/modify/write of other fields.
	struct Next
	{
		unsigned index;
		operator Record *() const { return resolve(index); }
		Record *operator->() const { return resolve(index); }
		Next &operator=(Record *record)
		{
			index = ordinal(record);
			return *this;
		}
	};

public:
	Next m_nextOpen;
	unsigned short m_totalCost, m_costSoFar;
	Cell *m_cell;
	Position m_pos;

	// Both live and legacy pools fit with ordinal zero reserved for null.
	// Preserve the insertion key even when a ray changes the live cost.
	unsigned long long m_previous : IndexBits;
	unsigned long long m_parent : IndexBits;
	unsigned long long m_openBucketCost : 16;
	unsigned long long m_routeStep : 4;
	unsigned long long m_isFree : 1;
	unsigned long long m_blockedByAlly : 1;
	unsigned long long m_obstacleIsFence : 1;
	unsigned long long m_obstacleIsTransparent : 1;
	unsigned long long m_open : 1;
	unsigned long long m_closed : 1;
	unsigned long long m_hasObjectIDs : 1;

	Record *previousOpen() const { return resolve(static_cast<unsigned>(m_previous)); }
	Record *pathParent() const { return resolve(static_cast<unsigned>(m_parent)); }
	void setPreviousOpen(Record *record) { m_previous = ordinal(record); }
	void setPathParent(Record *record) { m_parent = ordinal(record); }

	// Construct the replacement before publishing its base. Its links
	// must never be encoded relative to the still-live old allocation.
	static void initializeFreeRecords(Record *records, unsigned count)
	{
		for (unsigned i = 0; i < count; ++i) {
			Record &info = records[i];
			info = Record{};
			info.m_parent = i + 1u == count ? 0u : i + 2u;
			info.m_isFree = true;
		}
	}

	// Claims for transient cells never touch the ID table. The first
	// write initializes all four IDs, including after a slot is reused.
	void resetObjectIDs() { m_hasObjectIDs = false; }

	const ObjectIDs &objectIDs() const
	{
		static const ObjectIDs empty = { Invalid, Invalid, Invalid, Invalid };
		if (!m_hasObjectIDs)
			return empty;
		return Record::s_objectIDs[static_cast<const Record *>(this) - Record::s_infoArray];
	}

	ObjectIDs &editObjectIDs()
	{
		ObjectIDs &ids = Record::s_objectIDs[static_cast<Record *>(this) - Record::s_infoArray];
		if (!m_hasObjectIDs) {
			ids = { Invalid, Invalid, Invalid, Invalid };
			m_hasObjectIDs = true;
		}
		return ids;
	}
};
