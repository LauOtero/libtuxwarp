# Configuración de rendimiento de libtuxwarp

**Tiempo real · aislamiento dinámico de CPU · paquetes por distribución · acceso a Ethernet**

> **Rutas relativas.** Este documento describe el proyecto **libtuxwarp**. Todas
> las rutas relativas que aparecen en él (`./build/…`, `./scripts/…`, `include/…`,
> `docs/…`) se resuelven respecto a **la raíz de `libtuxwarp`**. Al consultarlo
> desde el proyecto hermano `TuxRT_Daemon/`, esa raíz es `../libtuxwarp/`
> (p. ej. `./scripts/build.sh` → `../libtuxwarp/scripts/build.sh`).

Este documento reúne **todo lo necesario para que libtuxwarp funcione al máximo
rendimiento y, si algo falta, degrade de forma ordenada** —**sin editar nunca el
gestor de arranque**: todo el ajuste se aplica **en caliente (*runtime*)**, de
forma **delegada** y, si se quiere, **automática**. Cubre:

- el **aislamiento dinámico de núcleos** (cgroups v2 `cpuset`, `cset`, `taskset`)
  aplicable sin reiniciar y sin tocar `/boot`;
- la **afinidad dinámica de IRQ** (`smp_affinity`, `tuna`, `irqbalance`);
- los **privilegios y capacidades** mínimos y las dos vías limpias para que el
  usuario **no necesite `root`** (servicio `systemd` delegado o `setcap`);
- los **paquetes de Linux** necesarios en las principales distribuciones y en
  **CachyOS**;
- el **ajuste en *runtime*** (governor, C-states, THP, sysctl, límites);
- la **habilitación de DPDK/UIO, AF_XDP y AF_PACKET**, y la **matriz de degradación**;
- la **autoconfiguración** de libtuxwarp: un plano **en *runtime*** dentro de la
  biblioteca y un plano **privilegiado de lanzamiento** que detecta sus propios
  privilegios y aplica lo máximo posible, degradando si no los tiene.

> **Principio rector.** **No hay que modificar el gestor de arranque.** El
> aislamiento y el ajuste se logran con **mecanismos dinámicos del kernel**
> (cgroups v2, afinidad, capacidades) que se aplican en caliente. La biblioteca
> enlaza solo con `libc`, `libm`, `libdl` y `pthreads`: **ningún paquete de este
> documento es obligatorio para compilar o usar** libtuxwarp. El suelo garantizado
> es `AF_PACKET` (Linux) / `BPF` (macOS) y `SCHED_OTHER`; el resto **eleva** el
> rendimiento y, si falta, **degrada automáticamente**.

> **Aislamiento estático (opcional, fuera de alcance).** Los parámetros de línea
> de comandos del kernel (`isolcpus`, `nohz_full`, `rcu_nocbs`, `hugepages`…)
> ofrecen el máximo absoluto (eliminan el *tick*), pero **requieren editar el
> gestor de arranque y reiniciar**; este documento **no los cubre**. La vía
> recomendada —más simple, portable y sin editar `/boot`— es el aislamiento
> **dinámico** descrito en §4.

> **Nombres de paquetes.** Los de **Arch/CachyOS** se han verificado en el host de
> referencia; en otras distribuciones pueden variar según la versión. Si un paquete
> no aparece, use la búsqueda del gestor (`apt search`, `dnf search`, `zypper search`,
> `pacman -Ss`).

---

## Índice

