#pragma once

#include <string.h>
#include <windows.h>

namespace rts { namespace art_read_ahead {

// Only warm independently opened root packs. Loose assets, mods and
// archive instances are still resolved by FileSystem at each real open.
enum Pack { Models, Textures, ExpansionModels, ExpansionTextures,
	Effects, ExpansionEffects, Voices, ExpansionVoices, OpeningTracks, TreeTextures, PackCount };
constexpr unsigned MiB = 1024U * 1024U;
constexpr unsigned ChunkBytes = MiB;
constexpr unsigned BurstChunks = 4;
constexpr unsigned BurstBytes = BurstChunks * ChunkBytes;
constexpr unsigned MaxBytes = 800U * MiB;
constexpr unsigned MaxPackBytes = 256U * MiB;
constexpr unsigned MaxSoundBytes = 320U * MiB;
constexpr unsigned WithSound = MaxBytes + MaxSoundBytes;
constexpr unsigned MaxMilliseconds = 16000;
constexpr DWORD JoinMilliseconds = 4;

inline Pack identify(const char *name, bool includeSounds = false, bool includeTracks = false, bool includeTrees = false)
{
	// Only bare keys come from the root mount. Never match the basename
	// of a registry, mod, network or subdirectory entry.
	if (!_stricmp(name, "W3D.big")) return Models;
	if (!_stricmp(name, "Textures.big")) return Textures;
	if (!_stricmp(name, "W3DZH.big")) return ExpansionModels;
	if (!_stricmp(name, "TexturesZH.big")) return ExpansionTextures;
	// The sparse opening passes never scan the rest of these archives.
	if (includeTrees && !_stricmp(name, "TerrainZH.big")) return TreeTextures;
	if (includeTracks && !_stricmp(name, "Music.big")) return OpeningTracks;
	// The stock English voice packs contain localized sound effects.
	if (includeSounds) {
		if (!_stricmp(name, "Audio.big")) return Effects;
		if (!_stricmp(name, "AudioZH.big")) return ExpansionEffects;
		if (!_stricmp(name, "AudioEnglish.big")) return Voices;
		if (!_stricmp(name, "AudioEnglishZH.big")) return ExpansionVoices;
	}
	return PackCount;
}

inline bool localAttributes(DWORD attributes)
{
	return !(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
		FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS));
}

// Check each prefix before descending through it. The path is a private
// worker copy from GetFullPathNameA, so separators can be restored in place.
template<class Attributes>
inline bool localPath(char *path, UINT driveType, const Attributes &attributes)
{
	if (driveType != DRIVE_FIXED || !*path || path[1] != ':' || path[2] != '\\') return false;
	for (char *p = path + 3; *p; ++p)
	{
		if (*p != '\\') continue;
		*p = 0;
		const DWORD flags = attributes(path);
		*p = '\\';
		if (!localAttributes(flags) || !(flags & FILE_ATTRIBUTE_DIRECTORY)) return false;
	}
	const DWORD flags = attributes(path);
	return localAttributes(flags) && !(flags & FILE_ATTRIBUTE_DIRECTORY);
}

inline DWORD remainingMilliseconds(ULONGLONG elapsed)
{
	return elapsed < MaxMilliseconds ? static_cast<DWORD>(MaxMilliseconds - elapsed) : 0;
}

inline bool stopAndJoin(HANDLE cancel, HANDLE thread)
{
	SetEvent(cancel);
	return WaitForSingleObject(thread, JoinMilliseconds) == WAIT_OBJECT_0;
}

inline bool canStart(unsigned long long available)
{
	// Keep at least three quarters of currently available RAM outside
	// the cache budget, even when every read brings in a new page.
	return available >= 4ULL * MaxBytes;
}

inline bool canRead(unsigned long long size, unsigned planned, unsigned limit = MaxBytes)
{
	return size && size <= MaxPackBytes && planned <= limit && size <= limit - planned;
}

inline bool warmSoundPacks(bool enabled, bool active, unsigned long long available)
{
	return enabled && active && available >= 4ULL * WithSound;
}

// Stock member names cluster neighboring models and textures by role. Read
// complete chunks in physical order within each pass, including every byte
// at most once. The ordinary plan also visits unclassified pages.
enum Pass { Initial, ArtStart, SoundStart, Combat, General, Remaining, PassCount };

// Front-load short groups of effects and damage assets on the same reader.
// Unmatched packs and user content retain the ordinary selection policy.
// Each group owns whole pages, so a range can only be read once.
inline constexpr unsigned firstPack(unsigned index)
{
	constexpr unsigned order[] = { Effects, Models, Voices, ExpansionVoices,
		ExpansionModels, ExpansionEffects, Textures, ExpansionTextures, TreeTextures, OpeningTracks };
	static_assert(sizeof(order) / sizeof(order[0]) == PackCount, "Incomplete opening archive order");
	return index < PackCount ? order[index] : PackCount;
}

constexpr unsigned InitialMilliseconds = 4500;
constexpr unsigned InitialBytes = 144 * MiB;

inline bool initialBudget(ULONGLONG elapsed, unsigned completed, unsigned request = 1)
{
	return elapsed < InitialMilliseconds && completed < InitialBytes && request <= InitialBytes - completed;
}

inline bool canBurst(unsigned long long available)
{
	// Keep the original memory margin even with the larger scratch buffer.
	return available >= 4ULL * (WithSound + BurstBytes);
}

inline unsigned initialChunks(Pack pack)
{
	switch (pack)
	{
		case Effects: return 48;
		case Voices: return 24;
		case ExpansionVoices: return 12;
		case ExpansionEffects: return 12;
		case Models: return 24;
		case ExpansionModels: return 16;
		case Textures:
		case ExpansionTextures: return 4;
		default: return 0;
	}
}

// A short map load can end during the initial sound pass. Prioritize art
// first used on damage or death, which is not part of a healthy unit's mesh.
constexpr unsigned ArtStartChunks = 24 * MiB / ChunkBytes;
inline bool firstUseArt(const char *leaf)
{
	if (!leaf || !leaf[0] || !leaf[1]) return false;
	if (leaf[0] == 's' && !strncmp(leaf, "scgameuserinterface", 19)) return true;
	if (leaf[0] != 'a' && leaf[0] != 'n' && leaf[0] != 'u') return false;
	if (leaf[1] == 'i')
		return strstr(leaf + 2, "_dt") || strstr(leaf + 2, "_di");
	if (leaf[1] == 'v')
		return strstr(leaf + 2, "_d") != nullptr;
	return false;
}
// Limit the first turn of each effects archive so one large pack cannot
// consume the entire startup window. Keep long runs for mechanical disks.
constexpr unsigned SoundStartChunks = 16 * MiB / ChunkBytes;

inline Pass classify(const char *leaf)
{
	if (!leaf || !leaf[0] || !leaf[1]) return Remaining;
	// The archive index stores lowercase leaf names. The three stock
	// factions use I/V for infantry/vehicles and B/T for structures/art.
	if (leaf[0] == 'a' || leaf[0] == 'n' || leaf[0] == 'u')
	{
		if (leaf[1] == 'i' || leaf[1] == 'v') return Combat;
		if (leaf[1] == 'b' || leaf[1] == 't') return General;
	}
	// Effect, prop and command-bar art may first appear after map load.
	if (leaf[1] == 'x') return Combat;
	if ((leaf[0] == 'p' && (leaf[1] == 'm' || leaf[1] == 't')) ||
		(leaf[0] == 's' && leaf[1] == 'c')) return General;
	return Remaining;
}

inline bool useSharedOption(bool sharedStart, bool native, const char *setting)
{
	return sharedStart && native && setting && !strcmp(setting, "1");
}

// Keep the opening and combat passes independent of the General order.
inline unsigned packAt(Pass pass, unsigned index, bool earlySound, bool ambientFirst = false)
{
	if (pass == Initial) return firstPack(index);
	if (pass == SoundStart)
	{
		// Start with the base effects, then give the two reaction packs a
		// turn before resuming the ordinary effects-first combat pass.
		constexpr unsigned order[] = { Effects, ExpansionVoices, Voices, ExpansionEffects };
		static_assert(sizeof(order) / sizeof(order[0]) == OpeningTracks - Effects, "Sound pack order");
		return index < OpeningTracks - Effects ? order[index] : index - (OpeningTracks - Effects);
	}
	if (earlySound && pass == Combat)
		return (index + Effects) % PackCount;
	if (ambientFirst && pass == General)
	{
		// Bring the contiguous ambient blocks forward before the model
		// archives can exhaust the loading window. Keep base textures first.
		constexpr unsigned order[] = { Textures, Effects, ExpansionEffects, ExpansionTextures,
			Models, ExpansionModels, Voices, ExpansionVoices, OpeningTracks, TreeTextures };
		static_assert(sizeof(order) / sizeof(order[0]) == PackCount, "General pack order");
		return index < PackCount ? order[index] : PackCount;
	}
	return index;
}

// A visit takes exactly the chunks in the indicated inclusive pass range.
// Grouping related chunks in physical order avoids returning to the same
// short runs separately for damage, animation and combat effects.
struct PackVisit
{
	unsigned pack;
	Pass first, last;
};

inline constexpr PackVisit BurstOpening[] = {
	{ Effects, Initial, Combat }, { Models, Initial, Combat },
	{ Textures, Initial, Combat },
	// Read both effects packs before localized reactions and sparse
	// opening assets. Keep ambient bytes charged to the General pass.
	{ ExpansionEffects, General, General }, { ExpansionEffects, Initial, Combat },
	{ Voices, Initial, Combat }, { TreeTextures, Initial, Initial },
	{ OpeningTracks, Initial, Initial }, { Effects, General, General },
	{ ExpansionTextures, Initial, Combat },
	{ ExpansionVoices, Initial, Combat }, { ExpansionModels, Initial, Combat }
};

inline unsigned visitCount(Pass pass, bool burst)
{
	if (pass >= PassCount) return 0;
	if (burst && pass <= Combat)
		return pass == Initial ? static_cast<unsigned>(sizeof(BurstOpening) / sizeof(BurstOpening[0])) : 0;
	return pass == ArtStart ? Effects : pass == SoundStart ? OpeningTracks - Effects : PackCount;
}

inline PackVisit visitAt(Pass pass, unsigned index, bool earlySound, bool ambientFirst, bool burst,
	bool openersFirst = false)
{
	const PackVisit skip = { PackCount, pass, pass };
	if (index >= visitCount(pass, burst)) return skip;
	if (pass == Initial && openersFirst)
	{
		// Move the two sparse visits ahead of bulk reads without changing
		// their ranges, the order of the other visits or the priority budget.
		constexpr unsigned ordinary = PackCount - 2, grouped = 6;
		static_assert(firstPack(ordinary) == TreeTextures && firstPack(ordinary + 1) == OpeningTracks,
			"Expected adjacent sparse visits");
		static_assert(BurstOpening[grouped].pack == TreeTextures && BurstOpening[grouped + 1].pack == OpeningTracks,
			"Expected adjacent sparse burst visits");
		const unsigned offset = burst ? grouped : ordinary;
		if (index < 2) index += offset;
		else if (index < offset + 2) index -= 2;
	}
	if (burst && pass == Initial) return BurstOpening[index];
	const unsigned pack = packAt(pass, index, earlySound, ambientFirst);
	// Sparse packs only own opening chunks. Both effects archives have
	// already consumed their General chunks during the grouped opening.
	if (pack >= OpeningTracks && pass != Initial) return skip;
	if (burst && pass == General && (pack == Effects || pack == ExpansionEffects)) return skip;
	return { pack, pass, pass };
}

inline bool isCombatSound(const char *leaf, bool localized, bool soundStart = false)
{
	if (!leaf || !*leaf) return false;
	if (!localized) return strchr("bgisuv", *leaf) != nullptr;
	// Localized infantry and vehicle archives also contain combat reactions.
	// Sort those before the much larger selection and movement responses.
	if ((*leaf != 'i' && *leaf != 'v') || strlen(leaf) < 6) return false;
	if (!strncmp(leaf + 4, "di", 2) || !strncmp(leaf + 4, "fe", 2) || strstr(leaf, "die"))
		return true;
	// Expansion fire and toxin reactions use a three-letter action code
	// following the unit code, then a variant letter.
	return soundStart && (!strncmp(leaf + 4, "fir", 3) || !strncmp(leaf + 4, "tox", 3));
}

// Select archive pages from the mounted index, with one read per selected
// page. Limit both transfer volume and disjoint extents. A scattered pack
// can fit the byte budget but still require thousands of separate seeks.
constexpr unsigned SpanPageBytes = 64 * 1024;
constexpr unsigned MaxSpanBytes = 256 * MiB;
// The menu loads city art as well as the audio needed by the next match.
// Allow the extra ambient pages only for this combined plan.
constexpr unsigned MaxShellSpanBytes = MaxSpanBytes + 64 * MiB;
inline unsigned spanLimit(bool combined) { return combined ? MaxShellSpanBytes : MaxSpanBytes; }
constexpr unsigned MaxSpanRuns = 96;
// With a single outstanding read, allow a longer first turn for this
// bounded plan while loading.
// Retain the normal backoff for the full archive sweep and the original
// deadline, cancellation and memory checks for both paths.
constexpr unsigned SpanInitialMilliseconds = 10000;
static_assert(SpanInitialMilliseconds < MaxMilliseconds);
inline bool spanInitialBudget(ULONGLONG elapsed, unsigned completed, unsigned request,
	unsigned planned, bool extend, bool combined = false)
{
	if (!extend || !planned || planned > spanLimit(combined))
		return initialBudget(elapsed, completed, request);
	return elapsed < SpanInitialMilliseconds && completed < planned && request <= planned - completed;
}

// Admission remains independent of the read order. A fragmented or oversized
// layout must not displace a previously eligible pack when visits move.
inline constexpr unsigned SpanOrder[] = { TreeTextures, OpeningTracks, Effects, Models,
	Textures, ExpansionEffects, Voices, ExpansionVoices, ExpansionTextures, ExpansionModels };
static_assert(sizeof(SpanOrder) / sizeof(SpanOrder[0]) == PackCount, "Incomplete span order");

enum class SpanPart { Whole, AmbientRun, LaterEffects, VehicleTail, OtherEffects, AmbientPrefix,
	ReactionTail, EarlierAmbient };
struct SpanVisit
{
	unsigned pack;
	SpanPart part = SpanPart::Whole;
};
inline constexpr SpanVisit SpanVisits[] = {
	{TreeTextures}, {OpeningTracks}, {Effects, SpanPart::AmbientRun}, {Models},
	{Textures}, {ExpansionTextures}, {Effects, SpanPart::LaterEffects}, {ExpansionEffects},
	{Voices}, {ExpansionVoices}, {ExpansionModels}
};
constexpr unsigned SpanVisitCount = sizeof(SpanVisits) / sizeof(SpanVisits[0]);
static_assert(SpanVisitCount == PackCount + 1, "Expected two base effects visits");

// Keep the same complete runs, including the natural gap between the two
// Effects visits. Give damage art, reactions and combat sounds a turn
// before the large leading ambient run can consume the loading window.
inline constexpr SpanVisit CombatSpanVisits[] = {
	{TreeTextures}, {OpeningTracks}, {Textures}, {ExpansionTextures},
	{Voices}, {ExpansionVoices}, {Effects, SpanPart::LaterEffects}, {Models},
	{Effects, SpanPart::AmbientRun}, {ExpansionEffects}, {ExpansionModels}
};
static_assert(sizeof(CombatSpanVisits) / sizeof(CombatSpanVisits[0]) == SpanVisitCount,
	"Incomplete combat span order");

// Put localized reactions and the vehicle end of each effects pack before
// bulk art. All three visits to each effects pack share the original reads.
inline constexpr SpanVisit ActionSpanVisits[] = {
	{TreeTextures}, {OpeningTracks}, {Voices}, {ExpansionVoices},
	{Effects, SpanPart::VehicleTail}, {ExpansionEffects, SpanPart::VehicleTail},
	{Textures}, {ExpansionTextures},
	{Effects, SpanPart::OtherEffects}, {ExpansionEffects, SpanPart::OtherEffects},
	{Models}, {ExpansionModels},
	{Effects, SpanPart::AmbientPrefix}, {ExpansionEffects, SpanPart::AmbientPrefix}
};
constexpr unsigned ActionSpanVisitCount = sizeof(ActionSpanVisits) / sizeof(ActionSpanVisits[0]);
static_assert(ActionSpanVisitCount == PackCount + 4, "Expected three visits to each effects pack");

// In the base effects archive the late ambient sounds and adjoining
// buildings share a run. Give its last requests a turn before bulk art.
// Keep both vehicle visits and the rest of the action order intact.
inline constexpr SpanVisit ReactionSpanVisits[] = {
	{TreeTextures}, {OpeningTracks}, {Voices}, {ExpansionVoices},
	{Effects, SpanPart::VehicleTail}, {ExpansionEffects, SpanPart::VehicleTail},
	{Effects, SpanPart::ReactionTail}, {Textures}, {ExpansionTextures},
	{Effects, SpanPart::OtherEffects}, {ExpansionEffects, SpanPart::OtherEffects},
	{Models}, {ExpansionModels},
	{Effects, SpanPart::EarlierAmbient}, {ExpansionEffects, SpanPart::AmbientPrefix}
};
constexpr unsigned ReactionSpanVisitCount = sizeof(ReactionSpanVisits) / sizeof(ReactionSpanVisits[0]);
static_assert(ReactionSpanVisitCount == ActionSpanVisitCount + 1);

// ShellMapMD loads a city and faction structures before its first frame.
// Fetch the base art before the actors' audio. Keep expansion models and
// non-vehicle effects after the short, frequently scattered reaction reads.
inline constexpr SpanVisit ShellSpanVisits[] = {
	{TreeTextures}, {OpeningTracks}, {Textures}, {Models}, {ExpansionTextures},
	{Voices}, {ExpansionVoices}, {Effects, SpanPart::VehicleTail},
	{ExpansionEffects, SpanPart::VehicleTail}, {Effects, SpanPart::AmbientPrefix},
	{ExpansionEffects, SpanPart::AmbientPrefix}, {Effects, SpanPart::OtherEffects},
	{ExpansionEffects, SpanPart::OtherEffects}, {ExpansionModels}
};
static_assert(sizeof(ShellSpanVisits) / sizeof(ShellSpanVisits[0]) == ActionSpanVisitCount);

inline bool stockShell(bool enabled, bool mod, const char *map, bool directLaunch = false)
{
	return enabled && !directLaunch && !mod && map && !_stricmp(map, "Maps\\ShellMapMD\\ShellMapMD.map");
}

// Only prefer sparse reads when the root mount has all stock roles.
// An incomplete or ambiguous set keeps the existing loading policy.
struct StockPacks
{
	unsigned seen = 0;
	bool ambiguous = false;

