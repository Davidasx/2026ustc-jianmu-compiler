#include "ASMInstruction.hpp"
#include "CodeGen.hpp"
#include "Module.hpp"

#include <iostream>
#include <memory>
#include <unordered_map>

void translate_main(CodeGen *codegen); // 将 main 函数翻译为汇编代码

int main() {
    auto *module = new Module();
    auto *codegen = new CodeGen(module);

    // 告诉汇编器将汇编放到代码段
    codegen->append_inst(".text", ASMInstruction::Atrribute);

    translate_main(codegen);

    std::cout << codegen->print();
    delete codegen;
    delete module;
    return 0;
}

void translate_main(CodeGen *codegen) {
    std::unordered_map<std::string, int> offset_map;

    /* 声明 main 函数 */
    codegen->append_inst(".globl main", ASMInstruction::Atrribute);
    codegen->append_inst(".type main, @function", ASMInstruction::Atrribute);

    /* main 函数开始 */
    codegen->append_inst("main", ASMInstruction::Label); // main 函数标签

    /* main 函数的 Prologue (序言) */
    // 先分配 16 字节对齐的栈帧，再保存 $ra 和 $fp。
    codegen->append_inst("addi.d $sp, $sp, -32");
    codegen->append_inst("st.d $ra, $sp, 24");
    codegen->append_inst("st.d $fp, $sp, 16");
    codegen->append_inst("addi.d $fp, $sp, 32");

    /* main 函数的 label_entry */
    codegen->append_inst(".main_label_entry", ASMInstruction::Label);

    /* %op0 = icmp sgt i32 5, 1 */
    // 在汇编中写入注释, 方便 debug
    codegen->append_inst("%op0 = icmp sgt i32 5, 1", ASMInstruction::Comment);
    // 将比较结果写入 %op0 对应的内存空间中
    offset_map["%op0"] = -17;
    codegen->append_inst("addi.w $t0, $zero, 5");
    codegen->append_inst("addi.w $t1, $zero, 1");
    codegen->append_inst("slt $t0, $t1, $t0");
    codegen->append_inst("st.b",
                         {"$t0", "$fp", std::to_string(offset_map["%op0"])});

    /* %op1 = zext i1 %op0 to i32 */
    codegen->append_inst("%op1 = zext i1 %op0 to i32", ASMInstruction::Comment);
    // 将 %op0 的值从 i1 类型转换为 i32 类型, 并将结果写入到 %op1 对应的内存空
    // 间中
    offset_map["%op1"] = -24;
    codegen->append_inst("ld.bu",
                         {"$t0", "$fp", std::to_string(offset_map["%op0"])});
    codegen->append_inst("st.w",
                         {"$t0", "$fp", std::to_string(offset_map["%op1"])});

    /* %op2 = icmp ne i32 %op1, 0 */
    codegen->append_inst("%op2 = icmp ne i32 %op1, 0", ASMInstruction::Comment);
    // 比较 %op1 和 0, 并将结果写入 %op2 对应的内存空间中
    offset_map["%op2"] = -25;
    codegen->append_inst("ld.w",
                         {"$t0", "$fp", std::to_string(offset_map["%op1"])});
    codegen->append_inst("sltu $t0, $zero, $t0");
    codegen->append_inst("st.b",
                         {"$t0", "$fp", std::to_string(offset_map["%op2"])});

    /* br i1 %op2, label %label3, label %label4 */
    codegen->append_inst("br i1 %op2, label %label3, label %label4",
                         ASMInstruction::Comment);
    codegen->append_inst("ld.bu",
                         {"$t0", "$fp", std::to_string(offset_map["%op2"])});
    codegen->append_inst("bnez $t0, .main_label3");
    codegen->append_inst("b .main_label4");

    /* label3: */
    codegen->append_inst(".main_label3", ASMInstruction::Label);

    /* ret i32 233 */
    codegen->append_inst("ret i32 233", ASMInstruction::Comment);
    // 将 233 写入 $a0 中
    codegen->append_inst("addi.w $a0, $zero, 233");
    codegen->append_inst("b main_exit");

    /* label4: */
    codegen->append_inst(".main_label4", ASMInstruction::Label);

    /* ret i32 0 */
    codegen->append_inst("ret i32 0", ASMInstruction::Comment);
    // 将 0 写入 $a0 中
    codegen->append_inst("addi.w $a0, $zero, 0");
    codegen->append_inst("b main_exit");

    /* main 函数的 Epilogue (收尾) */
    codegen->append_inst("main_exit", ASMInstruction::Label);
    // 在释放栈帧之前恢复保存的寄存器。
    codegen->append_inst("ld.d $ra, $sp, 24");
    codegen->append_inst("ld.d $fp, $sp, 16");
    codegen->append_inst("addi.d $sp, $sp, 32");
    codegen->append_inst("jr $ra");
}
