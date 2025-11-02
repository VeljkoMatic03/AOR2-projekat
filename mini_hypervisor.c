#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <string.h>
#include <stdint.h>
#include <linux/kvm.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>

//struct representing a node of linked list of Guests(VMs)
struct GuestNode {
    char *name;
    struct GuestNode *next;
};

//struct representing a node of linked list of Files
struct FileNode {
    char *name;
    struct FileNode *next;
};

//wrapper struct meant to pass arguments to pthread_create
struct WrapperArgs {
    int memsize;
    int pagesize;
    char *guest;
    int id;
    struct FileNode *headFile;
};

//struct containing all relevant info for each pair of guest and file
//id is identificator of guest
//fd is initial file descriptor of a file, in case of a shared file it is fd that is assigned 
//when that file is opened in main function, in case of a private file it is fd that is 
//assigned when open() function is called from guest program
//realFD is the same as fd when the file is private, its only usage is when the
//hypervisor creates local copy of a shared file, hypervisor still references that file 
//by its original shared fd, but internally hypervisor uses readFD to manipulate that file
//written is a flag meant to signalize whether the file has been written to or not
//shared is a flag meant to signalize whether the file is shared or not
//name is simply a string containing the name of the file
//next and tail are pointers to next node and to tail node in linked list, respectively
//offset is offset within the file for each user
struct guestFileTableField {
    int id;
    int fd;
    int realFD;
    int written;
    int shared;
    char *name;
    struct guestFileTableField *next;
    struct guestFileTableField *tail;
    off_t offset;
};

//global table is realized as a linked list of linked lists, a matrix but dinamically allocated 
//each row is meant for each guest, while elements within the row represent files that guest uses
struct guestFileTableField **guestFileTable;

#define GUEST_START_ADDR 0x0000

// PDE bits
#define PDE64_PRESENT (1u << 0)
#define PDE64_RW (1u << 1)
#define PDE64_USER (1u << 2)
#define PDE64_PS (1u << 7)

// CR4 and CR0
#define CR0_PE (1u << 0)
#define CR0_PG (1u << 31)
#define CR4_PAE (1u << 5)

#define EFER_LME (1u << 8)
#define EFER_LMA (1u << 10)

struct vm {
	int kvm_fd;
	int vm_fd;
	int vcpu_fd;
	char *mem;
	size_t mem_size;
	struct kvm_run *run;
	int run_mmap_size;
};

pthread_mutex_t portLock = PTHREAD_MUTEX_INITIALIZER; //portlock

void append_char(char **s, char c) {
    int len = strlen(*s);
    len += 2;
    char *tmp = realloc(*s, sizeof(char) * len);
    if(!tmp) return;
    *s = tmp;
    (*s)[len - 2] = c;
    (*s)[len - 1] = '\0';
}

int open_file(char *filename, int access, int mode, int vID) {
    //if shared, pass the FD
    //else create new file in guest directory
    struct guestFileTableField *myHead = guestFileTable[vID];
    for(struct guestFileTableField *curr = myHead; curr; curr = curr->next) {
        if(!strcmp(curr->name, filename)) {
            if(curr->fd != -1) return curr->fd;
            if(curr->shared && !curr->written) {
                curr->fd = open(filename, access, mode);
                curr->realFD = curr->fd;
                return curr->fd;
            }
        }
    }

    char *dirname = malloc(sizeof(char) * strlen("./guest") + 1);
    strcpy(dirname, "./guest");
    dirname[strlen("./guest")] = '\0';

    char buf[32];
    sprintf(buf, "%d", vID);

    for (int i = 0; buf[i]; i++) {
        append_char(&dirname, buf[i]);
    }
    mkdir(dirname, 0755);
    append_char(&dirname, '/');
    for(int i = 0; filename[i]; i++) {
        append_char(&dirname, filename[i]);
    }

    int newfd = open(dirname, access, mode);

    struct guestFileTableField *newnode = malloc(sizeof(struct guestFileTableField));
    newnode->id = vID;
    newnode->fd = newfd;
    newnode->realFD = newfd;
    newnode->written = 0;
    newnode->shared = 0;
    newnode->name = malloc(sizeof(char) * strlen(filename) + 1);
    strcpy(newnode->name, filename);
    newnode->next = NULL;
    newnode->tail = newnode;
    newnode->offset = 0;
    if(!guestFileTable[vID]) guestFileTable[vID] = newnode;
    else {
        struct guestFileTableField *tailNode = guestFileTable[vID]->tail;
        tailNode->next = newnode;
        tailNode->tail = newnode;
        guestFileTable[vID]->tail = newnode;
    }

    return newfd;

}

