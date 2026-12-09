# Makefile: builds every plant-monitor program and test into $(BUILD_DIR)
# (build/ by default). No external libraries; CC must accept GCC-style
# flags (gcc or clang).
#
#   make           all programs: plant-supervisor, plant-capture, plant-hub,
#                  storage-dump, sensor-diag, plant-soak-recorder,
#                  plant-soak-report and the plant-monitor --simulate demo
#   make test      build and run every test program in turn; stops at the
#                  first failure. The *_linux tests use real processes,
#                  sockets, /proc, clocks or signals and expect Linux; no
#                  test opens an existing /dev/i2c-N or needs the sensors.
#   make asan      the same build and tests with AddressSanitizer and
#                  UndefinedBehaviorSanitizer, in $(BUILD_DIR)/asan
#   make memcheck  every test under Valgrind (leak check, error exit
#                  code); fails if valgrind is not installed
#   make clean     remove $(BUILD_DIR)
#
# Conventions: each unit has NAME_TARGET (its program), NAME_SRCS (the .c
# files linked into it) and NAME_HDRS (the headers it depends on, so a
# header change rebuilds it). Programs are compiled from all their sources
# in one command, with no object files (except test-capture-sim, below).
# A new test must be added to the prerequisites and run lines of both the
# test and memcheck targets.
# docs/codebase.md maps the programs and tests to the modules.

CC ?= cc
CFLAGS := -std=c17 -Wall -Wextra -Werror -pedantic -Iinclude
BUILD_DIR := build
TARGET := $(BUILD_DIR)/plant-monitor
TEST_TARGET := $(BUILD_DIR)/test_analysis
TRANSPORT_TEST_TARGET := $(BUILD_DIR)/test_i2c_transport
TRANSPORT_SRCS := src/sensors/i2c_transport.c src/sensors/i2c_mock.c
TRANSPORT_HDRS := include/sensors/i2c_transport.h include/sensors/i2c_mock.h
LINUX_TEST_TARGET := $(BUILD_DIR)/test_i2c_linux
LINUX_SRCS := src/sensors/i2c_transport.c src/sensors/i2c_linux.c
LINUX_HDRS := include/sensors/i2c_transport.h include/sensors/i2c_linux.h \
	src/sensors/i2c_linux_sys.h
BH1750_TEST_TARGET := $(BUILD_DIR)/test_bh1750
BH1750_SRCS := src/sensors/bh1750.c $(TRANSPORT_SRCS)
BH1750_HDRS := include/sensors/bh1750.h $(TRANSPORT_HDRS)
SOIL_TEST_TARGET := $(BUILD_DIR)/test_seesaw_soil
SOIL_SRCS := src/sensors/seesaw_soil.c $(TRANSPORT_SRCS)
SOIL_HDRS := include/sensors/seesaw_soil.h $(TRANSPORT_HDRS)
DIAG_TARGET := $(BUILD_DIR)/sensor-diag
DIAG_TEST_TARGET := $(BUILD_DIR)/test_sensor_diag
DIAG_SRCS := src/sensors/sensor_diag.c src/sensors/bh1750.c \
	src/sensors/seesaw_soil.c src/sensors/i2c_transport.c
DIAG_HDRS := include/sensors/sensor_diag.h include/sensors/bh1750.h \
	include/sensors/seesaw_soil.h include/sensors/i2c_transport.h
CAPTURE_TEST_TARGET := $(BUILD_DIR)/test_capture
CAPTURE_SRCS := src/sensors/capture.c src/sensors/bh1750.c \
	src/sensors/seesaw_soil.c $(TRANSPORT_SRCS)
CAPTURE_HDRS := include/sensors/capture.h include/sensors/bh1750.h \
	include/sensors/seesaw_soil.h $(TRANSPORT_HDRS)
CAPTURE_LINUX_TEST_TARGET := $(BUILD_DIR)/test_capture_linux
CAPTURE_LINUX_SRCS := src/sensors/capture_linux.c src/sensors/i2c_linux.c \
	$(CAPTURE_SRCS)
