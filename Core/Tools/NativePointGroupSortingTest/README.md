# Native point-group sorted-quad regression

`core_native_pointgroup_sorting_tests` exercises the production point-group
sorted-quad submit helper, the actual sorted-UP facade and owner case, and the
actual `NativeSortingRenderer`. It reuses the neighboring line-group test's
modeled owner and recording sink. The build-time extractor checks that normal
and volume point-group paths call the helper only for native sorted quads,
after a successful vertex commit, with bounded chunks and the original
buffered path still following the native branch.

The executable checks exact used vertex/index spans at one, 511 and 512
quads; rejects malformed pointers/counts/stride/FVF/index capacities; tests
queue failure; checks transparent vertex bytes, equal-depth triangle order and
interleaving with independently queued triangles; and submits 513 points in
512+1 chunks, overwrites the source and verifies the sorted output retains each
particle twice with its original color. A small tie fixture stays below the
legacy insertion-sort threshold; larger equal-depth cohorts are not assumed to
be stable.

This is a CPU seam. The helper, facade, owner case and sorter are real source;
the owner carrier, title objects and sink are modeled. Producer integration is
checked by source extraction, not execution of the complete point-group packing
or volume geometry, actual device ownership, GPU drawing or installed visual
acceptance. Those are separate tests.
