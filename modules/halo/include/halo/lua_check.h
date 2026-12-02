/*
 * Copyright (c) 2026 Brilliant Labs
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Argument checks for values that are not function arguments, such as table
 * fields and array elements. luaL_check*() on a stack-relative index names a
 * meaningless argument ("bad argument #-1"); these name the value instead,
 * e.g. "bad field 'quality' (string expected, got number)".
 */

#ifndef HALO_LUA_CHECK_H
#define HALO_LUA_CHECK_H

#include <string.h>

#include "lua.h"
#include "lauxlib.h"

/** Raise "bad <what> (<msg>)". Does not return. */
static inline int halo_lua_value_error(lua_State *L, const char *what, const char *msg)
{
	return luaL_error(L, "bad %s (%s)", what, msg);
}

/** Raise "bad <what> (<expected> expected, got <type>)". Does not return. */
static inline int halo_lua_type_error(lua_State *L, int idx, const char *what,
				      const char *expected)
{
	return luaL_error(L, "bad %s (%s expected, got %s)", what, expected,
			  luaL_typename(L, idx));
}

/** The integer at idx, raising an error that names it as <what> otherwise. */
static inline lua_Integer halo_lua_check_integer(lua_State *L, int idx, const char *what)
{
	int isnum;
	lua_Integer v = lua_tointegerx(L, idx, &isnum);

	if (!isnum) {
		if (lua_isnumber(L, idx)) {
			halo_lua_value_error(L, what, "number has no integer representation");
		}
		halo_lua_type_error(L, idx, what, "number");
	}
	return v;
}

/** The string at idx (numbers convert), raising an error naming <what> otherwise. */
static inline const char *halo_lua_check_string(lua_State *L, int idx, const char *what)
{
	const char *s = lua_tostring(L, idx);

	if (s == NULL) {
		halo_lua_type_error(L, idx, what, "string");
	}
	return s;
}

/** The index of the string at idx in the NULL-terminated list, as luaL_checkoption(). */
static inline int halo_lua_check_option(lua_State *L, int idx, const char *what,
					const char *const lst[])
{
	const char *name = halo_lua_check_string(L, idx, what);

	for (int i = 0; lst[i] != NULL; i++) {
		if (strcmp(lst[i], name) == 0) {
			return i;
		}
	}
	return luaL_error(L, "bad %s (invalid option '%s')", what, name);
}

#endif /* HALO_LUA_CHECK_H */
