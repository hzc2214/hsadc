#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define SAMPLES_N 16000
#define BUF_BYTES 32768
struct shared_buf {
    volatile uint32_t write_count;
    uint16_t samples[SAMPLES_N];
};

/* 累计 CPU 时间（用户态 + 内核态），单位 ms */
static double cpu_ms(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec * 1000.0 + ru.ru_utime.tv_usec / 1000.0
         + ru.ru_stime.tv_sec * 1000.0 + ru.ru_stime.tv_usec / 1000.0;
}

/* 墙上时钟，单位 ms */
static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    int use_mmap = (argc > 1 && strcmp(argv[1], "mmap") == 0);
    int read_one = (argc > 1 && strcmp(argv[1], "read1") == 0);  /* 逐样本读 */

    int fd = open("/dev/hsadc", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }

    /* 两种方法都 mmap 一下：mmap 用于消费；read 方法仅借它读 write_count 作“生产总数”参照 */
    struct shared_buf *buf = mmap(NULL, BUF_BYTES, PROT_READ | PROT_WRITE,
                                  MAP_SHARED, fd, 0);
    if (buf == MAP_FAILED) { perror("mmap"); return 1; }

    const double run_ms = 3000.0;      /* 每种方法跑 3 秒 */
    long long got = 0;                 /* 消费到的样本数 */
    unsigned long long sum = 0;        /* 真去处理每个样本，防止被编译器优化掉 */
    uint32_t produced0 = buf->write_count;

    double c0 = cpu_ms();
    double t0 = now_ms();

    if (use_mmap) {
        uint32_t consumed = buf->write_count;
        while (now_ms() - t0 < run_ms) {
            uint32_t wc = buf->write_count;       /* 直接读共享内存，无系统调用 */
            while (consumed != wc) {
                sum += buf->samples[consumed % SAMPLES_N];
                consumed++;
                got++;
            }
            usleep(1000);   /* 批量轮询：每 1ms 醒一次，避免忙等空转 */
        }
    } else {
        uint16_t tmp[512];
        size_t bytes = read_one ? 2 : sizeof(tmp);  /* read1: 每次只读 1 个样本 */
        while (now_ms() - t0 < run_ms) {
            ssize_t n = read(fd, tmp, bytes);        /* 每次陷内核 + copy_to_user */
            if (n > 0) {
                int cnt = n / 2;
                for (int i = 0; i < cnt; i++)
                    sum += tmp[i];
                got += cnt;
            }
        }
    }

    double cpu = cpu_ms() - c0;
    double wall = now_ms() - t0;
    uint32_t produced = buf->write_count - produced0;
    double drop = produced ? 100.0 * ((double)produced - got) / produced : 0.0;

    printf("%-5s throughput=%.0f k/s  CPU=%.1f ms (%.1f%% of one core)  "
           "produced=%u got=%lld drop=%.2f%%  (sum=%llu)\n",
           use_mmap ? "MMAP" : (read_one ? "READ1" : "READ"),
           got / wall, cpu, 100.0 * cpu / wall,
           produced, got, drop, sum);

    munmap(buf, BUF_BYTES);
    close(fd);
    return 0;
}
