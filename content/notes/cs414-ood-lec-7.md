---
title: "CS414 Lecture 7：面向对象设计（OOD）与多态的底层真相"
slug: cs414-ood-lec-7
date: 2026-12-11
categories: ["操作系统"]
tags: ["CS414", "C++", "多态"]
summary: "从 vptr 与 vtable 出发，串起虚函数的传染性、异构容器、策略模式、单例与 CRTP 的工程取舍。"
description: "CS414 Modern C++ Lecture 7 · 面向对象设计与多态"
draft: false
---

C++ 运行时多态可以记成：**用间接寻址换取编译期与运行期的解耦。** 调用方编译时依赖一个接口，运行时再决定用哪个实现。硬件抽象、插件边界和异构容器，都是这个思路能派上用场的地方。 [前一篇：Class 与面向对象](../cs414-class-lec-6/)

## 一、运行时多态的底层模型（`vptr` 与 `vtable`）

类有虚函数就可以参与虚派发。先按**常见 ABI 下的简单单继承**理解下面这张表，C++ 标准不指定对象一定要采用这种布局。

| 角色 | 常见内存位置 | 作用 |
| --- | --- | --- |
| 虚函数 | 代码段 `.text` | 真正执行的指令，机器码无需在每个对象里存一份 |
| `vtable`（虚函数表） | 通常在只读或重定位后只读的数据区 | 放虚函数调用入口，也可能包含类型和偏移等信息 |
| `vptr`（虚表指针） | 对象内部，简单布局中常在开头 | 指向虚表中的对应位置，在常见 64 位实现中占 8 字节 |

