#!/usr/bin/env python
# -*- coding: utf-8 -*-
###############################################################################
# $Id$
#
# Project:  GDAL/OGR Test Suite
# Purpose:  Test Dameng driver functionality.
# Author:   Wu Yilun <wuyilun@dameng.com>
#
###############################################################################
# Copyright (c) 2025, Wu Yilun <wuyilun@dameng.com>
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Library General Public
# License as published by the Free Software Foundation; either
# version 2 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Library General Public License for more details.
#
# You should have received a copy of the GNU Library General Public
# License along with this library; if not, write to the
# Free Software Foundation, Inc., 59 Temple Place - Suite 330,
# Boston, MA 02111-1307, USA.
###############################################################################

import os
import uuid

import gdaltest
import ogrtest
import pytest

from osgeo import gdal, ogr, osr

pytestmark = [
    pytest.mark.skipif(
        "DAMENG_CONNECTION_STRING" not in os.environ,
        reason="DAMENG_CONNECTION_STRING not specified;",
    ),
    pytest.mark.require_driver("DAMENG"),
]

# Use a unique table prefix so that a test run never overwrites existing
# tables, and so that several pytest workers can use the same database.
_TABLE_PREFIX = f"dm_autotest_{uuid.uuid4().hex[:8]}"
_CREATED_TABLES = set()

_WKT_TEST_CASES = ["10", "2", "1", "4", "5", "6"]


def _table_name(suffix):
    return f"{_TABLE_PREFIX}_{suffix}"


def _create_layer(dm_ds, suffix, **kwargs):
    name = _table_name(suffix)
    layer = dm_ds.CreateLayer(name, **kwargs)
    assert layer is not None, f"CreateLayer({name}) failed"
    _CREATED_TABLES.add(name)
    return layer


def _open_read_only():
    ds = ogr.Open(os.environ["DAMENG_CONNECTION_STRING"], update=0)
    assert ds is not None, "Could not reopen DAMENG dataset"
    return ds


@pytest.fixture(scope="module")
def dm_ds():
    dm_dsname = os.environ.get("DAMENG_CONNECTION_STRING")
    if not dm_dsname:
        pytest.skip("Please set DAMENG_CONNECTION_STRING environment variable.")

    with gdaltest.disable_exceptions():
        ds = ogr.Open(dm_dsname, update=1)

    if ds is None:
        pytest.skip(f"Failed to connect to database: {dm_dsname}")

    yield ds

    for table in sorted(_CREATED_TABLES):
        with gdal.quiet_errors():
            ds.ExecuteSQL(f'DROP TABLE IF EXISTS "{table}"')
    _CREATED_TABLES.clear()
    ds = None


@pytest.fixture(scope="module")
def poly_layer(dm_ds):
    """Create the common test layer used by the import/filter/SQL tests."""

    layer = _create_layer(dm_ds, "poly", options=["OVERWRITE=YES"])
    ogrtest.quick_create_layer_def(
        layer,
        [("AREA", ogr.OFTReal), ("EAS_ID", ogr.OFTInteger), ("PRFEDEA", ogr.OFTString)],
    )

    shp_ds = ogr.Open("data/poly.shp")
    assert shp_ds is not None, "Cannot find test data: data/poly.shp"
    try:
        shp_layer = shp_ds.GetLayer(0)
        for src_feat in shp_layer:
            dst_feat = ogr.Feature(feature_def=layer.GetLayerDefn())
            dst_feat.SetFrom(src_feat)
            assert layer.CreateFeature(dst_feat) == ogr.OGRERR_NONE
    finally:
        shp_ds = None

    # Record geometries used by the geometry-type test in the same layer.
    for item in _WKT_TEST_CASES:
        with open(f"data/wkb_wkt/{item}.wkt") as wkt_file:
            geom = ogr.CreateGeometryFromWkt(wkt_file.read())
        assert geom is not None
        dst_feat = ogr.Feature(feature_def=layer.GetLayerDefn())
        dst_feat.SetGeometryDirectly(geom)
        dst_feat.SetField("PRFEDEA", item)
        assert layer.CreateFeature(dst_feat) == ogr.OGRERR_NONE

    layer.ResetReading()
    return layer


