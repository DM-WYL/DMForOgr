/******************************************************************************
 *
 * Project:  OpenGIS Simple Features Reference Implementation
 * Purpose:  DMGEO2 geometry binary encoding/decoding for the DM OGR driver.
 *
 ******************************************************************************
 * Copyright (c) 2026, DMForOgr contributors
 *
 * SPDX-License-Identifier: MIT
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 ****************************************************************************/

/*
 * Provenance
 * ----------
 * This file is an independent implementation written for the DM driver. It
 * converts between OGRGeometry (through OGR's ISO WKB representation) and the
 * binary geometry layout used by DMGEO2. It contains no source code derived
 * from PostGIS or liblwgeom (which are licensed under GPL-2.0-or-later).
 *
 * DMGEO2 geometry layout
 * ----------------------
 * A blob starts with an 8-byte header:
 *
 *   offset 0: uint32  total blob size in bytes, stored as (size << 2) on
 *                     little-endian hosts (the low two bits are unused);
 *                     on big-endian hosts the length is stored directly
 *   offset 4: 3 bytes SRID, most significant byte first; 0 means unknown
 *   offset 7: flags: 0x01 has Z, 0x02 has M, 0x04 has bounding box,
 *                    0x08 geodetic, 0x10 extended flags, 0x40 format version
 *
 * If the extended-flags bit is set, a uint64 extended-flags field follows
 * the header. If the bounding-box bit is set, it is followed by 6 floats for
 * geodetic geometries (xmin, xmax, ymin, ymax, zmin, zmax), or two floats
 * (minimum and maximum) per dimension for Cartesian geometries.
 *
 * The body starts with a uint32 geometry type (see DMBlobType):
 *   point:                      uint32 npoints (0 or 1), ordinates
 *   linestring, circularstring: uint32 npoints, ordinates
 *   triangle:                   uint32 npoints, ordinates (WKB itself uses
 *                               the polygon/ring form for triangles)
 *   polygon:                    uint32 nrings, uint32 npoints[nrings],
 *                               optional uint32 padding when nrings is odd,
 *                               then the ordinates of all rings
 *   collections:                uint32 ngeoms, then this body format for
 *                               each sub-geometry
 *
 * Each point consists of 2, 3 or 4 native-order doubles: x, y[, z][, m].
 * The Z and M flags in the header determine the number of ordinates per
 * point for the whole blob, including nested sub-geometries.
 *
 * The database-side layout is treated purely as a wire format here: all
 * geometry construction and WKB conversion is done with GDAL's OGRGeometry.
 */

