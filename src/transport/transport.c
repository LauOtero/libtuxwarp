/**
 * transport.c — Core de transporte para libtuxwarp
 *
 * Implementa las funciones SIRC que son llamadas desde los transportes
 */

/* No comment - General transport */
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sched.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stdatomic.h>

#include "transport.h"

/* Configuraciones de rendimiento adicionales */
#define CONFIG_MIN_PRIORITY 10
#define CONFIG_RT_STACK_SIZE (128 * 1024)
#define CONFIG_MAX_ADAPTERS TUXWARP_MAX_ADAPTERS

/* Helper: obtener timestamp monotonic RAW (RT-safe) */
static inline tuxwarp_timestamp_ns_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (tuxwarp_timestamp_ns_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* ============================================================================
 * Implementación de funciones SIRC - Health Management
 * ============================================================================ */

void tuxwarp_sirc_update_health_success(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter) return;

    tuxwarp_timestamp_ns_t now = now_ns();

    pthread_mutex_lock(&adapter->mutex);

    adapter->health.last_success_ns = now;
    adapter->health.consecutive_successes++;

    if (adapter->health.consecutive_failures > 0) {
        adapter->health.consecutive_failures = 0;
        adapter->health.error_rate *= 0.5;  /* Recuperación */
    }

    /* Actualizar promedio de latencia con exp movil */
    if (adapter->health.last_success_ns > 0) {
        double latency = (double)(now - adapter->health.last_success_ns);
        adapter->health.avg_latency_ns = adapter->health.avg_latency_ns * 0.9 + latency * 0.1;
    }

    /* Circuit breaker: cerrar si estaba ABRIento */
    if (adapter->health.cb_state == TUXWARP_CB_OPEN) {
        adapter->health.cb_state = TUXWARP_CB_HALF_OPEN;
    }

    pthread_mutex_unlock(&adapter->mutex);
}

void tuxwarp_sirc_update_health_failure(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter) return;

    tuxwarp_timestamp_ns_t now = now_ns();

    pthread_mutex_lock(&adapter->mutex);

    adapter->health.last_failure_ns = now;
    adapter->health.consecutive_failures++;
    adapter->health.consecutive_successes = 0;

    /* Incrementar error rate con ponderación */
    adapter->health.error_rate = adapter->health.error_rate * 0.9 + 0.1;

    /* Circuit breaker: abrir si threshold excedido */
    if (adapter->health.consecutive_failures >= 5 &&
        adapter->health.error_rate > 0.1) {
        adapter->health.cb_state = TUXWARP_CB_OPEN;
    }

    pthread_mutex_unlock(&adapter->mutex);
}

/* ============================================================================
 * Registro de transportes (legacy - para compatibilidad)
 * ============================================================================ */

tuxwarp_err_t tuxwarp_sirc_register_transport(tuxwarp_sirc_t* sirc,
                                         const tuxwarp_transport_adapter_config_t* cfg,
                                         const tuxwarp_transport_vtable_t* vtable) {
    if (!sirc || !cfg || !vtable) {
        return TUXWARP_ERR_INVAL;
    }

    pthread_mutex_lock(&sirc->mutex);

    /* Buscar hueco disponible */
    size_t idx = sirc->adapter_count;
    if (idx >= CONFIG_MAX_ADAPTERS) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_INVAL;
    }

    /* Si ya existe un adaptador para este device, reemplazarlo */
    for (size_t i = 0; i < idx; i++) {
        if (sirc->adapters[i] &&
            sirc->adapters[i]->config.device_path &&
            strcmp(sirc->adapters[i]->config.device_path, cfg->device_path) == 0) {
            /* Cerrar adaptador existente */
            if (sirc->adapters[i]->vtable && sirc->adapters[i]->vtable->close) {
                sirc->adapters[i]->vtable->close(sirc->adapters[i]);
            }
            sirc->adapters[i]->active = false;
            idx = i;
            break;
        }
    }

    /* Crear nuevo adaptador */
    tuxwarp_transport_adapter_t* adapter = calloc(1, sizeof(tuxwarp_transport_adapter_t));
    if (!adapter) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_NOMEM;
    }

    adapter->vtable = vtable;
    adapter->config = *cfg;
    adapter->active = false;
    adapter->health.last_success_ns = 0;
    adapter->health.last_failure_ns = 0;
    adapter->health.consecutive_failures = 0;
    adapter->health.consecutive_successes = 0;
    adapter->health.error_rate = 0.0;
    adapter->health.avg_latency_ns = 0.0;
    adapter->health.cb_state = TUXWARP_CB_CLOSED;
    adapter->health.packet_sent = 0;
    adapter->health.packet_received = 0;
    adapter->health.packet_dropped = 0;
    pthread_mutex_init(&adapter->mutex, NULL);

    sirc->adapters[idx] = adapter;
    sirc->adapter_count++;
    sirc->active_adapter_count = (uint32_t)sirc->adapter_count;

    pthread_mutex_unlock(&sirc->mutex);
    return TUXWARP_OK;
}