###############################################################################
# 1. Create Dameng table and import poly.shp data


@gdaltest.disable_exceptions()
def test_dameng_1_create_table_and_import(poly_layer):
    """Test creating a Dameng table and importing Shapefile data"""

    assert poly_layer.GetFIDColumn() == "ogc_fid"
    assert poly_layer.GetFeatureCount() == 10 + len(_WKT_TEST_CASES)

    # Test updating and deleting a non-existing feature.
    feat = poly_layer.GetNextFeature()
    assert feat is not None
    feat.SetFID(-10)
    assert (
        poly_layer.SetFeature(feat) == ogr.OGRERR_NON_EXISTING_FEATURE
    ), "Expected failure of SetFeature()."
    assert (
        poly_layer.DeleteFeature(-10) == ogr.OGRERR_NON_EXISTING_FEATURE
    ), "Expected failure of DeleteFeature()."
    assert poly_layer.GetFeature(-10) is None
    poly_layer.ResetReading()


###############################################################################
# 2. Verify imported data


def test_dameng_2_verify_imported_data(poly_layer):
    """Verify data imported into the Dameng table"""

    expected_ids = [168, 169, 166, 158, 165]

    with ogrtest.attribute_filter(poly_layer, "EAS_ID < 170"):
        ogrtest.check_features_against_list(poly_layer, "EAS_ID", expected_ids)

    poly_layer.ResetReading()

    shp_ds = ogr.Open("data/poly.shp")
    assert shp_ds is not None
    try:
        shp_layer = shp_ds.GetLayer(0)
        for src_feat in shp_layer:
            read_feat = poly_layer.GetNextFeature()
            assert read_feat is not None

            ref_geom = src_feat.GetGeometryRef().Clone()
            ref_geom.SetCoordinateDimension(2)
            ogrtest.check_feature_geometry(read_feat, ref_geom, max_error=0.000000001)

            for field_idx in range(3):
                assert src_feat.GetField(field_idx) == read_feat.GetField(
                    field_idx
                ), f"Field {field_idx} value mismatch"
    finally:
        shp_ds = None

    poly_layer.ResetReading()


###############################################################################
# 3. Test various geometry types


def test_dameng_3_geometry_types(poly_layer):
    """Test writing and reading various WKT geometry types"""

    for item in _WKT_TEST_CASES:
        with open(f"data/wkb_wkt/{item}.wkt") as wkt_file:
            geom = ogr.CreateGeometryFromWkt(wkt_file.read())
        geom.CloseRings()

        poly_layer.ResetReading()
        with ogrtest.attribute_filter(poly_layer, "PRFEDEA = '%s'" % item):
            feat_read = poly_layer.GetNextFeature()

        assert feat_read is not None
        ogrtest.check_feature_geometry(feat_read, geom)

    poly_layer.ResetReading()


###############################################################################
# 4. Test SQL queries


def test_dameng_4_sql_queries(dm_ds, poly_layer):
    """Test SQL query functionality in Dameng database"""

    expect = [None, 179, 173, 172, 171, 170, 169, 168, 166, 165, 158]

    sql_lyr = dm_ds.ExecuteSQL(
        f'SELECT DISTINCT eas_id FROM "{poly_layer.GetName()}" ORDER BY eas_id DESC'
    )
    assert sql_lyr is not None
    try:
        assert sql_lyr.GetLayerDefn().GetGeomFieldCount() == 0
        ogrtest.check_features_against_list(sql_lyr, "eas_id", expect)
    finally:
        dm_ds.ReleaseResultSet(sql_lyr)


###############################################################################
# 5. Test spatial SQL queries