#include "ogr_dameng.h"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace
{

// Geometry type numbers stored in the body of a DMGEO2 geometry blob.
enum DMBlobType : uint32_t
{
    DM_BLOB_POINT = 1,
    DM_BLOB_LINESTRING = 2,
    DM_BLOB_POLYGON = 3,
    DM_BLOB_MULTIPOINT = 4,
    DM_BLOB_MULTILINESTRING = 5,
    DM_BLOB_MULTIPOLYGON = 6,
    DM_BLOB_COLLECTION = 7,
    DM_BLOB_CIRCSTRING = 8,
    DM_BLOB_COMPOUNDCURVE = 9,
    DM_BLOB_CURVEPOLYGON = 10,
    DM_BLOB_MULTICURVE = 11,
    DM_BLOB_MULTISURFACE = 12,
    DM_BLOB_POLYHEDRALSURFACE = 13,
    DM_BLOB_TRIANGLE = 14,
    DM_BLOB_TIN = 15
};

// Flags in the byte at offset 7 of a DMGEO2 geometry blob.
constexpr GByte DM_GEOM_HAS_Z = 0x01;
constexpr GByte DM_GEOM_HAS_M = 0x02;
constexpr GByte DM_GEOM_HAS_BBOX = 0x04;
constexpr GByte DM_GEOM_GEODETIC = 0x08;
constexpr GByte DM_GEOM_EXTENDED = 0x10;
constexpr GByte DM_GEOM_VERSION = 0x40;

// A small, self-contained geometry tree used only while converting between
// OGRGeometry's WKB and the binary layout expected by DMGEO2.
struct DMGeometry
{
    uint32_t nType = 0;
    bool bHasZ = false;
    bool bHasM = false;

    // For points, linestrings, circular strings and triangles.
    std::vector<double> adfOrdinates;

    // For polygons: one flat ordinate array per ring.
    std::vector<std::vector<double>> aoRings;

    // For multipoints, multilinestrings, multipolygons, collections, curves
    // and the other collection-like geometry types.
    std::vector<DMGeometry> aoChildren;

    int nDims() const
    {
        return 2 + static_cast<int>(bHasZ) + static_cast<int>(bHasM);
    }
};

bool IsCollectionType(uint32_t nType)
{
    switch (nType)
    {
        case DM_BLOB_MULTIPOINT:
        case DM_BLOB_MULTILINESTRING:
        case DM_BLOB_MULTIPOLYGON:
        case DM_BLOB_COLLECTION:
        case DM_BLOB_COMPOUNDCURVE:
        case DM_BLOB_CURVEPOLYGON:
        case DM_BLOB_MULTICURVE:
        case DM_BLOB_MULTISURFACE:
        case DM_BLOB_POLYHEDRALSURFACE:
        case DM_BLOB_TIN:
            return true;
        default:
            return false;
    }
}

uint32_t DMBlobTypeFromWkbType(uint32_t nWkbType)
{
    switch (nWkbType)
    {
        case 15:  // PolyhedralSurface (ISO WKB)
            return DM_BLOB_POLYHEDRALSURFACE;
        case 16:  // TIN
            return DM_BLOB_TIN;
        case 17:  // Triangle
            return DM_BLOB_TRIANGLE;
        default:
            return nWkbType;
    }
}

uint32_t WkbTypeFromDMBlobType(uint32_t nType)
{
    switch (nType)
    {
        case DM_BLOB_POLYHEDRALSURFACE:
            return 15;
        case DM_BLOB_TIN:
            return 16;
        case DM_BLOB_TRIANGLE:
            return 17;
        default:
            return nType;
    }
}

/************************************************************************/
/*                          WKB output helpers                          */
/************************************************************************/

void AppendLE32(std::vector<GByte> &abyOut, uint32_t nValue)
{
    abyOut.push_back(static_cast<GByte>(nValue & 0xFF));
    abyOut.push_back(static_cast<GByte>((nValue >> 8) & 0xFF));
    abyOut.push_back(static_cast<GByte>((nValue >> 16) & 0xFF));
    abyOut.push_back(static_cast<GByte>((nValue >> 24) & 0xFF));
}

void AppendLEDouble(std::vector<GByte> &abyOut, double dfValue)
{
    uint64_t nBits = 0;
    static_assert(sizeof(nBits) == sizeof(dfValue), "Unexpected double size");
    std::memcpy(&nBits, &dfValue, sizeof(nBits));
    for (int i = 0; i < 8; ++i)
        abyOut.push_back(static_cast<GByte>((nBits >> (8 * i)) & 0xFF));
}

void AppendWkbOrdinates(std::vector<GByte> &abyOut,
                        const std::vector<double> &adfValues)
{
    if (adfValues.empty())
        return;
#ifdef CPL_LSB
    // On little-endian hosts the in-memory doubles already have the byte
    // order required by the NDR WKB we produce.
    const GByte *pabyValues =
        reinterpret_cast<const GByte *>(adfValues.data());
    abyOut.insert(abyOut.end(), pabyValues,
                  pabyValues + adfValues.size() * sizeof(double));
#else
    for (const double dfValue : adfValues)
        AppendLEDouble(abyOut, dfValue);
#endif
}

/************************************************************************/
/*                       WKB reader (OGR -> DM)                         */
/************************************************************************/

class DMWkbReader
{
  public:
    DMWkbReader(const GByte *pabyData, size_t nSize)
        : m_pabyData(pabyData), m_nSize(nSize)
    {
    }

    bool ReadGeometry(DMGeometry &oGeom, int nExpectedDims);

  private:
    bool ReadByte(GByte &byValue);
    bool ReadUInt32(uint32_t &nValue);
    bool ReadDouble(double &dfValue);
    bool ReadOrdinates(std::vector<double> &adfOrdinates, uint32_t nPoints,
                       int nDims);

    const GByte *m_pabyData = nullptr;
    size_t m_nSize = 0;
    size_t m_nOffset = 0;
    bool m_bLittleEndian = true;
};

bool DMWkbReader::ReadByte(GByte &byValue)
{
    if (m_nOffset >= m_nSize)
        return false;
    byValue = m_pabyData[m_nOffset++];
    return true;
}

bool DMWkbReader::ReadUInt32(uint32_t &nValue)
{
    GByte abyBytes[4];
    for (GByte &byByte : abyBytes)
    {
        if (!ReadByte(byByte))
            return false;
    }

    if (m_bLittleEndian)
    {
        nValue = static_cast<uint32_t>(abyBytes[0]) |
                 (static_cast<uint32_t>(abyBytes[1]) << 8) |
                 (static_cast<uint32_t>(abyBytes[2]) << 16) |
                 (static_cast<uint32_t>(abyBytes[3]) << 24);
    }
    else
    {
        nValue = static_cast<uint32_t>(abyBytes[3]) |
                 (static_cast<uint32_t>(abyBytes[2]) << 8) |
                 (static_cast<uint32_t>(abyBytes[1]) << 16) |
                 (static_cast<uint32_t>(abyBytes[0]) << 24);
    }
    return true;
}

bool DMWkbReader::ReadDouble(double &dfValue)
{
    GByte abyBytes[8];
    for (GByte &byByte : abyBytes)
    {
        if (!ReadByte(byByte))
            return false;
    }

    uint64_t nBits = 0;
    if (m_bLittleEndian)
    {
        for (int i = 0; i < 8; ++i)
            nBits |= static_cast<uint64_t>(abyBytes[i]) << (8 * i);
    }
    else
    {
        for (int i = 0; i < 8; ++i)
            nBits = (nBits << 8) | abyBytes[i];
    }
    std::memcpy(&dfValue, &nBits, sizeof(dfValue));
    return true;
}

bool DMWkbReader::ReadOrdinates(std::vector<double> &adfOrdinates,
                                uint32_t nPoints, int nDims)
{
    const size_t nRemaining = m_nSize - m_nOffset;
    const size_t nPointSize = static_cast<size_t>(nDims) * sizeof(double);
    if (nPointSize == 0 || nPoints > nRemaining / nPointSize)
        return false;

    const size_t nCount = static_cast<size_t>(nPoints) * nDims;
    adfOrdinates.resize(nCount);
#ifdef CPL_LSB
    if (m_bLittleEndian)
    {
        if (nCount > 0)
            std::memcpy(adfOrdinates.data(), m_pabyData + m_nOffset,
                        nCount * sizeof(double));
        m_nOffset += nCount * sizeof(double);
        return true;
    }
#endif
    for (size_t i = 0; i < nCount; ++i)
    {
        if (!ReadDouble(adfOrdinates[i]))
            return false;
    }
    return true;
}

bool DMWkbReader::ReadGeometry(DMGeometry &oGeom, int nExpectedDims)
{
    GByte byOrder = 0;
    if (!ReadByte(byOrder) || (byOrder != 0 && byOrder != 1))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Invalid WKB byte order");
        return false;
    }
    m_bLittleEndian = (byOrder == 1);

    uint32_t nRawType = 0;
    if (!ReadUInt32(nRawType))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "Truncated WKB geometry type");
        return false;
    }

    bool bHasZ = (nRawType & 0x80000000U) != 0;
    bool bHasM = (nRawType & 0x40000000U) != 0;
    if ((nRawType & 0x20000000U) != 0)
    {
        uint32_t nSrid = 0;
        if (!ReadUInt32(nSrid))
            return false;
    }

    uint32_t nWkbType = nRawType & 0x0FFFFFFFU;
    if (nWkbType >= 3000)
    {
        bHasZ = true;
        bHasM = true;
        nWkbType -= 3000;
    }
    else if (nWkbType >= 2000)
    {
        bHasM = true;
        nWkbType -= 2000;
    }
    else if (nWkbType >= 1000)
    {
        bHasZ = true;
        nWkbType -= 1000;
    }

    const int nDims = 2 + static_cast<int>(bHasZ) + static_cast<int>(bHasM);
    if (nExpectedDims > 0 && nExpectedDims != nDims)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: inconsistent WKB dimensions in geometry collection");
        return false;
    }

    const uint32_t nType = DMBlobTypeFromWkbType(nWkbType);
    if (nType == 0 || nType > DM_BLOB_TIN)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: unsupported WKB geometry type %u", nWkbType);
        return false;
    }

    oGeom.nType = nType;
    oGeom.bHasZ = bHasZ;
    oGeom.bHasM = bHasM;

    if (nType == DM_BLOB_POINT)
    {
        std::vector<double> adfOrdinates;
        if (!ReadOrdinates(adfOrdinates, 1, nDims))
            return false;
        // POINT (NaN NaN) represents POINT EMPTY in ISO WKB.
        if (std::isnan(adfOrdinates[0]) && std::isnan(adfOrdinates[1]))
            adfOrdinates.clear();
        oGeom.adfOrdinates.swap(adfOrdinates);
        return true;
    }

    if (nType == DM_BLOB_LINESTRING || nType == DM_BLOB_CIRCSTRING)
    {
        uint32_t nPoints = 0;
        if (!ReadUInt32(nPoints))
            return false;
        return ReadOrdinates(oGeom.adfOrdinates, nPoints, nDims);
    }

    // In WKB a Triangle is encoded like a Polygon (a ring count followed by
    // rings), while the DMGEO2 body stores its points as one coordinate
    // sequence without ring counts.
    if (nType == DM_BLOB_TRIANGLE)
    {
        uint32_t nRings = 0;
        if (!ReadUInt32(nRings) || nRings > 1)
            return false;
        if (nRings == 0)
        {
            oGeom.adfOrdinates.clear();
            return true;
        }
        uint32_t nPoints = 0;
        if (!ReadUInt32(nPoints))
            return false;
        return ReadOrdinates(oGeom.adfOrdinates, nPoints, nDims);
    }

    if (nType == DM_BLOB_POLYGON)
    {
        uint32_t nRings = 0;
        if (!ReadUInt32(nRings))
            return false;
        if (nRings > (m_nSize - m_nOffset) / sizeof(uint32_t))
            return false;

        oGeom.aoRings.resize(nRings);
        for (uint32_t i = 0; i < nRings; ++i)
        {
            uint32_t nPoints = 0;
            if (!ReadUInt32(nPoints) ||
                !ReadOrdinates(oGeom.aoRings[i], nPoints, nDims))
                return false;
        }
        return true;
    }

    if (!IsCollectionType(nType))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: unsupported WKB geometry type %u", nWkbType);
        return false;
    }

    uint32_t nChildren = 0;
    if (!ReadUInt32(nChildren))
        return false;
    if (nChildren > (m_nSize - m_nOffset) / 5)
        return false;

    oGeom.aoChildren.reserve(nChildren);
    for (uint32_t i = 0; i < nChildren; ++i)
    {
        oGeom.aoChildren.emplace_back();
        if (!ReadGeometry(oGeom.aoChildren.back(), nDims))
            return false;
    }
    return true;
}

