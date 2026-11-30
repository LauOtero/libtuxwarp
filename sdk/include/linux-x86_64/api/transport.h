/*
 * transport.h — Abstracción de transporte para libtuxwarp (C11)
 *
 * Este header define los tipos de transporte que libtuxwarp exporta. Los tipos
 * usan la convención de nomenclatura `tuxwarp_*` propia de la biblioteca.
 *
 * El objetivo es que los transportes EtherCAT y EtherTux de libtuxwarp sean
 * backends de transporte autónomos, proporcionando una conexión Ethernet ultra
 * eficiente equivalente a USB/CAN/UART.
 */
#ifndef TRANSPORT_H
#define TRANSPORT_H

#include "api/abi.h"
#include "libtuxwarp/libtuxwarp.h"
#include "protocols/ethertux.h"
#include "protocols/ethercat.h"

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Constant for max adapters - must be defined before tuxwarp_sirc_fast_t uses it */
#define TUXWARP_MAX_ADAPTERS 16

/* ============================================================================
 * Tipos de error de libtuxwarp
 * ============================================================================ */
typedef enum {
    TUXWARP_OK                         = 0,
    TUXWARP_ERR_NOMEM                  = -1,
    TUXWARP_ERR_INVAL                  = -2,
    TUXWARP_ERR_NOENT                  = -3,
    TUXWARP_ERR_EXIST                  = -4,
    TUXWARP_ERR_BUSY                   = -5,
    TUXWARP_ERR_AGAIN                  = -6,
    TUXWARP_ERR_NOSYS                  = -7,
    TUXWARP_ERR_PERM                   = -8,
    TUXWARP_ERR_IO                     = -9,
    TUXWARP_ERR_TIMEDOUT               = -10,
    TUXWARP_ERR_PROTO                  = -11,
    TUXWARP_ERR_OVERFLOW               = -12,
    TUXWARP_ERR_NOT_INITIALIZED        = -1000,
    TUXWARP_ERR_ALREADY_RUNNING        = -1001,
    TUXWARP_ERR_CONFIG_INVALID         = -1002,
    TUXWARP_ERR_HARDWARE_FAULT         = -1003,
    TUXWARP_ERR_RT_VIOLATION           = -1004,
    TUXWARP_ERR_SYNC_LOST              = -1005,
    TUXWARP_ERR_PLUGIN_LOAD            = -1006,
    TUXWARP_ERR_PLUGIN_API_MISMATCH    = -1007,
    TUXWARP_ERR_BACKPRESSURE           = -1028,
    TUXWARP_ERR_DROPPED                = -1029
} tuxwarp_err_t;

/* Alias para compatibilidad */
#define transport_err_t tuxwarp_err_t

/* ============================================================================
 * Tipos de transporte de libtuxwarp
 * ============================================================================ */

typedef enum {
    TUXWARP_TRANSPORT_USB      = 0,
    TUXWARP_TRANSPORT_UART     = 1,
    TUXWARP_TRANSPORT_CAN      = 2,
    TUXWARP_TRANSPORT_ETHERCAT = 3,
    TUXWARP_TRANSPORT_SPI      = 4,
    TUXWARP_TRANSPORT_I2C      = 5,
    TUXWARP_TRANSPORT_ETHERTUX = 6
} tuxwarp_transport_type_t;

/* Tipo de timestamp en nanosegundos */
typedef int64_t tuxwarp_timestamp_ns_t;

/* ============================================================================
 * Algoritmos de balanceo de carga
 * ============================================================================ */
typedef enum {
    TUXWARP_LOAD_BALANCE_ROUND_ROBIN = 0,      /* Rotación cíclica */
    TUXWARP_LOAD_BALANCE_WEIGHTED = 1,         /* Basado en salud/error rate */
    TUXWARP_LOAD_BALANCE_RATE_BASED = 2,       /* Basado en bandwidth por NIC */
    TUXWARP_LOAD_BALANCE_ADAPTIVE = 3,         /* Combina round-robin con health check */
    TUXWARP_LOAD_BALANCE_LEAST_LATENCY = 4,    /* Selecciona menor latency observada */
    TUXWARP_LOAD_BALANCE_QPOLICY = 5,          /* Quality-based: prioriza por QoS global */
} tuxwarp_load_balance_algo_t;