def test_dameng_5_sql_queries_with_geometry(dm_ds, poly_layer):
    """Test SQL queries with geometry in Dameng database"""

    sql_lyr = dm_ds.ExecuteSQL(
        f"SELECT * FROM \"{poly_layer.GetName()}\" where prfedea = '2'"
    )
    assert sql_lyr is not None
    try:
        assert sql_lyr.GetLayerDefn().GetGeomFieldCount() == 1

        ogrtest.check_features_against_list(sql_lyr, "PRFEDEA", ["2"])
        sql_lyr.ResetReading()
        feat_read = sql_lyr.GetNextFeature()
        assert feat_read is not None
        geom = feat_read.GetGeometryRef()
        ogrtest.check_feature_geometry(
            geom,
            "MULTILINESTRING ((5.00121349 2.99853132,5.00121349 1.99853133),"
            "(5.00121349 1.99853133,5.00121349 0.99853133),"
            "(3.00121351 1.99853127,5.00121349 1.99853133),"
            "(5.00121349 1.99853133,6.00121348 1.99853135))",
            max_error=1e-3,
        )
    finally:
        dm_ds.ReleaseResultSet(sql_lyr)


###############################################################################
# 6. Test spatial and attribute filters


def test_dameng_6_spatial_filter(dm_ds):
    """Test spatial filters and their combination with attribute filters"""

    lyr = _create_layer(dm_ds, "spatial", geom_type=ogr.wkbPoint)
    assert lyr.CreateField(ogr.FieldDefn("CASE_ID", ogr.OFTInteger)) == 0

    for i in range(5):
        feat = ogr.Feature(lyr.GetLayerDefn())
        feat.SetField("CASE_ID", i)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt(f"POINT ({i * 10} 0)"))
        assert lyr.CreateFeature(feat) == ogr.OGRERR_NONE

    assert lyr.GetFeatureCount() == 5
    assert lyr.GetExtent(True) == pytest.approx((0.0, 40.0, 0.0, 0.0))

    with ogrtest.spatial_filter(lyr, 5, -1, 25, 1):
        assert lyr.GetFeatureCount() == 2
        lyr.ResetReading()
        assert sorted(feat.GetField("CASE_ID") for feat in lyr) == [1, 2]

    assert lyr.GetFeatureCount() == 5

    with ogrtest.attribute_filter(lyr, "CASE_ID > 1"):
        assert lyr.GetFeatureCount() == 3
        with ogrtest.spatial_filter(lyr, 5, -1, 25, 1):
            assert lyr.GetFeatureCount() == 1


###############################################################################
# 7. Test coordinate system support


def test_dameng_7_coordinate_systems(dm_ds):
    """Test creating and reopening a layer with a spatial reference"""

    srs = osr.SpatialReference()
    srs.SetWellKnownGeogCS("WGS84")
    srs.SetAxisMappingStrategy(osr.OAMS_TRADITIONAL_GIS_ORDER)

    layer = _create_layer(
        dm_ds,
        "srs",
        srs=srs,
        geom_type=ogr.wkbPoint,
        options=["OVERWRITE=YES", "GEOMETRY_NAME=geom"],
    )
    assert layer.CreateField(ogr.FieldDefn("NAME", ogr.OFTString)) == 0

    feat = ogr.Feature(layer.GetLayerDefn())
    feat.SetField("NAME", "test_point")
    feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (116.0 39.0)"))
    assert layer.CreateFeature(feat) == ogr.OGRERR_NONE
    layer.SyncToDisk()
    layer_name = layer.GetName()

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(layer_name)
        assert layer_read is not None
        assert layer_read.GetLayerDefn().GetGeomFieldDefn(0).GetNameRef() == "geom"

        srs_read = layer_read.GetSpatialRef()
        assert srs_read is not None, "Layer should have a spatial reference"
        assert srs_read.IsSame(srs), "Spatial references do not match"

        feat_read = layer_read.GetNextFeature()
        assert feat_read is not None
        geom_read = feat_read.GetGeometryRef()
        assert geom_read is not None
        assert geom_read.GetSpatialReference() is not None
        assert geom_read.GetSpatialReference().IsSame(srs)
        ogrtest.check_feature_geometry(geom_read, "POINT (116 39)")
    finally:
        ds_read = None


