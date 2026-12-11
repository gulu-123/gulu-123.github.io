---
title: "CS414 Lecture 8：内存管理与智能指针"
slug: cs414-memory-lec-8
date: 2026-12-11
categories: ["操作系统"]
tags: ["CS414", "C++", "内存管理"]
summary: "从栈上的「遥控器」理解 RAII，再区分独占、共享和借用，串起多态容器与 Linux 内存排查工具。"
description: "CS414 Modern C++ Lecture 8 · 内存管理与智能指针"
draft: false
---

## 一、底层视角：栈（Stack）与堆（Heap）的分工

物理内存条本身没有「堆」和「栈」的标记。在常见 OS 和 ABI 下，它们是**进程虚拟地址空间**中服务于不同存储需求的区域。

| 维度 | 栈（Stack） | 堆（Heap） |
| --- | --- | --- |
| 管理者 | 编译器按 ABI 管理栈帧，x86-64 常用栈指针 `rsp` | 程序经分配器申请存储，分配器按需向 OS 取内存 |
| 分配与释放 | 调整栈指针通常很便宜。对象的构造和析构另算 | 可能需要查找空闲空间、同步，或通过 `brk` / `mmap` 取得更多存储 |
| 容量与限制 | 线程栈各有大小限制，具体取决于系统和配置 | 可在运行时决定分配大小，仍受内存、地址空间等限制 |
| 生命周期 | 放在栈上的自动局部对象随作用域退出而销毁 | 动态对象可以活过创建它的函数，由所有者负责结束其生命周期 |

**RAII 可以记成用栈上的「遥控器」托管堆上的「大实体」。** 把 `std::vector` 或 `std::unique_ptr` 放在局部作用域里，正常退出或异常栈展开时会调用析构函数，由它释放自己持有的资源。RAII 也适用于作为其他对象成员的资源管理器。

## 二、裸指针的痛点与内存泄漏

裸指针 `T*` 通常只保存一个地址，**类型本身不包含所有权信息**。手动管理 `new` / `delete` 时，容易遇到三类问题：**内存泄漏**（没人释放）、**Double Free**（释放两次）和**悬垂指针 / Use-After-Free**（释放后继续用）。

进程退出时，OS 会回收进程的普通私有内存。常驻进程（如机器人控制节点、中间件和守护进程）更需要关注持续泄漏，因为内存会在运行中累积，最终可能出现分配失败或触发 OOM 处理。

- **忘删、覆盖指针、提前返回或异常跳过释放**。优先用 `std::make_unique`、`std::make_shared` 或标准容器接管生命周期。
- **把 `new[]` 和普通 `delete` 混用**。释放方式须与分配方式匹配。对于动态数组，优先考虑 `std::vector`。
- **通过基类指针销毁派生对象**。接口若允许这么销毁，应提供公开的虚析构，例如 `virtual ~Base() = default;`。普通 `delete` 经无虚析构的基类指针销毁派生对象会产生 UB。 [Lecture 7 的虚析构笔记](../cs414-ood-lec-7/)
- **`shared_ptr` 循环引用**。对象互相强持有，计数就可能一直降不到零。把其中的非拥有关系改成 `std::weak_ptr`。

## 三、现代 C++ 的三类智能指针（`<memory>`）

智能指针把**所有权契约**写进了类型。`unique_ptr`、`shared_ptr` 可以用 `*` 和 `->` 访问对象。`weak_ptr` 观察共享对象，需要先用 `lock()` 得到可用的 `shared_ptr`。

| 智能指针 | 所有权模型 | 常见 64 位实现的大小 | 工程用法 |
| --- | --- | --- | --- |
| `std::unique_ptr` | **独占**，禁拷贝，可移动 | 默认删除器下通常 8 字节 | **默认首选**，也可以用自定义删除器托管 C 资源 |
| `std::shared_ptr` | **共享**，可拷贝 | 通常 16 字节 | 常见布局保存对象指针和控制块指针，最后一个强所有者离开时销毁对象 |
| `std::weak_ptr` | **非拥有观察者** | 通常 16 字节 | 与控制块关联，能打破循环引用，也能让异步回调在使用前检查对象是否仍存活 |

这些是典型实现大小。带状态的自定义删除器可能让 `unique_ptr` 变大。`unique_ptr` 无需共享计数控制块。不同 `shared_ptr` 实例可以并发管理同一控制块，但对**同一个指针实例**的并发修改、对**被指向对象**的并发修改，仍各自需要同步。

