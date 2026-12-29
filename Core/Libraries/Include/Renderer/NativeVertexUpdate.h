#pragma once

namespace rts { namespace render {

// One PRESERVE upload covers all touched vertices, including gaps.
struct NativeVertexSpan
{
	explicit NativeVertexSpan(unsigned size) : capacity(size), first(size) {}
	const unsigned capacity;
	unsigned first, end = 0;
	bool overwrite = false;

	bool Include(unsigned start, unsigned count)
	{
		if (overwrite || !count || start >= capacity || count > capacity - start) return false;
		if (start < first) first = start;
		if (start + count > end) end = start + count;
		return true;
	}
	// A packed prefix of vertex pairs replaces every byte.
	bool AppendPairs(unsigned count)
	{
		if ((!overwrite && end) || !count || count > (capacity - end) / 2) return false;
		first = 0;
		end += 2 * count;
		overwrite = true;
		return true;
	}
};

// Read-only selection after the rigid draw barrier. Neither pointer
// survives synchronous lock admission.
struct NativeVertexUpdate
{
	unsigned stride;
	unsigned &first;
	const void *context;
	bool (*select)(const void *, NativeVertexSpan &);
};

} }
