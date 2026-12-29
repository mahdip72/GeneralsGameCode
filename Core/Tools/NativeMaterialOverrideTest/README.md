# Native material override regression

`g_native_material_override_tests` and `z_native_material_override_tests` are
candidate-only CPU tests, registered only in the native x64 extras lane.
They need no baseline Git object, title library, installed game or GPU.

The generator extracts the entire production category `Render` method, each
title's material facade and helpers, its distinct mapper methods, material
accessors, renderer enum declarations, and the native material command case.
Method extraction must be unique and balanced; ambiguous/truncated source fails
the build. Generated files and the per-title SHA256 receipt live exclusively
in the target's binary directory; all source dependencies are explicit.
The complete actual `LegacyRenderState.cpp` supplies state tracking/copies.

Mocks supply math/container/title-object scaffolding, a producer owner-pin model
and device-less draw capture. The override and mapper algorithms are production
code, not handwritten test substitutes. Captured logical state is copied by
value, representing immediate and deferred consumers. This does not validate
real locking/owner lifecycle, title ABI, native sorting, GPU behavior or visual
parity; those remain integrated product qualification.

Tests cover alpha/additive/UV-only/combined overrides, mapper sync and transform
state, restoration for following ordinary/sorted meshes, later mutation
durability, nonlinear mapper custom-UV refusal, facade refusal and pending/disabled task
handling. The pre-existing sorted-first branch is intentionally unchanged:
this repair does not add per-instance override semantics to sorted meshes.

The Zero Hour x64 release tests exercise the opt-in `RTS_TREAD_MATERIAL=1`
path with the mapper stream both enabled and disabled. They check the eight
stage inputs, the order of the draw and reset, mutation during a material
poll, refusal without retry, and fallback for a derived or additional mapper.
Default and disabled runs require the same material and UV results with zero
recipe uses. The sampled mesh CSV columns `tread_bases`, `tread_resets` and
`tread_restores` count recipe selections, including refused commands.
