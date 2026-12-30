#include "Lib/JobSystem.h"
#include "Lib/JobFloatingPointState.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "Lib/ParticleRenderPage.h"
#include "Lib/ParticleOwnerTick.h"
#include "Lib/ParticleEffectStream.h"
#include "Lib/ParticleSystemVisits.h"
#include "Lib/HeightMapTerrainKernel.h"
#include "Lib/RadarOverlayKernel.h"
#include "../TestSupport/LocalCapacityTestLane.h"
#include "W3DDevice/Common/EffectPrepare.h"
#include "W3DDevice/Common/RadarTerrainPrepare.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#if defined(RTS_BUILD_CORE_EXTRAS)
extern "C" void rts_job_system_set_test_fault(unsigned fault, unsigned occurrence);
#endif

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

static ParticleRenderBounds bounds()
{
	ParticleRenderBounds result = { 40.0f, -20.0f, 15.0f, 150.0f, 100.0f, 50.0f };
	return result;
}

static void fillParticles(ParticleRenderBatch &batch)
{
	for (unsigned index = 0; index < batch.count(); ++index)
	{
		ParticleRenderInput &particle = batch.input()[index];
		particle.x = static_cast<Real>(static_cast<int>(index%401)-200);
		particle.y = static_cast<Real>(static_cast<int>(index%307)-150);
		particle.z = static_cast<Real>(static_cast<int>(index%113)-40);
		particle.size = static_cast<Real>(index%17)*0.25f;
		particle.red = static_cast<Real>(index%11)*0.1f;
		particle.green = 0.2f;
		particle.blue = 0.7f;
		particle.alpha = static_cast<Real>(index%5)*0.25f;
		particle.angle = (static_cast<Real>(static_cast<int>(index%1021)-510)/255.0f)*PI;
		particle.personality = index*0x9e3779b9u;
	}
	if (batch.count() != 0)
	{
		batch.input()[0].x = 190.0f;
		batch.input()[0].y = -20.0f;
		batch.input()[0].z = 15.0f;
		batch.input()[0].size = 0.0f; // Inclusive culling boundary.
	}
	if (batch.count() > 1)
	{
		batch.input()[1] = batch.input()[0];
		unsigned nextFloat;
		memcpy(&nextFloat, &batch.input()[1].x, sizeof(nextFloat));
		++nextFloat;
		memcpy(&batch.input()[1].x, &nextFloat, sizeof(nextFloat));
		batch.input()[1].personality = 12345;
	}
}

static ParticleRenderOutput referenceParticle(const ParticleRenderInput &particle,
	const ParticleRenderBounds &box)
{
	ParticleRenderOutput result = {0, 0};
	if (fabs(particle.x-box.centerX) > box.extentX+particle.size) return result;
	if (fabs(particle.y-box.centerY) > box.extentY+particle.size) return result;
	if (fabs(particle.z-box.centerZ) > box.extentZ+particle.size) return result;
	result.visible = 1;
	/* This is the original owner's direct byte conversion. */
	result.angle = static_cast<UnsignedByte>(particle.angle*255.0f/(2.0f*PI));
	return result;
}

struct VisitSystem
{
	unsigned id; // Two distinct systems may have the same restored ID.
	unsigned m_visitSlot;
};

struct VisitFixture
{
	typedef std::list<VisitSystem *> List;
	typedef ParticleSystemVisits<VisitSystem> Order;
	typedef Order::Cursor Cursor;

	List list;
	Order order;
	explicit VisitFixture(unsigned capacity) : order(list) { order.initialize(capacity); }

	void add(VisitSystem *system)
	{
		order.appended(list.insert(list.end(), system));
	}
	void erase(VisitSystem *system)
	{
		for (List::iterator i = list.begin(); i != list.end(); ++i)
			if (*i == system)
			{
				order.removing(i);
				list.erase(i);
				return;
			}
	}
	void reset()
	{
		while (!list.empty()) erase(list.front());
	}
	int matches()
	{
		Cursor cursor(order);
		for (List::iterator i = list.begin(); i != list.end(); )
		{
			CHECK(cursor.current() == *i);
			++i;
			CHECK(cursor.next() == (i == list.end() ? 0 : *i));
			cursor.advance();
		}
		CHECK(!cursor.current() && !cursor.next() && !cursor.hint(1) && !cursor.hint(3));
		return 0;
	}
};