int close_file(int fd, int vID) {
    //just setting fd field to -1
    struct guestFileTableField *myHead = guestFileTable[vID];
    for(struct guestFileTableField *curr = myHead; curr; curr = curr->next) {
        if(curr->fd == fd && curr->shared) {
            curr->fd = -1;
            return 0;
        }
        else if(curr->fd == fd && !curr->shared) {
            int retval = close(curr->fd);
            curr->fd = curr->realFD = -1;
            return retval;
        }
    }
    return -1;
}

uint32_t write_file(int fd, char *buffer, uint8_t size, int vID) {
    //option 1 - writting into shared file - a copy of said file is being created in guest directory
    //option 2 - writting into local(private) file - simple write into local file, file descriptor needs to exist
    struct guestFileTableField *myHead = guestFileTable[vID];
    for(struct guestFileTableField *curr = myHead; curr; curr = curr->next) {
        if(curr->fd == fd && curr->shared && !curr->written) {
            char *dirname = malloc(sizeof(char) * strlen("./guest") + 1);
            strcpy(dirname, "./guest");
            dirname[strlen("./guest")] = '\0';

            char buff[32];
            sprintf(buff, "%d", vID);

            strcat(dirname, buff);

            mkdir(dirname, 0755);
            strcat(dirname, "/");
            strcat(dirname, curr->name);

            int newfd = open(dirname, O_RDWR | O_CREAT, 0644);
            int off = curr->offset;
            int nread = 0;
            char buf[4096];
            while ((nread = read(curr->fd, buf, sizeof(buf))) > 0) {
                char *out_ptr = buf;
                ssize_t nwritten;
                do {
                    nwritten = write(newfd, out_ptr, nread);
                    if (nwritten >= 0) {
                        nread -= nwritten;
                        out_ptr += nwritten;
                    } else if (errno != EINTR) {
                        perror("write");
                        close(curr->fd);
                        close(newfd);
                        return -1;
                    }
                } while (nread > 0);
            }
            curr->realFD = newfd;
            curr->written = 1;

            int retval = write(curr->realFD, buffer, size);

            lseek(curr->fd, off, SEEK_SET); //remembering where we left off in a shared file
            curr->offset = lseek(curr->realFD, 0, SEEK_CUR);
            return retval;
        }
        else if ((curr->fd == fd && !curr->shared) || (curr->fd == fd && curr->shared && curr->written)) {
            lseek(curr->realFD, curr->offset, SEEK_SET);
            int retval = write(curr->realFD, buffer, size);
            curr->offset += retval;
            return retval;
        }
    }
}

uint32_t read_file(int fd, char *buffer, uint8_t size, int vID) {
    struct guestFileTableField *myHead = guestFileTable[vID];
    for(struct guestFileTableField *curr = myHead; curr; curr = curr->next) {
        if(curr->fd == fd) {
            lseek(curr->realFD, curr->offset, SEEK_SET);
            int count = read(curr->realFD, buffer, size);
            curr->offset += count;
            return count;
        }
    }
    return -1;
}