CAPTURE_LINUX_HDRS := include/sensors/capture_linux.h \
	src/sensors/capture_linux_sys.h include/sensors/i2c_linux.h $(CAPTURE_HDRS)
CAPTURE_ARGS_TEST_TARGET := $(BUILD_DIR)/test_capture_args
CAPTURE_ARGS_SRCS := src/sensors/capture_args.c $(CAPTURE_SRCS)
CAPTURE_ARGS_HDRS := include/sensors/capture_args.h $(CAPTURE_HDRS)
CAPTURE_LOG_TEST_TARGET := $(BUILD_DIR)/test_capture_log
CAPTURE_LOG_SRCS := src/sensors/capture_log.c $(CAPTURE_SRCS)
CAPTURE_LOG_HDRS := include/sensors/capture_log.h $(CAPTURE_HDRS)
RECORD_TEST_TARGET := $(BUILD_DIR)/test_storage_record
RECORD_SRCS := src/storage/record.c src/storage/crc32.c
RECORD_HDRS := include/storage/record.h include/storage/crc32.h
LOG_TEST_TARGET := $(BUILD_DIR)/test_storage_log
LOG_SRCS := src/storage/log_writer.c src/storage/recovery.c $(RECORD_SRCS)
LOG_HDRS := include/storage/log_writer.h include/storage/recovery.h \
	src/storage/log_writer_sys.h $(RECORD_HDRS)
RECOVERY_TEST_TARGET := $(BUILD_DIR)/test_storage_recovery
# capture -> storage: the TEMPORARY per-sensor --store-dir mode, from before
# the hub existed (the systemd unit runs plant-capture with --hub-socket).
CAPTURE_STORE_TEST_TARGET := $(BUILD_DIR)/test_capture_store
CAPTURE_STORE_SRCS := src/capture_store.c src/storage/capture_record.c \
	src/sensors/capture_log.c $(LOG_SRCS) $(CAPTURE_SRCS)
CAPTURE_STORE_HDRS := include/capture_store.h include/storage/capture_record.h \
	include/sensors/capture_log.h $(LOG_HDRS) $(CAPTURE_HDRS)
CAPTURE_PROG_TARGET := $(BUILD_DIR)/plant-capture
CAPTURE_PROG_SRCS := src/capture_main.c src/capture_store.c \
	src/storage/capture_record.c src/sensors/capture_log.c \
	src/sensors/capture_args.c src/sensors/capture_linux.c \
	src/sensors/capture.c src/sensors/bh1750.c src/sensors/seesaw_soil.c \
	src/sensors/i2c_transport.c src/sensors/i2c_linux.c $(LOG_SRCS)
CAPTURE_PROG_HDRS := $(CAPTURE_STORE_HDRS) $(CAPTURE_LINUX_HDRS) \
	$(CAPTURE_ARGS_HDRS)
DUMP_TARGET := $(BUILD_DIR)/storage-dump
# hub core: the one writer of the shared log (no socket, clock or signal).
HUB_TEST_TARGET := $(BUILD_DIR)/test_hub
HUB_SRCS := src/hub/hub.c src/ipc/wire.c src/storage/capture_record.c \
	src/analysis/plant_analysis.c $(LOG_SRCS)
HUB_HDRS := include/hub/hub.h include/ipc/wire.h \
	include/analysis/plant_analysis.h \
	include/storage/capture_record.h include/sensors/capture.h \
	include/sensors/bh1750.h include/sensors/seesaw_soil.h \
	include/sensors/i2c_transport.h $(LOG_HDRS)
# plant-hub process: socket, event loop, signals (Linux; links capture_linux
# for the clocks, clock trust and stop handlers).
HUB_LINUX_TEST_TARGET := $(BUILD_DIR)/test_hub_linux
# --heartbeat-fd: Jesse's heartbeat contract v1 encoder (src/ipc/heartbeat.c).
HUB_LINUX_SRCS := src/hub/hub_linux.c src/sensors/capture_linux.c \
	src/sensors/i2c_linux.c src/sensors/i2c_transport.c src/ipc/heartbeat.c \
	$(HUB_SRCS)