tuxwarp_err_t tuxwarp_sirc_set_active_transport(tuxwarp_sirc_t* sirc, tuxwarp_transport_type_t type) {
    if (!sirc) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    tuxwarp_transport_adapter_t* current = NULL;

    /* Buscar adaptador del tipo solicitado */
    for (size_t i = 0; i < sirc->adapter_count; i++) {
        if (sirc->adapters[i] && sirc->adapters[i]->config.type == type) {
            /* Priorizar adaptadores activos y con menor error */
            if (!current ||
                sirc->adapters[i]->health.error_rate < current->health.error_rate) {
                current = sirc->adapters[i];
            }
        }
    }

    if (!current) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_NOENT;
    }

    /* Desactivar adaptador activo actual */
    for (size_t i = 0; i < sirc->adapter_count; i++) {
        if (sirc->adapters[i] && sirc->adapters[i]->active && sirc->adapters[i] != current) {
            if (sirc->adapters[i]->vtable && sirc->adapters[i]->vtable->close) {
                sirc->adapters[i]->vtable->close(sirc->adapters[i]);
            }
            sirc->adapters[i]->active = false;
        }
    }

    /* Activar nuevo adaptador */
    if (current->vtable && current->vtable->open) {
        tuxwarp_err_t err = current->vtable->open(current);
        if (err != TUXWARP_OK) {
            pthread_mutex_unlock(&sirc->mutex);
            return err;
        }
    }

    current->active = true;
    sirc->next_adapter_idx = (uint32_t)(current - sirc->adapters[0]) % sirc->adapter_count;

    pthread_mutex_unlock(&sirc->mutex);
    return TUXWARP_OK;
}

tuxwarp_err_t tuxwarp_sirc_trigger_failover(tuxwarp_sirc_t* sirc, tuxwarp_transport_type_t target) {
    if (!sirc || !sirc->config.enable_failover) {
        return TUXWARP_ERR_NOENT;
    }
    return tuxwarp_sirc_set_active_transport(sirc, target);
}

/* ============================================================================
 * Convenience wrappers
 * ============================================================================ */

tuxwarp_err_t tuxwarp_sirc_register_ethertux(tuxwarp_sirc_t* sirc,
                                        const tuxwarp_transport_adapter_config_t* cfg) {
    if (!sirc || !cfg) return TUXWARP_ERR_INVAL;
    return tuxwarp_sirc_register_transport(sirc, cfg, &tuxwarp_transport_ethertux_vtable);
}

tuxwarp_err_t tuxwarp_sirc_register_ethercat(tuxwarp_sirc_t* sirc,
                                          const tuxwarp_transport_adapter_config_t* cfg) {
    if (!sirc || !cfg) return TUXWARP_ERR_INVAL;
    return tuxwarp_sirc_register_transport(sirc, cfg, &tuxwarp_transport_ethercat_vtable);
}

/* ============================================================================
 * NUEVAS IMPLEMENTACIONES: Multi-NIC y Balanceo Automático
 * ============================================================================ */

