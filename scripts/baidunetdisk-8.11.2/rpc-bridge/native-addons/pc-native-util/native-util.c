/*
 * Compatible replacement for @baidu/pc-electron-native-util (1.0.4).
 *
 * The closed-source x86_64 addon exports BetterCompare(string, string) and
 * SortByKey(array, key, ascending).  Both are implemented here with the same
 * N-API module shape and the same observable behaviour:
 *
 *   BetterCompare  -> glibc strverscmp() of the two UTF-8 strings (raw int,
 *                     returned as a double, exactly like the original).
 *   SortByKey      -> returns a *new* array holding the same object references,
 *                     ordered by the string property <key> using the same
 *                     version-aware comparison.
 *
 * Error messages were extracted from the original binary by running it under
 * x86_64 Node 16.17.1 (LATX) and are reproduced verbatim.
 *
 * No JavaScript in app.asar needs to change: index.js already does
 *   var addon = require('bindings')('native-util.node')
 *   exports.BetterCompare = addon.BetterCompare
 */

#define _GNU_SOURCE

#include <node_api.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static napi_value throw_type_error(napi_env env, const char *message) {
  napi_throw_type_error(env, NULL, message);
  return NULL;
}

static bool value_is_string(napi_env env, napi_value value) {
  napi_valuetype type;
  if (napi_typeof(env, value, &type) != napi_ok) {
    return false;
  }
  return type == napi_string;
}

/* Copy a JS string to a NUL-terminated UTF-8 buffer (caller frees). */
static char *value_to_utf8(napi_env env, napi_value value) {
  size_t length = 0;
  if (napi_get_value_string_utf8(env, value, NULL, 0, &length) != napi_ok) {
    return NULL;
  }
  char *buffer = (char *)malloc(length + 1);
  if (buffer == NULL) {
    return NULL;
  }
  size_t copied = 0;
  if (napi_get_value_string_utf8(env, value, buffer, length + 1, &copied) !=
      napi_ok) {
    free(buffer);
    return NULL;
  }
  buffer[copied] = '\0';
  return buffer;
}

/* ------------------------------------------------------------------ */
/* BetterCompare(a, b)                                                */
/* ------------------------------------------------------------------ */

static napi_value BetterCompare(napi_env env, napi_callback_info info) {
  size_t argc = 3; /* read one extra to detect "wrong number of arguments" */
  napi_value argv[3];
  if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok) {
    return NULL;
  }

  if (argc != 2) {
    return throw_type_error(env, "function needs 2 arguments!");
  }
  if (!value_is_string(env, argv[0])) {
    return throw_type_error(env, "1st argument should be a string!");
  }
  if (!value_is_string(env, argv[1])) {
    return throw_type_error(env, "2nd argument should be a string!");
  }

  char *left = value_to_utf8(env, argv[0]);
  char *right = value_to_utf8(env, argv[1]);
  if (left == NULL || right == NULL) {
    free(left);
    free(right);
    napi_throw_error(env, NULL, "out of memory");
    return NULL;
  }

  int result = strverscmp(left, right);

  free(left);
  free(right);

  napi_value output;
  if (napi_create_double(env, (double)result, &output) != napi_ok) {
    return NULL;
  }
  return output;
}

/* ------------------------------------------------------------------ */
/* SortByKey(array, key, ascending)                                   */
/* ------------------------------------------------------------------ */

typedef struct {
  napi_value object;
  char *sort_key;
} sort_item;

typedef struct {
  int ascending;
} sort_context;

static int compare_items(const void *a, const void *b, void *context) {
  const sort_item *left = (const sort_item *)a;
  const sort_item *right = (const sort_item *)b;
  const sort_context *ctx = (const sort_context *)context;

  int result = strverscmp(left->sort_key, right->sort_key);
  return ctx->ascending ? result : -result;
}

