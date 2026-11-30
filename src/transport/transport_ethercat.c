/**
 * transport_ethercat.c — EtherCAT Transport Adapter
 *
 * Implements tuxwarp_transport_vtable_t for deterministic real-time
 * communication via EtherCAT (EtherType 0x88A4) using the libtuxwarp
 * EtherCAT master backend.
 *
 * This transport provides ultra-low latency, deterministic operation with:
 * - Pre-allocated buffers (no malloc in hot path)
 * - Cycle time synchronization
 * - PDO mapping for process data
 */

/* No comment - General transport */

#include "transport.h"
#include "ethercat.h"
#include "simd.h"   /* simd_memcpy: copia de la imagen de proceso (PDO) */

#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>

/* Transport implementation state */
typedef struct {
    ec_master_t* master;
    char ifname[32];
    pthread_mutex_t mutex;
    bool configured;
    uint32_t cycle_time_us;
} ethercat_transport_impl_t;

/* Cota del bring-up del bus (escaneo + configuración + OP). Es fase de
 * inicialización, fuera del camino caliente: el WCET de `open()` queda acotado
 * por este valor, no por esperas indefinidas. */
#define ETHERCAT_OPEN_TIMEOUT_US 200000u

/* Libera un contexto parcialmente abierto y devuelve ERROR_IO. */
static tuxwarp_err_t ethercat_abort(ethercat_transport_impl_t* impl) {
    if (impl->master) {
        ec_master_close(impl->master);
        ec_master_destroy(impl->master);
    }
    pthread_mutex_destroy(&impl->mutex);
    free(impl);
    return TUXWARP_ERR_IO;
}

static tuxwarp_err_t ethercat_open(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = calloc(1, sizeof(ethercat_transport_impl_t));
    if (!impl) {
        return TUXWARP_ERR_NOMEM;
    }

    pthread_mutex_init(&impl->mutex, NULL);

    /* Get interface name from config */
    if (adapter->config.device_path) {
        strncpy(impl->ifname, adapter->config.device_path, sizeof(impl->ifname) - 1);
    } else {
        strncpy(impl->ifname, "eth0", sizeof(impl->ifname) - 1);
    }

    /* Create EtherCAT master */
    impl->master = ec_master_create();
    if (!impl->master) {
        pthread_mutex_destroy(&impl->mutex);
        free(impl);
        return TUXWARP_ERR_NOMEM;
    }

    /* Open interface */
    status_t st = ec_master_open(impl->master, impl->ifname);
    if (st != SUCCESS) {
        return ethercat_abort(impl);
    }

    /* Bring-up completo del bus: escaneo → configuración de esclavas → mapa de
     * proceso → OP. Sin este paso el IOMap queda vacío y el ciclo PDO no
     * transporta datos; el adapter sólo estaría "abierto" a medias. */
    if (ec_master_scan(impl->master) < 0) {
        return ethercat_abort(impl);
    }
    if (ec_master_config_init(impl->master) < 0) {
        return ethercat_abort(impl);
    }
    if (ec_master_config_map(impl->master) < 0) {
        return ethercat_abort(impl);
    }
    if (ec_master_request_all_states(impl->master, EC_STATE_OP,
                                     ETHERCAT_OPEN_TIMEOUT_US) < 0) {
        return ethercat_abort(impl);
    }

    /* Configure cycle time from bitrate if available */
    if (adapter->config.bitrate > 0) {
        impl->cycle_time_us = 1000000 / adapter->config.bitrate;
    } else {
        impl->cycle_time_us = 1000;  /* 1ms default cycle time */
    }

    pthread_mutex_lock(&adapter->mutex);
    impl->configured = true;
    adapter->impl = impl;
    pthread_mutex_unlock(&adapter->mutex);

    tuxwarp_sirc_update_health_success(adapter);

    return TUXWARP_OK;
}

static tuxwarp_err_t ethercat_close(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->impl) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;

    pthread_mutex_lock(&impl->mutex);

    if (impl->master) {
        ec_master_close(impl->master);
        ec_master_destroy(impl->master);
    }
    impl->configured = false;

    pthread_mutex_unlock(&impl->mutex);
    pthread_mutex_destroy(&impl->mutex);
    free(impl);
    adapter->impl = NULL;
    adapter->active = false;

    return TUXWARP_OK;
}

static tuxwarp_err_t ethercat_send(tuxwarp_transport_adapter_t* adapter,
                                 const uint8_t* data, size_t len,
                                 tuxwarp_timestamp_ns_t deadline) {
    if (!adapter || !adapter->impl || !data || len == 0) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;
    (void)deadline;

    pthread_mutex_lock(&impl->mutex);

    if (!impl->configured || !impl->master) {
        pthread_mutex_unlock(&impl->mutex);
        return TUXWARP_ERR_NOT_INITIALIZED;
    }

    /* Send process data (PDO) via EtherCAT */
    int ret = ec_master_send_processdata(impl->master);
    if (ret < 0) {
        pthread_mutex_unlock(&impl->mutex);
        tuxwarp_sirc_update_health_failure(adapter);
        return TUXWARP_ERR_IO;
    }

    pthread_mutex_unlock(&impl->mutex);
    tuxwarp_sirc_update_health_success(adapter);

    return TUXWARP_OK;
}