tuxwarp_err_t tuxwarp_sirc_create_multi(const tuxwarp_sirc_multi_nic_config_t* cfg,
                                     size_t max_adapters,
                                     tuxwarp_sirc_t** out_sirc) {
    if (!cfg || !out_sirc || max_adapters == 0 || max_adapters > CONFIG_MAX_ADAPTERS) {
        return TUXWARP_ERR_INVAL;
    }

    tuxwarp_sirc_t* sirc = calloc(1, sizeof(tuxwarp_sirc_t));
    if (!sirc) return TUXWARP_ERR_NOMEM;

    sirc->config = *cfg;
    if (sirc->config.max_adapters == 0) {
        sirc->config.max_adapters = (uint32_t)max_adapters;
        if (sirc->config.max_adapters > CONFIG_MAX_ADAPTERS) {
            sirc->config.max_adapters = CONFIG_MAX_ADAPTERS;
        }
    }

    pthread_mutex_init(&sirc->mutex, NULL);
    sirc->initialized = true;

    *out_sirc = sirc;
    return TUXWARP_OK;
}

tuxwarp_err_t tuxwarp_sirc_get_adapter(tuxwarp_sirc_t* sirc, size_t index,
                                   tuxwarp_transport_adapter_t** out_adapter) {
    if (!sirc || !out_adapter) return TUXWARP_ERR_INVAL;
    if (index >= sirc->adapter_count) return TUXWARP_ERR_NOENT;

    *out_adapter = sirc->adapters[index];
    return TUXWARP_OK;
}

/* Seleccionar adaptador óptimo usando priority_map para O(1) selección */
static tuxwarp_transport_adapter_t* select_optimal_adapter(tuxwarp_sirc_t* sirc,
                                                          tuxwarp_timestamp_ns_t deadline) {
    if (!sirc->config.enable_load_balancing || sirc->adapter_count == 0) {
        return NULL;
    }

    /* First, try O(1) lookup via priority_map */
    /* priority_map[priority][adapter_index] gives the adapter index for each priority level */
    int best_priority = -1;
    size_t best_idx = (size_t)-1;

    /* Iterar por los 6 niveles de prioridad (0=alta, 5=baja) */
    for (int pri = 0; pri < 6; pri++) {
        /* Para cada adapter_index en la mapa de prioridad */
        for (size_t mi = 0; mi < (size_t)sirc->adapter_count; mi++) {
            uint8_t pidx = sirc->sirc_fast.priority_map[pri][mi];
            /* pidx == 0xFF significa "ningún adaptador" */
            if (pidx == 0xFF) continue;

            tuxwarp_transport_adapter_t* adapter = sirc->adapters[pidx];
            if (!adapter || !adapter->active ||
                adapter->health.cb_state != TUXWARP_CB_CLOSED) continue;

            /* Verificar si este es el mejor para este nivel de prioridad */
            if (best_priority == -1 || pri < best_priority) {
                best_priority = pri;
                best_idx = pidx;
                break; /* Found first valid at this priority level */
            }
        }
        if (best_idx != (size_t)-1) break;
    }

    /* Si encontramos por priority_map, usarlo directamente (O(1)) */
    if (best_idx != (size_t)-1) {
        tuxwarp_transport_adapter_t* best = sirc->adapters[best_idx];
        return best;
    }

    /* Fallback: scoring Q16 tradicional si no hay priority_map configurado */
    tuxwarp_transport_adapter_t* best = NULL;
    uint32_t best_score = 0xFFFFFFFF; /* Q16 score: menor es mejor */

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter || !adapter->active ||
            adapter->health.cb_state != TUXWARP_CB_CLOSED) continue;

        /* Q16 fixed-point score:
         * score = (error_rate * 7 + latency_weighted * 3) >> 4
        * donde latency_weighted = avg_latency_ns >> 20 (escala ~1ms a ~1 en Q16)
        * error_rate está normalizado 0-1, en Q16 usamos 255 como 1.0 */
        uint32_t error_q16 = (uint32_t)(adapter->health.error_rate * 255.0);
        uint32_t latency_q16 = (uint32_t)((uint64_t)(adapter->health.avg_latency_ns) >> 20);
        uint32_t score = ((error_q16 * 7) + (latency_q16 * 3)) >> 4;

        if (score < best_score) {
            best_score = score;
            best = adapter;
        }
    }

    return best;
}

