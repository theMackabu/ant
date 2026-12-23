#include <compat.h> // IWYU pragma: keep

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "server_internal.h"
#include "net/listener.h"

#define CONFIG_GET(name, object, key)             \
  ant_value_t name = js_get(js, (object), (key)); \
  if (is_err(name)) return name

static ant_value_t config_string(ant_t *js, ant_value_t value, const char *name, char **out) {
  if (is_nullish(value)) return Ant_Value_Undefined;
  if (vtype(value) != kTypeString)
    return js_mkerr_typed(js, JS_ERR_TYPE, "server %s must be a string", name);

  char *copy = strdup(js_getstr(js, value, NULL));
  if (!copy) return Ant_Error_CreateOutOfMemory(js);

  free(*out);
  *out = copy;
  return Ant_Value_Undefined;
}

ant_value_t server_config_seconds(ant_t *js, ant_value_t value, const char *name, uint64_t *out_ms) {
  if (is_nullish(value)) return Ant_Value_Undefined;
  if (vtype(value) != kTypeNumber)
    return js_mkerr_typed(js, JS_ERR_TYPE, "server %s must be a number", name);

  double ms = Ant_Value_AsNumberUnchecked(value) * 1000.0;
  if (!isfinite(ms) || ms < 0)
    return js_mkerr_typed(js, JS_ERR_RANGE, "server %s must be >= 0", name);

  *out_ms = ms >= (double)INT64_MAX ? (uint64_t)INT64_MAX : (uint64_t)ms;
  return Ant_Value_Undefined;
}

static ant_value_t config_websocket(ant_t *js, ant_value_t websocket, server_config_t *config) {
  if (is_nullish(websocket)) return Ant_Value_Undefined;
  if (!is_object_type(websocket))
    return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket must be an object");

  CONFIG_GET(idle_timeout, websocket, "idleTimeout");
  CONFIG_GET(max_payload, websocket, "maxPayloadLength");
  CONFIG_GET(deflate, websocket, "perMessageDeflate");

  ant_value_t error = server_config_seconds(js, idle_timeout, "websocket.idleTimeout", &config->websocket_idle_timeout_ms);
  if (is_err(error)) return error;

  if (!is_nullish(max_payload)) {
    if (vtype(max_payload) != kTypeNumber)
      return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket.maxPayloadLength must be a number");

    double length = Ant_Value_AsNumberUnchecked(max_payload);
    if (!isfinite(length) || length < 1 || length > (double)SIZE_MAX)
      return js_mkerr_typed(js, JS_ERR_RANGE, "server websocket.maxPayloadLength must be > 0");

    config->websocket_max_payload_len = length >= (double)SIZE_MAX ? SIZE_MAX : (size_t)length;
  }

  if (!is_nullish(deflate)) {
    if (vtype(deflate) != kTypeBool && !is_object_type(deflate))
      return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket.perMessageDeflate must be a boolean or object");

    config->websocket_per_message_deflate = is_object_type(deflate) || js_truthy(js, deflate);
  }

  return Ant_Value_Undefined;
}

static ant_value_t config_read(ant_t *js, ant_value_t options, server_config_t *config) {
  ant_value_t error = Ant_Value_Undefined;
  if (!config->hostname) return Ant_Error_CreateOutOfMemory(js);

  CONFIG_GET(unix_path, options, "unix");
  CONFIG_GET(tls, options, "tls");

  error = config_string(js, unix_path, "unix", &config->unix_path);
  if (is_err(error)) return error;

  if (!is_nullish(tls))
    return js_mkerr_typed(js, JS_ERR_TYPE, "tls server config is not implemented yet");

  CONFIG_GET(fd, options, "fd");
  if (!is_nullish(fd)) {
    double number = vtype(fd) == kTypeNumber ? Ant_Value_AsNumberUnchecked(fd) : -1;
    if (!(number >= 0 && number <= INT_MAX) || number != (double)(int)number)
      return js_mkerr_typed(js, JS_ERR_TYPE, "server fd must be a non-negative integer");

    config->fd = (int)number;
  }

  CONFIG_GET(port, options, "port");
  CONFIG_GET(hostname, options, "hostname");
  CONFIG_GET(idle_timeout, options, "idleTimeout");
  CONFIG_GET(request_timeout, options, "requestTimeout");
  CONFIG_GET(max_body, options, "maxRequestBodySize");
  CONFIG_GET(websocket, options, "websocket");

  if (!is_nullish(port)) {
    if (vtype(port) != kTypeNumber)
      return js_mkerr_typed(js, JS_ERR_TYPE, "server port must be a number");

    double number = Ant_Value_AsNumberUnchecked(port);
    if (!(number > -1 && number < 65536))
      return js_mkerr_typed(js, JS_ERR_RANGE, "server port must be between 0 and 65535");

    config->port = (int)number;
  }

  error = config_string(js, hostname, "hostname", &config->hostname);
  if (is_err(error)) return error;

  error = server_config_seconds(js, idle_timeout, "idleTimeout", &config->idle_timeout_ms);
  if (is_err(error)) return error;

  error = server_config_seconds(js, request_timeout, "requestTimeout", &config->request_timeout_ms);
  if (is_err(error)) return error;

  if (!is_nullish(max_body)) {
    double size = vtype(max_body) == kTypeNumber ? Ant_Value_AsNumberUnchecked(max_body) : 0;
    if (!(size >= 1))
      return js_mkerr_typed(js, JS_ERR_RANGE, "server maxRequestBodySize must be a number > 0");

    config->max_request_body_size = size >= (double)SIZE_MAX ? SIZE_MAX : (size_t)size;
  }

  return config_websocket(js, websocket, config);
}

void server_config_free(server_config_t *config) {
  free(config->hostname);
  free(config->unix_path);
  config->hostname = NULL;
  config->unix_path = NULL;
}

ant_value_t server_config_parse(ant_t *js, ant_value_t options, server_config_t *out) {
  *out = (server_config_t){
    .hostname = strdup(ant_listener_any_host()),
    .fd = -1,
    .port = 3000,
    .request_timeout_ms = 30000,
    .idle_timeout_ms = 30000,
    .websocket_idle_timeout_ms = 120000,
    .websocket_max_payload_len = 16u * 1024u * 1024u,
    .max_request_body_size = 128u * 1024u * 1024u,
  };

  ant_value_t error = config_read(js, options, out);
  if (is_err(error)) server_config_free(out);
  return error;
}