	void visit(Pack pack, bool root)
	{
		if (pack == PackCount) return;
		const unsigned bit = 1u << pack;
		if (!root || (seen & bit)) ambiguous = true;
		seen |= bit;
	}

	bool complete(bool music) const
	{
		static_assert(PackCount < 32);
		const unsigned needed = ((1u << PackCount) - 1) & ~(music ? 0u : (1u << OpeningTracks));
		return !ambiguous && (seen & needed) == needed;
	}
};

inline bool preferStockSpans(bool shared, bool native, bool modified, bool customShell,
	bool configured, bool complete)
{
	return shared && native && !modified && !customShell && !configured && complete;
}

// Supplement only the automatic combat order after its priority spans.
// An explicit plan or a shell launch owns its own warm-up budget.
inline bool useResidualArt(bool automatic, bool menu, bool enabled)
{
	return automatic && !menu && enabled;
}

inline bool useReactionOrder(bool automatic, bool menu, const char *setting)
{
	return automatic && !menu && setting && !strcmp(setting, "1");
}

inline bool useAmbienceOrder(bool automatic, bool menu, bool reactions, const char *setting)
{
	return automatic && !menu && !reactions && setting && !strcmp(setting, "1");
}

inline bool reactionSound(const char *leaf)
{
	if (!leaf) return false;
	const bool ambient = leaf[0] == 'a' && (leaf[1] == 'u' || leaf[1] == 'w');
	if (!ambient && leaf[0] != 'b') return false;
	const char *suffix = strrchr(leaf, '.');
	return suffix && !strcmp(suffix, ".wav");
}

inline bool shellArt(Pack pack, const char *leaf)
{
	if ((pack != Models && pack != Textures) || !leaf || !leaf[0] || !leaf[1]) return false;
	if ((leaf[0] == 'n' && leaf[1] == 'b') || !strncmp(leaf, "cbn", 3)) return true;
	return pack == Textures && leaf[1] == 't' && strchr("anu", leaf[0]) != nullptr;
}

constexpr unsigned SpanOpenerCount = 2;
static_assert(SpanVisits[0].pack == TreeTextures && SpanVisits[1].pack == OpeningTracks &&
	CombatSpanVisits[0].pack == TreeTextures && CombatSpanVisits[1].pack == OpeningTracks,
	"Expected shared span openers");
static_assert(ActionSpanVisits[0].pack == TreeTextures && ActionSpanVisits[1].pack == OpeningTracks,
	"Expected shared action openers");
static_assert(ReactionSpanVisits[0].pack == TreeTextures && ReactionSpanVisits[1].pack == OpeningTracks,
	"Expected shared reaction openers");

// Decide once after the shared openers. Compare the projected transfer
// time with the original deadline, using only completed requests. Without
// a full chunk of samples keep the ordinary order. Bound both products.
inline const SpanVisit *selectSpanVisits(bool forceCombat, bool adapt, ULONGLONG elapsed,
	unsigned completed, unsigned planned, bool action = false, bool reactions = false)
{
	if (action) return reactions ? ReactionSpanVisits : ActionSpanVisits;
	if (forceCombat) return CombatSpanVisits;
	if (!adapt || elapsed >= MaxMilliseconds || completed < ChunkBytes ||
		completed >= planned || planned > MaxSpanBytes) return SpanVisits;
	return elapsed * planned > static_cast<ULONGLONG>(MaxMilliseconds) * completed
		? CombatSpanVisits : SpanVisits;
}

struct SpanMap
{
	static_assert(MaxPackBytes % SpanPageBytes == 0 && ChunkBytes % SpanPageBytes == 0,
		"Span pages must exactly divide the pack and both scratch sizes");
	static constexpr unsigned Capacity = MaxPackBytes / SpanPageBytes;
	static_assert(Capacity <= 0xffffu, "Page positions must fit the span markers");
	unsigned char pages[Capacity] = {};
	unsigned short ambientEnd = 0, firstVehicle = Capacity, firstReaction = Capacity;

