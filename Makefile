CC ?= gcc
CFLAGS ?= -Wall -Wextra -pedantic -std=c11 -O2
LDFLAGS ?= -pthread

BINARIES = haiku_master_service haiku_master_daemon haiku_masterctl haiku_student haiku_librarian

.PHONY: all clean

all: $(BINARIES)

haiku_master_service: src/master_service.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

haiku_master_daemon: src/master_daemon.c
	$(CC) $(CFLAGS) -o $@ $<

haiku_masterctl: src/masterctl.c
	$(CC) $(CFLAGS) -o $@ $<

haiku_student: src/student.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

haiku_librarian: src/librarian.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(BINARIES)