tuxwarp_err_t tuxwarp_sirc_send_multi(tuxwarp_sirc_t* sirc,
                                  const uint8_t* data, size_t len,
                                  tuxwarp_timestamp_ns_t deadline,
                                  size_t* out_used_index) {
    if (!sirc || !data || len == 0) return TUXWARP_ERR_INVAL;

    /* Intentar con adaptador activo principal primero */
    pthread_mutex_lock(&sirc->mutex);

    tuxwarp_transport_adapter_t* primary = NULL;
    for (size_t i = 0; i < sirc->adapter_count; i++) {
        if (sirc->adapters[i] && sirc->adapters[i]->active) {
            primary = sirc->adapters[i];
            break;
        }
    }

    pthread_mutex_unlock(&sirc->mutex);

    if (primary) {
        tuxwarp_err_t err = primary->vtable->send(primary, data, len, deadline);

        /* Actualizar estadísticas de throughput */
        pthread_mutex_lock(&primary->mutex);
        primary->health.packet_sent++;
        if (primary->health.last_success_ns > 0) {
            primary->health.throughput_mbps = (double)len * 8.0 /
                                             (now_ns() - primary->health.last_success_ns) * 1000.0;
        }
        pthread_mutex_unlock(&primary->mutex);

        if (err == TUXWARP_OK && out_used_index) {
            *out_used_index = primary - sirc->adapters[0];
        }
        return err;
    }

    /* No hay adaptador activo, intentar con balanceo automático */
    if (sirc->config.enable_load_balancing) {
        tuxwarp_transport_adapter_t* adapter = select_optimal_adapter(sirc, deadline);
        if (adapter) {
            tuxwarp_err_t err = adapter->vtable->send(adapter, data, len, deadline);

            pthread_mutex_lock(&adapter->mutex);
            adapter->health.packet_sent++;
            pthread_mutex_unlock(&adapter->mutex);

            if (out_used_index) {
                *out_used_index = adapter - sirc->adapters[0];
            }
            return err;
        }
    }

    return TUXWARP_ERR_NOT_INITIALIZED;
}

tuxwarp_err_t tuxwarp_sirc_recv_multi(tuxwarp_sirc_t* sirc,
                                  uint8_t* buf, size_t* len,
                                  tuxwarp_timestamp_ns_t deadline) {
    if (!sirc || !buf || !len || *len == 0) return TUXWARP_ERR_INVAL;

    /* Buscar adaptador con datos disponibles (polling activo) */
    pthread_mutex_lock(&sirc->mutex);

    /* Priorizar adaptadores con menor latency */
    tuxwarp_transport_adapter_t* best = NULL;
    double best_latency = (double)UINT64_MAX;

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter || !adapter->active ||
            adapter->health.cb_state != TUXWARP_CB_CLOSED) continue;

        if (adapter->health.avg_latency_ns < best_latency) {
            best_latency = adapter->health.avg_latency_ns;
            best = adapter;
        }
    }

    pthread_mutex_unlock(&sirc->mutex);

    if (best) {
        tuxwarp_err_t err = best->vtable->recv(best, buf, len, deadline);

        if (err == TUXWARP_OK) {
            pthread_mutex_lock(&best->mutex);
            best->health.packet_received++;
            pthread_mutex_unlock(&best->mutex);
        }
        return err;
    }

    return TUXWARP_ERR_NOT_INITIALIZED;
}

void tuxwarp_sirc_update_multi_health(tuxwarp_sirc_t* sirc) {
    if (!sirc) return;

    pthread_mutex_lock(&sirc->mutex);

    /* Actualizar salud histórica */
    tuxwarp_timestamp_ns_t now = now_ns();

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter) continue;

        /* Actualizar promedio de latencia en array circular */
        if (adapter->health.last_success_ns > 0) {
            double latency = (double)(now - adapter->health.last_success_ns);
            sirc->latency_history[sirc->latency_history_idx] = latency;
            sirc->latency_history_idx = (sirc->latency_history_idx + 1) % TUXWARP_HEALTH_HISTORY_SIZE;
        }

        /* Verificar circuit breaker y reset si es necesario */
        if (adapter->health.cb_state == TUXWARP_CB_OPEN) {
            if (now_ns() - adapter->health.last_state_change_ns >
                (uint64_t)sirc->config.recovery_timeout_ms * 1000000) {
                adapter->health.cb_state = TUXWARP_CB_HALF_OPEN;
            }
        }
    }

    pthread_mutex_unlock(&sirc->mutex);
}