/************************************************************************/
/*                     WKB output (DM -> OGR)                           */
/************************************************************************/

bool AppendWkbGeometry(std::vector<GByte> &abyOut, const DMGeometry &oGeom)
{
    const int nDims = oGeom.nDims();
    uint32_t nWkbType = WkbTypeFromDMBlobType(oGeom.nType);
    if (nWkbType == 0 || nWkbType > 17 || nWkbType == 13 || nWkbType == 14)
        return false;

    if (oGeom.bHasZ && oGeom.bHasM)
        nWkbType += 3000;
    else if (oGeom.bHasZ)
        nWkbType += 1000;
    else if (oGeom.bHasM)
        nWkbType += 2000;

    abyOut.push_back(1);  // NDR / little-endian
    AppendLE32(abyOut, nWkbType);

    if (oGeom.nType == DM_BLOB_POINT)
    {
        if (oGeom.adfOrdinates.empty())
        {
            for (int i = 0; i < nDims; ++i)
                AppendLEDouble(abyOut, std::numeric_limits<double>::quiet_NaN());
        }
        else
        {
            if (oGeom.adfOrdinates.size() != static_cast<size_t>(nDims))
                return false;
            AppendWkbOrdinates(abyOut, oGeom.adfOrdinates);
        }
        return true;
    }

    if (oGeom.nType == DM_BLOB_LINESTRING ||
        oGeom.nType == DM_BLOB_CIRCSTRING)
    {
        if (oGeom.adfOrdinates.size() % nDims != 0)
            return false;
        const uint32_t nPoints = static_cast<uint32_t>(
            oGeom.adfOrdinates.size() / static_cast<size_t>(nDims));
        AppendLE32(abyOut, nPoints);
        AppendWkbOrdinates(abyOut, oGeom.adfOrdinates);
        return true;
    }

    if (oGeom.nType == DM_BLOB_TRIANGLE)
    {
        if (oGeom.adfOrdinates.size() % nDims != 0)
            return false;
        const bool bEmpty = oGeom.adfOrdinates.empty();
        AppendLE32(abyOut, bEmpty ? 0 : 1);
        if (!bEmpty)
        {
            AppendLE32(abyOut, static_cast<uint32_t>(
                                   oGeom.adfOrdinates.size() /
                                   static_cast<size_t>(nDims)));
            AppendWkbOrdinates(abyOut, oGeom.adfOrdinates);
        }
        return true;
    }

    if (oGeom.nType == DM_BLOB_POLYGON)
    {
        const uint32_t nRings = static_cast<uint32_t>(oGeom.aoRings.size());
        AppendLE32(abyOut, nRings);
        for (const auto &adfRing : oGeom.aoRings)
        {
            if (adfRing.size() % nDims != 0)
                return false;
            AppendLE32(abyOut,
                       static_cast<uint32_t>(adfRing.size() /
                                             static_cast<size_t>(nDims)));
            AppendWkbOrdinates(abyOut, adfRing);
        }
        return true;
    }

    if (!IsCollectionType(oGeom.nType))
        return false;

    AppendLE32(abyOut, static_cast<uint32_t>(oGeom.aoChildren.size()));
    for (const auto &oChild : oGeom.aoChildren)
    {
        if (!AppendWkbGeometry(abyOut, oChild))
            return false;
    }
    return true;
}