###############################################################################
# 8. Test date/time fields


def test_dameng_8_datetime_fields(dm_ds):
    """Test date/time fields and their round-trip after reopening"""

    layer = _create_layer(dm_ds, "datetime", geom_type=ogr.wkbNone)
    for name, field_type in [
        ("date_field", ogr.OFTDate),
        ("time_field", ogr.OFTTime),
        ("datetime_field", ogr.OFTDateTime),
        ("string_field", ogr.OFTString),
    ]:
        assert layer.CreateField(ogr.FieldDefn(name, field_type)) == 0

    feat = ogr.Feature(layer.GetLayerDefn())
    feat.SetField("date_field", "2024-02-03")
    feat.SetField("time_field", "14:15:16")
    feat.SetField("datetime_field", "2024-02-03 14:15:16")
    feat.SetField("string_field", "test")
    assert layer.CreateFeature(feat) == ogr.OGRERR_NONE
    layer.SyncToDisk()

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(layer.GetName())
        assert layer_read is not None
        lyr_def = layer_read.GetLayerDefn()
        assert lyr_def.GetFieldDefn(0).GetType() == ogr.OFTDate
        assert lyr_def.GetFieldDefn(1).GetType() == ogr.OFTTime
        assert lyr_def.GetFieldDefn(2).GetType() == ogr.OFTDateTime
        assert lyr_def.GetFieldDefn(3).GetType() == ogr.OFTString

        feat_read = layer_read.GetNextFeature()
        assert feat_read is not None
        assert list(feat_read.GetFieldAsDateTime("date_field")[:6]) == [
            2024,
            2,
            3,
            0,
            0,
            0.0,
        ]
        assert list(feat_read.GetFieldAsDateTime("time_field")[:6]) == [
            0,
            0,
            0,
            14,
            15,
            16.0,
        ]
        assert list(feat_read.GetFieldAsDateTime("datetime_field")[:6]) == [
            2024,
            2,
            3,
            14,
            15,
            16.0,
        ]
        assert feat_read.GetField("string_field") == "test"
    finally:
        ds_read = None


###############################################################################
# 9. Test field nullability and default metadata


@gdaltest.disable_exceptions()
def test_dameng_9_constraints_and_defaults(dm_ds):
    """Test field nullability and default metadata after reopening"""

    layer = _create_layer(dm_ds, "constraints", geom_type=ogr.wkbPoint)

    field_defn = ogr.FieldDefn("required_field", ogr.OFTString)
    field_defn.SetNullable(0)
    assert layer.CreateField(field_defn) == 0

    field_defn2 = ogr.FieldDefn("default_field", ogr.OFTInteger)
    field_defn2.SetDefault("42")
    assert layer.CreateField(field_defn2) == 0

    invalid_feat = ogr.Feature(layer.GetLayerDefn())
    invalid_feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
    assert layer.CreateFeature(invalid_feat) != ogr.OGRERR_NONE
    assert layer.GetFeatureCount() == 0

    feat = ogr.Feature(layer.GetLayerDefn())
    feat.SetField("required_field", "required_value")
    feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (0 0)"))
    assert layer.CreateFeature(feat) == ogr.OGRERR_NONE
    layer.SyncToDisk()

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(layer.GetName())
        assert layer_read is not None
        lyr_def = layer_read.GetLayerDefn()
        assert not lyr_def.GetFieldDefn(0).IsNullable()
        assert lyr_def.GetFieldDefn(1).IsNullable()
        assert lyr_def.GetFieldDefn(1).GetDefault() == "42"

        feat_read = layer_read.GetNextFeature()
        assert feat_read is not None
        assert feat_read.GetField("required_field") == "required_value"
        assert feat_read.GetField("default_field") == 42
    finally:
        ds_read = None


###############################################################################
# 10. Test error handling