static int particleVisitOrder(unsigned capacity)
{
	VisitFixture f(capacity);
	VisitSystem a = {1,0}, b = {1,0}, c = {2,0}, d = {3,0};
	CHECK(f.matches() == 0);
	f.add(&a); f.add(&b); f.add(&c);
	CHECK(f.matches() == 0);
	{
		VisitFixture::Cursor update(f.order);
		CHECK(update.current() == &a);
		// Prove the fast implementation is actually in use when provisioned.
		CHECK(update.hint(1) == (capacity == 1 ? 0 : &b));
		CHECK(update.hint(2) == (capacity >= 3 ? &c : capacity ? 0 : &b));
		update.advance();
		f.erase(&a);
		f.add(&d);
		CHECK(f.matches() == 0); // Nested walk cannot compact an active prefix.
		CHECK(update.current() == &b && update.next() == &c);
		CHECK(update.hint(1) == (capacity == 2 ? 0 : &c));
		f.erase(&c); f.add(&c); // Same pooled address now belongs at the end.
		CHECK(update.next() == &d);
		// A dense hole drops the update hint. A list cursor follows the new link.
		CHECK(update.hint(1) == (capacity >= 2 ? 0 : &d));
		update.advance();
		f.erase(&b);
		CHECK(update.current() == &d);
		update.advance();
		f.erase(&d);
		CHECK(update.current() == &c);
		update.advance();
		f.add(&a);
		CHECK(!update.current() && !update.hint(1)); // Tail callback did not extend this update.
	}
	CHECK(f.matches() == 0);
	{
		VisitFixture::Cursor render(f.order);
		CHECK(render.current() == &c && render.next() == &a);
		CHECK(render.stillCurrent());
		f.erase(&a);
		CHECK(render.stillCurrent());
		CHECK(!render.next());
		f.add(&b);
		CHECK(render.next() == &b); // Matching-texture lookahead is live.
		render.advance();
		CHECK(render.current() == &b);
		f.add(&d);
		render.advance();
		CHECK(render.current() == &d); // Tail callback extends this render.
		{
			VisitFixture::Cursor nested(f.order);
			CHECK(nested.current() == &c);
			nested.advance();
			f.reset();
			CHECK(!nested.stillCurrent() && !render.stillCurrent());
			f.add(&a); f.add(&b);
			CHECK(!nested.stillCurrent() && !render.stillCurrent());
			CHECK(f.matches() == 0);
			CHECK(nested.current() == &a);
		}
		render.advance();
		CHECK(render.current() == &a && render.next() == &b);
	}
	CHECK(f.matches() == 0);
	f.reset();
	CHECK(f.matches() == 0);
	// A pending draw can remove its caller, then append a different
	// system with the same address and ID. Testing liveness must not
	// consume either the deletion or the replacement registration.
	f.add(&a);
	{
		VisitFixture::Cursor draw(f.order);
		CHECK(draw.current() == &a && draw.stillCurrent());
		f.erase(&a);
		f.add(&a);
		CHECK(!draw.stillCurrent() && !draw.stillCurrent());
		draw.advance();
		CHECK(draw.current() == &a && draw.stillCurrent());
		draw.advance();
		CHECK(!draw.current() && !draw.stillCurrent());
	}
	f.reset();
	// Repeatedly cross the prefix/suffix boundary and reuse freed addresses.
	VisitSystem systems[23] = {};
	bool live[23] = {};
	for (unsigned i = 0; i < 300; ++i)
	{
		const unsigned slot = (17*i+3)%23;
		if (live[slot]) f.erase(&systems[slot]);
		else f.add(&systems[slot]);
		live[slot] = !live[slot];
		CHECK(f.matches() == 0);
	}
	f.reset();
	return f.matches();
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
struct TestPoint
{
	Real x, y, z;
	void Set(Real a, Real b, Real c) { x = a; y = b; z = c; }
};
struct TestColor
{
	Real r, g, b, a;
	void Set(Real red, Real green, Real blue, Real alpha) { r = red; g = green; b = blue; a = alpha; }
};

struct StreamOutput
{
	TestPoint positions[257];
	Real sizes[257];
	TestColor colors[257];
	unsigned char angles[257];
	unsigned ids[257];
};

static int particleEffectStream()
{
	ParticleRenderBatch source;
	CHECK(source.initialize(256));
	fillParticles(source);
	// Try each emitter size at an unaligned output offset with active tail
	// sentinels. The first four inputs include the exact edge and its neighbor.
	ParticleRenderInput *p = source.input();
	const unsigned nanBits = 0x7fc00000;
	memcpy(&p[6].x, &nanBits, sizeof(nanBits));
	const unsigned saved = _mm_getcsr();
	const unsigned modes[] = {_MM_ROUND_NEAREST, _MM_ROUND_UP, _MM_ROUND_DOWN, _MM_ROUND_TOWARD_ZERO};
	for (unsigned pass = 0; pass < 4; ++pass)
	{
		ParticleRenderBounds box = bounds();
		if (pass == 1) box.extentX = box.extentY = box.extentZ = 2000.0f;
		if (pass == 2) box.centerZ = 1000.0f;
		if (pass == 3)
		{
			box.extentX = box.extentY = box.extentZ = 2000.0f;
			p[10].z = -3000.0f; // mixed visibility after two complete groups
		}
		const ParticleEffectStream stream(box);
		for (unsigned mode = 0; mode < 4; ++mode)
		{
			_mm_setcsr(((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | modes[mode]);
			for (unsigned n = 1; n <= 255; ++n)
			{
				const bool streak = ((mode + n) & 1) != 0;
				StreamOutput ref, actual;
				memset(&ref, 0x5a, sizeof(ref));
				memset(&actual, 0x5a, sizeof(actual));
				const int expected = CompactParticleSpan(p, n, box, n, ref.positions + 1, ref.sizes + 1,
					ref.colors + 1, ref.angles + 1, streak ? ref.ids + 1 : 0);
				const int visible = stream.compact(p, n, n, actual.positions + 1, actual.sizes + 1,
					actual.colors + 1, actual.angles + 1, streak ? actual.ids + 1 : 0);
				if (visible != expected || memcmp(&actual, &ref, sizeof(ref)) != 0)
				{
					_mm_setcsr(saved);
					fprintf(stderr, "effect stream mismatch pass %u mode %u count %u\n", pass, mode, n);
					return 1;
				}
			}
		}
	}
	const ParticleEffectStream stream(bounds());
	StreamOutput ref, dst;
	memset(&ref, 0x67, sizeof(ref));
	memset(&dst, 0x67, sizeof(dst));
	_mm_setcsr(saved & ~(_MM_EXCEPT_MASK | _MM_MASK_INVALID));
	const int guarded = stream.compact(p, 4, 4, dst.positions, dst.sizes, dst.colors, dst.angles, 0);
	_mm_setcsr(saved);
	CHECK(guarded == -1);
	CHECK(stream.compact(p, 4, 3, dst.positions, dst.sizes, dst.colors, dst.angles, 0) == -1);
	CHECK(stream.compact(p, 256, 512, dst.positions, dst.sizes, dst.colors, dst.angles, 0) == -1);
	CHECK(stream.compact(0, 4, 4, dst.positions, dst.sizes, dst.colors, dst.angles, 0) == -1);
	CHECK(!memcmp(&dst, &ref, sizeof(ref)));
	return 0;
}

static int particleCompaction()
{
	ParticleRenderPage page;
	ParticleRenderPage::Span pending, live;
	page.initialize(256);
	ParticleRenderBatch source;
	CHECK(source.initialize(256));
	fillParticles(source);
	CHECK(page.reserve(256, pending));
	ParticleRenderInput *points = page.write(pending, 0);
	CHECK(points);
	memcpy(points, source.input(), 256*sizeof(*points));
	page.publish(live, pending, 255, 255);
	TestPoint positions[256];
	TestColor colors[256];
	Real sizes[256];
	unsigned char angles[256];
	unsigned personalities[256];
	ParticleRenderBounds box = bounds();
	const ParticleRenderInput *values = page.read(live, 255);
	CHECK(values);
	for (unsigned pass = 0; pass < 4; ++pass)
	{
		if (pass == 1) box.centerX += 1.0f; // the next float above the inclusive edge
		if (pass == 2) box.centerZ = 1000.0f;
		if (pass == 3) box.extentX = box.extentY = box.extentZ = 2000.0f;
		for (unsigned n = 1; n <= 255; ++n)
		{
			const bool streak = (n & 1) != 0;
			memset(personalities, 0xff, sizeof(personalities));
			memset(angles, 0x55, sizeof(angles));
			const int visible = CompactParticleSpan(values, n, box, n, positions, sizes,
				colors, angles, streak ? personalities : 0);
			CHECK(visible >= 0 && visible <= static_cast<int>(n));
			int expected = 0;
			for (unsigned i = 0; i < n; ++i)
			{
				const ParticleRenderInput &p = values[i];
				const ParticleRenderOutput ref = referenceParticle(p, box);
				if (!ref.visible) continue;
				CHECK(expected < visible);
				CHECK(!memcmp(&positions[expected], &p.x, 3*sizeof(Real)));
				CHECK(!memcmp(&sizes[expected], &p.size, sizeof(Real)));
				CHECK(!memcmp(&colors[expected], &p.red, 4*sizeof(Real)));
				CHECK(angles[expected] == ref.angle);
				CHECK(personalities[expected] == (streak ? p.personality : ~0U));
				++expected;
			}
			CHECK(visible == expected && angles[visible] == 0x55);
		}
	}
	angles[0] = 42;
	const unsigned saved = _mm_getcsr();
	_mm_setcsr((saved & ~_MM_EXCEPT_MASK) & ~_MM_MASK_INVALID);
	const int guarded = CompactParticleSpan(values, 255, box, 255, positions, sizes, colors, angles, 0);
	_mm_setcsr(saved);
	CHECK(guarded == -1);
	CHECK(CompactParticleSpan(values, 255, box, 254, positions, sizes, colors, angles, 0) == -1);
	CHECK(CompactParticleSpan(values, 256, box, 512, positions, sizes, colors, angles, 0) == -1);
	live.invalidate(); // same count, but a callback edited the emitter
	CHECK(CompactParticleSpan(page.read(live, 255), 255, box, 255, positions, sizes,
		colors, angles, 0) == -1);
	CHECK(angles[0] == 42 && !memcmp(points, source.input(), 256*sizeof(*points)));
	return 0;
}
#endif

static int particleKeyTargets()
{
	using namespace rts::particles;
	struct Color { Real red, green, blue; };
	struct AlphaKey { Real value; unsigned frame; } alpha[8];
	struct ColorKey { Color color; unsigned frame; } colors[8];
	const Color black = {0, 0, 0}, white = {1, 1, 1};
	for (unsigned i = 0; i < 8; ++i) {
		Real x = static_cast<Real>(i) / 8.0f;
		alpha[i] = {x, i * 2};
		colors[i] = {{x, 1.0f - x, 2.0f * x}, i * 2};
	}
	Real a;
	Color c;
	int target = 1;
	for (; target < 8; ++target) {
		CHECK(HasTarget(alpha, target) && HasTarget(colors, target));
		AlphaRate(alpha, target, a);
		ColorRate(colors, target, c);
		CHECK(a == 0.0625f && c.red == a && c.green == -a && c.blue == 0.125f);
		CHECK(!InvisibleColor(colors, target, black, false));
		CHECK(!InvisibleColor(colors, target, white, true));
	}
	// The last key advances the target to eight with no zero-frame sentinel.
	// A zero frame or an invalid snapshot index also ends interpolation.
	alpha[6].frame = colors[6].frame = 0;
	const int exhausted[] = {target, 6, -1, 0, INT_MIN, INT_MAX};
	for (int index : exhausted) {
		CHECK(!HasTarget(alpha, index) && !HasTarget(colors, index));
		a = 1;
		c = white;
		AlphaRate(alpha, index, a);
		ColorRate(colors, index, c);
		CHECK(!a && !c.red && !c.green && !c.blue);
		CHECK(InvisibleColor(colors, index, black, false));
		CHECK(InvisibleColor(colors, index, white, true));
		Color edge = {0, 0.01f, 0};
		CHECK(!InvisibleColor(colors, index, edge, false));
		edge = {1, 1, 0.99f};
		CHECK(!InvisibleColor(colors, index, edge, true));
	}
	return 0;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static int particleColorTrack()
{
	using namespace rts::particles;
	struct Color { Real red, green, blue; };
	struct Key { Color color; unsigned frame; };
	const Color black = {0, 0, 0}, white = {1, 1, 1};
	Key keys[] = { {black, 0}, {white, 4}, {black, 8}, {white, 12} };
	Color color = black, rate = {0.25f, -0.25f, 0.5f};
	int target = 1;
	unsigned created = UINT_MAX - 2, now = 0, calls = 0;
	const auto frame = [&] { ++calls; return now; };
	// Three elapsed frames after wrap, then exactly four. Do not snap
	// the accumulated color to the key or clamp channels before the read.
	CHECK(AdvanceColorTrack(keys, target, color, rate, created, frame));
	CHECK(target == 1 && calls == 1 && color.red == 0.25f && color.green == -0.25f);
	++now;
	CHECK(AdvanceColorTrack(keys, target, color, rate, created, frame));
	CHECK(target == 2 && calls == 2 && color.green == -0.5f && rate.red == -0.25f);

	// A synchronous reload keeps the same index but replaces the time
	// origin and the pending frame. A stale read of either would advance.
	now = 20;
	CHECK(AdvanceColorTrack(keys, target, color, rate, created, [&] {
		++calls;
		created = 10;
		keys[2].frame = 11;
		return now;
	}));
	CHECK(target == 2 && calls == 3);
	keys[2].frame = 8;

	// A virtual frame read can recursively step the same particle. When
	// the inner update reaches the final key, the outer update must see it.
	now = 22;
	bool inner = false;
	const bool active = AdvanceColorTrack(keys, target, color, rate, created, [&] {
		++calls;
		inner = AdvanceColorTrack(keys, target, color, rate, created, frame);
		return now;
	});
	CHECK(inner && !active && target == 4 && calls == 5);
	CHECK(!rate.red && !rate.green && !rate.blue);
	CHECK(InvisibleColor(active, black, false) && InvisibleColor(active, white, true));
	CHECK(!AdvanceColorTrack(keys, target, color, rate, created, frame) && calls == 5);

	for (int exhausted : {0, -1, 4, INT_MAX})
	{
		target = 1;
		rate = white;
		color = black;
		bool observed = false;
		const bool pending = AdvanceColorTrack(keys, target, color, rate, created, [&] {
			observed = color.red == 1 && color.green == 1 && color.blue == 1;
			target = exhausted;
			color = black;
			return now;
		});
		CHECK(observed && !pending && target == exhausted && !rate.red && !rate.green && !rate.blue);
		CHECK(InvisibleColor(pending, color, false));
	}
	target = 1;
	CHECK(!AdvanceColorTrack(keys, target, color, rate, created, [&] {
		++calls;
		keys[1].frame = 0;
		return now;
	}));
	CHECK(target == 1 && calls == 6);
	rate = white;
	CHECK(!AdvanceColorTrack(keys, target, color, rate, created, frame));
	CHECK(target == 1 && calls == 6 && !rate.red && !rate.green && !rate.blue);
	CHECK(color.red == 1 && color.green == 1 && color.blue == 1);
	return 0;
}
#endif

#if defined(_WIN64)
static int particlePublication()
{
	typedef ParticleRenderPage::CaptureState State;
	ParticleRenderPage page;
	page.initialize(12);
	State state, other;
	ParticleRenderPage::Span live, pending, independent;
	{
		State::Scope walk(state, live);
		CHECK(page.reserve(2, pending));
		ParticleRenderInput *first = page.write(pending, 0);
		CHECK(first);
		first->personality = 1;
		// The second update changes a value on the already copied first.
		state.invalidate(live);
		CHECK(page.write(pending, 1));
		if (walk.canPublish()) page.publish(live, pending, 2, 2);
		CHECK(!walk.canPublish() && !page.read(live, 2));
	}
	{
		State::Scope walk(state, live);
		CHECK(page.reserve(2, pending));
		CHECK(page.write(pending, 0));
		state.removed(live, true); // Current particle expired before capture.
		CHECK(walk.canPublish());
		page.publish(live, pending, 1, 1);
		CHECK(page.read(live, 1));
	}
	{
		State::Scope walk(state, live);
		CHECK(!page.read(live, 1));
		{
			State::Scope separate(other, independent);
			CHECK(separate.canPublish() && walk.canPublish());
			other.removed(independent, false); // A callback removed a member.
			CHECK(!separate.canPublish() && walk.canPublish());
		}
		{
			State::Scope nested(state, live);
			CHECK(!nested.canPublish() && !walk.canPublish());
		}
		CHECK(!walk.canPublish()); // The nested return cannot clear cancellation.
	}
	{
		State::Scope next(state, live);
		CHECK(next.canPublish()); // A new walk in this same epoch can succeed.
	}
	return 0;
}
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static int particleOwnerTick()
{
	struct Node {
		ParticleRenderInput data;
		Node *m_systemNext;
		const ParticleRenderInput *getPosition() const { return &data; }
		const ParticleRenderInput *getColor() const { return &data; }
		Real getSize() const { return data.size; }
		Real getAlpha() const { return data.alpha; }
		Real getAngle() const { return data.angle; }
		unsigned getPersonality() const { return data.personality; }
	};
	typedef ParticleRenderPage::SurvivorWriter Writer;
	ParticleRenderPage page;
	ParticleRenderPage::Span live, nested;
	ParticleRenderBatch source;
	const unsigned limit = 255;
	CHECK(source.initialize(limit));
	fillParticles(source);
	Node d{source.input()[3], nullptr}, c{source.input()[2], &d};
	Node b{source.input()[1], &c}, a{source.input()[0], &b};
	page.initialize(5);
	Writer outer(page, 4);
	unsigned events = 0;
	rts::particles::TickSurvivors(&a, outer, [&](Node &particle) {
		if (&particle == &a) {
			events = events * 10 + 1;
			// A nested walk gets its own range. This callback also changes
			// the live successor and the value to be captured.
			Writer inner(page, 1);
			inner.append(b);
			inner.publish(nested, 1);
			a.m_systemNext = &c;
			a.data.size = -0.0f;
			a.data.green = -0.5f;
			return true;
		}
		events = events * 10 + (&particle == &c ? 3 : &particle == &d ? 4 : 2);
		return &particle != &c;
	}, [&](Node *dead) {
		events = events * 10 + (dead == &c ? 9 : 8);
		dead->m_systemNext = nullptr;
		d.data.personality = ~0u;
	});
	CHECK(events == 1394);
	outer.publish(live, 2);
	const ParticleRenderInput *captured = page.read(live, 2);
	CHECK(captured && !memcmp(captured, &a.data, sizeof(a.data)));
	CHECK(!memcmp(captured + 1, &d.data, sizeof(d.data)));
	CHECK(page.read(nested, 1) == captured + 4);
	CHECK(!memcmp(captured + 4, &b.data, sizeof(b.data)));

	// A failed reservation still visits and destroys particles in order.
	Writer full(page, 1);
	events = 0;
	rts::particles::TickSurvivors(&a, full, [&](Node &particle) {
		events = events * 10 + (&particle == &a ? 1 : 3);
		return &particle == &a;
	}, [&](Node *) { events = events * 10 + 9; });
	CHECK(events == 139);
	full.publish(live, 1);
	CHECK(!page.read(live, 1) && page.read(nested, 1) == captured + 4);

	// Reset inside the second update. A stale writer must not overwrite
	// the new page, including at exactly the same offset and length.
	page.beginTick();
	Writer stale(page, 2);
	rts::particles::TickSurvivors(&a, stale, [&](Node &particle) {
		if (&particle == &c) {
			page.beginTick();
			Writer replacement(page, 2);
			replacement.append(b);
			replacement.append(d);
			replacement.publish(nested, 2);
		}
		return true;
	}, [](Node *) {});
	stale.publish(live, 2);
	captured = page.read(nested, 2);
	CHECK(captured && !page.read(live, 2));
	CHECK(!memcmp(captured, &b.data, sizeof(b.data)));
	CHECK(!memcmp(captured + 1, &d.data, sizeof(d.data)));
	Writer shortRange(page, 1);
	shortRange.append(a);
	shortRange.append(b);
	shortRange.publish(live, 2);
	CHECK(!page.read(live, 2));
	Writer empty(page, 0);
	empty.publish(nested, 0);
	CHECK(!page.read(nested, 0));

	// A setter reached from the second particle invalidates the first
	// particle's copy without changing the count, topology or page epoch.
	ParticleRenderPage::CaptureState state;
	{
		ParticleRenderPage::CaptureState::Scope walk(state, live);
		Writer interrupted(page, 2);
		rts::particles::TickSurvivors(&a, interrupted, [&](Node &particle) {
			if (&particle == &c) {
				state.invalidate(live);
				a.data.green = 1.0f;
				++a.data.personality;
			}
			return true;
		}, [](Node *) {});
		if (walk.canPublish()) interrupted.publish(live, 2);
		CHECK(!walk.canPublish() && !page.read(live, 2));
	}

	// Compare with the ordinary reservation/write/publication sequence
	// at the largest eligible emitter, including all or no particles dying.
	ParticleRenderPage ordinary, fused;
	ordinary.initialize(limit);
	fused.initialize(limit);
	Node row[limit];
	for (unsigned mode = 0; mode != 3; ++mode) {
		ordinary.beginTick();
		fused.beginTick();
		ParticleRenderPage::Span pending, expected;
		CHECK(ordinary.reserve(limit, pending));
		Writer writer(fused, limit);
		unsigned kept = 0;
		for (unsigned i = 0; i < limit; ++i) {
			row[i].data = source.input()[i];
			row[i].m_systemNext = i + 1 < limit ? row + i + 1 : nullptr;
			if (mode == 2 || (mode == 1 && i % 3 == 0)) continue;
			ParticleRenderInput *slot = ordinary.write(pending, kept++);
			CHECK(slot);
			*slot = row[i].data;
		}
		unsigned visited = 0, deaths = 0;
		rts::particles::TickSurvivors(row, writer, [&](Node &) {
			const unsigned index = visited++;
			return mode == 0 || (mode == 1 && index % 3 != 0);
		}, [&](Node *dead) {
			dead->m_systemNext = nullptr;
			++deaths;
		});
		CHECK(visited == limit && deaths == limit - kept);
		ordinary.publish(expected, pending, kept, kept);
		writer.publish(live, kept);
		const ParticleRenderInput *reference = ordinary.read(expected, kept);
		captured = fused.read(live, kept);
		if (kept)
			CHECK(captured && reference && !memcmp(captured, reference, kept * sizeof(*captured)));
		else
			CHECK(!captured && !reference);
	}
	return 0;
}
#endif

static int particleTickCapture()
{
	ParticleRenderPage page, other;
	ParticleRenderPage::Span pending, first, second;
	CHECK(!page.reserve(1, pending) && !page.read(first, 1));
	page.initialize(5);
	CHECK(!page.reserve(0, pending) && !page.reserve(6, pending));
	ParticleRenderBatch source;
	CHECK(source.initialize(3));
	fillParticles(source);
	CHECK(page.reserve(3, pending));
	ParticleRenderInput *values = page.write(pending, 0);
	CHECK(values != 0 && page.write(pending, 1) == values+1 && !page.write(pending, 3));
	// One death between two survivors leaves the remaining list in order.
	values[0] = source.input()[1];
	values[1] = source.input()[2];
	page.publish(first, pending, 2, 2);
	CHECK(page.read(first, 2) == values && !page.read(first, 1) && !other.read(first, 2));
	CHECK(memcmp(values, source.input()+1, 2*sizeof(*values)) == 0);
	// A second camera uses the same values with live culling and angles.
	ParticleRenderBounds camera = bounds();
	CHECK(!referenceParticle(page.read(first, 2)[0], camera).visible);
	camera.centerX += 1.0f;
	CHECK(referenceParticle(page.read(first, 2)[0], camera).visible);
	CHECK(memcmp(values, source.input()+1, 2*sizeof(*values)) == 0);

	CHECK(page.reserve(2, pending));
	ParticleRenderInput *tail = page.write(pending, 0);
	CHECK(tail == values+3);
	tail[0] = source.input()[0];
	page.publish(second, pending, 1, 2);
	CHECK(!page.read(second, 2));
	page.publish(second, pending, 3, 3);
	CHECK(!page.read(second, 3));
	page.publish(second, pending, 1, 1);
	CHECK(page.read(second, 1) == tail);
	CHECK(!page.reserve(1, pending) && page.read(first, 2) == values);
	// An edit or a remove/add replacement invalidates even at equal count.
	first.invalidate();
	CHECK(!page.read(first, 2) && page.read(second, 1) == tail);
	page.beginTick();
	CHECK(!page.read(second, 1));
	CHECK(page.reserve(5, pending) && page.write(pending, 0) == values);
	page.beginTick();
	CHECK(!page.write(pending, 0));
	page.publish(first, pending, 2, 2);
	CHECK(!page.read(first, 2)); // stale publication after reset
	return 0;
}

static int particleParity(RadarTerrainPrepareService &service, unsigned count)
{
	ParticleRenderBatch batch;
	CHECK(batch.initialize(count));
	fillParticles(batch);
	std::vector<ParticleRenderOutput> expected(count);
	std::vector<ParticleRenderInput> captured(count);
	for (unsigned index = 0; index < count; ++index)
	{
		expected[index] = referenceParticle(batch.input()[index], bounds());
		captured[index] = batch.input()[index];
	}
	bool parallel = true;
	CHECK(batch.run(bounds(), service, &parallel));
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
	CHECK(!service.hasLease());
	if (count < 256) CHECK(!parallel);
	if (count != 0)
	{
		CHECK(memcmp(batch.output(), &expected[0], count*sizeof(ParticleRenderOutput)) == 0);
		CHECK(memcmp(batch.input(), &captured[0], count*sizeof(ParticleRenderInput)) == 0);
		// Preserve source identity under the owner's stable 512-visible cap.
		unsigned visible = 0;
		unsigned referenceVisible = 0;
		for (unsigned index = 0; index < count; ++index)
		{
			if (batch.output()[index].visible && visible < 512) ++visible;
			if (expected[index].visible && referenceVisible < 512) ++referenceVisible;
			CHECK(visible == referenceVisible);
		}
		ParticleRenderInput *storage = batch.input();
		const ParticleRenderOutput saved = batch.output()[0];
		batch.input()[0].x = 99999.0f;
		CHECK(memcmp(&saved, batch.output(), sizeof(saved)) == 0);
		CHECK(batch.initialize(count));
		CHECK(batch.input() == storage); // No same-size frame allocation.
		CHECK(batch.run(bounds(), service));
		CHECK(batch.output()[0].visible == 0);
	}
	return 0;
}

static void fillWater(WaterMeshBatch &batch)
{
	WaterMeshSnapshot &snapshot = batch.snapshot();
	snapshot.cellSizeX = 10.0f;
	snapshot.uScale = 0.03437f;
	snapshot.diffuse = 0x8fc08734u;
	for (unsigned row = 0; row < snapshot.height; ++row)
	{
		batch.rows()[row].y = static_cast<Real>(row)*10.0f;
		batch.rows()[row].v1 = 0.125f+static_cast<Real>(row)*0.017f;
		batch.rows()[row].v2 = (static_cast<Real>(row)+0.5f)*0.2f+static_cast<Real>(row)*0.06f;
		for (unsigned column = 0; column < snapshot.width; ++column)
			batch.heights()[row*snapshot.width+column] = static_cast<Real>((row*17+column*7)%101)*0.125f;
	}
}

static std::vector<WaterMeshVertex> referenceWater(const WaterMeshSnapshot &snapshot)
{
	std::vector<WaterMeshVertex> result(snapshot.width*snapshot.height);
	for (unsigned row = 0; row < snapshot.height; ++row)
		for (unsigned column = 0; column < snapshot.width; ++column)
		{
			WaterMeshVertex &vertex = result[row*snapshot.width+column];
			const Real x = static_cast<Real>(column)*snapshot.cellSizeX;
			vertex.x = x;
			vertex.y = snapshot.rows[row].y;
			vertex.z = snapshot.heights[row*snapshot.width+column];
			vertex.diffuse = snapshot.diffuse;
			vertex.u1 = static_cast<Real>(column)*snapshot.uScale;
			vertex.v1 = snapshot.rows[row].v1;
			vertex.u2 = static_cast<Real>(column)*snapshot.cellSizeX/50.0f;
			vertex.v2 = snapshot.rows[row].v2;
		}
	return result;
}

static int waterParity(RadarTerrainPrepareService &service, unsigned width, unsigned height)
{
	WaterMeshBatch batch;
	CHECK(batch.initialize(width, height));
	fillWater(batch);
	const std::vector<WaterMeshVertex> expected = referenceWater(batch.snapshot());
	bool parallel = false;
	CHECK(batch.run(service, &parallel));
	CHECK(memcmp(batch.output(), &expected[0], expected.size()*sizeof(WaterMeshVertex)) == 0);
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
	CHECK(!service.hasLease());
	Real *heights = batch.heights();
	batch.heights()[0] += 42.0f;
	CHECK(batch.output()[0].z == expected[0].z);
	CHECK(batch.initialize(width, height));
	CHECK(batch.heights() == heights);
	CHECK(batch.run(service));
	CHECK(batch.output()[0].z == expected[0].z+42.0f);
	return 0;
}

static int invalidAndRanges(RadarTerrainPrepareService &service)
{
	ParticleRenderBatch particles;
	CHECK(!particles.run(bounds(), service));
	CHECK(!particles.initialize(PARTICLE_RENDER_MAX_COUNT+1));
	CHECK(particles.initialize(32));
	fillParticles(particles);
	ParticleRenderOutput guarded[34];
	memset(guarded, 0x6a, sizeof(guarded));
	CHECK(PrepareParticleRenderRange(particles.input(), guarded+1, 32, bounds(), 7, 21));
	for (unsigned index = 0; index < 34; ++index)
		if (index < 8 || index >= 22) CHECK(guarded[index].visible == 0x6a6a6a6au);
	CHECK(!PrepareParticleRenderRange(particles.input(), guarded+1, 32, bounds(), 22, 33));
	CHECK(!PrepareParticleRenderRange(particles.input(),
		reinterpret_cast<ParticleRenderOutput *>(particles.input()), 32, bounds(), 0, 32));
	CHECK(PrepareParticleRenderRange(0, 0, 0, bounds(), 0, 0));
	WaterMeshBatch water;
	CHECK(!water.initialize(UINT_MAX, 2));
	CHECK(!water.initialize(0, 2));
	CHECK(water.initialize(7, 9));
	fillWater(water);
	std::vector<WaterMeshVertex> output(7*9+2);
	memset(&output[0], 0x6a, output.size()*sizeof(WaterMeshVertex));
	CHECK(PrepareWaterMeshRows(water.snapshot(), &output[1], 2, 6));
	for (unsigned waterIndex = 0; waterIndex < output.size(); ++waterIndex)
		if (waterIndex < 1+7*2 || waterIndex >= 1+7*6) CHECK(output[waterIndex].diffuse == 0x6a6a6a6au);
	const unsigned width = water.snapshot().width;
	water.snapshot().width = UINT_MAX;
	CHECK(!water.run(service));
	water.snapshot().width = width;
	water.snapshot().uScale = 1048577.0f;
	CHECK(!water.run(service));
	return 0;
}

static int failureRecovery(RadarTerrainPrepareService &service)
{
	ParticleRenderBatch particles;
	CHECK(particles.initialize(8192));
	fillParticles(particles);
	CHECK(service.tryAcquire(99));
	bool parallel = true;
	CHECK(particles.run(bounds(), service, &parallel));
	CHECK(!parallel && service.activeConsumer() == 99);
	service.release(99);
	WaterMeshBatch water;
	CHECK(water.initialize(128, 128));
	fillWater(water);
	const std::vector<WaterMeshVertex> expected = referenceWater(water.snapshot());
	// A failed late stripe must never be reported as a publishable frame.
	const unsigned nanBits = 0x7fc00000u;
	const unsigned last = water.snapshot().width*water.snapshot().height-1;
	const Real savedHeight = water.heights()[last];
	memcpy(&water.heights()[last], &nanBits, sizeof(nanBits));
	CHECK(!water.run(service));
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
	CHECK(!service.hasLease());
	water.heights()[last] = savedHeight;
	CHECK(water.run(service));
	CHECK(memcmp(water.output(), &expected[0], expected.size()*sizeof(WaterMeshVertex)) == 0);
#if defined(RTS_BUILD_CORE_EXTRAS)
	for (unsigned fault = 1; fault <= 2; ++fault)
	{
		ParticleRenderBatch failedParticles;
		rts_effect_prepare_set_test_fault(fault);
		CHECK(!failedParticles.initialize(100));
		CHECK(!failedParticles.run(bounds(), service));
		CHECK(failedParticles.initialize(100));
		WaterMeshBatch failedWater;
		rts_effect_prepare_set_test_fault(fault);
		CHECK(!failedWater.initialize(10, 10));
		CHECK(!failedWater.run(service));
		CHECK(failedWater.initialize(10, 10));
	}
	rts_radar_terrain_prepare_set_test_fault(RADAR_TERRAIN_PREPARE_TEST_FAIL_TASK_ALLOCATION, 1);
	CHECK(water.run(service));
	CHECK(memcmp(water.output(), &expected[0], expected.size()*sizeof(WaterMeshVertex)) == 0);
	const unsigned faults[] = {4, 5, 6}; // Group, handle, atomic batch admission.
	for (unsigned index = 0; index < sizeof(faults)/sizeof(faults[0]); ++index)
	{
		rts_job_system_set_test_fault(faults[index], 1);
		CHECK(water.run(service));
		CHECK(memcmp(water.output(), &expected[0], expected.size()*sizeof(WaterMeshVertex)) == 0);
		CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
		CHECK(!service.hasLease());
	}
	rts_job_system_set_test_fault(0, 0);
#endif
	CHECK(rts::JobSystem::instance().metrics().serialFallbackCount != 0);
	return 0;
}

static int terrainAdmission()
{
	HeightMapTerrainCellInput cells[8];
	HeightMapTerrainVertex expected[32], actual[32];
	HeightMapTerrainSnapshot snapshot;
	memset(cells, 0, sizeof(cells));
	memset(&snapshot, 0, sizeof(snapshot));
	snapshot.width=2; snapshot.height=4; snapshot.cellCount=8;
	snapshot.cells=cells; snapshot.cellRowStrideBytes=2*sizeof(cells[0]);
	snapshot.mapXYFactor=10.0f; snapshot.mapHeightScale=0.625f;
	snapshot.terrainAmbient.red=0.3f; snapshot.terrainAmbient.green=0.5f;
	snapshot.terrainAmbient.blue=0.7f;
	snapshot.outputStrideBytes=8*sizeof(expected[0]);
	snapshot.outputCapacityBytes=sizeof(expected);
	snapshot.batchBytes=sizeof(cells)+sizeof(expected);
	for (unsigned index=0; index<8; ++index)
		for (unsigned corner=0; corner<4; ++corner)
		{
			cells[index].x[corner]=static_cast<Real>(index)*10.0f;
			cells[index].y[corner]=static_cast<Real>(corner)*10.0f;
			cells[index].vertexHeight[corner]=static_cast<UnsignedByte>(index*3+corner);
			cells[index].alpha[corner]=static_cast<UnsignedByte>(index*19+corner);
			cells[index].flip=static_cast<UnsignedByte>(index%2);
		}
	CHECK(PrepareHeightMapTerrainRows(snapshot, expected, 0, 4));
	CHECK(ValidateHeightMapTerrainInput(snapshot, actual));
	CHECK(PrepareValidatedHeightMapTerrainRows(snapshot, actual, 0, 1));
	CHECK(PrepareValidatedHeightMapTerrainRows(snapshot, actual, 1, 3));
	CHECK(PrepareValidatedHeightMapTerrainRows(snapshot, actual, 3, 4));
	CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
	CHECK(ValidatePreparedHeightMapTerrainOutput(snapshot, actual));
	const unsigned nanBits=0x7fc00000u;
	memcpy(&cells[7].x[3], &nanBits, sizeof(nanBits));
	CHECK(!ValidateHeightMapTerrainInput(snapshot, actual));
	memset(actual, 0x6a, sizeof(actual));
	// The public/reference API still rejects invalid cells outside its slice.
	CHECK(!PrepareHeightMapTerrainRows(snapshot, actual, 0, 1));
	for (unsigned vertex=0; vertex<32; ++vertex) CHECK(actual[vertex].diffuse == 0x6a6a6a6au);
	return 0;
}

static int shroudOrder()
{
	const unsigned width = 31, height = 27, stride = width*4+8;
	std::vector<unsigned char> actual(stride*height, 0x6a), expected(actual);
	RadarShroudOverlayCommand commands[] = {
		{-50,-10,40,30,0x80abcdefu}, {3,4,25,21,0x12345678u},
		{0,13,30,13,0x99887766u}, {INT_MIN,INT_MIN,0,0,0xff001122u},
		{28,25,INT_MAX,INT_MAX,0x11223344u}, {5,7,4,7,0xffffffffu}
	};
	RadarShroudOverlaySnapshot snapshot;
	snapshot.width=width; snapshot.height=height; snapshot.bytesPerPixel=4;
	snapshot.formatCode=RADAR_OVERLAY_FORMAT_A8R8G8B8; snapshot.rowBytes=stride;
	snapshot.commandCount=snapshot.commandCapacity=sizeof(commands)/sizeof(commands[0]);
	snapshot.commands=commands; snapshot.output=&actual[0];
	for (unsigned row=0; row<height; ++row)
		for (unsigned command=0; command<snapshot.commandCount; ++command)
			for (unsigned column=0; column<width; ++column)
			{
				const RadarShroudOverlayCommand &item=commands[command];
				if (static_cast<int>(row)<item.minY || static_cast<int>(row)>item.maxY ||
					static_cast<int>(column)<item.minX || static_cast<int>(column)>item.maxX) continue;
				for (unsigned byte=0; byte<4; ++byte)
					expected[row*stride+column*4+byte]=static_cast<unsigned char>(item.packedColor>>(byte*8));
			}
	CHECK(PackRadarShroudRows(snapshot, 0, 9));
	CHECK(PackRadarShroudRows(snapshot, 9, height));
	CHECK(actual == expected);
	return 0;
}

static int floatingPointParity(RadarTerrainPrepareService &service)
{
#if defined(_WIN32) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
	// Workers were started before this intentionally non-default owner mode.
	// The guard also restores state if an assertion returns early.
	const rts::JobFloatingPointState saved;
	rts::JobFloatingPointScope restore(saved);
	const unsigned originalMxcsr = _mm_getcsr();
#if !defined(_WIN64)
	_controlfp(_PC_53 | _RC_UP, _MCW_PC | _MCW_RC);
#endif
	const unsigned altered = (originalMxcsr & ~0x6000u) | 0x4000u | 0x8000u;
	_mm_setcsr(altered);
	CHECK(particleParity(service, 65536) == 0);
	WaterMeshBatch water;
	CHECK(water.initialize(512, 128));
	fillWater(water);
	water.snapshot().cellSizeX = 1.0e-38f; // FTZ-sensitive vertex arithmetic.
	water.snapshot().uScale = 0.1f; // Inexact products expose RC_UP differences.
	const std::vector<WaterMeshVertex> expected = referenceWater(water.snapshot());
	CHECK(water.run(service));
	CHECK(memcmp(water.output(), &expected[0], expected.size()*sizeof(WaterMeshVertex)) == 0);
	CHECK((_mm_getcsr() & 0xffc0u) == (altered & 0xffc0u));
#if !defined(_WIN64)
	CHECK((_controlfp(0, 0) & (_MCW_PC | _MCW_RC)) == (_PC_53 | _RC_UP));
#endif
	CHECK(rts::JobSystem::instance().outstandingJobCount() == 0);
#else
	(void)service; // VC6 runs the reference kernel inline on the same owner.
#endif
	return 0;
}

class SerialRowProbe : public RadarPrepareRowWork
{
public:
	SerialRowProbe() : calls(0), rows(0) {}
	virtual bool executeRows(unsigned begin, unsigned end)
	{
		++calls;
		rows += end-begin;
		return true;
	}
	unsigned calls, rows;
};

static int serialPolicy()
{
	CHECK(rts::SetPipelineExecutionMode("serial"));
	rts::JobSystem &system = rts::JobSystem::instance();
	CHECK(!system.isRunning());
	RadarTerrainPrepareService service;
	CHECK(service.initialize(2, 128));
	CHECK(service.warmup());
	CHECK(!system.isRunning());
	CHECK(particleParity(service, 65536) == 0);
	CHECK(waterParity(service, 512, 256) == 0);
	CHECK(terrainAdmission() == 0);
	CHECK(shroudOrder() == 0);
	SerialRowProbe work;
	CHECK(service.tryAcquire(77));
	bool parallel = true;
	CHECK(service.runRows(work, 0, 2048, &parallel));
	CHECK(!parallel && work.calls == 1 && work.rows == 2048);
	service.release(77);
	CHECK(!system.isRunning());
	CHECK(system.metrics().submittedJobCount == 0);
	service.shutdown();
	puts("effect preparation serial policy uses no compute jobs");
	return 0;
}

int main(int argc, char **argv)
{
	bool localCapacity = false;
	bool serialPipelines = false;
	if (!rts_test::ParseTestCapacityLane(argc, argv, &localCapacity,
		&serialPipelines, "--serial"))
	{
		fprintf(stderr, "Usage: effect_prepare_tests "
			"[--local-capacity|--external-qualification] [--serial]\n");
		return 2;
	}
	rts_test::PrintTestCapacityLane(localCapacity);
	CHECK(particleKeyTargets() == 0);
#if defined(_WIN64)
	CHECK(particlePublication() == 0);
#endif
	CHECK(particleTickCapture() == 0);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	CHECK(particleColorTrack() == 0);
	CHECK(particleOwnerTick() == 0);
	CHECK(particleCompaction() == 0);
	CHECK(particleEffectStream() == 0);
#endif
	const unsigned visitCapacities[] = {0,1,2,3,8,32};
	for (unsigned i = 0; i < sizeof(visitCapacities)/sizeof(visitCapacities[0]); ++i)
		CHECK(particleVisitOrder(visitCapacities[i]) == 0);
	if (serialPipelines)
		return serialPolicy();
	const unsigned workers[] = {1,2,4,8,16,0};
	const unsigned counts[] = {0,1,127,256,4096,65536};
	rts::JobSystem &system = rts::JobSystem::instance();
	for (unsigned worker = 0; worker < sizeof(workers)/sizeof(workers[0]); ++worker)
	{
		const unsigned effectiveWorkerCount =
			rts_test::ResolveActualWorkerCount(workers[worker], localCapacity);
		rts_test::PrintWorkerCountSubstitution("effect preparation",
			workers[worker], effectiveWorkerCount, localCapacity);
		rts::JobSystemConfig config = rts::JobSystem::startupConfig();
		config.workerCount = effectiveWorkerCount;
		config.queueCapacity = 1024;
		config.pinWorkers = false;
		CHECK(system.start(config));
		RadarTerrainPrepareService service;
		CHECK(service.initialize(2, 128));
		for (unsigned count = 0; count < sizeof(counts)/sizeof(counts[0]); ++count)
			CHECK(particleParity(service, counts[count]) == 0);
		CHECK(waterParity(service, 1, 1) == 0);
		CHECK(waterParity(service, 7, 3) == 0);
		CHECK(waterParity(service, 127, 257) == 0);
		CHECK(waterParity(service, 512, 256) == 0);
		CHECK(invalidAndRanges(service) == 0);
		CHECK(failureRecovery(service) == 0);
		CHECK(floatingPointParity(service) == 0);
		const rts::JobSystemMetrics metrics = system.metrics();
		printf("effect workers=%u actual=%u submitted=%u active=%u fallback=%u\n",
			workers[worker], system.workerCount(), static_cast<unsigned>(metrics.submittedJobCount),
			metrics.maximumActiveWorkers, static_cast<unsigned>(metrics.serialFallbackCount));
#if !defined(_MSC_VER) || _MSC_VER >= 1300
		if (workers[worker] >= 4) CHECK(metrics.maximumActiveWorkers > 2);
#endif
		service.shutdown();
		CHECK(system.outstandingJobCount() == 0);
		system.shutdown();
	}
	CHECK(shroudOrder() == 0);
	CHECK(terrainAdmission() == 0);
	puts("effect preparation parity, range, allocation, admission and lifetime checks passed");
	return 0;
}