tuxwarp_err_t tuxwarp_sirc_activate_adapter(tuxwarp_sirc_t* sirc, size_t index) {
    if (!sirc || index >= sirc->adapter_count) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    tuxwarp_transport_adapter_t* adapter = sirc->adapters[index];
    if (!adapter || !adapter->vtable->open) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_INVAL;
    }

    tuxwarp_err_t err = adapter->vtable->open(adapter);
    if (err == TUXWARP_OK) {
        adapter->active = true;
    }

    pthread_mutex_unlock(&sirc->mutex);
    return err;
}

tuxwarp_err_t tuxwarp_sirc_deactivate_adapter(tuxwarp_sirc_t* sirc, size_t index) {
    if (!sirc || index >= sirc->adapter_count) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    tuxwarp_transport_adapter_t* adapter = sirc->adapters[index];
    if (!adapter) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_NOENT;
    }

    if (adapter->vtable->close) {
        adapter->vtable->close(adapter);
    }
    adapter->active = false;

    pthread_mutex_unlock(&sirc->mutex);
    return TUXWARP_OK;
}

tuxwarp_err_t tuxwarp_sirc_get_multi_stats(tuxwarp_sirc_t* sirc,
                                       tuxwarp_health_stats_t* out_stats,
                                       size_t max_count, size_t* out_count) {
    if (!sirc || !out_stats || max_count == 0) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    size_t count = 0;
    for (size_t i = 0; i < sirc->adapter_count && count < max_count; i++) {
        if (sirc->adapters[i]) {
            out_stats[count] = sirc->adapters[i]->health;
            count++;
        }
    }

    pthread_mutex_unlock(&sirc->mutex);

    if (out_count) *out_count = count;
    return TUXWARP_OK;
}

void tuxwarp_sirc_destroy_multi(tuxwarp_sirc_t* sirc) {
    if (!sirc) return;

    pthread_mutex_lock(&sirc->mutex);

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        if (sirc->adapters[i]) {
            if (sirc->adapters[i]->vtable && sirc->adapters[i]->vtable->close) {
                sirc->adapters[i]->vtable->close(sirc->adapters[i]);
            }
            pthread_mutex_destroy(&sirc->adapters[i]->mutex);
            free(sirc->adapters[i]);
        }
    }

    pthread_mutex_unlock(&sirc->mutex);
    pthread_mutex_destroy(&sirc->mutex);
    free(sirc);
}

/* ============================================================================
 * Implementaciones de APIs faltantes
 * ============================================================================ */

API tuxwarp_err_t tuxwarp_sirc_send_multi_priority(tuxwarp_sirc_t* sirc,
                                                          const uint8_t* data, size_t len,
                                                          tuxwarp_nic_priority_t priority,
                                                          tuxwarp_timestamp_ns_t deadline,
                                                          size_t* out_used_index) {
    if (!sirc || !data || len == 0) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    /* Buscar adaptador con prioridad adecuada */
    tuxwarp_transport_adapter_t* selected = NULL;
    int8_t selected_priority = 5; /* Lowest */

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter || !adapter->active ||
            adapter->health.cb_state != TUXWARP_CB_CLOSED) continue;

        /* Verificar prioridad del adaptador */
        int8_t adapter_priority = adapter->priority;
        if (adapter_priority < 0) adapter_priority = TUXWARP_NIC_PRIORITY_NORMAL;

        /* Adaptador con prioridad requerida o superior */
        if ((int)adapter_priority <= (int)priority && adapter_priority < selected_priority) {
            selected = adapter;
            selected_priority = adapter_priority;
        }
    }

    /* Fallback: usar balanceo automático si no hay coincidencia de prioridad */
    if (!selected && sirc->config.enable_load_balancing) {
        selected = select_optimal_adapter(sirc, deadline);
    }

    pthread_mutex_unlock(&sirc->mutex);

    if (!selected) {
        return TUXWARP_ERR_NOT_INITIALIZED;
    }

    /* Enviar a través del adaptador seleccionado */
    tuxwarp_err_t err = selected->vtable->send(selected, data, len, deadline);

    pthread_mutex_lock(&selected->mutex);
    selected->health.packet_sent++;
    if (selected->health.last_success_ns > 0) {
        selected->health.throughput_mbps = (double)len * 8.0 /
                                         (now_ns() - selected->health.last_success_ns) * 1000.0;
    }
    pthread_mutex_unlock(&selected->mutex);

    if (err == TUXWARP_OK && out_used_index) {
        *out_used_index = selected - sirc->adapters[0];
    }

    return err;
}