@gdaltest.disable_exceptions()
def test_dameng_10_error_handling(dm_ds):
    """Test error handling in Dameng driver"""

    # Test invalid SQL
    with gdal.quiet_errors():
        invalid_lyr = dm_ds.ExecuteSQL("SELECT * FROM non_existent_table")
    assert invalid_lyr is None, "Invalid SQL should return None"

    # Test invalid geometry WKT
    with gdal.quiet_errors():
        invalid_geom = ogr.CreateGeometryFromWkt("INVALID WKT")
    assert invalid_geom is None, "Invalid WKT should not create a geometry"

    # Test invalid connection
    with gdal.quiet_errors():
        invalid_ds = ogr.Open("DAMENG:invalid_user/invalid_password@127.0.0.1:1")
    assert invalid_ds is None, "Invalid connection should return None."


###############################################################################
# 11. Comprehensive test: Create, Read, Update, Delete (CRUD)


@gdaltest.disable_exceptions()
def test_dameng_11_crud_operations(dm_ds):
    """Test CRUD operations in Dameng database"""

    crud_lyr = _create_layer(dm_ds, "crud", geom_type=ogr.wkbPoint)
    assert crud_lyr.CreateField(ogr.FieldDefn("NAME", ogr.OFTString)) == 0
    assert crud_lyr.CreateField(ogr.FieldDefn("VALUE", ogr.OFTInteger)) == 0

    for i in range(5):
        feat = ogr.Feature(crud_lyr.GetLayerDefn())
        feat.SetField("NAME", f"feature_{i}")
        feat.SetField("VALUE", i * 10)
        feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt(f"POINT ({i} {i})"))
        assert crud_lyr.CreateFeature(feat) == ogr.OGRERR_NONE

    fids = [feat.GetFID() for feat in crud_lyr]
    assert len(fids) == 5

    with ogrtest.attribute_filter(crud_lyr, "VALUE > 20"):
        assert crud_lyr.GetFeatureCount() == 2

    assert crud_lyr.GetFeatureCount() == 5

    feat = crud_lyr.GetFeature(fids[0])
    assert feat is not None
    feat.SetField("NAME", "updated_name")
    assert crud_lyr.SetFeature(feat) == ogr.OGRERR_NONE

    updated_feat = crud_lyr.GetFeature(fids[0])
    assert updated_feat is not None
    assert updated_feat.GetField("NAME") == "updated_name"
    assert updated_feat.GetGeometryRef().ExportToIsoWkt() == "POINT (0 0)"

    assert crud_lyr.DeleteFeature(fids[0]) == ogr.OGRERR_NONE
    assert crud_lyr.GetFeature(fids[0]) is None
    assert crud_lyr.GetFeatureCount() == 4


###############################################################################
# 12. Check reopened field types and widths


