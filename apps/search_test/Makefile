scan = ../cell_scan/main
build/search.so: host.c main/search.c main/search.h main/fft.c $(scan)/pss.c $(scan)/sss.c $(scan)/cell_search.h
	mkdir -p build
	$(CC) -O3 -Wall -Wextra -fPIC -shared -I$(scan) $(filter %.c,$^) -lm -o $@

.PHONY: check
check: build/search.so
	$(CC) -O2 -Wall -Wextra -I$(scan) check.c $(scan)/synth.c $< -lm -o build/check
	./build/check
	$(CC) -O2 -Wall -Wextra -DLTE_REUSE_CAPTURE -I$(scan) check_snapshot.c main/search.c main/fft.c \
		$(scan)/pss.c $(scan)/sss.c $(scan)/synth.c -lm -o build/check_snapshot
	./build/check_snapshot
