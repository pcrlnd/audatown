/* AudioControl 0.1 | ABI implementada y probada en Windows x64.
 * C11 / C++17. Windows x64, little endian, proceso de 64 bits.
 * No incluye objetos Qt, STL o dependencias de Audatown. Ver INTEGRACION.md.
 */
#ifndef AUDIOCONTROL_AC_ABI_01_H
#define AUDIOCONTROL_AC_ABI_01_H
#include <stdint.h>
#include <stddef.h>

#if !defined(_WIN64)
#error "Perfil 0.1 definido para Windows de 64 bits"
#endif
#define AC_CALL __cdecl
#if defined(AC_BUILD_BRIDGE)
#define AC_API __declspec(dllexport)
#else
#define AC_API
#endif
#if defined(__cplusplus)
#define AC_CHECK(c) static_assert((c), #c)
extern "C" {
#else
#define AC_CHECK(c) _Static_assert((c), #c)
#endif

#define AC_ABI_MAJOR 0u
#define AC_ABI_MINOR 1u
#define AC_ENTRY "ac_bridge_open_0"
#define AC_MAX_JSON 1048576u
#define AC_CLOCK_SLOTS 256u
#define AC_MAP_MAGIC 0x314d4341u /* bytes A C M 1 */
typedef int32_t AcCode;
#define AC_OK 0
#define AC_EMPTY 1
#define AC_BUFFER_SMALL 2
#define AC_INVALID (-1)
#define AC_VERSION (-2)
#define AC_FULL (-3)
#define AC_CLOSED (-4)
#define AC_UNSUPPORTED (-5)
#define AC_BUSY (-6)
#define AC_FAILURE (-7)

/* Familias soportadas por el host. La autorización se resuelve por operación. */
#define AC_CAP_COMMANDS UINT64_C(1)
#define AC_CAP_SERVICES UINT64_C(2)
#define AC_CAP_EVENTS UINT64_C(4)
#define AC_CAP_CLOCK UINT64_C(8)
#define AC_CAP_OUTPUT UINT64_C(16)

#define AC_STOPPED 0u
#define AC_PLAYING 1u
#define AC_PAUSED 2u
#define AC_RECORDING 3u
#define AC_UNKNOWN 4u
#define AC_F_VALID 0x01u
#define AC_F_OUTPUT 0x02u
#define AC_F_LOOP 0x04u
#define AC_F_BREAK 0x08u
#define AC_F_GAP 0x10u
#define AC_F_RELATED 0x20u
#define AC_MAP_ALIVE 0x01u

#if defined(slots)
#pragma push_macro("slots")
#undef slots
#define AC_RESTORE_SLOTS_MACRO
#endif
#pragma pack(push, 8)
typedef struct AcClock01 {
    uint32_t size;
    uint32_t flags;
    uint64_t session_id;
    uint64_t project_id;
    uint64_t stream_id;
    uint64_t sequence;
    uint64_t epoch;
    int64_t present_qpc;
    int64_t end_qpc;
    uint64_t qpc_frequency;
    int64_t project_ns;
    int64_t end_project_ns;
    int64_t loop_start_ns;
    int64_t loop_end_ns;
    int64_t output_latency_ns;
    double project_rate_hz;
    double device_rate_hz;
    uint64_t related_request;
    uint32_t state;
    uint32_t frames;
} AcClock01;

typedef struct AcMapHeader01 {
    uint32_t magic;
    uint16_t major;
    uint16_t minor;
    uint32_t header_bytes;
    uint32_t slot_bytes;
    uint32_t capacity;
    uint32_t count;
    uint32_t next;
    uint32_t flags;
    uint64_t session_id;
    uint64_t project_id;
    int64_t heartbeat_qpc;
    uint64_t qpc_frequency;
} AcMapHeader01;

typedef struct AcMap01 {
    AcMapHeader01 header;
    AcClock01 slots[AC_CLOCK_SLOTS];
} AcMap01;

/* Todas las funciones de tabla se llaman fuera del callback de audio. */
typedef struct AcHost01 {
    uint32_t size;
    uint16_t major;
    uint16_t minor;
    uint64_t capabilities;
    uint64_t session_id;
    void* host;
    AcCode(AC_CALL* post)(void* host, uint64_t request_id, const uint8_t* json, uint32_t bytes);
    AcCode(AC_CALL* read_next)(void* host, uint64_t* request_id, uint8_t* dst, uint32_t capacity, uint32_t* bytes);
    AcCode(AC_CALL* clock_next)(void* host, AcClock01* dst, uint32_t capacity_bytes);
} AcHost01;

typedef struct AcBridge01 {
    uint32_t size;
    uint16_t major;
    uint16_t minor;
    void* bridge;
    AcCode(AC_CALL* quiesce)(void* bridge, uint32_t timeout_ms);
    void(AC_CALL* release)(void* bridge);
} AcBridge01;
#pragma pack(pop)
typedef AcCode(AC_CALL* AcOpen01)(const AcHost01* host, AcBridge01* out);
AC_API AcCode AC_CALL ac_bridge_open_0(const AcHost01* host, AcBridge01* out);

AC_CHECK(sizeof(void*) == 8);
AC_CHECK(sizeof(double) == 8);
AC_CHECK(sizeof(AcClock01) == 144);
AC_CHECK(offsetof(AcClock01, present_qpc) == 48);
AC_CHECK(offsetof(AcClock01, project_ns) == 72);
AC_CHECK(offsetof(AcClock01, project_rate_hz) == 112);
AC_CHECK(offsetof(AcClock01, related_request) == 128);
AC_CHECK(offsetof(AcClock01, state) == 136);
AC_CHECK(sizeof(AcMapHeader01) == 64);
AC_CHECK(offsetof(AcMapHeader01, heartbeat_qpc) == 48);
AC_CHECK(sizeof(AcMap01) == 36928);
AC_CHECK(offsetof(AcMap01, slots) == 64);
#if defined(AC_RESTORE_SLOTS_MACRO)
#pragma pop_macro("slots")
#undef AC_RESTORE_SLOTS_MACRO
#endif
AC_CHECK(sizeof(AcHost01) == 56);
AC_CHECK(offsetof(AcHost01, post) == 32);
AC_CHECK(sizeof(AcBridge01) == 32);
AC_CHECK(offsetof(AcBridge01, release) == 24);
#if defined(__cplusplus)
}
#endif
#undef AC_CHECK
#endif