size_t WkbGeometrySize(const DMGeometry &oGeom)
{
    size_t nSize = 5 + oGeom.adfOrdinates.size() * sizeof(double);

    if (oGeom.nType == DM_BLOB_POINT)
    {
        return oGeom.adfOrdinates.empty()
                   ? 5 + static_cast<size_t>(oGeom.nDims()) * sizeof(double)
                   : nSize;
    }
    if (oGeom.nType == DM_BLOB_LINESTRING ||
        oGeom.nType == DM_BLOB_CIRCSTRING)
    {
        return nSize + 4;
    }
    if (oGeom.nType == DM_BLOB_TRIANGLE)
    {
        return nSize + (oGeom.adfOrdinates.empty() ? 4 : 8);
    }
    if (oGeom.nType == DM_BLOB_POLYGON)
    {
        nSize = 5 + 4;
        for (const auto &adfRing : oGeom.aoRings)
            nSize += 4 + adfRing.size() * sizeof(double);
        return nSize;
    }
    nSize = 5 + 4;
    for (const auto &oChild : oGeom.aoChildren)
        nSize += WkbGeometrySize(oChild);
    return nSize;
}

/************************************************************************/
/*                    DMGEO2 blob reading helpers                       */
/************************************************************************/

bool ReadNativeU32(const GByte *pabyData, size_t nLimit, size_t &nOffset,
                   uint32_t &nValue)
{
    if (nOffset > nLimit || nLimit - nOffset < sizeof(nValue))
        return false;
    std::memcpy(&nValue, pabyData + nOffset, sizeof(nValue));
    nOffset += sizeof(nValue);
    return true;
}

