# libtuxwarp SDK

## Install

```bash
# Linux x86_64
cd sdk
tar -xzf libtuxwarp-sdk-0.1.0-linux-x86_64.tar.gz
export LD_LIBRARY_PATH=sdk/lib/linux-x86_64:$LD_LIBRARY_PATH

# Linux ARM64
cd sdk
tar -xzf libtuxwarp-sdk-0.1.0-linux-arm64.tar.gz
export LD_LIBRARY_PATH=sdk/lib/linux-arm64:$LD_LIBRARY_PATH
```

## Quick Start

```c
#include <libtuxwarp/libtuxwarp.h>
#include <api/rt.h>       /* hist_t, hist_init, hist_record */
#include <api/tuxrt.h>    /* bridge_t, bridge_attach (fuera del paraguas) */

// Bridge setup
bridge_t bridge;
status_t ret = bridge_attach(&bridge, handle, sink, user);

// Histogram
hist_t hist;
hist_init(&hist, 1000);  /* 1 us buckets */
hist_record(&hist, 5000);
```

Compilación del consumidor (la cabecera paraguas resuelve sus `#include` internos
contra la raíz `include/` del SDK):

```bash
cc -I sdk/include mi_app.c -L sdk/lib/linux-x86_64 -ltuxwarp -lpthread -lm -ldl
```

## CMake

```cmake
list(APPEND CMAKE_MODULE_PATH "${SDK_ROOT}/share/cmake")
include(libtuxwarp)
target_link_libraries(mi_app PRIVATE libtuxwarp::libtuxwarp)
```

## API Stability

- **Major version bumps** introduce ABI breaks
- **Minor/patch** add functions at the end without breaking
- **Never remove** existing functions or types
- **New parameters** get default values

## Supported Platforms

- Linux x86_64 (Kernel 5.15+)
- Linux ARM64 (Kernel 5.10+)
- macOS x86_64 (Intel) y arm64 (Apple Silicon) — acceso Ethernet crudo vía BPF (`/dev/bpf*`)
- MAX 26.7+ (Mojo runtime optional)

### Acceso de red (capa unificada)

`libtuxwarp` selecciona automáticamente el mecanismo de acceso al kernel más eficiente
disponible y degrada de forma determinista si no lo está (ver `platform/net_backend.h`):

- **Linux**: DPDK/UIO (opt., vía `dlopen`) → AF_XDP (opt-in) → **AF_PACKET**.
- **macOS**: **BPF** (`/dev/bpf*`).

## License

Apache License 2.0
