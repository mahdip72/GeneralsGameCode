#pragma once

// A real ghost carries a graphical snapshot. A headless session tracks
// the same eligibility and sight history without allocating that snapshot.
inline bool ShouldHideFoggedObject(bool hasSnapshotOwner, bool headlessMemory,
	bool neutral, bool immobile, bool seen, bool mine)
{
	if (!hasSnapshotOwner && !headlessMemory)
		return false;
	if (neutral)
		return !immobile;
	return !immobile || !seen || mine;
}