bool ReadNativeDoubles(const GByte *pabyData, size_t nLimit, size_t &nOffset,
                       size_t nCount, std::vector<double> &adfValues)
{
    if (nOffset > nLimit || nCount > (nLimit - nOffset) / sizeof(double))
        return false;
    adfValues.resize(nCount);
    if (nCount > 0)
        std::memcpy(adfValues.data(), pabyData + nOffset, nCount * sizeof(double));
    nOffset += nCount * sizeof(double);
    return true;
}

bool ParseDMBody(const GByte *pabyData, size_t nLimit, size_t &nOffset,
                 bool bHasZ, bool bHasM, DMGeometry &oGeom)
{
    uint32_t nType = 0;
    if (!ReadNativeU32(pabyData, nLimit, nOffset, nType))
        return false;
    if (nType < DM_BLOB_POINT || nType > DM_BLOB_TIN)
        return false;

    oGeom.nType = nType;
    oGeom.bHasZ = bHasZ;
    oGeom.bHasM = bHasM;
    const int nDims = oGeom.nDims();

    if (nType == DM_BLOB_POINT)
    {
        uint32_t nPoints = 0;
        if (!ReadNativeU32(pabyData, nLimit, nOffset, nPoints) || nPoints > 1)
            return false;
        if (nPoints == 0)
        {
            oGeom.adfOrdinates.clear();
            return true;
        }
        return ReadNativeDoubles(pabyData, nLimit, nOffset,
                                 static_cast<size_t>(nDims),
                                 oGeom.adfOrdinates);
    }

    if (nType == DM_BLOB_LINESTRING || nType == DM_BLOB_CIRCSTRING ||
        nType == DM_BLOB_TRIANGLE)
    {
        uint32_t nPoints = 0;
        if (!ReadNativeU32(pabyData, nLimit, nOffset, nPoints))
            return false;
        if (static_cast<size_t>(nPoints) >
            (nLimit - nOffset) /
                (sizeof(double) * static_cast<size_t>(nDims)))
            return false;
        return ReadNativeDoubles(pabyData, nLimit, nOffset,
                                 static_cast<size_t>(nPoints) * nDims,
                                 oGeom.adfOrdinates);
    }

    if (nType == DM_BLOB_POLYGON)
    {
        uint32_t nRings = 0;
        if (!ReadNativeU32(pabyData, nLimit, nOffset, nRings))
            return false;
        if (nOffset > nLimit ||
            static_cast<size_t>(nRings) > (nLimit - nOffset) / sizeof(uint32_t))
            return false;

        std::vector<uint32_t> anPoints(nRings);
        for (uint32_t i = 0; i < nRings; ++i)
        {
            if (!ReadNativeU32(pabyData, nLimit, nOffset, anPoints[i]))
                return false;
        }
        // Four bytes of padding keep the ordinates 8-byte aligned when the
        // number of rings is odd.
        if (nRings % 2 != 0)
        {
            if (nOffset > nLimit || nLimit - nOffset < sizeof(uint32_t))
                return false;
            nOffset += sizeof(uint32_t);
        }

        oGeom.aoRings.resize(nRings);
        for (uint32_t i = 0; i < nRings; ++i)
        {
            if (static_cast<size_t>(anPoints[i]) >
                (nLimit - nOffset) /
                    (sizeof(double) * static_cast<size_t>(nDims)))
                return false;
            if (!ReadNativeDoubles(pabyData, nLimit, nOffset,
                                   static_cast<size_t>(anPoints[i]) * nDims,
                                   oGeom.aoRings[i]))
                return false;
        }
        return true;
    }

    if (!IsCollectionType(nType))
        return false;

    uint32_t nChildren = 0;
    if (!ReadNativeU32(pabyData, nLimit, nOffset, nChildren))
        return false;
    if (static_cast<size_t>(nChildren) > (nLimit - nOffset) / 4)
        return false;

    oGeom.aoChildren.reserve(nChildren);
    for (uint32_t i = 0; i < nChildren; ++i)
    {
        oGeom.aoChildren.emplace_back();
        if (!ParseDMBody(pabyData, nLimit, nOffset, bHasZ, bHasM,
                         oGeom.aoChildren.back()))
            return false;
    }
    return true;
}

bool ParseDMSerializedGeometry(const GByte *pabyData, size_t nBufferSize,
                               DMGeometry &oGeom)
{
    if (pabyData == nullptr)
        return false;

    uint32_t nSizeWord = 0;
    std::memcpy(&nSizeWord, pabyData, sizeof(nSizeWord));
#ifdef CPL_MSB
    const size_t nSize = nSizeWord & 0x3FFFFFFFU;
#else
    const size_t nSize = (nSizeWord >> 2) & 0x3FFFFFFFU;
#endif
    if (nSize < 8)
        return false;
    if (nBufferSize != 0 && nSize > nBufferSize)
        return false;

    const GByte byFlags = pabyData[7];
    const bool bHasZ = (byFlags & DM_GEOM_HAS_Z) != 0;
    const bool bHasM = (byFlags & DM_GEOM_HAS_M) != 0;
    const bool bHasBBox = (byFlags & DM_GEOM_HAS_BBOX) != 0;
    const bool bGeodetic = (byFlags & DM_GEOM_GEODETIC) != 0;
    const bool bExtended = (byFlags & DM_GEOM_EXTENDED) != 0;

    size_t nOffset = 8;
    if (bExtended)
    {
        if (nOffset > nSize || nSize - nOffset < 8)
            return false;
        nOffset += 8;
    }

    if (bHasBBox)
    {
        const size_t nFloats =
            bGeodetic ? 6 : static_cast<size_t>(2) * (2 + bHasZ + bHasM);
        if (nOffset > nSize || nSize - nOffset < nFloats * sizeof(float))
            return false;
        nOffset += nFloats * sizeof(float);
    }

    DMGeometry oParsed;
    if (!ParseDMBody(pabyData, nSize, nOffset, bHasZ, bHasM, oParsed))
        return false;
    oGeom = std::move(oParsed);
    return true;
}

