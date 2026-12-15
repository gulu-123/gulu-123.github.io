---
title: "RK3568 摄像头复盘：从 C++ 队列到 V4L2，mmap 后为什么还要复制？"
slug: rk3568-v4l2-frame-queue
date: 2026-12-15
categories: ["Linux 内核"]
tags: ["RK3568", "V4L2", "C++17", "并发"]
summary: "跟着一帧图像，从条件变量、有界队列走到 DQBUF 和 QBUF。用一个 C++17 小实验和板端慢处理记录，解释为什么队列锁保护不了已经归还的像素。"
ShowToc: true
draft: false
---

在 [RK3568 摄像头项目]({{< relref "/projects/rk3568-camera-terminal" >}})里，我已经用 `mmap` 拿到了图像地址，为什么还要把像素复制到一个 `vector` 里？

我最初想把地址直接放进队列。假设第 100 帧在 2 号缓冲区里，采集线程把地址交给存储线程，随即用 `QBUF` 归还 2 号缓冲区。等存储线程开始读，设备可能已经在往里面写新图像。**地址没变，第 100 帧却可能已经不在了。**

回过头看，我把两个问题混在了一起。两个线程怎么安全地取走队里的元素？取走之后，谁能保证像素在处理结束前不被覆盖？先把一帧简化成一个整数，单独解决第一个问题。

## 1. 两个消费者都看到了最后一帧

队列里只剩下帧号 100。如果两个消费者都按下面的顺序取帧，会发生什么？

```cpp
if (!q.empty()) {
    int id = q.front();
    q.pop();
    process(id);
}
```

即使给每个队列操作分别加锁，也可能出现这样的顺序。

| 顺序 | 线程 A | 线程 B |
|---|---|---|
| 1 | 看到队列非空 | |
| 2 | | 也看到队列非空 |
| 3 | 取出并删除 100 | |
| 4 | | 对空队列调用 `front()` |

B 检查时没错，等它取值时，检查结果已经过期了。我把检查、取值和删除合并进同一个临界区。

```cpp
bool try_pop(int& id) {
    std::lock_guard<std::mutex> lock(mtx);
    if (q.empty()) return false;
    id = q.front();
    q.pop();
    return true;
}
```

所有访问者都要遵守同一把锁的规则。这里用 RAII 管理锁，`lock_guard` 构造时上锁，离开作用域时析构解锁，提前返回也一样。等 `try_pop` 成功返回，再在锁外调用 `process(id)`。

## 2. 没有图像时，谁应该睡眠？

假设相机以 30 FPS 采集，两帧平均间隔约 33 ms。如果处理只用 1 ms，消费者在剩下的时间里反复调用 `try_pop()`，只会不停地抢锁、检查空队列。我希望它能睡到有事可做。

```cpp
std::unique_lock<std::mutex> lock(mtx);
cv.wait(lock, [this] { return closed || !q.empty(); });
```

我把谓词读成一句话，**有帧可拿，或者队列关闭了，就继续往下走。**

- 生产者先到，队列已经有帧，消费者检查完就能继续。即使没赶上通知，数据也还在。
- 消费者先到，条件为假，`wait` 原子地释放锁并进入等待，生产者才能拿锁入队。
- 消费者醒来后先重新拿锁，再检查条件。哪怕刚才确实有帧，也可能已被另一个消费者取走。

这里用 `unique_lock`，因为等待期间需要解锁再加锁。`[this]` 让 Lambda 访问当前对象的成员。它不会延长对象寿命，所以销毁队列前还要等工作线程退出。

## 3. 队列满了丢哪帧，关闭后还取不取？

实时预览更关心新画面。队里有 1、2、3，放入 4 后淘汰 1。能丢的只有**还在排队**的帧，已经交给线程处理的那一帧不能拿回来覆盖。

关闭时停止接收新帧，唤醒所有消费者，把余下的帧处理完再退出。我容易写错的地方就在这里。

| 队列状态 | 仍开放 | 已关闭 |
|---|---|---|
| 空 | 等待 | 返回 false，退出 |
| 有帧 | 取一帧 | 继续取，直到排空 |

所以 `wait` 返回后，只要检查队列是否为空就够了。此时如果为空，谓词能成立的唯一原因就是 `closed` 为真。

### 用五个帧号复现两次淘汰

[下载完整的 queue.cpp](queue.cpp)。这个实验只需要 C++17，不依赖开发板。和项目里的 `FrameQueue::push` 一样，先插入再判断是否超出容量。这样即使插入时分配失败，也不会提前丢掉旧帧。

