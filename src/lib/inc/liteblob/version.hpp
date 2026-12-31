/*
 * LiteBlob - Simple, streaming object storage.
 * Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
 * Developed by Partoska Laboratory team, <https://lab.partoska.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * You can contact the author(s) via email at ask <at> partoska.com.
 */

#ifndef LITEBLOB_VERSION_HPP_
#define LITEBLOB_VERSION_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Macros
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/** Major version. */
#define LB_VERSION_MAJOR 2

/** Minor version. */
#define LB_VERSION_MINOR 1

/** Patch version. */
#define LB_VERSION_PATCH 0

/** The value of a macro as a string. */
#define LB_XSTR(s) LB_STR (s)

/** Its argument as a string. */
#define LB_STR(s) #s

/** Version of libliteblob, e.g. "2.0.0". */
#define LB_VERSION                                                            \
  LB_XSTR (LB_VERSION_MAJOR)                                                  \
  "." LB_XSTR (LB_VERSION_MINOR) "." LB_XSTR (LB_VERSION_PATCH)

/** Value of the Server header in every response. */
#define LB_SERVER "LiteBlob v" LB_VERSION

#endif