	// Bit zero still selects the page. Higher bits describe only the
	// opt-in base effects hints and survive overlapping directory entries.
	static constexpr unsigned char Outdoor = 2, UrbanWeatherBuildings = 4;

	static unsigned char ambienceFamily(const char *leaf)
	{
		if (reactionSound(leaf)) return UrbanWeatherBuildings;
		if (!leaf || leaf[0] != 'a' || (leaf[1] != 'j' && leaf[1] != 'm')) return 0;
		const char *suffix = strrchr(leaf, '.');
		return suffix && !strcmp(suffix, ".wav") ? Outdoor : 0;
	}

	struct PageRange { unsigned begin, end; };

	// Sample the start of the jungle/marsh group and the end of the
	// urban/weather/building group. Use only two contiguous neighborhoods
	// of existing requests, then resume the other reads in physical order.
	// Keep the original order for fragmented or ambiguous prefixes.
	unsigned ambienceOrder(unsigned count, unsigned limit, PageRange (&order)[5]) const
	{
		if (!limit || count > Capacity) return 1;
		constexpr unsigned outdoorRequests = 2, lateRequests = 6;
		unsigned begin = 0, end = count;
		while (begin < end && !pages[begin]) ++begin;
		while (end > begin && !pages[end - 1]) --end;
		PageRange outdoor = {}, late = {};
		for (unsigned i = begin; i < end; )
		{
			const unsigned start = i;
			unsigned families = 0;
			while (i < end && i - start < limit)
			{
				if (!pages[i]) return 1;
				families |= pages[i++];
			}
			if (families & Outdoor)
			{
				if (!outdoor.end) outdoor = {start, i};
				else if (start == outdoor.end && start - outdoor.begin < outdoorRequests * limit)
					outdoor.end = i;
			}
			if (families & UrbanWeatherBuildings)
			{
				if (late.end != start) late.begin = start;
				if (start - late.begin >= lateRequests * limit) late.begin += limit;
				late.end = i;
			}
		}
		if (!outdoor.end || outdoor.end > late.begin) return 1;
		order[0] = outdoor;
		order[1] = late;
		order[2] = {begin, outdoor.begin};
		order[3] = {outdoor.end, late.begin};
		order[4] = {late.end, end};
		return 5;
	}

