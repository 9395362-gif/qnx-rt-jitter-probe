# Makefile for QNX Real-Time Jitter Probe
#
# Cross-compile from Linux host after activating QNX SDP 8.0:
#   source /home/hatch/qnx800/qnxsdp-env.sh
#   make -C src
#   make -C src check

QCC      ?= qcc
VARIANT  ?= gcc_ntox86_64
CFLAGS   ?= -Wall -Wextra -O2
TARGET   := jitter_probe
SRC      := jitter_probe.c

.PHONY: all check clean

all: $(TARGET)

$(TARGET): $(SRC)
	@command -v $(QCC) >/dev/null 2>&1 || { \
		echo "Error: '$(QCC)' not found on PATH. Run: source /home/hatch/qnx800/qnxsdp-env.sh"; \
		exit 1; \
	}
	$(QCC) -V$(VARIANT) $(CFLAGS) -o $(TARGET) $(SRC)

check: $(TARGET)
	@file $(TARGET)
	@readelf -h $(TARGET) | grep -E "Class:|Machine:|OS/ABI:|Type:" || true
	@readelf -l $(TARGET) | grep -E "Requesting program interpreter" || true

clean:
	rm -f $(TARGET)
