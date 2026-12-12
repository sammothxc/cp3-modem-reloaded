# Host-side unit tests (plain gcc, no Pico SDK).
CFLAGS = -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I../src
TESTS = test_uart8250 test_modem test_nat

all: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done

test_uart8250: test_uart8250.c ../src/uart8250.c ../src/uart8250.h ../src/ring.h
	$(CC) $(CFLAGS) -o $@ test_uart8250.c ../src/uart8250.c

test_modem: test_modem.c ../src/modem.c ../src/modem.h ../src/hal.h ../src/slip.c ../src/slip.h
	$(CC) $(CFLAGS) -o $@ test_modem.c ../src/modem.c ../src/slip.c

test_nat: test_nat.c ../src/nat.c ../src/nat.h ../src/slip.c ../src/slip.h
	$(CC) $(CFLAGS) -o $@ test_nat.c ../src/nat.c ../src/slip.c

clean:
	rm -f $(TESTS)