	// Requests start at the beginning of each selected run, which need
	// not be aligned to the scratch size. Move the entire request holding
	// the marked page, clipped to the visit that owns it.
	unsigned requestStart(unsigned marker, unsigned count, unsigned limit) const
	{
		if (marker >= count) return count;
		unsigned begin = marker;
		while (begin && pages[begin - 1]) --begin;
		return marker - (marker - begin) % limit;
	}

	// Resume only at a natural gap after a leading run containing all
	// ambient hints. Scattered, absent or truncated layouts stay intact.
	unsigned resumePage(unsigned count) const
	{
		if (!ambientEnd || ambientEnd >= count || count > sizeof(pages)) return count;
		unsigned i = 0;
		while (i < count && !pages[i]) ++i;
		while (i < count && pages[i]) ++i;
		if (i < ambientEnd) return count;
		while (i < count && !pages[i]) ++i;
		return i;
	}
};

struct SpanEstimate
{
	unsigned bytes = 0, requests = 0, runs = 0;

	bool fits(unsigned planned, unsigned otherRuns, bool combined = false) const
	{
		const unsigned budget = spanLimit(combined);
		return bytes && planned <= budget && bytes <= budget - planned &&
			otherRuns <= MaxSpanRuns && runs <= MaxSpanRuns - otherRuns;
	}
};

// Direct startup can spend unused space only after the ordinary visits.
// Group unit portraits before the more scattered building damage models.
inline constexpr Pack ResidualOrder[] = { Textures, ExpansionTextures, Models, ExpansionModels };
constexpr unsigned ResidualPackCount = sizeof(ResidualOrder) / sizeof(ResidualOrder[0]);
constexpr unsigned MaxResidualBytes = 8 * MiB;

struct ResidualArt
{
	// Copy bounded file ranges on the archive owner. Each small member
	// touches at most two pages, even at an unaligned offset.
	struct Member { unsigned offset, bytes; };
	Member members[256];
	unsigned count = 0;
	Pack pack = PackCount;

