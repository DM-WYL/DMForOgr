/******************************************************************************
 *
 * Project:  OpenGIS Simple Features Reference Implementation
 * Purpose:  Implements OGRDAMENGConn, the connection wrapper around the DM DPI
 *           API.
 * Author:   YiLun Wu, wuyilun@dameng.com
 *
 ******************************************************************************
 * Copyright (c) 2024, YiLun Wu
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

#include "ogr_dameng.h"
#include "cpl_conv.h"

/************************************************************************/
/*                       OGRGetDAMENGConnection()                       */
/************************************************************************/

OGRDAMENGConn *OGRGetDAMENGConnection(const char *pszUserid,
                                      const char *pszPassword,
                                      const char *pszDatabase,
                                      const char *pszSchemaName)
{
    OGRDAMENGConn *poConnection;

    poConnection = new OGRDAMENGConn();
    if (poConnection->EstablishConn(pszUserid, pszPassword, pszDatabase,
                                    pszSchemaName))
        return poConnection;
    else
    {
        delete poConnection;
        return nullptr;
    }
}

/************************************************************************/
/*                          OGRDAMENGSession()                          */
/************************************************************************/

OGRDAMENGConn::OGRDAMENGConn() : hEnv(nullptr), hRtn(0), hCon(nullptr)
{
    pszUserid = nullptr;
    pszPassword = nullptr;
    pszDatabase = nullptr;
}

/************************************************************************/
/*                         ~OGRDAMENGSession()                          */
/************************************************************************/

OGRDAMENGConn::~OGRDAMENGConn()
{
    if (!DSQL_SUCCEEDED(dpi_commit(hCon)))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "failed to commit!");
    }
    dpi_logout(hCon);
    dpi_free_con(hCon);
    dpi_free_env(hEnv);
    CPLFree(pszUserid);
    CPLFree(pszPassword);
    CPLFree(pszDatabase);
}

/************************************************************************/
/*                          EstablishSession()                          */
/************************************************************************/
int OGRDAMENGConn::EstablishConn(const char *pszUseridIn,
                                 const char *pszPasswordIn,
                                 const char *pszDatabaseIn,
                                 const char *pszSchemaName)
{
    if (!DSQL_SUCCEEDED(dpi_alloc_env(&hEnv)))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "failed to alloc environment handle!");
        return FALSE;
    }

    if (!DSQL_SUCCEEDED(dpi_alloc_con(hEnv, &hCon)))
    {
        CPLError(CE_Failure, CPLE_AppDefined,
                 "failed to alloc connection handle");
        return FALSE;
    }

    if (strlen(pszSchemaName))
    {
        if (!DSQL_SUCCEEDED(dpi_set_con_attr(
                hCon, DSQL_ATTR_CURRENT_SCHEMA,
                reinterpret_cast<sdbyte *>(const_cast<char *>(pszSchemaName)),
                static_cast<sdint4>(strlen(pszSchemaName)))))
        {
            CPLError(CE_Failure, CPLE_AppDefined, "failed to set con_attr");
            return FALSE;
        }
    }

    if (!DSQL_SUCCEEDED(dpi_login(
            hCon, reinterpret_cast<sdbyte *>(const_cast<char *>(pszDatabaseIn)),
            reinterpret_cast<sdbyte *>(const_cast<char *>(pszUseridIn)),
            reinterpret_cast<sdbyte *>(const_cast<char *>(pszPasswordIn)))))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "failed to login");
        return FALSE;
    }
    if (!DSQL_SUCCEEDED(dpi_set_con_attr(hCon, DSQL_ATTR_AUTOCOMMIT,
                                         DSQL_AUTOCOMMIT_OFF, 0)))
    {
        CPLError(CE_Failure, CPLE_AppDefined, "failed to set con_attr");
        return FALSE;
    }

    pszUserid = CPLStrdup(pszUseridIn);
    pszPassword = CPLStrdup(pszPasswordIn);
    pszDatabase = CPLStrdup(pszDatabaseIn);

    return TRUE;
}