1. [Principios: máximo rendimiento y degradación](#1-principios-máximo-rendimiento-y-degradación)
2. [Diagnóstico del entorno](#2-diagnóstico-del-entorno)
3. [Paquetes por distribución](#3-paquetes-por-distribución)
4. [Aislamiento dinámico de núcleos](#4-aislamiento-dinámico-de-núcleos)
5. [Afinidad dinámica de IRQ](#5-afinidad-dinámica-de-irq)
6. [Permisos, capacidades y delegación (sin `root`)](#6-permisos-capacidades-y-delegación-sin-root)
7. [Ajuste en tiempo de ejecución](#7-ajuste-en-tiempo-de-ejecución)
8. [Red de alto rendimiento](#8-red-de-alto-rendimiento)
9. [macOS: tiempo real Mach y acceso BPF](#9-macos-tiempo-real-mach-y-acceso-bpf)
10. [Autoconfiguración de libtuxwarp](#10-autoconfiguración-de-libtuxwarp)
11. [Verificación](#11-verificación)
12. [Matriz de degradación](#12-matriz-de-degradación)
13. [Perfil recomendado en CachyOS](#13-perfil-recomendado-en-cachyos)
14. [Referencias](#14-referencias)

---

## 1. Principios: máximo rendimiento y degradación

libtuxwarp escala por **tres ejes independientes**, cada uno con su propia
degradación —**todos ajustables en caliente y sin tocar el gestor de arranque**:

| Eje | Máximo rendimiento | Si falta → degrada a |
| --- | --- | --- |
| **Planificación** | `SCHED_DEADLINE` sobre CPUs aisladas **por cgroup v2** | `SCHED_FIFO` → `SCHED_OTHER` (*best-effort*) |
| **Tiempo / reloj** | `timerfd` + TSC/CNTVCT calibrado a `CLOCK_MONOTONIC` | `clock_nanosleep`; reloj vDSO si existe |
| **Red (kernel)** | DPDK/UIO → AF_XDP (*opt-in*) | **AF_PACKET** (suelo) · **BPF** en macOS |

La degradación es **siempre descendente en eficiencia y determinista**: se decide
una sola vez al abrir el puerto y nunca "asciende" por sorpresa.

> **El aislamiento es dinámico.** A diferencia de `isolcpus` (que exige
> reiniciar), el aislamiento por **cgroup v2 `cpuset`** se crea, modifica y
> elimina **en caliente**. Esta es la vía por defecto de libtuxwarp.

---

## 2. Diagnóstico del entorno

Antes de tocar nada, mida:

```bash
# Capacidades del kernel y del aislamiento (la propia librería)
./build/bench/bench --mode frame        # imprime kernel, PREEMPT_RT y aislamiento
./scripts/test_runner.sh --mode quick   # audita cgroup, governor, IRQ y PHC

# Recomendación de aislamiento para la placa detectada
./scripts/build.sh --detect
./scripts/build.sh --sbc <id> --print-config      # imprime el conjunto de CPUs
```

`kernel_probe()` devuelve un **nivel de soporte 0–3** (PREEMPT_RT, aislamiento,
EEVDF, `sched_ext`, `io_uring`, AF_XDP, `SCHED_DEADLINE`, cgroup v2). El objetivo
es `support_level >= 2`.

Otros comandos útiles:

```bash
uname -r                                    # versión y sabor del kernel
grep -c . /sys/devices/system/cpu/online    # núcleos en línea
lscpu | grep -iE 'model|nu|socket|thread'   # topología (SMT, NUMA)
lscpu -e=CPU,CORE,SOCKET,NODE               # mapa CPU↔núcleo

# Estado del aislamiento dinámico y de los privilegios
stat -fc %T /sys/fs/cgroup                  # "cgroup2fs" => cgroup v2 unificado
cat /proc/self/status | grep -E 'Cpus_allowed_list|CapEff'
cat /sys/fs/cgroup/cgroup.controllers       # ¿aparece 'cpuset'?
id -u                                        # 0 = root; ≠0 => ver §6
getcap "$(command -v libtuxwarp-app 2>/dev/null)" 2>/dev/null
```

> Compruebe `CapEff` (máscara efectiva de capacidades) con
> `capsh --decode=$(grep CapEff /proc/self/status | awk '{print $2}')`.

---

## 3. Paquetes por distribución

### 3.1 Herramientas de compilación

Ya cubiertas en el [README § Dependencias de compilación](../README.md#dependencias-de-compilación)
(`build-essential`/`base-devel`, `cmake`, `ninja`, `pkg-config`, *cross* aarch64,
osxcross). Este documento se centra en **runtime** (kernel y red).

### 3.2 Kernel de tiempo real (PREEMPT_RT)

Recomendado para latencias acotadas (`WCET < 10 µs`). **No es obligatorio**: sin él
la librería funciona en modo *best-effort*. Instalar el kernel **no requiere**
editar el gestor de arranque (el gestor añade la entrada al instalar el paquete).

| Distribución | Paquete | Notas |
| --- | --- | --- |
| Debian | `linux-image-rt-amd64` (`linux-image-rt-arm64`) | Repositorio oficial |
| Ubuntu / Mint | `linux-lowlatency` (o `linux-rt` vía Ubuntu Pro) | `lowlatency` reduce jitter sin RT pleno |
| Fedora | `kernel-rt` | Puede requerir habilitar el repo RT de la release |
| RHEL / Rocky / Alma | `kernel-rt` | Requiere suscripción / repositorio RT |
| openSUSE | `kernel-rt` | Paquete `kernel-rt` + `kernel-rt-devel` |
| **Arch / CachyOS** | `linux-cachyos-rt-bore` (+ `-headers`) | CachyOS trae el parche **BORE**; alternativa AUR: `linux-rt` |
| Alpine | — | Sin RT oficial; use `linux-lts` |

```bash
# Debian (el gestor añade la entrada automáticamente)
sudo apt install -y linux-image-rt-amd64
# Fedora / RHEL
sudo dnf install -y kernel-rt
# openSUSE
sudo zypper install -y kernel-rt kernel-rt-devel
# Arch / CachyOS
sudo pacman -S --needed linux-cachyos-rt-bore linux-cachyos-rt-bore-headers
```

### 3.3 Herramientas de tiempo real, aislamiento y capacidades

| Distribución | Instalación |
| --- | --- |
| Debian / Ubuntu / Mint | `sudo apt install -y rt-tests tuna linux-cpupower numactl hwloc util-linux libcap2-bin` |
| Fedora / RHEL / Rocky / Alma | `sudo dnf install -y rt-tests tuna kernel-tools numactl hwloc util-linux libcap` |
| openSUSE | `sudo zypper install -y rt-tests tuna cpupower numactl hwloc util-linux libcap-progs` |
| Arch / CachyOS / Manjaro | `sudo pacman -S --needed rt-tests tuna cpupower numactl hwloc util-linux libcap` |
| Alpine | `sudo apk add rt-tests numactl hwloc util-linux libcap` |

Qué aporta cada una:

- **`rt-tests`** — `cyclictest` (latencia de *wakeup*), `hwlatdetect` (SMI/BIOS),
  `oslat` (*idle* dedicada), `cyclicdeadline`, `pi_stress`.
- **`rtla`** — `timerlat`, `osnoise`, `hwnoise` (trazado de latencia). En
  Debian/Ubuntu es paquete propio (`rtla`); en Arch/CachyOS está en **AUR**
  (`paru -S rtla`).
- **`tuna`** — afinidad de CPU/IRQ interactiva.
- **`cpupower` / `kernel-tools`** — `cpupower frequency-set -g performance`, info de
  `idle` y de `pstate`.
- **`numactl` / `hwloc`** — topología NUMA y afinidad de memoria (`lstopo`).
- **`util-linux`** — `taskset`, `chrt`, `lsirq`, `lscpu`, `setpriv`.
- **`libcap` / `libcap2-bin`** — `setcap`, `getcap`, `capsh` (capacidades POSIX, §6).
- **`msr-tools`** (`rdmsr`/`wrmsr`, en Arch/CachyOS y Debian; en Fedora `msr-tools`)
  — inspección de MSR para diagnóstico avanzado.

### 3.4 Red de alto rendimiento

Solo necesarias para **elevar** el rendimiento (DPDK/UIO y AF_XDP). El suelo
`AF_PACKET` no requiere paquetes.

| Distribución | DPDK / UIO | AF_XDP (programa XDP) |
| --- | --- | --- |
| Debian / Ubuntu / Mint | `libdpdk-dev dpdk pkg-config` | `libbpf-dev xdp-tools clang llvm` |
| Fedora / RHEL / Rocky / Alma | `dpdk dpdk-devel dpdk-tools` ¹ | `libbpf-devel xdp-tools clang llvm` |
| openSUSE | `dpdk dpdk-devel` | `libbpf-devel xdp-tools clang llvm` |
| Arch / CachyOS / Manjaro | `dpdk` | `libbpf xdp-tools clang llvm` |
| Alpine | `dpdk dpdk-dev pkgconf` | `libbpf-dev xdp-tools clang llvm` |

¹ En RHEL/Rocky/Alma habilite **CRB** (CodeReady Builder) y/o **EPEL**.
En Arch/CachyOS, `driverctl` (para ligar la NIC al driver) está en **AUR**.

Herramientas de diagnóstico de NIC (todas las distribuciones, del paquete base):

```bash
sudo apt install -y iproute2 ethtool      # Debian/Ubuntu  (dnf/zypper/pacman equivalentes)
```

---

## 4. Aislamiento dinámico de núcleos

**Objetivo**: dedicar un subconjunto de núcleos al ciclo de control **sin editar
el gestor de arranque y sin reiniciar**. Tres métodos, de más simple a más
estricto; todos son reversibles en caliente.

> **Nota sobre IRQ.** Aislar los núcleos **no** basta: las interrupciones siguen
> pudiendo invadirlos. Combine siempre con §5.

### 4.1 Método 1 — cgroup v2 `cpuset` con partición aislada (equivalente dinámico a `isolcpus`)

Requiere **cgroup v2 unificado** (`stat -fc %T /sys/fs/cgroup` → `cgroup2fs`) y
kernel ≥ 6.5 para `cpuset.cpus.exclusive`. Crea una **partición de CPU exclusiva**:
el planificador y el *load-balance* dejan de usar esos núcleos para el resto del
sistema —exactamente el efecto de `isolcpus=domain`, pero **en caliente**.

```bash
cpus=4-7                      # o el conjunto que recomiende sbc_cmdline
cg=/sys/fs/cgroup/rt

# 1) Habilitar el controlador cpuset en la raíz
echo "+cpuset" | sudo tee /sys/fs/cgroup/cgroup.subtree_control

# 2) Crear la partición y asignarle las CPUs (exclusivas)
sudo mkdir -p "$cg"
echo "$cpus"  | sudo tee "$cg/cpuset.cpus.exclusive"
echo "$cpus"  | sudo tee "$cg/cpuset.cpus"

# 3) Declararla partición "isolated" (sin load-balance; reserva exclusiva)
echo "isolated" | sudo tee "$cg/cpuset.cpus.partition"

# 4) Mover el proceso (y sus hijos) al cgroup aislado
echo $$ | sudo tee "$cg/cgroup.procs"
```

Variante **más simple** con `systemd-run` (crea el cgroup y aplica `AllowedCPUs`):

```bash
sudo systemd-run --property=AllowedCPUs=4-7 --pty ./build/bench/bench --mode latency
```

### 4.2 Método 2 — `cset` (cpuset, interfaz de alto nivel)

Si `libcgroup`/`cset` está instalado y el sistema usa cgroup v1 (o `cset` en modo
compatible), es la vía más directa. Con cgroup v2 unificado use §4.1.

```bash
sudo cset shield --cpu 4-7 --kthread on           # aparta 4-7 y expulsa kernel threads
sudo cset shield --exec -- ./build/bench/bench --mode latency --duration 10
sudo cset shield --reset                           # deshacer
```

### 4.3 Método 3 — `taskset` / afinidad por proceso (sin privilegios)

La **afinidad** no requiere root, pero otros procesos **sí** pueden interrumpir el
núcleo (no lo expulsa del sistema). Útil para pruebas o entornos sin privilegios:

```bash
taskset -c 4-7 ./build/bench/bench --mode latency --duration 10
# Afinidad programática (la biblioteca ya lo hace si detecta CPUs dedicadas):
# sched_setaffinity(0, sizeof(mask{4-7}), &mask)
```

### 4.4 Persistencia sin arranque: unidad `systemd`

Para que el aislamiento sea **permanente sin tocar `/boot`**, delegue el aislamiento
a `systemd` mediante una unidad (ver §6.1). `systemd` crea el cgroup y aplica las
directivas **como root**, y ejecuta el binario **como usuario normal**:

```ini
[Service]
User=usuario_normal
CPUAffinity=4-7
AllowedCPUs=4-7
```

> **Persistencia frente a `isolcpus`.** La unidad `systemd` es persistente entre
> reinicios y **no** exige editar el gestor de arranque: es la forma recomendada de
> "fijar" el aislamiento.

### 4.5 Verificación del aislamiento

```bash
cat /sys/fs/cgroup/rt/cpuset.cpus                      # p. ej. "4-7"
cat /sys/fs/cgroup/rt/cpuset.cpus.partition            # "isolated"
cat /proc/self/status | grep Cpus_allowed_list         # CPUs efectivas del proceso
./scripts/test_runner.sh --mode quick                  # PASS cpu-isolation esperado
```

---

## 5. Afinidad dinámica de IRQ

Las IRQ deben ejecutarse **fuera** de los núcleos dedicados. Todo se aplica en
caliente vía `/proc/irq/*/smp_affinity` o `tuna`.

```bash
# 1) Apague irqbalance (reparte IRQs y añade jitter a las CPUs aisladas)
sudo systemctl disable --now irqbalance

# 2) Identifique la IRQ de la NIC
ls /sys/class/net/enp2s0/device/msi_irqs/    # números de IRQ (MSI/MSI-X)
# o:
grep "$(basename "$(readlink -f /sys/class/net/enp2s0/device)" 2>/dev/null)" /proc/interrupts

# 3) Fije la IRQ a las CPUs del sistema (0-3), NO a las dedicadas.
# Máscara: CPU0=1, CPU1=2, CPU2=4, CPU3=8 → "0-3" = f
echo f | sudo tee /proc/irq/<IRQ>/smp_affinity          # hexadecimal
# Alternativa interactiva:
sudo tuna --irqs=<IRQ> --cpus=0-3 --move
```

**Complemento opcional (sin arranque):** los hilos de trabajo del kernel también
pueden desplazarse a los núcleos del sistema por afinidad de *threads* de kernel
(`echo f > /proc/irq/default_smp_affinity` fija la máscara por defecto de IRQ).

> Recomendación de libtuxwarp: **IRQ fuera de las CPUs dedicadas**.

---

## 6. Permisos, capacidades y delegación (sin `root`)

El aislamiento dinámico, la afinidad de IRQ y el tiempo real tocan **tres puntos
protegidos** del kernel. Ningún proceso sin privilegios puede expulsar tareas del
SO ni repartir IRQ, por seguridad y estabilidad. Esta es la tabla de privilegios
mínimos:

| Acción de aislamiento | Recurso del sistema | Privilegio mínimo |
| --- | --- | --- |
| Crear partición `cpuset` (cgroups v2) | `/sys/fs/cgroup/...` | `root` o **delegación explícita de systemd** al usuario |
| Mover IRQ fuera del núcleo | `/proc/irq/*/smp_affinity` | `root` (`CAP_SYS_ADMIN`) |
| Fijar tiempo real (`SCHED_FIFO`/`SCHED_DEADLINE`) y `mlockall` | `sched_setscheduler`, `mlockall` | `CAP_SYS_NICE` y `CAP_IPC_LOCK` |
| Abrir `AF_PACKET` / `AF_XDP` / promiscuo | socket de red crudo | `CAP_NET_RAW` (+ `CAP_NET_ADMIN`) |
| **Solo** afinidad de proceso (`sched_setaffinity`) | — | **ninguno** (usuario normal) |

> La afinidad simple (`taskset`/`sched_setaffinity`) **no** requiere root, pero no
> expulsa al resto del sistema del núcleo. Para aislamiento real hacen falta las
> capacidades de arriba.

Hay **dos vías limpias** para que el usuario final **no escriba `sudo` ni configure
comandos cada vez**.

### 6.1 Opción A — Servicio `systemd` delegado (recomendada, más segura)

`systemd` (que corre como root) crea el cgroup, aplica afinidad y capacidades, y
lanza el binario **como usuario normal**. Se instala una sola vez:

```ini
# /etc/systemd/system/libtuxwarp-app.service
[Unit]
Description=Aplicación libtuxwarp (EtherCAT/EtherTux) con aislamiento dinámico

[Service]
User=usuario_normal
ExecStart=/usr/local/bin/mi-app
# Aislamiento y afinidad gestionados por systemd (como root):
CPUAffinity=4-7
AllowedCPUs=4-7
CPUSchedulingPolicy=fifo
CPUSchedulingPriority=90
LimitMEMLOCK=infinity
LimitRTPRIO=99
# Capacidades concretas, sin privilegios totales:
CapabilityBoundingSet=CAP_NET_RAW CAP_NET_ADMIN CAP_SYS_NICE CAP_IPC_LOCK CAP_SYS_ADMIN
AmbientCapabilities=CAP_NET_RAW CAP_NET_ADMIN CAP_SYS_NICE CAP_IPC_LOCK CAP_SYS_ADMIN

[Install]
WantedBy=multi-user.target
```

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now libtuxwarp-app
```

Al arrancar, `systemd` crea el cgroup aislado, aplica las capacidades de red y
tiempo real y ejecuta el binario **como usuario normal** —el usuario final no usa
`sudo`.

### 6.2 Opción B — Capacidades POSIX (`setcap`) sobre el binario

Si prefiere que el usuario ejecute `./mi-app` directamente desde su terminal,
asigne las capacidades al ejecutable **una sola vez** tras compilar:

```bash
sudo setcap 'cap_net_raw,cap_net_admin,cap_sys_nice,cap_ipc_lock,cap_sys_admin+ep' ./mi-app
getcap ./mi-app
```

Qué habilita cada capacidad:

- **`cap_net_raw` + `cap_net_admin`** — abrir `AF_PACKET`/`AF_XDP` (`PACKET_MMAP`,
  `PACKET_QDISC_BYPASS`) y modo promiscuo sin ser root.
- **`cap_sys_nice`** — activar tiempo real `SCHED_FIFO`/`SCHED_DEADLINE`.
- **`cap_ipc_lock`** — `mlockall` (fijar RAM, sin *page faults* en el camino crítico).
- **`cap_sys_admin`** — escribir en `/sys/fs/cgroup` y `/proc/irq/*/smp_affinity`
  **desde el propio código** para auto-aislar el núcleo al arrancar.

> **Cuándo usar cada una.** Preferir **A** (delegación por `systemd`) en
> producción: el binario conserva capacidades mínimas por unidad y no hay
> capacidades "pegadas" al ejecutable (que son un riesgo si el binario es
> reemplazado). Usar **B** (`setcap`) para despliegues manuales/sin `systemd`.

### 6.3 Grupos con límites de RT y memoria (complemento)

```bash
# Grupo 'realtime' con rtprio y memlock ilimitados
sudo groupadd -f realtime
sudo usermod -aG realtime "$USER"
sudo tee /etc/security/limits.d/99-realtime.conf >/dev/null <<'EOF'
@realtime  -  rtprio     99
@realtime  -  memlock    unlimited
@realtime  -  nice       -20
EOF
```

(Efectivo tras reiniciar la sesión). Verifique con `ulimit -r` y `ulimit -l`.

### 6.4 Tiempo real del proceso: `SCHED_FIFO` / `SCHED_DEADLINE` y `mlockall`

Con `CAP_SYS_NICE`/`CAP_IPC_LOCK` (o `LimitRTPRIO`/`LimitMEMLOCK`), el proceso
puede elevarse a tiempo real y fijar memoria:

```bash
# Prueba con chrt (equivalente a lo que hace la biblioteca internamente)
sudo chrt -f 90 ./build/bench/bench --mode latency --duration 10
sudo chrt -d --sched-runtime 200000 --sched-deadline 1000000 --sched-period 1000000 \
     ./build/bench/bench --mode latency
```

libtuxwarp aplica esta escalera internamente: `SCHED_DEADLINE` → `SCHED_FIFO` →
`SCHED_OTHER` (§10), y `mlockall` si tiene permiso.

---

## 7. Ajuste en tiempo de ejecución

### 7.1 Governor y C-states

```bash
# Governor fijo en performance (todas las CPUs)
sudo cpupower frequency-set -g performance
# Comprobar
cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_governor

# Bloquear C-states (latencia de wakeup mínima).
# libtuxwarp ya lo hace abriendo /dev/cpu_dma_latency; alternativa manual:
sudo sh -c 'echo 0 > /dev/cpu_dma_latency'

# En RHEL/Fedora/CachyOS, perfil 'realtime' de tuned (si está disponible)
sudo tuned-adm profile realtime
```

### 7.2 sysctl de red y memoria

```bash
sudo tee /etc/sysctl.d/90-libtuxwarp.conf >/dev/null <<'EOF'
# Buffers de socket amplios (ráfagas deterministas en AF_PACKET)
net.core.rmem_max = 16777216
net.core.wmem_max = 16777216
net.core.rmem_default = 1048576
net.core.wmem_default = 1048576
# Busy-poll (usado por SO_BUSY_POLL en AF_PACKET): sondeo acotado en el driver
net.core.busy_poll = 50
net.core.busy_read = 50
# Backlog de la pila de red
net.core.netdev_max_backlog = 10000
# IRQ por defecto fuera de las CPUs dedicadas (0-3)
# (complételo con la máscara de su sistema; ver §5)
# (Opcional, avanzado) desactivar el throttling de RT: úselo con cuidado
# kernel.sched_rt_runtime_us = -1
EOF
sudo sysctl --system
```

### 7.3 Transparent Huge Pages

```bash
# Evitar pausas de compactación (aplicable en caliente)
echo madvise | sudo tee /sys/kernel/mm/transparent_hugepage/enabled
```

---

## 8. Red de alto rendimiento

### 8.1 DPDK / UIO (máximo rendimiento, opcional)

```bash
# 1) Hugepages (2 MiB; use 1 GiB para menor presión de TLB) — en caliente
echo 1024 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
sudo mkdir -p /dev/hugepages && sudo mount -t hugetlbfs nodev /dev/hugepages

# 2) IOMMU para VFIO: requiere intel_iommu=on iommu=pt en el kernel
#    (parámetro de arranque, opcional). Alternativa sin IOMMU (ARM/sin VT-d):
sudo modprobe uio && sudo modprobe uio_pci_generic

# 3) Ligar la NIC al driver de userspace (¡deja de ser visible para el kernel!)
sudo ip link set enp2s0 down
sudo dpdk-devbind.py --status
sudo dpdk-devbind.py --bind=vfio-pci 0000:02:00.0
# Para devolverla al kernel: dpdk-devbind.py --bind=<driver_kernel> 0000:02:00.0
```

Compile libtuxwarp con el datapath de ráfagas habilitado (ver
[README § Métodos de acceso a Ethernet](../README.md#métodos-de-acceso-a-ethernet-y-paquetes)):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_FLAGS="-DTUXWARP_HAVE_DPDK $(pkg-config --cflags libdpdk)"
cmake --build build -j"$(nproc)"
```

> **Sin `-DTUXWARP_HAVE_DPDK`** la detección `dlopen` sigue funcionando, pero el
> datapath de ráfagas devuelve *no soportado* y la capa **degrada a AF_PACKET**.

### 8.2 AF_XDP (*opt-in*, requiere programa XDP)

```bash
# El operador carga un programa XDP de redirección (XSKMAP). libtuxwarp NO lo carga.
sudo xdp-loader load -m xsk enp2s0 ./redirect_xsk.o      # xdp-tools
# Aumente buffers: net.core.rmem_max (ver §7.2)
```

Requisitos: kernel ≥ 4.18, *driver* con XDP nativo (`ethtool -i enp2s0`) y el
programa cargado. Después, la aplicación activa el modo (`et_socket_xdp_enable`).

### 8.3 AF_PACKET (suelo garantizado)

No requiere paquetes: `CAP_NET_RAW` + el nombre real de la interfaz
(`ip -br link`: `enp2s0`, `eno1`, `end0`, `enx<MAC>`…). libtuxwarp ya configura
`PACKET_QDISC_BYPASS`, `SO_PRIORITY`, `PACKET_TIMESTAMP`, `SO_BUSY_POLL` y, si la NIC
lo admite, **`SO_TXTIME`** (pacing). Para el *pacing* por hardware, ETQ/Launch Time:

```bash
# Verifique soporte de PHC / timestamps de hardware
ethtool -T enp2s0 | grep -iE 'hardware|tx|phc'
# Añada la qdisc 'etf' (Earliest TxTime First) para SO_TXTIME — en caliente
sudo modprobe sch_etf
sudo tc qdisc add dev enp2s0 root etf clockid CLOCK_TAI delta 0
```

---

## 9. macOS: tiempo real Mach y acceso BPF

En macOS el kernel XNU **no permite aislar núcleos ni expulsar hilos del sistema**,
ni siquiera como `root`. Lo máximo disponible es solicitar una **política de
tiempo real** al planificador de Apple mediante la API de Mach:

```c
#include <mach/thread_policy.h>
#include <mach/thread_act.h>
#include <pthread.h>

/* THREAD_TIME_CONSTRAINT_POLICY: período, cómputo y latencia del hilo RT.
 * NO aísla un núcleo; informa al planificador de las cotas temporales. */
thread_time_constraint_policy_data_t pol = {
    .period   = 1000000,   /* 1 ms   (en unidades de timebase) */
    .computation = 200000, /* 0,2 ms de cómputo por período */
    .constraint = 500000,  /* 0,5 ms de latencia máxima tolerada */
    .preemptible = 1       /* permitir preempción en las esperas */
};
thread_policy_set(pthread_mach_thread_np(pthread_self()),
                  THREAD_TIME_CONSTRAINT_POLICY,
                  (thread_policy_t)&pol,
                  THREAD_TIME_CONSTRAINT_POLICY_COUNT);
```

Acceso a red cruda mediante **BPF** (`/dev/bpf*`); `xcode-select --install` y
permiso sobre los dispositivos:

```bash
sudo chmod 660 /dev/bpf* && sudo chgrp staff /dev/bpf*
```

Apple Silicon tiene líneas de caché de **128 B** (Intel 64 B); alinee las
estructuras críticas con macros condicionales (`__arm64__`).

> **Degradación en macOS.** La biblioteca pide la política de tiempo real; si el SO
> la concede parcialmente, opera con la cota disponible. Las capacidades POSIX de
> §6 y el aislamiento por cgroup **no existen** en XNU.

---

## 10. Autoconfiguración de libtuxwarp

libtuxwarp se autoconfigura en **dos planos, ambos dinámicos** (sin gestor de
arranque):

| Plano | Alcance | ¿Reinicio? | ¿root/cap? | Ejecuta |
| --- | --- | --- | --- | --- |
| **B — En *runtime* (biblioteca)** | Afinidad, `SCHED_FIFO`/`SCHED_DEADLINE`, `mlockall`, C-states (`/dev/cpu_dma_latency`), P-state, IRQ, THP, red | No | Parcial (degrada sin él) | La propia `libtuxwarp` |
| **A — Privilegiado de lanzamiento** | cgroup `cpuset` aislado, afinidad de IRQ, capacidades RT | No | Sí (delegado) | Unidad `systemd` / `setcap` (§6) |

Regla de oro: **el plano de runtime es la red de seguridad**. Aunque el plano
privilegiado no esté disponible (sin `systemd`, sin capacidades, sin `root`), la
biblioteca **degrada en caliente** y sigue operando de forma determinista-acotada.

Fuente única de verdad compartida: la topología detectada (`nproc`,
`/proc/self/status CapEff`, `/sys/fs/cgroup/cgroup.controllers`) y la recomendación
de CPUs de `sbc_cmdline` (`scripts/lib/sbc.sh`).

### 10.1 Plano B — autoconfiguración en *runtime* (biblioteca)

| Capacidad | Mecanismo | API / referencia | Sin permiso → degrada a |
| --- | --- | --- | --- |
| Sondeo de entorno | `kernel_probe()` → `support_level` 0–3 | `api/kernel_info.h`, `hardware/kernel.h` | `support_level = 0` (*best-effort*) |
| Detección de privilegios | `geteuid()` + `CapEff` | `/proc/self/status` | modo sin privilegios |
| Afinidad de hilo | `sched_setaffinity` a las CPUs dedicadas | `isolated_cpus` de `kernel_info_t` | sin afinidad (planifica el SO) |
| Planificador | `SCHED_DEADLINE` → `SCHED_FIFO` → `SCHED_OTHER` | API de planificación | `SCHED_OTHER` |
| Memoria fijada | `mlockall(MCL_CURRENT\|MCL_FUTURE)` | API de memoria | sin `mlock` (posible *fault*) |
| C-states (latencia) | `write(0)` en `/dev/cpu_dma_latency` | `hardware/power.h` | C-states activos |
| P-state / *governor* | lectura de sysfs; aviso si `≠ performance` | diagnóstico | frecuencia variable |
| Acceso de red | sonda `net_backend`: DPDK → AF_XDP → AF_PACKET (BPF en macOS) | `platform/net_backend.h` | AF_PACKET (Linux) / BPF (macOS) |
| Tiempo real macOS | `THREAD_TIME_CONSTRAINT_POLICY` | Mach (§9) | cota parcial / normal |

### 10.2 Plano A — lanzamiento privilegiado (auto-detección y delegación)

El binario **detecta sus propios privilegios** al arrancar y aplica lo máximo
posible:

```text
¿geteuid() == 0 o CapEff incluye CAP_SYS_ADMIN/CAP_SYS_NICE/CAP_IPC_LOCK?
├─ Sí  → auto-aislar dinámicamente: cgroup cpuset (§4.1), IRQ (§5),
│        SCHED_* + mlockall (§6.4)  → estado OK (o DEGRADED si algo falla)
└─ No  → degradar en silencio a sched_setaffinity() (afinidad sin expulsión)
         y SCHED_OTHER si el RT tampoco está permitido → estado DEGRADED
```

- **Si tiene privilegios** (raíz o capacidades §6): aislamiento **completo** y en
  caliente —idéntico efecto a `isolcpus` + IRQ fijadas + RT—, sin editar `/boot`.
- **Si no los tiene**: sólo afinidad (`sched_setaffinity`) + `SCHED_OTHER`; la
  biblioteca lo **informa** y sigue funcionando.

### 10.3 Modelo de decisión y estados

```text
DISCOVER → PLAN → APPLY → VERIFY → { OK | DEGRADED }
```

- **DISCOVER** — kernel (`kernel_probe`), cgroup v2, capacidades (`CapEff`),
  topología, IRQ, *governor*. Sólo lectura.
- **PLAN** — calcula el *delta* entre lo deseado y lo actual.
- **APPLY** — aplica cgroup/afinidad/RT (plano A) y ajuste de runtime (plano B).
- **VERIFY** — **re-lee** el estado real.
- **Resultado** — `OK` (máximo disponible aplicado) o `DEGRADED` (parcial).

| Estado | Significado | Acción sugerida |
| --- | --- | --- |
| `OK` | Se aplicó todo el máximo disponible | ninguna |
| `DEGRADED` | Faltan capacidades/permisos | revisar §6 y §12 |

---

## 11. Verificación

1. `stat -fc %T /sys/fs/cgroup` → `cgroup2fs` (cgroup v2 unificado).
2. `cat /sys/fs/cgroup/rt/cpuset.cpus.partition` → `isolated` (§4.1).
3. `cat /proc/self/status | grep Cpus_allowed_list` → refleja sus CPUs dedicadas.
4. *Governor* en `performance`; `irqbalance` desactivado; IRQ de la NIC fuera del
   conjunto dedicado (`/proc/irq/<IRQ>/smp_affinity`).
5. `./scripts/test_runner.sh --mode quick` → `PASS cpu-isolation`, `PASS governor`.
6. `./build/bench/bench --mode frame` → `PREEMPT_RT: sí`, CPUs aisladas detectadas.
7. `./build/bench/bench --mode latency --duration 10 --use-isolated-cpus` → latencia
   media, σ, p50/p99/p99.9 y **WCET** dentro de objetivo (picos > 10 µs en ppm).
8. Para red: `./build/bench/bench --mode multi --num-nics 2 --use-isolated-cpus`.
9. Validación de latencia independiente: `cyclictest -m -p80 -a 4-7 -t4 -h400` y
   `rtla timerlat top -c 4-7`.

---

## 12. Matriz de degradación

| Situación detectada | Comportamiento de libtuxwarp |
| --- | --- |
| Sin PREEMPT_RT | Funciona; `SCHED_DEADLINE`/`SCHED_FIFO` si el kernel los expone; si no, `SCHED_OTHER` (*best-effort*) |
| Sin cgroup v2 / `cpuset` | Afinidad por `taskset`/`sched_setaffinity`; mayor jitter (lo detecta `kernel_probe`) |
| Sin `CAP_SYS_NICE` | No eleva a `SCHED_FIFO`/`SCHED_DEADLINE`; usa `SCHED_OTHER` |
| Sin `CAP_IPC_LOCK` | No hace `mlockall`; posible *page fault* en el camino crítico |
| Sin `CAP_SYS_ADMIN` | No auto-aísla por cgroup ni mueve IRQ; sólo afinidad |
| Sin `CAP_NET_RAW` | `et_master_open()`/`ec_master_open()` devuelven error **sin abortar** |
| Sin DPDK/UIO | Degrada a **AF_XDP** (si está activo) o **AF_PACKET** |
| Sin AF_XDP cargado | Degrada a **AF_PACKET** (Linux) |
| Sin PHC / `SO_TXTIME` | `txtime_enabled=false`; el *pacing* pasa a software |
| macOS (sin cgroup/AF_*) | Usa **BPF** (`/dev/bpf*`) y política Mach (§9) |
| Sin `/dev/bpf*` accesible | La apertura devuelve error; conceda permisos (§9) |

> La degradación es **determinista y de un solo sentido**: se decide al abrir el
> puerto y nunca cambia a mitad de operación. **Ninguna carencia detiene la
> biblioteca**: siempre queda un peldaño funcional.

---

## 13. Perfil recomendado en CachyOS

CachyOS (Arch-based) es el entorno de referencia de la campaña de mediciones:

```bash
# 1) Kernel RT-BORE + cabeceras (opcional; el gestor añade la entrada solo)
sudo pacman -S --needed linux-cachyos-rt-bore linux-cachyos-rt-bore-headers

# 2) Herramientas RT, aislamiento, capacidades y red (verificadas en CachyOS)
sudo pacman -S --needed rt-tests tuna cpupower numactl hwloc ethtool iproute2 \
                         util-linux libcap base-devel cmake ninja pkgconf git
# AUR (según necesidad):
#   paru -S rtla            # rtla (timerlat/osnoise)
#   paru -S driverctl      # binding de NIC
#   paru -S dpdk            # si no está en repos (normalmente sí lo está)

# 3) Aislamiento dinámico (sin tocar el gestor de arranque) -> §4
#    Aislamiento persistente vía unidad systemd (delegación) -> §6.1 / §4.4
sudo systemd-run --property=AllowedCPUs=4-7 --pty bash   # prueba en caliente

# 4) Ajuste de runtime -> §7 (governor performance, irqbalance off, THP, límites)
```

*Scheduling* extra (opcional, solo si su kernel lo soporta): CachyOS distribuye
`scx-scheds` (`scx_lavd`, `scx_bpfland`…). Para tiempo real **no** se recomienda
sustituir el planificador de las CPUs dedicadas por un `sched_ext`; use
`SCHED_FIFO`/`SCHED_DEADLINE` y deje el sistema en las CPUs no dedicadas.

---

## 14. Referencias

- cgroup v2 — *Control Group v2* (`cpuset.cpus`, `cpuset.cpus.partition`,
  `cpuset.cpus.exclusive`, delegación vía `systemd`).
- `Documentation/admin-guide/cgroup-v2.rst` — controlador `cpuset`.
- `sched_setaffinity(2)`, `sched_setscheduler(2)`, `mlockall(2)`.
- `capabilities(7)` — `CAP_NET_RAW`, `CAP_NET_ADMIN`, `CAP_SYS_NICE`,
  `CAP_IPC_LOCK`, `CAP_SYS_ADMIN`; `setcap(8)`, `getcap(8)`, `capsh(1)`.
- `systemd.exec(5)` — `CPUAffinity=`, `AllowedCPUs=`, `CPUSchedulingPolicy=`,
  `LimitMEMLOCK=`, `CapabilityBoundingSet=`, `AmbientCapabilities=`.
- IRQ — `/proc/irq/*/smp_affinity`, `irqbalance`, `tuna`.
- DPDK — *Getting Started* (hugepages, VFIO/UIO, `dpdk-devbind.py`).
- `rt-tests` (`cyclictest`, `hwlatdetect`, `oslat`) y `rtla` (`timerlat`, `osnoise`).
- Guía de *tuning* de IRQ y `ethtool` (timestamps/PHC, `sch_etf`).
- macOS — `thread_policy_set(3)` / `THREAD_TIME_CONSTRAINT_POLICY`; BPF (`bpf(4)`).
- `docs/no/ethernet_linux-mac.md` — investigación y capa unificada de acceso a Ethernet.
- `kernel_probe()` / `include/api/kernel_info.h` — sonda de nivel de soporte (0–3).
- `include/platform/net_backend.h` — contrato de la capa unificada de red (§8).
- `scripts/lib/sbc.sh` — `sbc_cmdline` / `sbc_detect` (conjunto de CPUs por placa).
- `scripts/test_runner.sh` — auditoría de cgroup, *governor*, IRQ y PHC.