- **`sizeof` 规律**。简单类已经有一个 `vptr` 后，再加虚函数，通常增加的是表项，对象无需为每个虚函数多存一个指针。对象大小还要算对齐，多继承等布局可能包含多个虚表指针。
- **`static` 和 `private`**。静态成员不占每个对象的空间。普通的 `private` 非静态成员仍是对象数据，访问控制由编译器检查。
- **动态派发的真实开销**。执行 `base_ptr->func()` 时，常见路径是 **读 vptr → 查 vtable → 间接跳转**。间接调用可能影响内联，也可能碰上缓存未命中或分支预测失误。编译器能确认具体目标时，还可以去虚化，直接调用甚至内联。 [Itanium C++ ABI：虚表布局](https://itanium-cxx-abi.github.io/cxx-abi/abi.html#vtable)
- **基类虚析构铁律**。如果接口允许通过基类指针销毁派生对象，就声明公开的 `virtual ~Base() = default;`。对普通 `delete` 来说，基类缺少虚析构时，这样销毁派生对象是 UB，不能指望只调用某个析构函数。如果接口明确禁止从外部经基类删除，也可把基类析构设为 `protected` 且非虚。 [C++ 草案：delete](https://eel.is/c++draft/expr.delete)

## 二、接口契约与现代 C++ 防呆语法

虚函数声明末尾加 `= 0`，就得到纯虚函数。一个类只要还有纯虚的最终覆盖函数，就是抽象类，无法直接实例化。想创建具体派生对象，就得让这些接口都有可用的非纯虚实现，可以自己重写，也可以继承已有实现。

| 维度 | Overloading（重载） | Overriding（重写） |
| --- | --- | --- |
| 关系 | 同一作用域里的同名候选 | 派生类覆盖基类虚函数 |
| 匹配规则 | 用不同参数列表等区分候选，仅靠返回类型无法区分 | 名称、参数类型、`const` 等限定符及引用限定符需匹配，返回类型可以协变 |
| 选择时机 | 编译期重载决议，ABI 通常用名称修饰区分符号 | 编译期确定调用哪个签名，虚派发再按对象的动态类型选择实现 |

- **一律加 `override`**。漏写 `const`、写错参数类型时，编译器会直接报错，能抓住本来可能混进来的名字隐藏问题。
- **善用 `final`**。可以禁止继续继承某个类，或者禁止继续重写某个虚函数。它有时也给编译器提供去虚化的依据。
- **虚函数的传染性**。基类声明了 `virtual`，符合规则的后代重写也会保持虚函数属性。规范写法是根接口写 `virtual`，派生类写 `override`。 [C++ 草案：虚函数与重写](https://eel.is/c++draft/class.virtual)

## 三、多态的实战形态与类型转换

最常见的写法是**通过基类指针或引用调用虚函数**。例如，`Rectangle&` 绑定到 `Square` 对象后，调用 `Print()` 会用实际对象的实现。把派生对象复制到一个基类值里时，只留下基类部分，这才是**对象切片（Object Slicing）**。

### 异构容器的标准写法

这个例子只演示打印接口。假设 `Rectangle` 有虚析构和虚函数 `Print()`，`Square` 公开继承它并重写 `Print()`。

```cpp
std::vector<std::unique_ptr<Rectangle>> shapes;
shapes.emplace_back(std::make_unique<Rectangle>(10, 15));
shapes.emplace_back(std::make_unique<Square>(10));  // 隐式向上转型

for (const auto& shape : shapes) {  // 按引用拿，避免尝试复制 unique_ptr
    shape->Print();                 // 按实际对象类型选择实现
}
```

`vector` 的元素都是同一种智能指针，实际的 `Rectangle`、`Square` 对象由各自分配的存储承载。默认删除器下的 `unique_ptr` 常常跟裸指针一样大，具体大小仍取决于实现和删除器类型。

### `static_cast` 核心要点

- 浮点转整数时，显式写 `static_cast` 可以表达截断意图。实际的数值转换、指针调整等仍可能在运行时执行。浮点值超出目标整数可表示范围时要先处理。
- 把 `enum class` 转成整数，或者还原 C API 的 `void*` 时，可以用 `static_cast` 明确表示意图。还原指针前要知道它实际指向的对象类型。
- **向上转型**通常隐式完成，前提是基类可访问且无歧义。**向下转型**用 `static_cast` 时不会检查动态类型，非空指针转错会产生 UB。需要检查时，对多态基类指针用 `dynamic_cast`，失败返回 `nullptr`。 [C++ 草案：static_cast](https://eel.is/c++draft/expr.static.cast) · [dynamic_cast](https://eel.is/c++draft/expr.dynamic.cast)

## 四、三大设计模式与现代 C++ 权衡

### 1. 策略模式（Strategy Pattern）

**组合优于继承**可以这样落地：把易变的算法抽成策略接口，通过组合注入主类。主类持有策略的引用或智能指针，按同一个接口调用。借用 `const Strategy&` 时，策略必须比持有引用的对象活得久。若由主类负责销毁策略，就用 `std::unique_ptr<Strategy>` 接管所有权。

### 2. 单例模式（Meyers' Singleton）

```cpp
class Logger {
public:
    static Logger& getInstance() {
        static Logger instance;  // C++11 保证局部静态变量初始化的并发安全
        return instance;
    }
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
private:
    Logger() = default;
};
```

**工程忠告**。单例可以记成「受控的全局变量」。初始化安全之后，共享对象上的读写仍要自己的同步协议。单例还会增加 Mock 和状态隔离的难度，也可能遇到静态析构顺序问题。希望在测试里替换日志对象时，可以用依赖注入显式传入。 [C++ 草案：局部静态初始化](https://eel.is/c++draft/stmt.dcl)

### 3. CRTP（奇异递归模板模式）：静态多态

派生类把自己作为模板参数传给基类，例如 `class Lidar : public SensorBase<Lidar>`。**底层直觉是「代码填空」**。编译器知道 `Derived` 是谁，基类可通过 `static_cast<Derived*>(this)->impl()` 调到对应实现。

这条调用路径可以省去虚表分派，并给编译器留出内联机会。代价是 `SensorBase<Lidar>` 与其他类型的模板实例各不相同。若要把它们统一放进异构容器，还需要共同接口、`std::variant` 或类型擦除。

## 五、系统级工程选型与红线（ROS / 嵌入式 Linux / 中间件）

| 维度 | 动态多态（虚函数） | 静态多态（模板 / CRTP） |
| --- | --- | --- |
| 绑定时机 | 通常按运行时对象类型分派，部分调用可去虚化 | 编译时确定目标 |
| 主要开销 | 常见布局中的 `vptr`、间接调用和可能错失的内联 | 省去虚分派，可内联，代价可能是更多实例化代码 |
| 典型场景 | `pluginlib` 插件、`ros2_control` 硬件接口、可扩展的异构容器 | 已知类型的高频计算、矩阵运算、数据面序列化 |

**两条系统级检查**。

1. **共享内存要约定数据布局**。跨进程直接共享多态对象的内存表示有风险，`vptr` 是进程中的地址，另一进程无法按可移植协议解释它。用明确布局的字段、类型标签和相对偏移交换数据，在各进程本地创建行为对象。
2. **微秒级内循环先量延迟和抖动**。如果虚派发的代价符合预算，接口仍可以放在那里。发现间接调用妨碍内联、影响时限时，再比较模板、CRTP 或适合封闭类型集合的 `std::variant`。 [ros2_control：实现硬件组件](https://control.ros.org/jazzy/doc/ros2_control/hardware_interface/doc/writing_new_hardware_component.html)

**本地验证**。在 Windows x64 用 GCC 16.1.0 按 C++17 编译运行。补齐图形类定义后，容器示例依次打印 `Rectangle 10x15`、`Square 10x10`。两次调用 `Logger::getInstance()` 得到同一地址。两个无数据成员的示例类分别声明了一个和两个虚函数，本机的 `sizeof` 都是 8 字节。
