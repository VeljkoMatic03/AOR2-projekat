all: guest.img mini_hypervisor guest1.img guest2.img guest3.img guestread1.img guestread2.img

guest.img: guest.o
	ld -T guest.ld guest.o -o guest.img

guest2.img: guest.o
	ld -T guest.ld guest.o -o guest2.img

guest3.img: guest3.o
	ld -T guest.ld guest3.o -o guest3.img

guestread1.img: guestread1.o
	ld -T guestread1.ld guestread1.o -o guestread1.img

guestread2.img: guestread2.o
	ld -T guestread2.ld guestread2.o -o guestread2.img

guestread1.o: guestread1.c
	$(CC) -m64 -ffreestanding -fno-pic -c -o $@ $^

guestread2.o: guestread2.c
	$(CC) -m64 -ffreestanding -fno-pic -c -o $@ $^

guest.o: guest.c
	$(CC) -m64 -ffreestanding -fno-pic -c -o $@ $^

guest1.img: guest1.o
	ld -T guest1.ld guest1.o -o guest1.img

guest1.o: guest1.c
	$(CC) -m64 -ffreestanding -fno-pic -c -o $@ $^

guest3.o: guest3.c
	$(CC) -m64 -ffreestanding -fno-pic -c -o $@ $^

mini_hypervisor: mini_hypervisor.c
	gcc -lpthread mini_hypervisor.c -o mini_hypervisor

clean:
	rm -f guest.o guest.img mini_hypervisor guest1.o guest1.img guest2.o guest2.img guest3.o guest3.img guestread1.o guestread1.img guestread2.o guestread2.img