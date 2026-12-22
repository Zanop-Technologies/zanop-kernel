# Sample Zanop Makefile: builds `prog` from two objects using the in-kernel
# linker. Put this (with prog.o and util.o) on the root filesystem and run
# `make`, then `run prog`.
CC = ld

prog: prog.o util.o
	ld -o prog prog.o util.o