static tuxwarp_err_t ethercat_recv(tuxwarp_transport_adapter_t* adapter,
                                 uint8_t* buf, size_t* len,
                                 tuxwarp_timestamp_ns_t deadline) {
    if (!adapter || !adapter->impl || !buf || !len || *len == 0) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;

    uint32_t timeout_us = 0;
    if (deadline > 0) {
        int64_t now = tuxwarp_now_ns();
        if (deadline > now) {
            int64_t delta_us = (deadline - now) / 1000;
            timeout_us = (delta_us > 0xFFFFFFFF) ? 0xFFFFFFFF : (uint32_t)delta_us;
        }
    } else {
        timeout_us = impl->cycle_time_us;
    }

    pthread_mutex_lock(&impl->mutex);

    if (!impl->configured || !impl->master) {
        pthread_mutex_unlock(&impl->mutex);
        *len = 0;
        return TUXWARP_ERR_NOT_INITIALIZED;
    }

    /* Receive process data */
    int ret = ec_master_receive_processdata(impl->master, timeout_us);
    if (ret < 0) {
        pthread_mutex_unlock(&impl->mutex);
        *len = 0;
        tuxwarp_sirc_update_health_failure(adapter);
        return TUXWARP_ERR_IO;
    }

    /* Get the received data length from the master's IOMap */
    const uint8_t* iomap = ec_master_iomap(impl->master);
    uint32_t iomap_size = ec_master_iomap_size(impl->master);
    if (iomap && iomap_size > 0 && *len >= iomap_size) {
        simd_memcpy(buf, iomap, (size_t)iomap_size);
        *len = (size_t)iomap_size;
    } else {
        *len = 0;
    }

    pthread_mutex_unlock(&impl->mutex);
    tuxwarp_sirc_update_health_success(adapter);

    return TUXWARP_OK;
}

static tuxwarp_err_t ethercat_flush(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->impl) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;

    pthread_mutex_lock(&impl->mutex);

    if (!impl->configured || !impl->master) {
        pthread_mutex_unlock(&impl->mutex);
        return TUXWARP_ERR_NOT_INITIALIZED;
    }

    /* Force process data update */
    (void)ec_master_send_processdata(impl->master);

    pthread_mutex_unlock(&impl->mutex);
    return TUXWARP_OK;
}

static tuxwarp_err_t ethercat_get_stats(tuxwarp_transport_adapter_t* adapter,
                                       void* stats_out) {
    if (!adapter || !stats_out) {
        return TUXWARP_ERR_INVAL;
    }

    pthread_mutex_lock(&adapter->mutex);
    *(tuxwarp_health_stats_t*)stats_out = adapter->health;
    pthread_mutex_unlock(&adapter->mutex);
    return TUXWARP_OK;
}

static void ethercat_destroy(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter) {
        return;
    }
    ethercat_close(adapter);
}

/* Multi-NIC: Activate adapter for multi-NIC operation */
static tuxwarp_err_t ethercat_activate(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->impl) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;

    pthread_mutex_lock(&impl->mutex);

    if (impl->configured && impl->master) {
        pthread_mutex_unlock(&impl->mutex);
        return TUXWARP_ERR_BUSY;  /* Already active */
    }

    /* Re-open if needed */
    if (!impl->master) {
        impl->master = ec_master_create();
        if (!impl->master) {
            pthread_mutex_unlock(&impl->mutex);
            return TUXWARP_ERR_NOMEM;
        }
    }

    status_t st = ec_master_open(impl->master, impl->ifname);
    if (st != SUCCESS) {
        if (impl->master) {
            ec_master_destroy(impl->master);
            impl->master = NULL;
        }
        pthread_mutex_unlock(&impl->mutex);
        return TUXWARP_ERR_IO;
    }

    impl->configured = true;
    adapter->active = true;

    pthread_mutex_unlock(&impl->mutex);
    tuxwarp_sirc_update_health_success(adapter);

    return TUXWARP_OK;
}

/* Multi-NIC: Deactivate adapter */
static tuxwarp_err_t ethercat_deactivate(tuxwarp_transport_adapter_t* adapter) {
    if (!adapter || !adapter->impl) {
        return TUXWARP_ERR_INVAL;
    }

    ethercat_transport_impl_t* impl = (ethercat_transport_impl_t*)adapter->impl;

    pthread_mutex_lock(&impl->mutex);

    adapter->active = false;

    if (impl->master) {
        ec_master_close(impl->master);
        ec_master_destroy(impl->master);
        impl->master = NULL;
    }
    impl->configured = false;

    pthread_mutex_unlock(&impl->mutex);

    return TUXWARP_OK;
}

/* Export the vtable for EtherCAT transport (EtherType 0x88A4) */
API const tuxwarp_transport_vtable_t tuxwarp_transport_ethercat_vtable = {
    .abi_version = 1,
    .open = ethercat_open,
    .close = ethercat_close,
    .send = ethercat_send,
    .recv = ethercat_recv,
    .flush = ethercat_flush,
    .get_stats = ethercat_get_stats,
    .destroy = ethercat_destroy,
    .activate = ethercat_activate,
    .deactivate = ethercat_deactivate
};

/* End of EtherCAT transport implementation */