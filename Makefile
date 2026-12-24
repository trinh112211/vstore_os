CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Werror -Wno-format-truncation -O2 -pthread -D_POSIX_C_SOURCE=200809L
TARGET  := vstore
SRCS    := src/main.c src/store_io.c

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
