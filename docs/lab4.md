# Lab 4 中间代码优化

本实验要求实现 Mem2Reg 和 LICM 两种中间代码优化，分两个阶段完成。Mem2Reg 将可提升的局部变量转换为 SSA 值，LICM 将可以安全提前执行的循环不变量移至循环前置块。

本实验框架已提供前端、Light IR 生成、龙芯后端、`phi` 指令的后端翻译和运行时统计。请补全 `src/passes/` 下的四个文件。

## 阶段一：支配关系与 Mem2Reg

1. 在 `Dominators.cpp` 中实现直接支配节点、支配边界以及支配树子节点的计算。
2. 阅读 `Mem2Reg.cpp` 已提供的 `phi` 插入逻辑，补全沿支配树重命名的过程。用当前 SSA 值替换 `load` 的所有使用，处理 `store` 的定值，在各条前驱边上填入 `phi` 的值，再删除冗余指令。
3. 用分支汇合和循环回边验证 `phi` 的输入。数组和全局变量的访存应保留。后续 `DeadCode` 会清理已经无用的分配指令。

## 阶段二：循环检测与 LICM

1. 在 `LoopDetection.cpp` 中根据框架识别出的回边构建自然循环，并维护循环的嵌套关系。
2. 在 `LICM.cpp` 中识别循环不变量，按依赖顺序外提到循环前置块。新建前置块时，同步更新分支、基本块前驱和后继，并修复循环头 `phi` 的输入。
3. 外提可安全提前执行的整数 `add`、`sub` 和 `mul` 指令，注意检查循环体执行零次的情况。访存、除法和函数调用的外提为选做内容，须保证优化前后程序的行为一致。

## 在 VS Code 的 WSL 终端运行

在 Ubuntu 24.04 的 VS Code WSL 窗口中打开仓库。构建需 CMake、C/C++ 编译器、Flex 和 Bison。评测还需 Python 3、课程用的龙芯交叉 GCC 和 `qemu-loongarch64`。若课程工具安装在下列路径，可在 WSL 终端中运行：

```bash
export PATH="/opt/cross-tools.gcc_glibc/bin:/opt/qemu/bin:$PATH"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
python3 tests/4-opt/eval_lab4.py raw
```

`raw` 用来确认未优化的编译和运行流程。补全相应阶段后分别运行：

```bash
python3 tests/4-opt/eval_lab4.py mem2reg
python3 tests/4-opt/eval_lab4.py licm
python3 tests/4-opt/eval_lab4.py all --check-optimization --keep build/lab4-results
```

`licm` 同时启用 Mem2Reg。`--keep` 会保留生成的 IR、汇编和运行输出，便于对照。也可在模式名后指定自建测例目录，使用同名 `.cminus`、可选的 `.in` 和必需的 `.out`。`.out` 最后一行为程序退出码。

## 评测与提交

本地评测比较标准输出和退出码。`--check-optimization` 还会检查 `11_opt_effect` 的分配字节数和指令开销是否下降，以及 `12_guarded_div` 是否出现本不该执行的除法开销。调试时可查看生成的 IR，核对 `phi` 的输入和外提指令的位置。`alloca` 是 IR 中保留的局部对象分配字节数，`cost` 是框架记录的运行指令开销，`time` 是运行时报告的微秒数。

将 `lab4` 分支推送到自己 fork 的 GitLab 仓库，在希冀按相应提交项的要求填写仓库和分支信息。提交格式和截止时间以本次实验发布通知为准。
