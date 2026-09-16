# AMD Box Setup Runbook (first hardware day = zero friction)

**Target:** Tier-2 dev box per spec §12.1. Time budget: half a day from bare metal to `spike_roundtrip` running.

## 1. Hardware (dev box build)

| Part | Choice | Notes |
|---|---|---|
| GPU | **RX 7900 XTX 24GB** (gfx1100) | 2 VCNs, VA encode+decode, AV1; MIGraphX-supported |
| Backup/2nd GPU for devmatch | any cheap RDNA (e.g. used RX 6600) | spike_devmatch second node — optional but useful |
| CPU/RAM | ≥8-core, 64 GB | 32 GB minimum; HIP compile jobs are RAM hungry |
| PSU | 1000 W (XTX transient spikes) | 850 W floor |
| Disk | 2 TB NVMe | fork + containers + models + corpora |
| OS | Ubuntu 24.04 LTS (per ROCm support matrix) | HWE kernel if ROCm requires newer |

## 2. ROCm install (order matters)

```bash
sudo apt update && sudo apt install -y "linux-headers-$(uname -r)" git python3-venv build-essential cmake
# amdgpu-install from AMD repo pinned to a 7.x release (rocm.docs install guide; usecase=rocm,hip,dkms)
sudo amdgpu-install --usecase=rocm,hip,dkms --no-dkms-upgrade   # per current guide
sudo usermod -aG render,video $USER    # BOTH groups (spec §10)
# reboot, then verify:
rocminfo | grep -E 'gfx|Agent'         # expect gfx1100
rocm-smi
```

## 3. Stack deps

```bash
sudo apt install -y libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
  gstreamer1.0-plugins-base gstreamer1.0-plugins-bad gstreamer1.0-vaapi \
  libva-dev libdrm-dev pkg-config ninja-build
vainfo                             # expect H264/HEVC (+AV1) DECODE **and ENCODE** entrypoints → log to Phase-0 matrix
apt list --installed 2>/dev/null | grep migraphx   # or install per rocm docs
# ORT MIGraphX EP (compat fallback): AMD wheel index per research/inference/NOTES.md
```

## 4. Containers + Herdr + CI runner

```bash
# docker + rocm container smoke
sudo apt install -y docker.io && sudo usermod -aG docker $USER
docker run --rm --device=/dev/kfd --device=/dev/dri --group-add video --group-add render \
  rocm/python:latest rocm-smi --showproductname
# herdr (fleet runtime) + integrations
curl -fsSL https://herdr.dev/install.sh | sh && herdr integration install claude
gh auth login && mkdir actions-runner && cd actions-runner && \
  # register self-hosted runner w/ labels: amd-gpu (workflow: amd-selfhosted.yml)
```

## 5. Bring the work

```bash
git clone <fork-repo> && cd <fork>
cmake -B build -S docs/taskpackets/spikes && cmake --build build
./build/spike_devmatch && ./build/spike_roundtrip && ./build/spike_modifiers && ./build/spike_importcache
# → numbers into DESIGN.md §6 table; then spawn-packet B1 (first hardware packet)
```

## 6. Day-1 checklist (maps to spec gates)

- [ ] `rocminfo`/`rocm-smi` clean; [ ] `vainfo` matrix logged (encode entrypoints!)
- [ ] docker rocm smoke; [ ] Herdr + machine-add visible from Mac (SETUP.md §2)
- [ ] CI runner registered + `amd-ci` workflow green; [ ] 4 spikes run, results recorded
- [ ] MI300X/MI210 rental booked for the Tier-3 gate list (spec §12.1)