```cpp
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <queue>
#include <thread>

class FrameQueue {
    std::queue<int> q;
    std::mutex mtx;
    std::condition_variable cv;
    bool closed = false;

public:
    bool push(int id) {
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (closed) return false;
            q.push(id);
            if (q.size() > 3) q.pop();
        }
        cv.notify_one();
        return true;
    }

    bool pop(int& id) {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [this] { return closed || !q.empty(); });
        if (q.empty()) return false;
        id = q.front();
        q.pop();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mtx);
            closed = true;
        }
        cv.notify_all();
    }
};

int main() {
    FrameQueue frames;
    for (int i = 1; i <= 5; ++i) frames.push(i);
    std::thread consumer([&frames] {
        int id;
        while (frames.pop(id)) std::cout << id << '\n';
    });
    frames.close();
    consumer.join();
}
```

```bash
g++ -std=c++17 -pthread queue.cpp -o queue
./queue
```

本地用 MSYS2 的 g++ 16.1.0 编译运行，依次输出：

```text
3
4
5
```

这里故意先放五帧，再启动消费者。放入 4 时丢掉 1，放入 5 时丢掉 2。即使主线程先执行 `close()`，消费者也能取完后三帧。

复习时可以改两处。先把消费者启动移到生产循环之前，看看调度顺序怎样影响输出。再删掉生产循环，仅保留消费者和关闭操作，观察空队列能否退出。如果连 `close()` 也去掉，消费者会一直等，主线程也会卡在 `join()`。

## 4. 把帧号换成任务，谁在执行函数？

原来每次出队都运行 `process(id)`。如果有的任务要推理，有的要存储，可以把操作和参数一起交给工作线程。下面是我理解线程池时的推演，项目当前使用一个处理线程。

```cpp
int id = 100;
std::function<void()> task = [id] { process(id); };
id = 101;
task();  // process(100)
```

创建 Lambda 时，`[id]` 已经保存了 100。直到调用 `task()` 才执行函数体。用 `std::function<void()>` 统一调用方式，多个工作线程就能共用下面的取任务逻辑。

```cpp
for (;;) {
    std::function<void()> task;
    {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [this] { return closed || !tasks.empty(); });
        if (tasks.empty()) return;
        task = std::move(tasks.front());
        tasks.pop();
    }
    task();  // 在锁外执行
}
```

假设提交了 1000 个任务，4 个正在执行，还没有任务完成，另外 996 个只是排队的对象。把 `sleep_for(1s)` 写进 Lambda，睡眠的是执行它的工作线程。写进提交循环，才会让提交者每秒交一次任务。要是把 `task()` 放在锁内，一个慢任务就能让其他工作线程连下一个任务都取不到。

真正实现线程池时还要考虑任务异常、拒绝提交和关闭规则。预览可以丢旧帧，保存文件的任务就得另定策略。

## 5. 从帧号换成像素，内存花在哪里？

```cpp
std::vector<uint8_t> frame(5 * 1024 * 1024);
pool.submit([frame] { process(frame); });
```

这里假设一帧占 5 MiB，方便算账。积压 1000 份独立图像，光像素就约占 4.88 GiB。看 `sizeof(task)` 会漏掉它间接持有的动态内存。

| 捕获方式 | 任务拿到什么 | 代价或风险 |
|---|---|---|
| `[frame]` | 一份 vector 副本 | 深拷贝像素 |
| `[&frame]` | 原对象的引用 | 执行时局部对象可能已经销毁 |
| `[frame = std::move(frame)]` | 移入闭包的 vector | 原对象仍有效，不能假定还保留原像素 |
| `[p]`，p 是 shared_ptr | 同一份数据的共享所有权 | 并发修改仍需同步 |

移动可以少复制一次，共享可以让多个任务读同一帧。可如果积压的是一千张**不同**的图像呢？我还得限制等待的任务数，以及整个流程同时持有的像素缓冲区数。

## 6. 谁能归还 2 号缓冲区？

先考虑一个应用层缓冲池的设计。串行采集和处理可以反复使用一块内存。并行时，处理线程还在读上一帧，采集线程已经要写下一帧。假设预分配 10 块，每块 5 MiB，空闲队列只存编号。固定下来的是 50 MiB 的像素容量，进程还要承担队列、控制块等开销。

借出 2 号后，显示、推理和存储同时开始，分别花 10、50、100 ms。显示线程最先读完，但它不能替仍在读的另外两个线程归还编号。可以让这次借用的所有读者共享同一个控制块。

```cpp
// 示意：池已独占借出 id，像素已填好，state 由 shared_ptr 管理
auto* ptr = state->buffers[id].get();
std::shared_ptr<const Buffer> frame(
    ptr, [state, id](const Buffer*) noexcept {
        state->release(id);
    }
);
```

底层内存由池持有。最后一个强引用释放时，删除器把编号还给池。捕获 `state` 让池状态活到归还完成，`release` 要线程安全且不抛异常。各任务应复制同一个 `frame`，如果分别从裸指针构造智能指针，就会产生独立计数，可能重复归还。