/* Tipos de prioridad para balanceo QOS */
typedef enum {
    TUXWARP_NIC_PRIORITY_CRITICAL = 0,  /* P0: emergency, ACK/NACK crítico */
    TUXWARP_NIC_PRIORITY_HIGH = 1,      /* P1: sync, heartbeat */
    TUXWARP_NIC_PRIORITY_NORMAL = 2,    /* P2: setpoints de control */
    TUXWARP_NIC_PRIORITY_LOW = 3,       /* P3: telemetría */
    TUXWARP_NIC_PRIORITY_BACKGROUND = 4 /* P4-P5: configuración, logs, bulk */
} tuxwarp_nic_priority_t;

/* ============================================================================
 * Health stats (estadísticas de salud del transporte)
 * ============================================================================ */

typedef struct {
    uint64_t last_success_ns;
    uint64_t last_failure_ns;
    uint64_t last_latency_ns;
    uint64_t last_state_change_ns;  /* Para circuit breaker timeout */
    uint32_t consecutive_failures;
    uint32_t consecutive_successes;
    double   error_rate;
    double   avg_latency_ns;
    double   throughput_mbps;
    uint32_t cb_state;  /* 0=CLOSED, 1=OPEN, 2=HALF_OPEN */
    uint32_t packet_sent;
    uint32_t packet_received;
    uint32_t packet_dropped;
    uint32_t seq_counter;  /* Para detección de pérdidas */
} tuxwarp_health_stats_t;

/* ============================================================================
 * Configuración del adaptador de transporte
 * ============================================================================ */

/* Modo de operación del adaptador (Master/Slave) */
#define ET_OP_MASTER  1u
#define ET_OP_SLAVE   0u

typedef enum {
    TUXWARP_NIC_MODE_MASTER = 0,   /* Modo maestro EtherTux (controla bus) */
    TUXWARP_NIC_MODE_SLAVE  = 1,   /* Modo esclavo EtherTux (responde maestro) */
} tuxwarp_nic_mode_t;

typedef struct {
    tuxwarp_transport_type_t type;
    const char* device_path;     /* Ruta del dispositivo (ej: enp2s0 para Ethernet) */
    uint32_t baudrate;           /* Para UART */
    uint32_t bitrate;            /* Para CAN/EtherCAT/EtherTux */
    bool flow_control;
    bool enable_failover;
    tuxwarp_transport_type_t fallback_type;
    const char* fallback_device;
    bool enable_multi_nic;       /* Habilitar múltiples NIC activas */
    double load_balance_threshold; /* Umbral de error para failover (0.0-1.0) */
    uint32_t priority;           /* Prioridad del adaptador (0=lowest) */
    tuxwarp_nic_mode_t operation_mode; /* Modo master/esclavo para EtherTux (default: MASTER) */
} tuxwarp_transport_adapter_config_t;

/* ============================================================================
 * Forward declarations
 * ============================================================================ */

typedef struct tuxwarp_transport_adapter_t tuxwarp_transport_adapter_t;
typedef struct tuxwarp_sirc_t tuxwarp_sirc_t;

/* ============================================================================
 * VTable del adaptador de transporte (interfaz abstracta - debe ir antes del struct)
 * ============================================================================ */

typedef struct tuxwarp_transport_adapter_t tuxwarp_transport_adapter_t;