API tuxwarp_err_t tuxwarp_sirc_get_aggregate_stats(tuxwarp_sirc_t* sirc,
                                                         tuxwarp_multi_nic_aggregate_stats_t* out_stats) {
    if (!sirc || !out_stats) return TUXWARP_ERR_INVAL;

    memset(out_stats, 0, sizeof(*out_stats));

    pthread_mutex_lock(&sirc->mutex);

    double total_throughput = 0;
    double total_latency = 0;
    double total_error = 0;
    uint64_t total_packets = 0;
    uint64_t total_dropped = 0;
    bool any_circuit_open = false;
    int8_t min_priority = 5;

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter) continue;

        total_latency += adapter->health.avg_latency_ns;
        total_error += adapter->health.error_rate;
        total_throughput += adapter->health.throughput_mbps;
        total_packets += adapter->health.packet_sent + adapter->health.packet_received;
        total_dropped += adapter->health.packet_dropped;

        if (adapter->health.cb_state == TUXWARP_CB_OPEN) {
            any_circuit_open = true;
        }

        int8_t p = adapter->priority;
        if (p < 0) p = TUXWARP_NIC_PRIORITY_NORMAL;
        if (p < min_priority) min_priority = p;
    }

    size_t count = sirc->adapter_count > 0 ? sirc->adapter_count : 1;

    out_stats->avg_latency_ns = total_latency / count;
    out_stats->error_rate = total_error / count;
    out_stats->throughput_mbps = total_throughput / count;
    out_stats->packet_loss_estimate = total_dropped * 100 / (total_packets > 0 ? total_packets : 1);
    out_stats->circuit_breaker_tripped = any_circuit_open;
    out_stats->degraded = any_circuit_open;
    out_stats->effective_priority = min_priority;
    out_stats->last_adaptation_ns = atomic_load(&sirc->adaptation_timestamp);

    /* Calcular estadísticas adicionales */
    double min_latency = (double)UINT64_MAX;
    double max_latency = 0;

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter) continue;

        if (adapter->health.avg_latency_ns > 0) {
            if (adapter->health.avg_latency_ns < min_latency) min_latency = adapter->health.avg_latency_ns;
            if (adapter->health.avg_latency_ns > max_latency) max_latency = adapter->health.avg_latency_ns;
        }
    }

    /* Percentil 99 estimado */
    if (max_latency > min_latency) {
        out_stats->latency_percentile_99 = (uint32_t)(min_latency + (max_latency - min_latency) * 0.99);
    } else {
        out_stats->latency_percentile_99 = (uint32_t)max_latency;
    }

    pthread_mutex_unlock(&sirc->mutex);
    return TUXWARP_OK;
}

API tuxwarp_err_t tuxwarp_sirc_set_load_balance_algo(tuxwarp_sirc_t* sirc,
                                                           tuxwarp_load_balance_algo_t algo) {
    if (!sirc) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);
    sirc->config.load_balance_algo = algo;
    pthread_mutex_unlock(&sirc->mutex);

    return TUXWARP_OK;
}

API tuxwarp_err_t tuxwarp_sirc_failover_to_interface(tuxwarp_sirc_t* sirc,
                                                            const char* ifname) {
    if (!sirc || !ifname) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    /* Buscar adaptador por nombre de interfaz */
    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter || !adapter->config.device_path) continue;

        if (strstr(adapter->config.device_path, ifname) != NULL) {
            /* Desactivar todos los demás adaptadores */
            for (size_t j = 0; j < sirc->adapter_count; j++) {
                tuxwarp_transport_adapter_t* other = sirc->adapters[j];
                if (!other) continue;

                if (i != j) {
                    if (other->vtable && other->vtable->close) {
                        other->vtable->close(other);
                    }
                    other->active = false;
                }

                /* Activar el adaptador objetivo */
                if (i == j) {
                    if (adapter->vtable && adapter->vtable->open) {
                        tuxwarp_err_t err = adapter->vtable->open(adapter);
                        if (err == TUXWARP_OK) {
                            adapter->active = true;
                        }
                        pthread_mutex_unlock(&sirc->mutex);
                        return err;
                    }
                }
            }

            pthread_mutex_unlock(&sirc->mutex);
            return TUXWARP_OK;
        }
    }

    pthread_mutex_unlock(&sirc->mutex);
    return TUXWARP_ERR_NOENT;
}