def test_dameng_12_reopened_field_types(dm_ds):
    """Test that field types and widths survive a write/reopen cycle"""

    layer = _create_layer(dm_ds, "types", geom_type=ogr.wkbPoint)
    field_defs = [
        ("INT_FIELD", ogr.OFTInteger, None, None),
        ("INT64_FIELD", ogr.OFTInteger64, None, None),
        ("REAL_FIELD", ogr.OFTReal, 12, 4),
        ("STRING_FIELD", ogr.OFTString, 20, None),
        ("DATE_FIELD", ogr.OFTDate, None, None),
        ("TIME_FIELD", ogr.OFTTime, None, None),
        ("DATETIME_FIELD", ogr.OFTDateTime, None, None),
        ("BINARY_FIELD", ogr.OFTBinary, None, None),
    ]
    for name, field_type, width, precision in field_defs:
        field_defn = ogr.FieldDefn(name, field_type)
        if width is not None:
            field_defn.SetWidth(width)
        if precision is not None:
            field_defn.SetPrecision(precision)
        assert layer.CreateField(field_defn) == 0

    feat = ogr.Feature(layer.GetLayerDefn())
    feat.SetField("INT_FIELD", 42)
    feat.SetField("INT64_FIELD", 1234567890123)
    feat.SetField("REAL_FIELD", 1.25)
    feat.SetField("STRING_FIELD", "hello")
    feat.SetField("BINARY_FIELD", b"\x00\x01\xff")
    feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (1.5 2.5)"))
    assert layer.CreateFeature(feat) == ogr.OGRERR_NONE

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(layer.GetName())
        assert layer_read is not None
        lyr_def = layer_read.GetLayerDefn()
        expected_types = [
            ogr.OFTInteger,
            ogr.OFTInteger64,
            ogr.OFTReal,
            ogr.OFTString,
            ogr.OFTDate,
            ogr.OFTTime,
            ogr.OFTDateTime,
            ogr.OFTBinary,
        ]
        for i, expected_type in enumerate(expected_types):
            assert lyr_def.GetFieldDefn(i).GetType() == expected_type

        assert lyr_def.GetFieldDefn(2).GetWidth() == 12
        assert lyr_def.GetFieldDefn(2).GetPrecision() == 4
        assert lyr_def.GetFieldDefn(3).GetWidth() == 20

        feat_read = layer_read.GetNextFeature()
        assert feat_read is not None
        assert feat_read.GetField("INT_FIELD") == 42
        assert feat_read.GetField("INT64_FIELD") == 1234567890123
        assert feat_read.GetField("REAL_FIELD") == pytest.approx(1.25)
        assert feat_read.GetField("STRING_FIELD") == "hello"
        assert feat_read.GetField("BINARY_FIELD") == "0001FF"
    finally:
        ds_read = None


###############################################################################
# 13. Alter fields, rename a table and delete a layer


def test_dameng_13_schema_operations(dm_ds):
    """Test renaming and deleting fields, table rename, and layer deletion"""

    layer = _create_layer(dm_ds, "schemaops", geom_type=ogr.wkbPoint)
    field_defn = ogr.FieldDefn("OLD_NAME", ogr.OFTString)
    field_defn.SetWidth(30)
    assert layer.CreateField(field_defn) == 0
    assert layer.CreateField(ogr.FieldDefn("DROP_ME", ogr.OFTInteger)) == 0

    feat = ogr.Feature(layer.GetLayerDefn())
    feat.SetField("OLD_NAME", "keep")
    feat.SetField("DROP_ME", 7)
    feat.SetGeometryDirectly(ogr.CreateGeometryFromWkt("POINT (3 4)"))
    assert layer.CreateFeature(feat) == ogr.OGRERR_NONE

    new_field = ogr.FieldDefn("NEW_NAME", ogr.OFTString)
    new_field.SetWidth(30)
    assert (
        layer.AlterFieldDefn(
            layer.GetLayerDefn().GetFieldIndex("OLD_NAME"),
            new_field,
            ogr.ALTER_NAME_FLAG,
        )
        == ogr.OGRERR_NONE
    )
    assert layer.GetLayerDefn().GetFieldIndex("NEW_NAME") >= 0
    assert layer.GetLayerDefn().GetFieldIndex("OLD_NAME") < 0

    assert (
        layer.DeleteField(layer.GetLayerDefn().GetFieldIndex("DROP_ME"))
        == ogr.OGRERR_NONE
    )
    assert layer.GetLayerDefn().GetFieldIndex("DROP_ME") < 0

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(layer.GetName())
        assert layer_read is not None
        feat_read = layer_read.GetNextFeature()
        assert feat_read is not None
        assert feat_read.GetField("NEW_NAME") == "keep"
    finally:
        ds_read = None

    old_name = layer.GetName()
    new_name = _table_name("schemaops_renamed")
    assert layer.Rename(new_name) == ogr.OGRERR_NONE
    assert layer.GetName() == new_name
    _CREATED_TABLES.discard(old_name)
    _CREATED_TABLES.add(new_name)

    ds_read = _open_read_only()
    try:
        assert ds_read.GetLayerByName(new_name) is not None
        assert ds_read.GetLayerByName(old_name) is None
    finally:
        ds_read = None

    layer_index = next(
        i
        for i in range(dm_ds.GetLayerCount())
        if dm_ds.GetLayer(i).GetName() == new_name
    )
    assert dm_ds.DeleteLayer(layer_index) == ogr.OGRERR_NONE
    assert dm_ds.GetLayerByName(new_name) is None
    _CREATED_TABLES.discard(new_name)


