#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define SAMPLES_N 16000
#define BUF_BYTES 32768
struct shared_buf {
    volatile uint32_t write_count;
    uint16_t samples[SAMPLES_N];
};

int main(void)
{
    int fd = open("/dev/hsadc", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }

    struct shared_buf *buf = mmap(NULL, BUF_BYTES, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, fd, 0);
    if (buf == MAP_FAILED) { perror("mmap"); return 1; }

    uint32_t last = buf->write_count;
    for (int i = 0; i < 10; i++) {
        usleep(100000);
        uint32_t now = buf->write_count;
        printf("write_count=%u  (+%u samples)  latest=%u\n",
               now, now - last, buf->samples[(now - 1) % SAMPLES_N]);
        last = now;
    }
    munmap(buf, BUF_BYTES);
    close(fd);
    return 0;
}
