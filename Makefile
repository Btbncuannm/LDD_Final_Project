ifneq ($(KERNELRELEASE),)
obj-m := sbpipe.o
else
KDIR    ?= /lib/modules/$(shell uname -r)/build
USERCC  := $(CROSS_COMPILE)gcc

all: module sbtest mutant
.PHONY: all module mutant clean

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules > build.log 2>&1 || { cat build.log; exit 1; }
	cat build.log

sbtest: sbtest.c
	$(USERCC) -O2 -Wall -Wextra -static -pthread -o $@ $< 2> sbtest-build.log || { cat sbtest-build.log; exit 1; }
	cat sbtest-build.log

# Ban driver co y bo lock trong read(), chi de chung minh bo test bat duoc loi
mutant: sbpipe.c make_mutant.sh
	sh make_mutant.sh
	$(MAKE) -C $(KDIR) M=$(CURDIR)/mutant modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -rf mutant results sbtest build.log sbtest-build.log
endif
