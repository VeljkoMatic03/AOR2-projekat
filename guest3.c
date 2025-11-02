#include <stdint.h>
#include <string.h>
#include <stdlib.h>

static void outb(uint16_t port, uint8_t value) {
	asm("outb %0,%1" : /* empty */ : "a" (value), "Nd" (port) : "memory");
}

static void outl(uint16_t port, uint32_t value) {
	asm("outl %0,%1" : /* empty */ : "a" (value), "Nd" (port) : "memory");
}

static uint32_t inl(uint16_t port) {
    uint32_t ret;
    __asm__ volatile ("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

int open(uint8_t len, char *filename) {
    outb(0x0278, 'O');
    outb(0x0278, len);
    for(int i = 0; i < len; i++) {
        outb(0x0278, filename[i]);
    }
    int fd = (int) inl(0xE9);
    return fd;
}

int close(int fd) {
    outb(0x0278, 'C');
    outl(0x0278, fd);
    int retval = (int) inl(0xE9);
    return retval;
}

uint32_t write(int fd, char *buffer, uint8_t size) {
    outb(0x0278, 'W');
    outl(0x0278, fd);
    outb(0x0278, size);
    for(int i = 0; i < size; i++) {
        outb(0x0278, buffer[i]);
    }
    uint32_t retval = inl(0xE9);
    return retval;
}

uint32_t read(int fd, char *buffer, uint8_t size) {
    outb(0x0278, 'R');
    outl(0x0278, fd);
    outb(0x0278, size);
    uint32_t count = inl(0xE9);
    if(count == -1) return -1;
    for(int i = 0; i < count; i++) {
        char c = (char) inb(0x0278);
        buffer[i] = c;
    }
    return count;
}

void
__attribute__((noreturn))
__attribute__((section(".start")))
_start(void) {

	/*
		INSERT CODE BELOW THIS LINE
	*/
	const char *p;
	uint16_t port = 0x0278;

    char *filename = "flowers.txt\0";
    uint8_t len = 0;
    for(p = filename; *p; p++) len++;

	int fd = open(len, filename);

    for (p = "File descriptor: "; *p; ++p)
		outb(0xE9, *p);
    //outb(0xE9, fd + '0');

    int tmp = fd;
    int newone = 0;
    while(tmp) {
        newone *= 10;
        newone += tmp % 10;
        tmp /= 10;
    }
    while(newone) {
        outb(0xE9, (uint8_t)(newone % 10) + '0');
        newone /= 10;
    }

    char buffer[9];

    int retval = read(fd, buffer, 5);
    tmp = retval;
    newone = 0;
    while(tmp) {
        newone *= 10;
        newone += tmp % 10;
        tmp /= 10;
    }
    while(newone) {
        outb(0xE9, (uint8_t)(newone % 10) + '0');
        newone /= 10;
    }

    outb(0xE9, '\n');
    for(int i = 0; i < retval; i++) {
        outb(0xE9, buffer[i]);
    }

    
    retval = write(fd, "test", 4);

    tmp = retval;
    newone = 0;
    while(tmp) {
        newone *= 10;
        newone += tmp % 10;
        tmp /= 10;
    }
    while(newone) {
        outb(0xE9, (uint8_t)(newone % 10) + '0');
        newone /= 10;
    }

    outb(0xE9, '\n');

    //char buffer[5];

    retval = read(fd, buffer, 2);
    tmp = retval;
    newone = 0;
    while(tmp) {
        newone *= 10;
        newone += tmp % 10;
        tmp /= 10;
    }
    while(newone) {
        outb(0xE9, (uint8_t)(newone % 10) + '0');
        newone /= 10;
    }

    outb(0xE9, '\n');
    for(int i = 0; i < retval; i++) {
        outb(0xE9, buffer[i]);
    }

    //int retval = close(fd);

    //outb(0xE9, retval==0?'0':'X');

	/*
		INSERT CODE ABOVE THIS LINE
	*/

	for (;;)
		asm("hlt");
}