API tuxwarp_err_t tuxwarp_sirc_enumerate_interfaces(tuxwarp_sirc_t* sirc,
                                                          const char** out_ifaces,
                                                          size_t max_count, size_t* out_count) {
    if (!sirc || !out_ifaces || max_count == 0) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    size_t count = 0;
    for (size_t i = 0; i < sirc->adapter_count && count < max_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (adapter && adapter->config.device_path) {
            out_ifaces[count] = adapter->config.device_path;
            count++;
        }
    }

    pthread_mutex_unlock(&sirc->mutex);

    if (out_count) *out_count = count;
    return TUXWARP_OK;
}

API void tuxwarp_sirc_reset_multi_health(tuxwarp_sirc_t* sirc) {
    if (!sirc) return;

    pthread_mutex_lock(&sirc->mutex);

    for (size_t i = 0; i < sirc->adapter_count; i++) {
        tuxwarp_transport_adapter_t* adapter = sirc->adapters[i];
        if (!adapter) continue;

        adapter->health.last_success_ns = 0;
        adapter->health.last_failure_ns = 0;
        adapter->health.last_state_change_ns = 0;
        adapter->health.consecutive_failures = 0;
        adapter->health.consecutive_successes = 0;
        adapter->health.error_rate = 0.0;
        adapter->health.avg_latency_ns = 0.0;
        adapter->health.cb_state = TUXWARP_CB_CLOSED;
        adapter->health.packet_sent = 0;
        adapter->health.packet_received = 0;
        adapter->health.packet_dropped = 0;
    }

    sirc->latency_history_idx = 0;
    memset(sirc->latency_history, 0, sizeof(sirc->latency_history));

    pthread_mutex_unlock(&sirc->mutex);
}

/* ============================================================================
 * Fast Channel Switching Implementation
 * ============================================================================ */

API tuxwarp_err_t tuxwarp_sirc_prepare_failover(tuxwarp_sirc_t* sirc, size_t index) {
    if (!sirc || index >= sirc->adapter_count) return TUXWARP_ERR_INVAL;

    pthread_mutex_lock(&sirc->mutex);

    tuxwarp_transport_adapter_t* adapter = sirc->adapters[index];
    if (!adapter) {
        pthread_mutex_unlock(&sirc->mutex);
        return TUXWARP_ERR_NOENT;
    }

    /* Check if adapter has activate function (multi-NIC support) */
    if (adapter->vtable && adapter->vtable->activate) {
        tuxwarp_err_t err = adapter->vtable->activate(adapter);
        if (err == TUXWARP_OK || err == TUXWARP_ERR_BUSY) {
            sirc->failover_prepared[index] = true;
            pthread_mutex_unlock(&sirc->mutex);
            return TUXWARP_OK;
        }
        pthread_mutex_unlock(&sirc->mutex);
        return err;
    }

    /* Fallback: just mark as prepared */
    sirc->failover_prepared[index] = true;
    pthread_mutex_unlock(&sirc->mutex);

    return TUXWARP_OK;
}

API bool tuxwarp_sirc_is_failover_ready(tuxwarp_sirc_t* sirc, size_t index) {
    if (!sirc || index >= sirc->adapter_count) return false;

    /* Use atomic read for lock-free hot path */
    return sirc->failover_prepared[index];
}

/* ============================================================================
 * Fábrica de adaptadores de bus (EtherCAT / EtherTux)
 *
 * La capa de transporte de libtuxwarp sólo aporta los buses Ethernet
 * deterministas; USB/UART/CAN/SPI/I2C pertenecen a libtuxrt_core. La fábrica
 * resuelve la vtable por tipo (despacho O(1)) y publica wrappers uniformes
 * `open/close/send/recv/flush` para consumidores FFI (Mojo) y plugins.
 *
 * Memoria: `calloc` sólo en `create` (fase de inicialización).
 * WCET: cada wrapper añade comprobación de puntero + una llamada indirecta.
 * Concurrencia: el adaptador mantiene su mutex de salud; la ruta de datos no lo
 * toma (el driver del protocolo serializa el descriptor inmutable tras open).
 * ============================================================================ */

