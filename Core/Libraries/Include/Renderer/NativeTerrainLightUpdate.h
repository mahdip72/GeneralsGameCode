#pragma once

struct HeightMapDynamicLightVertex;

namespace rts { namespace render {

// Prepared source rows are tightly packed. Destination rows use vertex units.
// Both the descriptor and its input are borrowed only until the call returns.
struct NativeTerrainLightUpdate
{
	const HeightMapDynamicLightVertex *vertices;
	unsigned count;
	unsigned first, rowStride, rowVertices;
	unsigned stride, diffuseOffset;
};

struct NativeTerrainLightReceipt
{
	unsigned changed = 0;
	unsigned submitted = 0;
	bool stable = false;
};

} }