HUB_LINUX_HDRS := include/hub/hub_linux.h include/sensors/capture_linux.h \
	src/sensors/capture_linux_sys.h include/sensors/i2c_linux.h \
	include/ipc/heartbeat.h $(HUB_HDRS)
HUB_PROG_TARGET := $(BUILD_DIR)/plant-hub
# wire v1: the capture-to-hub message, shared by the capture sink and hub.
WIRE_TEST_TARGET := $(BUILD_DIR)/test_wire
WIRE_SRCS := src/ipc/wire.c src/storage/capture_record.c $(RECORD_SRCS)
WIRE_HDRS := include/ipc/wire.h include/storage/capture_record.h \
	include/sensors/capture.h include/sensors/bh1750.h \
	include/sensors/seesaw_soil.h include/sensors/i2c_transport.h \
	$(RECORD_HDRS)
# capture -> hub: the capture socket sink (wire v1 over a Unix-domain socket).
CAPTURE_SOCKET_TEST_TARGET := $(BUILD_DIR)/test_capture_socket
CAPTURE_SOCKET_SRCS := src/capture_socket.c src/ipc/wire.c \
	src/storage/capture_record.c src/sensors/capture_log.c $(RECORD_SRCS) \
	$(CAPTURE_SRCS)
CAPTURE_SOCKET_HDRS := include/capture_socket.h src/capture_socket_sys.h \
	include/ipc/wire.h include/storage/capture_record.h \
	include/sensors/capture_log.h $(RECORD_HDRS) $(CAPTURE_HDRS)
# plant-capture sends to the hub with --hub-socket (or stores with
# --store-dir, the TEMPORARY per-sensor mode).
CAPTURE_PROG_SRCS += src/capture_socket.c src/ipc/wire.c
CAPTURE_PROG_HDRS += include/capture_socket.h src/capture_socket_sys.h \
	include/ipc/wire.h
# soak recorder: observes the processes and their logs for the 48-hour
# test (docs/design.md, "48-hour test records"). The Linux test and the
# program use the real /proc and sigtimedwait.
SOAK_PARSE_TEST_TARGET := $(BUILD_DIR)/test_soak_parse
SOAK_PARSE_SRCS := src/soak/proc_sample.c src/soak/event_tail.c src/soak/kv.c
SOAK_PARSE_HDRS := include/soak/proc_sample.h include/soak/event_tail.h \
	include/soak/kv.h
SOAK_TEST_TARGET := $(BUILD_DIR)/test_soak_recorder
SOAK_SRCS := src/soak/recorder.c src/soak/recorder_args.c $(SOAK_PARSE_SRCS)
SOAK_HDRS := include/soak/recorder.h include/soak/recorder_args.h \
	src/soak/recorder_sys.h $(SOAK_PARSE_HDRS)
SOAK_LINUX_TEST_TARGET := $(BUILD_DIR)/test_soak_linux
SOAK_LINUX_SRCS := src/soak/recorder_linux.c $(SOAK_SRCS)
SOAK_PROG_TARGET := $(BUILD_DIR)/plant-soak-recorder
# soak report: reads the recorder, hub and capture logs and storage files
REPORT_TEST_TARGET := $(BUILD_DIR)/test_soak_report
REPORT_SRCS := src/soak/report.c src/soak/report_io.c src/soak/kv.c \
	$(RECORD_SRCS)
REPORT_HDRS := include/soak/report.h include/soak/report_io.h \
	include/soak/kv.h include/storage/record.h include/storage/crc32.h