	void hint(const char *leaf, unsigned offset, unsigned bytes)
	{
		if (!leaf || !bytes || bytes > SpanPageBytes || offset > MaxPackBytes - bytes ||
			count >= sizeof(members) / sizeof(members[0])) return;
		const size_t length = strlen(leaf);
		if (pack == Models || pack == ExpansionModels)
		{
			if (length < 10 || !strchr("anu", leaf[0]) || leaf[1] != 'b' ||
				strcmp(leaf + length - 7, "_ab.w3d")) return;
		}
		else if (pack == Textures || pack == ExpansionTextures)
		{
			if (length < 12 || strncmp(leaf, "zhca_", 5) || !strchr("anu", leaf[5]) ||
				!strchr("iv", leaf[6]) || (strcmp(leaf + length - 4, ".tga") &&
				strcmp(leaf + length - 4, ".dds"))) return;
		}
		else return;
		members[count++] = {offset, bytes};
	}

	// Charge only missing pages. Prefer a one-page addition, including
	// a member whose other page is already warm. Never split a member
	// to fit. A tail run is separate even when adjacent to a prior read.
	void select(const SpanMap &base, SpanMap &tail, unsigned length,
		unsigned bytesLeft, unsigned runsLeft) const
	{
		tail = SpanMap{};
		for (unsigned cost = 1; cost <= 2; ++cost)
			for (unsigned i = 0; i < count; ++i)
			{
				const Member &m = members[i];
				if (m.offset + m.bytes > length) continue;
				unsigned first = m.offset / SpanPageBytes;
				unsigned end = 1 + (m.offset + m.bytes - 1) / SpanPageBytes;
				if (base.pages[first] || tail.pages[first]) ++first;
				if (first < end && (base.pages[end - 1] || tail.pages[end - 1])) --end;
				// An earlier pair can cost only one page now if a later
				// hint covered its other page during the first pass.
				if (first == end || end - first > cost) continue;
				const unsigned limit = end * SpanPageBytes;
				const unsigned charge = (limit < length ? limit : length) - first * SpanPageBytes;
				const unsigned neighbors = (first && tail.pages[first - 1]) +
					(end < SpanMap::Capacity && tail.pages[end]);
				if (charge > bytesLeft || (!runsLeft && !neighbors)) continue;
				memset(tail.pages + first, 1, end - first);
				bytesLeft -= charge;
				runsLeft = runsLeft + neighbors - 1;
			}
	}
};

struct ReadPlan
{
	enum class ExtraSpan { None, Prop, Ambient, Vehicle };
	static constexpr unsigned Capacity = MaxPackBytes / ChunkBytes;
	static_assert(Capacity * ChunkBytes == MaxPackBytes, "Chunk alignment");
	unsigned char passes[Capacity];
	// Optional storage belongs to the same context as this plan and is
	// immutable once the reader starts. Keep the original admission checks
	// for tree tiles and opening tracks, even with finer read boundaries.
	SpanMap *spans = nullptr;
	ResidualArt *residual = nullptr;
	Pack shellPack = PackCount;
	bool coverSounds = false;
	bool prioritizeReactions = false;
	bool prioritizeAmbience = false;

