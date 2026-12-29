# Zero Hour x64 skirmish structure preload

The W3D game client prepares model files once during a new local skirmish,
after the players have selected their build lists. Headless games, observers,
replays and restored saves bypass this step. Set
`RTS_DISABLE_AI_STRUCTURE_PRELOAD=1` before launch to disable it.

Only active skirmish AI players that can build a base qualify. Their existing
plans contribute power and supply structures in player and plan order,
skipping initially built and unavailable entries.

Supply centers can be requested after setup even when absent from a starting
plan. The client therefore also reads the construction commands of those
players' live, completed dozers and workers in object and command slot order.
It honors the current command set and button overrides. Only structures with
the supply-center flag or a supply center dock behavior qualify through this
path. Unrelated power plants, income buildings and other factions' catalogs
are never scanned for models. Builders acquired later use on-demand loading.

Both sources skip disabled templates, build variations and modules below the
required detail level. The client reads the normal and current weather and
time of day states in module and state order. It never creates a drawable,
selects a variation or updates the module's bone and animation information.

The first 128 distinct bare model names enter the existing display preload
path, with all plans considered before commands. Names outside that limit and
qualified mesh names retain ordinary on-demand behavior. The asynchronous
model reader permits at most 16 requests and 16 MiB of retained model data.
The game thread adopts results in order and finishes the batch before play.
The temporary list retains no ownership after setup.

The tradeoff is additional map loading time and potentially higher asset
residency. The model data limit applies to pending reads. It does not cap
the size of parsed prototypes or GPU textures. The ordinary W3D caches and
purge rules govern those resources, even if a player never builds a planned
structure.

For comparisons, capture the [producer timings](native-replay-recording.md#recording-stalls)
with and without the opt-out. Include the `skirmish_structure_preload`
duration and full map startup time. Check `ai_players`, `model_file_load`
and `texture_cache_miss` during construction and compare simulation CRCs,
loaded visuals and frame pacing. The `core_model_asset_bytes_tests` target
checks source eligibility, name selection, deduplication, order and request
limits. Include a match where a starting AI worker can construct a supply
stash absent from its plan. Verify the model reads move from the first build
to setup and that unrelated faction models stay out of the preload batch.
