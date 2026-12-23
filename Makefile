# Build trong may ao Ubuntu 26.04 (kernel 7.0): chi can go "make"
KDIR ?= /lib/modules/$(shell uname -r)/build

obj-m += sbpipe.o sbpipe_nolock.o sbpipe_sleeplock.o
ccflags-y += -Wall

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
	gcc -O2 -Wall -static -pthread -o sbpipe_test sbpipe_test.c

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f sbpipe_test