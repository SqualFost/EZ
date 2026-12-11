CC=gcc
CFLAGS=-Wall -Wextra -g -Iinclude
LDFLAGS=

SRC_DIR=src
INC_DIR=include
BUILD_DIR=build
BIN_DIR=bin

EXE=$(BIN_DIR)/ServeurISY $(BIN_DIR)/GroupeISY $(BIN_DIR)/ClientISY $(BIN_DIR)/AffichageISY
OBJS=$(BUILD_DIR)/ServeurISY.o $(BUILD_DIR)/GroupeISY.o $(BUILD_DIR)/ClientISY.o $(BUILD_DIR)/AffichageISY.o

.PHONY: all clean

all: $(BUILD_DIR) $(BIN_DIR) $(EXE)

$(BUILD_DIR) $(BIN_DIR):
	mkdir -p $@

$(BIN_DIR)/ServeurISY: $(BUILD_DIR)/ServeurISY.o | $(BIN_DIR)
	$(CC) -o $@ $< $(LDFLAGS)

$(BIN_DIR)/GroupeISY: $(BUILD_DIR)/GroupeISY.o | $(BIN_DIR)
	$(CC) -o $@ $< $(LDFLAGS)

$(BIN_DIR)/ClientISY: $(BUILD_DIR)/ClientISY.o | $(BIN_DIR)
	$(CC) -o $@ $< $(LDFLAGS)

$(BIN_DIR)/AffichageISY: $(BUILD_DIR)/AffichageISY.o | $(BIN_DIR)
	$(CC) -o $@ $< $(LDFLAGS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(INC_DIR)/Commun.h | $(BUILD_DIR)
	$(CC) -c $< -o $@ $(CFLAGS)

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)