REPORT_MAIN_TEST_TARGET := $(BUILD_DIR)/test_soak_report_main
REPORT_PROG_TARGET := $(BUILD_DIR)/plant-soak-report
# --heartbeat-fd: heartbeat contract v1 to plant-supervisor.
CAPTURE_PROG_SRCS += src/capture_hb_pipe.c src/ipc/heartbeat.c
CAPTURE_PROG_HDRS += include/capture_hb_pipe.h include/ipc/heartbeat.h
SUPERVISOR_TARGET := $(BUILD_DIR)/plant-supervisor
SUPERVISOR_TEST_TARGET := $(BUILD_DIR)/test_supervisor
SUPERVISOR_LINUX_TEST_TARGET := $(BUILD_DIR)/test_supervisor_linux
FAKE_CHILD_TARGET := $(BUILD_DIR)/test-fake-child
HEARTBEAT_TEST_TARGET := $(BUILD_DIR)/test_heartbeat
HEARTBEAT_SRCS := src/ipc/heartbeat.c
HEARTBEAT_HDRS := include/ipc/heartbeat.h
# test-capture-sim: the real plant-capture main with a fake, failing I2C
# device and no i2c_linux.c (tests/capture_sim_env.c); for the supervisor
# process tests only. It never opens /dev/i2c-N.
CAPTURE_SIM_TARGET := $(BUILD_DIR)/test-capture-sim
CAPTURE_SIM_SRCS := $(filter-out src/capture_main.c src/sensors/i2c_linux.c, \
	$(CAPTURE_PROG_SRCS)) tests/capture_sim_env.c
SUPERVISOR_SRCS := src/supervisor/supervisor.c $(HEARTBEAT_SRCS)
SUPERVISOR_HDRS := include/supervisor/supervisor.h $(HEARTBEAT_HDRS)
SUPERVISOR_LINUX_SRCS := src/supervisor/supervisor_linux.c $(SUPERVISOR_SRCS)
SUPERVISOR_LINUX_HDRS := include/supervisor/supervisor_linux.h \
	src/supervisor/supervisor_linux_sys.h $(SUPERVISOR_HDRS)

.PHONY: all test asan memcheck clean interface-test

