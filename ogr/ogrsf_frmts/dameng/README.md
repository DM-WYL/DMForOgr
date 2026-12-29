# DAMENG (DMGEO2) driver

The DAMENG driver provides read/write vector access to DMGEO2 data in Dameng
DM8 through the DM DPI API. It is an OGR driver in GDAL.

## Licensing

The driver is distributed under the MIT license, the same license as GDAL.
Each source file carries its copyright and `SPDX-License-Identifier: MIT`
notice. The full MIT license text is available in GDAL's top-level
`LICENSE.TXT` and in the header of each driver source file.

## Source provenance

The original DM driver was written by YiLun Wu. Several server-facing classes
were adapted from GDAL's PostgreSQL driver (`ogr/ogrsf_frmts/pg/`). The
original GDAL copyright notices and the MIT license are retained in the
following files:

| DM file | Adapted from |
| --- | --- |
| `ogrdamengdriver.cpp` | `pg/ogrpgdriver.cpp`, `pg/ogrpgdrivercore.cpp` |
| `ogrdamengdatasource.cpp` | `pg/ogrpgdatasource.cpp` |
| `ogrdamenglayer.cpp` | `pg/ogrpglayer.cpp` |
| `ogrdamengresultlayer.cpp` | `pg/ogrpgresultlayer.cpp` |
| `ogrdamengtablelayer.cpp` | `pg/ogrpgtablelayer.cpp` |
| `ogr_dameng.h` | `pg/ogr_pg.h` |

The DM port of those files replaces libpq and PostGIS-specific calls with the
DM DPI API and DMGEO2 metadata. `ogrdamengconnection.cpp`,
`ogrdamengstatement.cpp` and `ogrdamengutility.cpp` contain DM-specific DPI
code and utility helpers.

### DMGEO2 geometry codec

`ogrdamenggeometry.cpp` is an independent implementation written for this
driver. It converts between `OGRGeometry` (through OGR's ISO WKB
representation) and the binary geometry layout stored by DMGEO2. It does not
contain source code derived from PostGIS or liblwgeom (which are licensed
under GPL-2.0-or-later). The blob layout is documented in the header comment
of that file.

### Historical note

Earlier revisions of this driver embedded a geometry converter derived from
PostGIS liblwgeom (`ogrdmtransform.cpp`, later renamed
`ogrdamengtransform.cpp`). It has been removed and replaced by
`ogrdamenggeometry.cpp`.
