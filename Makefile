# Top-level Makefile for QNX Real-Time Jitter Probe
#
# Quick targets:
#   make build          - Cross-compile and verify src/jitter_probe (requires QNX SDP 8.0)
#   make repro          - Full end-to-end repro (fast path: reuses running guest & up-to-date image)
#   make repro-rebuild  - Full end-to-end repro forcing QEMU image rebuild (--rebuild-image)
#   make table          - Validate host/real_*.csv and print comparison table
#   make plots          - Regenerate docs/real_*.png from host/real_*.csv

.PHONY: help build check clean repro repro-rebuild table plots

help:
	@echo "QNX Real-Time Jitter Probe — available targets:"
	@echo "  make build          Cross-compile src/jitter_probe (qcc -Vgcc_ntox86_64)"
	@echo "  make check          Inspect ELF headers/interpreter of src/jitter_probe"
	@echo "  make clean          Remove compiled binary in src/"
	@echo "  make repro          End-to-end repro (reuses running guest & existing image if up to date)"
	@echo "  make repro-rebuild  End-to-end repro forcing mkqnximage rebuild (--rebuild-image)"
	@echo "  make table          Validate host/real_*.csv and print plain-vs-PI table"
	@echo "  make plots          Regenerate docs/real_*.png from host/real_*.csv"

build:
	$(MAKE) -C src all

check:
	$(MAKE) -C src check

clean:
	$(MAKE) -C src clean

repro:
	./scripts/repro.sh

repro-rebuild:
	./scripts/repro.sh --rebuild-image

table:
	python3 host/run_probe.py host/real_plain.csv host/real_pi.csv --deadline 1000

plots:
	python3 host/plot.py --plain host/real_plain.csv --pi host/real_pi.csv --deadline 1000 --out-dir docs --prefix real