API const tuxwarp_transport_vtable_t* tuxwarp_transport_vtable(
    tuxwarp_transport_type_t type) {
    switch (type) {
        case TUXWARP_TRANSPORT_ETHERCAT:
            return &tuxwarp_transport_ethercat_vtable;
        case TUXWARP_TRANSPORT_ETHERTUX:
            return &tuxwarp_transport_ethertux_vtable;
        default:
            /* USB/UART/CAN/SPI/I2C: backend en libtuxrt_core. */
            return NULL;
    }
}

API tuxwarp_err_t tuxwarp_transport_adapter_create(
    const tuxwarp_transport_adapter_config_t* cfg,
    tuxwarp_transport_adapter_t** out_adapter) {
    if (!cfg || !out_adapter) return TUXWARP_ERR_INVAL;
    *out_adapter = NULL;

    const tuxwarp_transport_vtable_t* vtable = tuxwarp_transport_vtable(
        cfg->type);
    if (!vtable) return TUXWARP_ERR_NOSYS;

    /* Fase de inicialización: única asignación dinámica permitida. */
    tuxwarp_transport_adapter_t* adapter =
        calloc(1, sizeof(tuxwarp_transport_adapter_t));
    if (!adapter) return TUXWARP_ERR_NOMEM;

    adapter->vtable = vtable;
    adapter->config = *cfg;
    adapter->impl = NULL;
    adapter->active = false;
    adapter->sequence = 0;
    adapter->priority = (int8_t)cfg->priority;
    adapter->health.cb_state = TUXWARP_CB_CLOSED;
    pthread_mutex_init(&adapter->mutex, NULL);

    *out_adapter = adapter;
    return TUXWARP_OK;
}

API tuxwarp_err_t tuxwarp_transport_adapter_open(
    tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->vtable || !adapter->vtable->open) {
        return TUXWARP_ERR_INVAL;
    }
    if (adapter->active) return TUXWARP_OK;
    tuxwarp_err_t err = adapter->vtable->open(adapter);
    adapter->active = (err == TUXWARP_OK);
    return err;
}

API tuxwarp_err_t tuxwarp_transport_adapter_close(
    tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->vtable || !adapter->vtable->close) {
        return TUXWARP_ERR_INVAL;
    }
    if (!adapter->active) return TUXWARP_OK;
    adapter->active = false;
    return adapter->vtable->close(adapter);
}

API tuxwarp_err_t tuxwarp_transport_adapter_send(
    tuxwarp_transport_adapter_t* adapter, const uint8_t* data, size_t len,
    tuxwarp_timestamp_ns_t deadline) {
    if (!adapter || !adapter->vtable || !adapter->vtable->send || !data) {
        return TUXWARP_ERR_INVAL;
    }
    return adapter->vtable->send(adapter, data, len, deadline);
}

API tuxwarp_err_t tuxwarp_transport_adapter_recv(
    tuxwarp_transport_adapter_t* adapter, uint8_t* buf, size_t* len,
    tuxwarp_timestamp_ns_t deadline) {
    if (!adapter || !adapter->vtable || !adapter->vtable->recv || !buf ||
        !len) {
        return TUXWARP_ERR_INVAL;
    }
    return adapter->vtable->recv(adapter, buf, len, deadline);
}

API tuxwarp_err_t tuxwarp_transport_adapter_flush(
    tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->vtable || !adapter->vtable->flush) {
        return TUXWARP_ERR_INVAL;
    }
    return adapter->vtable->flush(adapter);
}

API void tuxwarp_transport_adapter_destroy(
    tuxwarp_transport_adapter_t* adapter) {
    if (!adapter) return;
    if (adapter->vtable && adapter->vtable->destroy) {
        adapter->vtable->destroy(adapter);
    }
    pthread_mutex_destroy(&adapter->mutex);
    free(adapter);
}