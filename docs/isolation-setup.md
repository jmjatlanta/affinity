# Turning on CPU isolation for the bench

Reserves CPUs 2 and 3 (the second P-core of the Core Ultra 7 165U). While active,
normal programs won't use those CPUs.

## 1. Edit GRUB and reboot

Run in a regular terminal:

```bash
sudo cp /etc/default/grub /etc/default/grub.bak-affinity
sudo sed -i 's/^GRUB_CMDLINE_LINUX_DEFAULT="text"$/GRUB_CMDLINE_LINUX_DEFAULT="text isolcpus=domain,managed_irq,2-3 nohz_full=2-3 irqaffinity=0-1,4-13"/' /etc/default/grub
grep -n CMDLINE_LINUX_DEFAULT /etc/default/grub
sudo update-grub
sudo reboot
```

Before `update-grub`, the `grep` should show:

```
10:GRUB_CMDLINE_LINUX_DEFAULT="text isolcpus=domain,managed_irq,2-3 nohz_full=2-3 irqaffinity=0-1,4-13"
```

## 2. Check it worked

```bash
cat /sys/devices/system/cpu/isolated     # expect 2-3
cat /sys/devices/system/cpu/nohz_full    # expect 2-3
```

## 3. Measure

Plug the laptop in, close other programs, and run these one after the other:

```bash
cd ~/Development/cpp/affinity
mkdir -p results/core-ultra-7-165u-isolated
build/affinity-bench jitter --cpu 2 --seconds 4 > results/core-ultra-7-165u-isolated/jitter.csv
build/affinity-bench placement --cpu 2 --cpus 4,12 --rounds 10 --runs 20 > results/core-ultra-7-165u-isolated/placement.csv
build/affinity-bench latency --cpu 2 --cpus 4,12 > results/core-ultra-7-165u-isolated/latency.csv
```

Compare `busy/pinned` with the same rows in `results/core-ultra-7-165u/`.

This was done on 2026-12-24; see "What isolation adds" in `docs/article.md`. Running the
commands again overwrites those results.

## 4. Undo

```bash
sudo cp /etc/default/grub.bak-affinity /etc/default/grub
sudo update-grub
sudo reboot
```

For a single boot without isolation, press `e` in the GRUB menu and delete the three
parameters (`isolcpus`, `nohz_full`, `irqaffinity`).