/************************************************************************/
/*                      DMGEO2 blob writer helpers                      */
/************************************************************************/

void AppendNative(std::vector<GByte> &abyOut, const void *pData, size_t nBytes)
{
    if (nBytes == 0)
        return;
    const GByte *pabyBytes = static_cast<const GByte *>(pData);
    abyOut.insert(abyOut.end(), pabyBytes, pabyBytes + nBytes);
}

void AppendNativeU32(std::vector<GByte> &abyOut, uint32_t nValue)
{
    AppendNative(abyOut, &nValue, sizeof(nValue));
}

bool AppendDMBody(const DMGeometry &oGeom, std::vector<GByte> &abyOut)
{
    const int nDims = oGeom.nDims();
    AppendNativeU32(abyOut, oGeom.nType);

    if (oGeom.nType == DM_BLOB_POINT)
    {
        if (oGeom.adfOrdinates.empty())
        {
            AppendNativeU32(abyOut, 0);
            return true;
        }
        if (oGeom.adfOrdinates.size() != static_cast<size_t>(nDims))
            return false;
        AppendNativeU32(abyOut, 1);
        AppendNative(abyOut, oGeom.adfOrdinates.data(),
                     oGeom.adfOrdinates.size() * sizeof(double));
        return true;
    }

    if (oGeom.nType == DM_BLOB_LINESTRING ||
        oGeom.nType == DM_BLOB_CIRCSTRING ||
        oGeom.nType == DM_BLOB_TRIANGLE)
    {
        if (oGeom.adfOrdinates.size() % nDims != 0)
            return false;
        AppendNativeU32(
            abyOut,
            static_cast<uint32_t>(oGeom.adfOrdinates.size() /
                                  static_cast<size_t>(nDims)));
        AppendNative(abyOut, oGeom.adfOrdinates.data(),
                     oGeom.adfOrdinates.size() * sizeof(double));
        return true;
    }

    if (oGeom.nType == DM_BLOB_POLYGON)
    {
        AppendNativeU32(abyOut, static_cast<uint32_t>(oGeom.aoRings.size()));
        for (const auto &adfRing : oGeom.aoRings)
        {
            if (adfRing.size() % nDims != 0)
                return false;
            AppendNativeU32(
                abyOut,
                static_cast<uint32_t>(adfRing.size() /
                                      static_cast<size_t>(nDims)));
        }
        if (oGeom.aoRings.size() % 2 != 0)
            AppendNativeU32(abyOut, 0);

        for (const auto &adfRing : oGeom.aoRings)
        {
            AppendNative(abyOut, adfRing.data(),
                         adfRing.size() * sizeof(double));
        }
        return true;
    }

    if (!IsCollectionType(oGeom.nType))
        return false;

    AppendNativeU32(abyOut, static_cast<uint32_t>(oGeom.aoChildren.size()));
    for (const auto &oChild : oGeom.aoChildren)
    {
        if (oChild.nDims() != nDims)
            return false;
        if (!AppendDMBody(oChild, abyOut))
            return false;
    }
    return true;
}

bool IsEmptyGeometry(const DMGeometry &oGeom)
{
    switch (oGeom.nType)
    {
        case DM_BLOB_POINT:
        case DM_BLOB_LINESTRING:
        case DM_BLOB_CIRCSTRING:
        case DM_BLOB_TRIANGLE:
            return oGeom.adfOrdinates.empty();

        case DM_BLOB_POLYGON:
            return oGeom.aoRings.empty() || oGeom.aoRings[0].empty();

        default:
            for (const auto &oChild : oGeom.aoChildren)
            {
                if (!IsEmptyGeometry(oChild))
                    return false;
            }
            return true;
    }
}

size_t CountVertices(const DMGeometry &oGeom)
{
    switch (oGeom.nType)
    {
        case DM_BLOB_POINT:
            return oGeom.adfOrdinates.empty() ? 0 : 1;

        case DM_BLOB_LINESTRING:
        case DM_BLOB_CIRCSTRING:
        case DM_BLOB_TRIANGLE:
            return oGeom.adfOrdinates.size() /
                   static_cast<size_t>(oGeom.nDims());

        case DM_BLOB_POLYGON:
        {
            size_t nCount = 0;
            for (const auto &adfRing : oGeom.aoRings)
            {
                nCount += adfRing.size() /
                          static_cast<size_t>(oGeom.nDims());
            }
            return nCount;
        }

        default:
        {
            size_t nCount = 0;
            for (const auto &oChild : oGeom.aoChildren)
                nCount += CountVertices(oChild);
            return nCount;
        }
    }
}

