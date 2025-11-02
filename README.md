Simple hypervisor built in C using KVM API.

This is a student project for my Computer Architecture and Organization class.

This mini hypervisor can start multiple guest images in separate threads, and can manage a file system where files can be shared between guest images, but also created locally.
Guest images have 4 functions representing this simple API, which are designed to be similar to POSIX functions.

Guest and hypervisor communicate via a port, so the implementation of these functions in guest images is simple passing of arguments with hypervisor by port.
The logic of manipulating with files is all within hypervisor

./mini_hypervisor -m 4 -p 2 -g guest1.img guest2.img -f ./flowers.png

This is an example of running a hypervisor in terminal. -m argument is meant for memory size (2MB, 4MB or 8MB), -p is meant for page size (4KB or 2MB), -g is meant for guest images and -f is meant for shared files.
If file is not specified within -f argument it is not deemed as shared file. 

This repo also includes one example of a guest file, as well as Makefile I used.