typedef struct {
    uint32_t abi_version;
    tuxwarp_err_t (*open)(tuxwarp_transport_adapter_t* adapter);
    tuxwarp_err_t (*close)(tuxwarp_transport_adapter_t* adapter);
    tuxwarp_err_t (*send)(tuxwarp_transport_adapter_t* adapter,
                        const uint8_t* data, size_t len,
                        tuxwarp_timestamp_ns_t deadline);
    tuxwarp_err_t (*recv)(tuxwarp_transport_adapter_t* adapter,
                        uint8_t* buf, size_t* len,
                        tuxwarp_timestamp_ns_t deadline);
    tuxwarp_err_t (*flush)(tuxwarp_transport_adapter_t* adapter);
    tuxwarp_err_t (*get_stats)(tuxwarp_transport_adapter_t* adapter, void* stats_out);
    void (*destroy)(tuxwarp_transport_adapter_t* adapter);
    /* Extensiones para multi-NIC */
    tuxwarp_err_t (*activate)(tuxwarp_transport_adapter_t* adapter);
    tuxwarp_err_t (*deactivate)(tuxwarp_transport_adapter_t* adapter);
} tuxwarp_transport_vtable_t;

/* ============================================================================
 * Estructura del adaptador de transporte (implementación concreta)
 * ============================================================================ */

struct tuxwarp_transport_adapter_t {
    const tuxwarp_transport_vtable_t* vtable;
    void* impl;                              /* Implementación específica del protocolo */
    tuxwarp_transport_adapter_config_t config;
    bool active;
    tuxwarp_health_stats_t health;
    pthread_mutex_t mutex;
    uint32_t sequence;                       /* Secuencia para detección de duplicados */
    int8_t priority;                       /* Prioridad del adaptador (0=highest) */
};

/* ============================================================================
 * Lock-free fast path for multi-NIC adapter selection
 * ============================================================================ */

/* Estructura para selección lock-free de adaptadores.
   Proporciona acceso atómico a:
   - adapter primary (rápido, hot path)
   - adapters array (atómicos por índice)
   - adapter_count (atómico)
   - priority_map[6][TUXWARP_MAX_ADAPTERS] → O(1) selección por priority */
typedef struct {
    _Atomic(tuxwarp_transport_adapter_t*) primary;
    _Atomic(tuxwarp_transport_adapter_t*) adapters[TUXWARP_MAX_ADAPTERS];
    _Atomic uint32_t adapter_count;

    uint8_t priority_map[6][TUXWARP_MAX_ADAPTERS];  // priority → adapter indices
} tuxwarp_sirc_fast_t;

/* ============================================================================
 * Multi-NIC SIRC Configuration
 * ============================================================================ */

typedef struct {
    uint32_t max_adapters;             /* Máximo adaptadores simultáneos */
    tuxwarp_load_balance_algo_t load_balance_algo;
    bool enable_load_balancing;        /* Habilitar balanceo automático */
    bool enable_failover;              /* Habilitar failover automático */
    uint64_t health_check_interval_ns; /* Intervalo health check */
    double health_threshold_error_rate; /* Umbral error rate (0.0-1.0) */
    uint32_t failure_threshold;        /* Fallos consecutivos para mark DOWN */
    uint32_t recovery_timeout_ms;      /* Tiempo a esperar antes de retry */
    uint32_t priority;                 /* Prioridad global (0=highest) */
} tuxwarp_sirc_multi_nic_config_t;

/* ============================================================================
 * Estructura completa del SIRC (Multi-NIC Support)
 * ============================================================================ */

/* Forward declarations for circular references */
struct tuxwarp_transport_adapter_t;
struct tuxwarp_sirc_t;

/* Constant for max adapters (already defined earlier) */
#define TUXWARP_HEALTH_HISTORY_SIZE 1024

/* Circuit breaker states */
#define TUXWARP_CB_CLOSED     0
#define TUXWARP_CB_OPEN       1
#define TUXWARP_CB_HALF_OPEN  2

/* Sistema de estadísticas agregadas */
typedef struct {
    double avg_latency_ns;
    double stddev_latency_ns;
    double error_rate;
    double throughput_mbps;
    uint64_t packet_loss_estimate;
    bool circuit_breaker_tripped;
    bool degraded;
    int8_t effective_priority;
    uint32_t latency_percentile_99;
    uint64_t last_adaptation_ns;
} tuxwarp_multi_nic_aggregate_stats_internal_t;

/* Definición completa de la estructura SIRC (abi-compatible) */
struct tuxwarp_sirc_t {
    /* Array de adaptadores (multi-NIC) */
    tuxwarp_transport_adapter_t* adapters[TUXWARP_MAX_ADAPTERS];
    uint32_t adapter_count;

