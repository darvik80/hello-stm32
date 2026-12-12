#ifndef RPC_API_H
#define RPC_API_H

/**
 * @file rpc_api.h
 * @brief Extended C API ("rpc.v1") exported by the `rpc` applet.
 *
 * `iot` forwards two RPC methods here:
 *   - `cmd`: operator console commands (exec). Lines that stream data or reboot are refused.
 *   - `applet` `install-*`: applet image transfer (transfer). Only the !PUT / !D / !END /
 *     !ABORT lines of the console protocol, and only into apps/<name>.app or apps/<name>.json
 *     of an applet that is not running.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RPC_API_V1_NAME "rpc.v1"

typedef struct {
    uint32_t version;   /* 2 */

    /**
     * @brief Run one console command, e.g. "!APPS" or "APPS" (the '!' is optional).
     * @param line  NUL-terminated command, no newline.
     * @param out   Receives the reply text (NUL-terminated, truncated to cap-1).
     * @return 0 when the command was run (the reply may still be "!ERR ..."), -1 on bad input.
     */
    int (*exec)(const char* line, char* out, uint32_t cap);

    /**
     * @brief Run one transfer line: "!PUT flash apps/<name>.<app|json> <size> <crc32>",
     *        "!D <seq> <crc32> <base64>", "!END" or "!ABORT".
     * @return 0 when the line was run (the reply may be "!ERR ..."), -1 on bad input.
     */
    int (*transfer)(const char* line, char* out, uint32_t cap);
} RpcApiV1;

#ifdef __cplusplus
}
#endif

#endif /* RPC_API_H */
