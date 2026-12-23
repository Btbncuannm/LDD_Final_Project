#!/bin/sh
# Tao mutant/sbpipe.c: bo mutex trong sbpipe_read() va noi rong cua so race.
set -e
cd "$(dirname "$0")"
mkdir -p mutant
awk '
/^#include <linux\/init.h>/ { print "#include <linux/delay.h>" }
/^static ssize_t sbpipe_read\(/  { r = 1 }
/^static ssize_t sbpipe_write\(/ { r = 0 }
r && /mutex_(un)?lock\(&dev->lock\);/ { sub(/mutex_(un)?lock\(&dev->lock\);/, ";") }
r && /dev->tail = \(dev->tail \+ n\)/ { print "            usleep_range(10, 20); /* MUTANT */" }
{ print }
' sbpipe.c > mutant/sbpipe.c
grep -q MUTANT mutant/sbpipe.c || { echo "khong chen duoc loi vao sbpipe.c" >&2; exit 1; }
echo 'obj-m := sbpipe.o' > mutant/Makefile
