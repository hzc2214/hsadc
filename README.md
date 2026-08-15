# hsadc — 高速数据采集字符驱动 (Orange Pi Zero2W / 全志 H618)

Linux 字符设备驱动：hrtimer 定时采样 → 中断上下半部(tasklet) → kfifo 无锁环形缓冲 → mmap 零拷贝，
并用自研 bench 对比 read() 与 mmap 的 CPU / 吞吐 / 丢帧。

## 构建与运行
    make
    sudo insmod hsadc.ko sample_hz=1000
    sudo cat /dev/hsadc | od -A d -t u2 | head

## 性能(实测)
- 100kHz 逐样本交付：read 占单核 58% CPU，mmap 仅 1.2%
- 200 万样本/秒：read 丢帧约 37%，mmap 零丢帧
- 800 万样本/秒压测：read 打满单核，mmap 吞吐约 6 倍且几乎不丢
在 test 分支加的一行
