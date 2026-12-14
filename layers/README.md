# Yocto Layers

Layers used by all Linux builds: the two PetaLinux projects ([../PETALINUX_2024.1](../PETALINUX_2024.1/),
as `CONFIG_USER_LAYER_x` in each `project-spec/configs/config`) and the Yocto build
([../YOCTO_2024.1](../YOCTO_2024.1/), with `bitbake-layers add-layer`). All are for AMD rel-v2024.1 /
Yocto langdale.

| Layer | Collection | Content |
|-------|------------|---------|
| [meta-p02](meta-p02/) | `p02` | Product layer: the applications `p02-tx` (Node A), `p02-rx` (Node B) and `p02-link` with their systemd services, the Si5338 set-up for the SFP+ reference clock, the network files, the device-tree additions and the Aravis 0.8.31 recipe. The parts of a node are selected with the machine overrides `refdes-xu8-st1` (Node A) / `refdes-xu1-st1` (Node B). |
| [meta-enclustra-amd](meta-enclustra-amd/) | `enclustra-module`, `enclustra-baseboard`, `enclustra-refdes` | Enclustra layers (upstream <https://github.com/enclustra/meta-enclustra-amd>, branch `xlnx-2024.2`), ported to 2024.1: the changes are in `port-2024.1/`. It has the machines of both nodes (`refdes-xu8-st1`, `refdes-xu1-st1`). |

What each build tool generates itself stays with the build: PetaLinux `project-spec/meta-user`
(PetaLinux templates) and `project-spec/configs/`; Yocto `YOCTO_2024.1/meta-p02-yocto` (machines,
users, network, image content).
