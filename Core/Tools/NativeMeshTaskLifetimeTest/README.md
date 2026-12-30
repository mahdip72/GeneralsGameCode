# Native mesh task lifetime CPU contract

Target and CTest: `core_native_mesh_task_lifetime_tests`. No GPU or game assets.

The x64 Release `core_native_rigid_layout_*` tests exercise `RTS_RIGID_LAYOUT=1`.
This trial needs the native rigid walk and caster epochs. It retains a 16-bit
hidden mask over the owner's ordered LOD-0 visits. With `RTS_CASTER_RETAIN=1`
and the caster lane active, a changed pose can preserve the same binding.
The tests replace templates and categories, change visibility and lights,
and force growth during an alternating two-material submission.

With `RTS_PRODUCER_CPU_PHASE_DIR`, `rigid-layout-<pid>.csv` counts proven
segments, including hits since a different WW3D frame or pose. Each hit
still checks live eligibility and culls every unhidden eligible leaf.
`hot_tasks` counts direct page pushes. Its `consecutive` and `alternating`
subsets avoid rechecking list membership in the same uninterrupted walk.

The x64 Release `--task-page` cases exercise the linked queue and the native
`RTS_MESH_TASK_PAGE=1` stack, both with and without category continuations.
They check title selection, exact option parsing, allocation refusal, spill
order at 1,024 entries, interrupted overflow, callback mutation, and teardown.
The fixture injects growth failure through the page allocator. Counters under
`RTS_PRODUCER_CPU_PHASE_DIR` use `mesh-task-page-<pid>.csv`. The `appended`
column counts only successful category continuations. `pushed` and `linked`
count all admissions when the option is enabled.

The x64 Release `core_native_category_ranges_*` cases exercise both queues
with `RTS_CATEGORY_RANGES=1`, disabled, and invalid values. With category and
material streaming active, the opt-in cache remembers up to eight rigid
model and polygon pairs within a callback-free continuation. The checks
cover alternating ranges, slot collisions, model changes and a range edit
at a flush. In `material-stream-<pid>.csv`, `range_hits` counts candidate
range reads saved in addition to the existing `same_polygon` reuse.

The x64 Release `--category-plan` cases exercise `RTS_CATEGORY_PLAN=1`,
disabled and invalid values. Each rigid task page can retain one non-strip
index range per position. A hit requires the same live polygon revision.
The tests cover range edits during material setup, replacement at the same
address, changed model eligibility, and live lights, world and base vertex.
With producer timing enabled, `mesh-task-page-<pid>.csv` reports `plan_reads`
for resolved range requests after existing reuse and `plan_hits` for reads
served by the plan. These count preparation even if a later draw declines.

The `--mesh-defaults` cases cover native selection, title isolation, opt-out,
invalid values, and explicit controls. The `--skin-container` cases extract
the live skin render loop, material tasks and submission cleanup. The fixture
uses CPU doubles for the dynamic vertex buffer and deformation interfaces.
It tests both queue modes, invalid locks and binds on either page, reentry
at the final pass, interrupted callbacks, detached meshes, and teardown.
The deferred submission cases change the parent, tree, model, bone links,
or polygon registration before replay and during bind, material, and flush
callbacks. They also check duplicate draws and a fresh actor on the same page.
An invalid page cancels its undrawn tasks. New submissions during a draw
remain registered for a fresh vertex range at the next flush.

The build mechanically extracts the actual shared `PolyRenderTaskClass` class and
`DX8TextureCategoryClass::{Add_Render_Task,Render,Clear_Render_List}` and
`DX8RigidFVFCategoryContainer::Render` from current `nativew3dmeshrenderer.cpp`.
Extraction uses balanced braces while ignoring comment/literal braces, rejects
missing/ambiguous/truncated methods, and emits body hashes/first-line receipts.
CMake depends on the production source and extractor; generated bodies are not
checked into source. The source class retains its real Add_Ref/Release_Ref calls.

The harness supplies explicit geometry/material/camera/renderer doubles and a
scripted sticky failed FlushGameRigidDraws. It executes the full production
traversal/deletion code. It checks real callback identity sequences and reference
balances, cancellation at entry/mid/final barriers, failure propagation across two
categories through actual rigid-container traversal, no stale visibility on a
recovered pass, and healthy prefix/interior/all-overflow deferral with order and
exact-once subsequent drain. Repeated empty cleanup is checked too.

The mock failure is an owner boundary result, not GPU failure injection. This test
does not qualify backend draw execution, pixel parity, performance or the general
native owner recovery state machine. Other native tests cover those contracts.

To test the regression against an older source tree, pass
`-MeshSourceRoot` to `ExtractMethods.ps1`. Keep the harness unchanged and confirm
that the original implementation fails the expected reference, visibility,
or retained-list checks. Normal CMake builds always test the current source.