###############################################################################
# 14. Additional geometry types: empty geometries, Z, curves and TIN


def test_dameng_14_additional_geometry_types(dm_ds):
    """Test empty geometries, XYZ geometries, curves, triangles and TIN"""

    # 3D coordinates require DIM=XYZ on the layer.
    z_layer = _create_layer(
        dm_ds,
        "xyz",
        geom_type=ogr.wkbUnknown,
        options=["OVERWRITE=YES", "DIM=XYZ"],
    )
    z_wkts = [
        "POINT Z (1 2 3)",
        "LINESTRING Z (0 0 1,1 1 2)",
        "POLYGON Z ((0 0 1,0 1 2,1 1 3,0 0 1))",
    ]
    with open("data/wkb_wkt/3d_1.wkt") as wkt_file:
        z_wkts.append(wkt_file.read())
    z_geoms = []
    for wkt in z_wkts:
        geom = ogr.CreateGeometryFromWkt(wkt)
        geom.CloseRings()
        z_geoms.append(geom)
        feat = ogr.Feature(z_layer.GetLayerDefn())
        feat.SetGeometry(geom)
        assert z_layer.CreateFeature(feat) == ogr.OGRERR_NONE

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(z_layer.GetName())
        assert layer_read is not None
        for feat_read, expected_geom in zip(layer_read, z_geoms):
            assert feat_read is not None
            ogrtest.check_feature_geometry(feat_read, expected_geom)
    finally:
        ds_read = None

    curve_layer = _create_layer(dm_ds, "curves", geom_type=ogr.wkbUnknown)
    curve_wkts = [
        "POINT EMPTY",
        "LINESTRING EMPTY",
        "POLYGON EMPTY",
        "MULTIPOINT EMPTY",
        "CIRCULARSTRING (0 0,1 1,2 0)",
        "COMPOUNDCURVE (CIRCULARSTRING (0 0,1 1,2 0),(2 0,3 0))",
        "CURVEPOLYGON (CIRCULARSTRING (0 0,1 1,2 0,1 -1,0 0))",
        "MULTICURVE (LINESTRING (0 0,1 1),CIRCULARSTRING (1 1,2 2,3 1))",
        "MULTISURFACE (POLYGON ((0 0,0 1,1 1,1 0,0 0)))",
        "TRIANGLE ((0 0,0 1,1 0,0 0))",
        "TIN (((0 0,0 1,1 0,0 0)),((1 0,1 1,0 1,1 0)))",
    ]
    expected_geoms = []
    for wkt in curve_wkts:
        geom = ogr.CreateGeometryFromWkt(wkt)
        assert geom is not None
        geom.CloseRings()
        expected_geoms.append(geom)
        feat = ogr.Feature(curve_layer.GetLayerDefn())
        feat.SetGeometry(geom)
        assert curve_layer.CreateFeature(feat) == ogr.OGRERR_NONE

    # A feature with no geometry must be stored as SQL NULL, not as a stale
    # geometry value from a previously inserted feature.
    null_geom_feat = ogr.Feature(curve_layer.GetLayerDefn())
    assert curve_layer.CreateFeature(null_geom_feat) == ogr.OGRERR_NONE

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(curve_layer.GetName())
        assert layer_read is not None
        features = list(layer_read)
        assert len(features) == len(curve_wkts) + 1
        for feat_read, expected_geom in zip(features, expected_geoms):
            assert feat_read is not None
            assert feat_read.GetGeometryRef() is not None
            if expected_geom.IsEmpty():
                assert feat_read.GetGeometryRef().IsEmpty()
            else:
                ogrtest.check_feature_geometry(feat_read, expected_geom)
        assert features[-1].GetGeometryRef() is None
    finally:
        ds_read = None


