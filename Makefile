CC      := gcc
CFLAGS  := -std=c99 -Wall -Wextra -O2 -D_GNU_SOURCE
LDFLAGS := -lpthread

SRCDIR  := src
OBJDIR  := build

SRCS    := $(wildcard $(SRCDIR)/*.c)
OBJS    := $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(SRCS))
TARGET  := thorn

.PHONY: all clean test

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJDIR):
	mkdir -p $(OBJDIR)

clean:
	rm -rf $(OBJDIR) $(TARGET) tests/http_auth_test

test: tests/http_auth_test
	./tests/http_auth_test

tests/http_auth_test: tests/http_auth_test.c src/http.c src/http.h src/auth.c src/auth.h src/util.c src/util.h src/protocol.h src/handler.h
	$(CC) $(CFLAGS) -I$(SRCDIR) -o $@ tests/http_auth_test.c src/http.c src/auth.c src/util.c $(LDFLAGS)