    /* Sistema de balanceo de carga */
    tuxwarp_sirc_multi_nic_config_t config;
    uint32_t next_adapter_idx;

    /* Array de salud histórica */
    double latency_history[TUXWARP_HEALTH_HISTORY_SIZE];
    size_t latency_history_idx;

    /* Atomos para hot path */
    _Atomic uint32_t active_adapter_count;

    /* Sincronización */
    pthread_mutex_t mutex;

    /* Estado global */
    bool initialized;

    /* Extensiones para optimización multi-NIC */
    _Atomic uint8_t selected_adapter_cache;
    _Atomic uint64_t adaptation_timestamp;
    int8_t effective_priority_cache[TUXWARP_MAX_ADAPTERS];
    bool failover_prepared[TUXWARP_MAX_ADAPTERS];
    uint64_t circuit_breaker_count;
    uint64_t failover_count;

    /* Fast path lock-free multi-NIC adapter selection */
    tuxwarp_sirc_fast_t sirc_fast;
};

/* ============================================================================
 * Constantes EtherTux (compatibles con tuxwarp_sdk.h)
 * ============================================================================ */

#define TUXWARP_ET_P0        0
#define TUXWARP_ET_P1        1
#define TUXWARP_ET_P2        2
#define TUXWARP_ET_P3        3
#define TUXWARP_ET_P4        4
#define TUXWARP_ET_P5        5

#define TUXWARP_ET_TYPE_DATA            0x01
#define TUXWARP_ET_TYPE_FEC             0x02
#define TUXWARP_ET_TYPE_CONTROL         0x03
#define TUXWARP_ET_TYPE_SYNC            0x04
#define TUXWARP_ET_TYPE_LAPM            0x05
#define TUXWARP_ET_TYPE_DISCOVERY       0x06

#define TUXWARP_ET_MAX_PAYLOAD 1478u

/* ============================================================================
 * Constantes EtherCAT
 * ============================================================================ */

#define TUXWARP_EC_ETHERTYPE 0x88A4

/* ============================================================================
 * Tipos EtherTux (alias de los tipos de libtuxwarp con prefijo TUXRT)
 * ============================================================================ */

typedef et_type_t tuxwarp_et_type_t;
typedef et_priority_t tuxwarp_et_priority_t;
typedef et_state_t tuxwarp_et_state_t;
typedef et_header_t tuxwarp_et_header_t;
typedef et_qos_config_t tuxwarp_et_qos_config_t;
typedef et_bucket_cfg_t tuxwarp_et_bucket_cfg_t;
typedef et_qos_stats_t tuxwarp_et_qos_stats_t;
typedef et_sched_t tuxwarp_et_sched_t;
typedef et_slot_t tuxwarp_et_slot_t;
typedef et_fec_mode_t tuxwarp_et_fec_mode_t;
typedef et_master_t tuxwarp_et_master_t;
typedef et_node_t tuxwarp_et_node_t;
typedef et_tx_mode_t tuxwarp_et_tx_mode_t;
typedef et_aalid_config_t tuxwarp_et_aalid_config_t;

/* ============================================================================
 * Helper functions (alias de funciones de libtuxwarp)
 * ============================================================================ */