**两个关键工程细节**。

1. **优先用 `make_unique` / `make_shared`**。让创建和接管资源一步完成。`make_shared` 通常把对象和控制块合并为一次分配。对象在强引用归零时已经析构，但如果还有弱引用，合并分配的存储可能要等控制块一起释放。 [C++ 草案：make_shared](https://eel.is/c++draft/util.smartptr.shared.create)
2. **`unique_ptr` 转 `shared_ptr`**。用 `std::move` 交出独占权，成功后源指针为空。

```cpp
std::unique_ptr<int> u_ptr = std::make_unique<int>(42);
std::shared_ptr<int> s_ptr = std::move(u_ptr);  // u_ptr 变为 nullptr
```

异步观察时，可以写 `if (auto p = weak.lock()) { /* 使用 p */ }`。成功得到的 `p` 在自己的作用域内保住对象，过期则得到空指针。 [C++ 草案：weak_ptr::lock](https://eel.is/c++draft/util.smartptr.weak.obs)

## 四、智能指针 + 运行时多态（衔接 Lecture 7）

沿用上一讲的 `Rectangle` 和 `Square`。基类提供虚析构和虚函数 `Print()`，派生类重写打印行为。

```cpp
std::vector<std::unique_ptr<Rectangle>> shapes;
shapes.emplace_back(std::make_unique<Rectangle>(10, 15));
shapes.emplace_back(std::make_unique<Square>(10));  // 临时 unique_ptr 移动并向上转型

for (const auto& shape : shapes) {  // 用引用遍历，避免尝试复制 unique_ptr
    shape->Print();                 // 动态派发
}
```

**底层机制速记**。Overloading 是在编译期从候选中选签名，Overriding 是派生类对虚函数的覆盖。常见虚派发会走 `读 vptr → 查 vtable → 间接跳转`。常见 ABI 在编译、链接时生成虚表，构造过程中设置对象里的虚表指针。表的位置、指针的数量和偏移要看具体布局。 [Lecture 7：vptr、vtable 与多态](../cs414-ood-lec-7/)

**本地验证（GCC 16.1，C++17）**。给片段补齐类定义后，多态容器依次打印 `Rectangle 10x15` 和 `Square 10x10`。所有权示例也验证了转移后源指针为空，以及最后一个强引用释放后 `weak_ptr::lock()` 返回空指针。

## 五、经典避坑指南 & 工程排查工具

### 1. 两个所有权陷阱

- **托管栈内存**。对局部变量 `int a = 42;`，`&a` 可以借用。把它交给使用默认删除器的智能指针，则会让后者尝试 `delete` 一个本不该由它释放的地址，属于 UB。
- **双控制块 / Double Free**。用同一个裸地址分别构造两个独立的 `shared_ptr`，会产生各自独立的控制块。两边都以为自己要负责释放。共享所有权时应复制原来的 `shared_ptr`。**`get()` 只交出借用地址**，别拿它手动 `delete`，也别用它创建另一个独立所有者。

### 2. 现代 C++ 传参规范

| 意图 | 形参 |
| --- | --- |
| 只读或修改对象，借用期间由调用方保证存活 | `const T&`、`T&`，允许为空时可用 `T*` 或 `const T*` |
| 转移独占权 | `void f(std::unique_ptr<T> p)`，传已有所有者时通常显式 `std::move` |
| 共享所有权 | `void f(std::shared_ptr<T> p)`，函数也持有一份所有权 |

### 3. Linux 内存问题排查双雄

- **AddressSanitizer（ASan）和 LeakSanitizer（LSan）**。适合开发和 CI 中检查自己程序的内存访问和泄漏问题。在支持的 Linux 环境中，ASan 可以同时提供泄漏检查。具体支持和开销看平台、配置和负载。 [GCC 插桩选项](https://gcc.gnu.org/onlinedocs/gcc/Instrumentation-Options.html)

  ```bash
  g++ -std=c++17 -fsanitize=address -g main.cpp -o app && ./app
  ```

- **Valgrind（Memcheck）**。可以用已有的兼容构建产物检查非法访问、释放错误和泄漏。带调试符号时定位更方便，运行开销也要按程序衡量。 [Valgrind Memcheck 文档](https://valgrind.org/docs/manual/mc-manual.html)

  ```bash
  valgrind --leak-check=full ./app
  ```