all: $(TARGET) $(DIAG_TARGET) $(CAPTURE_PROG_TARGET) $(DUMP_TARGET) \
	$(HUB_PROG_TARGET) $(SOAK_PROG_TARGET) $(REPORT_PROG_TARGET) \
	$(SUPERVISOR_TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Plant analysis (pure: no I/O, clock or heap; docs/design.md, "Analysis plan").
ANALYSIS_SRCS := src/analysis/plant_analysis.c
ANALYSIS_HDRS := include/analysis/plant_analysis.h include/storage/record.h

$(TARGET): src/main.c $(ANALYSIS_SRCS) $(ANALYSIS_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/main.c $(ANALYSIS_SRCS) -o $(TARGET)

$(TEST_TARGET): tests/test_analysis.c $(ANALYSIS_SRCS) $(ANALYSIS_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_analysis.c $(ANALYSIS_SRCS) -o $(TEST_TARGET)

$(TRANSPORT_TEST_TARGET): tests/test_i2c_transport.c $(TRANSPORT_SRCS) $(TRANSPORT_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_i2c_transport.c $(TRANSPORT_SRCS) -o $(TRANSPORT_TEST_TARGET)

$(LINUX_TEST_TARGET): tests/test_i2c_linux.c $(LINUX_SRCS) $(LINUX_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_i2c_linux.c $(LINUX_SRCS) -o $(LINUX_TEST_TARGET)

$(BH1750_TEST_TARGET): tests/test_bh1750.c $(BH1750_SRCS) $(BH1750_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_bh1750.c $(BH1750_SRCS) -o $(BH1750_TEST_TARGET)

$(SOIL_TEST_TARGET): tests/test_seesaw_soil.c $(SOIL_SRCS) $(SOIL_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_seesaw_soil.c $(SOIL_SRCS) -o $(SOIL_TEST_TARGET)

# sensor-diag is built but never run by the tests: it opens /dev/i2c-N.
$(DIAG_TARGET): src/sensors/sensor_diag_main.c $(DIAG_SRCS) $(DIAG_HDRS) \
	src/sensors/i2c_linux.c $(LINUX_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/sensors/sensor_diag_main.c $(DIAG_SRCS) \
		src/sensors/i2c_linux.c -o $(DIAG_TARGET)

$(DIAG_TEST_TARGET): tests/test_sensor_diag.c $(DIAG_SRCS) $(DIAG_HDRS) \
	src/sensors/i2c_mock.c include/sensors/i2c_mock.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_sensor_diag.c $(DIAG_SRCS) \
		src/sensors/i2c_mock.c -o $(DIAG_TEST_TARGET)

# plant-capture is built but never run by the tests: it opens /dev/i2c-N.
$(CAPTURE_PROG_TARGET): $(CAPTURE_PROG_SRCS) $(CAPTURE_PROG_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CAPTURE_PROG_SRCS) -o $(CAPTURE_PROG_TARGET)

$(DUMP_TARGET): src/storage/storage_dump_main.c $(RECORD_SRCS) $(RECORD_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/storage/storage_dump_main.c $(RECORD_SRCS) -o $(DUMP_TARGET)

$(SUPERVISOR_TARGET): src/supervisor_main.c $(SUPERVISOR_LINUX_SRCS) \
	$(SUPERVISOR_LINUX_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/supervisor_main.c $(SUPERVISOR_LINUX_SRCS) \
		-o $(SUPERVISOR_TARGET)

$(SUPERVISOR_TEST_TARGET): tests/test_supervisor.c $(SUPERVISOR_SRCS) \
	$(SUPERVISOR_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_supervisor.c $(SUPERVISOR_SRCS) \
		-o $(SUPERVISOR_TEST_TARGET)

$(HEARTBEAT_TEST_TARGET): tests/test_heartbeat.c $(HEARTBEAT_SRCS) \
	$(HEARTBEAT_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_heartbeat.c $(HEARTBEAT_SRCS) \
		-o $(HEARTBEAT_TEST_TARGET)

# test-fake-child stands in for plant-capture and plant-hub; it never
# opens I2C or storage.
$(FAKE_CHILD_TARGET): tests/fake_child.c $(HEARTBEAT_SRCS) $(HEARTBEAT_HDRS) \
	| $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/fake_child.c $(HEARTBEAT_SRCS) -o $(FAKE_CHILD_TARGET)

$(CAPTURE_SIM_TARGET): src/capture_main.c tests/capture_sim_env.c \
	$(CAPTURE_PROG_SRCS) $(CAPTURE_PROG_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c -Dcapture_linux_env=test_capture_linux_env \
		src/capture_main.c -o $(BUILD_DIR)/capture_main_sim.o
	$(CC) $(CFLAGS) $(BUILD_DIR)/capture_main_sim.o $(CAPTURE_SIM_SRCS) \
		-o $(CAPTURE_SIM_TARGET)

$(SUPERVISOR_LINUX_TEST_TARGET): tests/test_supervisor_linux.c \
	$(SUPERVISOR_LINUX_SRCS) $(SUPERVISOR_LINUX_HDRS) $(FAKE_CHILD_TARGET) \
	$(CAPTURE_SIM_TARGET) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_supervisor_linux.c $(SUPERVISOR_LINUX_SRCS) \
		-o $(SUPERVISOR_LINUX_TEST_TARGET)

$(CAPTURE_STORE_TEST_TARGET): tests/test_capture_store.c $(CAPTURE_STORE_SRCS) \
	$(CAPTURE_STORE_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_store.c $(CAPTURE_STORE_SRCS) \
		-o $(CAPTURE_STORE_TEST_TARGET)

# test_capture also runs the core with the heartbeat sender and a real pipe.
CAPTURE_HB_SRCS := src/capture_hb_pipe.c src/sensors/capture_log.c \
	$(HEARTBEAT_SRCS)
CAPTURE_HB_HDRS := include/capture_hb_pipe.h include/sensors/capture_log.h \
	$(HEARTBEAT_HDRS)
CAPTURE_HB_TEST_TARGET := $(BUILD_DIR)/test_capture_hb_pipe

$(CAPTURE_TEST_TARGET): tests/test_capture.c $(CAPTURE_SRCS) $(CAPTURE_HDRS) \
	$(CAPTURE_HB_SRCS) $(CAPTURE_HB_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture.c $(CAPTURE_SRCS) $(CAPTURE_HB_SRCS) \
		-o $(CAPTURE_TEST_TARGET)

$(CAPTURE_HB_TEST_TARGET): tests/test_capture_hb_pipe.c $(CAPTURE_SRCS) \
	$(CAPTURE_HDRS) $(CAPTURE_HB_SRCS) $(CAPTURE_HB_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_hb_pipe.c $(CAPTURE_SRCS) \
		$(CAPTURE_HB_SRCS) -o $(CAPTURE_HB_TEST_TARGET)

$(CAPTURE_LINUX_TEST_TARGET): tests/test_capture_linux.c $(CAPTURE_LINUX_SRCS) \
	$(CAPTURE_LINUX_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_linux.c $(CAPTURE_LINUX_SRCS) \
		-o $(CAPTURE_LINUX_TEST_TARGET)

$(CAPTURE_ARGS_TEST_TARGET): tests/test_capture_args.c $(CAPTURE_ARGS_SRCS) \
	$(CAPTURE_ARGS_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_args.c $(CAPTURE_ARGS_SRCS) \
		-o $(CAPTURE_ARGS_TEST_TARGET)

$(CAPTURE_LOG_TEST_TARGET): tests/test_capture_log.c $(CAPTURE_LOG_SRCS) \
	$(CAPTURE_LOG_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_log.c $(CAPTURE_LOG_SRCS) \
		-o $(CAPTURE_LOG_TEST_TARGET)

$(RECORD_TEST_TARGET): tests/test_storage_record.c $(RECORD_SRCS) $(RECORD_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_storage_record.c $(RECORD_SRCS) -o $(RECORD_TEST_TARGET)

# The test also links the BH1750 driver to check WIRE_LIGHT_MAX_VALID_MLX.
$(WIRE_TEST_TARGET): tests/test_wire.c $(WIRE_SRCS) $(WIRE_HDRS) \
	src/sensors/bh1750.c src/sensors/i2c_transport.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_wire.c $(WIRE_SRCS) src/sensors/bh1750.c \
		src/sensors/i2c_transport.c -o $(WIRE_TEST_TARGET)

$(HUB_TEST_TARGET): tests/test_hub.c $(HUB_SRCS) $(HUB_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_hub.c $(HUB_SRCS) -o $(HUB_TEST_TARGET)

$(HUB_LINUX_TEST_TARGET): tests/test_hub_linux.c $(HUB_LINUX_SRCS) \
	$(HUB_LINUX_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_hub_linux.c $(HUB_LINUX_SRCS) \
		-o $(HUB_LINUX_TEST_TARGET)

$(HUB_PROG_TARGET): src/hub_main.c $(HUB_LINUX_SRCS) $(HUB_LINUX_HDRS) \
	| $(BUILD_DIR)
	$(CC) $(CFLAGS) src/hub_main.c $(HUB_LINUX_SRCS) -o $(HUB_PROG_TARGET)

$(CAPTURE_SOCKET_TEST_TARGET): tests/test_capture_socket.c \
	$(CAPTURE_SOCKET_SRCS) $(CAPTURE_SOCKET_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_capture_socket.c $(CAPTURE_SOCKET_SRCS) \
		-o $(CAPTURE_SOCKET_TEST_TARGET)

$(SOAK_PARSE_TEST_TARGET): tests/test_soak_parse.c $(SOAK_PARSE_SRCS) \
	$(SOAK_PARSE_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_soak_parse.c $(SOAK_PARSE_SRCS) \
		-o $(SOAK_PARSE_TEST_TARGET)

$(SOAK_TEST_TARGET): tests/test_soak_recorder.c $(SOAK_SRCS) $(SOAK_HDRS) \
	| $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_soak_recorder.c $(SOAK_SRCS) \
		-o $(SOAK_TEST_TARGET)

$(SOAK_LINUX_TEST_TARGET): tests/test_soak_linux.c $(SOAK_LINUX_SRCS) \
	$(SOAK_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_soak_linux.c $(SOAK_LINUX_SRCS) \
		-o $(SOAK_LINUX_TEST_TARGET)

$(SOAK_PROG_TARGET): src/soak_recorder_main.c $(SOAK_LINUX_SRCS) \
	$(SOAK_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/soak_recorder_main.c $(SOAK_LINUX_SRCS) \
		-o $(SOAK_PROG_TARGET)

$(REPORT_TEST_TARGET): tests/test_soak_report.c $(REPORT_SRCS) \
	$(REPORT_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_soak_report.c $(REPORT_SRCS) \
		-o $(REPORT_TEST_TARGET)

$(REPORT_MAIN_TEST_TARGET): tests/test_soak_report_main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_soak_report_main.c \
		-o $(REPORT_MAIN_TEST_TARGET)

$(REPORT_PROG_TARGET): src/soak_report_main.c $(REPORT_SRCS) \
	$(REPORT_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) src/soak_report_main.c $(REPORT_SRCS) \
		-o $(REPORT_PROG_TARGET)

$(LOG_TEST_TARGET): tests/test_storage_log.c $(LOG_SRCS) $(LOG_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_storage_log.c $(LOG_SRCS) -o $(LOG_TEST_TARGET)

$(RECOVERY_TEST_TARGET): tests/test_storage_recovery.c $(LOG_SRCS) $(LOG_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_storage_recovery.c $(LOG_SRCS) \
		-o $(RECOVERY_TEST_TARGET)

test: $(TEST_TARGET) $(TRANSPORT_TEST_TARGET) $(LINUX_TEST_TARGET) \
	$(BH1750_TEST_TARGET) $(SOIL_TEST_TARGET) $(DIAG_TEST_TARGET) \
	$(CAPTURE_TEST_TARGET) $(CAPTURE_LINUX_TEST_TARGET) \
	$(CAPTURE_ARGS_TEST_TARGET) $(CAPTURE_LOG_TEST_TARGET) \
	$(RECORD_TEST_TARGET) $(LOG_TEST_TARGET) $(RECOVERY_TEST_TARGET) \
	$(CAPTURE_STORE_TEST_TARGET) $(WIRE_TEST_TARGET) $(HUB_TEST_TARGET) \
	$(HUB_LINUX_TEST_TARGET) $(CAPTURE_SOCKET_TEST_TARGET) \
	$(SOAK_PARSE_TEST_TARGET) $(SOAK_TEST_TARGET) $(SOAK_LINUX_TEST_TARGET) \
	$(REPORT_TEST_TARGET) $(REPORT_MAIN_TEST_TARGET) $(REPORT_PROG_TARGET) \
	$(HEARTBEAT_TEST_TARGET) $(CAPTURE_HB_TEST_TARGET) \
	$(SUPERVISOR_TEST_TARGET) $(SUPERVISOR_LINUX_TEST_TARGET)
	./$(TEST_TARGET)
	./$(TRANSPORT_TEST_TARGET)
	./$(LINUX_TEST_TARGET)
	./$(BH1750_TEST_TARGET)
	./$(SOIL_TEST_TARGET)
	./$(DIAG_TEST_TARGET)
	./$(CAPTURE_TEST_TARGET)
	./$(CAPTURE_LINUX_TEST_TARGET)
	./$(CAPTURE_ARGS_TEST_TARGET)
	./$(CAPTURE_LOG_TEST_TARGET)
	./$(RECORD_TEST_TARGET)
	./$(LOG_TEST_TARGET)
	./$(RECOVERY_TEST_TARGET)
	./$(CAPTURE_STORE_TEST_TARGET)
	./$(WIRE_TEST_TARGET)
	./$(HUB_TEST_TARGET)
	./$(HUB_LINUX_TEST_TARGET)
	./$(CAPTURE_SOCKET_TEST_TARGET)
	./$(SOAK_PARSE_TEST_TARGET)
	./$(SOAK_TEST_TARGET)
	./$(SOAK_LINUX_TEST_TARGET)
	./$(REPORT_TEST_TARGET)
	./$(REPORT_MAIN_TEST_TARGET) $(REPORT_PROG_TARGET)
	./$(HEARTBEAT_TEST_TARGET)
	./$(CAPTURE_HB_TEST_TARGET)
	./$(SUPERVISOR_TEST_TARGET)
	./$(SUPERVISOR_LINUX_TEST_TARGET)

ASAN_FLAGS := -fsanitize=address,undefined -fno-sanitize-recover=all \
	-fno-omit-frame-pointer -g

# asan: build and test in $(BUILD_DIR)/asan so normal binaries are untouched.
asan:
	$(MAKE) BUILD_DIR=$(BUILD_DIR)/asan CFLAGS="$(CFLAGS) $(ASAN_FLAGS)" all test

memcheck: $(TEST_TARGET) $(TRANSPORT_TEST_TARGET) $(LINUX_TEST_TARGET) \
	$(BH1750_TEST_TARGET) $(SOIL_TEST_TARGET) $(DIAG_TEST_TARGET) \
	$(CAPTURE_TEST_TARGET) $(CAPTURE_LINUX_TEST_TARGET) \
	$(CAPTURE_ARGS_TEST_TARGET) $(CAPTURE_LOG_TEST_TARGET) \
	$(RECORD_TEST_TARGET) $(LOG_TEST_TARGET) $(RECOVERY_TEST_TARGET) \
	$(CAPTURE_STORE_TEST_TARGET) $(WIRE_TEST_TARGET) $(HUB_TEST_TARGET) \
	$(HUB_LINUX_TEST_TARGET) $(CAPTURE_SOCKET_TEST_TARGET) \
	$(SOAK_PARSE_TEST_TARGET) $(SOAK_TEST_TARGET) $(SOAK_LINUX_TEST_TARGET) \
	$(REPORT_TEST_TARGET) $(REPORT_MAIN_TEST_TARGET) $(REPORT_PROG_TARGET) \
	$(HEARTBEAT_TEST_TARGET) $(CAPTURE_HB_TEST_TARGET) \
	$(SUPERVISOR_TEST_TARGET) $(SUPERVISOR_LINUX_TEST_TARGET)
	@if command -v valgrind >/dev/null 2>&1; then \
		valgrind --leak-check=full --error-exitcode=1 ./$(TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(TRANSPORT_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(LINUX_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(BH1750_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SOIL_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(DIAG_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_LINUX_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_ARGS_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_LOG_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(RECORD_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(LOG_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(RECOVERY_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_STORE_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(WIRE_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(HUB_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(HUB_LINUX_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_SOCKET_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SOAK_PARSE_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SOAK_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SOAK_LINUX_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(REPORT_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 --trace-children=yes \
			./$(REPORT_MAIN_TEST_TARGET) $(REPORT_PROG_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(HEARTBEAT_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(CAPTURE_HB_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SUPERVISOR_TEST_TARGET) && \
		valgrind --leak-check=full --error-exitcode=1 ./$(SUPERVISOR_LINUX_TEST_TARGET); \
	else \
		echo "valgrind is not installed"; exit 1; \
	fi

# interface-test: the optional, read-only Cockpit page and its exporter
# (deploy/cockpit/README.md). Kept out of `make test` so the C suite needs
# no Node.js. NODE can name another node binary (e.g. NODE=node.exe in WSL).
NODE ?= node
interface-test: $(DUMP_TARGET)
	sh tests/interface/lint_readonly.sh
	python3 -I -m unittest discover -s tests/interface -p 'test_*.py' -v
	$(NODE) --test tests/interface/parse.test.mjs

clean:
	rm -rf $(BUILD_DIR)