	ReadPlan() { memset(passes, Remaining, sizeof(passes)); }

	void hint(const char *leaf, unsigned offset, unsigned bytes, bool artStart = false)
	{
		if (residual) residual->hint(leaf, offset, bytes);
		// Small prop and tree models can first appear as debris.
		const bool prop = spans && leaf && leaf[0] == 'p' && (leaf[1] == 'm' || leaf[1] == 't');
		if (spans && shellArt(shellPack, leaf))
		{
			hint(Combat, offset, bytes);
			return;
		}
		hint(artStart && firstUseArt(leaf) ? ArtStart : classify(leaf), offset, bytes,
			prop ? ExtraSpan::Prop : ExtraSpan::None);
	}

	// Overflow returns to the normal combat pass. Never skip or duplicate
	// a chunk, even when a member spans a boundary or two entries overlap.
	void limitArtStart()
	{
		unsigned count = 0;
		for (auto &pass : passes)
			if (pass == ArtStart && ++count > ArtStartChunks)
				pass = Combat;
	}

	// The stock effect archives group combat, unit and interface sounds by
	// initial. Localized unit responses are much larger and come second.
	void hintSound(const char *leaf, unsigned offset, unsigned bytes, bool localized,
		bool earlySound = false, bool soundStart = false)
	{
		// Infantry battle calls use the same four-letter unit prefix as
		// death and fear responses. A caller can choose any variant.
		const bool battle = coverSounds && soundStart && localized && leaf && *leaf == 'i' &&
			strlen(leaf) >= 6 && !strncmp(leaf + 4, "ba", 2);
		if (earlySound && (battle || isCombatSound(leaf, localized, soundStart)))
		{
			hint(Combat, offset, bytes, !localized && *leaf == 'v' ? ExtraSpan::Vehicle : ExtraSpan::None,
				localized ? nullptr : leaf);
			return;
		}
		if (earlySound && !localized && leaf && *leaf == 'a')
		{
			// The smaller shell plan reserves space for buildings by
			// warming weather loops only. The combined plan also covers
			// the other ambience used by the shell and subsequent maps.
			if (shellPack != PackCount && !coverSounds && leaf[1] != 'w') return;
			hint(General, offset, bytes, ExtraSpan::Ambient, leaf);
			return;
		}
		if (!leaf || !*leaf || !strchr("givu", *leaf)) return;
		hint(localized ? General : Combat, offset, bytes);
	}