###############################################################################
# 15. Driver metadata and capabilities


def test_dameng_15_capabilities_and_metadata(dm_ds, poly_layer):
    """Test driver metadata, datasource capabilities and layer capabilities"""

    driver = gdal.GetDriverByName("DAMENG")
    assert driver is not None
    assert driver.GetMetadataItem(gdal.DCAP_VECTOR) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_CREATE) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_CREATE_LAYER) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_DELETE_LAYER) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_CREATE_FIELD) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_DELETE_FIELD) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_CURVE_GEOMETRIES) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_MEASURED_GEOMETRIES) == "YES"
    assert driver.GetMetadataItem(gdal.DCAP_Z_GEOMETRIES) == "YES"
    assert driver.GetMetadataItem("DMD_CONNECTION_PREFIX") == "DAMENG:"

    assert dm_ds.TestCapability(ogr.ODsCCreateLayer)
    assert dm_ds.TestCapability(ogr.ODsCDeleteLayer)
    assert dm_ds.TestCapability(ogr.ODsCCreateGeomFieldAfterCreateLayer)
    assert dm_ds.TestCapability(ogr.ODsCRandomLayerWrite)

    for capability in [
        ogr.OLCSequentialWrite,
        ogr.OLCRandomRead,
        ogr.OLCRandomWrite,
        ogr.OLCUpdateFeature,
        ogr.OLCDeleteFeature,
        ogr.OLCCreateField,
        ogr.OLCDeleteField,
        ogr.OLCAlterFieldDefn,
        ogr.OLCRename,
        ogr.OLCFastFeatureCount,
        ogr.OLCFastSetNextByIndex,
        ogr.OLCFastSpatialFilter,
        ogr.OLCFastGetExtent,
        ogr.OLCStringsAsUTF8,
        ogr.OLCCurveGeometries,
        ogr.OLCMeasuredGeometries,
        ogr.OLCZGeometries,
    ]:
        assert poly_layer.TestCapability(capability), capability

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(poly_layer.GetName())
        assert layer_read is not None
        assert layer_read.TestCapability(ogr.OLCRandomRead)
        assert not layer_read.TestCapability(ogr.OLCSequentialWrite)
        assert not layer_read.TestCapability(ogr.OLCRandomWrite)
        assert not layer_read.TestCapability(ogr.OLCCreateField)
    finally:
        ds_read = None


###############################################################################
# 16. Batch insertion through the connection string


def test_dameng_16_batch_insert(dm_ds):
    """Test the ;batch_size connection-string option and final flush"""

    batch_ds = ogr.Open(os.environ["DAMENG_CONNECTION_STRING"] + ";4", update=1)
    assert batch_ds is not None
    try:
        layer = _create_layer(batch_ds, "batch", geom_type=ogr.wkbPoint)
        assert layer.CreateField(ogr.FieldDefn("CASE_ID", ogr.OFTInteger)) == 0

        for i in range(7):
            feat = ogr.Feature(layer.GetLayerDefn())
            feat.SetField("CASE_ID", i)
            feat.SetGeometryDirectly(
                ogr.CreateGeometryFromWkt(f"POINT ({i} {i})")
            )
            assert layer.CreateFeature(feat) == ogr.OGRERR_NONE

        # The first batch of four rows has been committed; three rows are
        # still buffered until the layer is closed.
        assert layer.GetFeatureCount() == 4
    finally:
        batch_ds = None

    ds_read = _open_read_only()
    try:
        layer_read = ds_read.GetLayerByName(_table_name("batch"))
        assert layer_read is not None
        features = list(layer_read)
        assert [feat.GetField("CASE_ID") for feat in features] == list(range(7))
        assert [
            feat.GetGeometryRef().ExportToIsoWkt() for feat in features
        ] == [f"POINT ({i} {i})" for i in range(7)]
    finally:
        ds_read = None

    # Opening a normal datasource restores the global default batch size.
    assert _open_read_only() is not None