int vm_init(struct vm *v, size_t mem_size)
{
	struct kvm_userspace_memory_region region;	

	memset(v, 0, sizeof(*v));
	v->kvm_fd = v->vm_fd = v->vcpu_fd = -1;
	v->mem = MAP_FAILED;
	v->run = MAP_FAILED;
	v->run_mmap_size = 0;
	v->mem_size = mem_size;

	v->kvm_fd = open("/dev/kvm", O_RDWR);
	if (v->kvm_fd < 0) {
		perror("open /dev/kvm");
		return -1;
	}

    int api = ioctl(v->kvm_fd, KVM_GET_API_VERSION, 0);
    if (api != KVM_API_VERSION) {
        printf("KVM API mismatch: kernel=%d headers=%d\n", api, KVM_API_VERSION);
        return -1;
    }

	v->vm_fd = ioctl(v->kvm_fd, KVM_CREATE_VM, 0);
	if (v->vm_fd < 0) {
		perror("KVM_CREATE_VM");
		return -1;
	}

	v->mem = mmap(NULL, mem_size, PROT_READ | PROT_WRITE,
		   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (v->mem == MAP_FAILED) {
		perror("mmap mem");
		return -1;
	}

	region.slot = 0;
	region.flags = 0;
	region.guest_phys_addr = 0;
	region.memory_size = v->mem_size;
	region.userspace_addr = (uintptr_t)v->mem;
    if (ioctl(v->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0) {
		perror("KVM_SET_USER_MEMORY_REGION");
        return -1;
	}

	v->vcpu_fd = ioctl(v->vm_fd, KVM_CREATE_VCPU, 0);
    if (v->vcpu_fd < 0) {
		perror("KVM_CREATE_VCPU");
        return -1;
	}

	v->run_mmap_size = ioctl(v->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    if (v->run_mmap_size <= 0) {
		perror("KVM_GET_VCPU_MMAP_SIZE");
		return -1;
	}

	v->run = mmap(NULL, v->run_mmap_size, PROT_READ | PROT_WRITE,
			     MAP_SHARED, v->vcpu_fd, 0);
	if (v->run == MAP_FAILED) {
		perror("mmap kvm_run");
		return -1;
	}

	return 0;
}

void vm_destroy(struct vm *v) {
	if (v->run && v->run != MAP_FAILED) {
		munmap(v->run, (size_t)v->run_mmap_size);
		v->run = MAP_FAILED;
	}

	if(v->mem && v->mem != MAP_FAILED) {
		munmap(v->mem, v->mem_size);
		v->mem = MAP_FAILED;
	}

	if (v->vcpu_fd >= 0) {
		close(v->vcpu_fd);
		v->vcpu_fd = -1;
	}

	if (v->vm_fd >= 0) {
		close(v->vm_fd);
		v->vm_fd = -1;
	}

	if (v->kvm_fd >= 0) {
		close(v->kvm_fd);
		v->kvm_fd = -1;
	}
}

static void setup_segments_64(struct kvm_sregs *sregs)
{
	// .selector = 0x8,
	struct kvm_segment code = {
		.base = 0,
		.limit = 0xffffffff,
		.present = 1, // Prisutan ili učitan u memoriji
		.type = 11, // Code: execute, read, accessed
		.dpl = 0, // Descriptor Privilage Level: 0 (0, 1, 2, 3)
		.db = 0, // Default size - ima vrednost 0 u long modu
		.s = 1, // Code/data tip segmenta
		.l = 1, // Long mode - 1
		.g = 1, // 4KB granularnost
	};
	struct kvm_segment data = code;
	data.type = 3; // Data: read, write, accessed
	data.l = 0;
	// data.selector = 0x10; // Data segment selector

	sregs->cs = code;
	sregs->ds = sregs->es = sregs->fs = sregs->gs = sregs->ss = data;
}


static void setup_long_mode(struct vm *v, struct kvm_sregs *sregs, int pagesize)
{
	// Postavljanje 4 niva ugnjezdavanja. Setting 4 levels of nested page table pointers
    // Each table has 512 entries, and each entry is 8B in size.
    // Each page table is 4KB in size.
	uint64_t page = 0;
	uint64_t pml4_addr = 0x1000; // Adrese su proizvoljne.
	uint64_t *pml4 = (void *)(v->mem + pml4_addr);

	uint64_t pdpt_addr = 0x2000;
	uint64_t *pdpt = (void *)(v->mem + pdpt_addr);

	uint64_t pd_addr = 0x3000;
	uint64_t *pd = (void *)(v->mem + pd_addr);

	uint64_t pt_addr = 0x4000;
	uint64_t *pt = (void *)(v->mem + pt_addr);

	pml4[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pdpt_addr;
	pdpt[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pd_addr;
    // 2MB page size
    if(pagesize == 2) {
        // for 2MB size of physical memory
        int guest_start = 0x0000;
        pd[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | PDE64_PS | guest_start;
        // for 4MB size of physical memory
        if(v->mem_size >= 4 * 1024 * 1024) {
            pd[1] = PDE64_PRESENT | PDE64_RW | PDE64_USER | PDE64_PS | (guest_start + 0x200000);
        }
        // for 8MB size of physical memory
        if(v->mem_size == 8 * 1024 * 1024) {
            pd[2] = PDE64_PRESENT | PDE64_RW | PDE64_USER | PDE64_PS | (guest_start + 0x400000);
            pd[3] = PDE64_PRESENT | PDE64_RW | PDE64_USER | PDE64_PS | (guest_start + 0x600000);
        }
    }
	
	// 4KB page size
    else {
        int guest_start = 0x0000;
        pd[0] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pt_addr;
        // PC is mapped to this page
        pt[0] = 0x0000 | PDE64_PRESENT | PDE64_RW | PDE64_USER;
        
        // for 2MB size of physical memory
        page = guest_start + 0x1000;
        for(int i = 1; i < 511; i++) {
	        pt[i] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER;
	        page += 0x1000;
	    }

        // for 4MB size of physical memory
        if(v->mem_size >= 4 * 1024 * 1024) {
            uint64_t pt_addr1 = 0x5000;
            uint64_t *pt1 = (void *)(v->mem + pt_addr1);
            pd[1] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pt_addr1;
            for(int i = 1; i < 512; i++) {
                pt1[i] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER;
                page += 0x1000;
	        }
        }

        // for 8MB size of physical memory
        if(v->mem_size == 8 * 1024 * 1024) {
            uint64_t pt_addr2 = 0x6000;
            uint64_t *pt2 = (void *)(v->mem + pt_addr2);
            uint64_t pt_addr3 = 0x7000;
            uint64_t *pt3 = (void *)(v->mem + pt_addr3);
            pd[2] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pt_addr2;
            pd[3] = PDE64_PRESENT | PDE64_RW | PDE64_USER | pt_addr3;
            for(int i = 1; i < 512; i++) {
                pt2[i] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER;
                page += 0x1000;
	        }
            for(int i = 1; i < 512; i++) {
                pt3[i] = page | PDE64_PRESENT | PDE64_RW | PDE64_USER;
                page += 0x1000;
	        }
        }
    }
	

    // Registar koji ukazuje na PML4 tabelu stranica. Odavde kreće mapiranje VA u PA.
    // register pointing to PML4 page table, here is where VA to PA mapping starts
	sregs->cr3  = pml4_addr; 
	sregs->cr4  = CR4_PAE; // "Physical Address Extension" must be 1 in long mode
	sregs->cr0  = CR0_PE | CR0_PG; // Setting "Protected Mode" and "Paging" 
	sregs->efer = EFER_LME | EFER_LMA; // Setting  "Long Mode Active" and "Long Mode Enable"

    // Initialization of segments for 64-bit mode
	setup_segments_64(sregs);
}

int load_guest_image(struct vm *v, const char *image_path, uint64_t load_addr) {
	FILE *f = fopen(image_path, "rb");
	if (!f) {
		perror("Failed to open guest image");
		return -1;
	}

	if (fseek(f, 0, SEEK_END) < 0) {
		perror("Failed to seek to end of guest image");
		fclose(f);
		return -1;
	}

	long fsz = ftell(f);
	if (fsz < 0) {
		perror("Failed to get size of guest image");
		fclose(f);
		return -1;
	}
	rewind(f);

	if((uint64_t)fsz > v->mem_size - load_addr) {
		printf("Guest image is too large for the VM memory\n");
		fclose(f);
		return -1;
	}

	if (fread((uint8_t*)v->mem + load_addr, 1, (size_t)fsz, f) != (size_t)fsz) {
		perror("Failed to read guest image");
		fclose(f);
		return -1;
	}
	fclose(f);

	return 0;
}

// setting up each VM
int run(int memsize, int pagesize, char *guest, int id, struct FileNode *headFile)
{
	struct vm v;
	struct kvm_sregs sregs;
	struct kvm_regs regs;
	int stop = 0;
	int ret = 0;
	FILE* img;

	if (vm_init(&v, memsize)) {
		printf("Failed to init the VM\n");
		return 1;
	}

	if (ioctl(v.vcpu_fd, KVM_GET_SREGS, &sregs) < 0) {
		perror("KVM_GET_SREGS");
		vm_destroy(&v);
		return 1;
	}

	setup_long_mode(&v, &sregs, pagesize);

    if (ioctl(v.vcpu_fd, KVM_SET_SREGS, &sregs) < 0) {
		perror("KVM_SET_SREGS");
		vm_destroy(&v);
		return 1;
	}

	if (load_guest_image(&v, guest, 0x0) < 0) {
		printf("Failed to load guest image\n");
		vm_destroy(&v);
		return 1;
	}

	memset(&regs, 0, sizeof(regs));
	regs.rflags = 0x2;
	
	regs.rip = 0x0000;
	regs.rsp = memsize;

	if (ioctl(v.vcpu_fd, KVM_SET_REGS, &regs) < 0) {
		perror("KVM_SET_REGS");
		return 1;
	}

    int locked = 0;
    char *opcode;
	while(stop == 0) {
		ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
		if (ret == -1) {
			printf("KVM_RUN failed\n");
			vm_destroy(&v);
			return 1;
		}
        
		switch (v.run->exit_reason) {
			case KVM_EXIT_IO:
                pthread_mutex_lock(&portLock);
				if (v.run->io.direction == KVM_EXIT_IO_OUT && v.run->io.port == 0xE9) {
					char *p = (char *)v.run;
					printf("%c", *(p + v.run->io.data_offset));
				}

                else if(v.run->io.direction == KVM_EXIT_IO_OUT && v.run->io.port == 0x278) {
                    locked = 1;
                    opcode = (char*) v.run;
                    opcode = opcode + v.run->io.data_offset;
                    // protocol for opening a file
                    if(*opcode == 'O') {
                        printf("Open\n");
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        uint8_t *length;
                        length = (uint8_t*) v.run;
                        length = length + v.run->io.data_offset;
                        int end = *length;
                        int endfinal = end;
                        char *filename = malloc(sizeof(char) * (endfinal) + 1);
                        for(int i = 0; i < endfinal; i++) {
                            ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                            if (ret == -1) {
                                printf("KVM_RUN failed\n");
                                vm_destroy(&v);
                                return 1;
                            }
                            char *c = (char*) v.run;
                            c = c + v.run->io.data_offset;
                            filename[i] = (*c);
                        }
                        filename[endfinal] = '\0';
                        for(int i = 0; i < endfinal; i++) {
                            printf("%c", filename[i]);
                        }
                        printf("\n");
                        int fd = open_file(filename, O_RDWR | O_CREAT, 0644, id);
                        if(fd == -1) perror("FD == -1\n");
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        void *dataptr = (char*)v.run + v.run->io.data_offset;
                        *(uint32_t*)dataptr = (uint32_t)fd;
                    }
                    //protocol for closing a file
                    else if(*opcode == 'C') {
                        printf("Close\n");
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        char *fdp = (char*) v.run;
                        fdp = fdp + v.run->io.data_offset;
                        int fd = *((int*)fdp);
                        int retval = close_file(fd, id);
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        void *dataptr = (char*)v.run + v.run->io.data_offset;
                        *(uint32_t*)dataptr = (uint32_t)retval;
                    }
                    //protocol for writting into a file
                    else if(*opcode == 'W') {
                        printf("Write\n");
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        char *fdp = (char*) v.run;
                        fdp = fdp + v.run->io.data_offset;
                        int fd = *((int*)fdp);
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        uint8_t *sizep = (uint8_t*) v.run;
                        sizep = sizep + v.run->io.data_offset;
                        uint8_t size = *sizep;

                        char *buffer = malloc(sizeof(char) * size + 1);
                        for(int i = 0; i < size; i++) {
                            ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                            if (ret == -1) {
                                printf("KVM_RUN failed\n");
                                vm_destroy(&v);
                                return 1;
                            }
                            char *c = (char*) v.run;
                            c = c + v.run->io.data_offset;
                            buffer[i] = (*c);
                        }
                        int retval = write_file(fd, buffer, size, id);
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        void *dataptr = (char*)v.run + v.run->io.data_offset;
                        *(uint32_t*)dataptr = (uint32_t)retval;
                    }
                    //protocol for reading from a file
                    else if(*opcode == 'R') {
                        printf("Read\n");
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        char *fdp = (char*) v.run;
                        fdp = fdp + v.run->io.data_offset;
                        int fd = *((int*)fdp);
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        uint8_t *sizep = (uint8_t*) v.run;
                        sizep = sizep + v.run->io.data_offset;
                        uint8_t size = *sizep;

                        char *buffer = malloc(sizeof(char) * size + 1);
                        int count = read_file(fd, buffer, size, id);
                        ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                        if (ret == -1) {
                            printf("KVM_RUN failed\n");
                            vm_destroy(&v);
                            return 1;
		                }
                        void *dataptr = (char*)v.run + v.run->io.data_offset;
                        *(uint32_t*)dataptr = (uint32_t)count;

                        if(count != -1) {
                            for(int i = 0; i < count; i++) {
                                ret = ioctl(v.vcpu_fd, KVM_RUN, 0);
                                if (ret == -1) {
                                    printf("KVM_RUN failed\n");
                                    vm_destroy(&v);
                                    return 1;
                                }
                                char c = buffer[i];
                                dataptr = (char*)v.run + v.run->io.data_offset;
                                *((char*)dataptr) = c;
                            }
                        }
                    }
                    locked = 0;
                }
                pthread_mutex_unlock(&portLock);
                continue;
			case KVM_EXIT_HLT:
				printf("KVM_EXIT_HLT %d\n", id);
				stop = 1;
				break;
			case KVM_EXIT_SHUTDOWN:
				printf("Shutdown\n");
				stop = 1;
				break;
			default:
				printf("Default - exit reason: %d\n", v.run->exit_reason);
				break;
    	}
  	}
	vm_destroy(&v);
}

// wrapper function for pthread_create()
void* wrapper(void *args) {
    struct WrapperArgs *wrapped = (struct WrapperArgs*)args;
    int memsize = wrapped->memsize;
    int pagesize = wrapped->pagesize;
    char *guest = malloc(sizeof(char) * strlen(wrapped->guest) + 1);
    strcpy(guest, wrapped->guest);
    int *retval = malloc(sizeof(int));
    *retval = run(memsize, pagesize, guest, wrapped->id, wrapped->headFile);
    return retval;
}

int main(int argc, char *argv[])
{
    int memsize;
    int pagesize;

    if(argc < 7) {
        printf("Either memory size, page size or guest.img isn't specified.\n");
        return 1;
    }

    if(strcmp(argv[1], "--memory") && strcmp(argv[1], "-m")) {
        printf("Memory size missing.\n");
        return 1;
    }
    memsize = (int)(argv[2][0] - '0');
    memsize = memsize * 1024 * 1024;

    if(strcmp(argv[3], "--page") && strcmp(argv[3], "-p")) {
        printf("Page size missing.\n");
        return 1;
    }
    pagesize = (int) (argv[4][0] - '0');

    if(strcmp(argv[5], "--guest") && strcmp(argv[5], "-g")) {
        printf("Guest.img is missing.\n");
        return 0;
    }

    int guestNumber = 0;

    struct GuestNode *head = malloc(sizeof(struct GuestNode));
    head->next = NULL;
    struct GuestNode *current = head;
    int i = 6;
    for(i = 6; i < argc; i++) {
        if(!strcmp(argv[i], "--file") || !strcmp(argv[i], "-f")) {
            break;
        }
        current->name = malloc(sizeof(char) * strlen(argv[i]) + 1);
        strcpy(current->name, argv[i]);
        struct GuestNode *newnode = malloc(sizeof(struct GuestNode));
        newnode->next = NULL;
        current->next = newnode;
        current = newnode;
        guestNumber++;
    }

    if(i == argc) {
        printf("No file input.\n");
        for(struct GuestNode *curr = head, *next = NULL; curr;) {
            next = curr->next;
            free(curr);
            curr = next;
        }
        return 1;
    }

    i++; //ili je i==argc ili je iz prethodne petlje izaslo jer je argv[i]=="-f"

    if(i == argc) {
        printf("No files detected.\n");
        for(struct GuestNode *curr = head, *next = NULL; curr;) {
            next = curr->next;
            free(curr);
            curr = next;
        }
        return 1;
    }

    int fileNumber = 0;
    struct FileNode *headFile = malloc(sizeof(struct FileNode));
    headFile->next = NULL;
    struct FileNode *currentFile = headFile;
    for(i; i < argc; i++) {
        currentFile->name = malloc(sizeof(char) * strlen(argv[i]) + 1);
        strcpy(currentFile->name, argv[i]);
        struct FileNode *newnode = malloc(sizeof(struct FileNode));
        newnode->next = NULL;
        currentFile->next = newnode;
        currentFile = newnode;
        fileNumber++;
    }

    printf("Memsize: %d | Pagesize: %d\n", memsize, pagesize);
    for(struct GuestNode *curr = head; curr; curr = curr->next) {
        printf("%s ", curr->name);
    }
    printf("\n");
    for(struct FileNode *curr = headFile; curr; curr = curr->next) {
        printf("%s ", curr->name);
    }
    printf("\n");

    void **retvals = malloc(sizeof(void*) * guestNumber);
    pthread_t *threadIDs = malloc(sizeof(pthread_t) * guestNumber);
    struct GuestNode *currIter = head;
    struct FileNode *currIterFile = headFile;
    guestFileTable = malloc(sizeof(struct guestFileTableField*) * guestNumber);
    for(int j = 0; j < guestNumber; j++) guestFileTable[j] = NULL;
    // creating a global structure linking each guest to each shared file
    for(currIterFile; currIterFile->name != NULL; currIterFile = currIterFile->next) {
        int fd = open(currIterFile->name, O_RDWR);
        for(int j = 0; j < guestNumber; j++) {
            struct guestFileTableField *newnode = malloc(sizeof(struct guestFileTableField));
            newnode->id = j;
            newnode->fd = fd;
            newnode->realFD = newnode->fd;
            newnode->written = 0;
            newnode->shared = 1;
            newnode->name = malloc(sizeof(char) * strlen(currIterFile->name) + 1);
            strcpy(newnode->name, currIterFile->name);
            newnode->next = NULL;
            newnode->tail = newnode;
            newnode->offset = 0;
            if(!guestFileTable[j]) guestFileTable[j] = newnode;
            else {
                struct guestFileTableField *tailNode = guestFileTable[j]->tail;
                tailNode->next = newnode;
                tailNode->tail = newnode;
                guestFileTable[j]->tail = newnode;
            }
        }
    }
    for(int j = 0; j < guestNumber; j++) {
        for(struct guestFileTableField* curr = guestFileTable[j]; curr; curr = curr->next) {
            printf("id: %d, name: %s, fd:%d ", curr->id, curr->name, curr->fd);
        }
        printf("\n");
    }
    // starting each thread
    for(int j = 0; j < guestNumber; j++) {
        struct WrapperArgs *args = malloc(sizeof(struct WrapperArgs));
        args->guest = malloc(sizeof(char) * strlen(currIter->name) + 1);
        strcpy(args->guest, currIter->name);
        currIter = currIter->next;
        args->memsize = memsize;
        args->pagesize = pagesize;
        args->id = j;
        args->headFile = headFile;
        pthread_create(threadIDs+j, NULL, wrapper, args);
    }
    //waiting for each thread to end
    for(int j = 0; j < guestNumber; j++) {
        pthread_join(threadIDs[j], retvals + j);
    }

}