	// The worker may have skipped, shortened or closed the pack before
	// the General pass. Check only chunks within its admitted file size.
	bool hasGeneral(unsigned bytes) const
	{
		return bytes && bytes <= MaxPackBytes &&
			memchr(passes, General, 1 + (bytes - 1) / ChunkBytes) != nullptr;
	}

	// Run once after all directory hints. Move whole blocks between passes
	// instead of scheduling a second read, including for overlapping members.
	void splitSoundStart()
	{
		unsigned count = 0;
		for (auto &pass : passes)
		{
			if (pass != Combat) continue;
			pass = SoundStart;
			if (++count == SoundStartChunks) break;
		}
	}

	// Move selected existing hints forward. Keep the remaining pages in
	// their prior passes. SoundStart contains the earliest of the combat
	// groups, including localized reactions.
	void shareOpening(Pack pack)
	{
		unsigned available = initialChunks(pack);
		auto promote = [&](Pass from) {
			for (auto &pass : passes)
			{
				if (!available) break;
				if (pass != from) continue;
				pass = Initial;
				--available;
			}
		};
		if (pack < Effects)
			promote(ArtStart);
		else
		{
			promote(SoundStart);
			promote(Combat);
		}
	}

	void hint(Pass priority, unsigned offset, unsigned bytes, ExtraSpan extraSpan = ExtraSpan::None,
		const char *effect = nullptr)
	{
		if (priority == Remaining || !bytes || offset >= MaxPackBytes || bytes > MaxPackBytes - offset)
			return;
		if (spans && (priority <= Combat || extraSpan != ExtraSpan::None))
		{
			const unsigned first = offset / SpanPageBytes, last = (offset + bytes - 1) / SpanPageBytes;
			if (prioritizeAmbience)
			{
				const auto bits = static_cast<unsigned char>(1 | SpanMap::ambienceFamily(effect));
				for (unsigned i = first; i <= last; ++i) spans->pages[i] |= bits;
			}
			else memset(spans->pages + first, 1, last - first + 1);
			if (extraSpan == ExtraSpan::Ambient && last + 1 > spans->ambientEnd)
				spans->ambientEnd = static_cast<unsigned short>(last + 1);
			if (extraSpan == ExtraSpan::Vehicle && first < spans->firstVehicle)
				spans->firstVehicle = static_cast<unsigned short>(first);
			if (prioritizeReactions && first < spans->firstReaction && reactionSound(effect))
				spans->firstReaction = static_cast<unsigned short>(first);
		}
		const unsigned last = (offset + bytes - 1) / ChunkBytes;
		for (unsigned chunk = offset / ChunkBytes; chunk <= last; ++chunk)
			if (passes[chunk] > priority) passes[chunk] = static_cast<unsigned char>(priority);
	}

	// Only the stock faction openers are requested. A member must fit in
	// full, including the boundary blocks. All other pages stay untouched.
	static constexpr unsigned OpeningChunks = 6;
	void hintOpeningTrack(unsigned offset, unsigned bytes)
	{
		if (!bytes || offset >= MaxPackBytes || bytes > MaxPackBytes - offset) return;
		if ((offset + bytes - 1) / ChunkBytes - offset / ChunkBytes >= OpeningChunks) return;
		hint(Initial, offset, bytes);
	}

	// A new type forces a full tree atlas rebuild. The base art can be
	// warm at map load while later stump and debris tiles are still cold.
	void hintTreeTile(const char *leaf, unsigned offset, unsigned bytes)
	{
		if (!leaf || leaf[0] != 'p' || leaf[1] != 't') return;
		const char *suffix = strrchr(leaf, '.');
		if (!suffix || strcmp(suffix, ".tga")) return;
		hint(Initial, offset, bytes);
	}