这里还有个容易漏算的时间。任务排队时也持有引用，慢速存储队列即使只读，也可能占满整个池。

## 7. 回到 RK3568，复制发生在哪一步？

项目用 V4L2 multi-planar 接口采集单 plane NV12。初始化时用 `REQBUFS` 申请驱动缓冲区，`QUERYBUF` 查询映射信息，再用 `mmap` 建立映射。现在重新跟一次驱动的 2 号缓冲区。

| 操作 | 2 号缓冲区发生了什么 |
|---|---|
| `mmap` | 应用获得映射地址 |
| 首次 `QBUF` | 应用交给驱动采集，停止访问其中的像素 |
| `DQBUF` 返回 index 2 | 应用取回缓冲区，校验后读取有效像素 |
| 再次 `QBUF` | 驱动可以复用这块内存，映射地址不再保证对应刚才那一帧 |

这就是开头那个错误的原因。队列锁协调的是应用线程，设备在 `QBUF` 后可以重新写入。即使用原子计数记录还有多少读者，只要采集线程提前归还，读者手里的地址就不能保证图像内容。

在项目版本 `20a4127` 的 [CaptureSession::run](https://github.com/gulu-123/rk3568-camera-terminal/blob/20a41274a84706dcd5b0a4776e5eeea9c1c3c97a/capture_session.cpp#L249-L307) 中，正常路径可以简化成下面的伪代码，省略了 plane 校验和异常处理。

```cpp
auto buf = dequeue_and_validate();
Frame frame;
copy_pixels(frame, buf);
requeue_to_driver(buf);
queue.push(std::move(frame));
```

1. **映射后读取。** 采集线程用 `mapping->data()` 加上偏移找到有效像素。
2. **归还前复制。** `application_frame.pixels.assign(data, data + (used - offset))` 把这一帧保存到应用自己的内存。此后可以立即归还驱动缓冲区。
3. **归还后移动。** [FrameQueue::push 和 pop](https://github.com/gulu-123/rk3568-camera-terminal/blob/20a41274a84706dcd5b0a4776e5eeea9c1c3c97a/frame_queue.cpp#L11-L48) 移动应用帧，避免为进出队再深拷贝像素。处理线程可以稍后读取自己的那一份。

我愿意为这次复制付出的代价，换来的是**驱动不用等存储线程写完文件，就能继续使用 2 号缓冲区**。当前版本逐帧分配，应用队列容量为 3。上一节的固定缓冲池还没有实现。

## 8. 慢处理实验能说明什么？

[板端验收报告](https://github.com/gulu-123/rk3568-camera-terminal/blob/20a41274a84706dcd5b0a4776e5eeea9c1c3c97a/docs/test-report.md#L71)里，慢消费者每帧延时 100 ms。队列水位最高到 3，结束时没有待处理帧。

| 应用累计接收 | 已处理 | 主动淘汰 | 剩余 |
|---:|---:|---:|---:|
| 120 | 43 | 77 | 0 |

`120 = 43 + 77`，这次进入应用队列的每一帧都有了去向。要判断采集端有没有丢帧，还得单独查驱动错误帧和帧序号缺口。

下一轮我想保留像素复制，只把逐帧分配换成固定应用缓冲池。池耗尽时，预览可以舍弃本次输入并及时归还驱动缓冲区。如果拿着驱动缓冲区一直等空位，慢消费者又会拖住采集。

保持分辨率、帧率、队列容量和处理延时一致，比较三组指标。

- **驱动缓冲区持有时间**。从成功 `DQBUF` 到成功 `QBUF`，看 P99 和最大值。
- **开始处理时的帧龄**。用同一单调时钟记录 `DQBUF` 成功和开始处理的时刻，量出应用侧经过的时间。
- **过载代价**。分别记录处理帧数、队列淘汰数和缓冲池耗尽次数，区分入队后淘汰与入队前舍弃。

如果再尝试直接共享驱动缓冲区，就得把 `QBUF` 推迟到最后一个使用者结束，并在停流和解除映射前处理完尚未归还的借用。到那时，再用这些指标判断省下一次复制是否值得。

## 复习时只追踪一帧

每次看到入队、出队或归还，我会停下来问自己三个问题。

> 像素存在哪里？现在谁还在读？下一次写入最早能发生在什么时候？

对第 100 帧来说，`QBUF` 后驱动可以重写 2 号缓冲区，处理线程读的是 `Frame` 里的副本。能把这两块内存分别说清楚，整条采集路径就串起来了。

延伸阅读：[CS537 Locks]({{< relref "/notes/cs537-locks" >}}) · [V4L2 内存映射](https://docs.kernel.org/userspace-api/media/v4l/mmap.html) · [VIDIOC_QBUF 与 VIDIOC_DQBUF](https://docs.kernel.org/userspace-api/media/v4l/vidioc-qbuf.html)