static inline tuxwarp_timestamp_ns_t tuxwarp_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (tuxwarp_timestamp_ns_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Notas: tuxwarp_sirc_update_health_success/failure son implementados en transport.c */
API void tuxwarp_sirc_update_health_success(tuxwarp_transport_adapter_t* adapter);
API void tuxwarp_sirc_update_health_failure(tuxwarp_transport_adapter_t* adapter);

/* ============================================================================
 * Registro de transportes (legacy - para compatibilidad)
 * ============================================================================ */

API tuxwarp_err_t tuxwarp_sirc_register_transport(tuxwarp_sirc_t* sirc,
                                                          const tuxwarp_transport_adapter_config_t* cfg,
                                                          const tuxwarp_transport_vtable_t* vtable);

API tuxwarp_err_t tuxwarp_sirc_set_active_transport(tuxwarp_sirc_t* sirc, tuxwarp_transport_type_t type);

API tuxwarp_err_t tuxwarp_sirc_trigger_failover(tuxwarp_sirc_t* sirc, tuxwarp_transport_type_t target);

/* VTables exportados por los transportes */
extern const tuxwarp_transport_vtable_t tuxwarp_transport_ethertux_vtable;
#ifndef BUILDING_ETHERCAT_TRANSPORT
extern const tuxwarp_transport_vtable_t tuxwarp_transport_ethercat_vtable;
#endif

/* ============================================================================
 * Fábrica de adaptadores de bus Ethernet deterministas
 *
 * `tuxwarp_transport_vtable(type)` devuelve la vtable del bus (ETHERCAT o
 * ETHERTUX) o NULL si el tipo no tiene backend en esta biblioteca (los buses
 * USB/UART/CAN/SPI/I2C viven en libtuxrt_core). Despacho O(1), sin asignación.
 *
 * `tuxwarp_transport_adapter_create(cfg, &adapter)` instancia un adaptador y
 * los wrappers delegan en la vtable. `calloc` sólo en `create`; `send/recv`
 * añaden una comprobación de puntero + una llamada indirecta (WCET O(1)).
 * ============================================================================ */
API const tuxwarp_transport_vtable_t* tuxwarp_transport_vtable(
    tuxwarp_transport_type_t type);
API tuxwarp_err_t tuxwarp_transport_adapter_create(
    const tuxwarp_transport_adapter_config_t* cfg,
    tuxwarp_transport_adapter_t** out_adapter);
API tuxwarp_err_t tuxwarp_transport_adapter_open(
    tuxwarp_transport_adapter_t* adapter);
API tuxwarp_err_t tuxwarp_transport_adapter_close(
    tuxwarp_transport_adapter_t* adapter);
API tuxwarp_err_t tuxwarp_transport_adapter_send(
    tuxwarp_transport_adapter_t* adapter, const uint8_t* data, size_t len,
    tuxwarp_timestamp_ns_t deadline);
API tuxwarp_err_t tuxwarp_transport_adapter_recv(
    tuxwarp_transport_adapter_t* adapter, uint8_t* buf, size_t* len,
    tuxwarp_timestamp_ns_t deadline);
API tuxwarp_err_t tuxwarp_transport_adapter_flush(
    tuxwarp_transport_adapter_t* adapter);
API void tuxwarp_transport_adapter_destroy(
    tuxwarp_transport_adapter_t* adapter);

/* Convenience wrappers */
API tuxwarp_err_t tuxwarp_sirc_register_ethertux(tuxwarp_sirc_t* sirc,
                                                        const tuxwarp_transport_adapter_config_t* cfg);

API tuxwarp_err_t tuxwarp_sirc_register_ethercat(tuxwarp_sirc_t* sirc,
                                                        const tuxwarp_transport_adapter_config_t* cfg);

/* ============================================================================
 * NUEVAS APIs: Soporte Multi-NIC y Balanceo Automático
 * ============================================================================ */

/* Crear SIRC con configuración multi-NIC */
API tuxwarp_err_t tuxwarp_sirc_create_multi(const tuxwarp_sirc_multi_nic_config_t* cfg,
                                                     size_t max_adapters,
                                                     tuxwarp_sirc_t** out_sirc);

/* Obtener adaptador por índice (para multi-NIC) */
API tuxwarp_err_t tuxwarp_sirc_get_adapter(tuxwarp_sirc_t* sirc, size_t index,
                                                   tuxwarp_transport_adapter_t** out_adapter);

/* Enviar a través del adaptador más óptimo (balanceo automático) */
API tuxwarp_err_t tuxwarp_sirc_send_multi(tuxwarp_sirc_t* sirc,
                                                  const uint8_t* data, size_t len,
                                                  tuxwarp_timestamp_ns_t deadline,
                                                  size_t* out_used_index);

/* Recibir del adaptador activo con menor latencia */
API tuxwarp_err_t tuxwarp_sirc_recv_multi(tuxwarp_sirc_t* sirc,
                                                  uint8_t* buf, size_t* len,
                                                  tuxwarp_timestamp_ns_t deadline);

/* Actualizar health de todos los adaptadores */
API void tuxwarp_sirc_update_multi_health(tuxwarp_sirc_t* sirc);

/* Activar/desactivar adaptador específico */
API tuxwarp_err_t tuxwarp_sirc_activate_adapter(tuxwarp_sirc_t* sirc, size_t index);
API tuxwarp_err_t tuxwarp_sirc_deactivate_adapter(tuxwarp_sirc_t* sirc, size_t index);

/* Obtener estadísticas de todos los adaptadores */
API tuxwarp_err_t tuxwarp_sirc_get_multi_stats(tuxwarp_sirc_t* sirc,
                                                       tuxwarp_health_stats_t* out_stats,
                                                       size_t max_count, size_t* out_count);

/* Destruir SIRC multi-NIC */
API void tuxwarp_sirc_destroy_multi(tuxwarp_sirc_t* sirc);

/* ============================================================================
 * APIs Avanzadas: Balanceo Adaptive con ML simple y QoS dinámico
 * ============================================================================ */

/* Estadísticas agregadas de multi-NIC para toma de decisiones */
typedef struct {
    double avg_latency_ns;
    double stddev_latency_ns;
    double error_rate;
    double throughput_mbps;
    uint64_t packet_loss_estimate;     /* Estimación de pérdida extrapolada */
    bool circuit_breaker_tripped;
    bool degraded;                     /* true si QoS degrada prioridad */
    int8_t effective_priority;       /* Prioridad efectiva tras LAPM */
    uint32_t latency_percentile_99;  /* Percentil 99 de latency observada */
    uint64_t last_adaptation_ns;       /* Cuándo se actualizó el modelo */
} tuxwarp_multi_nic_aggregate_stats_t;

/* Enviar con prioridad explícita (para QoS global) */
API tuxwarp_err_t tuxwarp_sirc_send_multi_priority(tuxwarp_sirc_t* sirc,
                                                          const uint8_t* data, size_t len,
                                                          tuxwarp_nic_priority_t priority,
                                                          tuxwarp_timestamp_ns_t deadline,
                                                          size_t* out_used_index);

/* Obtener estadísticas agregadas para decisiones de balanceo */
API tuxwarp_err_t tuxwarp_sirc_get_aggregate_stats(tuxwarp_sirc_t* sirc,
                                                        tuxwarp_multi_nic_aggregate_stats_t* out_stats);

/* Reconfigurar algoritmo de balanceo en tiempo de ejecución */
API tuxwarp_err_t tuxwarp_sirc_set_load_balance_algo(tuxwarp_sirc_t* sirc,
                                                           tuxwarp_load_balance_algo_t algo);

/* Forzar failover a un adaptador específico por nombre de interfaz */
API tuxwarp_err_t tuxwarp_sirc_failover_to_interface(tuxwarp_sirc_t* sirc,
                                                              const char* ifname);

/* Obtener todas las interfaces disponibles */
API tuxwarp_err_t tuxwarp_sirc_enumerate_interfaces(tuxwarp_sirc_t* sirc,
                                                           const char** out_ifaces,
                                                           size_t max_count, size_t* out_count);

/* Resetear contadores de salud de todos los adaptadores */
API void tuxwarp_sirc_reset_multi_health(tuxwarp_sirc_t* sirc);

/* ============================================================================
 * Fast Channel Switching -Cambio rápido entre canales
 * ============================================================================ */

/* Pre-activar un adaptador para failover ultra-rápido (warm standby) */
API tuxwarp_err_t tuxwarp_sirc_prepare_failover(tuxwarp_sirc_t* sirc, size_t index);

/* Verificar si failover está listo */
API bool tuxwarp_sirc_is_failover_ready(tuxwarp_sirc_t* sirc, size_t index);

#ifdef __cplusplus
}
#endif

#endif /* TRANSPORT_H */