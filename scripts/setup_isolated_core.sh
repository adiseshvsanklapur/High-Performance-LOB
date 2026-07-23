#!/usr/bin/env bash
#
# setup_isolated_core.sh — production-grade measurement isolation on Linux.
#
# Latency tails are dominated by the OS unless you take the measurement core away
# from the scheduler. This documents the full setup. It changes kernel boot
# parameters and system settings, so read it before running; it is meant to be
# applied deliberately, not sourced blindly.
#
# 1) Kernel cmdline (edit /etc/default/grub, then update-grub, then reboot).
#    Isolate cores 4,5 from the scheduler, timer ticks, and RCU callbacks:
#
#      isolcpus=4,5 nohz_full=4,5 rcu_nocbs=4,5 intel_pstate=disable
#
# 2) Frequency: pin to a fixed clock so numbers don't drift with thermals.
if [ "$(uname)" = "Linux" ]; then
  echo "Setting performance governor + disabling turbo ..."
  sudo cpupower frequency-set -g performance || true
  if [ -w /sys/devices/system/cpu/intel_pstate/no_turbo ]; then
    echo 1 | sudo tee /sys/devices/system/cpu/intel_pstate/no_turbo
  fi

  # 3) Disable the SMT sibling of the measurement core (find it in
  #    /sys/devices/system/cpu/cpuN/topology/thread_siblings_list).
  #    Example assumes core 4's sibling is 16:
  # echo 0 | sudo tee /sys/devices/system/cpu/cpu16/online

  # 4) Transparent huge pages (the arena also requests them explicitly).
  echo always | sudo tee /sys/kernel/mm/transparent_hugepage/enabled

  # 5) Move IRQs off the isolated cores (irqbalance off + set affinity masks).
  echo "Now run pinned to the isolated core, e.g.:"
  echo "  sudo taskset -c 4 ./build/lob_bench     # SCHED_FIFO + mlockall are set in-process"
else
  echo "This isolation recipe is Linux-only. On macOS the benchmark falls back to"
  echo "QoS=USER_INTERACTIVE (P-cores) + mlockall; expect a noisier tail. See README."
fi