static napi_value SortByKey(napi_env env, napi_callback_info info) {
  size_t argc = 4;
  napi_value argv[4];
  if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok) {
    return NULL;
  }

  if (argc != 3) {
    return throw_type_error(env, "function needs 3 arguments!");
  }

  bool is_array = false;
  if (napi_is_array(env, argv[0], &is_array) != napi_ok || !is_array) {
    return throw_type_error(env, "1st argument should be an array!");
  }
  if (!value_is_string(env, argv[1])) {
    return throw_type_error(env, "2nd argument should be a string!");
  }

  napi_valuetype ascending_type;
  if (napi_typeof(env, argv[2], &ascending_type) != napi_ok ||
      ascending_type != napi_boolean) {
    return throw_type_error(env, "3rd argument should be a boolean!");
  }

  bool ascending = false;
  if (napi_get_value_bool(env, argv[2], &ascending) != napi_ok) {
    return NULL;
  }

  uint32_t length = 0;
  if (napi_get_array_length(env, argv[0], &length) != napi_ok) {
    return NULL;
  }

  sort_item *items = NULL;
  if (length > 0) {
    items = (sort_item *)calloc(length, sizeof(sort_item));
    if (items == NULL) {
      napi_throw_error(env, NULL, "out of memory");
      return NULL;
    }
  }

  /* Collect the objects and the string values to sort by. */
  for (uint32_t i = 0; i < length; i++) {
    napi_value element;
    if (napi_get_element(env, argv[0], i, &element) != napi_ok) {
      goto fail_generic;
    }

    napi_valuetype element_type;
    if (napi_typeof(env, element, &element_type) != napi_ok ||
        element_type != napi_object) {
      goto fail_not_object;
    }

    bool has_key = false;
    if (napi_has_property(env, element, argv[1], &has_key) != napi_ok) {
      goto fail_generic;
    }
    if (!has_key) {
      goto fail_missing_key;
    }

    napi_value key_value;
    if (napi_get_property(env, element, argv[1], &key_value) != napi_ok) {
      goto fail_generic;
    }
    if (!value_is_string(env, key_value)) {
      goto fail_bad_key;
    }

    char *sort_key = value_to_utf8(env, key_value);
    if (sort_key == NULL) {
      goto fail_generic;
    }

    items[i].object = element;
    items[i].sort_key = sort_key;
  }

  if (length > 1) {
    sort_context ctx;
    ctx.ascending = ascending ? 1 : 0;
    qsort_r(items, length, sizeof(sort_item), compare_items, &ctx);
  }

  napi_value output;
  if (napi_create_array_with_length(env, length, &output) != napi_ok) {
    goto fail_generic;
  }
  for (uint32_t i = 0; i < length; i++) {
    if (napi_set_element(env, output, i, items[i].object) != napi_ok) {
      goto fail_generic;
    }
  }

  for (uint32_t i = 0; i < length; i++) {
    free(items[i].sort_key);
  }
  free(items);
  return output;

fail_not_object:
  napi_throw_type_error(env, NULL, "1st argument should be an array of object");
  goto cleanup;
fail_missing_key:
  napi_throw_type_error(env, NULL,
                        "1st argument should be an array of object with key");
  goto cleanup;
fail_bad_key:
  napi_throw_type_error(env, NULL, "key should be a string");
  goto cleanup;
fail_generic:
  napi_throw_error(env, NULL, "internal error");
cleanup:
  if (items != NULL) {
    for (uint32_t i = 0; i < length; i++) {
      free(items[i].sort_key);
    }
    free(items);
  }
  return NULL;
}

/* ------------------------------------------------------------------ */

static napi_value Init(napi_env env, napi_value exports) {
  napi_value fn;

  if (napi_create_function(env, "BetterCompare", NAPI_AUTO_LENGTH, BetterCompare,
                           NULL, &fn) != napi_ok) {
    napi_throw_error(env, NULL, "failed to create BetterCompare");
    return NULL;
  }
  if (napi_set_named_property(env, exports, "BetterCompare", fn) != napi_ok) {
    napi_throw_error(env, NULL, "failed to export BetterCompare");
    return NULL;
  }

  if (napi_create_function(env, "SortByKey", NAPI_AUTO_LENGTH, SortByKey, NULL,
                           &fn) != napi_ok) {
    napi_throw_error(env, NULL, "failed to create SortByKey");
    return NULL;
  }
  if (napi_set_named_property(env, exports, "SortByKey", fn) != napi_ok) {
    napi_throw_error(env, NULL, "failed to export SortByKey");
    return NULL;
  }

  return exports;
}

NAPI_MODULE_INIT() { return Init(env, exports); }
