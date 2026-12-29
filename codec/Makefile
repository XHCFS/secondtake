CFLAGS ?= -O3
WARN = -Wall -Wextra
SANITIZE = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all

# exact floating point, so that every machine decodes the same lossy movie
EXACT = -ffp-contract=off

nbc: nbc_cli.c nbc.c nbl.c nbc.h nbl.h rans.h crc.h
	$(CC) $(CFLAGS) $(EXACT) $(WARN) -o $@ nbc_cli.c nbc.c nbl.c -lm

nbc_test: nbc_test.c nbc.c nbc.h rans.h crc.h
	$(CC) $(SANITIZE) $(WARN) -o $@ nbc_test.c nbc.c -lm

# halves the counts all the time, a normal build only after 2^27 pixels in one bin
nbc_test_halve: nbc_test.c nbc.c nbc.h rans.h crc.h
	$(CC) $(SANITIZE) $(WARN) -DHALVE_ABOVE=4096 -o $@ nbc_test.c nbc.c -lm

nbl_test: nbl_test.c nbl.c nbc.c nbl.h nbc.h rans.h crc.h
	$(CC) $(SANITIZE) $(EXACT) $(WARN) -o $@ nbl_test.c nbl.c nbc.c -lm

check: check-normal check-halve check-lossy check-cli

check-normal: nbc_test
	./nbc_test

check-halve: nbc_test_halve
	./nbc_test_halve

check-lossy: nbl_test
	./nbl_test

check-cli: nbc
	./nbc_cli_test.sh ./nbc

clean:
	rm -f nbc nbc_test nbc_test_halve nbl_test

.PHONY: check check-normal check-halve check-lossy check-cli clean