// Whether the serialized form carries a bounding box for this geometry.
// This reproduces the sizing heuristic of the DMGEO2 blob format so that
// small points and linestrings keep their compact form.
bool NeedsBBox(const DMGeometry &oGeom)
{
    switch (oGeom.nType)
    {
        case DM_BLOB_POINT:
            return false;
        case DM_BLOB_LINESTRING:
            return CountVertices(oGeom) > 2;
        case DM_BLOB_MULTIPOINT:
            return oGeom.aoChildren.size() != 1;
        case DM_BLOB_MULTILINESTRING:
            return !(oGeom.aoChildren.size() == 1 &&
                     CountVertices(oGeom) <= 2);
        default:
            return true;
    }
}

struct DMBBox
{
    double adfMin[4] = {DBL_MAX, DBL_MAX, DBL_MAX, DBL_MAX};
    double adfMax[4] = {-DBL_MAX, -DBL_MAX, -DBL_MAX, -DBL_MAX};
    bool bValid = false;
};

void ExtendBounds(const DMGeometry &oGeom, DMBBox &oBox)
{
    const int nDims = oGeom.nDims();
    auto AddOrdinates = [&oBox, nDims](const std::vector<double> &adfValues)
    {
        for (size_t i = 0; i + static_cast<size_t>(nDims) <= adfValues.size();
             i += static_cast<size_t>(nDims))
        {
            for (int j = 0; j < nDims; ++j)
            {
                const double dfValue = adfValues[i + j];
                if (std::isnan(dfValue))
                    continue;
                if (dfValue < oBox.adfMin[j])
                    oBox.adfMin[j] = dfValue;
                if (dfValue > oBox.adfMax[j])
                    oBox.adfMax[j] = dfValue;
                oBox.bValid = true;
            }
        }
    };

    if (oGeom.nType == DM_BLOB_POLYGON)
    {
        for (const auto &adfRing : oGeom.aoRings)
            AddOrdinates(adfRing);
    }
    else if (IsCollectionType(oGeom.nType))
    {
        for (const auto &oChild : oGeom.aoChildren)
            ExtendBounds(oChild, oBox);
    }
    else
    {
        AddOrdinates(oGeom.adfOrdinates);
    }
}

float FloatDown(double dfValue)
{
    if (dfValue > FLT_MAX)
        return FLT_MAX;
    if (dfValue <= -FLT_MAX)
        return -FLT_MAX;
    const float fResult = static_cast<float>(dfValue);
    if (static_cast<double>(fResult) <= dfValue)
        return fResult;
    return std::nextafterf(fResult, -FLT_MAX);
}

float FloatUp(double dfValue)
{
    if (dfValue >= FLT_MAX)
        return FLT_MAX;
    if (dfValue < -FLT_MAX)
        return -FLT_MAX;
    const float fResult = static_cast<float>(dfValue);
    if (static_cast<double>(fResult) >= dfValue)
        return fResult;
    return std::nextafterf(fResult, FLT_MAX);
}

uint32_t ClampSrid(int nSrid)
{
    constexpr int SRID_MAXIMUM = 999999;
    constexpr int SRID_USER_MAXIMUM = 998999;

    if (nSrid <= 0)
        return 0;
    if (nSrid > SRID_MAXIMUM)
    {
        const int nNewSrid =
            SRID_USER_MAXIMUM + 1 +
            (nSrid % (SRID_MAXIMUM - SRID_USER_MAXIMUM - 1));
        CPLError(CE_Warning, CPLE_AppDefined,
                 "SRID value %d > SRID_MAXIMUM converted to %d", nSrid,
                 nNewSrid);
        nSrid = nNewSrid;
    }
    return static_cast<uint32_t>(nSrid);
}

