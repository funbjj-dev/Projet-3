CC ?= cc
CPPFLAGS += -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic
LDLIBS += -lreadline
OBJECTS = main.o parse.o script.o execute.o builtins.o terminal.o

.PHONY: all clean

all: ocsh

ocsh: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(OBJECTS): ocsh.h

clean:
	$(RM) ocsh $(OBJECTS)
