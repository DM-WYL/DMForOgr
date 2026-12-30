.. _vector.dameng:

Dameng (DM)
===========

.. shortname:: Dameng

.. build_dependencies:: Dameng (DM) client library (DPI)

The DAMENG driver provides read and write access to spatial tables stored
in Dameng (DM) databases using DMGEO2. It is built on the DM DPI API.

Connection string
-----------------

A connection string must start with ``DAMENG:``. The basic syntax is::

    DAMENG:username/password@host:port

Quote the whole connection string when passing it to a shell if it contains
characters such as ``?`` or ``;``.

Schema selection
~~~~~~~~~~~~~~~~

Append ``?SCHEMA=schema_name`` to select a schema. If no schema is specified,
the default schema associated with the user login is used. For example::

    DAMENG:SYSDBA/Password_123@localhost:5236?SCHEMA=MY_SCHEMA

Batch insertion
~~~~~~~~~~~~~~~

Append ``;N`` after the port, or after the schema option, to enable batch
insertion of *N* rows at a time. *N* must be a positive integer. The default
is 1, which commits each feature separately.

The first form inserts every 1000 features in a single execution::

    DAMENG:SYSDBA/Password_123@localhost:5236;1000

The second form selects a schema and uses a batch size of 500::

    DAMENG:SYSDBA/Password_123@localhost:5236?SCHEMA=MY_SCHEMA;500

Rows are committed each time a full batch has been inserted. Remaining rows
in a partially filled batch are committed when the layer is closed. Batch
insertion reduces network round trips, but larger batches use more client
and server memory.

Layers and FIDs
---------------

Spatial tables containing geometry or geography columns registered in
DMGEO2 are exposed as OGR layers. If a table has a single-column integer
primary key, that column is used as the FID column. Otherwise, FIDs are
assigned sequentially while reading and fetching a feature by FID may be
slower.

For newly created layers, the default FID column is ``ogc_fid`` and the
default geometry column is ``wkb_geometry``. The geometry column is named
``the_geog`` when ``GEOM_TYPE=geography`` is used. These names can be
overridden with the ``FID`` and ``GEOMETRY_NAME`` layer creation options.

SQL
---

SQL statements are passed directly to the Dameng database by default. The
generic :ref:`OGR SQL <ogr_sql_dialect>` engine can also be requested by
passing ``"OGRSQL"`` as the dialect name to the ``ExecuteSQL()`` method.

Driver capabilities
-------------------

.. supports_create::

.. supports_georeferencing::

Creation issues
---------------

The driver cannot create a new database instance. It can create layers
(tables) inside an existing schema, including a schema selected through the
``SCHEMA`` connection-string option.

The driver preserves field widths and precision by default. Integer fields
are mapped to Dameng integer types, real fields to floating-point or numeric
types, and string fields to character types. Date, time, timestamp and binary
fields are also supported. See the layer creation options below for
overrides.

The OGR transaction API (``StartTransaction`` and related methods) is not
implemented. Each insert is committed immediately, or after every *N*
features when batch insertion is enabled.

Layer creation options
~~~~~~~~~~~~~~~~~~~~~~

|about-layer-creation-options|

The following layer creation options are supported:

-  .. lco:: GEOM_TYPE
      :choices: geometry, geography
      :default: geometry

      Selects whether the geometry column uses ``SYSGEO2.ST_Geometry`` or
      ``SYSGEO2.ST_Geography``.

-  .. lco:: OVERWRITE
      :choices: YES, NO

      Set to ``YES`` to destroy an existing layer with the requested name
      before creating the new layer.

-  .. lco:: LAUNDER
      :choices: YES, NO
      :default: YES

      Set to ``YES`` to normalize new layer and field names (for example,
      converting unsupported characters). Set to ``NO`` to preserve the
      requested names, subject to Dameng identifier rules.

-  .. lco:: PRECISION
      :choices: YES, NO
      :default: YES

      Set to ``YES`` to preserve field widths and precisions when creating
      and reading Dameng layers.

-  .. lco:: DIM
      :choices: XY, XYZ, XYM, XYZM, 2, 3, 4

      Sets the coordinate dimension of the geometry column. ``XY`` and
      ``2`` select two-dimensional geometry, ``XYZ`` and ``3`` add Z,
      ``XYM`` adds M, and ``XYZM`` or ``4`` add both Z and M.

-  .. lco:: GEOMETRY_NAME
      :default: wkb_geometry

      Name of the geometry column. The default is ``wkb_geometry`` for
      ``GEOM_TYPE=geometry`` and ``the_geog`` for ``GEOM_TYPE=geography``.

-  .. lco:: FID
      :default: ogc_fid

      Name of the FID column.

-  .. lco:: FID64
      :choices: YES, NO
      :default: NO

      Set to ``YES`` to create a 64-bit (``BIGINT``) FID column instead of
      a 32-bit one.

-  .. lco:: DESCRIPTION
      :type: string

      Description stored for the layer.

Examples
--------

Create a table from a Shapefile in the selected schema and insert 500 rows
per batch::

    ogr2ogr -f DAMENG \
        "DAMENG:SYSDBA/Password_123@localhost:5236?SCHEMA=DATA_SCHEMA;500" \
        world_borders.shp -nln borders_dm -lco GEOMETRY_NAME=geom

Display summary information for a layer::

    ogrinfo "DAMENG:SYSDBA/Password_123@localhost:5236?SCHEMA=DATA_SCHEMA" \
        borders_dm -so

Testing
-------

The driver tests are skipped unless a connection string is provided in the
``DAMENG_CONNECTION_STRING`` environment variable. The test suite creates
uniquely named tables and removes them when it finishes, so it does not
overwrite existing tables. Set the variable to a connection string such as::

    DAMENG:SYSDBA/Password_123@localhost:5236

Then run the tests from the ``autotest`` directory::

    pytest ogr/ogr_dameng.py