bool BuildDMSerializedGeometry(const DMGeometry &oGeom, int nSrid,
                               GByte **ppabyBuffer, size_t *pnSize)
{
    std::vector<GByte> abyBody;
    if (!AppendDMBody(oGeom, abyBody))
        return false;

    bool bIncludeBBox = !IsEmptyGeometry(oGeom) && NeedsBBox(oGeom);
    DMBBox oBox;
    if (bIncludeBBox)
    {
        ExtendBounds(oGeom, oBox);
        if (!oBox.bValid)
            bIncludeBBox = false;
    }

    const int nDims = oGeom.nDims();
    const size_t nBBoxSize =
        bIncludeBBox ? static_cast<size_t>(nDims) * 2 * sizeof(float) : 0;
    const size_t nTotalSize = 8 + nBBoxSize + abyBody.size();
    if (nTotalSize > 0x3FFFFFFFU)
        return false;

    GByte *pabyOut = static_cast<GByte *>(CPLMalloc(nTotalSize));
    if (pabyOut == nullptr)
        return false;

    uint32_t nSizeWord = 0;
#ifdef CPL_MSB
    nSizeWord = static_cast<uint32_t>(nTotalSize);
#else
    nSizeWord = static_cast<uint32_t>(nTotalSize) << 2;
#endif
    std::memcpy(pabyOut, &nSizeWord, sizeof(nSizeWord));

    const uint32_t nClampedSrid = ClampSrid(nSrid);
    pabyOut[4] = static_cast<GByte>((nClampedSrid >> 16) & 0x1F);
    pabyOut[5] = static_cast<GByte>((nClampedSrid >> 8) & 0xFF);
    pabyOut[6] = static_cast<GByte>(nClampedSrid & 0xFF);

    GByte byFlags = DM_GEOM_VERSION;
    if (oGeom.bHasZ)
        byFlags |= DM_GEOM_HAS_Z;
    if (oGeom.bHasM)
        byFlags |= DM_GEOM_HAS_M;
    if (bIncludeBBox)
        byFlags |= DM_GEOM_HAS_BBOX;
    pabyOut[7] = byFlags;

    if (bIncludeBBox)
    {
        GByte *pabyBox = pabyOut + 8;
        for (int j = 0; j < nDims; ++j)
        {
            const float fMin = FloatDown(oBox.adfMin[j]);
            const float fMax = FloatUp(oBox.adfMax[j]);
            std::memcpy(pabyBox, &fMin, sizeof(fMin));
            std::memcpy(pabyBox + sizeof(fMin), &fMax, sizeof(fMax));
            pabyBox += 2 * sizeof(float);
        }
    }

    std::memcpy(pabyOut + 8 + nBBoxSize, abyBody.data(), abyBody.size());
    *ppabyBuffer = pabyOut;
    *pnSize = nTotalSize;
    return true;
}

}  // namespace

/************************************************************************/
/*                   OGRDAMENGGeometryToGSerialized()                       */
/************************************************************************/

/**
 * Convert an OGR geometry to the binary representation stored by DMGEO2.
 *
 * @param poGeometry geometry to serialize.
 * @param nSrid spatial reference id to write into the blob.
 * @param ppabyBuffer receives a buffer allocated with CPLMalloc(); the
 *        caller must free it with CPLFree().
 * @param pnSize receives the size of the returned buffer.
 * @return OGRERR_NONE on success.
 */
OGRErr OGRDAMENGGeometryToGSerialized(const OGRGeometry *poGeometry, int nSrid,
                                   GByte **ppabyBuffer, size_t *pnSize)
{
    if (ppabyBuffer == nullptr || pnSize == nullptr)
        return OGRERR_FAILURE;
    *ppabyBuffer = nullptr;
    *pnSize = 0;

    if (poGeometry == nullptr)
        return OGRERR_FAILURE;

    const size_t nWkbSize = poGeometry->WkbSize();
    std::vector<GByte> abyWkb(nWkbSize);
    if (poGeometry->exportToWkb(wkbNDR, abyWkb.data(), wkbVariantIso) !=
        OGRERR_NONE)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: failed to export geometry to WKB");
        return OGRERR_FAILURE;
    }

    DMGeometry oGeom;
    DMWkbReader oReader(abyWkb.data(), abyWkb.size());
    if (!oReader.ReadGeometry(oGeom, 0))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: unsupported geometry type or invalid WKB geometry");
        return OGRERR_FAILURE;
    }

    if (!BuildDMSerializedGeometry(oGeom, nSrid, ppabyBuffer, pnSize))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: failed to serialize geometry to DMGEO2 format");
        return OGRERR_FAILURE;
    }
    return OGRERR_NONE;
}

/************************************************************************/
/*                  OGRDAMENGGeometryFromGSerialized()                      */
/************************************************************************/

/**
 * Convert a DMGEO2 geometry blob to an OGR geometry.
 *
 * @param pabyBuffer binary blob as returned by DMGEO2.
 * @param nBufferSize size of the buffer, or 0 if unknown. If 0, the size
 *        stored in the blob header is used.
 * @param ppoGeometry receives the decoded geometry, which the caller must
 *        release with delete or OGRGeometryFactory::destroyGeometry().
 * @return OGRERR_NONE on success.
 */
OGRErr OGRDAMENGGeometryFromGSerialized(const GByte *pabyBuffer,
                                     size_t nBufferSize,
                                     OGRGeometry **ppoGeometry)
{
    if (ppoGeometry == nullptr)
        return OGRERR_FAILURE;
    *ppoGeometry = nullptr;
    if (pabyBuffer == nullptr)
        return OGRERR_FAILURE;

    DMGeometry oGeom;
    if (!ParseDMSerializedGeometry(pabyBuffer, nBufferSize, oGeom))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: invalid or unsupported DMGEO2 geometry blob");
        return OGRERR_CORRUPT_DATA;
    }

    std::vector<GByte> abyWkb;
    abyWkb.reserve(WkbGeometrySize(oGeom));
    if (!AppendWkbGeometry(abyWkb, oGeom))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: failed to convert DMGEO2 geometry to WKB");
        return OGRERR_FAILURE;
    }

    const OGRErr eErr = OGRGeometryFactory::createFromWkb(
        abyWkb.data(), nullptr, ppoGeometry, abyWkb.size(), wkbVariantIso);
    if (eErr != OGRERR_NONE)
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "DM: failed to parse converted geometry WKB");
        *ppoGeometry = nullptr;
    }
    return eErr;
}