	// Account only for pages that will be read. Charge a full chunk for
	// a partial last page and include overlapping members only once.
	unsigned openingCharge() const
	{
		unsigned bytes = 0;
		for (auto pass : passes)
			if (pass == Initial) bytes += ChunkBytes;
		return bytes;
	}

	// Admit the whole tree hint set or skip it for unusual pack layouts.
	// The original lookup still resolves every tile and loose override.
	bool treeBudget() const
	{
		const unsigned bytes = openingCharge();
		return bytes && bytes <= 4 * MiB;
	}

	// Never bridge a hole, even when another member in the pack is hot.
	// Each request has its own stop check and cancellable overlapped read.
	// A short read closes this pack without counting or retrying the run.
	template<class Stop, class Read>
	bool readRange(Pass first, Pass last, bool burst, unsigned bytes, unsigned &completed,
		const Stop &stop, const Read &read, SpanPart part = SpanPart::Whole) const
	{
		if (!bytes || bytes > MaxPackBytes || static_cast<unsigned>(first) >= PassCount ||
			first > last || static_cast<unsigned>(last) >= PassCount) return false;
		const unsigned page = spans ? SpanPageBytes : ChunkBytes;
		const unsigned limit = (burst ? BurstBytes : ChunkBytes) / page;
		const unsigned count = 1 + (bytes - 1) / page;
		unsigned start = 0, stopPage = count;
		if (spans && (part == SpanPart::AmbientRun || part == SpanPart::LaterEffects))
		{
			const unsigned resume = spans->resumePage(count);
			if (part == SpanPart::AmbientRun) stopPage = resume;
			else start = resume;
		}
		else if (spans && part != SpanPart::Whole)
		{
			const unsigned tail = spans->requestStart(spans->firstVehicle, count, limit);
			if (part == SpanPart::VehicleTail) start = tail;
			else
			{
				// Partition only the prefix before the promoted request.
				// Without ambient hints it belongs entirely to combat.
				const unsigned split = spans->ambientEnd ? spans->resumePage(tail) : 0;
				start = part == SpanPart::OtherEffects ? split : 0;
				stopPage = part == SpanPart::OtherEffects ? tail : split;
				if (part == SpanPart::ReactionTail || part == SpanPart::EarlierAmbient)
				{
					// A missing or out-of-prefix hint leaves the entire
					// ambient prefix in its original visit.
					const unsigned cut = spans->requestStart(spans->firstReaction, split, limit);
					if (part == SpanPart::ReactionTail) start = cut;
					else stopPage = cut;
				}
			}
		}
		const auto selected = [&](unsigned i) {
			if (spans) return first == Initial && spans->pages[i] != 0;
			return passes[i] >= first && passes[i] <= last;
		};
		SpanMap::PageRange order[5] = {{start, stopPage}};
		const unsigned ranges = spans && prioritizeAmbience && part == SpanPart::AmbientPrefix
			? spans->ambienceOrder(stopPage, limit, order) : 1;
		for (unsigned n = 0; n < ranges; ++n)
		{
			const unsigned stopAt = order[n].end;
			for (unsigned i = order[n].begin; i < stopAt;)
			{
				const unsigned begin = i++;
				if (!selected(begin)) continue;
				if (stop()) return true;
				while (i < stopAt && i - begin < limit && selected(i)) ++i;
				const unsigned offset = begin * page;
				const unsigned end = i == count ? bytes : i * page;
				const unsigned request = end - offset;
				if (completed > bytes - request || read(offset, request) != request) return false;
				completed += request;
			}
		}
		return true;
	}

	// Use the same page walk for admission and reads, including short tails
	// and the smaller scratch buffer when the burst allocation is unavailable.
	SpanEstimate estimateSpans(unsigned bytes, bool burst) const
	{
		SpanEstimate result;
		if (!spans) return result;
		unsigned end = 0;
		readRange(Initial, Initial, burst, bytes, result.bytes, [] { return false; },
			[&](unsigned offset, unsigned size) {
				if (!result.requests || end != offset) ++result.runs;
				++result.requests;
				end = offset + size;
				return size;
			});
		return result;
	}

	// Reuse this scratch plan only after the admitted plan's last visit.
	// Check the actual read walk against both remaining limits before I/O.
	SpanEstimate prepareResidual(const ReadPlan &base, unsigned length, bool burst,
		unsigned planned, unsigned runs, unsigned remaining)
	{
		if (!spans || !base.spans || !base.residual || spans == base.spans ||
			planned >= MaxSpanBytes || runs >= MaxSpanRuns || !remaining) return {};
		const unsigned room = MaxSpanBytes - planned;
		base.residual->select(*base.spans, *spans, length,
			room < remaining ? room : remaining, MaxSpanRuns - runs);
		const SpanEstimate extra = estimateSpans(length, burst);
		return extra.fits(planned, runs) && extra.bytes <= remaining ? extra : SpanEstimate{};
	}

	template<class Stop, class Read>
	bool readPass(Pass pass, unsigned bytes, unsigned &completed,
		const Stop &stop, const Read &read) const
	{
		return readRange(pass, pass, false, bytes, completed, stop, read);
	}
};

} }
