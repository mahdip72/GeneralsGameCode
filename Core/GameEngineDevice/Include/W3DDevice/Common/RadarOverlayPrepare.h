/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
**
** This program is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 3 of the License, or
** (at your option) any later version.
*/

#pragma once

#include "Lib/RadarOverlayKernel.h"
#include "W3DDevice/Common/RadarTerrainPrepare.h"
#include <string.h>

/*
 * Owner-side storage for one complete object-overlay preparation batch.
 *
 * The command array and tight output buffer are owned by this object and are
 * borrowed by the D3D-free serial/row kernels only while the owner keeps the
 * batch alive.  No live engine, surface, texture, or task pointer is stored.
 */
class RadarObjectOverlayBatch
{
public:
	/* Commands plus output are bounded together for one owner batch. */
	enum { MAX_BYTES = 2u * 1024u * 1024u };

	RadarObjectOverlayBatch();
	~RadarObjectOverlayBatch();

	/* Allocate an empty command array and tight output for one format. */
	bool initialize(unsigned width, unsigned height, unsigned formatCode,
		unsigned commandCapacity);
	void reset();

	/* Append only complete POD commands; the array never grows implicitly. */
	bool append(const RadarObjectOverlayCommand &command);
	bool append(Int x, Int y, unsigned packedColor);

	bool isAllocated() const;
	bool isFull() const;
	unsigned commandCount() const;
	unsigned commandCapacity() const;

	const RadarObjectOverlaySnapshot &snapshot() const;
	unsigned char *output();
	const unsigned char *output() const;

private:
	RadarObjectOverlayBatch(const RadarObjectOverlayBatch &);
	RadarObjectOverlayBatch &operator=(const RadarObjectOverlayBatch &);

	RadarObjectOverlaySnapshot m_snapshot;
	RadarObjectOverlayCommand *m_commands;
	unsigned char *m_output;
	bool m_initialized;
};

enum RadarOverlayPublication
{
	RADAR_OVERLAY_FALLBACK,
	RADAR_OVERLAY_UNCHANGED,
	RADAR_OVERLAY_PUBLISHED,
	RADAR_OVERLAY_FAILED
};

// The owner has checked the format and dimensions of this exact texture
// surface. Lock rebases its CPU bytes against the current native stamp.
// Never retry a failed commit as a new clear: the texture retains the
// complete replacement for its own failure/recovery protocol.
template<class Texture, class Surface>
RadarOverlayPublication PublishRadarOverlayImage(Texture &texture, Surface &surface,
	const RadarObjectOverlayBatch &batch)
{
	if (!batch.isAllocated()) return RADAR_OVERLAY_FALLBACK;
	const RadarObjectOverlaySnapshot &image = batch.snapshot();
	int pitch = 0;
	void *pixels = surface.Lock(&pitch);
	if (!pixels) return RADAR_OVERLAY_FAILED;
	if (pitch <= 0 || static_cast<unsigned>(pitch) != image.rowBytes)
	{
		surface.Unlock_Read_Only();
		return RADAR_OVERLAY_FALLBACK;
	}
	// initialize() bounded the tight image to the batch byte budget.
	const unsigned bytes = image.rowBytes * image.height;
	if (!memcmp(pixels, image.output, bytes) && texture.Has_Stable_Native_CPU_Content())
	{
		surface.Unlock_Read_Only();
		return RADAR_OVERLAY_UNCHANGED;
	}
	memcpy(pixels, image.output, bytes);
	return surface.Unlock_Native_Surface() ? RADAR_OVERLAY_PUBLISHED : RADAR_OVERLAY_FAILED;
}

/* Owner-side storage for one complete ordered shroud-overlay batch. */
class RadarShroudOverlayBatch
{
public:
	enum { MAX_BYTES = 2u * 1024u * 1024u };

	RadarShroudOverlayBatch();
	~RadarShroudOverlayBatch();

	/* Allocate the largest command array that fits the fixed batch budget. */
	bool initialize(unsigned width, unsigned height, unsigned formatCode);
	bool initialize(unsigned width, unsigned height, unsigned formatCode,
		unsigned commandCapacity);
	void reset();

	bool append(const RadarShroudOverlayCommand &command);
	bool append(Int minX, Int minY, Int maxX, Int maxY,
		unsigned packedColor);
	/* Retain output/capacity while starting the next ordered command chunk. */
	void clearCommands();

	bool isAllocated() const;
	bool isFull() const;
	unsigned commandCount() const;
	unsigned commandCapacity() const;

	const RadarShroudOverlaySnapshot &snapshot() const;
	unsigned char *output();
	const unsigned char *output() const;

private:
	RadarShroudOverlayBatch(const RadarShroudOverlayBatch &);
	RadarShroudOverlayBatch &operator=(const RadarShroudOverlayBatch &);

	RadarShroudOverlaySnapshot m_snapshot;
	RadarShroudOverlayCommand *m_commands;
	unsigned char *m_output;
	bool m_initialized;
};

/*
 * Immutable row adapters.  They retain only an owner-owned POD snapshot and
 * route worker execution directly to the corresponding pure kernel.
 */
class RadarObjectOverlayRowWork : public RadarPrepareRowWork
{
public:
	explicit RadarObjectOverlayRowWork(
		const RadarObjectOverlaySnapshot &snapshot);
	virtual ~RadarObjectOverlayRowWork();
	virtual bool executeRows(unsigned rowBegin, unsigned rowEnd);

private:
	RadarObjectOverlayRowWork(const RadarObjectOverlayRowWork &);
	RadarObjectOverlayRowWork &operator=(const RadarObjectOverlayRowWork &);

	const RadarObjectOverlaySnapshot *m_snapshot;
};

class RadarShroudOverlayRowWork : public RadarPrepareRowWork
{
public:
	explicit RadarShroudOverlayRowWork(
		const RadarShroudOverlaySnapshot &snapshot);
	virtual ~RadarShroudOverlayRowWork();
	virtual bool executeRows(unsigned rowBegin, unsigned rowEnd);

private:
	RadarShroudOverlayRowWork(const RadarShroudOverlayRowWork &);
	RadarShroudOverlayRowWork &operator=(const RadarShroudOverlayRowWork &);

	const RadarShroudOverlaySnapshot *m_snapshot;
};

/* Caller-owned lease remains active until the prepared output is consumed. */
class RadarOverlayPrepareLease
{
public:
	RadarOverlayPrepareLease(RadarTerrainPrepareService &service,
		unsigned consumerId);
	~RadarOverlayPrepareLease();

	bool runRows(RadarPrepareRowWork &work, unsigned rowBegin,
		unsigned rowEnd);
	void release();
	bool isActive() const { return m_active; }

private:
	RadarOverlayPrepareLease(const RadarOverlayPrepareLease &);
	RadarOverlayPrepareLease &operator=(const RadarOverlayPrepareLease &);

	RadarTerrainPrepareService *m_service;
	unsigned m_consumerId;
	bool m_active;
};

/* Full-height object and shroud helpers used by the owner integration. */
bool RunRadarObjectOverlayBatch(RadarObjectOverlayBatch &batch,
	RadarOverlayPrepareLease &lease);

#if defined(_WIN64)
// For a freshly captured, zero-initialized object overlay only. The caller
// decides lease eligibility from list capacity before resolving visibility.
bool PackPreparedRadarObjectRows(RadarObjectOverlayBatch &batch,
	bool leaseEligible, bool preferOwner, const char **rowDispatch);
#endif

bool RunRadarShroudOverlayBatch(RadarShroudOverlayBatch &batch,
	RadarOverlayPrepareLease &lease);
